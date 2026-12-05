/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/Time.h>
#include <AK/Types.h>
#include <LibMedia/Export.h>

namespace Media {

// What one update of a video sink chose and did.
struct VideoCadenceUpdate {
    MonotonicTime now;
    // The time of the video that the update chose a frame for, and whether that time is moving.
    AK::Duration media_time;
    bool is_advancing { false };
    // The timestamp of the frame that the update put on show, if it put one there.
    Optional<AK::Duration> shown_frame_timestamp;
    // The frames that the update passed over: they were due, and were never on show.
    u64 frames_never_shown { 0 };
    // Whether the time of the frame on show was over with no frame there to take its place.
    bool wanted_a_frame { false };
    // Where a tick of the display that shows the video is why it was updated: how long after its time the tick came.
    Optional<AK::Duration> tick_came_late_by {};
};

// What LADYBIRD_VIDEO_LOG=1 prints once a second for each video that plays: how evenly its frames went on show.
//
//     Video 1: 1000 ms, 121 updates at most 17.2 ms apart, 60 of them ticks of its display that came at most 2.1 ms
//     late, 60 frames shown 16.1 to 17.3 ms apart and 0.4 to 3.1 ms after they were due, 0 never shown, 0 updates in
//     want of a frame, the video's time went 1000 ms on, by -0.3 to 0.4 ms more than the clock between updates
//
// The updates that are no ticks of its display are the ticks of other displays, frames that the decoder finished, and
// a timer where nothing paints the video.
// Frames of a video of 60 a second that are shown 0 to 33 ms apart are frames shown twice and frames left out, which
// is what looks choppy. Frames that are never shown say the same. Updates in want of a frame are the decoder not
// keeping up. Time that goes on by much more or less than the clock between updates is a clock that jumps, as one
// that follows the sound device may.
class MEDIA_API VideoCadenceLog {
public:
    static bool is_wanted();

    VideoCadenceLog();

    // Gives the line for the time since the last one, once a second has passed in which the video played.
    Optional<String> updated(VideoCadenceUpdate const&);

private:
    struct Range {
        Optional<double> least;
        Optional<double> most;

        void add(double value)
        {
            if (!least.has_value() || value < *least)
                least = value;
            if (!most.has_value() || value > *most)
                most = value;
        }
    };

    void begin_line(VideoCadenceUpdate const&);

    u64 m_id { 0 };
    Optional<MonotonicTime> m_line_started_at;
    Optional<AK::Duration> m_media_time_at_line_start;
    Optional<MonotonicTime> m_last_update_at;
    Optional<AK::Duration> m_last_media_time;
    bool m_last_update_was_advancing { false };
    Optional<MonotonicTime> m_last_frame_shown_at;
    u64 m_updates { 0 };
    u64 m_ticks { 0 };
    AK::Duration m_latest_tick;
    u64 m_frames_shown { 0 };
    u64 m_frames_never_shown { 0 };
    u64 m_updates_in_want_of_a_frame { 0 };
    bool m_played { false };
    bool m_played_in_the_line_before { false };
    AK::Duration m_longest_time_between_updates;
    Range m_milliseconds_between_frames;
    Range m_milliseconds_after_due;
    Range m_milliseconds_ahead_of_the_clock;
};

}
