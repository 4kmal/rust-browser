/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibAudio/PumpLog.h>
#include <LibTest/TestCase.h>

static constexpr u32 SAMPLE_RATE = 48000;

static AK::Duration ms(i64 milliseconds)
{
    return AK::Duration::from_milliseconds(milliseconds);
}

static Audio::PumpFillReport fill_of(u64 buffered_frames, u64 written_frames, u64 missed_frames = 0)
{
    return { .asked = true, .sample_rate = SAMPLE_RATE, .buffered_frames = buffered_frames, .written_frames = written_frames, .missed_frames = missed_frames };
}

// Rounds of a pump that comes round every 10 ms for one stream, until a line is given.
struct Rounds {
    Audio::PumpLog log;
    MonotonicTime now { MonotonicTime::now() };

    Optional<String> round(Audio::PumpFillReport const& report, AK::Duration waited = ms(10), AK::Duration meant_to_wait = ms(8), AK::Duration took = ms(2))
    {
        now += ms(10);
        log.begin_round(now, waited, meant_to_wait);
        log.filled(report, took);
        return log.end_round(now + took);
    }
};

TEST_CASE(a_line_has_what_the_rounds_of_a_second_did)
{
    Rounds rounds;
    Optional<String> line;
    size_t count = 0;
    // 10 ms of sound are written each round into a ring that has 20 ms left.
    while (!line.has_value()) {
        line = rounds.round(fill_of(960, 480));
        ++count;
    }
    // NB: The first round begins the second, and the last one ends 2 ms after it began.
    EXPECT_EQ(count, 101u);
    EXPECT_EQ(*line, "Audio pump: 1002 ms, 101 rounds at most 10.0 ms apart, waits 2.0 ms late at most, 1010 ms of sound made in 202 ms (2.0 ms at most), ring down to 20.0 ms, 0.0 ms played as silence"sv);
}

TEST_CASE(a_line_has_the_worst_round_of_its_second)
{
    Rounds rounds;
    EXPECT(!rounds.round(fill_of(960, 480)).has_value());
    // One round came 25 ms late, to a ring that was empty, and took 7 ms.
    rounds.now += ms(25);
    EXPECT(!rounds.round(fill_of(0, 1440), ms(33), ms(8), ms(7)).has_value());
    Optional<String> line;
    while (!line.has_value())
        line = rounds.round(fill_of(960, 480));
    EXPECT(line->contains("at most 35.0 ms apart, waits 25.0 ms late at most"sv));
    EXPECT(line->contains("(7.0 ms at most), ring down to 0.0 ms"sv));
}

TEST_CASE(silence_is_what_the_device_played_since_the_line_before)
{
    Rounds rounds;
    Optional<String> line;
    // The stream's device had played 100 ms of silence before, and plays 5 ms more in this second.
    u64 missed_frames = 4800;
    EXPECT(!rounds.round(fill_of(960, 480, missed_frames)).has_value());
    missed_frames += 240;
    while (!line.has_value())
        line = rounds.round(fill_of(960, 480, missed_frames));
    EXPECT(line->ends_with_bytes("ring down to 20.0 ms, 105.0 ms played as silence"sv));

    line = {};
    missed_frames += 96;
    while (!line.has_value())
        line = rounds.round(fill_of(960, 480, missed_frames));
    EXPECT(line->ends_with_bytes("ring down to 20.0 ms, 2.0 ms played as silence"sv));
}

TEST_CASE(a_wait_that_something_ended_early_is_not_late)
{
    Rounds rounds;
    Optional<String> line;
    // NB: The pump gives no time for a wait that was ended by a wake.
    while (!line.has_value())
        line = rounds.round(fill_of(960, 480), {}, {});
    EXPECT(line->contains("waits 0.0 ms late at most"sv));
}

TEST_CASE(there_is_no_line_while_no_stream_wants_sound)
{
    Rounds rounds;
    for (size_t i = 0; i < 300; ++i)
        EXPECT(!rounds.round({}).has_value());

    // The seconds without sound are not in the line that follows them.
    Optional<String> line;
    size_t count = 0;
    while (!line.has_value()) {
        line = rounds.round(fill_of(960, 480));
        ++count;
    }
    EXPECT(count <= 100u);
    EXPECT(line->contains(" ms of sound made in "sv));
}
