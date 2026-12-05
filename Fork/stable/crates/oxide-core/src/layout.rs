//! Where the stable app keeps everything, under one root (normally `%LOCALAPPDATA%\Programs\Oxide`):
//!
//! ```text
//! stable\app\Oxide.exe                    the launcher, which the shortcuts start
//! stable\app\versions\<id>\               one folder per installed release: bin\, share\, launcher\, release.json
//! stable\current.json, previous.json      which release runs, and which one "Roll back" returns to
//! stable\skipped.json                     releases never to offer again
//! stable\status.json                      written by the launcher, read by the browser
//! stable\prefs.json, browser.json         written by the browser, read by the launcher
//! stable\pending\, inbox\, logs\
//! feed\                                   the local feed that "ship to stable" publishes to
//! profile\                                the stable profile, apart from the dev builds' profiles
//! ```

use crate::{Context, Result, fail, hex};
use sha2::{Digest, Sha256};
use std::path::{Path, PathBuf};

/// Where an existing folder really is, when Windows redirects it into an MSIX package's storage
/// (`%LOCALAPPDATA%\Packages\<package>\LocalCache\…`).
pub fn redirection_of(path: &Path) -> Option<PathBuf> {
    let target = std::fs::canonicalize(path).ok()?;
    let text = target.to_string_lossy();
    let text = text.strip_prefix(r"\\?\").unwrap_or(&text).to_owned();
    let lower = text.to_lowercase();
    let nominal = std::path::absolute(path)
        .unwrap_or_else(|_| path.to_path_buf())
        .to_string_lossy()
        .to_lowercase();
    let redirected = lower.contains(r"\appdata\local\packages\")
        && lower.contains(r"\localcache\")
        && !nominal.contains(r"\appdata\local\packages\");
    redirected.then(|| PathBuf::from(text))
}

pub const LAUNCHER_FILE_NAME: &str = "Oxide.exe";
pub const BROWSER_FILE_NAME: &str = "ladybird.exe";
pub const DEFAULT_APP_USER_MODEL_ID: &str = "Oxide.Browser";

#[derive(Clone, Debug)]
pub struct Layout {
    root: PathBuf,
}

impl Layout {
    pub fn new(root: impl Into<PathBuf>) -> Self {
        Self { root: root.into() }
    }

    /// `%LOCALAPPDATA%\Programs\Oxide`, where Windows keeps apps installed for one user.
    ///
    /// NB: Not a folder of its own directly in `%LOCALAPPDATA%`: "ship to stable" and installs run from the Claude
    ///     desktop app, an MSIX package, and Windows redirects such a folder into that package's storage when a process
    ///     the app started makes it. The Oxide that the user starts would never see it. Folders that exist already, such
    ///     as `Programs`, are written in place.
    pub fn default_root() -> Option<PathBuf> {
        std::env::var_os("LOCALAPPDATA")
            .map(|local_app_data| PathBuf::from(local_app_data).join("Programs").join("Oxide"))
    }

    /// Makes the root, and refuses one that Windows redirected into the storage of an MSIX package (see `default_root`),
    /// which only the processes of that package would find. The processes that the Claude desktop app starts do not
    /// belong to its package themselves, so only where the folder really is tells.
    pub fn ensure_in_place(&self) -> Result<()> {
        let existed = self.root.exists();
        std::fs::create_dir_all(&self.root).context(format!("making {}", self.root.display()))?;
        if let Some(target) = redirection_of(&self.root) {
            if !existed {
                let _ = std::fs::remove_dir(&self.root);
            }
            fail!(
                "Windows redirects {} to {}, the storage of an MSIX package, where nothing outside that package finds \
                 it; use a folder that exists already, such as %LOCALAPPDATA%\\Programs (Fork/stable/README.md, \
                 \"Where things live\")",
                self.root.display(),
                target.display()
            );
        }
        Ok(())
    }

    /// The layout a launcher at `<root>\stable\app\Oxide.exe` belongs to.
    pub fn of_launcher(launcher: &Path) -> Option<Self> {
        let app = launcher.parent()?;
        let stable = app.parent()?;
        let root = stable.parent()?;
        let names_match =
            app.file_name()?.eq_ignore_ascii_case("app") && stable.file_name()?.eq_ignore_ascii_case("stable");
        names_match.then(|| Self::new(root))
    }

    pub fn root(&self) -> &Path {
        &self.root
    }

    pub fn stable(&self) -> PathBuf {
        self.root.join("stable")
    }

    pub fn app(&self) -> PathBuf {
        self.stable().join("app")
    }

    pub fn launcher(&self) -> PathBuf {
        self.app().join(LAUNCHER_FILE_NAME)
    }

    pub fn versions(&self) -> PathBuf {
        self.app().join("versions")
    }

    pub fn version(&self, id: &str) -> PathBuf {
        self.versions().join(id)
    }

    pub fn browser(&self, id: &str) -> PathBuf {
        self.version(id).join("bin").join(BROWSER_FILE_NAME)
    }

    /// The launcher that came with a release, which the installed one replaces itself with.
    pub fn launcher_in_version(&self, id: &str) -> PathBuf {
        self.version(id).join("launcher").join(LAUNCHER_FILE_NAME)
    }

    pub fn current_file(&self) -> PathBuf {
        self.stable().join("current.json")
    }

    pub fn previous_file(&self) -> PathBuf {
        self.stable().join("previous.json")
    }

    pub fn skipped_file(&self) -> PathBuf {
        self.stable().join("skipped.json")
    }

    pub fn status_file(&self) -> PathBuf {
        self.stable().join("status.json")
    }

    pub fn prefs_file(&self) -> PathBuf {
        self.stable().join("prefs.json")
    }

    pub fn browser_file(&self) -> PathBuf {
        self.stable().join("browser.json")
    }

    pub fn pending(&self) -> PathBuf {
        self.stable().join("pending")
    }

    pub fn inbox(&self) -> PathBuf {
        self.stable().join("inbox")
    }

    pub fn logs(&self) -> PathBuf {
        self.stable().join("logs")
    }

    pub fn feed(&self) -> PathBuf {
        self.root.join("feed")
    }

    pub fn profile(&self) -> PathBuf {
        self.root.join("profile")
    }

    /// Sixteen hex digits that tell this root apart from any other, for the names of its mutex and events.
    pub fn instance_key(&self) -> String {
        let text = self.root.to_string_lossy().to_lowercase();
        let text = text.trim_end_matches(['\\', '/']);
        hex::encode(&Sha256::digest(text.as_bytes())[..8])
    }

    pub fn mutex_name(&self) -> String {
        format!("Local\\Oxide-{}", self.instance_key())
    }

    pub fn inbox_event_name(&self) -> String {
        format!("Local\\Oxide-{}-inbox", self.instance_key())
    }

    pub fn check_event_name(&self) -> String {
        format!("Local\\Oxide-{}-check", self.instance_key())
    }

    /// Whether this is the installed app's root, `default_root`, rather than a test install elsewhere.
    pub fn is_default_root(&self) -> bool {
        Self::default_root().is_some_and(|default| {
            default
                .to_string_lossy()
                .eq_ignore_ascii_case(&self.root.to_string_lossy())
        })
    }

    /// The installed app groups its windows in the taskbar under this id; a test install elsewhere gets one of its own.
    pub fn app_user_model_id(&self) -> String {
        if self.is_default_root() {
            DEFAULT_APP_USER_MODEL_ID.to_owned()
        } else {
            format!("{DEFAULT_APP_USER_MODEL_ID}.{}", &self.instance_key()[..8])
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn finds_its_root_from_the_launcher() {
        let layout = Layout::of_launcher(Path::new(
            r"C:\Users\x\AppData\Local\Programs\Oxide\stable\app\Oxide.exe",
        ))
        .unwrap();
        assert_eq!(layout.root(), Path::new(r"C:\Users\x\AppData\Local\Programs\Oxide"));
        assert_eq!(
            layout.browser("20261204-093005-abcdef1"),
            Path::new(
                r"C:\Users\x\AppData\Local\Programs\Oxide\stable\app\versions\20261204-093005-abcdef1\bin\ladybird.exe"
            )
        );
        assert!(Layout::of_launcher(Path::new(r"C:\elsewhere\Oxide.exe")).is_none());
    }

    #[test]
    fn a_folder_in_place_is_not_redirected() {
        assert!(redirection_of(&std::env::temp_dir()).is_none());
        assert!(redirection_of(Path::new(r"C:\does\not\exist\anywhere")).is_none());
    }

    #[test]
    fn keys_ignore_case_and_trailing_separators() {
        let a = Layout::new(r"C:\Temp\Root");
        let b = Layout::new(r"c:\temp\root\");
        assert_eq!(a.instance_key(), b.instance_key());
        assert_ne!(a.instance_key(), Layout::new(r"C:\Temp\Other").instance_key());
        assert!(a.mutex_name().starts_with("Local\\Oxide-"));
        assert!(a.app_user_model_id().starts_with("Oxide.Browser."));
    }
}
