//! The launcher's life: become the install's first launcher (or hand the arguments to it), start the current build,
//! and act on how it ends.
//!
//! | Exit code | Meaning | What the launcher does |
//! |---|---|---|
//! | 0 | the user quit | ends |
//! | 90 | restart | starts the same build again |
//! | 91 | restart to update | switches to the installed newer release and starts it |
//! | 92 | roll back | switches to the previous release, never offers the one left again, and starts it |
//! | other | a crash or failed start | a build that never showed its first window is rolled back by itself; otherwise ends |
//!
//! The browser's side of this is UI/Qt/StableChannel.cpp.

use crate::browser::{self, Child, Launch};
use crate::cmdline;
use crate::forward::{self, Sent};
use crate::instance::{self, Event, PrimaryGuard, Role};
use crate::log::{self, error, info, warning};
use crate::selfupdate::{self, AFTER_SELF_UPDATE};
use crate::shared::{Shared, Timings};
use crate::updater;
use oxide_core::layout::Layout;
use oxide_core::registration::{self, SINGLE_ARGUMENT};
use oxide_core::state::{BrowserRecord, Notice, NoticeKind, ReleaseSummary};
use oxide_core::win::message_box;
use oxide_core::{Result, fail, files, install};
use std::ffi::OsString;
use std::fs::{File, OpenOptions};
use std::path::PathBuf;
use std::sync::Arc;
use std::time::{Duration, Instant};

pub const EXIT_RESTART: u32 = 90;
pub const EXIT_RESTART_TO_UPDATE: u32 = 91;
pub const EXIT_ROLL_BACK: u32 = 92;

/// Started from the "previous build" shortcut: go back to the previous build first.
const PREVIOUS_BUILD: &str = "--previous-build";

/// Crash reports of a modified browser are not Ladybird's to triage; with this endpoint the browser keeps them in the
/// profile, and an attempt to send one fails at once instead of reaching Ladybird's server.
const REPORTS_ENDPOINT: &str = "http://127.0.0.1:9/";

struct Options {
    after_self_update: bool,
    previous_build: bool,
    /// Everything else, for the browser.
    browser_arguments: Vec<OsString>,
    /// Everything but `--after-self-update`, for a launcher that replaced itself to start with.
    own_arguments: Vec<OsString>,
}

/// The link or page that Windows starts Oxide for, from `Oxide.exe --single-argument <link>` (see
/// oxide_core::registration): everything after the switch, as one argument for the browser. One that starts with `-`
/// would be read as a switch, and no link or file Windows hands over does, so it is dropped.
fn single_argument() -> Option<Vec<OsString>> {
    use std::os::windows::ffi::OsStringExt;
    let command_line = unsafe {
        windows::Win32::System::Environment::GetCommandLineW()
            .as_wide()
            .to_vec()
    };
    let argument = cmdline::rest_after(&command_line, SINGLE_ARGUMENT)?;
    if argument.is_empty() {
        return Some(Vec::new());
    }
    if argument.first() == Some(&u16::from(b'-')) {
        warning!(
            "not opening {:?}, which would be read as a switch",
            String::from_utf16_lossy(&argument)
        );
        return Some(Vec::new());
    }
    Some(vec![OsString::from_wide(&argument)])
}

fn parse_options() -> Options {
    let mut options = Options {
        after_self_update: false,
        previous_build: false,
        browser_arguments: Vec::new(),
        own_arguments: Vec::new(),
    };
    if std::env::args_os().nth(1).is_some_and(|first| first == SINGLE_ARGUMENT)
        && let Some(link) = single_argument()
    {
        options.browser_arguments = link.clone();
        options.own_arguments = link;
        return options;
    }
    for argument in std::env::args_os().skip(1) {
        if argument == AFTER_SELF_UPDATE {
            options.after_self_update = true;
            continue;
        }
        options.own_arguments.push(argument.clone());
        if argument == PREVIOUS_BUILD {
            options.previous_build = true;
        } else {
            options.browser_arguments.push(argument);
        }
    }
    options
}

