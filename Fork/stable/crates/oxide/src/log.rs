//! The launcher's log, `stable\logs\oxide.log`, kept to two files of at most 2 MB.

use std::fs::{self, File, OpenOptions};
use std::io::Write;
use std::path::Path;
use std::sync::{Mutex, OnceLock};
use std::time::{SystemTime, UNIX_EPOCH};

static LOG: OnceLock<Mutex<Option<File>>> = OnceLock::new();

const MAXIMUM_SIZE: u64 = 2 << 20;

/// Opens the log in `folder`, first moving a full one aside as `oxide.previous.log`.
pub fn init(folder: &Path) {
    let _ = fs::create_dir_all(folder);
    let path = folder.join("oxide.log");
    if fs::metadata(&path).is_ok_and(|metadata| metadata.len() > MAXIMUM_SIZE) {
        let _ = fs::rename(&path, folder.join("oxide.previous.log"));
    }
    let file = OpenOptions::new().create(true).append(true).open(&path).ok();
    let _ = LOG.set(Mutex::new(file));
}

fn timestamp() -> String {
    let now = SystemTime::now();
    let milliseconds = now
        .duration_since(UNIX_EPOCH)
        .map(|duration| duration.subsec_millis())
        .unwrap_or(0);
    let text = oxide_core::time::Utc::from_system_time(now).rfc3339();
    format!("{}.{milliseconds:03}Z", text.trim_end_matches('Z'))
}

pub fn write(level: &str, message: &str) {
    let line = format!("{} [{}] {level} {message}\n", timestamp(), std::process::id());
    if let Some(lock) = LOG.get()
        && let Ok(mut file) = lock.lock()
        && let Some(file) = file.as_mut()
    {
        let _ = file.write_all(line.as_bytes());
    }
    #[cfg(debug_assertions)]
    eprint!("{line}");
}

macro_rules! info {
    ($($argument:tt)*) => { $crate::log::write("info", &format!($($argument)*)) };
}

macro_rules! warning {
    ($($argument:tt)*) => { $crate::log::write("warn", &format!($($argument)*)) };
}

macro_rules! error {
    ($($argument:tt)*) => { $crate::log::write("error", &format!($($argument)*)) };
}

pub(crate) use {error, info, warning};
