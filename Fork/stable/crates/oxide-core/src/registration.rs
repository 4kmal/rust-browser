//! Registers the installed Oxide with Windows as a web browser, for this Windows user only (under
//! `HKEY_CURRENT_USER\Software`). Windows then lists it in Settings > Apps > Default apps and offers it for web links and
//! pages; only the user can make it the default, as Windows lets no program do that itself.
//!
//! Windows starts it for a link as `Oxide.exe --single-argument <link>`, and everything after the switch is one
//! argument, so a link with quotes or spaces in it cannot add switches of its own (Chrome does the same).

use crate::layout::Layout;
use crate::win::wide;
use crate::{Context, Result};
use std::path::Path;
use windows::Win32::Foundation::{ERROR_FILE_NOT_FOUND, ERROR_SUCCESS};
use windows::Win32::System::Registry::{
    HKEY, HKEY_CURRENT_USER, KEY_SET_VALUE, REG_OPTION_NON_VOLATILE, REG_SZ, RRF_RT_REG_SZ, RegCloseKey,
    RegCreateKeyExW, RegDeleteKeyValueW, RegDeleteTreeW, RegGetValueW, RegSetValueExW,
};
use windows::Win32::UI::Shell::{SHCNE_ASSOCCHANGED, SHCNF_IDLIST, SHChangeNotify};
use windows::core::PCWSTR;

pub const SINGLE_ARGUMENT: &str = "--single-argument";
/// The name Windows shows, and the browser's key under `Clients\StartMenuInternet`.
pub const CLIENT_NAME: &str = "Oxide";
/// The file type that web links and pages open as.
pub const PROG_ID: &str = "OxideHTML";
pub const URL_SCHEMES: [&str; 2] = ["http", "https"];
pub const FILE_TYPES: [&str; 4] = [".htm", ".html", ".xht", ".xhtml"];
const DESCRIPTION: &str = "Oxide, the stable build of this fork of the Ladybird browser";

/// A string value under `HKEY_CURRENT_USER`; an empty name is the key's default value.
#[derive(Debug, PartialEq, Eq)]
pub struct Value {
    pub key: String,
    pub name: String,
    pub data: String,
}

/// The values that register the launcher as a browser, under `HKEY_CURRENT_USER\<base>` (normally `Software`).
pub fn values(base: &str, launcher: &Path, app_user_model_id: &str) -> Vec<Value> {
    let launcher = launcher.display().to_string();
    let icon = format!("{launcher},0");
    let prog_id = format!(r"{base}\Classes\{PROG_ID}");
    let client = format!(r"{base}\Clients\StartMenuInternet\{CLIENT_NAME}");
    let capabilities = format!(r"{client}\Capabilities");
    let value = |key: &str, name: &str, data: &str| Value {
        key: key.to_owned(),
        name: name.to_owned(),
        data: data.to_owned(),
    };

    let mut values = vec![
        value(&prog_id, "", "Oxide web page"),
        value(&prog_id, "AppUserModelId", app_user_model_id),
        value(&format!(r"{prog_id}\Application"), "ApplicationName", CLIENT_NAME),
        value(
            &format!(r"{prog_id}\Application"),
            "ApplicationDescription",
            DESCRIPTION,
        ),
        value(&format!(r"{prog_id}\Application"), "ApplicationIcon", &icon),
        value(&format!(r"{prog_id}\Application"), "AppUserModelId", app_user_model_id),
        value(&format!(r"{prog_id}\DefaultIcon"), "", &icon),
        value(
            &format!(r"{prog_id}\shell\open\command"),
            "",
            &format!("\"{launcher}\" {SINGLE_ARGUMENT} %1"),
        ),
        value(&client, "", CLIENT_NAME),
        value(&format!(r"{client}\DefaultIcon"), "", &icon),
        value(&format!(r"{client}\shell\open\command"), "", &format!("\"{launcher}\"")),
        value(&capabilities, "ApplicationName", CLIENT_NAME),
        value(&capabilities, "ApplicationDescription", DESCRIPTION),
        value(&capabilities, "ApplicationIcon", &icon),
        value(&format!(r"{capabilities}\StartMenu"), "StartMenuInternet", CLIENT_NAME),
    ];
    for scheme in URL_SCHEMES {
        values.push(value(&format!(r"{capabilities}\URLAssociations"), scheme, PROG_ID));
    }
    for file_type in FILE_TYPES {
        values.push(value(&format!(r"{capabilities}\FileAssociations"), file_type, PROG_ID));
        // Also offered under "Open with" for these files.
        values.push(value(
            &format!(r"{base}\Classes\{file_type}\OpenWithProgids"),
            PROG_ID,
            "",
        ));
    }
    values.push(value(
        &format!(r"{base}\RegisteredApplications"),
        CLIENT_NAME,
        &capabilities,
    ));
    values
}

