/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Atomic.h>
#include <LibCore/Environment.h>
#include <LibMedia/Sinks/VideoCadenceLog.h>

namespace Media {

bool VideoCadenceLog::is_wanted()
{
    static bool const wanted = [] {
        auto value = Core::Environment::get("LADYBIRD_VIDEO_LOG"sv);
        return value.has_value() && !value->is_empty() && *value != "0"sv;
    }();
    return wanted;
}

VideoCadenceLog::VideoCadenceLog()
{
    static Atomic<u64> s_last_id { 0 };
    m_id = s_last_id.fetch_add(1) + 1;
}

static double milliseconds(AK::Duration duration)
{
    return static_cast<double>(duration.to_microseconds()) / 1000.0;
}

void VideoCadenceLog::begin_line(VideoCadenceUpdate const& update)
{
    m_line_started_at = update.now;
    m_media_time_at_line_start = update.media_time;
    m_updates = 0;
    m_ticks = 0;
    m_latest_tick = {};
    m_frames_shown = 0;
    m_frames_never_shown = 0;
    m_updates_in_want_of_a_frame = 0;
    m_played = false;
    m_longest_time_between_updates = {};
    m_milliseconds_between_frames = {};
    m_milliseconds_after_due = {};
    m_milliseconds_ahead_of_the_clock = {};
}

Optional<String> VideoCadenceLog::updated(VideoCadenceUpdate const& update)
{
    auto plays = update.is_advancing || update.shown_frame_timestamp.has_value();
    // NB: A line is for a second of a video that plays, so the update that it begins to play with begins one. The
    //     time since the last frame before it stood still says nothing of how evenly the frames come.
    if (!m_line_started_at.has_value() || (plays && !m_played && !m_played_in_the_line_before)) {
        if (m_line_started_at.has_value())
            m_last_frame_shown_at = {};
        begin_line(update);
    }

    ++m_updates;
    if (update.tick_came_late_by.has_value()) {
        ++m_ticks;
        m_latest_tick = max(m_latest_tick, *update.tick_came_late_by);
    }
    if (m_last_update_at.has_value() && m_updates > 1)
        m_longest_time_between_updates = max(m_longest_time_between_updates, update.now - *m_last_update_at);
    // NB: Only between two updates of a video that plays does its time go on as the clock does.
    if (m_last_update_at.has_value() && m_last_update_was_advancing && update.is_advancing)
        m_milliseconds_ahead_of_the_clock.add(milliseconds(update.media_time - *m_last_media_time) - milliseconds(update.now - *m_last_update_at));
    m_last_update_at = update.now;
    m_last_media_time = update.media_time;
    m_last_update_was_advancing = update.is_advancing;
    m_played |= plays;

    if (update.shown_frame_timestamp.has_value()) {
        ++m_frames_shown;
        if (m_last_frame_shown_at.has_value())
            m_milliseconds_between_frames.add(milliseconds(update.now - *m_last_frame_shown_at));
        m_last_frame_shown_at = update.now;
        m_milliseconds_after_due.add(milliseconds(update.media_time - *update.shown_frame_timestamp));
    }
    m_frames_never_shown += update.frames_never_shown;
    if (update.wanted_a_frame)
        ++m_updates_in_want_of_a_frame;

    if (update.now - *m_line_started_at < AK::Duration::from_seconds(1))
        return {};

    Optional<String> line;
    if (m_played) {
        line = MUST(String::formatted(
            "Video {}: {:.0f} ms, {} updates at most {:.1f} ms apart, {} of them ticks of its display that came at most {:.1f} ms late, {} frames shown {:.1f} to {:.1f} ms apart and {:.1f} to {:.1f} ms after they were due, {} never shown, {} updates in want of a frame, the video's time went {:.0f} ms on, by {:.1f} to {:.1f} ms more than the clock between updates",
            m_id,
            milliseconds(update.now - *m_line_started_at),
            m_updates,
            milliseconds(m_longest_time_between_updates),
            m_ticks,
            milliseconds(m_latest_tick),
            m_frames_shown,
            m_milliseconds_between_frames.least.value_or(0),
            m_milliseconds_between_frames.most.value_or(0),
            m_milliseconds_after_due.least.value_or(0),
            m_milliseconds_after_due.most.value_or(0),
            m_frames_never_shown,
            m_updates_in_want_of_a_frame,
            milliseconds(update.media_time - *m_media_time_at_line_start),
            m_milliseconds_ahead_of_the_clock.least.value_or(0),
            m_milliseconds_ahead_of_the_clock.most.value_or(0)));
    }

    m_played_in_the_line_before = m_played;
    begin_line(update);
    return line;
}

}
