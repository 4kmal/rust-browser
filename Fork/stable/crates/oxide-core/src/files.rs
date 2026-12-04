//! Files that another process may read at any moment are replaced whole, never rewritten in place.

use crate::{Context, Result, fail, hex};
use serde::Serialize;
use serde::de::DeserializeOwned;
use sha2::{Digest, Sha256};
use std::fs::{self, File};
use std::io::{self, Read, Write};
use std::path::{Path, PathBuf};
use std::thread;
use std::time::Duration;

/// Eight random lowercase hex digits, to keep the names of temporary files and folders apart.
pub fn random_suffix() -> String {
    let mut bytes = [0u8; 4];
    getrandom::fill(&mut bytes).expect("the system has no source of random numbers");
    hex::encode(&bytes)
}

/// A sibling of the path to write to first, so that a reader never sees a half-written file.
pub fn temporary_sibling(path: &Path) -> PathBuf {
    let name = path
        .file_name()
        .map(|name| name.to_string_lossy().into_owned())
        .unwrap_or_default();
    path.with_file_name(format!(".{name}.{}-{}.tmp", std::process::id(), random_suffix()))
}

/// Renames, retrying for a moment while another process has the destination open. A reader that opened the file
/// without letting it be deleted (FILE_SHARE_DELETE) makes Windows refuse to replace it until the reader closes it.
pub fn rename_with_retries(from: &Path, to: &Path) -> io::Result<()> {
    let mut attempt = 0;
    loop {
        match fs::rename(from, to) {
            Ok(()) => return Ok(()),
            Err(error) if attempt < 40 && is_transient(&error) => {
                attempt += 1;
                thread::sleep(Duration::from_millis(25));
            }
            Err(error) => return Err(error),
        }
    }
}

fn is_transient(error: &io::Error) -> bool {
    // ERROR_ACCESS_DENIED (5) and ERROR_SHARING_VIOLATION (32) are what an open file gives.
    error.kind() == io::ErrorKind::PermissionDenied || matches!(error.raw_os_error(), Some(5 | 32))
}

/// Writes the bytes to a temporary sibling, flushes them to disk, then puts the file in place of the old one.
pub fn write_atomic(path: &Path, bytes: &[u8]) -> Result<()> {
    if let Some(parent) = path.parent() {
        fs::create_dir_all(parent).context(format!("creating {}", parent.display()))?;
    }
    let temporary = temporary_sibling(path);
    let result = (|| -> io::Result<()> {
        let mut file = File::create(&temporary)?;
        file.write_all(bytes)?;
        file.sync_all()?;
        drop(file);
        rename_with_retries(&temporary, path)
    })();
    if let Err(error) = result {
        let _ = fs::remove_file(&temporary);
        fail!("writing {}: {error}", path.display());
    }
    Ok(())
}

pub fn to_json_bytes<T: Serialize>(value: &T) -> Result<Vec<u8>> {
    let mut bytes = serde_json::to_vec_pretty(value)?;
    bytes.push(b'\n');
    Ok(bytes)
}

pub fn write_json_atomic<T: Serialize>(path: &Path, value: &T) -> Result<()> {
    write_atomic(path, &to_json_bytes(value)?)
}

/// The file's bytes, or `None` when there is no such file.
pub fn read_if_exists(path: &Path) -> Result<Option<Vec<u8>>> {
    match fs::read(path) {
        Ok(bytes) => Ok(Some(bytes)),
        Err(error) if error.kind() == io::ErrorKind::NotFound => Ok(None),
        Err(error) => fail!("reading {}: {error}", path.display()),
    }
}

/// Text that Windows PowerShell wrote may start with a byte-order mark, which JSON does not allow.
pub fn without_byte_order_mark(bytes: &[u8]) -> &[u8] {
    bytes.strip_prefix(b"\xef\xbb\xbf").unwrap_or(bytes)
}

/// The file's JSON, or `None` when there is no such file.
pub fn read_json<T: DeserializeOwned>(path: &Path) -> Result<Option<T>> {
    let Some(bytes) = read_if_exists(path)? else {
        return Ok(None);
    };
    let value =
        serde_json::from_slice(without_byte_order_mark(&bytes)).context(format!("reading {}", path.display()))?;
    Ok(Some(value))
}

/// The size and SHA-256 of what the reader gives, passing each block on to `sink` as it goes.
pub fn hash_stream(reader: &mut impl Read, mut sink: impl FnMut(&[u8]) -> io::Result<()>) -> io::Result<(u64, String)> {
    let mut hasher = Sha256::new();
    let mut buffer = vec![0u8; 1 << 20];
    let mut size = 0u64;
    loop {
        let count = reader.read(&mut buffer)?;
        if count == 0 {
            break;
        }
        hasher.update(&buffer[..count]);
        sink(&buffer[..count])?;
        size += count as u64;
    }
    Ok((size, hex::encode(&hasher.finalize())))
}

