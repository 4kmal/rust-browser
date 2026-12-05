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
#include <LibAudio/Export.h>

namespace Audio {

// What one round of the pump found and did for one stream.
struct PumpFillReport {
    // Whether the stream was playing and wanted sound: only then does the rest say anything.
    bool asked { false };
    u32 sample_rate { 0 };
    // In the stream's ring when the pump came round, and what the pump wrote into it.
    u64 buffered_frames { 0 };
    u64 written_frames { 0 };
    // All the frames that the stream's device has so far played as silence, for want of sound in the ring.
    u64 missed_frames { 0 };
};

// What LADYBIRD_AUDIO_LOG=1 prints once a second for each process that plays sound: whether the pump, which makes the
// sound on its own thread, came round in time, and how long it needed.
//
//     Audio pump: 1000 ms, 64 rounds at most 16.1 ms apart, waits 9.2 ms late at most, 1003 ms of sound made in 312
//     ms (9.4 ms at most), ring down to 3.9 ms, 0.0 ms played as silence
//
// A ring that is down to nothing, and silence, are the pump coming round too late; sound that takes longer to make
// than it lasts is the page asking too much of one thread.
class AUDIO_API PumpLog {
public:
    static bool is_wanted();

    // A round begins after the pump waited, for `meant_to_wait` unless something woke it.
    void begin_round(MonotonicTime now, AK::Duration waited, AK::Duration meant_to_wait);
    void filled(PumpFillReport const&, AK::Duration took);
    // Ends the round. Gives the line for the time since the last one, once a second has passed in which a stream
    // wanted sound.
    Optional<String> end_round(MonotonicTime now);

private:
    Optional<MonotonicTime> m_line_started_at;
    Optional<MonotonicTime> m_last_round_began_at;
    u64 m_rounds { 0 };
    u64 m_fills_asked_for { 0 };
    u64 m_fills_asked_for_this_round { 0 };
    AK::Duration m_longest_time_between_rounds;
    AK::Duration m_latest_wait;
    double m_seconds_of_sound { 0 };
    AK::Duration m_time_making_sound;
    AK::Duration m_longest_time_making_sound;
    AK::Duration m_time_making_sound_this_round;
    Optional<double> m_least_seconds_in_a_ring;
    double m_seconds_missed_this_round { 0 };
    double m_seconds_missed { 0 };
    double m_seconds_missed_at_last_line { 0 };
};

}
