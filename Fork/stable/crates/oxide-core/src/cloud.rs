//! Where an install keeps the address of its cloud feed and its token: `stable\cloud-feed.json`, with the token
//! encrypted with DPAPI, so that only this Windows user on this PC can read it. Each install has its own, so a test
//! install never uses the real one's token.

use crate::layout::Layout;
use crate::{Error, Result, files};
use base64::Engine;
use base64::engine::general_purpose::STANDARD;
use serde::{Deserialize, Serialize};

#[derive(Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
struct Stored {
    url: String,
    /// The token, encrypted with DPAPI, in base64.
    protected_token: String,
}

pub struct CloudFeedSettings {
    pub url: String,
    pub token: String,
}

pub fn settings_file(layout: &Layout) -> std::path::PathBuf {
    layout.stable().join("cloud-feed.json")
}

pub fn save(layout: &Layout, url: &str, token: &str) -> Result<()> {
    crate::http::parse_url(url)?;
    let protected = crate::win::protect(token.as_bytes())?;
    let stored = Stored {
        url: url.to_owned(),
        protected_token: STANDARD.encode(protected),
    };
    files::write_json_atomic(&settings_file(layout), &stored)
}

/// The install's cloud feed, or `None` when it has none.
pub fn load(layout: &Layout) -> Result<Option<CloudFeedSettings>> {
    let Some(stored) = files::read_json::<Stored>(&settings_file(layout))? else {
        return Ok(None);
    };
    let protected = STANDARD
        .decode(stored.protected_token.trim())
        .map_err(|_| Error::new("the stored feed token is not base64"))?;
    let token = String::from_utf8(crate::win::unprotect(&protected)?)
        .map_err(|_| Error::new("the stored feed token is not text"))?;
    Ok(Some(CloudFeedSettings { url: stored.url, token }))
}

pub fn remove(layout: &Layout) -> Result<()> {
    match std::fs::remove_file(settings_file(layout)) {
        Ok(()) => Ok(()),
        Err(error) if error.kind() == std::io::ErrorKind::NotFound => Ok(()),
        Err(error) => Err(error.into()),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn keeps_the_token_encrypted() {
        let folder = std::env::temp_dir().join(format!("oxide-core-test-cloud-{}", files::random_suffix()));
        let layout = Layout::new(&folder);
        assert!(load(&layout).unwrap().is_none());
        save(&layout, "https://feed.example/", "a-secret-token-0123456789").unwrap();
        let text = std::fs::read_to_string(settings_file(&layout)).unwrap();
        assert!(!text.contains("a-secret-token"), "the token is never stored as it is");
        let settings = load(&layout).unwrap().unwrap();
        assert_eq!(
            (settings.url.as_str(), settings.token.as_str()),
            ("https://feed.example/", "a-secret-token-0123456789")
        );
        assert!(
            save(&layout, "http://example.org/", "token").is_err(),
            "plain HTTP to another machine is refused"
        );
        remove(&layout).unwrap();
        assert!(load(&layout).unwrap().is_none());
        std::fs::remove_dir_all(folder).unwrap();
    }
}
