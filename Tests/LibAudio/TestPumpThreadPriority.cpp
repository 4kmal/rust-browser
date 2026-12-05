/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Platform.h>
#include <LibAudio/PumpThreadPriority.h>
#include <LibTest/TestCase.h>
#include <LibThreading/Thread.h>

#if defined(AK_OS_WINDOWS)
#    include <AK/Windows.h>
#endif

using Kind = Audio::PumpThreadPriority::Kind;

TEST_CASE(the_pump_runs_ahead_of_ordinary_threads_on_windows_only)
{
    Kind kind = Kind::Unchanged;
    bool priority_is_back = false;
    auto thread = Threading::Thread::construct("Pump"sv, [&]() -> intptr_t {
#if defined(AK_OS_WINDOWS)
        auto priority_before = GetThreadPriority(GetCurrentThread());
#endif
        {
            Audio::PumpThreadPriority priority;
            kind = priority.kind();
            EXPECT(!priority.description().is_empty());
#if defined(AK_OS_WINDOWS)
            // NB: A thread of a "Pro Audio" task has a priority that Windows does not report as one of a process's
            //     class; one that the service refused has the highest of its class.
            if (kind == Kind::TimeCritical)
                EXPECT_EQ(GetThreadPriority(GetCurrentThread()), THREAD_PRIORITY_TIME_CRITICAL);
#endif
        }
#if defined(AK_OS_WINDOWS)
        priority_is_back = GetThreadPriority(GetCurrentThread()) == priority_before;
#else
        priority_is_back = true;
#endif
        return 0;
    });
    thread->start();
    (void)thread->join();

#if defined(AK_OS_WINDOWS)
    EXPECT(kind == Kind::ProAudioTask || kind == Kind::TimeCritical);
#else
    EXPECT(kind == Kind::Unchanged);
#endif
    EXPECT(priority_is_back);
}
