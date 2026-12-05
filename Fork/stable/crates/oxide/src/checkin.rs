//! Tells the operations dashboard (Fork/ops) which build this install runs: its status after each check of the cloud
//! feed and whenever its state changes, at most once a minute. Only an install whose `stable\cloud-feed.json` has a
//! `checkinUrl` does this, with its feed token, which also names it there. Each report goes out on a thread of its
//! own, so that a slow network never holds up an update; a failure is logged and nothing more.

use crate::log::{info, warning};
use oxide_core::http::Client;
use oxide_core::layout::Layout;
use oxide_core::state::{ReleaseSummary, Status, UpdateState};
use serde_json::json;
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::{Duration, Instant};

pub struct Checkin {
    url: String,
    token: String,
    interval: Duration,
    last_sent: Option<Instant>,
    last_fingerprint: Option<String>,
    pending: bool,
    in_flight: Arc<AtomicBool>,
}

fn release(summary: &Option<ReleaseSummary>) -> serde_json::Value {
    match summary {
        Some(release) => {
            json!({ "id": release.id, "commit": release.commit, "productVersion": release.product_version })
        }
        None => serde_json::Value::Null,
    }
}

fn state_name(state: UpdateState) -> &'static str {
    match state {
        UpdateState::Idle => "idle",
        UpdateState::Staging => "staging",
        UpdateState::Ready => "ready",
        UpdateState::Error => "error",
    }
}

/// What the dashboard is told.
pub fn report(status: &Status) -> serde_json::Value {
    json!({
        "current": release(&status.current),
        "previous": release(&status.previous),
        "ready": release(&status.ready),
        "state": state_name(status.state),
        "error": status.error,
        "launcherVersion": env!("CARGO_PKG_VERSION"),
        "cloudFeed": status.cloud_feed,
        "checkedAt": status.checked_at,
    })
}

impl Checkin {
    /// The install's check-in, if its cloud feed settings have an address for one.
    pub fn configured(layout: &Layout, interval: Duration) -> Option<Self> {
        let settings = match oxide_core::cloud::load(layout) {
            Ok(Some(settings)) => settings,
            Ok(None) => return None,
            Err(error) => {
                warning!("the check-in is off: {error}");
                return None;
            }
        };
        let url = settings.checkin_url?;
        info!("checks in at the operations dashboard after each update check");
        Some(Self {
            url,
            token: settings.token,
            interval,
            last_sent: None,
            last_fingerprint: None,
            pending: false,
            in_flight: Arc::new(AtomicBool::new(false)),
        })
    }

    /// Notes the status; sends it when the cloud feed was just checked or the state changed, and enough time passed.
    pub fn note(&mut self, status: &Status, cloud_checked: bool) {
        let fingerprint = format!(
            "{:?}|{:?}|{:?}|{:?}",
            status.state,
            status.current.as_ref().map(|release| &release.id),
            status.ready.as_ref().map(|release| &release.id),
            status.error
        );
        if cloud_checked || self.last_fingerprint.as_deref() != Some(fingerprint.as_str()) {
            self.pending = true;
            self.last_fingerprint = Some(fingerprint);
        }
        if !self.pending || self.in_flight.load(Ordering::Acquire) {
            return;
        }
        if self.last_sent.is_some_and(|sent| sent.elapsed() < self.interval) {
            return;
        }
        self.pending = false;
        self.last_sent = Some(Instant::now());
        self.send(report(status).to_string());
    }

    fn send(&self, body: String) {
        let url = self.url.clone();
        let authorization = format!("Bearer {}", self.token);
        let in_flight = self.in_flight.clone();
        in_flight.store(true, Ordering::Release);
        let spawned = std::thread::Builder::new().name("check-in".into()).spawn(move || {
            let result = Client::new().and_then(|client| {
                client.post(
                    &url,
                    &[
                        ("Authorization", authorization.as_str()),
                        ("Content-Type", "application/json"),
                    ],
                    body.as_bytes(),
                )
            });
            match result {
                Ok(response) if response.status == 204 || response.status == 200 => {}
                Ok(response) => warning!(
                    "the operations dashboard answered the check-in with {}",
                    response.status
                ),
                Err(error) => warning!("the check-in failed: {error}"),
            }
            in_flight.store(false, Ordering::Release);
        });
        if spawned.is_err() {
            self.in_flight.store(false, Ordering::Release);
        }
    }
}
