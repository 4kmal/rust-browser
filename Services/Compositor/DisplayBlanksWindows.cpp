/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/AtomicRefCounted.h>
#include <AK/ConditionVariable.h>
#include <AK/Mutex.h>
#include <AK/NonnullRefPtr.h>
#include <AK/Windows.h>
#include <Compositor/DisplayBlanks.h>
#include <LibMedia/Sinks/VideoCadenceLog.h>
#include <LibThreading/Thread.h>
#include <dxgi.h>
#include <wrl/client.h>

namespace Compositor {

using Microsoft::WRL::ComPtr;

// NB: The thread costs a wake-up at every refresh of the display, so it rests once no tick was wanted for this long.
static constexpr auto time_blanks_are_watched_after_a_tick_was_wanted = AK::Duration::from_seconds(1);
// How long a display that Windows does not know, or no longer knows, is left alone before it is looked for again.
static constexpr auto shortest_time_between_looks_for_the_display = AK::Duration::from_seconds(1);
static constexpr auto longest_time_between_looks_for_the_display = AK::Duration::from_seconds(30);

static ComPtr<IDXGIOutput> output_of_monitor(HMONITOR monitor)
{
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
        return nullptr;
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT adapter_index = 0; SUCCEEDED(factory->EnumAdapters1(adapter_index, &adapter)); ++adapter_index) {
        ComPtr<IDXGIOutput> output;
        for (UINT output_index = 0; SUCCEEDED(adapter->EnumOutputs(output_index, &output)); ++output_index) {
            DXGI_OUTPUT_DESC description {};
            if (SUCCEEDED(output->GetDesc(&description)) && description.Monitor == monitor)
                return output;
        }
    }
    return nullptr;
}

// What Windows 11 tells of the frames of its window manager, as <dcomptypes.h> has it.
struct CompositionTargetId {
    LUID display_adapter;
    LUID render_adapter;
    UINT source_id;
    UINT target_id;
    UINT unique_id;
};
struct CompositionFrameStatistics {
    UINT64 start_time;
    UINT64 target_time;
    UINT64 frame_period;
};
struct CompositionStatistics {
    UINT present_count;
    UINT refresh_count;
    UINT virtual_refresh_count;
    UINT64 time;
};
struct CompositionTargetStatistics {
    UINT outstanding_presents;
    UINT64 present_time;
    UINT64 vblank_duration;
    CompositionStatistics presented;
    CompositionStatistics completed;
};
static_assert(sizeof(CompositionTargetId) == 28);
static_assert(sizeof(CompositionFrameStatistics) == 24);
static_assert(sizeof(CompositionStatistics) == 24);
static_assert(sizeof(CompositionTargetStatistics) == 72);

// NB: These came with Windows 11, so they are looked up when the browser runs rather than when it is built.
struct WindowManagerFrames {
    static constexpr int id_of_newest_completed_frame = 2;

    using GetFrameId = HRESULT WINAPI(int, UINT64*);
    using GetStatistics = HRESULT WINAPI(UINT64, CompositionFrameStatistics*, UINT, CompositionTargetId*, UINT*);
    using GetTargetStatistics = HRESULT WINAPI(UINT64, CompositionTargetId const*, CompositionTargetStatistics*);

    GetFrameId* get_frame_id { nullptr };
    GetStatistics* get_statistics { nullptr };
    GetTargetStatistics* get_target_statistics { nullptr };

    static WindowManagerFrames const* the()
    {
        static WindowManagerFrames const* const frames = []() -> WindowManagerFrames const* {
            auto library = LoadLibraryW(L"dcomp.dll");
            if (!library)
                return nullptr;
            static WindowManagerFrames functions;
            functions.get_frame_id = reinterpret_cast<GetFrameId*>(reinterpret_cast<void*>(GetProcAddress(library, "DCompositionGetFrameId")));
            functions.get_statistics = reinterpret_cast<GetStatistics*>(reinterpret_cast<void*>(GetProcAddress(library, "DCompositionGetStatistics")));
            functions.get_target_statistics = reinterpret_cast<GetTargetStatistics*>(reinterpret_cast<void*>(GetProcAddress(library, "DCompositionGetTargetStatistics")));
            if (!functions.get_frame_id || !functions.get_statistics || !functions.get_target_statistics)
                return nullptr;
            return &functions;
        }();
        return frames;
    }
};

// Where a monitor is plugged in, as the window manager names it.
struct SourceOfMonitor {
    LUID adapter;
    UINT source_id;
};

