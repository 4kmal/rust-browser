//! A second launch, such as a link opened from another app while Oxide runs, never starts a browser of its own: in
//! the moment between two builds it would become the browser itself, outside the first launcher's care. It writes
//! its arguments to `stable\inbox\` and wakes the first launcher, which starts a short-lived `ladybird.exe` that
//! hands them to the running browser, once that browser has its first window.

use crate::browser::{self, Launch};
use crate::instance::Event;
use crate::log::{info, warning};
use crate::shared::Shared;
use oxide_core::layout::Layout;
use oxide_core::state::Status;
use oxide_core::{Result, files};
use serde::{Deserialize, Serialize};
use std::ffi::OsString;
use std::fs::File;
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};
use windows::Win32::UI::WindowsAndMessaging::{ASFW_ANY, AllowSetForegroundWindow};

#[derive(Debug, Serialize, Deserialize)]
pub struct Request {
    pub arguments: Vec<String>,
}

/// File paths are made absolute against the second launch's working folder, which the hand-over does not share.
fn absolute_arguments(arguments: &[OsString]) -> Vec<String> {
    let working_directory = std::env::current_dir().ok();
    arguments
        .iter()
        .map(|argument| {
            let text = argument.to_string_lossy().into_owned();
            if text.starts_with('-') || text.contains("://") {
                return text;
            }
            match &working_directory {
                Some(folder) if Path::new(&text).is_relative() && folder.join(&text).exists() => {
                    folder.join(&text).to_string_lossy().into_owned()
                }
                _ => text,
            }
        })
        .collect()
}

pub enum Sent {
    /// The first launcher took the arguments.
    Delivered,
    /// No launcher took them in time; it may have just ended.
    NotTaken,
}

pub fn send(layout: &Layout, arguments: &[OsString], wait: Duration) -> Result<Sent> {
    let request = Request {
        arguments: absolute_arguments(arguments),
    };
    let milliseconds = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|duration| duration.as_millis())
        .unwrap_or(0);
    let path = layout
        .inbox()
        .join(format!("{milliseconds:016}-{}.json", files::random_suffix()));
    files::write_json_atomic(&path, &request)?;

    // This launch got the user's click, so it may let the browser bring its window to the front.
    let browser = files::read_json::<Status>(&layout.status_file())
        .ok()
        .flatten()
        .and_then(|status| status.browser_pid);
    unsafe {
        let _ = AllowSetForegroundWindow(browser.unwrap_or(ASFW_ANY));
    }

    let deadline = Instant::now() + wait;
    while Instant::now() < deadline {
        Event::set_existing(&layout.inbox_event_name());
        std::thread::sleep(Duration::from_millis(100));
        if !path.exists() {
            info!("handed {} argument(s) to the running launcher", request.arguments.len());
            return Ok(Sent::Delivered);
        }
    }
    let _ = std::fs::remove_file(&path);
    warning!("the running launcher did not take the arguments within {wait:?}");
    Ok(Sent::NotTaken)
}

/// The requests waiting in the inbox, oldest first. Each is removed as it is read.
fn take_requests(layout: &Layout) -> Vec<Request> {
    let Ok(entries) = std::fs::read_dir(layout.inbox()) else {
        return Vec::new();
    };
    let mut paths: Vec<PathBuf> = entries
        .flatten()
        .map(|entry| entry.path())
        .filter(|path| {
            path.extension().is_some_and(|extension| extension == "json")
                && !path
                    .file_name()
                    .is_some_and(|name| name.to_string_lossy().starts_with('.'))
        })
        .collect();
    paths.sort();
    let mut requests = Vec::new();
    for path in paths {
        match files::read_json::<Request>(&path) {
            Ok(Some(request)) => requests.push(request),
            Ok(None) => {}
            Err(error) => warning!("ignoring an unreadable request {}: {error}", path.display()),
        }
        let _ = std::fs::remove_file(&path);
    }
    requests
}

/// Runs in the first launcher: takes requests as they arrive, and hands them to the browser once it is up.
pub fn run(shared: Arc<Shared>, inbox: Event, environment: Vec<(OsString, Option<OsString>)>, log: Option<File>) {
    let mut queue: Vec<Request> = Vec::new();
    while !shared.stopping() {
        inbox.wait(Duration::from_millis(250));
        queue.extend(take_requests(&shared.layout));
        if queue.is_empty() || shared.ready_browser().is_none() {
            continue;
        }
        let Some(current) = shared.current_id() else {
            continue;
        };
        for request in queue.drain(..) {
            let mut arguments: Vec<OsString> = vec!["--profile-path".into(), shared.layout.profile().into_os_string()];
            arguments.extend(request.arguments.iter().map(OsString::from));
            let program = shared.layout.browser(&current);
            let launch = Launch {
                program: &program,
                arguments: &arguments,
                environment: &environment,
                working_directory: &shared.layout.stable(),
                output: log.as_ref(),
                in_job: false,
            };
            match browser::start(&launch) {
                Ok(child) => {
                    info!(
                        "handing {} argument(s) to the browser through pid {}",
                        request.arguments.len(),
                        child.pid
                    );
                    std::thread::spawn(move || match child.wait(Duration::from_secs(60)) {
                        Some(0) => {}
                        Some(code) => warning!("the hand-over pid {} ended with {code}", child.pid),
                        None => warning!("the hand-over pid {} did not end within a minute", child.pid),
                    });
                }
                Err(error) => warning!("could not hand arguments to the browser: {error}"),
            }
        }
    }
}
