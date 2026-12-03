/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/Optional.h>
#include <AK/OwnPtr.h>
#include <AK/Time.h>

namespace Compositor {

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

protected:
    VSyncScheduler() = default;
};

OwnPtr<VSyncScheduler> create_vsync_scheduler(Optional<u64> display_id, Function<void(MonotonicTime)>&&);

}
