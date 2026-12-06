/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/Optional.h>
#include <AK/OwnPtr.h>
#include <AK/Time.h>

namespace Compositor {

class DisplayBlanks;

class VSyncScheduler {
    AK_MAKE_NONCOPYABLE(VSyncScheduler);
    AK_MAKE_NONMOVABLE(VSyncScheduler);

public:
    virtual ~VSyncScheduler() = default;

    virtual void schedule(double refresh_rate) = 0;
    virtual Optional<MonotonicTime> most_recent_tick_time(MonotonicTime now, double refresh_rate) = 0;

    enum class FrameToPaint : u8 {
        No,
        Yes,
    };
    // Fires the tick that was asked for now, without a turn of the event loop, where a tick time of the display has
    // passed since the tick that fired last. Where none has and there is a frame to paint, the tick fires with the
    // tick time of the tick before it, if a tick time has passed that no frame was painted for: the tick before it
    // came before the frame was there to paint, or while it was held back. Answers whether it fired.
    virtual bool fire_tick_whose_time_has_passed(FrameToPaint) { return false; }
    // Tells the scheduler that the tick it fired painted a frame.
    virtual void did_paint_frame() { }
    // Tells the scheduler how long after a tick of its fired the frame that the tick painted was drawn in full, which
    // is when the window manager has the frame to show.
    virtual void did_finish_frame_after(AK::Duration) { }

protected:
    VSyncScheduler() = default;
};

OwnPtr<VSyncScheduler> create_vsync_scheduler(Optional<u64> display_id, Function<void(MonotonicTime)>&&);

// The scheduler whose ticks come by a timer, at the refreshes of a display where it is given a way to hear of them.
NonnullOwnPtr<VSyncScheduler> create_timer_vsync_scheduler(OwnPtr<DisplayBlanks>, Function<void(MonotonicTime)>&&);

}
