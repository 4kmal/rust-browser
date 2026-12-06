/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Optional.h>
#include <AK/StdLibExtras.h>
#include <LibMedia/Sinks/VideoFramePace.h>

namespace Media {

void VideoFramePace::forget()
{
    m_phase_count = 0;
    m_next_phase = 0;
    m_has_frames_to_settle = false;
    m_time_per_tick_ns = 0;
    m_due_at_ns = 0;
}

void VideoFramePace::frame_was_taken(AK::Duration lateness, AK::Duration time_per_tick)
{
    auto tick_ns = time_per_tick.to_nanoseconds();
    if (tick_ns <= 0)
        return;
    // NB: Another playback rate or another display: the phases kept are those of other ticks.
    if (m_time_per_tick_ns != 0 && abs(tick_ns - m_time_per_tick_ns) > m_time_per_tick_ns / 100)
        forget();
    m_time_per_tick_ns = tick_ns;

    auto phase_ns = lateness.to_nanoseconds() % tick_ns;
    if (phase_ns < 0)
        phase_ns += tick_ns;
    m_phases_ns[m_next_phase] = phase_ns;
    m_next_phase = (m_next_phase + 1) % phases_kept;
    m_phase_count = min(m_phase_count + 1, phases_kept);
    m_has_frames_to_settle = true;
}

// How far the phases kept are from a frame that is due when it is this late, around the circle that a tick is.
i64 VideoFramePace::room_at(i64 due_at_ns, Counting counting) const
{
    auto tick_ns = m_time_per_tick_ns;
    auto place_ns = due_at_ns % tick_ns;
    if (place_ns < 0)
        place_ns += tick_ns;

    auto nearest_ns = tick_ns;
    auto nearest_but_one_ns = tick_ns;
    for (size_t i = 0; i < m_phase_count; ++i) {
        auto distance_ns = abs(m_phases_ns[i] - place_ns);
        distance_ns = min(distance_ns, tick_ns - distance_ns);
        if (distance_ns < nearest_ns) {
            nearest_but_one_ns = nearest_ns;
            nearest_ns = distance_ns;
        } else if (distance_ns < nearest_but_one_ns) {
            nearest_but_one_ns = distance_ns;
        }
    }
    return counting == Counting::AllFramesButTheNearest ? nearest_but_one_ns : nearest_ns;
}

// How many of the frames kept would be taken at another tick if frames were due at `to_ns` instead of `from_ns`: those
// that were as late as something between the two at one of their ticks.
size_t VideoFramePace::frames_that_change_ticks_between(i64 from_ns, i64 to_ns) const
{
    auto low_ns = min(from_ns, to_ns);
    auto high_ns = max(from_ns, to_ns);
    size_t count = 0;
    for (size_t i = 0; i < m_phase_count; ++i) {
        // NB: Both are within half a tick of zero, and a phase is less than a tick, so these two ticks are all there are.
        auto at_its_tick_ns = m_phases_ns[i];
        auto at_the_tick_before_ns = at_its_tick_ns - m_time_per_tick_ns;
        if ((at_its_tick_ns >= low_ns && at_its_tick_ns < high_ns) || (at_the_tick_before_ns >= low_ns && at_the_tick_before_ns < high_ns))
            ++count;
    }
    return count;
}

void VideoFramePace::settle()
{
    if (!m_has_frames_to_settle)
        return;
    m_has_frames_to_settle = false;
    // NB: The first few frames do not say where all of them fall: a film on a display of 60 Hz has two phases, and a
    //     place chosen after one frame may be that of the other.
    if (m_phase_count < frames_needed_to_choose)
        return;
    auto knows_where_frames_fall = m_phase_count == phases_kept;

    // With the phases an eighth of a tick away, a millisecond or two decide nothing: that is 2 ms at 60 Hz.
    // NB: The nearest frame does not count here: one frame that came at an odd time says little, and following it can
    //     cost a frame shown twice.
    auto tick_ns = m_time_per_tick_ns;
    auto room_wanted_ns = tick_ns / 8;
    auto room_now_ns = room_at(m_due_at_ns, Counting::AllFramesButTheNearest);
    if (room_now_ns >= room_wanted_ns)
        return;

    // The places to go: every sixteenth of a tick from half a tick early to half a tick late.
    static constexpr i64 steps = 16;
    auto place = [&](i64 step) { return -tick_ns / 2 + step * tick_ns / steps; };
    i64 most_room_ns = 0;
    for (i64 step = 0; step <= steps; ++step)
        most_room_ns = max(most_room_ns, room_at(place(step), Counting::EveryFrame));
    // NB: Going elsewhere can cost a frame shown twice or left out, so it has to gain something. Where the phases are
    //     all over the tick, no place does, and frames stay due as they are. With few frames kept, the place has to
    //     have a quarter of a tick to either side, which frames that all fall alike leave and a few of those that
    //     fall all over the tick do not.
    auto room_to_gain_ns = knows_where_frames_fall ? room_wanted_ns : 2 * room_wanted_ns;
    if (most_room_ns < room_now_ns + room_to_gain_ns)
        return;

    // Of the places with about the most room, the one that changes the ticks of the fewest frames, and of those the
    // nearest. For a video that has just begun, that is a place where its frames go on as they began. For one whose
    // clock drifts, it is a place that costs nothing, for as long as there is one.
    Optional<i64> best_ns;
    size_t fewest_frames_changed = 0;
    for (i64 step = 0; step <= steps; ++step) {
        auto place_ns = place(step);
        if (room_at(place_ns, Counting::EveryFrame) < most_room_ns - tick_ns / steps)
            continue;
        auto frames_changed = frames_that_change_ticks_between(m_due_at_ns, place_ns);
        if (!best_ns.has_value() || frames_changed < fewest_frames_changed
            || (frames_changed == fewest_frames_changed && abs(place_ns - m_due_at_ns) < abs(*best_ns - m_due_at_ns))) {
            best_ns = place_ns;
            fewest_frames_changed = frames_changed;
        }
    }
    m_due_at_ns = *best_ns;
}

}
