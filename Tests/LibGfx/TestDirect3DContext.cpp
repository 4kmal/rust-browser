/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Time.h>
#include <AK/Windows.h>
#include <LibGfx/Direct3DContext.h>
#include <LibTest/TestCase.h>
#include <LibThreading/Thread.h>
#include <d3d12.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

static bool was_reached_within_a_second(Gfx::Direct3DContext const& context, u64 mark)
{
    auto began = MonotonicTime::now();
    while (!context.has_done_work_before(mark)) {
        if (MonotonicTime::now() - began > AK::Duration::from_seconds(1))
            return false;
        Sleep(1);
    }
    return true;
}

// The queue is held back by a fence that the test signals itself, so that the test says when each mark is reached.
TEST_CASE(a_wait_after_one_that_gave_up_goes_on_until_its_own_mark)
{
    auto context_or_error = Gfx::create_direct3d_context();
    if (context_or_error.is_error()) {
        // NB: A PC without a graphics processor that Direct3D 12 takes has nothing to wait for.
        warnln("Left out, for want of a Direct3D 12 device: {}", context_or_error.error());
        return;
    }
    auto context = context_or_error.release_value();
    ComPtr<ID3D12Fence> fence;
    VERIFY(SUCCEEDED(context->device()->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))));

    EXPECT(context->start_later_work_after(*fence.Get(), 1));
    auto first_mark = context->mark_end_of_queued_work();
    VERIFY(first_mark.has_value());
    EXPECT(context->is_held_back_by_another_device());
    // The queue is held back for longer than the wait lasts, and the wait gives up.
    EXPECT(!context->wait_for_work_before(*first_mark, 20));
    EXPECT(!context->has_done_work_before(*first_mark));

    for (u64 value = 2; value <= 5; ++value) {
        EXPECT(context->start_later_work_after(*fence.Get(), value));
        auto mark = context->mark_end_of_queued_work();
        VERIFY(mark.has_value());
        // The mark before is reached, which the wait before asked to be told of, whether it gave up or was woken
        // for another mark.
        VERIFY(SUCCEEDED(fence->Signal(value - 1)));
        EXPECT(was_reached_within_a_second(*context, *mark - 2));

        // This one is reached 60 ms from now.
        auto thread = Threading::Thread::construct("Signal"sv, [fence, value] {
            Sleep(60);
            VERIFY(SUCCEEDED(fence->Signal(value)));
            return static_cast<intptr_t>(0);
        });
        thread->start();
        auto began = MonotonicTime::now();
        EXPECT(context->wait_for_work_before(*mark, 2000));
        auto waited = MonotonicTime::now() - began;
        EXPECT(waited >= AK::Duration::from_milliseconds(40));
        EXPECT(waited < AK::Duration::from_milliseconds(1000));
        EXPECT(context->has_done_work_before(*mark));
        (void)thread->join();
    }
    EXPECT(!context->is_held_back_by_another_device());
}

TEST_CASE(a_mark_with_nothing_before_it_is_reached_without_a_wait)
{
    auto context_or_error = Gfx::create_direct3d_context();
    if (context_or_error.is_error())
        return;
    auto context = context_or_error.release_value();
    auto mark = context->mark_end_of_queued_work();
    VERIFY(mark.has_value());
    EXPECT(context->wait_for_work_before(*mark, 1000));
    EXPECT(context->has_done_work_before(*mark));
    // A mark that was never made is not waited for.
    EXPECT(!context->wait_for_work_before(*mark + 1, 1000));
}
