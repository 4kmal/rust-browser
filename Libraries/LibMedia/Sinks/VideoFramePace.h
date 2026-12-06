/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Array.h>
#include <AK/Time.h>
#include <AK/Types.h>
#include <LibMedia/Export.h>

namespace Media {

// Keeps the frames of a video in step with the ticks of the display that shows them.
//
// A display shows a new picture at each of its ticks, and a frame of a video goes on show at the first tick by which
// its time has come. Where the times of the frames fall close to the ticks, very little decides that: the times of the
// frames are rounded to milliseconds, and the clock of a sound device jumps by a millisecond or two. One tick then
// finds a frame a hair short of its time and shows the one before it again, and the next finds two frames due and
// leaves one out. A video of 60 frames a second on a display of 60 Hz loses up to a third of its frames that way, for
// as long as the two stay close, which can be the whole video.
//
// So a frame is due when it is late by a certain time, and that time is not always zero. It is chosen to be far from
// the phases of the frames taken lately, a frame's phase being how late it was, counted from the tick before: its
// lateness modulo the time from one tick to the next. Frames whose times fall on the ticks are then due half a tick
// before or after their time, where a millisecond either way changes nothing.
//
// The time is chosen once twelve frames were taken, and anew only when the phases come close to it, which they do where
// the clock of the video drifts against that of the display (59.94 frames a second on 60 Hz). A frame is then shown
// twice or left out, once, as it must be. A video whose frames fall all over the ticks (60 frames a second on 144 Hz)
// has no place far from them, and its frames stay due at their own times.
class MEDIA_API VideoFramePace {
public:
    // How late a frame is when it is due: between half a tick early and half a tick late, and zero until the frames
    // that were taken say otherwise.
    AK::Duration lateness_frames_are_due_at() const { return AK::Duration::from_nanoseconds(m_due_at_ns); }

    // A frame was taken as due when it was this late, while the time of the video went on by `time_per_tick` from one
    // tick of the display to the next.
    void frame_was_taken(AK::Duration lateness, AK::Duration time_per_tick);

    // Chooses anew how late a frame is when it is due, where the frames taken since call for it. This is for the end
    // of an update, not for the middle of one: the frames of one update are all chosen alike.
    void settle();

    // The video stood still or went elsewhere, or its ticks ended: the frames before say nothing of those to come.
    void forget();

private:
    // NB: Enough frames to tell a place that none of them comes near from a place that a few happened to miss.
    static constexpr size_t phases_kept = 48;
    static constexpr size_t frames_needed_to_choose = 12;

    enum class Counting : u8 {
        EveryFrame,
        AllFramesButTheNearest,
    };
    i64 room_at(i64 due_at_ns, Counting) const;
    size_t frames_that_change_ticks_between(i64 from_ns, i64 to_ns) const;

    Array<i64, phases_kept> m_phases_ns {};
    size_t m_phase_count { 0 };
    size_t m_next_phase { 0 };
    bool m_has_frames_to_settle { false };
    i64 m_time_per_tick_ns { 0 };
    i64 m_due_at_ns { 0 };
};

}
