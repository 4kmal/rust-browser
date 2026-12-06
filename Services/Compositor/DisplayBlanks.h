/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Optional.h>
#include <AK/OwnPtr.h>
#include <AK/Time.h>
#include <AK/Types.h>
#include <Compositor/DisplayRefreshGrid.h>

namespace Compositor {

// Where a scheduler hears when its display refreshes.
class DisplayBlanks {
public:
    virtual ~DisplayBlanks() = default;

    // The ticks of the display are wanted, at about this many a second. Its blanks are waited for from now on, and for
    // a while after the last time this was said.
    virtual void keep_watching(double refresh_rate) = 0;

    // None where the blanks of the display are not heard, or not yet.
    virtual Optional<DisplayRefreshTimes> refresh_times_at(MonotonicTime now) = 0;
};

// When the ticks of a display come.
enum class TicksOfDisplay : u8 {
    // At the times that a timer counts up to from the first tick, by the refresh rate that the mode of the display
    // tells.
    ByTheTimer,
    AtItsRefreshes,
    // So that the frames they paint are done half way between the frames that the window manager begins for one
    // refresh and for the next, and at the refreshes where nothing is known of those frames.
    BetweenTheFramesOfTheWindowManager,
};

// The blanks of the display that the UI gave this id, where the platform has a way to wait for them. Null where it
// has none.
OwnPtr<DisplayBlanks> watch_blanks_of_display(u64 display_id, TicksOfDisplay);

}
