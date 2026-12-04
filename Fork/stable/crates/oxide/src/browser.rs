//! Starting the browser. `ladybird.exe` and its helper processes are console programs: started with CREATE_NO_WINDOW
//! they share one hidden console instead of each opening a window of its own. The browser runs in a job object, so
//! that the helpers it leaves behind can be ended before the next build starts; the job does not end them when the
//! launcher ends, so a launcher that fails only costs updates, never the user's windows.

use crate::cmdline;
use oxide_core::{Context, Result};
use std::ffi::OsString;
use std::fs::File;
use std::os::windows::ffi::OsStrExt;
use std::os::windows::io::AsRawHandle;
use std::path::Path;
use std::time::{Duration, Instant};
use windows::Win32::Foundation::{
    CloseHandle, HANDLE, HANDLE_FLAG_INHERIT, SetHandleInformation, WAIT_OBJECT_0, WAIT_TIMEOUT,
};
use windows::Win32::System::JobObjects::{
    AssignProcessToJobObject, CreateJobObjectW, JOBOBJECT_BASIC_ACCOUNTING_INFORMATION,
    JobObjectBasicAccountingInformation, QueryInformationJobObject, TerminateJobObject,
};
use windows::Win32::System::Threading::{
    CREATE_NO_WINDOW, CREATE_SUSPENDED, CREATE_UNICODE_ENVIRONMENT, CreateProcessW, DeleteProcThreadAttributeList,
    EXTENDED_STARTUPINFO_PRESENT, GetExitCodeProcess, InitializeProcThreadAttributeList, LPPROC_THREAD_ATTRIBUTE_LIST,
    PROC_THREAD_ATTRIBUTE_HANDLE_LIST, PROCESS_INFORMATION, ResumeThread, STARTF_USESTDHANDLES, STARTUPINFOEXW,
    TerminateProcess, UpdateProcThreadAttribute, WaitForSingleObject,
};
use windows::core::{PCWSTR, PWSTR};

pub struct Launch<'a> {
    pub program: &'a Path,
    pub arguments: &'a [OsString],
    /// Variables to set (`Some`) or remove (`None`) in the environment this process has.
    pub environment: &'a [(OsString, Option<OsString>)],
    pub working_directory: &'a Path,
    /// Where the program's output goes; `None` drops it.
    pub output: Option<&'a File>,
    pub in_job: bool,
}

pub struct Child {
    process: HANDLE,
    job: Option<HANDLE>,
    pub pid: u32,
}

// SAFETY: Process and job handles may be used from any thread.
unsafe impl Send for Child {}

fn environment_block(changes: &[(OsString, Option<OsString>)]) -> Vec<u16> {
    let mut variables: Vec<(OsString, OsString)> = std::env::vars_os()
        .filter(|(name, _)| !changes.iter().any(|(changed, _)| changed.eq_ignore_ascii_case(name)))
        .collect();
    for (name, value) in changes {
        if let Some(value) = value {
            variables.push((name.clone(), value.clone()));
        }
    }
    // Windows keeps the block sorted by name, without regard to case.
    variables.sort_by_key(|(name, _)| name.to_string_lossy().to_uppercase());
    let mut block = Vec::new();
    for (name, value) in variables {
        block.extend(name.encode_wide());
        block.push(u16::from(b'='));
        block.extend(value.encode_wide());
        block.push(0);
    }
    block.push(0);
    block
}

