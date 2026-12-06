/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Array.h>
#include <AK/Assertions.h>
#include <AK/Math.h>
#include <AK/Platform.h>
#include <AK/QuickSort.h>
#include <AK/Vector.h>
#include <Compositor/DisplayBlanks.h>
#include <Compositor/VSyncScheduler.h>
#include <LibCore/Environment.h>
#include <LibCore/Timer.h>
#include <LibMedia/Sinks/VideoCadenceLog.h>

#if defined(AK_OS_MACOS)
#    include <AK/Atomic.h>
#    include <AK/AtomicRefCounted.h>
#    include <AK/NonnullRefPtr.h>
#    include <AK/RefPtr.h>
#    include <CoreGraphics/CoreGraphics.h>
#    include <CoreVideo/CoreVideo.h>
#    include <LibCore/EventLoop.h>
#endif

namespace Compositor {

// NB: The ticks stay where they are until the place they are wanted at is further from it than the shorter of this
//     part of the time between two refreshes and this time, and they move no more often than once in a second: the
//     times that tell the place change a little with every frame, and a tick that moves comes sooner or later than
//     the page expects it.
static constexpr i64 part_of_a_refresh_that_ticks_are_left_off_their_place_by = 4;
static constexpr i64 longest_time_that_ticks_are_left_off_their_place_by_ns = 1'500'000;
static constexpr i64 shortest_time_between_two_moves_of_the_ticks_ns = 1'000'000'000;
// NB: A frame that takes longer than this part of the time between two refreshes is one that the GPU has no time
//     for, or one that waits for something other than its tick. Ticks that came sooner would not bring it forward.
static constexpr i64 part_of_a_refresh_that_a_frame_is_taken_to_take_at_most = 2;

class TimerVSyncScheduler final : public VSyncScheduler {
public:
    AK_ALLOC_WITH_KMALLOC;

    TimerVSyncScheduler(Function<void(MonotonicTime)>&& tick_callback, OwnPtr<DisplayBlanks> blanks_of_display)
        : m_tick_callback(move(tick_callback))
        , m_blanks_of_display(move(blanks_of_display))
        , m_timer(Core::Timer::create_single_shot(AK::Duration::from_milliseconds(0), [this] {
            fire();
        }))
    {
    }

    virtual ~TimerVSyncScheduler() override
    {
        m_timer->on_timeout = {};
        m_timer->stop();
    }

    virtual void schedule(double refresh_rate) override
    {
        VERIFY(refresh_rate == refresh_rate);
        VERIFY(refresh_rate > 0);
        VERIFY(refresh_rate < AK::Infinity<double>);

        auto refresh_rate_changed = m_refresh_rate != refresh_rate;
        m_refresh_rate = refresh_rate;
        if (m_blanks_of_display)
            m_blanks_of_display->keep_watching(refresh_rate);
        auto now = MonotonicTime::now();
        if (!m_next_tick_time.has_value() || refresh_rate_changed) {
            // NB: The first tick time is the one after now, which the advance below goes on to.
            m_interval_of_display = {};
            m_time_ticks_come_after_refreshes_by_ns = {};
            m_ticks_moved_at = {};
            m_next_tick_time = now;
        }
        advance_next_tick_time_past(now);

        if (m_timer->is_active() && !refresh_rate_changed)
            return;

        arm_timer(now);
    }

    virtual Optional<MonotonicTime> most_recent_tick_time(MonotonicTime now, double refresh_rate) override
    {
        if (!m_next_tick_time.has_value() || m_refresh_rate != refresh_rate)
            return {};

        advance_next_tick_time_past(now);
        return *m_next_tick_time - frame_interval();
    }

