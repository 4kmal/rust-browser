//! Oxide.exe, the stable app's launcher. The Start menu shortcut starts it, and it starts the browser of the release
//! that is current, stays its parent, installs newer releases beside it as they are published, and starts it again on
//! "Restart to update". See Fork/stable/README.md.

// A program with no console window of its own; the browser it starts gets a hidden one.
#![cfg_attr(windows, windows_subsystem = "windows")]

#[cfg(windows)]
mod app;
#[cfg(windows)]
mod browser;
#[cfg(windows)]
mod checkin;
#[cfg(windows)]
mod cloud;
#[cfg(windows)]
mod cmdline;
#[cfg(windows)]
mod forward;
#[cfg(windows)]
mod instance;
#[cfg(windows)]
mod log;
#[cfg(windows)]
mod selfupdate;
#[cfg(windows)]
mod shared;
#[cfg(windows)]
mod updater;

#[cfg(windows)]
fn main() {
    std::process::exit(app::main());
}

#[cfg(not(windows))]
fn main() {
    eprintln!("Oxide's launcher runs on Windows only.");
    std::process::exit(1);
}
