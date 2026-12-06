/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Span.h>
#include <AK/Types.h>

namespace Compositor {

// What keeps a WebGL context from drawing its next frame into one of its color buffers.
struct ColorBufferUse {
    // The window server shows the buffer as it is.
    bool is_shown { false };
    // A 2D canvas drew the buffer, and the GPU has yet to do that: what the page draws into the buffer before then
    // is what the 2D canvas gets.
    bool is_being_copied_out { false };
};

struct NextColorBuffer {
    size_t index { 0 };
    // The buffer is still being copied out, so the GPU is waited for before the page draws into it.
    bool is_waited_for { false };
};

// The color buffer that a WebGL context draws into after it has presented the one at the index. The usual buffers
// take turns. A spare one follows them, and joins the turns once it is allocated, which it is told to be when none of
// the others is free.
constexpr NextColorBuffer next_color_buffer_after(size_t presented_index, ReadonlySpan<ColorBufferUse> usual_buffers_and_spare, bool spare_is_allocated)
{
    auto spare_index = usual_buffers_and_spare.size() - 1;
    auto buffer_count = spare_is_allocated ? usual_buffers_and_spare.size() : spare_index;
    for (size_t step = 1; step < buffer_count; ++step) {
        auto index = (presented_index + step) % buffer_count;
        if (!usual_buffers_and_spare[index].is_shown && !usual_buffers_and_spare[index].is_being_copied_out)
            return { index };
    }
    if (!spare_is_allocated)
        return { spare_index };
    // The GPU ends a copy soon, and nobody knows when the window server lets go of a buffer.
    for (size_t step = 1; step < buffer_count; ++step) {
        auto index = (presented_index + step) % buffer_count;
        if (!usual_buffers_and_spare[index].is_shown)
            return { index, true };
    }
    auto index = (presented_index + 1) % buffer_count;
    return { index, usual_buffers_and_spare[index].is_being_copied_out };
}

}
