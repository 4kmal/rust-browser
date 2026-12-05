/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Noncopyable.h>
#include <AK/Optional.h>
#include <AK/Time.h>
#include <LibAudio/Export.h>

namespace Audio {

// When the pump, which makes the sound of a process's streams on its own thread, comes round next.
//
// The pump used to wait for one period after each round, with a timeout that Windows ends on the next tick of its
// timer, 15.6 ms apart unless a process asks for more. A pump that was meant to come round every 15 ms came round
// every 30 to 45 ms, by which time a ring of 60 ms was nearly empty, and it ran out while the pump made the sound to
// refill it. Here the rounds are due one period apart however long each took, and the process asks Windows for ticks
// of 1 ms while a stream wants sound.
class AUDIO_API PumpPacing {
    AK_MAKE_NONCOPYABLE(PumpPacing);
    AK_MAKE_NONMOVABLE(PumpPacing);

public:
    // Not with LADYBIRD_AUDIO_PUMP_WAIT=coarse, and only on Windows: elsewhere a timeout ends when it is meant to.
    static bool is_wanted();

    PumpPacing() = default;
    ~PumpPacing();

    void began_round(MonotonicTime now);
    // How long to wait after the round that began last, for the next one to begin a period after it was due. A pump
    // that is behind waits for a moment all the same, and makes up for no round that it missed.
    AK::Duration time_to_wait(MonotonicTime now, AK::Duration period);
    // The next round begins when something wakes the pump, and the rounds after it are due from then.
    void forget_when_the_next_round_is_due() { m_round_was_due_at = {}; }

    // Whether timeouts have to end when they are meant to: while a stream wants sound.
    void set_waits_are_precise(bool);

    static constexpr AK::Duration SHORTEST_WAIT = AK::Duration::from_milliseconds(1);

private:
    Optional<MonotonicTime> m_round_was_due_at;
    bool m_waits_are_precise { false };
};

}
