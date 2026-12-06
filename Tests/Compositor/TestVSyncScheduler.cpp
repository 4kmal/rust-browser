/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Math.h>
#include <AK/Vector.h>
#include <Compositor/DisplayBlanks.h>
#include <Compositor/VSyncScheduler.h>
#include <LibCore/EventLoop.h>
#include <LibCore/Timer.h>
#include <LibTest/TestCase.h>

TEST_CASE(requests_before_a_tick_are_coalesced)
{
    Core::EventLoop event_loop;
    int tick_count = 0;
    auto timeout = Core::Timer::create_single_shot(AK::Duration::from_milliseconds(1000), [&] { event_loop.quit(0); });
    auto after_tick = Core::Timer::create_single_shot(AK::Duration::from_milliseconds(50), [&] { event_loop.quit(0); });
    auto scheduler = Compositor::create_vsync_scheduler({}, [&](MonotonicTime) {
        ++tick_count;
        if (tick_count == 1)
            after_tick->start();
    });

    timeout->start();
    scheduler->schedule(120);
    scheduler->schedule(120);
    scheduler->schedule(120);
    event_loop.exec();

    EXPECT_EQ(tick_count, 1);
}

TEST_CASE(a_tick_callback_can_request_the_next_tick)
{
    Core::EventLoop event_loop;
    int tick_count = 0;
    auto timeout = Core::Timer::create_single_shot(AK::Duration::from_milliseconds(1000), [&] { event_loop.quit(0); });
    OwnPtr<Compositor::VSyncScheduler> scheduler;
    scheduler = Compositor::create_vsync_scheduler({}, [&](MonotonicTime) {
        if (++tick_count == 1)
            scheduler->schedule(120);
        else
            event_loop.quit(0);
    });

    timeout->start();
    scheduler->schedule(120);
    event_loop.exec();

    EXPECT_EQ(tick_count, 2);
}

TEST_CASE(a_refresh_rate_change_rearms_the_pending_tick)
{
    Core::EventLoop event_loop;
    int tick_count = 0;
    auto timeout = Core::Timer::create_single_shot(AK::Duration::from_milliseconds(1000), [&] { event_loop.quit(0); });
    auto scheduler = Compositor::create_vsync_scheduler({}, [&](MonotonicTime) {
        ++tick_count;
        event_loop.quit(0);
    });

    timeout->start();
    scheduler->schedule(0.1);
    scheduler->schedule(120);
    event_loop.exec();

    EXPECT_EQ(tick_count, 1);
}

// A display of 100 Hz by its mode whose refreshes come a little further apart, as a test tells them.
struct RefreshesOfTheDisplay {
    static constexpr double rate = 100;
    static constexpr i64 nominal_interval_ns = 10'000'000;
    static constexpr i64 interval_ns = 10'003'000;

    bool are_heard { true };
    MonotonicTime refresh_time { MonotonicTime::now() };
    // How long before a refresh the window manager begins the frame that it shows, where the test tells.
    Optional<Compositor::UsualFrameLeads> frames_begin_before_their_refresh_by;
    int times_ticks_were_wanted { 0 };

    i64 distance_from_a_refresh_ns(MonotonicTime time) const
    {
        auto since_refresh = (time - refresh_time).to_nanoseconds();
        auto into_interval = ((since_refresh % interval_ns) + interval_ns) % interval_ns;
        return min(into_interval, interval_ns - into_interval);
    }
};

class BlanksToldByTheTest final : public Compositor::DisplayBlanks {
public:
    AK_ALLOC_WITH_KMALLOC;

    explicit BlanksToldByTheTest(RefreshesOfTheDisplay& refreshes)
        : m_refreshes(refreshes)
    {
    }

    virtual void keep_watching(double) override { ++m_refreshes.times_ticks_were_wanted; }

    virtual Optional<Compositor::DisplayRefreshTimes> refresh_times_at(MonotonicTime) override
    {
        if (!m_refreshes.are_heard)
            return {};
        return Compositor::DisplayRefreshTimes {
            .refresh_time = m_refreshes.refresh_time,
            .interval = AK::Duration::from_nanoseconds(RefreshesOfTheDisplay::interval_ns),
            .frames_begin_before_their_refresh_by = m_refreshes.frames_begin_before_their_refresh_by,
        };
    }

private:
    RefreshesOfTheDisplay& m_refreshes;
};

