//! The local feed, a folder that "ship to stable" publishes releases to and the launcher watches:
//!
//! ```text
//! releases\<id>\oxide.zip, manifest.json, manifest.sig
//! releases.json    every release kept, newest first
//! latest.json      the newest release's manifest, byte for byte
//! ```
//!
//! A release folder is complete before it gets its name, and `releases.json` and `latest.json` are only replaced after
//! it, each whole, so a reader never finds a release that is not all there. The cloud feed has the same layout.

use crate::manifest::{self, MANIFEST_FILE_NAME, PACKAGE_FILE_NAME, SIGNATURE_FILE_NAME};
use crate::{Context, Result, fail, files};
use serde::{Deserialize, Serialize};
use std::fs;
use std::path::{Path, PathBuf};
use std::time::SystemTime;

#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct ReleaseIndex {
    pub schema: u32,
    pub releases: Vec<IndexEntry>,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct IndexEntry {
    pub id: String,
    pub published_at: String,
}

/// Only the id is read from `latest.json`; the release's own signed manifest is what gets checked.
#[derive(Deserialize)]
struct LatestPointer {
    id: String,
}

pub struct LocalFeed {
    folder: PathBuf,
}

/// How many releases a feed keeps, besides the ones installed on this PC.
pub const RELEASES_KEPT: usize = 5;

impl LocalFeed {
    pub fn new(folder: impl Into<PathBuf>) -> Self {
        Self { folder: folder.into() }
    }

    pub fn folder(&self) -> &Path {
        &self.folder
    }

    pub fn releases_folder(&self) -> PathBuf {
        self.folder.join("releases")
    }

    pub fn release_folder(&self, id: &str) -> PathBuf {
        self.releases_folder().join(id)
    }

    pub fn package(&self, id: &str) -> PathBuf {
        self.release_folder(id).join(PACKAGE_FILE_NAME)
    }

    pub fn latest_file(&self) -> PathBuf {
        self.folder.join("latest.json")
    }

    pub fn index_file(&self) -> PathBuf {
        self.folder.join("releases.json")
    }

    /// When `latest.json` last changed, which is all the launcher looks at between checks.
    pub fn latest_modified(&self) -> Option<SystemTime> {
        fs::metadata(self.latest_file())
            .and_then(|metadata| metadata.modified())
            .ok()
    }

    /// The id of the newest release, or `None` while nothing has been published.
    pub fn latest_id(&self) -> Result<Option<String>> {
        let Some(pointer) = files::read_json::<LatestPointer>(&self.latest_file())? else {
            return Ok(None);
        };
        if !manifest::is_valid_release_id(&pointer.id) {
            fail!("latest.json names an invalid release id {:?}", pointer.id);
        }
        Ok(Some(pointer.id))
    }

    /// The release's manifest bytes and signature, unchecked.
    pub fn read_release(&self, id: &str) -> Result<(Vec<u8>, String)> {
        if !manifest::is_valid_release_id(id) {
            fail!("invalid release id {id:?}");
        }
        let folder = self.release_folder(id);
        let manifest = fs::read(folder.join(MANIFEST_FILE_NAME)).context(format!("reading release {id}'s manifest"))?;
        let signature = fs::read_to_string(folder.join(SIGNATURE_FILE_NAME))
            .context(format!("reading release {id}'s signature"))?;
        Ok((manifest, signature))
    }

    pub fn index(&self) -> Result<ReleaseIndex> {
        Ok(files::read_json(&self.index_file())?.unwrap_or(ReleaseIndex {
            schema: 1,
            releases: Vec::new(),
        }))
    }

