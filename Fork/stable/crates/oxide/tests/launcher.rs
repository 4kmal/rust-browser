//! Runs the real Oxide.exe, each test in an install of its own in a temporary folder, with a stand-in browser
//! (src/fake_browser.rs) that does what each release's `plan.json` says. The launcher is a debug build, which trusts
//! the test's signing key (OXIDE_TEST_TRUSTED_KEYS) and uses short timings (OXIDE_TEST_FAST).

#![cfg(windows)]

use ed25519_dalek::SigningKey;
use oxide_core::feed::LocalFeed;
use oxide_core::layout::Layout;
use oxide_core::manifest::{self, Manifest, PACKAGE_FILE_NAME, PackageInfo, SCHEMA};
use oxide_core::time::Utc;
use oxide_core::{files, install, keys};
use serde_json::{Value, json};
use std::cell::Cell;
use std::fs;
use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::{Child, Command};
use std::time::{Duration, Instant};
use windows::Win32::Foundation::{CloseHandle, WAIT_TIMEOUT};
use windows::Win32::System::Threading::{OpenProcess, PROCESS_SYNCHRONIZE, WaitForSingleObject};

const LAUNCHER: &str = env!("CARGO_BIN_EXE_Oxide");
const FAKE_BROWSER: &str = env!("CARGO_BIN_EXE_oxide-fake-browser");

struct Install {
    folder: PathBuf,
    layout: Layout,
    key: SigningKey,
    keys_file: PathBuf,
    next_second: Cell<i64>,
}

fn wait_until(timeout: Duration, what: &str, mut condition: impl FnMut() -> bool) {
    let deadline = Instant::now() + timeout;
    while !condition() {
        assert!(Instant::now() < deadline, "timed out waiting for {what}");
        std::thread::sleep(Duration::from_millis(50));
    }
}

fn is_running(pid: u32) -> bool {
    unsafe {
        let Ok(handle) = OpenProcess(PROCESS_SYNCHRONIZE, false, pid) else {
            return false;
        };
        let running = WaitForSingleObject(handle, 0) == WAIT_TIMEOUT;
        let _ = CloseHandle(handle);
        running
    }
}

/// Reads the lines the stand-in browser has finished writing; a last line without its newline is still being written.
fn read_lines(path: &Path) -> Vec<Value> {
    fs::read_to_string(path)
        .map(|text| {
            text.split_inclusive('\n')
                .filter(|line| line.ends_with('\n'))
                .map(|line| serde_json::from_str(line.trim_end()).unwrap())
                .collect()
        })
        .unwrap_or_default()
}

impl Install {
    fn new(name: &str) -> Self {
        let folder = std::env::temp_dir().join(format!("oxide-launcher-test-{name}-{}", files::random_suffix()));
        let layout = Layout::new(folder.join("Oxide"));
        fs::create_dir_all(layout.app()).unwrap();
        fs::copy(LAUNCHER, layout.launcher()).unwrap();
        let key = keys::generate_signing_key();
        let keys_file = folder.join("trusted.pub");
        fs::write(
            &keys_file,
            format!("{}  test key\n", keys::encode_public_key(&key.verifying_key())),
        )
        .unwrap();
        Self {
            folder,
            layout,
            key,
            keys_file,
            next_second: Cell::new(0),
        }
    }

    fn feed(&self) -> LocalFeed {
        LocalFeed::new(self.layout.feed())
    }

    /// Publishes a release of the stand-in browser that follows this plan, and returns its id.
    fn publish(&self, plan: Value) -> String {
        self.publish_with_launcher(plan, None)
    }

    /// Publishes a release that also carries a launcher, as real releases do.
    fn publish_with_launcher(&self, plan: Value, launcher: Option<&[u8]>) -> String {
        self.publish_into(&self.feed(), plan, launcher)
    }