// Runs a scheduler that follows the display until it fired as many ticks, each asking for the next. `at_tick` is
// called before the next tick is asked for, with the count of ticks so far and the scheduler.
static Vector<MonotonicTime> tick_times_of_a_scheduler_that_follows(RefreshesOfTheDisplay& refreshes, size_t tick_count, Function<void(size_t, Compositor::VSyncScheduler&)> at_tick = {})
{
    Core::EventLoop event_loop;
    Vector<MonotonicTime> tick_times;
    auto timeout = Core::Timer::create_single_shot(AK::Duration::from_milliseconds(5000), [&] { event_loop.quit(0); });
    OwnPtr<Compositor::VSyncScheduler> scheduler;
    scheduler = Compositor::create_timer_vsync_scheduler(make<BlanksToldByTheTest>(refreshes), [&](MonotonicTime tick_time) {
        tick_times.append(tick_time);
        if (at_tick)
            at_tick(tick_times.size(), *scheduler);
        if (tick_times.size() == tick_count)
            event_loop.quit(0);
        else
            scheduler->schedule(RefreshesOfTheDisplay::rate);
    });

    timeout->start();
    scheduler->schedule(RefreshesOfTheDisplay::rate);
    event_loop.exec();
    return tick_times;
}

TEST_CASE(ticks_come_at_the_refreshes_of_the_display)
{
    RefreshesOfTheDisplay refreshes;
    auto tick_times = tick_times_of_a_scheduler_that_follows(refreshes, 12);

    EXPECT_EQ(tick_times.size(), 12u);
    EXPECT_EQ(refreshes.times_ticks_were_wanted, 12);
    for (size_t i = 0; i < tick_times.size(); ++i) {
        EXPECT_EQ(refreshes.distance_from_a_refresh_ns(tick_times[i]), 0);
        if (i > 0)
            EXPECT((tick_times[i] - tick_times[i - 1]).to_nanoseconds() >= RefreshesOfTheDisplay::interval_ns);
    }
}

// The window manager begins the frame of a refresh 3.5 to 5.5 ms before it, where the tests below tell so. A frame is
// then to be done half way between 3.5 ms before one refresh and 5.5 ms before the next: 0.5015 ms after a refresh.
static constexpr Compositor::UsualFrameLeads leads_of_frames { .shortest = AK::Duration::from_microseconds(3500), .longest = AK::Duration::from_microseconds(5500) };
static constexpr i64 frames_are_done_after_a_refresh_by_ns = (RefreshesOfTheDisplay::interval_ns - 3'500'000 - 5'500'000) / 2;

TEST_CASE(a_frame_that_takes_no_time_is_painted_half_way_between_the_frames_of_the_window_manager)
{
    RefreshesOfTheDisplay refreshes;
    refreshes.frames_begin_before_their_refresh_by = leads_of_frames;
    auto tick_times = tick_times_of_a_scheduler_that_follows(refreshes, 12);

    EXPECT_EQ(tick_times.size(), 12u);
    for (size_t i = 0; i < tick_times.size(); ++i) {
        EXPECT_EQ(refreshes.distance_from_a_refresh_ns(tick_times[i] - AK::Duration::from_nanoseconds(frames_are_done_after_a_refresh_by_ns)), 0);
        EXPECT(tick_times[i] <= MonotonicTime::now());
        if (i > 0)
            EXPECT((tick_times[i] - tick_times[i - 1]).to_nanoseconds() >= RefreshesOfTheDisplay::interval_ns);
    }
}

TEST_CASE(ticks_come_sooner_by_the_time_that_frames_take)
{
    // Frames take 4 ms from their ticks, by the middle one of the times told: one frame that took 9 ms changes nothing.
    RefreshesOfTheDisplay refreshes;
    refreshes.frames_begin_before_their_refresh_by = leads_of_frames;
    static constexpr size_t ticks_until_the_time_is_known = 8;
    auto tick_times = tick_times_of_a_scheduler_that_follows(refreshes, 20, [&](size_t ticks_so_far, Compositor::VSyncScheduler& scheduler) {
        scheduler.did_finish_frame_after(AK::Duration::from_microseconds(ticks_so_far == 12 ? 9000 : 4000));
    });

    EXPECT_EQ(tick_times.size(), 20u);
    for (size_t i = 1; i < tick_times.size(); ++i) {
        EXPECT((tick_times[i] - tick_times[i - 1]).to_nanoseconds() >= RefreshesOfTheDisplay::interval_ns / 2);
        auto tick_comes_after_its_place_by = i < ticks_until_the_time_is_known ? 0 : 4'000'000;
        EXPECT_EQ(refreshes.distance_from_a_refresh_ns(tick_times[i] - AK::Duration::from_nanoseconds(frames_are_done_after_a_refresh_by_ns - tick_comes_after_its_place_by)), 0);
    }
}

