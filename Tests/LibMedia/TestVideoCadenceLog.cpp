/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibMedia/Sinks/VideoCadenceLog.h>
#include <LibTest/TestCase.h>

static AK::Duration us(i64 microseconds)
{
    return AK::Duration::from_microseconds(microseconds);
}

static AK::Duration ms(i64 milliseconds)
{
    return AK::Duration::from_milliseconds(milliseconds);
}

static Media::VideoCadenceUpdate update_at(MonotonicTime now, AK::Duration media_time, bool is_advancing, Optional<AK::Duration> shown_frame_timestamp = {}, u64 frames_never_shown = 0, bool wanted_a_frame = false)
{
    return {
        .now = now,
        .media_time = media_time,
        .is_advancing = is_advancing,
        .shown_frame_timestamp = shown_frame_timestamp,
        .frames_never_shown = frames_never_shown,
        .wanted_a_frame = wanted_a_frame,
        .tick_came_late_by = {},
    };
}

// A video of 50 frames a second, updated every 20 ms by a clock that goes as the wall clock does.
struct Updates {
    Media::VideoCadenceLog log;
    MonotonicTime now { MonotonicTime::now() };
    AK::Duration media_time { ms(5000) };

    // The text of a line after "Video N: ".
    static Optional<String> without_its_number(Optional<String> line)
    {
        if (!line.has_value())
            return {};
        auto text = line->bytes_as_string_view();
        return MUST(String::from_utf8(text.substring_view(text.find(": "sv).value() + 2)));
    }

    // An update 20 ms after the last, of a video that plays.
    Optional<String> update(Optional<AK::Duration> shown_frame_timestamp = {}, u64 frames_never_shown = 0, bool wanted_a_frame = false, AK::Duration wall_step = ms(20), AK::Duration media_step = ms(20))
    {
        now += wall_step;
        media_time += media_step;
        return without_its_number(log.updated(update_at(now, media_time, true, shown_frame_timestamp, frames_never_shown, wanted_a_frame)));
    }

    // An update that shows the next frame, which was due `late` ago.
    Optional<String> next_frame(AK::Duration wall_step = ms(20), AK::Duration media_step = ms(20), AK::Duration late = ms(2))
    {
        return update(media_time + media_step - late, 0, false, wall_step, media_step);
    }
};

TEST_CASE(a_line_has_what_the_updates_of_a_second_did)
{
    Updates updates;
    Optional<String> line;
    size_t count = 0;
    while (!line.has_value()) {
        line = updates.next_frame();
        ++count;
    }
    // NB: The first update begins the second.
    EXPECT_EQ(count, 51u);
    EXPECT_EQ(*line, "1000 ms, 51 updates at most 20.0 ms apart, 0 of them ticks of its display that came at most 0.0 ms late, 51 frames shown 20.0 to 20.0 ms apart and 2.0 to 2.0 ms after they were due, 0 never shown, 0 updates in want of a frame, the video's time went 1000 ms on, by 0.0 to 0.0 ms more than the clock between updates"sv);
}

TEST_CASE(a_line_has_the_frames_that_came_unevenly)
{
    Updates updates;
    EXPECT(!updates.next_frame().has_value());

    // An update that found the next frame not yet due, by a hair.
    EXPECT(!updates.update().has_value());
    // The next one shows the frame after it, and the frame between was never on show.
    EXPECT(!updates.update(updates.media_time + ms(20) - us(19900), 1).has_value());
    // The frame after that is shown 4 ms after the last, as the decoder had it late.
    EXPECT(!updates.next_frame(ms(4), ms(4), ms(1)).has_value());
    // The frame on show ran out with nothing to follow it.
    EXPECT(!updates.update({}, 0, true, ms(36), ms(36)).has_value());

    Optional<String> line;
    while (!line.has_value())
        line = updates.next_frame();
    EXPECT_EQ(*line, "1000 ms, 51 updates at most 36.0 ms apart, 0 of them ticks of its display that came at most 0.0 ms late, 49 frames shown 4.0 to 56.0 ms apart and 1.0 to 19.9 ms after they were due, 1 never shown, 1 updates in want of a frame, the video's time went 1000 ms on, by 0.0 to 0.0 ms more than the clock between updates"sv);
}