static Optional<SourceOfMonitor> source_of_monitor(HMONITOR monitor)
{
    MONITORINFOEXW monitor_info {};
    monitor_info.cbSize = sizeof(monitor_info);
    if (!GetMonitorInfoW(monitor, &monitor_info))
        return {};
    UINT32 path_count = 0;
    UINT32 mode_count = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count) != ERROR_SUCCESS)
        return {};
    Vector<DISPLAYCONFIG_PATH_INFO> paths;
    Vector<DISPLAYCONFIG_MODE_INFO> modes;
    paths.resize(path_count);
    modes.resize(mode_count);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(), &mode_count, modes.data(), nullptr) != ERROR_SUCCESS)
        return {};
    for (UINT32 i = 0; i < path_count && i < paths.size(); ++i) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME name {};
        name.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        name.header.size = sizeof(name);
        name.header.adapterId = paths[i].sourceInfo.adapterId;
        name.header.id = paths[i].sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&name.header) != ERROR_SUCCESS)
            continue;
        if (wcscmp(name.viewGdiDeviceName, monitor_info.szDevice) == 0)
            return SourceOfMonitor { .adapter = paths[i].sourceInfo.adapterId, .source_id = paths[i].sourceInfo.id };
    }
    return {};
}

static AK::Duration duration_of_counter_ticks(i64 ticks)
{
    static double const nanoseconds_per_tick = [] {
        LARGE_INTEGER ticks_per_second {};
        QueryPerformanceFrequency(&ticks_per_second);
        return 1'000'000'000.0 / static_cast<double>(ticks_per_second.QuadPart);
    }();
    return AK::Duration::from_nanoseconds(static_cast<i64>(static_cast<double>(ticks) * nanoseconds_per_tick));
}

// Waits for the vertical blanks of one monitor on a thread of its own, and keeps the times of the refreshes that they
// tell of.
class BlanksOfMonitor final : public AtomicRefCounted<BlanksOfMonitor> {
public:
    BlanksOfMonitor(HMONITOR monitor, TicksOfDisplay ticks)
        : m_monitor(monitor)
        , m_looks_at_frames_of_window_manager(ticks == TicksOfDisplay::BetweenTheFramesOfTheWindowManager)
    {
    }