    fn publish_into(&self, feed: &LocalFeed, plan: Value, launcher: Option<&[u8]>) -> String {
        let second = self.next_second.get();
        self.next_second.set(second + 1);
        let package = self.folder.join(format!("package-{second}.zip"));
        let mut zip = zip::ZipWriter::new(fs::File::create(&package).unwrap());
        let options = zip::write::SimpleFileOptions::default();
        zip.start_file("bin/ladybird.exe", options).unwrap();
        zip.write_all(&fs::read(FAKE_BROWSER).unwrap()).unwrap();
        zip.start_file("bin/plan.json", options).unwrap();
        zip.write_all(plan.to_string().as_bytes()).unwrap();
        if let Some(launcher) = launcher {
            zip.start_file("launcher/Oxide.exe", options).unwrap();
            zip.write_all(launcher).unwrap();
        }
        zip.finish().unwrap();

        let published = Utc::from_unix_seconds(1_796_376_605 + second);
        let commit = format!("{:07x}{}", 0x1000000 + second, "0".repeat(33));
        let (size, sha256) = files::sha256_file(&package).unwrap();
        let manifest = Manifest {
            schema: SCHEMA,
            id: manifest::release_id(&published, &commit),
            product_version: "0.1.0".into(),
            commit,
            branch: "windows-perf".into(),
            dirty: false,
            published_at: published.rfc3339(),
            notes: vec![format!("Release number {second}")],
            package: PackageInfo {
                name: PACKAGE_FILE_NAME.into(),
                size,
                sha256,
            },
        };
        let bytes = manifest.to_bytes().unwrap();
        feed.publish(&manifest, &bytes, &manifest::sign(&bytes, &self.key), &package, &[])
            .unwrap();
        manifest.id
    }

    fn install(&self, id: &str) {
        let (bytes, signature) = self.feed().read_release(id).unwrap();
        install::install_package(
            &self.layout,
            &bytes,
            &signature,
            &self.feed().package(id),
            &[self.key.verifying_key()],
            |_| {},
        )
        .unwrap();
    }

    fn make_current(&self, id: &str, verified: bool) {
        install::switch_to(&self.layout, id, verified).unwrap();
    }

    fn command(&self, arguments: &[&str]) -> Command {
        let mut command = Command::new(self.layout.launcher());
        // The log file has what the launcher says; its copy on stderr would only crowd the test output.
        command
            .args(arguments)
            .env("OXIDE_TEST_TRUSTED_KEYS", &self.keys_file)
            .env("OXIDE_TEST_FAST", "1")
            .env("OXIDE_NO_DIALOGS", "1")
            .stderr(std::process::Stdio::null());
        command
    }

    fn finish(&self, mut child: Child, timeout: Duration) -> i32 {
        let deadline = Instant::now() + timeout;
        loop {
            if let Some(status) = child.try_wait().unwrap() {
                return status.code().unwrap();
            }
            if Instant::now() >= deadline {
                let _ = child.kill();
                panic!("the launcher did not end within {timeout:?}; its log:\n{}", self.log());
            }
            std::thread::sleep(Duration::from_millis(50));
        }
    }

    fn run(&self, arguments: &[&str]) -> i32 {
        let child = self.command(arguments).spawn().unwrap();
        self.finish(child, Duration::from_secs(40))
    }

    fn runs(&self, id: &str) -> Vec<Value> {
        read_lines(&self.layout.version(id).join("bin").join("runs.jsonl"))
    }

    fn handovers(&self, id: &str) -> Vec<Value> {
        read_lines(&self.layout.version(id).join("bin").join("handovers.jsonl"))
    }

    fn status(&self) -> Value {
        files::read_json(&self.layout.status_file())
            .unwrap()
            .unwrap_or(Value::Null)
    }

    fn current(&self) -> String {
        install::read_current(&self.layout).unwrap().unwrap().id
    }

    fn log(&self) -> String {
        fs::read_to_string(self.layout.logs().join("oxide.log")).unwrap_or_default()
    }

    fn signal(&self, id: &str, name: &str) {
        fs::write(self.layout.version(id).join("bin").join(name), b"").unwrap();
    }
}

impl Drop for Install {
    fn drop(&mut self) {
        if !std::thread::panicking() {
            let _ = files::remove_dir_all_with_retries(&self.folder);
        }
    }
}

fn arguments_of(run: &Value) -> Vec<String> {
    run["arguments"]
        .as_array()
        .unwrap()
        .iter()
        .map(|argument| argument.as_str().unwrap().to_owned())
        .collect()
}