pub fn start(launch: &Launch) -> Result<Child> {
    let mut command_line = cmdline::build(launch.program, launch.arguments);
    let mut environment = environment_block(launch.environment);
    let program: Vec<u16> = launch
        .program
        .as_os_str()
        .encode_wide()
        .chain(std::iter::once(0))
        .collect();
    let directory: Vec<u16> = launch
        .working_directory
        .as_os_str()
        .encode_wide()
        .chain(std::iter::once(0))
        .collect();

    let mut startup = STARTUPINFOEXW::default();
    startup.StartupInfo.cb = size_of::<STARTUPINFOEXW>() as u32;
    let mut flags = CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT;
    if launch.in_job {
        flags |= CREATE_SUSPENDED;
    }

    // Only the output file is inherited, whatever else this process has open.
    let mut attribute_buffer: Vec<u8> = Vec::new();
    let mut handles: [HANDLE; 1] = [HANDLE::default()];
    let inherit = launch.output.is_some();
    unsafe {
        if let Some(output) = launch.output {
            let handle = HANDLE(output.as_raw_handle());
            SetHandleInformation(handle, HANDLE_FLAG_INHERIT.0, HANDLE_FLAG_INHERIT)
                .context("letting the browser write to the log")?;
            handles[0] = handle;
            startup.StartupInfo.dwFlags |= STARTF_USESTDHANDLES;
            startup.StartupInfo.hStdOutput = handle;
            startup.StartupInfo.hStdError = handle;

            let mut size = 0usize;
            let _ = InitializeProcThreadAttributeList(None, 1, None, &mut size);
            attribute_buffer.resize(size, 0);
            let list = LPPROC_THREAD_ATTRIBUTE_LIST(attribute_buffer.as_mut_ptr().cast());
            InitializeProcThreadAttributeList(Some(list), 1, None, &mut size)
                .context("preparing the browser's start")?;
            UpdateProcThreadAttribute(
                list,
                0,
                PROC_THREAD_ATTRIBUTE_HANDLE_LIST as usize,
                Some(handles.as_ptr().cast()),
                size_of::<HANDLE>(),
                None,
                None,
            )
            .context("preparing the browser's start")?;
            startup.lpAttributeList = list;
        }
    }

    let mut information = PROCESS_INFORMATION::default();
    let created = unsafe {
        CreateProcessW(
            PCWSTR(program.as_ptr()),
            Some(PWSTR(command_line.as_mut_ptr())),
            None,
            None,
            inherit,
            flags,
            Some(environment.as_mut_ptr().cast()),
            PCWSTR(directory.as_ptr()),
            &startup.StartupInfo,
            &mut information,
        )
    };
    unsafe {
        if !startup.lpAttributeList.0.is_null() {
            DeleteProcThreadAttributeList(startup.lpAttributeList);
        }
    }
    created.context(format!("starting {}", launch.program.display()))?;

    let mut child = Child {
        process: information.hProcess,
        job: None,
        pid: information.dwProcessId,
    };
    if launch.in_job {
        unsafe {
            match CreateJobObjectW(None, PCWSTR::null()) {
                Ok(job) => match AssignProcessToJobObject(job, information.hProcess) {
                    Ok(()) => child.job = Some(job),
                    Err(error) => {
                        crate::log::warning!(
                            "could not put the browser in a job ({error}); its helpers are not tracked"
                        );
                        let _ = CloseHandle(job);
                    }
                },
                Err(error) => crate::log::warning!("could not create a job for the browser: {error}"),
            }
            ResumeThread(information.hThread);
        }
    }
    unsafe {
        let _ = CloseHandle(information.hThread);
    }
    Ok(child)
}

impl Child {
    /// Waits up to `timeout` for the process to end, and returns its exit code once it has.
    pub fn wait(&self, timeout: Duration) -> Option<u32> {
        let result = unsafe { WaitForSingleObject(self.process, timeout.as_millis().min(u32::MAX as u128) as u32) };
        if result == WAIT_TIMEOUT || result != WAIT_OBJECT_0 {
            return None;
        }
        let mut code = 0u32;
        unsafe { GetExitCodeProcess(self.process, &mut code) }.ok()?;
        Some(code)
    }

    /// How many processes of the job still run: the browser and the helpers it started.
    pub fn processes_left(&self) -> u32 {
        let Some(job) = self.job else {
            return u32::from(self.wait(Duration::ZERO).is_none());
        };
        let mut information = JOBOBJECT_BASIC_ACCOUNTING_INFORMATION::default();
        let result = unsafe {
            QueryInformationJobObject(
                Some(job),
                JobObjectBasicAccountingInformation,
                (&raw mut information).cast(),
                size_of::<JOBOBJECT_BASIC_ACCOUNTING_INFORMATION>() as u32,
                None,
            )
        };
        if result.is_ok() { information.ActiveProcesses } else { 0 }
    }

    /// Ends the browser and every helper it started.
    pub fn terminate_all(&self) {
        unsafe {
            match self.job {
                Some(job) => {
                    let _ = TerminateJobObject(job, 1);
                }
                None => {
                    let _ = TerminateProcess(self.process, 1);
                }
            }
        }
    }

    /// After the browser ended: gives its helpers `grace` to end by themselves, then ends the rest. Returns how many
    /// had to be ended.
    pub fn finish(&self, grace: Duration) -> u32 {
        let deadline = Instant::now() + grace;
        loop {
            let left = self.processes_left();
            if left == 0 {
                return 0;
            }
            if Instant::now() >= deadline {
                self.terminate_all();
                return left;
            }
            std::thread::sleep(Duration::from_millis(50));
        }
    }
}

impl Drop for Child {
    fn drop(&mut self) {
        unsafe {
            let _ = CloseHandle(self.process);
            if let Some(job) = self.job {
                let _ = CloseHandle(job);
            }
        }
    }
}
