/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Noncopyable.h>
#include <AK/StringView.h>
#include <LibAudio/Export.h>

namespace Audio {

// Gives the thread that makes it, the pump, the priority of a thread whose work is due within milliseconds, for as
// long as it lives.
//
// The pump makes the sound that the device plays some tens of milliseconds later. At the priority of every other
// thread it waits its turn for a processor on a busy PC, and what it is late by is silence. On Windows it joins the
// "Pro Audio" task of the Multimedia Class Scheduler Service, as the thread that plays the sound in the audio server
// does: that service runs such a thread ahead of ordinary ones, and takes the priority away for a while from one
// that uses a processor without pause, so a page whose sound costs too much to make cannot hold a processor with it.
// Where the service refuses, the thread gets the highest priority of its process's class instead.
//
// Other platforms are left as they are: on macOS the pump's class of service says the same.
class AUDIO_API PumpThreadPriority {
    AK_MAKE_NONCOPYABLE(PumpThreadPriority);
    AK_MAKE_NONMOVABLE(PumpThreadPriority);

public:
    // Not with LADYBIRD_THREAD_PRIORITIES=off.
    static bool is_wanted();

    enum class Kind : u8 {
        Unchanged,
        ProAudioTask,
        TimeCritical,
    };

    PumpThreadPriority();
    ~PumpThreadPriority();

    Kind kind() const { return m_kind; }
    StringView description() const;

private:
    Kind m_kind { Kind::Unchanged };
    // NB: Only Windows has anything to give back, and a compiler elsewhere would say that these are never used.
    [[maybe_unused]] void* m_task { nullptr };
    [[maybe_unused]] int m_priority_before { 0 };
};

}
