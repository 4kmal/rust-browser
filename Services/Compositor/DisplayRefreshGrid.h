/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Array.h>
#include <AK/Optional.h>
#include <AK/Time.h>
#include <AK/Types.h>

namespace Compositor {

// How long before a refresh the window manager began the frame that the refresh showed: the shortest and the longest
// of the times that are usual. See FrameLeads.
struct UsualFrameLeads {
    AK::Duration shortest;
    AK::Duration longest;
};

// When a display begins its refreshes: one of the times, and the time from one to the next.
struct DisplayRefreshTimes {
    MonotonicTime refresh_time;
    AK::Duration interval;
    // None where nothing is known of the frames of the window manager.
    Optional<UsualFrameLeads> frames_begin_before_their_refresh_by {};
};

// Works out when a display refreshes from the vertical blanks that a thread heard of.
//
// A thread that waits for the blanks of a display wakes a little after each, now and then long after it, and sleeps
// through some. The blanks themselves come as evenly as anything in the PC does, so a straight line through the times
// of the last ones says when the display refreshes better than any one of them does: where the line is, and how steep.
class DisplayRefreshGrid {
public:
    // The time from one refresh to the next as the mode of the display has it. It numbers the first blanks: one that
    // came after twice the time is the second after the blank before it.
    void set_nominal_interval(AK::Duration);

    void blank_was_heard_at(MonotonicTime);

    // None before enough blanks were heard, and none once the last was heard too long ago for the line to hold: the
    // display sleeps, or nobody waits for its blanks.
    Optional<DisplayRefreshTimes> times_at(MonotonicTime now) const;

    void forget();

    // NB: A second of blanks at 60 Hz. One that the thread heard a millisecond late moves the line by a sixteenth of
    //     that.
    static constexpr size_t blanks_kept = 64;
    static constexpr size_t blanks_needed = 16;
    // How long after the last blank the line still says when the display refreshes.
    static constexpr i64 longest_time_since_a_blank_ns = 250'000'000;

private:
    // NB: A thread that is late this often in a row is not late: the display refreshes at other times than it did.
    static constexpr size_t blanks_off_the_line_that_begin_anew = 8;

    struct Blank {
        i64 number { 0 };
        i64 time_ns { 0 };
    };

    // The time of the blank with a number, and the time from one blank to the next.
    struct Line {
        i64 number { 0 };
        i64 time_ns { 0 };
        double interval_ns { 0 };

        double time_from_ns(i64 from_ns, i64 number_of_blank) const
        {
            return static_cast<double>(time_ns - from_ns) + static_cast<double>(number_of_blank - number) * interval_ns;
        }
    };

    void begin_with(i64 time_ns);
    void keep(Blank);
    void draw_the_line();
    Optional<Line> line_through_blanks(Optional<Line> const& leaving_out_those_off) const;

    i64 m_nominal_interval_ns { 0 };
    Array<Blank, blanks_kept> m_blanks {};
    size_t m_blank_count { 0 };
    size_t m_next_blank { 0 };
    Optional<Blank> m_last_blank;
    size_t m_blanks_off_the_line { 0 };
    Optional<Line> m_line;
};

// Keeps how long before the refreshes of a display the window manager began the frames that they showed.
//
// A window manager that puts the windows together itself does so in frames of its own, and a refresh of a display
// shows one of them: what a window presents after that frame began waits for the next refresh. Where the window
// manager makes a frame for each refresh, each begins as long before its refresh as the others do. Where it makes its
// frames by the clock of another display (Windows makes them as often as the fastest display refreshes), a slower
// display is handed one of several, and the one that it is handed begins now sooner and now later before the refresh.
//
// So a window whose pictures are ready about when those frames begin has now two of them in one refresh and now none.
// They are farthest from that when they are ready half way between the latest that the frame of one refresh begins
// and the earliest that the frame of the next one does, which the shortest and the longest of the times tell.
//
// Some frames begin at other times than is usual: the window manager was late with one, or made another for a window
// whose picture came late. The quarter of the frames at either end is left out for that, which leaves the middle of
// the times where it is: half way between two of them is as far from the middle half as from all.
class FrameLeads {
public:
    void a_frame_began_before_its_refresh_by(AK::Duration, MonotonicTime now);

    // None before enough frames were heard of, and none once the last was heard of too long ago.
    Optional<UsualFrameLeads> usual_at(MonotonicTime now) const;

    void forget();

    // NB: The frames of two seconds at 60 Hz and of more than half a second at 200 Hz, which is long enough for the
    //     clock of the window manager to have been at every place that it takes against the refreshes of a display.
    static constexpr size_t leads_kept = 128;
    static constexpr size_t leads_needed = 16;
    static constexpr size_t part_of_the_leads_left_out_at_either_end = 4;
    static constexpr i64 longest_time_since_a_frame_ns = 1'000'000'000;

private:
    Array<i64, leads_kept> m_leads_ns {};
    size_t m_lead_count { 0 };
    size_t m_next_lead { 0 };
    Optional<MonotonicTime> m_last_frame_heard_of_at;
};

}