pub fn main() -> i32 {
    let launcher = match std::env::current_exe() {
        Ok(path) => path,
        Err(error) => {
            message_box(
                "Oxide",
                &format!("Oxide could not find its own program file: {error}"),
                true,
            );
            return 2;
        }
    };
    let Some(layout) = Layout::of_launcher(&launcher) else {
        message_box(
            "Oxide",
            &format!(
                "Oxide.exe must be in <folder>\\stable\\app\\, not at {}.",
                launcher.display()
            ),
            true,
        );
        return 2;
    };
    log::init(&layout.logs());
    info!(
        "Oxide launcher {} starting from {}",
        env!("CARGO_PKG_VERSION"),
        launcher.display()
    );
    match run(layout, launcher) {
        Ok(code) => {
            info!("launcher ends with {code}");
            code
        }
        Err(problem) => {
            error!("{problem}");
            message_box("Oxide", &format!("Oxide could not start.\n\n{problem}"), true);
            1
        }
    }
}

fn run(layout: Layout, launcher: PathBuf) -> Result<i32> {
    let options = parse_options();
    let timings = Timings::get();

    // A launcher that just replaced itself waits for its predecessor to let go.
    let wait = if options.after_self_update {
        Duration::from_secs(15)
    } else {
        Duration::ZERO
    };
    let guard = match instance::acquire(&layout, wait)? {
        Role::Primary(guard) => guard,
        Role::Secondary => match forward::send(&layout, &options.browser_arguments, timings.forward_wait)? {
            Sent::Delivered => return Ok(0),
            Sent::NotTaken => match instance::acquire(&layout, Duration::from_secs(5))? {
                Role::Primary(guard) => guard,
                Role::Secondary => fail!("another Oxide launcher runs but does not answer"),
            },
        },
    };

    if !options.after_self_update {
        match selfupdate::replace_if_needed(&layout, &launcher, &options.own_arguments) {
            Ok(true) => return Ok(0),
            Ok(false) => {}
            Err(problem) => warning!("could not replace the launcher: {problem}"),
        }
    }

    // The installed app keeps its registration as a browser in step with where it is (Fork/stable/README.md,
    // "Default browser"); a test install elsewhere is left out.
    match registration::register_installed(&layout) {
        Ok(true) => info!("registered Oxide with Windows as a browser"),
        Ok(false) => {}
        Err(problem) => warning!("could not register Oxide with Windows as a browser: {problem}"),
    }

    let shared = Arc::new(Shared::new(layout, timings));
    let mut notice = None;
    if options.previous_build {
        match roll_back(&shared, NoticeKind::RolledBack) {
            Ok(rolled_back) => notice = Some(rolled_back),
            Err(problem) => {
                warning!("could not go back to the previous build: {problem}");
                message_box(
                    "Oxide",
                    &format!("Oxide could not go back to the previous build.\n\n{problem}"),
                    false,
                );
            }
        }
    }
    Primary {
        shared,
        _guard: guard,
        arguments: options.browser_arguments,
        notice,
    }
    .run()
}

fn summary_of(shared: &Shared, id: &str) -> Option<ReleaseSummary> {
    install::installed_manifest(&shared.layout, id)
        .ok()
        .map(|manifest| ReleaseSummary::from(&manifest))
}

fn notice(kind: NoticeKind, from: Option<ReleaseSummary>, to: ReleaseSummary) -> Notice {
    let from_id = from.as_ref().map(|from| from.id.as_str()).unwrap_or("none");
    Notice {
        id: format!("{kind:?}:{from_id}:{}", to.id),
        kind,
        from,
        to,
    }
}

fn roll_back(shared: &Shared, kind: NoticeKind) -> Result<Notice> {
    let (left, returned) = install::roll_back(&shared.layout)?;
    info!(
        "rolled back from {} to {}; {} will not be offered again",
        left.id, returned.id, left.id
    );
    let Some(to) = summary_of(shared, &returned.id) else {
        fail!("release {} is not installed whole", returned.id);
    };
    Ok(notice(kind, summary_of(shared, &left.id), to))
}

struct Primary {
    shared: Arc<Shared>,
    _guard: PrimaryGuard,
    arguments: Vec<OsString>,
    notice: Option<Notice>,
}