pub fn sha256_file(path: &Path) -> Result<(u64, String)> {
    let mut file = File::open(path).context(format!("opening {}", path.display()))?;
    hash_stream(&mut file, |_| Ok(())).context(format!("reading {}", path.display()))
}

pub fn sha256_bytes(bytes: &[u8]) -> String {
    hex::encode(&Sha256::digest(bytes))
}

/// Copies a file to `destination` while hashing it, and keeps the copy only when its size and SHA-256 are the ones
/// expected. `progress` is told how many bytes have been copied so far.
pub fn copy_verified(
    source: &Path,
    destination: &Path,
    expected_size: u64,
    expected_sha256: &str,
    mut progress: impl FnMut(u64),
) -> Result<()> {
    let mut input = File::open(source).context(format!("opening {}", source.display()))?;
    let length = input.metadata()?.len();
    if length != expected_size {
        fail!(
            "{} is {length} bytes, not the {expected_size} its manifest gives",
            source.display()
        );
    }
    if let Some(parent) = destination.parent() {
        fs::create_dir_all(parent)?;
    }
    let mut output = File::create(destination).context(format!("creating {}", destination.display()))?;
    let mut copied = 0u64;
    let result = hash_stream(&mut input, |block| {
        output.write_all(block)?;
        copied += block.len() as u64;
        progress(copied);
        Ok(())
    })
    .and_then(|hashed| output.sync_all().map(|()| hashed));
    drop(output);
    match result {
        Ok((size, sha256)) if size == expected_size && sha256 == expected_sha256 => Ok(()),
        Ok((size, sha256)) => {
            let _ = fs::remove_file(destination);
            fail!(
                "the copy of {} has {size} bytes and SHA-256 {sha256}, not the {expected_size} and {expected_sha256} \
                 its manifest gives",
                source.display()
            )
        }
        Err(error) => {
            let _ = fs::remove_file(destination);
            fail!("copying {} to {}: {error}", source.display(), destination.display())
        }
    }
}

/// Removes a folder and everything in it, retrying for a moment while a file in it is still open.
pub fn remove_dir_all_with_retries(path: &Path) -> io::Result<()> {
    let mut attempt = 0;
    loop {
        match fs::remove_dir_all(path) {
            Ok(()) => return Ok(()),
            Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(()),
            Err(error) if attempt < 10 && is_transient(&error) => {
                attempt += 1;
                thread::sleep(Duration::from_millis(100));
            }
            Err(error) => return Err(error),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    pub(crate) fn scratch(name: &str) -> PathBuf {
        let path = std::env::temp_dir().join(format!("oxide-core-test-{name}-{}", random_suffix()));
        fs::create_dir_all(&path).unwrap();
        path
    }

    #[test]
    fn replaces_files_whole_and_reads_json_with_a_byte_order_mark() {
        let folder = scratch("files");
        let path = folder.join("deep").join("value.json");
        write_json_atomic(&path, &serde_json::json!({ "a": 1 })).unwrap();
        write_json_atomic(&path, &serde_json::json!({ "a": 2 })).unwrap();
        let value: serde_json::Value = read_json(&path).unwrap().unwrap();
        assert_eq!(value["a"], 2);
        let leftovers: Vec<_> = fs::read_dir(path.parent().unwrap()).unwrap().collect();
        assert_eq!(leftovers.len(), 1, "temporary files must not stay behind");

        fs::write(&path, b"\xef\xbb\xbf{\"a\": 3}").unwrap();
        let value: serde_json::Value = read_json(&path).unwrap().unwrap();
        assert_eq!(value["a"], 3);
        assert!(
            read_json::<serde_json::Value>(&folder.join("missing.json"))
                .unwrap()
                .is_none()
        );
        fs::remove_dir_all(folder).unwrap();
    }

    #[test]
    fn keeps_only_copies_that_match() {
        let folder = scratch("copy");
        let source = folder.join("source.bin");
        fs::write(&source, b"hello").unwrap();
        let (size, sha256) = sha256_file(&source).unwrap();
        assert_eq!(size, 5);
        assert_eq!(
            sha256,
            "2cf24dba5fb0a30e26e83b2ac5b9e29e1b161e5c1fa7425e73043362938b9824"
        );

        let good = folder.join("good.bin");
        copy_verified(&source, &good, size, &sha256, |_| {}).unwrap();
        assert_eq!(fs::read(&good).unwrap(), b"hello");

        let bad = folder.join("bad.bin");
        let wrong_hash = "0".repeat(64);
        assert!(copy_verified(&source, &bad, size, &wrong_hash, |_| {}).is_err());
        assert!(!bad.exists(), "a copy that does not match must be removed");
        assert!(copy_verified(&source, &bad, size + 1, &sha256, |_| {}).is_err());
        fs::remove_dir_all(folder).unwrap();
    }
}
