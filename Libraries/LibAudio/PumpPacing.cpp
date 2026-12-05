/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Platform.h>
#include <LibAudio/PumpPacing.h>
#include <LibCore/Environment.h>

#if defined(AK_OS_WINDOWS)
#    include <AK/Windows.h>
#    include <timeapi.h>
#endif

namespace Audio {

bool PumpPacing::is_wanted()
{
#if defined(AK_OS_WINDOWS)
    static bool const wanted = [] {
        auto value = Core::Environment::get("LADYBIRD_AUDIO_PUMP_WAIT"sv);
        return !value.has_value() || !value->equals_ignoring_ascii_case("coarse"sv);
    }();
    return wanted;
#else
    return false;
#endif
}

PumpPacing::~PumpPacing()
{
    set_waits_are_precise(false);
}

void PumpPacing::began_round(MonotonicTime now)
{
    if (!m_round_was_due_at.has_value())
        m_round_was_due_at = now;
}

AK::Duration PumpPacing::time_to_wait(MonotonicTime now, AK::Duration period)
{
    auto next_round_is_due_at = m_round_was_due_at.value_or(now) + period;
    if (next_round_is_due_at < now + SHORTEST_WAIT)
        next_round_is_due_at = now + SHORTEST_WAIT;
    m_round_was_due_at = next_round_is_due_at;
    return next_round_is_due_at - now;
}

void PumpPacing::set_waits_are_precise(bool precise)
{
    if (m_waits_are_precise == precise)
        return;
    m_waits_are_precise = precise;
#if defined(AK_OS_WINDOWS)
    // NB: Each timeBeginPeriod() needs its timeEndPeriod(). The ticks are those of this process alone since Windows 10
    //     2004, and cost power while they are asked for, so they are given back as soon as no stream wants sound.
    if (precise)
        (void)timeBeginPeriod(1);
    else
        (void)timeEndPeriod(1);
#endif
}

}
