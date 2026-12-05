//! Windows services that both programs use: DPAPI for the signing key and the cloud feed's token, shortcuts with the
//! app's taskbar identity, and dialogs.

use crate::{Context, Result, fail};
use std::ffi::{OsStr, OsString};
use std::os::windows::ffi::{OsStrExt, OsStringExt};
use std::path::{Path, PathBuf};
use windows::Win32::Foundation::{HLOCAL, LocalFree, PROPERTYKEY};
use windows::Win32::Security::Cryptography::{
    CRYPT_INTEGER_BLOB, CRYPTPROTECT_UI_FORBIDDEN, CryptProtectData, CryptUnprotectData,
};
use windows::Win32::System::Com::StructuredStorage::{PROPVARIANT, PropVariantClear};
use windows::Win32::System::Com::{
    CLSCTX_INPROC_SERVER, COINIT_APARTMENTTHREADED, CoCreateInstance, CoInitializeEx, CoTaskMemAlloc, CoUninitialize,
    IPersistFile,
};
use windows::Win32::System::Variant::VT_LPWSTR;
use windows::Win32::UI::Shell::PropertiesSystem::IPropertyStore;
use windows::Win32::UI::Shell::{
    FOLDERID_Desktop, FOLDERID_Programs, IShellLinkW, KF_FLAG_DEFAULT, SHGetKnownFolderPath, ShellLink,
};
use windows::Win32::UI::WindowsAndMessaging::{MB_ICONERROR, MB_ICONINFORMATION, MB_OK, MB_SETFOREGROUND, MessageBoxW};
use windows::core::{GUID, HSTRING, Interface, PCWSTR, PWSTR};

pub fn wide(text: impl AsRef<OsStr>) -> Vec<u16> {
    text.as_ref().encode_wide().chain(std::iter::once(0)).collect()
}

/// Encrypts the bytes so that only this Windows user on this PC can decrypt them.
pub fn protect(bytes: &[u8]) -> Result<Vec<u8>> {
    let input = CRYPT_INTEGER_BLOB {
        cbData: bytes.len() as u32,
        pbData: bytes.as_ptr().cast_mut(),
    };
    let mut output = CRYPT_INTEGER_BLOB::default();
    unsafe {
        CryptProtectData(
            &input,
            &HSTRING::from("Oxide release signing key"),
            None,
            None,
            None,
            CRYPTPROTECT_UI_FORBIDDEN,
            &mut output,
        )
        .context("encrypting with DPAPI")?;
        let protected = std::slice::from_raw_parts(output.pbData, output.cbData as usize).to_vec();
        LocalFree(Some(HLOCAL(output.pbData.cast())));
        Ok(protected)
    }
}

pub fn unprotect(bytes: &[u8]) -> Result<Vec<u8>> {
    let input = CRYPT_INTEGER_BLOB {
        cbData: bytes.len() as u32,
        pbData: bytes.as_ptr().cast_mut(),
    };
    let mut output = CRYPT_INTEGER_BLOB::default();
    unsafe {
        CryptUnprotectData(&input, None, None, None, None, CRYPTPROTECT_UI_FORBIDDEN, &mut output)
            .context("decrypting with DPAPI (was the key made by another Windows user, or on another PC?)")?;
        let plain = std::slice::from_raw_parts(output.pbData, output.cbData as usize).to_vec();
        LocalFree(Some(HLOCAL(output.pbData.cast())));
        Ok(plain)
    }
}

fn known_folder(id: &GUID) -> Result<PathBuf> {
    unsafe {
        let path = SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, None).context("finding a known folder")?;
        let result = PathBuf::from(OsString::from_wide(path.as_wide()));
        windows::Win32::System::Com::CoTaskMemFree(Some(path.0 as *const _));
        Ok(result)
    }
}

/// The Start menu's Programs folder of this user.
pub fn programs_folder() -> Result<PathBuf> {
    known_folder(&FOLDERID_Programs)
}

pub fn desktop_folder() -> Result<PathBuf> {
    known_folder(&FOLDERID_Desktop)
}

/// PKEY_AppUserModel_ID, from propkey.h.
const APP_USER_MODEL_ID_KEY: PROPERTYKEY = PROPERTYKEY {
    fmtid: GUID::from_u128(0x9f4c2855_9f79_4b39_a8d0_e1d42de1d5f3),
    pid: 5,
};

pub struct Shortcut<'a> {
    pub path: &'a Path,
    pub target: &'a Path,
    pub arguments: &'a str,
    pub working_directory: &'a Path,
    pub description: &'a str,
    /// The taskbar groups the windows of processes that set the same id with the shortcut, and pins the shortcut.
    pub app_user_model_id: &'a str,
}

