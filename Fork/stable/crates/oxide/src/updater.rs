//! Watches the feeds and installs a newer release beside the running one, so that "Restart to update" only has to
//! start it. The local feed is looked at every two seconds; the cloud feed, when this PC is set up for one, every
//! fifteen minutes. Either way, a release is offered once it is installed whole and checked: its signature against the
//! keys compiled into this program, its package against the signed size and SHA-256.

use crate::checkin::Checkin;
use crate::cloud::CloudFeed;
use crate::instance::Event;
use crate::log::{info, warning};
use crate::shared::Shared;
use oxide_core::feed::LocalFeed;
use oxide_core::keys::VerifyingKey;
use oxide_core::state::{Progress, ReleaseSummary, UpdateState};
use oxide_core::{Result, files, install, keys, manifest, time};
use std::collections::HashSet;
use std::sync::Arc;
use std::time::{Duration, Instant, SystemTime};

/// How often the local feed is read even when `latest.json` has not changed.
const FULL_CHECK_INTERVAL: Duration = Duration::from_secs(60);

struct Updater {
    shared: Arc<Shared>,
    feed: LocalFeed,
    cloud: Option<CloudFeed>,
    trusted: Vec<VerifyingKey>,
    /// Releases that failed their checks; they are tried again only when the user asks to check.
    refused: HashSet<String>,
}