#[test]
fn starts_the_current_build_and_ends_with_it() {
    let install = Install::new("quit");
    let a = install.publish(json!({ "runs": [{ "aliveMs": 200 }] }));
    install.install(&a);
    install.make_current(&a, false);

    let child = install.command(&["https://example.org/"]).spawn().unwrap();
    let launcher_pid = child.id();
    assert_eq!(install.finish(child, Duration::from_secs(30)), 0, "{}", install.log());

    let runs = install.runs(&a);
    assert_eq!(runs.len(), 1);
    let run = &runs[0];
    let profile = install.layout.profile().display().to_string();
    assert_eq!(
        arguments_of(run),
        vec!["--profile-path".to_owned(), profile, "https://example.org/".to_owned()]
    );
    assert_eq!(run["launcherPid"], launcher_pid.to_string());
    assert_eq!(run["stableDir"], install.layout.stable().display().to_string());
    assert_eq!(run["workingDirectory"], install.layout.stable().display().to_string());
    assert_eq!(run["reportsEndpoint"], "http://127.0.0.1:9/");
    assert!(run["appUserModelId"].as_str().unwrap().starts_with("Oxide.Browser."));
    assert!(
        install::read_current(&install.layout).unwrap().unwrap().verified,
        "a build that showed its window and quit works"
    );
    let status = install.status();
    assert_eq!(status["current"]["id"], a.as_str());
    assert!(status["browserPid"].is_null());
}

#[test]
fn starts_the_same_build_again_on_restart() {
    let install = Install::new("restart");
    let a = install.publish(json!({ "runs": [{ "exitCode": 90, "aliveMs": 100 }, { "aliveMs": 100 }] }));
    install.install(&a);
    install.make_current(&a, true);
    assert_eq!(install.run(&["https://example.org/"]), 0, "{}", install.log());
    let runs = install.runs(&a);
    assert_eq!(runs.len(), 2);
    assert_eq!(
        arguments_of(&runs[0]),
        arguments_of(&runs[1]),
        "a restart passes on the same arguments"
    );
}

#[test]
fn opens_a_link_from_windows_as_one_argument() {
    use std::os::windows::process::CommandExt;
    let install = Install::new("link");
    let a = install.publish(json!({ "runs": [{ "aliveMs": 100 }] }));
    install.install(&a);
    install.make_current(&a, true);

    // As Windows starts it for a link (oxide_core::registration): everything after the switch is the link, so quotes
    // and spaces in it cannot add switches.
    let link = r#"https://example.org/?q="x" --profile-path C:\elsewhere"#;
    let mut command = install.command(&[]);
    command.raw_arg(format!("--single-argument {link}"));
    assert_eq!(
        install.finish(command.spawn().unwrap(), Duration::from_secs(30)),
        0,
        "{}",
        install.log()
    );
    // A "link" that the browser would read as a switch is left out.
    let mut command = install.command(&[]);
    command.raw_arg(r"--single-argument --profile-path=C:\elsewhere");
    assert_eq!(
        install.finish(command.spawn().unwrap(), Duration::from_secs(30)),
        0,
        "{}",
        install.log()
    );

    let runs = install.runs(&a);
    assert_eq!(runs.len(), 2);
    let profile = install.layout.profile().display().to_string();
    assert_eq!(
        arguments_of(&runs[0]),
        vec!["--profile-path".to_owned(), profile.clone(), link.to_owned()]
    );
    assert_eq!(arguments_of(&runs[1]), vec!["--profile-path".to_owned(), profile]);
}

#[test]
fn restarts_into_the_update_it_installed() {
    let install = Install::new("update");
    let a = install.publish(json!({ "runs": [{ "waitForUpdate": true, "exitCode": 91 }] }));
    install.install(&a);
    install.make_current(&a, true);
    let b = install.publish(json!({ "runs": [{ "aliveMs": 100 }] }));

    assert_eq!(install.run(&[]), 0, "{}", install.log());
    assert_eq!(install.runs(&a).len(), 1);
    assert_eq!(install.runs(&b).len(), 1, "{}", install.log());
    assert_eq!(install.current(), b);
    assert_eq!(install::read_previous(&install.layout).unwrap().unwrap().id, a);
    let status = install.status();
    assert!(status["ready"].is_null());
    assert_eq!(status["notice"]["kind"], "updated");
    assert_eq!(status["notice"]["from"]["id"], a.as_str());
    assert_eq!(status["notice"]["to"]["id"], b.as_str());
    assert_eq!(status["notice"]["to"]["notes"][0], "Release number 1");
}