    /// Publishes a release whose manifest bytes and signature are already made, then prunes the feed down to the
    /// newest releases and those in `keep`.
    pub fn publish(
        &self,
        manifest: &manifest::Manifest,
        manifest_bytes: &[u8],
        signature: &str,
        package: &Path,
        keep: &[String],
    ) -> Result<()> {
        let id = &manifest.id;
        let destination = self.release_folder(id);
        if destination.exists() {
            fail!("release {id} is already in the feed");
        }
        let releases = self.releases_folder();
        fs::create_dir_all(&releases).context(format!("creating {}", releases.display()))?;

        // 1. The release folder, complete before it gets its name.
        let partial = releases.join(format!(".{id}.partial-{}", files::random_suffix()));
        let result = (|| -> Result<()> {
            fs::create_dir(&partial)?;
            files::copy_verified(
                package,
                &partial.join(PACKAGE_FILE_NAME),
                manifest.package.size,
                &manifest.package.sha256,
                |_| {},
            )?;
            fs::write(partial.join(MANIFEST_FILE_NAME), manifest_bytes)?;
            fs::write(partial.join(SIGNATURE_FILE_NAME), signature)?;
            files::rename_with_retries(&partial, &destination).context(format!("naming {}", destination.display()))
        })();
        if let Err(error) = result {
            let _ = files::remove_dir_all_with_retries(&partial);
            return Err(error);
        }

        // 2. The index, newest first.
        let mut index = self.index()?;
        index.schema = 1;
        index.releases.retain(|entry| &entry.id != id);
        index.releases.push(IndexEntry {
            id: id.clone(),
            published_at: manifest.published_at.clone(),
        });
        index.releases.sort_by(|a, b| b.id.cmp(&a.id));
        files::write_json_atomic(&self.index_file(), &index)?;

        // 3. What the launcher watches, last.
        if index.releases.first().is_some_and(|newest| &newest.id == id) {
            files::write_atomic(&self.latest_file(), manifest_bytes)?;
        }

        self.prune(RELEASES_KEPT, keep)?;
        Ok(())
    }

    /// Removes all but the `newest` releases and those in `keep`, from the index first and then from the disk.
    /// Returns the ids removed.
    pub fn prune(&self, newest: usize, keep: &[String]) -> Result<Vec<String>> {
        let mut index = self.index()?;
        let latest = self.latest_id().ok().flatten();
        let mut kept = Vec::new();
        let mut removed = Vec::new();
        for (position, entry) in index.releases.iter().cloned().enumerate() {
            if position < newest || keep.contains(&entry.id) || latest.as_ref() == Some(&entry.id) {
                kept.push(entry);
            } else {
                removed.push(entry);
            }
        }
        if !removed.is_empty() {
            index.releases = kept;
            files::write_json_atomic(&self.index_file(), &index)?;
        }
        let mut removed_ids = Vec::new();
        for entry in removed {
            let _ = files::remove_dir_all_with_retries(&self.release_folder(&entry.id));
            removed_ids.push(entry.id);
        }
        // Folders of publishes that were cut short.
        if let Ok(entries) = fs::read_dir(self.releases_folder()) {
            for entry in entries.flatten() {
                let name = entry.file_name().to_string_lossy().into_owned();
                if name.starts_with('.') && name.contains(".partial-") {
                    let old_enough = entry
                        .metadata()
                        .and_then(|metadata| metadata.modified())
                        .is_ok_and(|modified| modified.elapsed().is_ok_and(|age| age.as_secs() > 3600));
                    if old_enough {
                        let _ = files::remove_dir_all_with_retries(&entry.path());
                    }
                }
            }
        }
        Ok(removed_ids)
    }
}

#[cfg(test)]
pub(crate) mod tests {
    use super::*;
    use crate::keys::generate_signing_key;
    use crate::manifest::{Manifest, PackageInfo, SCHEMA, release_id, sign, verify};
    use crate::time::Utc;
    use ed25519_dalek::SigningKey;

    pub fn scratch(name: &str) -> PathBuf {
        let path = std::env::temp_dir().join(format!("oxide-core-test-{name}-{}", files::random_suffix()));
        fs::create_dir_all(&path).unwrap();
        path
    }