TEST_CASE(a_line_has_how_far_the_time_of_the_video_went_from_the_clock)
{
    Updates updates;
    EXPECT(!updates.next_frame().has_value());
    // The time of the video jumps 3 ms on, and then stands for 2 ms.
    EXPECT(!updates.next_frame(ms(20), ms(23)).has_value());
    EXPECT(!updates.next_frame(ms(20), ms(18)).has_value());

    Optional<String> line;
    while (!line.has_value())
        line = updates.next_frame();
    EXPECT_EQ(*line, "1000 ms, 51 updates at most 20.0 ms apart, 0 of them ticks of its display that came at most 0.0 ms late, 51 frames shown 20.0 to 20.0 ms apart and 2.0 to 2.0 ms after they were due, 0 never shown, 0 updates in want of a frame, the video's time went 1001 ms on, by -2.0 to 3.0 ms more than the clock between updates"sv);
}

TEST_CASE(a_line_has_the_ticks_of_the_display_among_the_updates)
{
    Media::VideoCadenceLog log;
    auto now = MonotonicTime::now();
    auto media_time = ms(5000);
    Optional<String> line;
    // Every 10 ms a tick of the display that shows the video, each later than the one before, and between two ticks
    // an update for something else.
    for (i64 tick = 0; !line.has_value(); ++tick) {
        now += ms(10);
        media_time += ms(10);
        auto update = update_at(now, media_time, true, media_time);
        if (tick % 2 == 0)
            update.tick_came_late_by = us(100 * (tick / 2));
        line = log.updated(update);
    }
    EXPECT(line->contains(": 1000 ms, 101 updates at most 10.0 ms apart, 51 of them ticks of its display that came at most 5.0 ms late, 101 frames shown"sv));
}

TEST_CASE(a_line_begins_anew_after_the_one_before)
{
    Updates updates;
    EXPECT(!updates.next_frame().has_value());
    EXPECT(!updates.update({}, 3, true).has_value());
    Optional<String> line;
    while (!line.has_value())
        line = updates.next_frame();
    EXPECT(line->contains("3 never shown, 1 updates in want of a frame"sv));

    // NB: The update that ended the line before began this one, so this one has one update fewer.
    line = {};
    size_t count = 0;
    while (!line.has_value()) {
        line = updates.next_frame();
        ++count;
    }
    EXPECT_EQ(count, 50u);
    EXPECT_EQ(*line, "1000 ms, 50 updates at most 20.0 ms apart, 0 of them ticks of its display that came at most 0.0 ms late, 50 frames shown 20.0 to 20.0 ms apart and 2.0 to 2.0 ms after they were due, 0 never shown, 0 updates in want of a frame, the video's time went 1000 ms on, by 0.0 to 0.0 ms more than the clock between updates"sv);
}

TEST_CASE(a_video_that_does_not_play_has_no_line)
{
    Media::VideoCadenceLog log;
    auto now = MonotonicTime::now();
    // A paused video is updated, as when the page is repainted, and shows nothing new.
    for (size_t i = 0; i < 200; ++i) {
        now += ms(20);
        EXPECT(!log.updated(update_at(now, ms(5000), false)).has_value());
    }
    // Once it plays, a line comes a second after, and has only what it did since.
    Optional<String> line;
    auto media_time = ms(5000);
    size_t count = 0;
    while (!line.has_value()) {
        now += ms(20);
        media_time += ms(20);
        line = log.updated(update_at(now, media_time, true, media_time));
        ++count;
    }
    EXPECT_EQ(count, 51u);
    EXPECT(line->contains(": 1000 ms, 51 updates at most 20.0 ms apart, 0 of them ticks of its display that came at most 0.0 ms late, 51 frames shown 20.0 to 20.0 ms apart"sv));
}

TEST_CASE(every_log_has_a_number_of_its_own)
{
    auto first_line_of = [](Media::VideoCadenceLog& log) {
        auto now = MonotonicTime::now();
        Optional<String> line;
        while (!line.has_value()) {
            now += ms(100);
            line = log.updated(update_at(now, ms(0), true));
        }
        return line.release_value();
    };
    Media::VideoCadenceLog one;
    Media::VideoCadenceLog other;
    auto line_of_one = first_line_of(one);
    auto line_of_other = first_line_of(other);
    EXPECT(line_of_one.starts_with_bytes("Video "sv));
    EXPECT(line_of_other.starts_with_bytes("Video "sv));
    EXPECT_NE(line_of_one.bytes_as_string_view().substring_view(0, line_of_one.bytes_as_string_view().find(':').value()),
        line_of_other.bytes_as_string_view().substring_view(0, line_of_other.bytes_as_string_view().find(':').value()));
}