/// How a start of the browser ended.
#[derive(Clone, Copy)]
enum Ending {
    Exited {
        code: u32,
        ready: bool,
        verified: bool,
    },
    /// It showed no window in time, and was ended.
    DidNotStart,
}

impl Primary {
    fn environment(&self) -> Vec<(OsString, Option<OsString>)> {
        let layout = &self.shared.layout;
        vec![
            ("OXIDE_STABLE_DIR".into(), Some(layout.stable().into_os_string())),
            ("OXIDE_CHECK_EVENT".into(), Some(layout.check_event_name().into())),
            (
                "OXIDE_APP_USER_MODEL_ID".into(),
                Some(layout.app_user_model_id().into()),
            ),
            ("OXIDE_LAUNCHER_PID".into(), Some(std::process::id().to_string().into())),
            ("LADYBIRD_REPORTS_ENDPOINT".into(), Some(REPORTS_ENDPOINT.into())),
            // Qt must load the plugins beside the browser, not ones a development setup points to.
            ("QT_PLUGIN_PATH".into(), None),
            ("QT_QPA_PLATFORM_PLUGIN_PATH".into(), None),
        ]
    }

    /// The browser's output, kept for one launcher run and the one before.
    fn open_browser_log(&self) -> Option<File> {
        let folder = self.shared.layout.logs();
        let path = folder.join("browser.log");
        let _ = std::fs::rename(&path, folder.join("browser.previous.log"));
        OpenOptions::new()
            .create(true)
            .append(true)
            .open(&path)
            .map_err(|problem| warning!("no browser log: {problem}"))
            .ok()
    }

    fn keep_list(&self) -> Vec<String> {
        let status = self.shared.status();
        [status.current, status.previous, status.ready]
            .into_iter()
            .flatten()
            .map(|release| release.id)
            .collect()
    }

    fn run(self) -> Result<i32> {
        let layout = self.shared.layout.clone();
        if install::read_current(&layout)?.is_none() {
            fail!(
                "no Oxide build is installed in {}. Install one with oxide-release install.",
                layout.root().display()
            );
        }
        self.shared.refresh_installed();
        self.shared.set_notice(self.notice.clone());
        self.shared.set_browser(None);
        let _ = install::prune_versions(&layout, &self.keep_list());

        let check_now = Event::create(&layout.check_event_name())?;
        let inbox = Event::create(&layout.inbox_event_name())?;
        let environment = self.environment();
        let browser_log = self.open_browser_log();
        {
            let shared = self.shared.clone();
            std::thread::spawn(move || updater::run(shared, check_now));
        }
        {
            let shared = self.shared.clone();
            let environment = environment.clone();
            let log = browser_log.as_ref().and_then(|file| file.try_clone().ok());
            std::thread::spawn(move || forward::run(shared, inbox, environment, log));
        }

        let code = loop {
            let Some(current) = install::read_current(&layout)? else {
                fail!("the current build's record is gone");
            };
            if !install::is_installed(&layout, &current.id) {
                fail!(
                    "the current build {} is not installed whole; reinstall Oxide",
                    current.id
                );
            }
            self.shared.refresh_installed();
            match self.start_and_wait(&current.id, current.verified, &environment, browser_log.as_ref())? {
                Ending::Exited { code: 0, .. } => break 0,
                Ending::Exited { code: EXIT_RESTART, .. } => info!("restarting build {}", current.id),
                Ending::Exited {
                    code: EXIT_RESTART_TO_UPDATE,
                    ..
                } => self.switch_to_ready(&current.id),
                Ending::Exited {
                    code: EXIT_ROLL_BACK, ..
                } => match roll_back(&self.shared, NoticeKind::RolledBack) {
                    Ok(rolled_back) => self.shared.set_notice(Some(rolled_back)),
                    Err(problem) => warning!("could not roll back ({problem}); restarting build {}", current.id),
                },
                ending => {
                    let (verified, ready, description) = match ending {
                        Ending::Exited { code, ready, verified } => {
                            (verified, ready, format!("ended with exit code {code}"))
                        }
                        Ending::DidNotStart => (false, false, "showed no window in time".to_owned()),
                    };
                    let can_roll_back = install::read_previous(&layout)?
                        .is_some_and(|previous| install::is_installed(&layout, &previous.id));
                    if !verified && can_roll_back {
                        warning!(
                            "build {} {description} before it had run properly; going back to the previous build",
                            current.id
                        );
                        match roll_back(&self.shared, NoticeKind::RolledBackAutomatically) {
                            Ok(rolled_back) => {
                                self.shared.set_notice(Some(rolled_back));
                                continue;
                            }
                            Err(problem) => error!("could not roll back: {problem}"),
                        }
                    }
                    error!("build {} {description}", current.id);
                    if !ready {
                        message_box(
                            "Oxide",
                            &format!(
                                "Oxide could not start: build {} {description}.\n\nThe logs are in {}.",
                                current.id,
                                layout.logs().display()
                            ),
                            true,
                        );
                    }
                    break 1;
                }
            }
            self.shared.refresh_installed();
            let _ = install::prune_versions(&layout, &self.keep_list());
        };
        self.shared.stop();
        self.shared.set_browser(None);
        Ok(code)
    }

