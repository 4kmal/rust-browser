//! The small JSON files in `stable\`. Each has one writer:
//!
//! | File | Written by | Read by |
//! |---|---|---|
//! | `current.json`, `previous.json`, `skipped.json` | launcher, release tool | launcher, release tool |
//! | `status.json` | launcher | browser |
//! | `prefs.json`, `browser.json` | browser | launcher |
//!
//! The browser reads these with Qt's JSON reader (UI/Qt/StableChannel.cpp), so their fields only ever get added.

use crate::manifest::Manifest;
use serde::{Deserialize, Serialize};

/// `current.json` and `previous.json`.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct InstalledRecord {
    pub id: String,
    pub installed_at: String,
    /// Whether this build has shown its first window once. Until then, a failed start rolls it back by itself.
    #[serde(default)]
    pub verified: bool,
}

/// `skipped.json`: releases that were rolled back from, and are never offered again.
#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Skipped {
    #[serde(default)]
    pub skipped: Vec<String>,
}

/// `prefs.json`, the browser's answers to the launcher.
#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Prefs {
    /// The release whose notice the user put off with "Later".
    #[serde(default)]
    pub later_for: Option<String>,
    /// The notice the user has already seen and closed.
    #[serde(default)]
    pub seen_notice: Option<String>,
}

/// `browser.json`, which the browser writes once its first window is up.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct BrowserRecord {
    pub pid: u32,
}

/// What the browser shows of a release.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct ReleaseSummary {
    pub id: String,
    pub product_version: String,
    pub commit: String,
    pub branch: String,
    pub dirty: bool,
    pub published_at: String,
    pub notes: Vec<String>,
}

impl From<&Manifest> for ReleaseSummary {
    fn from(manifest: &Manifest) -> Self {
        Self {
            id: manifest.id.clone(),
            product_version: manifest.product_version.clone(),
            commit: manifest.commit.clone(),
            branch: manifest.branch.clone(),
            dirty: manifest.dirty,
            published_at: manifest.published_at.clone(),
            notes: manifest.notes.clone(),
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub enum UpdateState {
    /// Nothing newer than the running build.
    Idle,
    /// A newer release is being copied, checked and unpacked.
    Staging,
    /// A newer release is installed beside the running one and waits for "Restart to update".
    Ready,
    /// The last check or staging failed; `error` says why.
    Error,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub enum NoticeKind {
    /// The launcher switched to a newer build on "Restart to update".
    Updated,
    /// The user rolled back to the previous build.
    RolledBack,
    /// A new build did not start, and the launcher went back to the previous one by itself.
    RolledBackAutomatically,
}

/// Something the browser tells the user once after a restart.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Notice {
    /// Unique to this notice, so that closing it is remembered (`Prefs::seen_notice`).
    pub id: String,
    pub kind: NoticeKind,
    pub from: Option<ReleaseSummary>,
    pub to: ReleaseSummary,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Progress {
    pub done: u64,
    pub total: u64,
}

/// `status.json`.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Status {
    pub schema: u32,
    pub launcher_pid: u32,
    pub browser_pid: Option<u32>,
    pub state: UpdateState,
    pub current: Option<ReleaseSummary>,
    pub previous: Option<ReleaseSummary>,
    pub ready: Option<ReleaseSummary>,
    pub progress: Option<Progress>,
    pub error: Option<String>,
    pub checked_at: Option<String>,
    pub notice: Option<Notice>,
    /// Whether the launcher also checks the cloud feed (a feed token is stored on this PC).
    #[serde(default)]
    pub cloud_feed: bool,
}

impl Status {
    pub fn new(launcher_pid: u32) -> Self {
        Self {
            schema: 1,
            launcher_pid,
            browser_pid: None,
            state: UpdateState::Idle,
            current: None,
            previous: None,
            ready: None,
            progress: None,
            error: None,
            checked_at: None,
            notice: None,
            cloud_feed: false,
        }
    }
}
