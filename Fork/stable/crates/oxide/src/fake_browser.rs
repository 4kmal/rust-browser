//! A stand-in for ladybird.exe in the launcher's tests. Each time it starts, it does what the next entry of
//! `plan.json` beside it says, and writes down how it was started in `runs.jsonl`. Like the real browser, a start with
//! the profile of a browser that already runs hands its arguments over (`handovers.jsonl`) and ends.

use serde::Deserialize;
use serde_json::json;
use std::fs::{self, OpenOptions};
use std::io::Write;
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

#[derive(Deserialize, Default)]
struct Plan {
    #[serde(default)]
    runs: Vec<Run>,
}

#[derive(Deserialize, Clone)]
#[serde(default, rename_all = "camelCase")]
struct Run {
    exit_code: i32,
    /// Whether to write `browser.json`, as the real browser does once its first window is up.
    ready: bool,
    ready_delay_ms: u64,
    /// Wait until the launcher reports a release ready to install.
    wait_for_update: bool,
    /// Wait until this file appears beside the program.
    until_file: Option<String>,
    alive_ms: u64,
    /// Start a helper that outlives this process by this long.
    linger_ms: u64,
}

impl Default for Run {
    fn default() -> Self {
        Self {
            exit_code: 0,
            ready: true,
            ready_delay_ms: 0,
            wait_for_update: false,
            until_file: None,
            alive_ms: 0,
            linger_ms: 0,
        }
    }
}

/// Adds a line in one write, since the tests read these files while the stand-in still runs; `writeln!` on a file
/// writes in pieces, and a test could read half a line.
fn append(path: &Path, value: serde_json::Value) {
    let mut file = OpenOptions::new().create(true).append(true).open(path).unwrap();
    file.write_all(format!("{value}\n").as_bytes()).unwrap();
}

fn wait_until(timeout: Duration, mut condition: impl FnMut() -> bool) {
    let deadline = Instant::now() + timeout;
    while Instant::now() < deadline && !condition() {
        std::thread::sleep(Duration::from_millis(50));
    }
}

fn main() {
    let arguments: Vec<String> = std::env::args().skip(1).collect();
    let program = std::env::current_exe().unwrap();
    let folder = program.parent().unwrap().to_path_buf();

    if arguments.first().map(String::as_str) == Some("--linger") {
        append(&folder.join("lingerers.jsonl"), json!({ "pid": std::process::id() }));
        std::thread::sleep(Duration::from_millis(arguments[1].parse().unwrap()));
        return;
    }

    let profile = arguments
        .iter()
        .position(|argument| argument == "--profile-path")
        .map(|index| PathBuf::from(&arguments[index + 1]));
    // The browser that runs holds this file open; a second start finds it locked and hands over.
    let _lock = match &profile {
        Some(profile) => {
            fs::create_dir_all(profile).unwrap();
            let mut options = OpenOptions::new();
            options.write(true).create(true);
            #[cfg(windows)]
            std::os::windows::fs::OpenOptionsExt::share_mode(&mut options, 0);
            match options.open(profile.join("fake-browser.lock")) {
                Ok(file) => Some(file),
                Err(_) => {
                    append(
                        &folder.join("handovers.jsonl"),
                        json!({ "pid": std::process::id(), "arguments": arguments }),
                    );
                    return;
                }
            }
        }
        None => None,
    };

    let plan: Plan = fs::read(folder.join("plan.json"))
        .ok()
        .and_then(|bytes| serde_json::from_slice(&bytes).ok())
        .unwrap_or_default();
    let runs_file = folder.join("runs.jsonl");
    let index = fs::read_to_string(&runs_file)
        .map(|text| text.lines().count())
        .unwrap_or(0);
    let run = plan.runs.get(index).or(plan.runs.last()).cloned().unwrap_or_default();
    let stable = std::env::var_os("OXIDE_STABLE_DIR").map(PathBuf::from);
    append(
        &runs_file,
        json!({
            "run": index,
            "pid": std::process::id(),
            "launcherPid": std::env::var("OXIDE_LAUNCHER_PID").ok(),
            "stableDir": stable.as_ref().map(|path| path.display().to_string()),
            "appUserModelId": std::env::var("OXIDE_APP_USER_MODEL_ID").ok(),
            "checkEvent": std::env::var("OXIDE_CHECK_EVENT").ok(),
            "reportsEndpoint": std::env::var("LADYBIRD_REPORTS_ENDPOINT").ok(),
            "workingDirectory": std::env::current_dir().ok().map(|path| path.display().to_string()),
            "arguments": arguments,
        }),
    );

    if run.linger_ms > 0 {
        std::process::Command::new(&program)
            .args(["--linger", &run.linger_ms.to_string()])
            .spawn()
            .unwrap();
    }
    std::thread::sleep(Duration::from_millis(run.ready_delay_ms));
    if run.ready
        && let Some(stable) = &stable
    {
        fs::write(
            stable.join("browser.json"),
            json!({ "pid": std::process::id() }).to_string(),
        )
        .unwrap();
    }
    if run.wait_for_update
        && let Some(stable) = &stable
    {
        wait_until(Duration::from_secs(30), || {
            fs::read(stable.join("status.json"))
                .ok()
                .and_then(|bytes| serde_json::from_slice::<serde_json::Value>(&bytes).ok())
                .is_some_and(|status| !status["ready"].is_null())
        });
    }
    if let Some(name) = &run.until_file {
        let path = folder.join(name);
        wait_until(Duration::from_secs(60), || path.exists());
    }
    std::thread::sleep(Duration::from_millis(run.alive_ms));
    std::process::exit(run.exit_code);
}
