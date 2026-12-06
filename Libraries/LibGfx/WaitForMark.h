/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Types.h>

namespace Gfx {

// What a wait for a mark does when it is woken and its mark has not been reached.
enum class WakeForAnotherMark : u8 {
    EndsTheWait,
    IsPassedOver,
};

// Waits for a queue to reach a mark, by an event that every such wait shares. The event is set once for each mark that
// a wait asked to be told of, when the queue reaches that mark, whether or not the wait still goes on: a wait that gave
// up leaves one such setting to come, and it wakes whichever wait goes on by then.
//
// wait_for_event(milliseconds) answers whether the event was set within that time, has_reached_mark() whether the queue
// has reached the mark of this wait, and milliseconds_waited() how long the wait has gone on. Answers whether the
// mark was reached within the timeout.
template<typename WaitForEvent, typename HasReachedMark, typename MillisecondsWaited>
bool wait_for_mark_by_shared_event(WaitForEvent wait_for_event, HasReachedMark has_reached_mark, MillisecondsWaited milliseconds_waited, u32 timeout_in_milliseconds, WakeForAnotherMark wake_for_another_mark)
{
    u64 waited = 0;
    for (;;) {
        if (!wait_for_event(static_cast<u32>(timeout_in_milliseconds - waited)))
            return false;
        if (has_reached_mark())
            return true;
        if (wake_for_another_mark == WakeForAnotherMark::EndsTheWait)
            return false;
        waited = milliseconds_waited();
        if (waited >= timeout_in_milliseconds)
            return false;
    }
}

}
