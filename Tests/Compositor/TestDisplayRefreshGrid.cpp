/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Function.h>
#include <AK/Math.h>
#include <AK/Time.h>
#include <Compositor/DisplayRefreshGrid.h>
#include <LibTest/TestCase.h>

using Compositor::DisplayRefreshGrid;
using Compositor::FrameLeads;

// A display of 60 Hz by its mode, which refreshes a little faster: 60.0016 times a second.
static constexpr i64 nominal_ns = 16'666'667;
static constexpr i64 interval_ns = 16'666'220;
static constexpr i64 first_blank_ns = 5'000'000'000'123;

static MonotonicTime time_at(i64 nanoseconds)
{
    return MonotonicTime {} + AK::Duration::from_nanoseconds(nanoseconds);
}

static i64 time_of_blank(i64 number)
{
    return first_blank_ns + number * interval_ns;
}

static DisplayRefreshGrid grid_of_the_display()
{
    DisplayRefreshGrid grid;
    grid.set_nominal_interval(AK::Duration::from_nanoseconds(nominal_ns));
    return grid;
}

// How far a refresh time that the grid tells of is from the nearest refresh of the display.
static i64 distance_from_a_refresh_ns(Compositor::DisplayRefreshTimes const& times)
{
    auto since_first = times.refresh_time.nanoseconds() - first_blank_ns;
    auto into_interval = ((since_first % interval_ns) + interval_ns) % interval_ns;
    return min(into_interval, interval_ns - into_interval);
}

// The same numbers at every run, between 0 and `below`.
class Lateness {
public:
    i64 next(i64 below)
    {
        m_state = m_state * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<i64>((m_state >> 33) % static_cast<u64>(below));
    }

private:
    u64 m_state { 20261206 };
};

TEST_CASE(a_display_whose_blanks_are_heard_on_time_is_told_exactly)
{
    auto grid = grid_of_the_display();
    for (i64 number = 0; number < 100; ++number)
        grid.blank_was_heard_at(time_at(time_of_blank(number)));

    auto times = grid.times_at(time_at(time_of_blank(99)));
    VERIFY(times.has_value());
    EXPECT(distance_from_a_refresh_ns(*times) <= 1);
    EXPECT_EQ(times->interval.to_nanoseconds(), interval_ns);
}

TEST_CASE(too_few_blanks_tell_nothing)
{
    auto grid = grid_of_the_display();
    for (i64 number = 0; number + 1 < static_cast<i64>(DisplayRefreshGrid::blanks_needed); ++number) {
        grid.blank_was_heard_at(time_at(time_of_blank(number)));
        EXPECT(!grid.times_at(time_at(time_of_blank(number))).has_value());
    }
    auto number_of_the_blank_that_is_enough = static_cast<i64>(DisplayRefreshGrid::blanks_needed) - 1;
    grid.blank_was_heard_at(time_at(time_of_blank(number_of_the_blank_that_is_enough)));
    EXPECT(grid.times_at(time_at(time_of_blank(number_of_the_blank_that_is_enough))).has_value());
}

TEST_CASE(a_display_that_is_not_told_its_mode_tells_nothing)
{
    DisplayRefreshGrid grid;
    for (i64 number = 0; number < 100; ++number)
        grid.blank_was_heard_at(time_at(time_of_blank(number)));
    EXPECT(!grid.times_at(time_at(time_of_blank(99))).has_value());
}

