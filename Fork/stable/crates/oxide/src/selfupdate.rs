//! Each release carries the launcher it was built with (`versions\<id>\launcher\Oxide.exe`). At a cold start, before
//! any browser runs, the installed launcher replaces itself with that one when they differ, and starts again. It never
//! does so while it has a browser to look after: until the next cold start, launcher N runs browser N+1.

use crate::log::{info, warning};
use oxide_core::layout::Layout;
use oxide_core::win::start_detached;
use oxide_core::{Context, Result, files, install};
use std::ffi::OsString;
use std::path::Path;

pub const AFTER_SELF_UPDATE: &str = "--after-self-update";

fn same_file(a: &Path, b: &Path) -> bool {
    match (a.canonicalize(), b.canonicalize()) {
        (Ok(a), Ok(b)) => a == b,
        _ => false,
    }
}

/// Returns whether the launcher was replaced and its successor started, in which case this one should end.
pub fn replace_if_needed(layout: &Layout, running: &Path, arguments: &[OsString]) -> Result<bool> {
    let installed = layout.launcher();
    if !same_file(running, &installed) {
        // A launcher started from elsewhere, as in tests, leaves the installed one alone.
        return Ok(false);
    }
    let Some(current) = install::read_current(layout)? else {
        return Ok(false);
    };
    let bundled = layout.launcher_in_version(&current.id);
    if !bundled.is_file() {
        return Ok(false);
    }
    let (bundled_size, bundled_sha256) = files::sha256_file(&bundled)?;
    let (_, installed_sha256) = files::sha256_file(&installed)?;
    if bundled_sha256 == installed_sha256 {
        return Ok(false);
    }

    info!("replacing the launcher with the one release {} came with", current.id);
    let app = layout.app();
    let incoming = app.join("Oxide.new.exe");
    let previous = app.join("Oxide.previous.exe");
    files::copy_verified(&bundled, &incoming, bundled_size, &bundled_sha256, |_| {})?;
    if previous.exists() && std::fs::remove_file(&previous).is_err() {
        // The previous launcher still runs, as the "previous build" shortcut's target may; keep it under another name.
        let aside = app.join(format!("Oxide.previous-{}.exe", files::random_suffix()));
        std::fs::rename(&previous, aside).context("moving the previous launcher aside")?;
    }
    // Windows lets a running program's file be renamed, though not replaced.
    std::fs::rename(&installed, &previous).context("moving the running launcher aside")?;
    if let Err(error) = std::fs::rename(&incoming, &installed) {
        let _ = std::fs::rename(&previous, &installed);
        return Err(oxide_core::Error::new(format!(
            "putting the new launcher in place: {error}"
        )));
    }

    let mut successor_arguments: Vec<OsString> = vec![AFTER_SELF_UPDATE.into()];
    successor_arguments.extend(arguments.iter().cloned());
    match start_detached(&installed, &successor_arguments, &layout.stable()) {
        Ok(pid) => {
            info!("the new launcher runs as pid {pid}");
            Ok(true)
        }
        Err(error) => {
            warning!("could not start the new launcher ({error}); going back to this one");
            let _ = std::fs::rename(&installed, &incoming);
            let _ = std::fs::rename(&previous, &installed);
            Ok(false)
        }
    }
}