/// Registers the install at the default root, which the Start menu starts; an install anywhere else, as in the tests,
/// is left out. Returns whether anything changed.
pub fn register_installed(layout: &Layout) -> Result<bool> {
    if !layout.is_default_root() {
        return Ok(false);
    }
    let changed = write(&values("Software", &layout.launcher(), &layout.app_user_model_id()))?;
    if changed {
        notify_shell();
    }
    Ok(changed)
}

/// Takes the default root's registration away again. Returns whether there was any.
pub fn unregister_installed() -> Result<bool> {
    let removed = remove("Software")?;
    if removed {
        notify_shell();
    }
    Ok(removed)
}

/// Writes the values that are missing or differ, and returns whether there were any.
pub fn write(values: &[Value]) -> Result<bool> {
    let mut changed = false;
    for value in values {
        if read(&value.key, &value.name).as_deref() == Some(value.data.as_str()) {
            continue;
        }
        set(&value.key, &value.name, &value.data)
            .context(format!(r"writing HKEY_CURRENT_USER\{}\{}", value.key, value.name))?;
        changed = true;
    }
    Ok(changed)
}

/// Removes what `values(base, …)` writes, and returns whether any of it was there.
pub fn remove(base: &str) -> Result<bool> {
    let mut removed = false;
    for key in [
        format!(r"{base}\Classes\{PROG_ID}"),
        format!(r"{base}\Clients\StartMenuInternet\{CLIENT_NAME}"),
    ] {
        removed |= found(unsafe { RegDeleteTreeW(HKEY_CURRENT_USER, &windows::core::HSTRING::from(&key)) })
            .context(format!(r"removing HKEY_CURRENT_USER\{key}"))?;
    }
    let mut named = vec![(format!(r"{base}\RegisteredApplications"), CLIENT_NAME)];
    for file_type in FILE_TYPES {
        named.push((format!(r"{base}\Classes\{file_type}\OpenWithProgids"), PROG_ID));
    }
    for (key, name) in named {
        let (key_wide, name_wide) = (wide(&key), wide(name));
        removed |= found(unsafe {
            RegDeleteKeyValueW(HKEY_CURRENT_USER, PCWSTR(key_wide.as_ptr()), PCWSTR(name_wide.as_ptr()))
        })
        .context(format!(r"removing HKEY_CURRENT_USER\{key}\{name}"))?;
    }
    Ok(removed)
}

/// Whether a deletion found what it deleted; a missing key or value is no error.
fn found(error: windows::Win32::Foundation::WIN32_ERROR) -> Result<bool> {
    match error {
        ERROR_SUCCESS => Ok(true),
        ERROR_FILE_NOT_FOUND => Ok(false),
        error => Err(error.ok().unwrap_err().into()),
    }
}

/// A string value, or None when it is missing or of another type.
pub fn read(key: &str, name: &str) -> Option<String> {
    let (key, name) = (wide(key), wide(name));
    let mut size = 0u32;
    unsafe {
        let query = RegGetValueW(
            HKEY_CURRENT_USER,
            PCWSTR(key.as_ptr()),
            PCWSTR(name.as_ptr()),
            RRF_RT_REG_SZ,
            None,
            None,
            Some(&mut size),
        );
        if query != ERROR_SUCCESS {
            return None;
        }
        let mut buffer = vec![0u16; (size as usize).div_ceil(2)];
        let read = RegGetValueW(
            HKEY_CURRENT_USER,
            PCWSTR(key.as_ptr()),
            PCWSTR(name.as_ptr()),
            RRF_RT_REG_SZ,
            None,
            Some(buffer.as_mut_ptr().cast()),
            Some(&mut size),
        );
        if read != ERROR_SUCCESS {
            return None;
        }
        buffer.truncate(size as usize / 2);
        while buffer.last() == Some(&0) {
            buffer.pop();
        }
        Some(String::from_utf16_lossy(&buffer))
    }
}