TEST_CASE(blanks_that_are_heard_a_little_late_move_the_refresh_times_by_little)
{
    auto grid = grid_of_the_display();
    Lateness lateness;
    // NB: A thread wakes up to a tenth of a millisecond after the blank that it waited for.
    static constexpr i64 most_lateness_ns = 100'000;
    for (i64 number = 0; number < 600; ++number) {
        grid.blank_was_heard_at(time_at(time_of_blank(number) + lateness.next(most_lateness_ns)));
        if (number < static_cast<i64>(DisplayRefreshGrid::blanks_kept))
            continue;
        auto times = grid.times_at(time_at(time_of_blank(number)));
        VERIFY(times.has_value());
        // The refresh times are told half as late as the blanks are heard, give or take what one blank moves them by.
        EXPECT(distance_from_a_refresh_ns(*times) < most_lateness_ns);
        EXPECT(AK::abs(times->interval.to_nanoseconds() - interval_ns) < 2'000);
    }
}

TEST_CASE(a_blank_that_is_heard_long_after_it_came_is_left_out)
{
    auto grid = grid_of_the_display();
    for (i64 number = 0; number < 100; ++number) {
        auto late_by_ns = number == 70 ? 3'000'000 : 0;
        grid.blank_was_heard_at(time_at(time_of_blank(number) + late_by_ns));
        if (number < 70)
            continue;
        auto times = grid.times_at(time_at(time_of_blank(number)));
        VERIFY(times.has_value());
        EXPECT(distance_from_a_refresh_ns(*times) <= 1);
        EXPECT_EQ(times->interval.to_nanoseconds(), interval_ns);
    }
}

TEST_CASE(a_blank_among_the_first_that_is_heard_long_after_it_came_is_left_out)
{
    auto grid = grid_of_the_display();
    for (i64 number = 0; number < 20; ++number) {
        auto late_by_ns = number == 5 ? 3'000'000 : 0;
        grid.blank_was_heard_at(time_at(time_of_blank(number) + late_by_ns));
    }
    auto times = grid.times_at(time_at(time_of_blank(19)));
    VERIFY(times.has_value());
    EXPECT(distance_from_a_refresh_ns(*times) <= 1);
    EXPECT_EQ(times->interval.to_nanoseconds(), interval_ns);
}

TEST_CASE(blanks_that_were_slept_through_are_counted)
{
    auto grid = grid_of_the_display();
    i64 blanks_heard = 0;
    for (i64 number = 0; number < 300; ++number) {
        // Every third blank, and then five in a row.
        if (number % 3 == 1 || (number > 200 && number < 206))
            continue;
        grid.blank_was_heard_at(time_at(time_of_blank(number)));
        if (++blanks_heard < static_cast<i64>(DisplayRefreshGrid::blanks_needed))
            continue;
        auto times = grid.times_at(time_at(time_of_blank(number)));
        VERIFY(times.has_value());
        EXPECT(distance_from_a_refresh_ns(*times) <= 1);
        EXPECT_EQ(times->interval.to_nanoseconds(), interval_ns);
    }
}

TEST_CASE(a_wait_that_ends_at_once_counts_no_blank)
{
    auto grid = grid_of_the_display();
    for (i64 number = 0; number < 100; ++number) {
        grid.blank_was_heard_at(time_at(time_of_blank(number)));
        grid.blank_was_heard_at(time_at(time_of_blank(number) + 150'000));
        grid.blank_was_heard_at(time_at(time_of_blank(number) + 300'000));
    }
    auto times = grid.times_at(time_at(time_of_blank(99)));
    VERIFY(times.has_value());
    EXPECT(distance_from_a_refresh_ns(*times) <= 1);
    EXPECT_EQ(times->interval.to_nanoseconds(), interval_ns);
}

TEST_CASE(a_display_whose_blanks_are_no_longer_heard_tells_nothing)
{
    auto grid = grid_of_the_display();
    for (i64 number = 0; number < 100; ++number)
        grid.blank_was_heard_at(time_at(time_of_blank(number)));
    auto last_ns = time_of_blank(99);

    EXPECT(grid.times_at(time_at(last_ns + DisplayRefreshGrid::longest_time_since_a_blank_ns)).has_value());
    EXPECT(!grid.times_at(time_at(last_ns + DisplayRefreshGrid::longest_time_since_a_blank_ns + 1)).has_value());
    // NB: Another thread hears the blanks, so the last may have been heard after the time that is asked for.
    EXPECT(grid.times_at(time_at(last_ns - 1'000'000)).has_value());
}

TEST_CASE(blanks_that_are_heard_again_after_a_pause_tell_the_refresh_times_anew)
{
    auto grid = grid_of_the_display();
    for (i64 number = 0; number < 100; ++number)
        grid.blank_was_heard_at(time_at(time_of_blank(number)));

    // Ten seconds on, at other times than a line through the blanks from before would tell.
    static constexpr i64 moved_by_ns = 7'000'000;
    auto time_of_later_blank = [](i64 number) { return time_of_blank(700 + number) + moved_by_ns; };
    for (i64 number = 0; number < static_cast<i64>(DisplayRefreshGrid::blanks_needed); ++number) {
        EXPECT(!grid.times_at(time_at(time_of_later_blank(number))).has_value());
        grid.blank_was_heard_at(time_at(time_of_later_blank(number)));
    }
    auto times = grid.times_at(time_at(time_of_later_blank(DisplayRefreshGrid::blanks_needed)));
    VERIFY(times.has_value());
    EXPECT(AK::abs(distance_from_a_refresh_ns(*times) - moved_by_ns) <= 1);
    EXPECT_EQ(times->interval.to_nanoseconds(), interval_ns);
}

TEST_CASE(a_display_that_refreshes_at_other_times_than_before_is_told_anew)
{
    auto grid = grid_of_the_display();
    for (i64 number = 0; number < 100; ++number)
        grid.blank_was_heard_at(time_at(time_of_blank(number)));

    // NB: A display begins its refreshes anew where its mode is set, to the same mode too.
    static constexpr i64 moved_by_ns = 6'000'000;
    Optional<Compositor::DisplayRefreshTimes> times;
    for (i64 number = 100; number < 140; ++number) {
        grid.blank_was_heard_at(time_at(time_of_blank(number) + moved_by_ns));
        times = grid.times_at(time_at(time_of_blank(number) + moved_by_ns));
        // The refresh times are those from before, or none, or the new ones: never between the two.
        if (times.has_value())
            EXPECT(distance_from_a_refresh_ns(*times) <= 1 || AK::abs(distance_from_a_refresh_ns(*times) - moved_by_ns) <= 1);
    }
    VERIFY(times.has_value());
    EXPECT(AK::abs(distance_from_a_refresh_ns(*times) - moved_by_ns) <= 1);
}

TEST_CASE(a_display_in_another_mode_than_it_was_told_tells_nothing)
{
    // The mode says 60 Hz, and the blanks come 75 times a second.
    auto grid = grid_of_the_display();
    for (i64 number = 0; number < 400; ++number) {
        auto time_ns = first_blank_ns + number * 13'333'000;
        grid.blank_was_heard_at(time_at(time_ns));
        EXPECT(!grid.times_at(time_at(time_ns)).has_value());
    }
}

TEST_CASE(a_display_that_is_told_another_mode_tells_its_refresh_times_anew)
{
    auto grid = grid_of_the_display();
    for (i64 number = 0; number < 100; ++number)
        grid.blank_was_heard_at(time_at(time_of_blank(number)));
    EXPECT(grid.times_at(time_at(time_of_blank(99))).has_value());

    grid.set_nominal_interval(AK::Duration::from_nanoseconds(nominal_ns));
    EXPECT(grid.times_at(time_at(time_of_blank(99))).has_value());

    grid.set_nominal_interval(AK::Duration::from_nanoseconds(5'000'000));
    EXPECT(!grid.times_at(time_at(time_of_blank(99))).has_value());
    static constexpr i64 interval_at_200_hz_ns = 5'000'130;
    for (i64 number = 0; number < 100; ++number)
        grid.blank_was_heard_at(time_at(time_of_blank(100) + number * interval_at_200_hz_ns));
    auto times = grid.times_at(time_at(time_of_blank(100) + 99 * interval_at_200_hz_ns));
    VERIFY(times.has_value());
    EXPECT_EQ(times->interval.to_nanoseconds(), interval_at_200_hz_ns);
}

static AK::Duration milliseconds(double value)
{
    return AK::Duration::from_nanoseconds(static_cast<i64>(value * 1'000'000.0));
}

TEST_CASE(the_shortest_and_the_longest_time_that_frames_began_before_their_refreshes_are_told)
{
    // A display of 60 Hz beside one of 200 Hz: the window manager makes a frame every 5 ms, and the one that a refresh
    // of the slower display shows began now 11.7, now 8.3, now 10 ms before it.
    FrameLeads leads;
    static constexpr double leads_ms[] = { 11.7, 8.3, 10.0 };
    for (i64 refresh = 0; refresh < 60; ++refresh)
        leads.a_frame_began_before_its_refresh_by(milliseconds(leads_ms[refresh % 3]), time_at(time_of_blank(refresh)));

    auto usual = leads.usual_at(time_at(time_of_blank(60)));
    VERIFY(usual.has_value());
    EXPECT_EQ(usual->shortest.to_nanoseconds(), 8'300'000);
    EXPECT_EQ(usual->longest.to_nanoseconds(), 11'700'000);
}

TEST_CASE(frames_that_all_began_as_long_before_their_refreshes_tell_one_time)
{
    FrameLeads leads;
    for (i64 refresh = 0; refresh < 60; ++refresh)
        leads.a_frame_began_before_its_refresh_by(milliseconds(15.2), time_at(time_of_blank(refresh)));

    auto usual = leads.usual_at(time_at(time_of_blank(60)));
    VERIFY(usual.has_value());
    EXPECT_EQ(usual->shortest.to_nanoseconds(), 15'200'000);
    EXPECT_EQ(usual->longest.to_nanoseconds(), 15'200'000);
}

TEST_CASE(a_few_frames_that_began_at_other_times_are_left_out)
{
    // Of 60 frames, three began later before their refreshes than is usual and three sooner: the window manager was
    // late with them, or it left a refresh out. A quarter of the frames is left out at either end.
    FrameLeads leads;
    static constexpr double leads_ms[] = { 11.7, 8.3, 10.0 };
    for (i64 refresh = 0; refresh < 60; ++refresh) {
        auto lead_ms = leads_ms[refresh % 3];
        if (refresh % 20 == 7)
            lead_ms = 3.4;
        else if (refresh % 20 == 13)
            lead_ms = 26.9;
        leads.a_frame_began_before_its_refresh_by(milliseconds(lead_ms), time_at(time_of_blank(refresh)));
    }

    auto usual = leads.usual_at(time_at(time_of_blank(60)));
    VERIFY(usual.has_value());
    EXPECT_EQ(usual->shortest.to_nanoseconds(), 8'300'000);
    EXPECT_EQ(usual->longest.to_nanoseconds(), 11'700'000);
}

TEST_CASE(too_few_frames_tell_nothing_of_when_they_begin)
{
    FrameLeads leads;
    for (i64 refresh = 0; refresh + 1 < static_cast<i64>(FrameLeads::leads_needed); ++refresh) {
        leads.a_frame_began_before_its_refresh_by(milliseconds(10), time_at(time_of_blank(refresh)));
        EXPECT(!leads.usual_at(time_at(time_of_blank(refresh))).has_value());
    }
    leads.a_frame_began_before_its_refresh_by(milliseconds(10), time_at(time_of_blank(FrameLeads::leads_needed)));
    EXPECT(leads.usual_at(time_at(time_of_blank(FrameLeads::leads_needed))).has_value());
}

TEST_CASE(frames_that_began_long_ago_no_longer_count)
{
    // The frames began 3.2 ms before their refreshes, and then 8.3 ms. Once only the later ones are among those kept,
    // they alone tell the times.
    FrameLeads leads;
    for (i64 refresh = 0; refresh < static_cast<i64>(FrameLeads::leads_kept); ++refresh)
        leads.a_frame_began_before_its_refresh_by(milliseconds(3.2), time_at(time_of_blank(refresh)));
    EXPECT_EQ(leads.usual_at(time_at(time_of_blank(FrameLeads::leads_kept))).value().shortest.to_nanoseconds(), 3'200'000);

    for (i64 refresh = 0; refresh < static_cast<i64>(FrameLeads::leads_kept); ++refresh)
        leads.a_frame_began_before_its_refresh_by(milliseconds(8.3), time_at(time_of_blank(FrameLeads::leads_kept + refresh)));
    auto usual = leads.usual_at(time_at(time_of_blank(2 * FrameLeads::leads_kept)));
    EXPECT_EQ(usual.value().shortest.to_nanoseconds(), 8'300'000);
    EXPECT_EQ(usual.value().longest.to_nanoseconds(), 8'300'000);
}

TEST_CASE(frames_that_are_no_longer_heard_of_tell_nothing)
{
    FrameLeads leads;
    for (i64 refresh = 0; refresh < 60; ++refresh)
        leads.a_frame_began_before_its_refresh_by(milliseconds(10), time_at(time_of_blank(refresh)));
    auto last_ns = time_of_blank(59);

    EXPECT(leads.usual_at(time_at(last_ns + FrameLeads::longest_time_since_a_frame_ns)).has_value());
    EXPECT(!leads.usual_at(time_at(last_ns + FrameLeads::longest_time_since_a_frame_ns + 1)).has_value());

    leads.forget();
    EXPECT(!leads.usual_at(time_at(last_ns)).has_value());
}
