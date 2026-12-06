#![warn(rust_2018_idioms)]
#![allow(dead_code)]
// The browser's addition: its build makes an error of every warning in code that is not fetched from the registry,
// and this copy is to stay as close to the crate as it can.
#![allow(warnings)]

pub mod config;
pub mod conn;
mod error;
pub mod message;

pub use error::Error;
