/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

//! A WebGL frame that the process rejects because it was asked to, to try out what follows when it cuts the connection
//! of a page process, without a page that sends what the process rejects.
//!
//! LADYBIRD_COMPOSITOR_REJECTS_WEBGL_FRAME=n names the frame: the n-th that page processes present to this process.
//! The frames after it are taken as ever, so the page can be loaded again.

use libipc_rust::Misbehavior;
use std::sync::OnceLock;
use std::sync::atomic::{AtomicU64, Ordering};

const WHAT_THE_PAGE_PROCESS_DID: &str =
    "WebContent presented the WebGL frame that LADYBIRD_COMPOSITOR_REJECTS_WEBGL_FRAME names";

/// The frame that the value of the switch names, counted from 1.
fn frame_named_by(value_of_switch: Option<&str>) -> Option<u64> {
    // NB: No frame comes before the first.
    value_of_switch?.parse().ok().filter(|frame| *frame > 0)
}

/// Whether the frame presented after `frames_presented_before` others is the one named.
fn is_frame_named(frame_named: Option<u64>, frames_presented_before: u64) -> bool {
    frame_named == Some(frames_presented_before + 1)
}

/// Counts a WebGL frame that a page process presents, and rejects it if it is the one the switch names.
pub fn count_presented_webgl_frame() -> Result<(), Misbehavior> {
    static FRAME_NAMED: OnceLock<Option<u64>> = OnceLock::new();
    static FRAMES_PRESENTED: AtomicU64 = AtomicU64::new(0);
    let frame_named = *FRAME_NAMED
        .get_or_init(|| frame_named_by(std::env::var("LADYBIRD_COMPOSITOR_REJECTS_WEBGL_FRAME").ok().as_deref()));
    if frame_named.is_none() {
        return Ok(());
    }
    if is_frame_named(frame_named, FRAMES_PRESENTED.fetch_add(1, Ordering::Relaxed)) {
        return Err(Misbehavior(WHAT_THE_PAGE_PROCESS_DID));
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_switch_names_a_frame_counted_from_one() {
        assert_eq!(frame_named_by(Some("1")), Some(1));
        assert_eq!(frame_named_by(Some("240")), Some(240));
    }

    #[test]
    fn a_switch_that_is_unset_or_names_no_frame_rejects_none() {
        assert_eq!(frame_named_by(None), None);
        assert_eq!(frame_named_by(Some("")), None);
        assert_eq!(frame_named_by(Some("0")), None);
        assert_eq!(frame_named_by(Some("-3")), None);
        assert_eq!(frame_named_by(Some("soon")), None);
        for frames_presented_before in 0..4 {
            assert!(!is_frame_named(None, frames_presented_before));
        }
    }

    #[test]
    fn only_the_frame_named_is_rejected() {
        let frame_named = frame_named_by(Some("3"));
        let rejected: Vec<bool> = (0..6)
            .map(|frames_presented_before| is_frame_named(frame_named, frames_presented_before))
            .collect();
        assert_eq!(rejected, [false, false, true, false, false, false]);
    }

    #[test]
    fn without_the_switch_a_frame_presented_is_taken() {
        // NB: The tests run without the switch, which the process reads once.
        if std::env::var_os("LADYBIRD_COMPOSITOR_REJECTS_WEBGL_FRAME").is_none() {
            assert!(count_presented_webgl_frame().is_ok());
            assert!(count_presented_webgl_frame().is_ok());
        }
    }
}