#[test]
fn rolls_back_when_asked() {
    let install = Install::new("rollback");
    let a = install.publish(json!({ "runs": [{ "aliveMs": 100 }] }));
    let b = install.publish(json!({ "runs": [{ "exitCode": 92 }] }));
    install.install(&a);
    install.install(&b);
    install.make_current(&a, true);
    install.make_current(&b, true);

    assert_eq!(install.run(&[]), 0, "{}", install.log());
    assert_eq!(install.current(), a);
    assert!(install::read_previous(&install.layout).unwrap().is_none());
    assert_eq!(install::read_skipped(&install.layout).unwrap().skipped, vec![b.clone()]);
    assert_eq!(install.status()["notice"]["kind"], "rolledBack");
    assert_eq!(install.runs(&a).len(), 1);
}

#[test]
fn rolls_back_by_itself_when_a_new_build_fails() {
    let install = Install::new("autorollback");
    let a = install.publish(json!({ "runs": [{ "aliveMs": 100 }] }));
    let b = install.publish(json!({ "runs": [{ "ready": false, "exitCode": 3 }] }));
    install.install(&a);
    install.install(&b);
    install.make_current(&a, true);
    install.make_current(&b, false);

    assert_eq!(install.run(&[]), 0, "{}", install.log());
    assert_eq!(install.runs(&b).len(), 1);
    assert_eq!(install.runs(&a).len(), 1);
    assert_eq!(install.current(), a);
    assert_eq!(install::read_skipped(&install.layout).unwrap().skipped, vec![b.clone()]);
    assert_eq!(install.status()["notice"]["kind"], "rolledBackAutomatically");
}

#[test]
fn rolls_back_by_itself_when_a_new_build_shows_no_window() {
    let install = Install::new("watchdog");
    let a = install.publish(json!({ "runs": [{ "aliveMs": 100 }] }));
    let b = install.publish(json!({ "runs": [{ "ready": false, "untilFile": "never" }] }));
    install.install(&a);
    install.install(&b);
    install.make_current(&a, true);
    install.make_current(&b, false);

    let started = Instant::now();
    assert_eq!(install.run(&[]), 0, "{}", install.log());
    assert!(started.elapsed() < Duration::from_secs(20));
    let hung = install.runs(&b)[0]["pid"].as_u64().unwrap() as u32;
    assert!(!is_running(hung), "the build that showed no window was ended");
    assert_eq!(install.current(), a);
    assert_eq!(install::read_skipped(&install.layout).unwrap().skipped, vec![b.clone()]);
}

#[test]
fn keeps_a_working_build_that_crashes() {
    let install = Install::new("crash");
    let a = install.publish(json!({ "runs": [{ "aliveMs": 100 }] }));
    let b = install.publish(json!({ "runs": [{ "exitCode": 3 }] }));
    install.install(&a);
    install.install(&b);
    install.make_current(&a, true);
    install.make_current(&b, true);

    assert_eq!(install.run(&[]), 1, "{}", install.log());
    assert_eq!(
        install.current(),
        b,
        "a build that has worked is not rolled back for one crash"
    );
    assert!(install::read_skipped(&install.layout).unwrap().skipped.is_empty());
    assert!(install.runs(&a).is_empty());
}

#[test]
fn keeps_a_new_build_that_started_and_then_crashed() {
    let install = Install::new("crashlater");
    let a = install.publish(json!({ "runs": [{ "aliveMs": 100 }] }));
    let b = install.publish(json!({ "runs": [{ "aliveMs": 300, "exitCode": -1073741819 }] }));
    install.install(&a);
    install.install(&b);
    install.make_current(&a, true);
    install.make_current(&b, false);

    assert_eq!(install.run(&[]), 1, "{}", install.log());
    assert_eq!(
        install.current(),
        b,
        "a build that showed its window started; a later crash is not a failed start"
    );
    assert!(install::read_current(&install.layout).unwrap().unwrap().verified);
    assert!(install::read_skipped(&install.layout).unwrap().skipped.is_empty());
    assert!(install.runs(&a).is_empty());
}

