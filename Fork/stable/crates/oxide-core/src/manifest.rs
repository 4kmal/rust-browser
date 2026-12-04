//! A release is a package (`oxide.zip`) and a manifest that describes it, signed with Ed25519 over its exact bytes.
//! The manifest is checked before anything else of a release is read, and whatever fails a check is refused.

use crate::{Error, Result, fail, hex, time};
use base64::Engine;
use base64::engine::general_purpose::STANDARD;
use ed25519_dalek::{Signature, Signer, SigningKey, VerifyingKey};
use serde::{Deserialize, Serialize};

pub const SCHEMA: u32 = 1;
pub const PACKAGE_FILE_NAME: &str = "oxide.zip";
pub const MANIFEST_FILE_NAME: &str = "manifest.json";
pub const SIGNATURE_FILE_NAME: &str = "manifest.sig";

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Manifest {
    pub schema: u32,
    /// `YYYYMMDD-HHMMSS-<first 7 hex digits of the commit>`, in UTC; ids sort in the order releases were published.
    pub id: String,
    /// From `Fork/stable/VERSION`.
    pub product_version: String,
    /// The full commit the release was built from.
    pub commit: String,
    pub branch: String,
    /// Whether it was built with changes that were not committed.
    pub dirty: bool,
    pub published_at: String,
    pub notes: Vec<String>,
    pub package: PackageInfo,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct PackageInfo {
    pub name: String,
    pub size: u64,
    pub sha256: String,
}

pub const MAXIMUM_NOTES: usize = 200;
pub const MAXIMUM_NOTE_LENGTH: usize = 1000;

/// Whether the id has the form `YYYYMMDD-HHMMSS-abcdef1`.
pub fn is_valid_release_id(id: &str) -> bool {
    let bytes = id.as_bytes();
    bytes.len() == 23
        && bytes[..8].iter().all(u8::is_ascii_digit)
        && bytes[8] == b'-'
        && bytes[9..15].iter().all(u8::is_ascii_digit)
        && bytes[15] == b'-'
        && hex::is_lowercase_hex(&id[16..], 7..=7)
}

pub fn release_id(published: &time::Utc, commit: &str) -> String {
    format!("{}-{}", published.compact(), &commit[..7.min(commit.len())])
}

fn is_valid_product_version(version: &str) -> bool {
    let parts: Vec<&str> = version.split('.').collect();
    version.len() <= 32
        && (1..=4).contains(&parts.len())
        && parts
            .iter()
            .all(|part| !part.is_empty() && part.len() <= 6 && part.bytes().all(|byte| byte.is_ascii_digit()))
}

fn is_plain_text(text: &str, maximum_length: usize) -> bool {
    text.chars().count() <= maximum_length && !text.chars().any(char::is_control)
}

fn is_valid_package_name(name: &str) -> bool {
    let Some(stem) = name.strip_suffix(".zip") else {
        return false;
    };
    !stem.is_empty()
        && stem.len() <= 64
        && stem
            .bytes()
            .all(|byte| byte.is_ascii_lowercase() || byte.is_ascii_digit() || b"._-".contains(&byte))
        && !stem.starts_with('.')
}

impl Manifest {
    /// Checks every field, and that the id agrees with the commit and the time the release was published.
    pub fn validate(&self) -> Result<()> {
        if self.schema != SCHEMA {
            fail!(
                "the manifest has schema {}, and this program reads schema {SCHEMA}",
                self.schema
            );
        }
        if !is_valid_release_id(&self.id) {
            fail!(
                "the release id {:?} does not have the form YYYYMMDD-HHMMSS-abcdef1",
                self.id
            );
        }
        if !is_valid_product_version(&self.product_version) {
            fail!(
                "the product version {:?} is not a plain version number",
                self.product_version
            );
        }
        if !hex::is_lowercase_hex(&self.commit, 7..=64) {
            fail!("the commit {:?} is not lowercase hexadecimal", self.commit);
        }
        if !self.id.ends_with(&self.commit[..7]) {
            fail!(
                "the release id {} does not end with its commit {}",
                self.id,
                &self.commit[..7]
            );
        }
        if self.branch.is_empty() || !is_plain_text(&self.branch, 255) {
            fail!("the branch name is empty, too long or has control characters");
        }
        if !time::is_rfc3339_utc(&self.published_at) {
            fail!(
                "the publication time {:?} is not a UTC time like 2026-12-04T09:30:05Z",
                self.published_at
            );
        }
        let compact_time = self.published_at.replace(['-', ':'], "").replace('T', "-");
        if !compact_time.starts_with(&self.id[..15]) {
            fail!(
                "the release id {} does not start with its publication time {}",
                self.id,
                self.published_at
            );
        }
        if self.notes.len() > MAXIMUM_NOTES || !self.notes.iter().all(|note| is_plain_text(note, MAXIMUM_NOTE_LENGTH)) {
            fail!("the notes are too many, too long or have control characters");
        }
        if !is_valid_package_name(&self.package.name) {
            fail!("the package name {:?} is not a plain .zip name", self.package.name);
        }
        if self.package.size == 0 || !hex::is_lowercase_hex(&self.package.sha256, 64..=64) {
            fail!("the package's size or SHA-256 is missing");
        }
        Ok(())
    }

    /// The bytes that are signed and published: pretty JSON with a final newline.
    pub fn to_bytes(&self) -> Result<Vec<u8>> {
        self.validate()?;
        crate::files::to_json_bytes(self)
    }

    pub fn short_commit(&self) -> &str {
        &self.commit[..7]
    }
}

/// The text of a `manifest.sig`: the 64-byte signature in base64, and a newline.
pub fn sign(manifest_bytes: &[u8], key: &SigningKey) -> String {
    format!("{}\n", STANDARD.encode(key.sign(manifest_bytes).to_bytes()))
}

/// Parses the manifest, but only after one of the trusted keys has verified its signature.
pub fn verify(manifest_bytes: &[u8], signature_text: &str, trusted: &[VerifyingKey]) -> Result<Manifest> {
    if trusted.is_empty() {
        fail!("this program trusts no signing key, so it accepts no release");
    }
    let signature_bytes = STANDARD
        .decode(signature_text.trim())
        .map_err(|_| Error::new("the signature is not base64"))?;
    let Ok(signature_bytes) = <[u8; 64]>::try_from(signature_bytes.as_slice()) else {
        fail!("an Ed25519 signature has 64 bytes, not {}", signature_bytes.len());
    };
    let signature = Signature::from_bytes(&signature_bytes);
    if !trusted
        .iter()
        .any(|key| key.verify_strict(manifest_bytes, &signature).is_ok())
    {
        fail!("no trusted key signed this manifest");
    }
    let manifest: Manifest = serde_json::from_slice(crate::files::without_byte_order_mark(manifest_bytes))?;
    manifest.validate()?;
    Ok(manifest)
}

#[cfg(test)]
pub(crate) mod tests {
    use super::*;
    use crate::keys::generate_signing_key;

    pub fn sample(published: time::Utc, commit: &str) -> Manifest {
        Manifest {
            schema: SCHEMA,
            id: release_id(&published, commit),
            product_version: "0.1.0".into(),
            commit: commit.into(),
            branch: "windows-perf".into(),
            dirty: false,
            published_at: published.rfc3339(),
            notes: vec!["Compositor: Wait for a late frame's copies".into()],
            package: PackageInfo {
                name: PACKAGE_FILE_NAME.into(),
                size: 5,
                sha256: "0".repeat(64),
            },
        }
    }

    fn sample_now() -> Manifest {
        sample(
            time::Utc::from_unix_seconds(1_796_376_605),
            "227cc7575fe0123456789abcdef0123456789abc",
        )
    }

    #[test]
    fn accepts_what_a_trusted_key_signed() {
        let key = generate_signing_key();
        let manifest = sample_now();
        assert_eq!(manifest.id, "20261204-093005-227cc75");
        let bytes = manifest.to_bytes().unwrap();
        let signature = sign(&bytes, &key);
        assert_eq!(verify(&bytes, &signature, &[key.verifying_key()]).unwrap(), manifest);
    }

    #[test]
    fn refuses_tampering_unknown_keys_and_no_keys() {
        let key = generate_signing_key();
        let bytes = sample_now().to_bytes().unwrap();
        let signature = sign(&bytes, &key);

        let mut tampered = bytes.clone();
        let position = tampered.iter().position(|&byte| byte == b'5').unwrap();
        tampered[position] = b'6';
        assert!(verify(&tampered, &signature, &[key.verifying_key()]).is_err());

        let stranger = generate_signing_key();
        assert!(verify(&bytes, &signature, &[stranger.verifying_key()]).is_err());
        assert!(verify(&bytes, &signature, &[stranger.verifying_key(), key.verifying_key()]).is_ok());
        assert!(verify(&bytes, &signature, &[]).is_err());
        assert!(verify(&bytes, "not base64!", &[key.verifying_key()]).is_err());
    }

    #[test]
    fn refuses_manifests_that_disagree_with_themselves() {
        let mut manifest = sample_now();
        manifest.id = "20261204-093006-227cc75".into();
        assert!(manifest.validate().is_err(), "the id must match the publication time");

        let mut manifest = sample_now();
        manifest.id = "20261204-093005-1234567".into();
        assert!(manifest.validate().is_err(), "the id must match the commit");

        let mut manifest = sample_now();
        manifest.package.name = "../oxide.zip".into();
        assert!(manifest.validate().is_err());

        let mut manifest = sample_now();
        manifest.notes = vec!["line\nbreak".into()];
        assert!(manifest.validate().is_err());

        let mut manifest = sample_now();
        manifest.schema = 2;
        assert!(manifest.validate().is_err());

        let mut manifest = sample_now();
        manifest.product_version = "0.1.0-beta".into();
        assert!(manifest.validate().is_err());
    }

    #[test]
    fn checks_release_ids() {
        assert!(is_valid_release_id("20261204-093005-227cc75"));
        assert!(!is_valid_release_id("20261204-093005-227CC75"));
        assert!(!is_valid_release_id("20261204_093005-227cc75"));
        assert!(!is_valid_release_id("..\\20261204-093005-2"));
    }
}
