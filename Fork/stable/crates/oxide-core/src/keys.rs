//! The Ed25519 keys releases are signed with. Only public keys are compiled in; the private key stays on the publishing
//! PC, encrypted for the user who made it (see `win::protect`).

use crate::{Error, Result, fail};
use base64::Engine;
use base64::engine::general_purpose::STANDARD;
pub use ed25519_dalek::{SigningKey, VerifyingKey};

/// `Fork/stable/keys/trusted.pub`, as it was when this program was built.
pub const COMPILED_IN_KEYS: &str = include_str!("../../../keys/trusted.pub");

/// The keys of a `trusted.pub` text: one base64 key per line, each followed by an optional comment. Lines that are
/// empty or start with `#` are ignored; any other line must hold a valid key.
pub fn parse_public_keys(text: &str) -> Result<Vec<VerifyingKey>> {
    let mut keys = Vec::new();
    for (index, line) in text.lines().enumerate() {
        let line = line.trim();
        if line.is_empty() || line.starts_with('#') {
            continue;
        }
        let encoded = line.split_whitespace().next().unwrap_or_default();
        let key = parse_public_key(encoded).map_err(|error| Error::new(format!("line {}: {error}", index + 1)))?;
        keys.push(key);
    }
    Ok(keys)
}

pub fn parse_public_key(encoded: &str) -> Result<VerifyingKey> {
    let bytes = STANDARD
        .decode(encoded.trim())
        .map_err(|error| Error::new(format!("not base64: {error}")))?;
    let Ok(bytes) = <[u8; 32]>::try_from(bytes.as_slice()) else {
        fail!("an Ed25519 public key has 32 bytes, not {}", bytes.len());
    };
    VerifyingKey::from_bytes(&bytes).map_err(|_| Error::new("not a valid Ed25519 public key"))
}

pub fn encode_public_key(key: &VerifyingKey) -> String {
    STANDARD.encode(key.as_bytes())
}

/// The keys this program trusts: those compiled in, and in a debug build (as the tests use) also the ones in the file
/// that `OXIDE_TEST_TRUSTED_KEYS` names. A release build never reads that variable.
pub fn trusted_keys() -> Result<Vec<VerifyingKey>> {
    let keys = parse_public_keys(COMPILED_IN_KEYS)?;
    #[cfg(debug_assertions)]
    let keys = {
        let mut keys = keys;
        if let Some(path) = std::env::var_os("OXIDE_TEST_TRUSTED_KEYS") {
            let text = std::fs::read_to_string(&path)
                .map_err(|error| Error::new(format!("OXIDE_TEST_TRUSTED_KEYS: {error}")))?;
            keys.extend(parse_public_keys(&text)?);
        }
        keys
    };
    Ok(keys)
}

pub fn generate_signing_key() -> SigningKey {
    let mut seed = [0u8; 32];
    getrandom::fill(&mut seed).expect("the system has no source of random numbers");
    SigningKey::from_bytes(&seed)
}

pub fn signing_key_from_seed(seed: &[u8]) -> Result<SigningKey> {
    let Ok(seed) = <[u8; 32]>::try_from(seed) else {
        fail!("an Ed25519 private key has 32 bytes, not {}", seed.len());
    };
    Ok(SigningKey::from_bytes(&seed))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn round_trips_keys_and_skips_comments() {
        let key = generate_signing_key().verifying_key();
        let text = format!("# comment\n\n{}  publishing PC\n", encode_public_key(&key));
        assert_eq!(parse_public_keys(&text).unwrap(), vec![key]);
        assert!(parse_public_keys("not-a-key\n").is_err());
        assert!(parse_public_keys(&format!("{}\n", STANDARD.encode([1u8; 31]))).is_err());
    }

    #[test]
    fn the_compiled_in_file_parses() {
        parse_public_keys(COMPILED_IN_KEYS).unwrap();
    }
}