#[test]
fn ends_helpers_that_outlive_the_browser() {
    let install = Install::new("helpers");
    let a = install.publish(json!({ "runs": [{ "lingerMs": 60000, "aliveMs": 300 }] }));
    install.install(&a);
    install.make_current(&a, true);

    let started = Instant::now();
    assert_eq!(install.run(&[]), 0, "{}", install.log());
    assert!(started.elapsed() < Duration::from_secs(15));
    let lingerers = read_lines(&install.layout.version(&a).join("bin").join("lingerers.jsonl"));
    assert_eq!(lingerers.len(), 1);
    let helper = lingerers[0]["pid"].as_u64().unwrap() as u32;
    assert!(!is_running(helper), "the helper that outlived the browser was ended");
    assert!(install.log().contains("outlived the browser"));
}

#[test]
fn hands_a_second_launch_to_the_running_browser() {
    let install = Install::new("handover");
    let a = install.publish(json!({ "runs": [{ "untilFile": "stop" }] }));
    install.install(&a);
    install.make_current(&a, true);

    let first = install.command(&[]).spawn().unwrap();
    wait_until(Duration::from_secs(15), "the browser's first window", || {
        !install.status()["browserPid"].is_null()
    });
    let second = install.command(&["https://example.org/second"]).spawn().unwrap();
    assert_eq!(install.finish(second, Duration::from_secs(15)), 0, "{}", install.log());
    wait_until(Duration::from_secs(15), "the hand-over", || {
        !install.handovers(&a).is_empty()
    });
    let handovers = install.handovers(&a);
    assert_eq!(handovers.len(), 1);
    assert!(arguments_of(&handovers[0]).contains(&"https://example.org/second".to_owned()));

    install.signal(&a, "stop");
    assert_eq!(install.finish(first, Duration::from_secs(15)), 0, "{}", install.log());
    assert_eq!(
        install.runs(&a).len(),
        1,
        "a second launch never starts a second browser"
    );
}

#[test]
fn holds_a_second_launch_until_the_browser_is_up() {
    let install = Install::new("queue");
    let a = install.publish(json!({ "runs": [{ "readyDelayMs": 3000, "untilFile": "stop" }] }));
    install.install(&a);
    install.make_current(&a, true);

    let first = install.command(&[]).spawn().unwrap();
    wait_until(Duration::from_secs(15), "the browser's start", || {
        !install.runs(&a).is_empty()
    });
    let second = install.command(&["https://example.org/early"]).spawn().unwrap();
    assert_eq!(install.finish(second, Duration::from_secs(15)), 0, "{}", install.log());
    assert!(
        install.status()["browserPid"].is_null(),
        "this test needs the browser to be still starting"
    );
    assert!(
        install.handovers(&a).is_empty(),
        "nothing is handed to a browser that is not up yet"
    );
    wait_until(Duration::from_secs(15), "the hand-over", || {
        !install.handovers(&a).is_empty()
    });
    assert!(!install.status()["browserPid"].is_null());

    install.signal(&a, "stop");
    assert_eq!(install.finish(first, Duration::from_secs(15)), 0, "{}", install.log());
    assert_eq!(install.runs(&a).len(), 1);
}

#[test]
fn refuses_a_tampered_release() {
    let install = Install::new("tampered");
    let a = install.publish(json!({ "runs": [{ "untilFile": "stop" }] }));
    install.install(&a);
    install.make_current(&a, true);
    let b = install.publish(json!({ "runs": [{}] }));
    let package = install.feed().package(&b);
    let mut bytes = fs::read(&package).unwrap();
    let middle = bytes.len() / 2;
    bytes[middle] ^= 0xff;
    fs::write(&package, bytes).unwrap();

    let first = install.command(&[]).spawn().unwrap();
    wait_until(Duration::from_secs(15), "the refusal", || {
        install.status()["state"] == "error"
    });
    let status = install.status();
    assert!(status["error"].as_str().unwrap().contains(&b), "{status}");
    assert!(status["ready"].is_null());
    assert!(!install.layout.version(&b).exists());

    install.signal(&a, "stop");
    assert_eq!(install.finish(first, Duration::from_secs(15)), 0, "{}", install.log());
}