    /// Publishes a release whose package is the given file, as of the given second.
    pub fn publish_sample(
        feed: &LocalFeed,
        key: &SigningKey,
        package: &Path,
        second: i64,
        keep: &[String],
    ) -> Manifest {
        let published = Utc::from_unix_seconds(1_796_376_605 + second);
        let commit = format!("{:07x}0123456789abcdef0123456789abcdef0", 0xabc0000 + second);
        let (size, sha256) = files::sha256_file(package).unwrap();
        let manifest = Manifest {
            schema: SCHEMA,
            id: release_id(&published, &commit),
            product_version: "0.1.0".into(),
            commit,
            branch: "windows-perf".into(),
            dirty: false,
            published_at: published.rfc3339(),
            notes: vec![format!("Release {second}")],
            package: PackageInfo {
                name: PACKAGE_FILE_NAME.into(),
                size,
                sha256,
            },
        };
        let bytes = manifest.to_bytes().unwrap();
        feed.publish(&manifest, &bytes, &sign(&bytes, key), package, keep)
            .unwrap();
        manifest
    }

    #[test]
    fn publishes_in_order_and_prunes() {
        let folder = scratch("feed");
        let package = folder.join("package.zip");
        fs::write(&package, b"package").unwrap();
        let feed = LocalFeed::new(folder.join("feed"));
        let key = generate_signing_key();
        assert_eq!(feed.latest_id().unwrap(), None);

        let first = publish_sample(&feed, &key, &package, 0, &[]);
        assert_eq!(feed.latest_id().unwrap().as_deref(), Some(first.id.as_str()));
        let (bytes, signature) = feed.read_release(&first.id).unwrap();
        assert_eq!(verify(&bytes, &signature, &[key.verifying_key()]).unwrap(), first);
        assert_eq!(
            fs::read(feed.latest_file()).unwrap(),
            bytes,
            "latest.json is the newest manifest, byte for byte"
        );

        let mut published = vec![first.id.clone()];
        for second in 1..8 {
            published.push(publish_sample(&feed, &key, &package, second, &[first.id.clone()]).id);
        }
        let index: Vec<String> = feed
            .index()
            .unwrap()
            .releases
            .into_iter()
            .map(|entry| entry.id)
            .collect();
        assert_eq!(
            index.len(),
            RELEASES_KEPT + 1,
            "the five newest and the one kept: {index:?}"
        );
        assert_eq!(index[0], *published.last().unwrap());
        assert!(index.contains(&first.id));
        assert!(
            !feed.release_folder(&published[1]).exists(),
            "pruned releases leave the disk too"
        );
        assert!(feed.release_folder(&first.id).exists());
        assert!(
            feed.publish(&first, b"{}", "", &package, &[]).is_err(),
            "an id is published once"
        );
        fs::remove_dir_all(folder).unwrap();
    }

    #[test]
    fn refuses_a_package_that_does_not_match_its_manifest() {
        let folder = scratch("feed-mismatch");
        let package = folder.join("package.zip");
        fs::write(&package, b"package").unwrap();
        let feed = LocalFeed::new(folder.join("feed"));
        let key = generate_signing_key();
        let mut manifest = publish_sample(&feed, &key, &package, 0, &[]);
        manifest.id = release_id(&Utc::from_unix_seconds(1_796_376_700), &manifest.commit);
        manifest.published_at = Utc::from_unix_seconds(1_796_376_700).rfc3339();
        manifest.package.sha256 = "1".repeat(64);
        let bytes = manifest.to_bytes().unwrap();
        assert!(
            feed.publish(&manifest, &bytes, &sign(&bytes, &key), &package, &[])
                .is_err()
        );
        assert!(!feed.release_folder(&manifest.id).exists());
        let leftovers = fs::read_dir(feed.releases_folder()).unwrap().count();
        assert_eq!(leftovers, 1, "a failed publish leaves nothing behind");
        fs::remove_dir_all(folder).unwrap();
    }
}