    virtual bool fire_tick_whose_time_has_passed(FrameToPaint frame_to_paint) override
    {
        if (!m_timer->is_active() || !m_next_tick_time.has_value())
            return false;

        // NB: A tick is asked for at the next tick time of the display, however long ago the last one fired. One that
        //     is asked for while the event loop is kept from its timers, with a tick time gone by unused, would have
        //     fired at that tick time had it been asked for then, so it fires as that tick, late as any tick may be.
        //     No more ticks fire for it than the display has tick times.
        auto now = MonotonicTime::now();
        advance_next_tick_time_past(now);
        auto frame_time = *m_next_tick_time - frame_interval();
        count_tick_times_up_to(frame_time);
        if (a_tick_fired_for(frame_time)) {
            // NB: A tick with this tick time has fired. No more frames are painted than the display has tick times,
            //     whichever ticks paint them.
            if (frame_to_paint == FrameToPaint::No || m_tick_times_without_a_frame == 0)
                return false;
        }

        m_timer->stop();
        m_frame_time_of_last_tick = frame_time;
        m_tick_callback(frame_time);
        return true;
    }

    virtual void did_paint_frame() override
    {
        if (m_tick_times_without_a_frame > 0)
            --m_tick_times_without_a_frame;
    }

    virtual void did_finish_frame_after(AK::Duration time_since_its_tick) override
    {
        m_times_to_finish_frames_ns[m_next_time_to_finish_a_frame] = time_since_its_tick.to_nanoseconds();
        m_next_time_to_finish_a_frame = (m_next_time_to_finish_a_frame + 1) % times_to_finish_frames_kept;
        m_count_of_times_to_finish_frames = min(m_count_of_times_to_finish_frames + 1, times_to_finish_frames_kept);
        if (m_count_of_times_to_finish_frames < times_to_finish_frames_needed)
            return;
        Vector<i64, times_to_finish_frames_kept> times_ns;
        times_ns.append(m_times_to_finish_frames_ns.data(), m_count_of_times_to_finish_frames);
        quick_sort(times_ns);
        m_usual_time_to_finish_a_frame_ns = times_ns[m_count_of_times_to_finish_frames / 2];
    }

private:
    void fire()
    {
        auto now = MonotonicTime::now();
        advance_next_tick_time_past(now);
        auto frame_time = *m_next_tick_time - frame_interval();
        if (m_blanks_of_display && a_tick_fired_for(frame_time)) {
            // NB: The timer was set for a refresh of the display that has since turned out to come later. The tick
            //     waits for it, rather than fire twice for the refresh before it.
            arm_timer(now);
            return;
        }
        count_tick_times_up_to(frame_time);
        m_frame_time_of_last_tick = frame_time;
        m_tick_callback(frame_time);
    }

    // The tick times that no frame was painted for, of which the two latest count: a frame that the GPU finishes late
    // is followed closely by the next one, and both are painted.
    void count_tick_times_up_to(MonotonicTime frame_time)
    {
        static constexpr i64 most_tick_times_counted = 2;
        if (!m_frame_time_counted_up_to.has_value()) {
            m_frame_time_counted_up_to = frame_time;
            m_tick_times_without_a_frame = 1;
            return;
        }
        if (frame_time <= *m_frame_time_counted_up_to)
            return;
        auto interval = frame_interval().to_nanoseconds();
        auto tick_times_passed = ((frame_time - *m_frame_time_counted_up_to).to_nanoseconds() + interval / 2) / interval;
        m_tick_times_without_a_frame = min(most_tick_times_counted, m_tick_times_without_a_frame + tick_times_passed);
        m_frame_time_counted_up_to = frame_time;
    }

    // Whether the tick that fired last was the one with this tick time.
    bool a_tick_fired_for(MonotonicTime frame_time) const
    {
        if (!m_frame_time_of_last_tick.has_value())
            return false;
        if (!m_blanks_of_display)
            return frame_time <= *m_frame_time_of_last_tick;
        // NB: The refresh times of a display are known a little better with every blank that is heard, so the time of
        //     one and the same tick moves by a hair from one look to the next.
        return frame_time - *m_frame_time_of_last_tick < frame_interval().scaled_by(1, 2);
    }