TEST_CASE(ticks_stay_where_they_are_while_the_time_that_frames_take_changes_little)
{
    // The ticks are left up to 1.5 ms off their place: frames that take 1 ms leave them where frames that take no
    // time have them, and frames that take 2 ms move them.
    RefreshesOfTheDisplay refreshes;
    refreshes.frames_begin_before_their_refresh_by = leads_of_frames;
    auto tick_times = tick_times_of_a_scheduler_that_follows(refreshes, 40, [&](size_t ticks_so_far, Compositor::VSyncScheduler& scheduler) {
        scheduler.did_finish_frame_after(AK::Duration::from_microseconds(ticks_so_far <= 20 ? 1000 : 2000));
    });

    EXPECT_EQ(tick_times.size(), 40u);
    for (size_t i = 0; i < 20; ++i)
        EXPECT_EQ(refreshes.distance_from_a_refresh_ns(tick_times[i] - AK::Duration::from_nanoseconds(frames_are_done_after_a_refresh_by_ns)), 0);
    EXPECT_EQ(refreshes.distance_from_a_refresh_ns(tick_times[39] - AK::Duration::from_nanoseconds(frames_are_done_after_a_refresh_by_ns - 2'000'000)), 0);
}

TEST_CASE(a_frame_that_takes_longer_than_half_a_refresh_brings_the_ticks_forward_by_half_of_one)
{
    // Frames take 9 ms of the 10 between two refreshes: the GPU has no time to spare, and ticks that came 9 ms sooner
    // would not have the frames done sooner.
    RefreshesOfTheDisplay refreshes;
    refreshes.frames_begin_before_their_refresh_by = leads_of_frames;
    static constexpr size_t ticks_until_the_time_is_known = 8;
    auto tick_times = tick_times_of_a_scheduler_that_follows(refreshes, 20, [&](size_t, Compositor::VSyncScheduler& scheduler) {
        scheduler.did_finish_frame_after(AK::Duration::from_microseconds(9000));
    });

    EXPECT_EQ(tick_times.size(), 20u);
    for (size_t i = ticks_until_the_time_is_known; i < tick_times.size(); ++i)
        EXPECT_EQ(refreshes.distance_from_a_refresh_ns(tick_times[i] - AK::Duration::from_nanoseconds(frames_are_done_after_a_refresh_by_ns - RefreshesOfTheDisplay::interval_ns / 2)), 0);
}

TEST_CASE(ticks_move_no_more_often_than_once_in_a_second)
{
    // The first eight frames take 4 ms, which moves the ticks, and every frame after them takes no time. The ticks
    // go back to where such frames have them a second after they moved, and not before.
    RefreshesOfTheDisplay refreshes;
    refreshes.frames_begin_before_their_refresh_by = leads_of_frames;
    static constexpr size_t ticks_until_the_time_is_known = 8;
    Vector<MonotonicTime> ticks_fired_at;
    auto tick_times = tick_times_of_a_scheduler_that_follows(refreshes, 140, [&](size_t ticks_so_far, Compositor::VSyncScheduler& scheduler) {
        ticks_fired_at.append(MonotonicTime::now());
        scheduler.did_finish_frame_after(AK::Duration::from_microseconds(ticks_so_far <= ticks_until_the_time_is_known ? 4000 : 0));
    });

    EXPECT_EQ(tick_times.size(), 140u);
    auto ticks_moved_at = ticks_fired_at[ticks_until_the_time_is_known - 1];
    size_t ticks_before_the_second_was_over = 0;
    size_t ticks_after_the_second_was_over = 0;
    for (size_t i = 40; i < tick_times.size(); ++i) {
        if (ticks_fired_at[i] < ticks_moved_at + AK::Duration::from_milliseconds(950)) {
            ++ticks_before_the_second_was_over;
            EXPECT_EQ(refreshes.distance_from_a_refresh_ns(tick_times[i] - AK::Duration::from_nanoseconds(frames_are_done_after_a_refresh_by_ns - 4'000'000)), 0);
        } else if (ticks_fired_at[i - 1] > ticks_moved_at + AK::Duration::from_milliseconds(1100)) {
            ++ticks_after_the_second_was_over;
            EXPECT_EQ(refreshes.distance_from_a_refresh_ns(tick_times[i] - AK::Duration::from_nanoseconds(frames_are_done_after_a_refresh_by_ns)), 0);
        }
    }
    EXPECT(ticks_before_the_second_was_over > 0);
    EXPECT(ticks_after_the_second_was_over > 0);
}

