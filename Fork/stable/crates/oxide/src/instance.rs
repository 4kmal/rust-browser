//! One launcher per stable install. The first one holds a named mutex; any later one hands its arguments to it and
//! ends (see `forward`).

use oxide_core::layout::Layout;
use oxide_core::win::wide;
use oxide_core::{Context, Result};
use std::time::{Duration, Instant};
use windows::Win32::Foundation::{CloseHandle, ERROR_ALREADY_EXISTS, GetLastError, HANDLE, WAIT_OBJECT_0};
use windows::Win32::System::Threading::{
    CreateEventW, CreateMutexW, EVENT_MODIFY_STATE, OpenEventW, ReleaseMutex, SYNCHRONIZATION_SYNCHRONIZE, SetEvent,
    WaitForSingleObject,
};
use windows::core::PCWSTR;

/// The first launcher's hold on the install. Dropping it lets another launcher take over.
pub struct PrimaryGuard {
    mutex: HANDLE,
}

impl Drop for PrimaryGuard {
    fn drop(&mut self) {
        unsafe {
            let _ = ReleaseMutex(self.mutex);
            let _ = CloseHandle(self.mutex);
        }
    }
}

pub enum Role {
    Primary(PrimaryGuard),
    /// Another launcher runs this install.
    Secondary,
}

/// Becomes the install's first launcher, waiting up to `wait` for one that is ending to let go.
pub fn acquire(layout: &Layout, wait: Duration) -> Result<Role> {
    let name = wide(layout.mutex_name());
    let deadline = Instant::now() + wait;
    loop {
        let mutex =
            unsafe { CreateMutexW(None, true, PCWSTR(name.as_ptr())) }.context("creating the launcher's mutex")?;
        if unsafe { GetLastError() } != ERROR_ALREADY_EXISTS {
            return Ok(Role::Primary(PrimaryGuard { mutex }));
        }
        unsafe {
            let _ = CloseHandle(mutex);
        }
        if Instant::now() >= deadline {
            return Ok(Role::Secondary);
        }
        std::thread::sleep(Duration::from_millis(100));
    }
}

/// An auto-reset event that other processes set by name.
pub struct Event {
    handle: HANDLE,
}

// SAFETY: An event handle may be waited on and closed from any thread.
unsafe impl Send for Event {}
unsafe impl Sync for Event {}

impl Event {
    pub fn create(name: &str) -> Result<Self> {
        let name = wide(name);
        let handle = unsafe { CreateEventW(None, false, false, PCWSTR(name.as_ptr())) }.context("creating an event")?;
        Ok(Self { handle })
    }

    /// Waits until the event is set or the time is up; returns whether it was set.
    pub fn wait(&self, timeout: Duration) -> bool {
        unsafe { WaitForSingleObject(self.handle, timeout.as_millis().min(u32::MAX as u128) as u32) == WAIT_OBJECT_0 }
    }

    /// Sets the event of that name, if a process has made it; returns whether one had.
    pub fn set_existing(name: &str) -> bool {
        let name = wide(name);
        unsafe {
            let Ok(handle) = OpenEventW(
                EVENT_MODIFY_STATE | SYNCHRONIZATION_SYNCHRONIZE,
                false,
                PCWSTR(name.as_ptr()),
            ) else {
                return false;
            };
            let result = SetEvent(handle).is_ok();
            let _ = CloseHandle(handle);
            result
        }
    }
}

impl Drop for Event {
    fn drop(&mut self) {
        unsafe {
            let _ = CloseHandle(self.handle);
        }
    }
}