    void keep_watching(double refresh_rate)
    {
        auto start_the_thread = false;
        {
            MutexLocker locker(m_mutex);
            m_nominal_interval = AK::Duration::from_nanoseconds(static_cast<i64>((1'000'000'000.0 / refresh_rate) + 0.5));
            m_grid.set_nominal_interval(m_nominal_interval);
            m_watch_until = MonotonicTime::now() + time_blanks_are_watched_after_a_tick_was_wanted;
            start_the_thread = !m_thread_was_started;
            m_thread_was_started = true;
            m_wanted.signal();
        }
        if (!start_the_thread)
            return;
        auto thread = Threading::Thread::construct("DisplayBlanks"sv, [self = NonnullRefPtr(*this)] {
            self->wait_for_blanks();
            return static_cast<intptr_t>(0);
        });
        // NB: Without the thread no blank is heard, and the ticks come by the timer alone.
        if (thread->try_start().is_error())
            return;
        // NB: A wait for the blank of a display that sleeps can take long, and nothing must wait for this thread then.
        //     It ends on its own once it sees that it was told to.
        thread->detach();
    }

    Optional<DisplayRefreshTimes> refresh_times_at(MonotonicTime now)
    {
        MutexLocker locker(m_mutex);
        auto times = m_grid.times_at(now);
        if (times.has_value())
            times->frames_begin_before_their_refresh_by = m_frame_leads.usual_at(now);
        return times;
    }

    void stop()
    {
        MutexLocker locker(m_mutex);
        m_stopping = true;
        m_wanted.signal();
    }

private:
    void wait_for_blanks()
    {
        // NB: The thread does next to nothing, and the time at which it wakes is all that it is for.
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);

        ComPtr<IDXGIOutput> output;
        auto time_until_next_look = shortest_time_between_looks_for_the_display;
        size_t waits_that_ended_at_once = 0;
        for (;;) {
            AK::Duration nominal_interval;
            {
                MutexLocker locker(m_mutex);
                while (!m_stopping && MonotonicTime::now() >= m_watch_until)
                    m_wanted.wait();
                if (m_stopping)
                    return;
                nominal_interval = m_nominal_interval;
            }

            if (!output) {
                output = output_of_monitor(m_monitor);
                m_target_of_window_manager = {};
                m_source_was_asked_for_at = {};
                if (!output) {
                    // NB: The display was taken away, or the id is not the handle of a monitor.
                    if (rest_for(time_until_next_look))
                        return;
                    time_until_next_look = min(time_until_next_look + time_until_next_look, longest_time_between_looks_for_the_display);
                    continue;
                }
                time_until_next_look = shortest_time_between_looks_for_the_display;
            }

            auto time_before = MonotonicTime::now();
            auto result = output->WaitForVBlank();
            auto time_after = MonotonicTime::now();
            if (FAILED(result)) {
                output = nullptr;
                if (rest_for(nominal_interval))
                    return;
                continue;
            }
            // NB: The wait for the blank of a display that sleeps ends at once. So does one that began right before a
            //     blank, which is told from it by the wait after it.
            static constexpr auto shortest_wait_for_a_blank = AK::Duration::from_microseconds(500);
            if (time_after - time_before < min(shortest_wait_for_a_blank, nominal_interval.scaled_by(1, 8))) {
                if (++waits_that_ended_at_once < 2)
                    continue;
                // NB: Windows may have another output for the monitor by now: after a change of displays, the outputs
                //     from before the change stay as they were.
                static constexpr size_t waits_that_ended_at_once_before_another_look = 64;
                if (waits_that_ended_at_once % waits_that_ended_at_once_before_another_look == 0)
                    output = nullptr;
                if (rest_for(nominal_interval))
                    return;
                continue;
            }
            waits_that_ended_at_once = 0;

            {
                MutexLocker locker(m_mutex);
                m_grid.blank_was_heard_at(time_after);
            }
            look_at_frames_of_window_manager(time_after, nominal_interval);
        }
    }

    // Takes note of how long before the refreshes of the monitor the window manager began the frames that they showed.
    void look_at_frames_of_window_manager(MonotonicTime now, AK::Duration nominal_interval)
    {
        if (!m_looks_at_frames_of_window_manager)
            return;
        auto const* frames = WindowManagerFrames::the();
        if (!frames)
            return;
        // NB: The window manager keeps what it tells of a frame for a while, so not every blank needs a look.
        static constexpr auto time_between_looks = AK::Duration::from_milliseconds(30);
        if (m_last_look_at_frames.has_value() && now - *m_last_look_at_frames < time_between_looks)
            return;
        m_last_look_at_frames = now;

        UINT64 newest_frame = 0;
        if (FAILED(frames->get_frame_id(WindowManagerFrames::id_of_newest_completed_frame, &newest_frame)))
            return;
        static constexpr UINT64 most_frames_looked_at = 32;
        if (newest_frame < m_last_frame_looked_at || newest_frame - m_last_frame_looked_at > most_frames_looked_at)
            m_last_frame_looked_at = newest_frame - min(newest_frame, most_frames_looked_at);

        for (auto frame = m_last_frame_looked_at + 1; frame <= newest_frame; ++frame) {
            CompositionFrameStatistics frame_statistics {};
            if (!m_target_of_window_manager.has_value()) {
                auto source = source_of_the_monitor(now);
                if (!source.has_value())
                    break;
                Array<CompositionTargetId, 16> targets {};
                UINT target_count = 0;
                if (FAILED(frames->get_statistics(frame, &frame_statistics, static_cast<UINT>(targets.size()), targets.data(), &target_count)))
                    continue;
                for (UINT i = 0; i < target_count && i < targets.size(); ++i) {
                    auto const& target = targets[i];
                    if (target.display_adapter.LowPart == source->adapter.LowPart && target.display_adapter.HighPart == source->adapter.HighPart && target.source_id == source->source_id) {
                        m_target_of_window_manager = target;
                        break;
                    }
                }
                if (!m_target_of_window_manager.has_value())
                    break;
            } else if (FAILED(frames->get_statistics(frame, &frame_statistics, 0, nullptr, nullptr))) {
                continue;
            }

            CompositionTargetStatistics target_statistics {};
            if (FAILED(frames->get_target_statistics(frame, &*m_target_of_window_manager, &target_statistics))) {
                // NB: After a change of displays, the window manager may know the monitor by another name.
                m_target_of_window_manager = {};
                continue;
            }
            // NB: A frame that was not handed to the monitor has nothing to tell of a refresh.
            auto refresh = target_statistics.completed.refresh_count;
            if (target_statistics.present_time == 0 || refresh == 0 || refresh == m_last_refresh_that_showed_a_frame)
                continue;
            m_last_refresh_that_showed_a_frame = refresh;
            auto lead = duration_of_counter_ticks(static_cast<i64>(target_statistics.completed.time) - static_cast<i64>(frame_statistics.start_time));
            if (lead <= AK::Duration::zero() || lead > nominal_interval.scaled_by(4, 1))
                continue;
            MutexLocker locker(m_mutex);
            m_frame_leads.a_frame_began_before_its_refresh_by(lead, now);
        }
        m_last_frame_looked_at = newest_frame;
    }

    Optional<SourceOfMonitor> source_of_the_monitor(MonotonicTime now)
    {
        // NB: Windows takes a while to tell where a monitor is plugged in, and this thread is there to wake on time.
        //     So it is asked once a second at most, however often the window manager has nothing to tell of the
        //     monitor by the name that was found.
        static constexpr auto time_between_asking_for_the_source = AK::Duration::from_seconds(1);
        if (!m_source_was_asked_for_at.has_value() || now - *m_source_was_asked_for_at >= time_between_asking_for_the_source) {
            m_source_was_asked_for_at = now;
            m_source = source_of_monitor(m_monitor);
        }
        return m_source;
    }

    // Answers whether the thread was told to end meanwhile.
    bool rest_for(AK::Duration time)
    {
        MutexLocker locker(m_mutex);
        if (!m_stopping)
            (void)m_wanted.wait_for(time);
        return m_stopping;
    }

    HMONITOR m_monitor { nullptr };
    bool m_looks_at_frames_of_window_manager { true };
    Mutex m_mutex;
    ConditionVariable m_wanted { m_mutex };
    DisplayRefreshGrid m_grid;
    FrameLeads m_frame_leads;
    AK::Duration m_nominal_interval;
    MonotonicTime m_watch_until;
    bool m_thread_was_started { false };
    bool m_stopping { false };

    // What the thread alone keeps.
    Optional<SourceOfMonitor> m_source;
    Optional<MonotonicTime> m_source_was_asked_for_at;
    Optional<CompositionTargetId> m_target_of_window_manager;
    Optional<MonotonicTime> m_last_look_at_frames;
    UINT64 m_last_frame_looked_at { 0 };
    UINT m_last_refresh_that_showed_a_frame { 0 };
};

class DisplayBlanksWindows final : public DisplayBlanks {
public:
    AK_ALLOC_WITH_KMALLOC;

    DisplayBlanksWindows(HMONITOR monitor, TicksOfDisplay ticks)
        : m_monitor(monitor)
        , m_blanks(adopt_ref(*new BlanksOfMonitor(monitor, ticks)))
    {
    }

    virtual ~DisplayBlanksWindows() override
    {
        m_blanks->stop();
    }

    virtual void keep_watching(double refresh_rate) override { m_blanks->keep_watching(refresh_rate); }

    virtual Optional<DisplayRefreshTimes> refresh_times_at(MonotonicTime now) override
    {
        auto times = m_blanks->refresh_times_at(now);
        if (Media::VideoCadenceLog::is_wanted() && times.has_value() != m_refresh_times_were_told) {
            m_refresh_times_were_told = times.has_value();
            // NB: LADYBIRD_VIDEO_LOG=1 prints what the ticks of a display go by, each time that it changes.
            if (times.has_value()) {
                warnln("Display {:p}: {:.4f} refreshes a second, and its ticks follow them", m_monitor, 1'000'000'000.0 / static_cast<double>(times->interval.to_nanoseconds()));
                m_frame_lead_was_told = false;
            } else
                warnln("Display {:p}: its refreshes are not heard of, and its ticks come by the timer", m_monitor);
        }
        if (Media::VideoCadenceLog::is_wanted() && times.has_value() && times->frames_begin_before_their_refresh_by.has_value() && !m_frame_lead_was_told) {
            m_frame_lead_was_told = true;
            auto const& leads = *times->frames_begin_before_their_refresh_by;
            warnln("Display {:p}: the window manager begins the frame of a refresh {:.2f} to {:.2f} ms before it", m_monitor, static_cast<double>(leads.shortest.to_microseconds()) / 1000.0, static_cast<double>(leads.longest.to_microseconds()) / 1000.0);
        }
        return times;
    }

private:
    HMONITOR m_monitor { nullptr };
    NonnullRefPtr<BlanksOfMonitor> m_blanks;
    bool m_refresh_times_were_told { false };
    bool m_frame_lead_was_told { false };
};

OwnPtr<DisplayBlanks> watch_blanks_of_display(u64 display_id, TicksOfDisplay ticks)
{
    // NB: The UI gives a display the handle of its monitor as its id, which is the same in every process of the
    //     session.
    return make<DisplayBlanksWindows>(reinterpret_cast<HMONITOR>(static_cast<uintptr_t>(display_id)), ticks);
}

}