TEST_CASE(ticks_stay_no_closer_than_half_a_refresh_where_the_frames_of_the_window_manager_come_to_be_known)
{
    RefreshesOfTheDisplay refreshes;
    auto tick_times = tick_times_of_a_scheduler_that_follows(refreshes, 12, [&](size_t ticks_so_far, Compositor::VSyncScheduler&) {
        if (ticks_so_far == 4)
            refreshes.frames_begin_before_their_refresh_by = Compositor::UsualFrameLeads { .shortest = AK::Duration::from_microseconds(5800), .longest = AK::Duration::from_microseconds(9000) };
    });

    EXPECT_EQ(tick_times.size(), 12u);
    static constexpr i64 ticks_come_after_a_refresh_by_ns = (RefreshesOfTheDisplay::interval_ns - 5'800'000 - 9'000'000) / 2;
    for (size_t i = 1; i < tick_times.size(); ++i) {
        EXPECT((tick_times[i] - tick_times[i - 1]).to_nanoseconds() >= RefreshesOfTheDisplay::interval_ns / 2);
        if (i < 4)
            EXPECT_EQ(refreshes.distance_from_a_refresh_ns(tick_times[i]), 0);
        else
            EXPECT_EQ(refreshes.distance_from_a_refresh_ns(tick_times[i] - AK::Duration::from_nanoseconds(ticks_come_after_a_refresh_by_ns)), 0);
    }
}

TEST_CASE(frames_of_the_window_manager_that_begin_at_any_time_leave_the_ticks_at_the_refreshes)
{
    // The frames began 3.5 to 14 ms before their refreshes, which come 10 ms apart.
    RefreshesOfTheDisplay refreshes;
    refreshes.frames_begin_before_their_refresh_by = Compositor::UsualFrameLeads { .shortest = AK::Duration::from_microseconds(3500), .longest = AK::Duration::from_microseconds(14000) };
    auto tick_times = tick_times_of_a_scheduler_that_follows(refreshes, 12);

    EXPECT_EQ(tick_times.size(), 12u);
    for (auto tick_time : tick_times)
        EXPECT_EQ(refreshes.distance_from_a_refresh_ns(tick_time), 0);
}

TEST_CASE(ticks_stay_where_the_frames_of_the_window_manager_had_them_once_those_are_no_longer_known)
{
    RefreshesOfTheDisplay refreshes;
    refreshes.frames_begin_before_their_refresh_by = leads_of_frames;
    auto tick_times = tick_times_of_a_scheduler_that_follows(refreshes, 12, [&](size_t ticks_so_far, Compositor::VSyncScheduler&) {
        if (ticks_so_far == 4)
            refreshes.frames_begin_before_their_refresh_by = {};
    });

    EXPECT_EQ(tick_times.size(), 12u);
    for (size_t i = 0; i < tick_times.size(); ++i)
        EXPECT_EQ(refreshes.distance_from_a_refresh_ns(tick_times[i] - AK::Duration::from_nanoseconds(frames_are_done_after_a_refresh_by_ns)), 0);
}

TEST_CASE(ticks_go_by_the_timer_until_the_blanks_of_the_display_are_heard)
{
    RefreshesOfTheDisplay refreshes;
    refreshes.are_heard = false;
    auto tick_times = tick_times_of_a_scheduler_that_follows(refreshes, 12, [&](size_t ticks_so_far, Compositor::VSyncScheduler&) {
        if (ticks_so_far == 4)
            refreshes.are_heard = true;
    });

    EXPECT_EQ(tick_times.size(), 12u);
    for (size_t i = 1; i < tick_times.size(); ++i) {
        auto since_tick_before = (tick_times[i] - tick_times[i - 1]).to_nanoseconds();
        if (i < 4) {
            // By the timer: a whole number of the intervals that the mode of the display tells.
            EXPECT_EQ(since_tick_before % RefreshesOfTheDisplay::nominal_interval_ns, 0);
            EXPECT(since_tick_before >= RefreshesOfTheDisplay::nominal_interval_ns);
            continue;
        }
        EXPECT_EQ(refreshes.distance_from_a_refresh_ns(tick_times[i]), 0);
        // NB: The first tick at a refresh is for the refresh nearest to the time that the timer would have ticked at,
        //     which is no nearer to the tick before it than half the time between two.
        EXPECT(since_tick_before >= RefreshesOfTheDisplay::interval_ns / 2);
    }
}

