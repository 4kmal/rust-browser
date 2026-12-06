/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <Compositor/GpuDeviceLoss.h>
#include <LibTest/TestCase.h>

TEST_CASE(a_loss_is_told_once_however_many_devices_are_found_lost_and_however_often)
{
    int times_told = 0;
    Compositor::set_gpu_device_loss_handler([&] { ++times_told; });

    EXPECT(Compositor::report_gpu_device_loss("One device"sv));
    EXPECT(!Compositor::report_gpu_device_loss("One device"sv));
    EXPECT(!Compositor::report_gpu_device_loss("Another device"sv));
    EXPECT_EQ(times_told, 1);

    // Setting a handler forgets the loss told before.
    Compositor::set_gpu_device_loss_handler([&] { times_told += 10; });
    EXPECT(Compositor::report_gpu_device_loss("One device"sv));
    EXPECT(!Compositor::report_gpu_device_loss("One device"sv));
    EXPECT_EQ(times_told, 11);

    Compositor::set_gpu_device_loss_handler({});
}

TEST_CASE(a_loss_with_no_handler_set_is_told_once_too)
{
    Compositor::set_gpu_device_loss_handler({});
    EXPECT(Compositor::report_gpu_device_loss("One device"sv));
    EXPECT(!Compositor::report_gpu_device_loss("One device"sv));
    Compositor::set_gpu_device_loss_handler({});
}

TEST_CASE(the_switch_names_the_webgl_frame_that_pretends_the_loss)
{
    EXPECT(!Compositor::webgl_frame_that_pretends_device_loss({}).has_value());
    EXPECT_EQ(Compositor::webgl_frame_that_pretends_device_loss("1"sv), Optional<u64> { 1 });
    EXPECT_EQ(Compositor::webgl_frame_that_pretends_device_loss("300"sv), Optional<u64> { 300 });

    // No frame comes before the first, and what is no number names none.
    EXPECT(!Compositor::webgl_frame_that_pretends_device_loss("0"sv).has_value());
    EXPECT(!Compositor::webgl_frame_that_pretends_device_loss(""sv).has_value());
    EXPECT(!Compositor::webgl_frame_that_pretends_device_loss("-4"sv).has_value());
    EXPECT(!Compositor::webgl_frame_that_pretends_device_loss("soon"sv).has_value());
}
