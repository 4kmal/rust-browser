/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Array.h>
#include <AK/Span.h>
#include <AK/Time.h>
#include <LibMedia/Sinks/VideoFramePace.h>
#include <LibTest/TestCase.h>

namespace {

constexpr i64 tick_at_60_us = 16'667;
constexpr i64 tick_at_144_us = 6'944;

// A display that ticks every `tick_us` of the video's time, and frames that the pace is told of as a sink would tell
// it: each taken at the first tick at which it is as late as frames are due at.
struct Frames {
    explicit Frames(i64 tick_us)
        : tick_us(tick_us)
    {
    }

    // Numbers that look random and are the same every time: from -most to +most.
    i64 noise(i64 most)
    {
        state = state * 1664525u + 1013904223u;
        if (most == 0)
            return 0;
        return static_cast<i64>(state >> 8) % (2 * most + 1) - most;
    }

    // A frame whose time is `phase_us` before a tick, taken at the first tick at which it is as late as frames are
    // due at. Answers how many ticks after that one it was taken, which is less than none for a tick before it.
    i64 take(i64 phase_us)
    {
        auto due_at_us = pace.lateness_frames_are_due_at().to_microseconds();
        auto lateness_us = phase_us;
        i64 ticks_waited = 0;
        while (lateness_us - tick_us >= due_at_us) {
            lateness_us -= tick_us;
            --ticks_waited;
        }
        while (lateness_us < due_at_us) {
            lateness_us += tick_us;
            ++ticks_waited;
        }
        if (last_ticks_waited.has_value() && ticks_waited > *last_ticks_waited)
            ++shown_twice;
        if (last_ticks_waited.has_value() && ticks_waited < *last_ticks_waited)
            ++left_out;
        last_ticks_waited = ticks_waited;
        pace.frame_was_taken(AK::Duration::from_microseconds(lateness_us), AK::Duration::from_microseconds(tick_us));
        pace.settle();
        ++taken;
        return ticks_waited;
    }

    // Frames whose phases go round `phases_us`, each off by up to `noise_us`.
    void take(ReadonlySpan<i64> phases_us, size_t count, i64 noise_us)
    {
        for (size_t i = 0; i < count; ++i)
            (void)take(phases_us[taken % phases_us.size()] + noise(noise_us));
    }

    i64 due_at_us() const { return pace.lateness_frames_are_due_at().to_microseconds(); }

    // How far a frame of this phase is from being taken at another tick.
    i64 room_us(i64 phase_us) const
    {
        auto distance = abs(((phase_us - due_at_us()) % tick_us + tick_us) % tick_us);
        return min(distance, tick_us - distance);
    }

    i64 tick_us;
    Media::VideoFramePace pace;
    u32 state { 1 };
    size_t taken { 0 };
    // Frames that went on show a tick later than the one before them did, which was then shown twice, and a tick
    // earlier, for which the one before was left out.
    size_t shown_twice { 0 };
    size_t left_out { 0 };
    Optional<i64> last_ticks_waited;
};

}

TEST_CASE(frames_are_due_at_their_own_time_until_twelve_were_taken)
{
    Frames frames { tick_at_60_us };
    frames.take(Array<i64, 1> { 200 }, 11, 0);
    EXPECT_EQ(frames.due_at_us(), 0);
    frames.take(Array<i64, 1> { 200 }, 1, 0);
    EXPECT(frames.due_at_us() != 0);
}

TEST_CASE(frames_whose_times_fall_just_before_the_ticks_are_due_long_before_their_time)
{
    // The frames were taken at the tick that their time fell just before, and go on being taken there.
    Frames frames { tick_at_60_us };
    frames.take(Array<i64, 1> { 700 }, 200, 500);
    EXPECT(frames.due_at_us() <= -tick_at_60_us / 4);
    EXPECT(frames.due_at_us() >= -tick_at_60_us / 2);
    EXPECT_EQ(frames.shown_twice, 0u);
    EXPECT_EQ(frames.left_out, 0u);
}

TEST_CASE(frames_whose_times_fall_just_after_the_ticks_are_due_long_after_their_time)
{
    // The frames waited for the tick after, and go on waiting for it.
    Frames frames { tick_at_60_us };
    frames.take(Array<i64, 1> { -700 }, 200, 500);
    EXPECT(frames.due_at_us() >= tick_at_60_us / 4);
    EXPECT(frames.due_at_us() <= tick_at_60_us / 2);
    EXPECT_EQ(frames.shown_twice, 0u);
    EXPECT_EQ(frames.left_out, 0u);
}

TEST_CASE(frames_whose_times_fall_on_the_ticks_are_taken_at_one_tick_once_twelve_were_taken)
{
    // The times of the frames are on the ticks to within a millisecond and a half either way, so that the first twelve
    // are taken at one tick or the other as it happens.
    for (u32 seed = 1; seed <= 20; ++seed) {
        Frames frames { tick_at_60_us };
        frames.state = seed;
        frames.take(Array<i64, 1> { 0 }, 13, 1500);
        auto shown_twice = frames.shown_twice;
        auto left_out = frames.left_out;
        frames.take(Array<i64, 1> { 0 }, 2000, 1500);
        EXPECT_EQ(frames.shown_twice, shown_twice);
        EXPECT_EQ(frames.left_out, left_out);
        EXPECT(abs(frames.due_at_us()) >= tick_at_60_us / 4);
    }
}