TEST_CASE(ticks_go_on_by_the_timer_once_the_blanks_of_the_display_are_no_longer_heard)
{
    RefreshesOfTheDisplay refreshes;
    auto tick_times = tick_times_of_a_scheduler_that_follows(refreshes, 12, [&](size_t ticks_so_far, Compositor::VSyncScheduler&) {
        if (ticks_so_far == 4)
            refreshes.are_heard = false;
    });

    EXPECT_EQ(tick_times.size(), 12u);
    for (size_t i = 5; i < tick_times.size(); ++i) {
        auto since_tick_before = (tick_times[i] - tick_times[i - 1]).to_nanoseconds();
        EXPECT_EQ(since_tick_before % RefreshesOfTheDisplay::nominal_interval_ns, 0);
        EXPECT(since_tick_before >= RefreshesOfTheDisplay::nominal_interval_ns);
    }
}

TEST_CASE(a_display_whose_refreshes_turn_out_to_come_later_gets_no_tick_twice)
{
    for (i64 later_by_ns : { 1'000ll, 40'000ll, 2'000'000ll, 4'900'000ll }) {
        RefreshesOfTheDisplay refreshes;
        auto tick_times = tick_times_of_a_scheduler_that_follows(refreshes, 12, [&](size_t ticks_so_far, Compositor::VSyncScheduler&) {
            if (ticks_so_far >= 4 && ticks_so_far < 8)
                refreshes.refresh_time += AK::Duration::from_nanoseconds(later_by_ns);
        });

        EXPECT_EQ(tick_times.size(), 12u);
        for (size_t i = 1; i < tick_times.size(); ++i) {
            EXPECT((tick_times[i] - tick_times[i - 1]).to_nanoseconds() >= RefreshesOfTheDisplay::interval_ns);
            if (i >= 8)
                EXPECT_EQ(refreshes.distance_from_a_refresh_ns(tick_times[i]), 0);
        }
    }
}

TEST_CASE(a_display_whose_refreshes_turn_out_to_come_sooner_gets_its_ticks_no_closer_than_half_a_refresh)
{
    for (i64 sooner_by_ns : { 1'000ll, 40'000ll, 2'000'000ll, 4'900'000ll }) {
        RefreshesOfTheDisplay refreshes;
        auto tick_times = tick_times_of_a_scheduler_that_follows(refreshes, 12, [&](size_t ticks_so_far, Compositor::VSyncScheduler&) {
            if (ticks_so_far >= 4 && ticks_so_far < 8)
                refreshes.refresh_time = refreshes.refresh_time - AK::Duration::from_nanoseconds(sooner_by_ns);
        });

        EXPECT_EQ(tick_times.size(), 12u);
        for (size_t i = 1; i < tick_times.size(); ++i) {
            EXPECT((tick_times[i] - tick_times[i - 1]).to_nanoseconds() >= RefreshesOfTheDisplay::interval_ns / 2);
            if (i >= 8)
                EXPECT_EQ(refreshes.distance_from_a_refresh_ns(tick_times[i]), 0);
        }
    }
}

TEST_CASE(a_tick_that_is_fired_at_once_fires_once_for_a_refresh_whose_time_moves_by_a_hair)
{
    Core::EventLoop event_loop;
    RefreshesOfTheDisplay refreshes;
    i64 tick_count = 0;
    Optional<MonotonicTime> time_of_first_tick;
    auto scheduler = Compositor::create_timer_vsync_scheduler(make<BlanksToldByTheTest>(refreshes), [&](MonotonicTime tick_time) {
        ++tick_count;
        if (!time_of_first_tick.has_value())
            time_of_first_tick = tick_time;
    });

    scheduler->schedule(RefreshesOfTheDisplay::rate);
    EXPECT(scheduler->fire_tick_whose_time_has_passed(Compositor::VSyncScheduler::FrameToPaint::No));
    EXPECT_EQ(tick_count, 1);
    VERIFY(time_of_first_tick.has_value());
    EXPECT(*time_of_first_tick <= MonotonicTime::now());

    // NB: With every blank that is heard, the refresh times are known a little better.
    for (i64 moved_by_ns : { 3'000ll, -7'000ll, 25'000ll }) {
        refreshes.refresh_time += AK::Duration::from_nanoseconds(moved_by_ns);
        scheduler->schedule(RefreshesOfTheDisplay::rate);
        if (scheduler->fire_tick_whose_time_has_passed(Compositor::VSyncScheduler::FrameToPaint::No))
            scheduler->schedule(RefreshesOfTheDisplay::rate);
    }
    // NB: The next refresh may have come meanwhile, on a PC that has much else to do. No more ticks fired than the
    //     display had refreshes, though.
    auto refreshes_since_first_tick = (MonotonicTime::now() - *time_of_first_tick).to_nanoseconds() / RefreshesOfTheDisplay::interval_ns;
    EXPECT(tick_count <= 1 + refreshes_since_first_tick);
}
