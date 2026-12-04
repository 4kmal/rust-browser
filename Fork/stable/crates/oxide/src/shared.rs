//! What the launcher's threads share: the install, its timings, and `status.json`, which only this process writes.

use crate::log::warning;
use oxide_core::layout::Layout;
use oxide_core::state::{Notice, Status};
use oxide_core::{files, install, state::ReleaseSummary};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Mutex, MutexGuard};
use std::time::Duration;

#[derive(Clone, Copy, Debug)]
pub struct Timings {
    /// How often the browser is checked on while it runs.
    pub tick: Duration,
    /// How often the local feed is looked at.
    pub feed_poll: Duration,
    /// How long helpers get to end by themselves after the browser ended.
    pub helper_grace: Duration,
    /// How long a build that has not started before gets to show its first window.
    pub start_watchdog: Duration,
    /// How long a second launcher waits for the first to take its arguments.
    pub forward_wait: Duration,
}

impl Timings {
    pub fn get() -> Self {
        // A debug build, as the tests run, can be made quick.
        if cfg!(debug_assertions) && std::env::var_os("OXIDE_TEST_FAST").is_some() {
            return Self {
                tick: Duration::from_millis(50),
                feed_poll: Duration::from_millis(200),
                helper_grace: Duration::from_secs(1),
                start_watchdog: Duration::from_secs(4),
                forward_wait: Duration::from_secs(5),
            };
        }
        Self {
            tick: Duration::from_millis(250),
            feed_poll: Duration::from_secs(2),
            helper_grace: Duration::from_secs(5),
            start_watchdog: Duration::from_secs(60),
            forward_wait: Duration::from_secs(10),
        }
    }
}

pub struct Shared {
    pub layout: Layout,
    pub timings: Timings,
    status: Mutex<Status>,
    stopping: AtomicBool,
    /// Set when the running build changed, so that the updater looks again at once.
    reevaluate: AtomicBool,
}

impl Shared {
    pub fn new(layout: Layout, timings: Timings) -> Self {
        Self {
            layout,
            timings,
            status: Mutex::new(Status::new(std::process::id())),
            stopping: AtomicBool::new(false),
            reevaluate: AtomicBool::new(true),
        }
    }

    fn lock(&self) -> MutexGuard<'_, Status> {
        self.status.lock().unwrap_or_else(|poisoned| poisoned.into_inner())
    }

    /// Changes the status and writes it out for the browser.
    pub fn update(&self, change: impl FnOnce(&mut Status)) {
        let mut status = self.lock();
        change(&mut status);
        if let Err(error) = files::write_json_atomic(&self.layout.status_file(), &*status) {
            warning!("could not write the status: {error}");
        }
    }

    pub fn status(&self) -> Status {
        self.lock().clone()
    }

    /// Reads which builds are current and previous, and drops a ready release that is not newer than the current one.
    pub fn refresh_installed(&self) {
        let summary = |record: Option<oxide_core::state::InstalledRecord>| {
            record
                .and_then(|record| install::installed_manifest(&self.layout, &record.id).ok())
                .map(|manifest| ReleaseSummary::from(&manifest))
        };
        let current = summary(install::read_current(&self.layout).ok().flatten());
        let previous = summary(install::read_previous(&self.layout).ok().flatten());
        self.update(|status| {
            if let (Some(ready), Some(current)) = (&status.ready, &current)
                && ready.id <= current.id
            {
                status.ready = None;
                status.state = oxide_core::state::UpdateState::Idle;
            }
            status.current = current;
            status.previous = previous;
        });
        self.reevaluate.store(true, Ordering::SeqCst);
    }

    pub fn current_id(&self) -> Option<String> {
        self.lock().current.as_ref().map(|current| current.id.clone())
    }

    pub fn ready_release(&self) -> Option<ReleaseSummary> {
        self.lock().ready.clone()
    }

    /// The browser's process once its first window is up.
    pub fn ready_browser(&self) -> Option<u32> {
        self.lock().browser_pid
    }

    pub fn set_browser(&self, pid: Option<u32>) {
        self.update(|status| status.browser_pid = pid);
    }

    pub fn set_notice(&self, notice: Option<Notice>) {
        self.update(|status| status.notice = notice);
    }

    pub fn take_reevaluate(&self) -> bool {
        self.reevaluate.swap(false, Ordering::SeqCst)
    }

    pub fn stop(&self) {
        self.stopping.store(true, Ordering::SeqCst);
    }

    pub fn stopping(&self) -> bool {
        self.stopping.load(Ordering::SeqCst)
    }
}