TEST_CASE(frames_whose_times_fall_between_the_ticks_stay_due_at_their_time)
{
    Frames frames { tick_at_60_us };
    frames.take(Array<i64, 1> { 8'000 }, 500, 1500);
    EXPECT_EQ(frames.due_at_us(), 0);
}

TEST_CASE(a_film_on_a_display_of_60_hz_is_due_between_its_two_phases)
{
    // 24 frames a second are two and a half ticks to a frame: every other frame falls half a tick later.
    for (i64 phase_us = 0; phase_us < tick_at_60_us / 2; phase_us += 500) {
        Frames frames { tick_at_60_us };
        Array<i64, 2> phases_us { phase_us, phase_us + tick_at_60_us / 2 };
        // NB: Two phases leave less room than one, so they are told from frames all over the tick only when as many
        //     frames were taken as are kept.
        frames.take(phases_us, 50, 1000);
        // Every frame keeps its tick from then on: three ticks, two ticks, three ticks.
        auto ticks_waited_by_one = frames.take(phases_us[0] + frames.noise(1000));
        auto ticks_waited_by_the_other = frames.take(phases_us[1] + frames.noise(1000));
        for (size_t frame = 0; frame < 1000; ++frame) {
            EXPECT_EQ(frames.take(phases_us[0] + frames.noise(1000)), ticks_waited_by_one);
            EXPECT_EQ(frames.take(phases_us[1] + frames.noise(1000)), ticks_waited_by_the_other);
        }
        // NB: A millisecond of that is what each frame is off by.
        EXPECT(frames.room_us(phases_us[0]) >= 2'000);
        EXPECT(frames.room_us(phases_us[1]) >= 2'000);
    }
}

TEST_CASE(frames_all_over_the_ticks_stay_due_at_their_time)
{
    // 60 frames a second on a display of 144 Hz: five phases, 1.4 ms apart, each a millisecond off either way.
    for (u32 seed = 1; seed <= 20; ++seed) {
        Frames frames { tick_at_144_us };
        frames.state = seed;
        frames.take(Array<i64, 5> { 300, 1'689, 3'078, 4'467, 5'856 }, 3000, 1000);
        EXPECT_EQ(frames.due_at_us(), 0);
    }
}

TEST_CASE(one_frame_at_an_odd_time_changes_nothing)
{
    Frames frames { tick_at_60_us };
    frames.take(Array<i64, 1> { 700 }, 100, 500);
    auto due_at_us = frames.due_at_us();
    // A frame whose time is right where frames are due at.
    (void)frames.take(due_at_us + 100);
    frames.take(Array<i64, 1> { 700 }, 100, 500);
    EXPECT_EQ(frames.due_at_us(), due_at_us);
}

TEST_CASE(a_clock_that_is_slower_than_the_display_has_a_frame_shown_twice_for_each_tick_that_it_loses)
{
    // 59.94 frames a second on 60 Hz: each frame falls 17 microseconds later against the ticks than the one before,
    // so is 17 less late at its tick, and after 1000 frames one more tick has gone by than frames.
    Frames frames { tick_at_60_us };
    i64 phase_us = 9'000;
    for (size_t frame = 0; frame < 5000; ++frame) {
        (void)frames.take(phase_us + frames.noise(1000));
        phase_us -= 17;
    }
    // 85 ms in all: five ticks.
    EXPECT_EQ(frames.left_out, 0u);
    EXPECT(frames.shown_twice >= 4);
    EXPECT(frames.shown_twice <= 6);
}

TEST_CASE(a_clock_that_is_faster_than_the_display_has_a_frame_left_out_for_each_tick_that_it_gains)
{
    Frames frames { tick_at_60_us };
    i64 phase_us = 9'000;
    for (size_t frame = 0; frame < 5000; ++frame) {
        (void)frames.take(phase_us + frames.noise(1000));
        phase_us += 17;
    }
    EXPECT_EQ(frames.shown_twice, 0u);
    EXPECT(frames.left_out >= 4);
    EXPECT(frames.left_out <= 6);
}

TEST_CASE(a_video_that_is_forgotten_has_its_frames_due_at_their_own_time_again)
{
    Frames frames { tick_at_60_us };
    frames.take(Array<i64, 1> { 700 }, 100, 500);
    EXPECT(frames.due_at_us() != 0);
    frames.pace.forget();
    EXPECT_EQ(frames.due_at_us(), 0);
    // And begins anew: eleven frames say nothing yet.
    frames.take(Array<i64, 1> { 700 }, 11, 500);
    EXPECT_EQ(frames.due_at_us(), 0);
}

TEST_CASE(ticks_that_are_another_time_apart_begin_anew)
{
    // The video moved to another display, or plays at another rate.
    Media::VideoFramePace pace;
    for (size_t frame = 0; frame < 100; ++frame) {
        pace.frame_was_taken(AK::Duration::from_microseconds(700), AK::Duration::from_microseconds(tick_at_60_us));
        pace.settle();
    }
    EXPECT(pace.lateness_frames_are_due_at() != AK::Duration::zero());
    for (size_t frame = 0; frame < 11; ++frame) {
        pace.frame_was_taken(AK::Duration::from_microseconds(700), AK::Duration::from_microseconds(tick_at_144_us));
        pace.settle();
    }
    EXPECT_EQ(pace.lateness_frames_are_due_at(), AK::Duration::zero());
}