/// Creates or replaces a shortcut (`.lnk`), with the target's own icon.
pub fn create_shortcut(shortcut: &Shortcut) -> Result<()> {
    unsafe {
        let initialized = CoInitializeEx(None, COINIT_APARTMENTTHREADED).is_ok();
        let result = (|| -> Result<()> {
            let link: IShellLinkW =
                CoCreateInstance(&ShellLink, None, CLSCTX_INPROC_SERVER).context("creating a shell link")?;
            link.SetPath(&HSTRING::from(shortcut.target.as_os_str()))?;
            link.SetArguments(&HSTRING::from(shortcut.arguments))?;
            link.SetWorkingDirectory(&HSTRING::from(shortcut.working_directory.as_os_str()))?;
            link.SetDescription(&HSTRING::from(shortcut.description))?;
            link.SetIconLocation(&HSTRING::from(shortcut.target.as_os_str()), 0)?;

            let store: IPropertyStore = link.cast()?;
            let id = wide(shortcut.app_user_model_id);
            let buffer = CoTaskMemAlloc(id.len() * 2) as *mut u16;
            if buffer.is_null() {
                fail!("out of memory");
            }
            std::ptr::copy_nonoverlapping(id.as_ptr(), buffer, id.len());
            let mut value = PROPVARIANT::default();
            (*value.Anonymous.Anonymous).vt = VT_LPWSTR;
            (*value.Anonymous.Anonymous).Anonymous.pwszVal = PWSTR(buffer);
            let set = store
                .SetValue(&APP_USER_MODEL_ID_KEY, &value)
                .and_then(|()| store.Commit());
            let _ = PropVariantClear(&mut value);
            set.context("setting the shortcut's AppUserModelID")?;

            if let Some(parent) = shortcut.path.parent() {
                std::fs::create_dir_all(parent)?;
            }
            let file: IPersistFile = link.cast()?;
            file.Save(&HSTRING::from(shortcut.path.as_os_str()), true)
                .context(format!("saving {}", shortcut.path.display()))?;
            Ok(())
        })();
        if initialized {
            CoUninitialize();
        }
        result
    }
}

/// Shows a message in a dialog, unless `OXIDE_NO_DIALOGS` is set (as the tests do), in which case it is only logged
/// by the caller.
pub fn message_box(title: &str, text: &str, is_error: bool) {
    if std::env::var_os("OXIDE_NO_DIALOGS").is_some() {
        return;
    }
    let style = MB_OK | MB_SETFOREGROUND | if is_error { MB_ICONERROR } else { MB_ICONINFORMATION };
    unsafe {
        MessageBoxW(None, &HSTRING::from(text), &HSTRING::from(title), style);
    }
}

/// Lets `pcwstr` borrow a wide string for a call.
pub fn pcwstr(wide: &[u16]) -> PCWSTR {
    PCWSTR(wide.as_ptr())
}

/// Starts a program that outlives this one: without this one's console, and outside any job this one is in when the
/// job allows that (a terminal's job may end everything in it when the terminal closes).
pub fn start_detached(program: &Path, arguments: &[OsString], working_directory: &Path) -> std::io::Result<u32> {
    use std::os::windows::process::CommandExt;
    use windows::Win32::System::Threading::{CREATE_BREAKAWAY_FROM_JOB, CREATE_NEW_PROCESS_GROUP, DETACHED_PROCESS};
    let start = |flags: u32| {
        std::process::Command::new(program)
            .args(arguments)
            .current_dir(working_directory)
            .stdin(std::process::Stdio::null())
            .stdout(std::process::Stdio::null())
            .stderr(std::process::Stdio::null())
            .creation_flags(flags)
            .spawn()
    };
    let flags = DETACHED_PROCESS.0 | CREATE_NEW_PROCESS_GROUP.0;
    let child = start(flags | CREATE_BREAKAWAY_FROM_JOB.0).or_else(|_| start(flags))?;
    Ok(child.id())
}

/// Whether this process runs as part of an MSIX package, as everything that the Claude desktop app starts does. Windows
/// then redirects a folder that the process makes directly in `%LOCALAPPDATA%` or `%APPDATA%` into the package's own
/// storage, where nothing outside the package sees it, and AF_UNIX sockets anywhere in those folders do not work for it.
pub fn inside_package() -> bool {
    use windows::Win32::Foundation::APPMODEL_ERROR_NO_PACKAGE;
    use windows::Win32::Storage::Packaging::Appx::GetCurrentPackageFullName;
    let mut length = 0u32;
    unsafe { GetCurrentPackageFullName(&mut length, None) != APPMODEL_ERROR_NO_PACKAGE }
}

/// Whether a launcher runs for the install whose mutex has this name.
pub fn mutex_exists(name: &str) -> bool {
    use windows::Win32::Foundation::CloseHandle;
    use windows::Win32::System::Threading::{OpenMutexW, SYNCHRONIZATION_SYNCHRONIZE};
    let name = wide(name);
    unsafe {
        match OpenMutexW(SYNCHRONIZATION_SYNCHRONIZE, false, PCWSTR(name.as_ptr())) {
            Ok(handle) => {
                let _ = CloseHandle(handle);
                true
            }
            Err(_) => false,
        }
    }
}
