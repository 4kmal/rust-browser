/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Platform.h>
#include <LibAudio/PumpThreadPriority.h>
#include <LibCore/Environment.h>

#if defined(AK_OS_WINDOWS)
#    include <AK/Windows.h>
#    include <avrt.h>
#endif

namespace Audio {

bool PumpThreadPriority::is_wanted()
{
    static bool const wanted = [] {
        auto value = Core::Environment::get("LADYBIRD_THREAD_PRIORITIES"sv);
        return !value.has_value() || !value->equals_ignoring_ascii_case("off"sv);
    }();
    return wanted;
}

PumpThreadPriority::PumpThreadPriority()
{
#if defined(AK_OS_WINDOWS)
    if (!is_wanted())
        return;
    DWORD task_index = 0;
    if (auto task = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task_index)) {
        m_task = task;
        m_kind = Kind::ProAudioTask;
        return;
    }
    // NB: The service is not there on every Windows (it can be turned off, and a sandbox can keep a process from it).
    m_priority_before = GetThreadPriority(GetCurrentThread());
    if (m_priority_before != THREAD_PRIORITY_ERROR_RETURN && SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL))
        m_kind = Kind::TimeCritical;
#endif
}

PumpThreadPriority::~PumpThreadPriority()
{
#if defined(AK_OS_WINDOWS)
    switch (m_kind) {
    case Kind::Unchanged:
        break;
    case Kind::ProAudioTask:
        (void)AvRevertMmThreadCharacteristics(m_task);
        break;
    case Kind::TimeCritical:
        (void)SetThreadPriority(GetCurrentThread(), m_priority_before);
        break;
    }
#endif
}

StringView PumpThreadPriority::description() const
{
    switch (m_kind) {
    case Kind::Unchanged:
        return "at the priority it was started with"sv;
    case Kind::ProAudioTask:
        return "as a \"Pro Audio\" task of the multimedia class scheduler"sv;
    case Kind::TimeCritical:
        return "at the highest priority of its process"sv;
    }
    VERIFY_NOT_REACHED();
}

}