    fn switch_to_ready(&self, current: &str) {
        let Some(ready) = self.shared.ready_release() else {
            warning!("the browser asked to restart to an update, but none is ready; restarting build {current}");
            return;
        };
        if !install::is_installed(&self.shared.layout, &ready.id) {
            warning!(
                "release {} is no longer installed whole; restarting build {current}",
                ready.id
            );
            return;
        }
        match install::switch_to(&self.shared.layout, &ready.id, false) {
            Ok(()) => {
                info!("switched from build {current} to {}", ready.id);
                let from = summary_of(&self.shared, current);
                self.shared.update(|status| status.ready = None);
                self.shared.set_notice(Some(notice(NoticeKind::Updated, from, ready)));
            }
            Err(problem) => warning!(
                "could not switch to release {} ({problem}); restarting build {current}",
                ready.id
            ),
        }
    }

    /// Starts the build and waits for it to end, watching for its first window and for whether it runs properly.
    fn start_and_wait(
        &self,
        id: &str,
        mut verified: bool,
        environment: &[(OsString, Option<OsString>)],
        log: Option<&File>,
    ) -> Result<Ending> {
        let layout = &self.shared.layout;
        let timings = self.shared.timings;
        let _ = std::fs::remove_file(layout.browser_file());
        let mut arguments: Vec<OsString> = vec!["--profile-path".into(), layout.profile().into_os_string()];
        arguments.extend(self.arguments.iter().cloned());
        let program = layout.browser(id);
        let child: Child = browser::start(&Launch {
            program: &program,
            arguments: &arguments,
            environment,
            working_directory: &layout.stable(),
            output: log,
            in_job: true,
        })?;
        info!("started build {id} as pid {}", child.pid);
        let started = Instant::now();
        let mut ready = false;

        let ending = loop {
            if let Some(code) = child.wait(timings.tick) {
                break Ending::Exited { code, ready, verified };
            }
            if !ready
                && files::read_json::<BrowserRecord>(&layout.browser_file())
                    .ok()
                    .flatten()
                    .is_some_and(|record| record.pid == child.pid)
            {
                ready = true;
                info!(
                    "build {id} has its first window after {:.1} s",
                    started.elapsed().as_secs_f32()
                );
                self.shared.set_browser(Some(child.pid));
                // A build that starts works, as far as rolling back by itself goes: how it ends later, a crash as it
                // quits included, says nothing about whether it can start.
                if !verified {
                    verified = true;
                    if let Err(problem) = install::mark_verified(layout) {
                        warning!("could not record that build {id} starts: {problem}");
                    }
                    self.shared.refresh_installed();
                }
            }
            if !ready && !verified && started.elapsed() >= timings.start_watchdog {
                warning!(
                    "build {id} showed no window within {:?}; ending it",
                    timings.start_watchdog
                );
                child.terminate_all();
                break Ending::DidNotStart;
            }
        };

        self.shared.set_browser(None);
        let ended = child.finish(timings.helper_grace);
        if ended > 0 {
            warning!(
                "ended {ended} helper process(es) that outlived the browser by {:?}",
                timings.helper_grace
            );
        }
        let _ = std::fs::remove_file(layout.browser_file());
        Ok(ending)
    }
}
