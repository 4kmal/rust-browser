/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibAudio/PumpLog.h>
#include <LibCore/Environment.h>

namespace Audio {

bool PumpLog::is_wanted()
{
    static bool const wanted = [] {
        auto value = Core::Environment::get("LADYBIRD_AUDIO_LOG"sv);
        return value.has_value() && !value->is_empty() && *value != "0"sv;
    }();
    return wanted;
}

void PumpLog::begin_round(MonotonicTime now, AK::Duration waited, AK::Duration meant_to_wait)
{
    if (!m_line_started_at.has_value())
        m_line_started_at = now;
    if (m_last_round_began_at.has_value())
        m_longest_time_between_rounds = max(m_longest_time_between_rounds, now - *m_last_round_began_at);
    m_last_round_began_at = now;
    // NB: A wait that something ended early is not late, and counts as on time.
    m_latest_wait = max(m_latest_wait, waited - meant_to_wait);
    m_time_making_sound_this_round = {};
    m_seconds_missed_this_round = 0;
    m_fills_asked_for_this_round = 0;
    ++m_rounds;
}

void PumpLog::filled(PumpFillReport const& report, AK::Duration took)
{
    if (!report.asked || report.sample_rate == 0)
        return;
    ++m_fills_asked_for;
    ++m_fills_asked_for_this_round;
    auto seconds = [&](u64 frames) { return static_cast<double>(frames) / report.sample_rate; };
    auto in_the_ring = seconds(report.buffered_frames);
    if (!m_least_seconds_in_a_ring.has_value() || in_the_ring < *m_least_seconds_in_a_ring)
        m_least_seconds_in_a_ring = in_the_ring;
    m_seconds_of_sound += seconds(report.written_frames);
    m_seconds_missed_this_round += seconds(report.missed_frames);
    m_time_making_sound += took;
    m_time_making_sound_this_round += took;
}

Optional<String> PumpLog::end_round(MonotonicTime now)
{
    m_longest_time_making_sound = max(m_longest_time_making_sound, m_time_making_sound_this_round);
    // NB: A round that asked no stream knows nothing of their silence.
    if (m_fills_asked_for_this_round > 0)
        m_seconds_missed = m_seconds_missed_this_round;
    if (!m_line_started_at.has_value() || now - *m_line_started_at < AK::Duration::from_seconds(1))
        return {};

    auto milliseconds = [](AK::Duration duration) { return static_cast<double>(duration.to_microseconds()) / 1000.0; };
    // NB: The silence of a stream that has gone is no longer in the sum, which must not show as silence taken back.
    auto seconds_missed = max(0.0, m_seconds_missed - m_seconds_missed_at_last_line);
    Optional<String> line;
    if (m_fills_asked_for > 0) {
        line = MUST(String::formatted(
            "Audio pump: {:.0f} ms, {} rounds at most {:.1f} ms apart, waits {:.1f} ms late at most, {:.0f} ms of sound made in {:.0f} ms ({:.1f} ms at most), ring down to {:.1f} ms, {:.1f} ms played as silence",
            milliseconds(now - *m_line_started_at),
            m_rounds,
            milliseconds(m_longest_time_between_rounds),
            milliseconds(m_latest_wait),
            m_seconds_of_sound * 1000.0,
            milliseconds(m_time_making_sound),
            milliseconds(m_longest_time_making_sound),
            m_least_seconds_in_a_ring.value_or(0) * 1000.0,
            seconds_missed * 1000.0));
    }

    m_line_started_at = now;
    m_rounds = 0;
    m_fills_asked_for = 0;
    m_longest_time_between_rounds = {};
    m_latest_wait = {};
    m_seconds_of_sound = 0;
    m_time_making_sound = {};
    m_longest_time_making_sound = {};
    m_least_seconds_in_a_ring = {};
    m_seconds_missed_at_last_line = m_seconds_missed;
    return line;
}

}
