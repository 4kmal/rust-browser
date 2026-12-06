/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/QuickSort.h>
#include <AK/Vector.h>
#include <LibGfx/WaitForMark.h>
#include <LibTest/TestCase.h>

using Gfx::WakeForAnotherMark;

// A queue that reaches each mark at a time it is told, and the event that waits for its marks share. Only the waits
// move the clock.
struct QueueWithMarks {
    u64 now { 0 };
    // When the event will be set: once for each mark that a wait asked to be told of.
    Vector<u64> settings_to_come;

    bool wait_for_event(u32 milliseconds)
    {
        // NB: An event that was set while nobody waited stays set, once however often it was set.
        auto was_set = false;
        while (!settings_to_come.is_empty() && settings_to_come.first() <= now) {
            settings_to_come.take_first();
            was_set = true;
        }
        if (was_set)
            return true;
        if (!settings_to_come.is_empty() && settings_to_come.first() <= now + milliseconds) {
            now = settings_to_come.take_first();
            return true;
        }
        now += milliseconds;
        return false;
    }

    bool wait_for_mark_reached_at(u64 reached_at, u32 timeout_in_milliseconds, WakeForAnotherMark wake_for_another_mark)
    {
        if (now >= reached_at)
            return true;
        settings_to_come.append(reached_at);
        quick_sort(settings_to_come);
        auto began = now;
        return Gfx::wait_for_mark_by_shared_event(
            [&](u32 milliseconds) { return wait_for_event(milliseconds); },
            [&] { return now >= reached_at; },
            [&] { return now - began; },
            timeout_in_milliseconds, wake_for_another_mark);
    }
};

TEST_CASE(a_wait_ends_when_the_queue_reaches_its_mark)
{
    for (auto wake : { WakeForAnotherMark::IsPassedOver, WakeForAnotherMark::EndsTheWait }) {
        QueueWithMarks queue;
        EXPECT(queue.wait_for_mark_reached_at(30, 100, wake));
        EXPECT_EQ(queue.now, 30u);
    }
}

TEST_CASE(a_mark_that_was_reached_already_is_not_waited_for)
{
    QueueWithMarks queue;
    queue.now = 50;
    EXPECT(queue.wait_for_mark_reached_at(30, 100, WakeForAnotherMark::IsPassedOver));
    EXPECT_EQ(queue.now, 50u);
    EXPECT(queue.settings_to_come.is_empty());
}

TEST_CASE(a_wait_gives_up_after_its_time)
{
    for (auto wake : { WakeForAnotherMark::IsPassedOver, WakeForAnotherMark::EndsTheWait }) {
        QueueWithMarks queue;
        EXPECT(!queue.wait_for_mark_reached_at(150, 100, wake));
        EXPECT_EQ(queue.now, 100u);
    }
}

TEST_CASE(a_wait_goes_on_past_the_mark_that_a_wait_before_it_gave_up_on)
{
    QueueWithMarks queue;
    EXPECT(!queue.wait_for_mark_reached_at(120, 100, WakeForAnotherMark::IsPassedOver));
    EXPECT_EQ(queue.now, 100u);
    EXPECT(queue.wait_for_mark_reached_at(140, 100, WakeForAnotherMark::IsPassedOver));
    EXPECT_EQ(queue.now, 140u);
}

TEST_CASE(every_wait_after_one_that_gave_up_goes_on_until_its_own_mark)
{
    QueueWithMarks queue;
    EXPECT(!queue.wait_for_mark_reached_at(120, 100, WakeForAnotherMark::IsPassedOver));
    for (u64 reached_at = 140; reached_at <= 400; reached_at += 20) {
        EXPECT(queue.wait_for_mark_reached_at(reached_at, 100, WakeForAnotherMark::IsPassedOver));
        EXPECT_EQ(queue.now, reached_at);
    }
    EXPECT(queue.settings_to_come.is_empty());
}

TEST_CASE(a_wake_for_another_mark_that_ends_the_wait_ends_every_wait_from_then_on)
{
    // NB: This is how it was, and how LADYBIRD_GPU_MARK_WAIT=first has it again: each wait leaves the setting for its
    //     own mark to come, which ends the wait after it.
    QueueWithMarks queue;
    EXPECT(!queue.wait_for_mark_reached_at(120, 100, WakeForAnotherMark::EndsTheWait));
    u64 mark_before = 120;
    for (u64 reached_at = 140; reached_at <= 400; reached_at += 20) {
        EXPECT(!queue.wait_for_mark_reached_at(reached_at, 100, WakeForAnotherMark::EndsTheWait));
        EXPECT_EQ(queue.now, mark_before);
        mark_before = reached_at;
    }
}

TEST_CASE(an_event_left_set_does_not_end_the_wait)
{
    QueueWithMarks queue;
    // A wait gave up at 100, its mark was reached at 120, and nobody waited until 130.
    EXPECT(!queue.wait_for_mark_reached_at(120, 100, WakeForAnotherMark::IsPassedOver));
    queue.now = 130;
    EXPECT(queue.wait_for_mark_reached_at(150, 100, WakeForAnotherMark::IsPassedOver));
    EXPECT_EQ(queue.now, 150u);
}

TEST_CASE(wakes_for_other_marks_do_not_make_a_wait_longer_than_its_time)
{
    QueueWithMarks queue;
    queue.settings_to_come = { 10, 60, 95 };
    EXPECT(!queue.wait_for_mark_reached_at(500, 100, WakeForAnotherMark::IsPassedOver));
    EXPECT_EQ(queue.now, 100u);
}

TEST_CASE(marks_reached_together_end_the_wait_once)
{
    QueueWithMarks queue;
    EXPECT(!queue.wait_for_mark_reached_at(120, 100, WakeForAnotherMark::IsPassedOver));
    // The mark given up on and the one waited for now are reached at the same moment.
    EXPECT(queue.wait_for_mark_reached_at(120, 100, WakeForAnotherMark::IsPassedOver));
    EXPECT_EQ(queue.now, 120u);
    EXPECT(queue.wait_for_mark_reached_at(140, 100, WakeForAnotherMark::IsPassedOver));
    EXPECT_EQ(queue.now, 140u);
}
