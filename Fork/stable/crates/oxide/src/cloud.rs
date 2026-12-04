//! The cloud feed: the same files as the local feed, served by the Worker in Fork/stable/worker from a private R2
//! bucket to PCs that hold a token. The launcher reads it only when Credential Manager holds its address and token,
//! which `oxide-release feed-token --store-locally` puts there.

use crate::log::info;
use oxide_core::http::Client;
use oxide_core::layout::Layout;
use oxide_core::manifest::{MANIFEST_FILE_NAME, Manifest, PACKAGE_FILE_NAME, SIGNATURE_FILE_NAME, is_valid_release_id};
use oxide_core::{Context, Error, Result, fail, files};
use std::fs::{self, OpenOptions};
use std::io::Write;
use std::path::PathBuf;
use std::time::Duration;

pub const URL_CREDENTIAL: &str = "Oxide/Updates/feed-url";
pub const TOKEN_CREDENTIAL: &str = "Oxide/Updates/feed-token";

pub struct CloudFeed {
    base: String,
    token: String,
    client: Client,
    latest_etag: Option<String>,
    latest_id: Option<String>,
}

#[derive(serde::Deserialize)]
struct LatestPointer {
    id: String,
}

impl CloudFeed {
    /// The cloud feed this PC is set up for, if any. A debug build, as the tests run, can be pointed at a test feed
    /// with `OXIDE_TEST_CLOUD_FEED=<url> <token>` instead.
    pub fn configured() -> Result<Option<Self>> {
        #[cfg(debug_assertions)]
        if let Ok(value) = std::env::var("OXIDE_TEST_CLOUD_FEED")
            && let Some((url, token)) = value.split_once(' ')
        {
            return Self::new(url, token).map(Some);
        }
        let (Some(url), Some(token)) = (
            oxide_core::win::read_credential(URL_CREDENTIAL)?,
            oxide_core::win::read_credential(TOKEN_CREDENTIAL)?,
        ) else {
            return Ok(None);
        };
        Self::new(&url, &token).map(Some)
    }

    fn new(url: &str, token: &str) -> Result<Self> {
        oxide_core::http::parse_url(url)?;
        Ok(Self {
            base: url.trim_end_matches('/').to_owned(),
            token: token.to_owned(),
            client: Client::new()?,
            latest_etag: None,
            latest_id: None,
        })
    }

    fn url(&self, key: &str) -> String {
        format!("{}/{key}", self.base)
    }

    fn authorization(&self) -> String {
        format!("Bearer {}", self.token)
    }

    fn check_status(status: u32, what: &str) -> Result<()> {
        match status {
            200 | 206 | 304 => Ok(()),
            401 => fail!("the cloud feed refused this PC's token"),
            404 => fail!("the cloud feed has no {what}"),
            other => fail!("the cloud feed answered {other} for {what}"),
        }
    }

    /// The id of the newest release, asking the feed only whether `latest.json` changed since it was last read.
    pub fn latest_id(&mut self) -> Result<Option<String>> {
        let authorization = self.authorization();
        let mut headers = vec![("Authorization", authorization.as_str())];
        let etag = self.latest_etag.clone();
        if let Some(etag) = &etag {
            headers.push(("If-None-Match", etag.as_str()));
        }
        let (response, body) = self.client.get_bytes(&self.url("latest.json"), &headers)?;
        match response.status {
            304 => return Ok(self.latest_id.clone()),
            404 => return Ok(None),
            status => Self::check_status(status, "latest.json")?,
        }
        let pointer: LatestPointer = serde_json::from_slice(files::without_byte_order_mark(&body))?;
        if !is_valid_release_id(&pointer.id) {
            fail!("the cloud feed's latest.json names an invalid release id");
        }
        self.latest_etag = response.etag;
        self.latest_id = Some(pointer.id.clone());
        Ok(self.latest_id.clone())
    }

    /// The release's manifest bytes and signature, unchecked.
    pub fn release(&self, id: &str) -> Result<(Vec<u8>, String)> {
        let authorization = self.authorization();
        let headers = [("Authorization", authorization.as_str())];
        let (response, manifest) = self
            .client
            .get_bytes(&self.url(&format!("releases/{id}/{MANIFEST_FILE_NAME}")), &headers)?;
        Self::check_status(response.status, "manifest")?;
        let (response, signature) = self
            .client
            .get_bytes(&self.url(&format!("releases/{id}/{SIGNATURE_FILE_NAME}")), &headers)?;
        Self::check_status(response.status, "signature")?;
        let signature = String::from_utf8(signature).map_err(|_| Error::new("the signature is not text"))?;
        Ok((manifest, signature))
    }

    /// Downloads the release's package to `layout.pending()\<id>.download\oxide.zip`, picking up where an earlier
    /// attempt stopped, and keeps it only when it matches the signed manifest. Returns its path.
    pub fn download_package(
        &self,
        layout: &Layout,
        manifest: &Manifest,
        mut progress: impl FnMut(u64),
    ) -> Result<PathBuf> {
        let folder = layout.pending().join(format!("{}.download", manifest.id));
        fs::create_dir_all(&folder).context(format!("creating {}", folder.display()))?;
        let partial = folder.join(format!("{PACKAGE_FILE_NAME}.partial"));
        let complete = folder.join(PACKAGE_FILE_NAME);
        let url = self.url(&format!("releases/{}/{PACKAGE_FILE_NAME}", manifest.id));
        let authorization = self.authorization();
        let size = manifest.package.size;

        let mut attempt = 0;
        loop {
            let have = fs::metadata(&partial).map(|metadata| metadata.len()).unwrap_or(0);
            if have >= size {
                break;
            }
            let range = format!("bytes={have}-");
            let mut headers = vec![("Authorization", authorization.as_str())];
            if have > 0 {
                headers.push(("Range", range.as_str()));
            }
            let mut file = OpenOptions::new()
                .create(true)
                .append(true)
                .open(&partial)
                .context(format!("opening {}", partial.display()))?;
            let mut written = have;
            let result = self.client.get(&url, &headers, |block| {
                file.write_all(block)?;
                written += block.len() as u64;
                progress(written.min(size));
                Ok(())
            });
            drop(file);
            match result {
                Ok(response) if response.status == 206 || (response.status == 200 && have == 0) => {}
                Ok(response) if response.status == 200 => {
                    // The feed sent the whole file instead of the rest; keep what it sent from the start.
                    let bytes = fs::read(&partial)?;
                    fs::write(&partial, &bytes[have as usize..])?;
                }
                Ok(response) => Self::check_status(response.status, "package")?,
                Err(error) => {
                    attempt += 1;
                    if attempt >= 5 {
                        return Err(error);
                    }
                    info!(
                        "the download of release {} stopped ({error}); trying again",
                        manifest.id
                    );
                    std::thread::sleep(Duration::from_secs(3));
                }
            }
        }
        let (got_size, sha256) = files::sha256_file(&partial)?;
        if got_size != size || sha256 != manifest.package.sha256 {
            let _ = fs::remove_file(&partial);
            fail!(
                "the downloaded package of release {} does not match its manifest",
                manifest.id
            );
        }
        files::rename_with_retries(&partial, &complete).context(format!("naming {}", complete.display()))?;
        Ok(complete)
    }
}
