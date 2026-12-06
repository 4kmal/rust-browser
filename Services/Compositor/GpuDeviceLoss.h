/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/Optional.h>
#include <AK/StringView.h>
#include <AK/Types.h>

namespace Compositor {

// A GPU device that this process draws with can be taken away while the process runs: the driver removes a device
// whose work hung the GPU, and nothing drawn with it shows from then on. A device does not come back, and only a new
// process is sure to get a new one, so the process tells the browser, which starts another in its place.

// What is called when a device is found lost: once, however many devices are lost and however often one is found
// lost. Setting it forgets a loss that was told before.
void set_gpu_device_loss_handler(Function<void()>);

// Tells that the device named was found lost. Returns whether the handler was called for it.
bool report_gpu_device_loss(StringView device);

// LADYBIRD_GPU_DEVICE_LOSS_AFTER_WEBGL_FRAMES=n has the n-th WebGL frame that a process presents find its device
// lost, to try out what follows a loss without a driver that removes a device.
Optional<u64> webgl_frame_that_pretends_device_loss(Optional<StringView> value_of_switch);
bool presented_webgl_frame_pretends_device_loss();

}
