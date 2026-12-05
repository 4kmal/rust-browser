//! What Oxide's launcher and its release tool share: where the stable app keeps its files, what a release is and how
//! its signature is checked, how a release is packed, published to the local feed and installed, and the small JSON
//! files through which the launcher and the browser talk to each other.
//!
//! NB: This crate keeps no process-wide state. Both binaries link it, and the tree's lint for Rust crates that other
//!     crates depend on (Meta/Linters/check_rust_process_wide_state.py) asks for exactly that.

#[cfg(windows)]
pub mod cloud;
pub mod feed;
pub mod files;
pub mod hex;
#[cfg(windows)]
pub mod http;
pub mod install;
pub mod keys;
pub mod layout;
pub mod manifest;
pub mod package;
#[cfg(windows)]
pub mod registration;
pub mod state;
pub mod time;
#[cfg(windows)]
pub mod win;

use std::fmt;

/// An error with a message for the log or a dialog, built up with `context` as it travels outward.
#[derive(Debug)]
pub struct Error(String);

pub type Result<T> = std::result::Result<T, Error>;

impl Error {
    pub fn new(message: impl Into<String>) -> Self {
        Self(message.into())
    }

    pub fn message(&self) -> &str {
        &self.0
    }
}

impl fmt::Display for Error {
    fn fmt(&self, formatter: &mut fmt::Formatter<'_>) -> fmt::Result {
        formatter.write_str(&self.0)
    }
}

impl std::error::Error for Error {}

impl From<std::io::Error> for Error {
    fn from(error: std::io::Error) -> Self {
        Self(error.to_string())
    }
}

impl From<serde_json::Error> for Error {
    fn from(error: serde_json::Error) -> Self {
        Self(format!("invalid JSON: {error}"))
    }
}

impl From<zip::result::ZipError> for Error {
    fn from(error: zip::result::ZipError) -> Self {
        Self(format!("zip: {error}"))
    }
}

#[cfg(windows)]
impl From<windows::core::Error> for Error {
    fn from(error: windows::core::Error) -> Self {
        Self(format!("{} (0x{:08x})", error.message(), error.code().0))
    }
}

/// Prefixes an error with what was being done when it happened.
pub trait Context<T> {
    fn context(self, what: impl fmt::Display) -> Result<T>;
}

impl<T, E: fmt::Display> Context<T> for std::result::Result<T, E> {
    fn context(self, what: impl fmt::Display) -> Result<T> {
        self.map_err(|error| Error(format!("{what}: {error}")))
    }
}

/// Returns early with an error made from a format string.
#[macro_export]
macro_rules! fail {
    ($($argument:tt)*) => {
        return Err($crate::Error::new(format!($($argument)*)))
    };
}