    // The time from one tick to the next: as the display has it where its blanks are heard, and else as its mode says.
    AK::Duration frame_interval() const
    {
        if (m_interval_of_display.has_value())
            return *m_interval_of_display;
        return AK::Duration::from_nanoseconds(static_cast<i64>((1'000'000'000.0 / m_refresh_rate) + 0.5));
    }

    // Moves the tick times to their place against the refreshes of the display, each to the place nearest to it.
    //
    // A timer and a display each count time by a clock of their own, so the ticks of a timer wander through the
    // refreshes of the display: by a whole refresh in ten minutes where the two differ by a part in 36,000. For a
    // part of that time the frames that the ticks paint are done about when the window manager puts together what a
    // refresh shows. Some are then in time for a refresh and others just miss it, and the display shows one frame for
    // two refreshes and the next for none.
    void follow_the_display(MonotonicTime now)
    {
        if (!m_blanks_of_display)
            return;
        auto times = m_blanks_of_display->refresh_times_at(now);
        if (!times.has_value()) {
            // NB: The tick times stay where they are, and go on by the timer.
            m_interval_of_display = {};
            m_time_ticks_come_after_refreshes_by_ns = {};
            m_ticks_moved_at = {};
            return;
        }
        m_interval_of_display = times->interval;
        auto interval = times->interval.to_nanoseconds();
        auto tick_time = times->refresh_time + AK::Duration::from_nanoseconds(time_ticks_come_after_refreshes_by_ns(*times, now));
        auto since_tick_time = (*m_next_tick_time - tick_time).to_nanoseconds();
        auto ticks_since = since_tick_time >= 0 ? (since_tick_time + interval / 2) / interval : -((-since_tick_time + interval / 2) / interval);
        m_next_tick_time = tick_time + AK::Duration::from_nanoseconds(ticks_since * interval);
        // NB: The tick time before the next one has come, wherever the next one moves to.
        if (*m_next_tick_time - times->interval > now)
            *m_next_tick_time = *m_next_tick_time - times->interval;
    }

    // How long after a refresh of the display a tick comes.
    //
    // Where nothing is known of the frames of the window manager, a tick comes at a refresh. Where they are known, the
    // frame that a tick paints is to be drawn in full half way between the latest that the window manager begins the
    // frame of one refresh and the earliest that it begins the frame of the next: a frame that is done about when
    // those begin is now in time for a refresh and now not, and the display shows one frame for two refreshes and the
    // next for none. So a tick comes before that time by as long as a frame usually takes from its tick, which is
    // told by the frames before it. A page that paints in a millisecond and a page that paints in five then have
    // their frames done at the same time.
    i64 time_ticks_come_after_refreshes_by_ns(DisplayRefreshTimes const& times, MonotonicTime now)
    {
        if (!times.frames_begin_before_their_refresh_by.has_value())
            return m_time_ticks_come_after_refreshes_by_ns.value_or(0);
        auto interval = times.interval.to_nanoseconds();
        auto const& leads = *times.frames_begin_before_their_refresh_by;
        // NB: Frames that begin at any time between two refreshes leave no place half way between them: a page that
        //     is being loaded or closed presents at odd times.
        if (leads.longest - leads.shortest >= times.interval)
            return m_time_ticks_come_after_refreshes_by_ns.value_or(0);
        auto frames_are_done_after_a_refresh_by = (interval - leads.shortest.to_nanoseconds() - leads.longest.to_nanoseconds()) / 2;
        auto a_frame_takes = min(m_usual_time_to_finish_a_frame_ns, interval / part_of_a_refresh_that_a_frame_is_taken_to_take_at_most);
        auto wanted = frames_are_done_after_a_refresh_by - a_frame_takes;
        if (m_time_ticks_come_after_refreshes_by_ns.has_value()) {
            // NB: Ticks a whole refresh apart are in the same place.
            auto off_its_place_by = (wanted - *m_time_ticks_come_after_refreshes_by_ns) % interval;
            if (off_its_place_by > interval / 2)
                off_its_place_by -= interval;
            else if (off_its_place_by < -(interval / 2))
                off_its_place_by += interval;
            auto left_off_its_place_by = min(interval / part_of_a_refresh_that_ticks_are_left_off_their_place_by, longest_time_that_ticks_are_left_off_their_place_by_ns);
            if (AK::abs(off_its_place_by) <= left_off_its_place_by)
                return *m_time_ticks_come_after_refreshes_by_ns;
            if (m_ticks_moved_at.has_value() && (now - *m_ticks_moved_at).to_nanoseconds() < shortest_time_between_two_moves_of_the_ticks_ns)
                return *m_time_ticks_come_after_refreshes_by_ns;
            m_ticks_moved_at = now;
        }
        m_time_ticks_come_after_refreshes_by_ns = wanted;
        if (Media::VideoCadenceLog::is_wanted())
            warnln("Ticks of a display come {:.2f} ms after its refreshes: a frame is to be done {:.2f} ms after a refresh, and takes {:.2f} ms from its tick", static_cast<double>(wanted) / 1'000'000.0, static_cast<double>(frames_are_done_after_a_refresh_by) / 1'000'000.0, static_cast<double>(a_frame_takes) / 1'000'000.0);
        return wanted;
    }

    void advance_next_tick_time_past(MonotonicTime now)
    {
        VERIFY(m_next_tick_time.has_value());
        follow_the_display(now);
        if (*m_next_tick_time > now)
            return;

        auto interval = frame_interval();
        auto intervals_to_advance = (now - *m_next_tick_time).to_nanoseconds() / interval.to_nanoseconds() + 1;
        *m_next_tick_time += AK::Duration::from_nanoseconds(intervals_to_advance * interval.to_nanoseconds());
    }

    void arm_timer(MonotonicTime now)
    {
        VERIFY(m_next_tick_time.has_value());
        advance_next_tick_time_past(now);
        VERIFY(*m_next_tick_time > now);

        // NB: The timer is armed against a fixed display grid. Advancing by whole intervals keeps request and update
        //     latency from shifting later ticks.
        m_timer->restart(*m_next_tick_time - now);
    }

    Function<void(MonotonicTime)> m_tick_callback;
    OwnPtr<DisplayBlanks> m_blanks_of_display;
    Optional<AK::Duration> m_interval_of_display;
    double m_refresh_rate { 60.0 };
    RefPtr<Core::Timer> m_timer;
    Optional<MonotonicTime> m_next_tick_time;
    Optional<MonotonicTime> m_frame_time_of_last_tick;
    Optional<MonotonicTime> m_frame_time_counted_up_to;
    i64 m_tick_times_without_a_frame { 0 };
    // How long frames took of late from their ticks until they were drawn in full, and the middle one of those times.
    static constexpr size_t times_to_finish_frames_kept = 32;
    static constexpr size_t times_to_finish_frames_needed = 8;
    Array<i64, times_to_finish_frames_kept> m_times_to_finish_frames_ns {};
    size_t m_count_of_times_to_finish_frames { 0 };
    size_t m_next_time_to_finish_a_frame { 0 };
    i64 m_usual_time_to_finish_a_frame_ns { 0 };
    Optional<i64> m_time_ticks_come_after_refreshes_by_ns;
    Optional<MonotonicTime> m_ticks_moved_at;
};

#if defined(AK_OS_MACOS)

static constexpr int display_link_idle_stop_delay_ms = 250;

static CVReturn display_link_callback(CVDisplayLinkRef, CVTimeStamp const*, CVTimeStamp const*, CVOptionFlags, CVOptionFlags*, void* context);

class DisplayLinkState final : public AtomicRefCounted<DisplayLinkState> {
public:
    static RefPtr<DisplayLinkState> create(u64 display_id, Core::EventLoop& event_loop, Function<void(MonotonicTime)>&& tick_callback)
    {
        CVDisplayLinkRef display_link = nullptr;

#    pragma clang diagnostic push
#    pragma clang diagnostic ignored "-Wdeprecated-declarations"
        auto result = CVDisplayLinkCreateWithCGDisplay(static_cast<CGDirectDisplayID>(display_id), &display_link);
#    pragma clang diagnostic pop

        if (result != kCVReturnSuccess || !display_link)
            return nullptr;

        auto state = adopt_ref(*new DisplayLinkState(event_loop, display_link));

#    pragma clang diagnostic push
#    pragma clang diagnostic ignored "-Wdeprecated-declarations"
        result = CVDisplayLinkSetOutputCallback(display_link, display_link_callback, state.ptr());
#    pragma clang diagnostic pop

        if (result != kCVReturnSuccess)
            return nullptr;

        state->tick_callback = move(tick_callback);
        return state;
    }

    ~DisplayLinkState()
    {
        stop_display_link();
    }

    bool request_tick();
    void stop_display_link();
    void schedule_display_link_stop_if_idle();
    void stop_display_link_if_idle();
    bool consume_tick_request();
    bool is_valid() const;
    bool is_running() const;

    Core::EventLoop& event_loop;
    Function<void(MonotonicTime)> tick_callback;
    Atomic<bool> invalidated { false };
    Atomic<bool> tick_requested { false };
    Atomic<i64> most_recent_tick_time_nanoseconds { 0 };
    CVDisplayLinkRef display_link { nullptr };
    NonnullRefPtr<Core::Timer> idle_stop_timer;

private:
    DisplayLinkState(Core::EventLoop& event_loop, CVDisplayLinkRef display_link)
        : event_loop(event_loop)
        , display_link(display_link)
        , idle_stop_timer(Core::Timer::create_single_shot(AK::Duration::from_milliseconds(display_link_idle_stop_delay_ms), [this] {
            stop_display_link_if_idle();
        }))
    {
    }
};

bool DisplayLinkState::request_tick()
{
    if (invalidated.load() || !display_link)
        return false;

    tick_requested.store(true);
    idle_stop_timer->stop();

#    pragma clang diagnostic push
#    pragma clang diagnostic ignored "-Wdeprecated-declarations"
    auto is_running = CVDisplayLinkIsRunning(display_link);
#    pragma clang diagnostic pop

    if (is_running)
        return true;

#    pragma clang diagnostic push
#    pragma clang diagnostic ignored "-Wdeprecated-declarations"
    auto result = CVDisplayLinkStart(display_link);
#    pragma clang diagnostic pop

    if (result == kCVReturnSuccess || result == kCVReturnDisplayLinkAlreadyRunning)
        return true;

    tick_requested.store(false);
    return false;
}

void DisplayLinkState::stop_display_link()
{
    invalidated.store(true);
    tick_requested.store(false);
    idle_stop_timer->on_timeout = {};
    idle_stop_timer->stop();

    if (!display_link)
        return;

#    pragma clang diagnostic push
#    pragma clang diagnostic ignored "-Wdeprecated-declarations"
    CVDisplayLinkStop(display_link);
#    pragma clang diagnostic pop
    CVDisplayLinkRelease(display_link);
    display_link = nullptr;
}

void DisplayLinkState::schedule_display_link_stop_if_idle()
{
    if (invalidated.load() || tick_requested.load() || !display_link)
        return;

    idle_stop_timer->restart(AK::Duration::from_milliseconds(display_link_idle_stop_delay_ms));
}

void DisplayLinkState::stop_display_link_if_idle()
{
    if (invalidated.load() || tick_requested.load() || !display_link)
        return;

#    pragma clang diagnostic push
#    pragma clang diagnostic ignored "-Wdeprecated-declarations"
    CVDisplayLinkStop(display_link);
#    pragma clang diagnostic pop
}

bool DisplayLinkState::consume_tick_request()
{
    if (invalidated.load())
        return false;

    if (!tick_requested.exchange(false))
        return false;

    return true;
}

bool DisplayLinkState::is_valid() const
{
    return !invalidated.load();
}

bool DisplayLinkState::is_running() const
{
    if (invalidated.load() || !display_link)
        return false;

#    pragma clang diagnostic push
#    pragma clang diagnostic ignored "-Wdeprecated-declarations"
    auto running = CVDisplayLinkIsRunning(display_link);
#    pragma clang diagnostic pop
    return running;
}

class CVDisplayLinkVSyncScheduler final : public VSyncScheduler {
public:
    AK_ALLOC_WITH_KMALLOC;

    static OwnPtr<CVDisplayLinkVSyncScheduler> try_create(u64 display_id, Function<void(MonotonicTime)>&& tick_callback)
    {
        auto state = DisplayLinkState::create(display_id, Core::EventLoop::current(), move(tick_callback));
        if (!state)
            return nullptr;
        return adopt_own(*new CVDisplayLinkVSyncScheduler(state.release_nonnull()));
    }

    explicit CVDisplayLinkVSyncScheduler(NonnullRefPtr<DisplayLinkState> state)
        : m_state(move(state))
    {
    }

    virtual ~CVDisplayLinkVSyncScheduler() override
    {
        m_state->stop_display_link();
    }

    virtual void schedule(double) override
    {
        m_state->request_tick();
    }

    virtual Optional<MonotonicTime> most_recent_tick_time(MonotonicTime now, double refresh_rate) override
    {
        if (!m_state->is_running())
            return {};

        auto tick_time_nanoseconds = m_state->most_recent_tick_time_nanoseconds.load();
        if (tick_time_nanoseconds == 0 || tick_time_nanoseconds > now.nanoseconds())
            return {};

        auto age_nanoseconds = now.nanoseconds() - tick_time_nanoseconds;
        auto frame_interval_nanoseconds = static_cast<i64>((1'000'000'000.0 / refresh_rate) + 0.5);
        if (age_nanoseconds >= frame_interval_nanoseconds)
            return {};
        return now - AK::Duration::from_nanoseconds(age_nanoseconds);
    }

private:
    NonnullRefPtr<DisplayLinkState> m_state;
};

static CVReturn display_link_callback(CVDisplayLinkRef, CVTimeStamp const*, CVTimeStamp const*, CVOptionFlags, CVOptionFlags*, void* context)
{
    auto state = NonnullRefPtr { *static_cast<DisplayLinkState*>(context) };
    auto frame_time = MonotonicTime::now();
    state->most_recent_tick_time_nanoseconds.store(frame_time.nanoseconds());
    if (!state->consume_tick_request())
        return kCVReturnSuccess;

    // NB: Sample the shared monotonic clock on the display-link thread so deferred delivery does not shift the
    //     frame timestamp to the Compositor event-loop wakeup time.
    state->event_loop.deferred_invoke([state = move(state), frame_time] {
        if (!state->is_valid())
            return;
        state->tick_callback(frame_time);
        state->schedule_display_link_stop_if_idle();
    });
    return kCVReturnSuccess;
}

OwnPtr<VSyncScheduler> create_vsync_scheduler(Optional<u64> display_id, Function<void(MonotonicTime)>&& tick_callback)
{
    if (display_id.has_value()) {
        if (auto scheduler = CVDisplayLinkVSyncScheduler::try_create(*display_id, move(tick_callback)); scheduler)
            return scheduler;
    }

    return make<TimerVSyncScheduler>(move(tick_callback), nullptr);
}

#else

// NB: LADYBIRD_VSYNC_SOURCE=timer leaves the ticks to the timer alone, as they were. LADYBIRD_VSYNC_SOURCE=refresh
//     has them come at the refreshes of the display, whenever the window manager begins its frames.
static TicksOfDisplay ticks_of_a_display()
{
    static TicksOfDisplay const ticks = [] {
        auto value = Core::Environment::get("LADYBIRD_VSYNC_SOURCE"sv);
        if (value.has_value() && value->equals_ignoring_ascii_case("timer"sv))
            return TicksOfDisplay::ByTheTimer;
        if (value.has_value() && value->equals_ignoring_ascii_case("refresh"sv))
            return TicksOfDisplay::AtItsRefreshes;
        return TicksOfDisplay::BetweenTheFramesOfTheWindowManager;
    }();
    return ticks;
}

OwnPtr<VSyncScheduler> create_vsync_scheduler(Optional<u64> display_id, Function<void(MonotonicTime)>&& tick_callback)
{
    OwnPtr<DisplayBlanks> blanks_of_display;
    if (display_id.has_value() && ticks_of_a_display() != TicksOfDisplay::ByTheTimer)
        blanks_of_display = watch_blanks_of_display(*display_id, ticks_of_a_display());
    return make<TimerVSyncScheduler>(move(tick_callback), move(blanks_of_display));
}

#endif

NonnullOwnPtr<VSyncScheduler> create_timer_vsync_scheduler(OwnPtr<DisplayBlanks> blanks_of_display, Function<void(MonotonicTime)>&& tick_callback)
{
    return make<TimerVSyncScheduler>(move(tick_callback), move(blanks_of_display));
}

}
