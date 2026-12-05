/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibAudio/PumpPacing.h>
#include <LibTest/TestCase.h>

static AK::Duration ms(i64 milliseconds)
{
    return AK::Duration::from_milliseconds(milliseconds);
}

static constexpr AK::Duration PERIOD = AK::Duration::from_milliseconds(15);

TEST_CASE(rounds_are_due_a_period_apart_however_long_each_takes)
{
    Audio::PumpPacing pacing;
    auto start = MonotonicTime::now();

    // A round that takes 4 ms is followed by a wait of 11.
    pacing.began_round(start);
    EXPECT_EQ(pacing.time_to_wait(start + ms(4), PERIOD), ms(11));

    // The wait ended 2 ms late, and the round took 9 ms: the next round is still due 30 ms after the first.
    pacing.began_round(start + ms(17));
    EXPECT_EQ(pacing.time_to_wait(start + ms(26), PERIOD), ms(4));

    pacing.began_round(start + ms(30));
    EXPECT_EQ(pacing.time_to_wait(start + ms(31), PERIOD), ms(14));
}

TEST_CASE(a_pump_that_is_behind_waits_a_moment_and_makes_up_for_no_round)
{
    Audio::PumpPacing pacing;
    auto start = MonotonicTime::now();

    // A round that took 40 ms has missed two rounds. The pump waits for a moment, so that others get the lock.
    pacing.began_round(start);
    EXPECT_EQ(pacing.time_to_wait(start + ms(40), PERIOD), Audio::PumpPacing::SHORTEST_WAIT);

    // The rounds after it are due from where the pump is now, not from where it would have been.
    pacing.began_round(start + ms(41));
    EXPECT_EQ(pacing.time_to_wait(start + ms(45), PERIOD), ms(11));

    // A round that ends just before the next is due waits for a moment too.
    pacing.began_round(start + ms(56));
    EXPECT_EQ(pacing.time_to_wait(start + ms(70) + AK::Duration::from_microseconds(500), PERIOD), Audio::PumpPacing::SHORTEST_WAIT);
}

TEST_CASE(a_round_that_something_woke_the_pump_for_sets_when_the_next_are_due)
{
    Audio::PumpPacing pacing;
    auto start = MonotonicTime::now();
    pacing.began_round(start);
    EXPECT_EQ(pacing.time_to_wait(start + ms(4), PERIOD), ms(11));

    // A wake ends the wait after 3 ms. The round that follows is not early: the next is due a period after it began.
    pacing.forget_when_the_next_round_is_due();
    pacing.began_round(start + ms(7));
    EXPECT_EQ(pacing.time_to_wait(start + ms(9), PERIOD), ms(13));
}

TEST_CASE(a_shorter_period_takes_effect_with_the_next_wait)
{
    Audio::PumpPacing pacing;
    auto start = MonotonicTime::now();
    pacing.began_round(start);
    EXPECT_EQ(pacing.time_to_wait(start + ms(2), ms(25)), ms(23));
    pacing.began_round(start + ms(25));
    EXPECT_EQ(pacing.time_to_wait(start + ms(27), PERIOD), ms(13));
}