fn set(key: &str, name: &str, data: &str) -> Result<()> {
    let (key, name, data) = (wide(key), wide(name), wide(data));
    let bytes: Vec<u8> = data.iter().flat_map(|unit| unit.to_le_bytes()).collect();
    let mut handle = HKEY::default();
    unsafe {
        RegCreateKeyExW(
            HKEY_CURRENT_USER,
            PCWSTR(key.as_ptr()),
            None,
            PCWSTR::null(),
            REG_OPTION_NON_VOLATILE,
            KEY_SET_VALUE,
            None,
            &mut handle,
            None,
        )
        .ok()?;
        let result = RegSetValueExW(handle, PCWSTR(name.as_ptr()), None, REG_SZ, Some(&bytes)).ok();
        let _ = RegCloseKey(handle);
        result?;
    }
    Ok(())
}

/// Tells Explorer and Settings that file types and links changed hands.
fn notify_shell() {
    unsafe { SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, None, None) };
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn links_open_as_one_argument_of_the_launcher() {
        let launcher = Path::new(r"C:\Users\x\AppData\Local\Programs\Oxide\stable\app\Oxide.exe");
        let values = values("Software", launcher, "Oxide.Browser");
        let find = |key: &str, name: &str| {
            values
                .iter()
                .find(|value| value.key == key && value.name == name)
                .map(|value| value.data.as_str())
        };
        assert_eq!(
            find(r"Software\Classes\OxideHTML\shell\open\command", ""),
            Some(r#""C:\Users\x\AppData\Local\Programs\Oxide\stable\app\Oxide.exe" --single-argument %1"#)
        );
        let capabilities = r"Software\Clients\StartMenuInternet\Oxide\Capabilities";
        assert_eq!(find(r"Software\RegisteredApplications", "Oxide"), Some(capabilities));
        for scheme in ["http", "https"] {
            assert_eq!(
                find(&format!(r"{capabilities}\URLAssociations"), scheme),
                Some("OxideHTML")
            );
        }
        assert_eq!(
            find(&format!(r"{capabilities}\FileAssociations"), ".html"),
            Some("OxideHTML")
        );
        assert_eq!(find(r"Software\Classes\.html\OpenWithProgids", "OxideHTML"), Some(""));
        assert_eq!(
            find(r"Software\Classes\OxideHTML", "AppUserModelId"),
            Some("Oxide.Browser")
        );
    }

    #[test]
    fn writes_only_what_differs_and_removes_all_of_it() {
        // A key of its own under HKEY_CURRENT_USER, never the real registration.
        let scratch = format!(r"Software\OxideTests\registration-{}", crate::files::random_suffix());
        let launcher = Path::new(r"C:\Somewhere\stable\app\Oxide.exe");
        let values = values(&scratch, launcher, "Oxide.Browser.test");

        let result = std::panic::catch_unwind(|| {
            assert!(write(&values).unwrap(), "the first write changes everything");
            for value in &values {
                assert_eq!(read(&value.key, &value.name).as_deref(), Some(value.data.as_str()));
            }
            assert!(!write(&values).unwrap(), "a second write changes nothing");

            let command = format!(r"{scratch}\Classes\OxideHTML\shell\open\command");
            set(&command, "", "something else").unwrap();
            assert!(write(&values).unwrap(), "a changed value is written again");

            assert!(remove(&scratch).unwrap());
            for value in &values {
                assert_eq!(read(&value.key, &value.name), None, "{}\\{}", value.key, value.name);
            }
            assert!(!remove(&scratch).unwrap(), "nothing is left to remove");
        });
        unsafe {
            let _ = RegDeleteTreeW(HKEY_CURRENT_USER, &windows::core::HSTRING::from(&scratch));
            // Only when no other test still uses it.
            let _ = windows::Win32::System::Registry::RegDeleteKeyW(
                HKEY_CURRENT_USER,
                windows::core::w!(r"Software\OxideTests"),
            );
        }
        if let Err(panic) = result {
            std::panic::resume_unwind(panic);
        }
    }
}