#[test]
fn goes_back_to_the_previous_build_from_its_shortcut() {
    let install = Install::new("previousbuild");
    let a = install.publish(json!({ "runs": [{ "aliveMs": 100 }] }));
    let b = install.publish(json!({ "runs": [{ "aliveMs": 100 }] }));
    install.install(&a);
    install.install(&b);
    install.make_current(&a, true);
    install.make_current(&b, true);

    assert_eq!(install.run(&["--previous-build"]), 0, "{}", install.log());
    assert!(install.runs(&b).is_empty());
    let runs = install.runs(&a);
    assert_eq!(runs.len(), 1);
    assert!(
        !arguments_of(&runs[0]).contains(&"--previous-build".to_owned()),
        "the launcher's own option is not the browser's"
    );
    assert_eq!(install.current(), a);
    assert_eq!(install::read_skipped(&install.layout).unwrap().skipped, vec![b.clone()]);
    assert_eq!(install.status()["notice"]["kind"], "rolledBack");
}

#[test]
fn replaces_itself_with_the_launcher_of_its_release() {
    let install = Install::new("selfupdate");
    let old_launcher = fs::read(install.layout.launcher()).unwrap();
    // A program file with bytes after its end still runs; these make it a different launcher.
    let mut new_launcher = old_launcher.clone();
    new_launcher.extend_from_slice(b"\0a newer launcher");
    let a = install.publish_with_launcher(json!({ "runs": [{ "aliveMs": 300 }] }), Some(&new_launcher));
    install.install(&a);
    install.make_current(&a, true);

    let first = install.command(&["https://example.org/"]).spawn().unwrap();
    let first_pid = first.id();
    assert_eq!(install.finish(first, Duration::from_secs(30)), 0, "{}", install.log());
    wait_until(Duration::from_secs(30), "the new launcher to start the browser", || {
        !install.runs(&a).is_empty()
    });
    let run = install.runs(&a).remove(0);
    let successor: u32 = run["launcherPid"].as_str().unwrap().parse().unwrap();
    assert_ne!(successor, first_pid, "the browser was started by the new launcher");
    assert!(
        arguments_of(&run).contains(&"https://example.org/".to_owned()),
        "the new launcher got the arguments"
    );
    assert!(
        !arguments_of(&run)
            .iter()
            .any(|argument| argument.contains("after-self-update"))
    );
    wait_until(Duration::from_secs(30), "the new launcher to end", || {
        !is_running(successor)
    });
    assert_eq!(fs::read(install.layout.launcher()).unwrap(), new_launcher);
    assert_eq!(
        fs::read(install.layout.app().join("Oxide.previous.exe")).unwrap(),
        old_launcher
    );
    assert!(install.log().contains("replacing the launcher"), "{}", install.log());
}

#[test]
fn keeps_its_launcher_when_the_new_one_cannot_start() {
    let install = Install::new("selfupdatefails");
    let old_launcher = fs::read(install.layout.launcher()).unwrap();
    let a = install.publish_with_launcher(json!({ "runs": [{ "aliveMs": 100 }] }), Some(b"not a program"));
    install.install(&a);
    install.make_current(&a, true);

    let first = install.command(&[]).spawn().unwrap();
    let first_pid = first.id();
    assert_eq!(install.finish(first, Duration::from_secs(30)), 0, "{}", install.log());
    let runs = install.runs(&a);
    assert_eq!(runs.len(), 1, "{}", install.log());
    assert_eq!(
        runs[0]["launcherPid"],
        first_pid.to_string(),
        "the old launcher went on to start the browser"
    );
    assert_eq!(fs::read(install.layout.launcher()).unwrap(), old_launcher);
    assert!(
        install.log().contains("could not start the new launcher"),
        "{}",
        install.log()
    );
}

