//! oxide-release, the publishing PC's tool for Oxide releases. Fork\stable\ship.ps1 runs it; see Fork/stable/README.md.
//!
//! ```text
//! oxide-release keygen [--key-dir DIR] [--trusted FILE]
//! oxide-release public-key [--key-dir DIR]
//! oxide-release pack --build DIR --launcher EXE --ca-bundle FILE --out ZIP [--icon FILE]... [--license NAME=FILE]...
//!                    [--licenses-from DIR]
//! oxide-release publish-local --package ZIP --commit SHA --branch NAME [--dirty] [--notes-file FILE]
//!                    [--version-file FILE] [--root DIR] [--key-dir DIR]
//! oxide-release install [--root DIR] [--id ID] [--no-shortcuts] [--no-launch]
//! oxide-release verify [--root DIR] [--id ID]
//! oxide-release status [--root DIR]
//! oxide-release roll-back [--root DIR]
//! oxide-release unregister
//! oxide-release publish-r2 --wrangler-config FILE [--root DIR] [--id ID]
//! oxide-release feed-token --label NAME --wrangler-config FILE [--revoke] [--store-locally --feed-url URL [--checkin-url URL]]
//! oxide-release checkin-url (--set URL | --clear) [--root DIR]
//! ```

#[cfg(windows)]
mod cloud;
#[cfg(windows)]
mod commands;

#[cfg(windows)]
fn main() {
    let arguments: Vec<String> = std::env::args().skip(1).collect();
    match commands::run(&arguments) {
        Ok(()) => {}
        Err(error) => {
            eprintln!("oxide-release: {error}");
            std::process::exit(1);
        }
    }
}

#[cfg(not(windows))]
fn main() {
    eprintln!("oxide-release runs on Windows only.");
    std::process::exit(1);
}
