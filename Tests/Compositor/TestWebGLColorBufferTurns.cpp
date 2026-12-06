/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Array.h>
#include <Compositor/WebGLColorBufferTurns.h>
#include <LibTest/TestCase.h>

using Compositor::ColorBufferUse;
using Compositor::next_color_buffer_after;

// Three usual buffers and the spare, as a WebGL context has them.
using Buffers = Array<ColorBufferUse, 4>;

static constexpr ColorBufferUse free_buffer {};
static constexpr ColorBufferUse shown { .is_shown = true };
static constexpr ColorBufferUse being_copied_out { .is_being_copied_out = true };

TEST_CASE(free_buffers_take_turns_and_the_spare_stays_out_of_them)
{
    Buffers buffers {};
    for (size_t presented = 0; presented < 3; ++presented) {
        auto next = next_color_buffer_after(presented, buffers, false);
        EXPECT_EQ(next.index, (presented + 1) % 3);
        EXPECT(!next.is_waited_for);
    }
}

TEST_CASE(a_buffer_that_is_shown_or_being_copied_out_is_passed_over)
{
    EXPECT_EQ(next_color_buffer_after(0, Buffers { free_buffer, shown, free_buffer, free_buffer }, false).index, 2u);
    EXPECT_EQ(next_color_buffer_after(0, Buffers { free_buffer, being_copied_out, free_buffer, free_buffer }, false).index, 2u);
    // The turns wrap around.
    EXPECT_EQ(next_color_buffer_after(2, Buffers { being_copied_out, free_buffer, free_buffer, free_buffer }, false).index, 1u);
}

TEST_CASE(the_spare_is_asked_for_when_no_usual_buffer_is_free)
{
    auto next = next_color_buffer_after(0, Buffers { free_buffer, being_copied_out, shown, free_buffer }, false);
    EXPECT_EQ(next.index, 3u);
    EXPECT(!next.is_waited_for);
}

TEST_CASE(an_allocated_spare_takes_its_turn)
{
    EXPECT_EQ(next_color_buffer_after(2, Buffers {}, true).index, 3u);
    EXPECT_EQ(next_color_buffer_after(3, Buffers {}, true).index, 0u);
    EXPECT_EQ(next_color_buffer_after(0, Buffers { free_buffer, being_copied_out, shown, free_buffer }, true).index, 3u);
}

TEST_CASE(with_no_buffer_free_one_that_is_being_copied_out_is_waited_for)
{
    // The first in turn that the window server does not show.
    auto next = next_color_buffer_after(0, Buffers { free_buffer, shown, being_copied_out, being_copied_out }, true);
    EXPECT_EQ(next.index, 2u);
    EXPECT(next.is_waited_for);

    next = next_color_buffer_after(3, Buffers { being_copied_out, being_copied_out, being_copied_out, free_buffer }, true);
    EXPECT_EQ(next.index, 0u);
    EXPECT(next.is_waited_for);
}

TEST_CASE(with_every_buffer_shown_the_next_in_turn_is_drawn_into_as_before)
{
    auto next = next_color_buffer_after(1, Buffers { shown, free_buffer, shown, shown }, true);
    EXPECT_EQ(next.index, 2u);
    EXPECT(!next.is_waited_for);

    // It is waited for if it is being copied out as well.
    next = next_color_buffer_after(1, Buffers { shown, free_buffer, { .is_shown = true, .is_being_copied_out = true }, shown }, true);
    EXPECT_EQ(next.index, 2u);
    EXPECT(next.is_waited_for);
}