/// A cloud feed on this PC, as the Worker serves one: files of a feed folder, to requests with the token only, with
/// ETags and ranges. It can cut its first answer for a package short, to make the launcher resume. It also takes
/// check-ins (`POST /ingest/checkin`), as the operations dashboard does, and keeps them.
struct FeedServer {
    port: u16,
    requests: std::sync::Arc<std::sync::Mutex<Vec<String>>>,
    checkins: std::sync::Arc<std::sync::Mutex<Vec<(bool, String)>>>,
}

impl FeedServer {
    fn start(folder: PathBuf, token: &'static str, cut_first_package_at: Option<usize>) -> Self {
        use std::io::{BufRead, BufReader, Read};
        let listener = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
        let port = listener.local_addr().unwrap().port();
        let requests = std::sync::Arc::new(std::sync::Mutex::new(Vec::new()));
        let checkins = std::sync::Arc::new(std::sync::Mutex::new(Vec::new()));
        let log = requests.clone();
        let checkin_log = checkins.clone();
        let cut = std::sync::Arc::new(std::sync::Mutex::new(cut_first_package_at));
        std::thread::spawn(move || {
            for stream in listener.incoming().flatten() {
                let folder = folder.clone();
                let log = log.clone();
                let checkin_log = checkin_log.clone();
                let cut = cut.clone();
                std::thread::spawn(move || {
                    let mut reader = BufReader::new(stream.try_clone().unwrap());
                    let mut lines = Vec::new();
                    loop {
                        let mut line = String::new();
                        if reader.read_line(&mut line).unwrap_or(0) == 0 || line == "\r\n" {
                            break;
                        }
                        lines.push(line.trim_end().to_owned());
                    }
                    let path = lines
                        .first()
                        .and_then(|line| line.split(' ').nth(1))
                        .unwrap_or("/")
                        .to_owned();
                    let header = |name: &str| {
                        lines.iter().find_map(|line| {
                            let (key, value) = line.split_once(": ")?;
                            key.eq_ignore_ascii_case(name).then(|| value.to_owned())
                        })
                    };
                    let authorized = header("Authorization").as_deref() == Some(&format!("Bearer {token}"));
                    let range = header("Range");
                    log.lock().unwrap().push(format!(
                        "{path} auth={authorized} range={}",
                        range.clone().unwrap_or_default()
                    ));
                    let mut stream = stream;
                    let respond =
                        |stream: &mut std::net::TcpStream, status: &str, headers: &str, body: &[u8], length: usize| {
                            let _ = write!(
                                stream,
                                "HTTP/1.1 {status}\r\n{headers}Content-Length: {length}\r\nConnection: close\r\n\r\n"
                            );
                            let _ = stream.write_all(body);
                        };
                    if lines.first().is_some_and(|line| line.starts_with("POST ")) && path == "/ingest/checkin" {
                        let length: usize = header("Content-Length")
                            .and_then(|value| value.parse().ok())
                            .unwrap_or(0);
                        let mut body = vec![0u8; length];
                        let _ = reader.read_exact(&mut body);
                        checkin_log
                            .lock()
                            .unwrap()
                            .push((authorized, String::from_utf8_lossy(&body).into_owned()));
                        return respond(&mut stream, "204 No Content", "", b"", 0);
                    }
                    if !authorized {
                        return respond(&mut stream, "401 Unauthorized", "", b"", 0);
                    }
                    let Ok(bytes) = fs::read(folder.join(path.trim_start_matches('/'))) else {
                        return respond(&mut stream, "404 Not Found", "", b"", 0);
                    };
                    let etag = format!("\"{}\"", files::sha256_bytes(&bytes));
                    if header("If-None-Match").as_deref() == Some(etag.as_str()) {
                        return respond(&mut stream, "304 Not Modified", &format!("ETag: {etag}\r\n"), b"", 0);
                    }
                    if let Some(start) = range
                        .as_deref()
                        .and_then(|range| range.strip_prefix("bytes="))
                        .and_then(|range| range.strip_suffix('-'))
                    {
                        let start: usize = start.parse().unwrap();
                        let content_range = format!(
                            "Content-Range: bytes {start}-{}/{}\r\nETag: {etag}\r\n",
                            bytes.len() - 1,
                            bytes.len()
                        );
                        return respond(
                            &mut stream,
                            "206 Partial Content",
                            &content_range,
                            &bytes[start..],
                            bytes.len() - start,
                        );
                    }
                    if path.ends_with(".zip")
                        && let Some(at) = cut.lock().unwrap().take()
                    {
                        // Says the whole length, sends part, and hangs up.
                        return respond(
                            &mut stream,
                            "200 OK",
                            &format!("ETag: {etag}\r\n"),
                            &bytes[..at],
                            bytes.len(),
                        );
                    }
                    respond(&mut stream, "200 OK", &format!("ETag: {etag}\r\n"), &bytes, bytes.len());
                });
            }
        });
        Self {
            port,
            requests,
            checkins,
        }
    }