pub fn run(shared: Arc<Shared>, check_now: Event) {
    let trusted = keys::trusted_keys().unwrap_or_else(|error| {
        warning!("the compiled-in keys do not parse ({error}); no release will be accepted");
        Vec::new()
    });
    let cloud = CloudFeed::configured(&shared.layout).unwrap_or_else(|error| {
        warning!("the cloud feed is set up wrongly ({error}); only the local feed is read");
        None
    });
    let fast = cfg!(debug_assertions) && std::env::var_os("OXIDE_TEST_FAST").is_some();
    let cloud_interval = if fast {
        Duration::from_secs(2)
    } else {
        Duration::from_secs(15 * 60)
    };
    if cloud.is_some() {
        info!("the cloud feed is read every {} s", cloud_interval.as_secs());
    }
    shared.update(|status| status.cloud_feed = cloud.is_some());

    let mut checkin = Checkin::configured(
        &shared.layout,
        if fast {
            Duration::from_secs(1)
        } else {
            Duration::from_secs(60)
        },
    );

    let mut updater = Updater {
        feed: LocalFeed::new(shared.layout.feed()),
        shared,
        cloud,
        trusted,
        refused: HashSet::new(),
    };
    let mut last_modified: Option<SystemTime> = None;
    let mut last_full_check = Instant::now();
    // The cloud is first asked a little after the start, which has enough to do.
    let mut next_cloud_check = Instant::now() + if fast { Duration::ZERO } else { Duration::from_secs(30) };
    let mut cloud_backoff = Duration::ZERO;

    while !updater.shared.stopping() {
        let asked = check_now.wait(updater.shared.timings.feed_poll);
        if updater.shared.stopping() {
            break;
        }
        if asked {
            info!("checking for updates, as the user asked");
            updater.refused.clear();
        }

        let modified = updater.feed.latest_modified();
        if asked
            || modified != last_modified
            || updater.shared.take_reevaluate()
            || last_full_check.elapsed() >= FULL_CHECK_INTERVAL
        {
            last_modified = modified;
            last_full_check = Instant::now();
            let latest = updater
                .feed
                .latest_id()
                .map_err(|error| oxide_core::Error::new(format!("the local feed: {error}")));
            updater.consider(latest, Source::Local);
        }

        let mut cloud_checked = false;
        if updater.cloud.is_some() && (asked || Instant::now() >= next_cloud_check) {
            cloud_checked = true;
            let latest = updater
                .cloud
                .as_mut()
                .map(CloudFeed::latest_id)
                .unwrap_or(Ok(None))
                .map_err(|error| oxide_core::Error::new(format!("the cloud feed: {error}")));
            let failed = latest.is_err();
            updater.consider(latest, Source::Cloud);
            // After a failure the cloud is asked again in 1, 2, 4… minutes, at most every hour.
            cloud_backoff = if failed {
                (cloud_backoff * 2).clamp(Duration::from_secs(60), Duration::from_secs(3600))
            } else {
                Duration::ZERO
            };
            next_cloud_check = Instant::now() + if failed { cloud_backoff } else { cloud_interval };
        }

        if let Some(checkin) = checkin.as_mut() {
            checkin.note(&updater.shared.status(), cloud_checked);
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Source {
    Local,
    Cloud,
}

impl Updater {
    fn report_error(&self, error: &oxide_core::Error) {
        warning!("{error}");
        self.shared.update(|status| {
            status.state = if status.ready.is_some() {
                UpdateState::Ready
            } else {
                UpdateState::Error
            };
            status.error = Some(error.to_string());
            status.progress = None;
        });
    }

    /// Stages the feed's newest release if it is one to offer.
    fn consider(&mut self, latest: Result<Option<String>>, source: Source) {
        let checked_at = time::now_rfc3339();
        let latest = match latest {
            Ok(latest) => latest,
            Err(error) => return self.report_error(&error),
        };
        let current = self.shared.current_id();
        let ready = self.shared.ready_release();
        let skipped = install::read_skipped(&self.shared.layout)
            .map(|skipped| skipped.skipped)
            .unwrap_or_default();
        let candidate = latest.clone().filter(|id| {
            current.as_ref().is_none_or(|current| id > current)
                && !skipped.contains(id)
                && ready.as_ref().is_none_or(|ready| id > &ready.id)
                && !self.refused.contains(id)
        });
        let Some(id) = candidate else {
            // A refused release keeps its error on show until a newer one is published or the user checks again.
            let latest_was_refused = latest.as_ref().is_some_and(|id| self.refused.contains(id));
            self.shared.update(|status| {
                status.checked_at = Some(checked_at);
                if !latest_was_refused && status.state != UpdateState::Staging {
                    status.state = if status.ready.is_some() {
                        UpdateState::Ready
                    } else {
                        UpdateState::Idle
                    };
                    status.error = None;
                }
            });
            return;
        };

        info!(
            "staging release {id} from the {} feed",
            if source == Source::Local { "local" } else { "cloud" }
        );
        match self.stage(&id, source) {
            Ok(summary) => {
                info!("release {id} is installed and ready");
                self.shared.update(|status| {
                    status.ready = Some(summary);
                    status.state = UpdateState::Ready;
                    status.progress = None;
                    status.error = None;
                    status.checked_at = Some(checked_at);
                });
            }
            Err(error) => {
                self.refused.insert(id.clone());
                self.report_error(&oxide_core::Error::new(format!("release {id} was refused: {error}")));
            }
        }
    }

    fn stage(&self, id: &str, source: Source) -> Result<ReleaseSummary> {
        let layout = &self.shared.layout;
        let (manifest_bytes, signature) = match (source, &self.cloud) {
            (Source::Local, _) => self.feed.read_release(id)?,
            (Source::Cloud, Some(cloud)) => cloud.release(id)?,
            (Source::Cloud, None) => return Err(oxide_core::Error::new("no cloud feed is set up")),
        };
        // The signature is checked before anything large is fetched.
        let manifest = manifest::verify(&manifest_bytes, &signature, &self.trusted)?;
        let total = manifest.package.size;
        self.shared.update(|status| {
            status.state = UpdateState::Staging;
            status.progress = Some(Progress { done: 0, total });
            status.error = None;
        });
        let mut last_report = Instant::now();
        let mut report = |done: u64| {
            if last_report.elapsed() >= Duration::from_millis(250) {
                last_report = Instant::now();
                self.shared
                    .update(|status| status.progress = Some(Progress { done, total }));
            }
        };

        let (package, download_folder) = match (source, &self.cloud) {
            (Source::Cloud, Some(cloud)) => {
                let package = cloud.download_package(layout, &manifest, &mut report)?;
                let folder = package.parent().map(|folder| folder.to_path_buf());
                (package, folder)
            }
            _ => (self.feed.package(id), None),
        };
        let result = install::install_package(
            layout,
            &manifest_bytes,
            &signature,
            &package,
            &self.trusted,
            &mut report,
        );
        if let Some(folder) = download_folder
            && result.is_ok()
        {
            let _ = files::remove_dir_all_with_retries(&folder);
        }
        Ok(ReleaseSummary::from(&result?))
    }
}
