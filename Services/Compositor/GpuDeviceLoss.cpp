/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Format.h>
#include <Compositor/GpuDeviceLoss.h>
#include <LibCore/Environment.h>

namespace Compositor {

static Function<void()> s_handler;
static bool s_loss_was_told = false;

void set_gpu_device_loss_handler(Function<void()> handler)
{
    s_handler = move(handler);
    s_loss_was_told = false;
}

bool report_gpu_device_loss(StringView device)
{
    if (s_loss_was_told)
        return false;
    s_loss_was_told = true;
    warnln("Compositor: {} was lost, so what is drawn with it no longer shows. Asking the browser for a new GPU process.", device);
    if (s_handler)
        s_handler();
    return true;
}

Optional<u64> webgl_frame_that_pretends_device_loss(Optional<StringView> value_of_switch)
{
    if (!value_of_switch.has_value())
        return {};
    auto frame = value_of_switch->to_number<u64>();
    // NB: No frame is the frame before the first.
    if (!frame.has_value() || *frame == 0)
        return {};
    return frame;
}

bool presented_webgl_frame_pretends_device_loss()
{
    static auto const frame_of_loss = webgl_frame_that_pretends_device_loss(Core::Environment::get("LADYBIRD_GPU_DEVICE_LOSS_AFTER_WEBGL_FRAMES"sv));
    static u64 frames_presented = 0;
    return frame_of_loss.has_value() && ++frames_presented == *frame_of_loss;
}

}