    fn url(&self) -> String {
        format!("http://127.0.0.1:{}", self.port)
    }

    fn requests(&self) -> Vec<String> {
        self.requests.lock().unwrap().clone()
    }

    fn checkins(&self) -> Vec<(bool, String)> {
        self.checkins.lock().unwrap().clone()
    }
}

#[test]
fn installs_an_update_from_the_cloud_feed() {
    const TOKEN: &str = "cloud-token-0123456789abcdefghij";
    let install = Install::new("cloud");
    let a = install.publish(json!({ "runs": [{ "waitForUpdate": true, "exitCode": 91 }] }));
    install.install(&a);
    install.make_current(&a, true);
    // The newer release is only in the cloud.
    let cloud = LocalFeed::new(install.folder.join("cloud"));
    let b = install.publish_into(&cloud, json!({ "runs": [{ "aliveMs": 100 }] }), None);
    let server = FeedServer::start(cloud.folder().to_path_buf(), TOKEN, Some(1000));
    let checkin_url = format!("{}/ingest/checkin", server.url());
    oxide_core::cloud::save(&install.layout, &server.url(), TOKEN, Some(&checkin_url)).unwrap();

    let child = install.command(&[]).spawn().unwrap();
    assert_eq!(install.finish(child, Duration::from_secs(60)), 0, "{}", install.log());
    assert_eq!(install.runs(&b).len(), 1, "{}", install.log());
    assert_eq!(install.current(), b);
    assert_eq!(install.status()["cloudFeed"], true);

    // It checked in, with its token, saying which release it ran and what it found.
    let checkins = server.checkins();
    assert!(!checkins.is_empty(), "{}", install.log());
    assert!(checkins.iter().all(|(authorized, _)| *authorized), "{checkins:?}");
    let first: serde_json::Value = serde_json::from_str(&checkins[0].1).unwrap();
    assert_eq!(first["current"]["id"], a.as_str(), "{checkins:?}");
    assert!(first["launcherVersion"].is_string());
    assert!(
        ["idle", "staging", "ready", "error"].contains(&first["state"].as_str().unwrap()),
        "{checkins:?}"
    );

    let requests = server.requests();
    let package = format!("/releases/{b}/oxide.zip");
    let package_requests: Vec<&String> = requests
        .iter()
        .filter(|request| request.starts_with(&package))
        .collect();
    assert!(
        package_requests.len() >= 2,
        "the cut download was resumed: {requests:?}"
    );
    assert!(
        package_requests
            .iter()
            .skip(1)
            .all(|request| request.contains("range=bytes=")),
        "{requests:?}"
    );
    assert!(
        requests.iter().all(|request| request.contains("auth=true")),
        "every request carried the token: {requests:?}"
    );
    assert!(
        !install.layout.pending().join(format!("{b}.download")).exists(),
        "the download is cleaned up"
    );

    // Without the token, the feed answers nothing.
    let client = oxide_core::http::Client::new().unwrap();
    let (response, _) = client.get_bytes(&format!("{}/latest.json", server.url()), &[]).unwrap();
    assert_eq!(response.status, 401);
}

#[test]
fn says_why_when_no_build_is_installed() {
    let install = Install::new("empty");
    assert_eq!(install.run(&[]), 1);
    assert!(
        install.log().contains("no Oxide build is installed"),
        "{}",
        install.log()
    );
}
