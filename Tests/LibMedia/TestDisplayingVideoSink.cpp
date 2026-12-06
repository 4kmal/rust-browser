/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/NonnullRefPtr.h>
#include <AK/Vector.h>
#include <LibCore/EventLoop.h>
#include <LibMedia/MonotonicMediaClock.h>
#include <LibMedia/Producers/VideoProducer.h>
#include <LibMedia/Sinks/DisplayingVideoSink.h>
#include <LibMediaCodecs/VideoFrame.h>
#include <LibMediaCodecs/VideoFramePool.h>
#include <LibTest/TestCase.h>

#include "TestMediaCommon.h"

namespace {

NonnullRefPtr<Media::VideoFrame> create_test_frame(Media::VideoFramePool& pool, AK::Duration timestamp, AK::Duration duration)
{
    static constexpr Gfx::IntSize frame_size { 2, 2 };
    static constexpr u8 bit_depth = 8;
    auto subsampling = Media::Subsampling(true, true);

    auto plane_sizes = MUST(Gfx::YUVData::plane_sizes(frame_size, bit_depth, subsampling));
    auto acquired = pool.try_acquire(plane_sizes.total).release_value();
    return make_ref_counted<Media::VideoFrame>(timestamp, duration, Gfx::Size<u32>(frame_size), bit_depth, subsampling, Media::ColorMetadata {}, move(acquired.storage));
}

}

TEST_CASE(seek_resolving_frame_is_presented_even_when_stale)
{
    never_destroyed_event_loop();

    auto pool = MUST(Media::VideoFramePool::create());
    auto clock = MUST(Media::MonotonicMediaClock::try_create());
    clock->seek(AK::Duration::from_milliseconds(1000));

    auto sink = MUST(Media::DisplayingVideoSink::try_create(clock->time_reader()));
    auto producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(producer));
    sink->set_ticking(true);

    // The producer resolves the seek with a frame that covers the target, but whose presentation
    // interval has already passed relative to the clock.
    sink->seek(AK::Duration::from_milliseconds(900));
    producer->append_output(create_test_frame(*pool, AK::Duration::from_milliseconds(900), AK::Duration::from_milliseconds(33)), Media::PipelineStatus::HaveData);

    auto result = sink->update(MonotonicTime::now());
    EXPECT(result.new_frame_available);

    auto current_frame = sink->current_frame();
    EXPECT(current_frame != nullptr);
    EXPECT_EQ(current_frame->timestamp(), AK::Duration::from_milliseconds(900));
}

TEST_CASE(suspension_wake_releases_the_prefetched_frame)
{
    never_destroyed_event_loop();

    size_t freed_slots = 0;
    auto pool = MUST(Media::VideoFramePool::create());
    pool->set_slot_freed_callback([&freed_slots] { freed_slots++; });
    auto clock = MUST(Media::MonotonicMediaClock::try_create());
    clock->seek(AK::Duration::from_milliseconds(1000));

    auto sink = MUST(Media::DisplayingVideoSink::try_create(clock->time_reader()));
    auto producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(producer));
    sink->set_ticking(true);

    // Present the frame covering the current time, leaving the following frame prefetched.
    producer->append_output(create_test_frame(*pool, AK::Duration::from_milliseconds(1000), AK::Duration::from_milliseconds(33)), Media::PipelineStatus::HaveData);
    producer->append_output(create_test_frame(*pool, AK::Duration::from_milliseconds(1033), AK::Duration::from_milliseconds(33)), Media::PipelineStatus::HaveData);
    auto result = sink->update(MonotonicTime::now());
    EXPECT(result.new_frame_available);
    EXPECT_EQ(freed_slots, 0u);

    // The suspension wake must release the prefetched frame's slot while keeping the displayed frame.
    producer->append_output(nullptr, Media::PipelineStatus::Suspended);
    producer->wake();
    EXPECT_EQ(freed_slots, 1u);

    // Ticking past the prefetched frame's timestamp must not present it after the suspension.
    clock->seek(AK::Duration::from_milliseconds(1040));
    result = sink->update(MonotonicTime::now());
    EXPECT(!result.new_frame_available);
    auto current_frame = sink->current_frame();
    EXPECT(current_frame != nullptr);
    EXPECT_EQ(current_frame->timestamp(), AK::Duration::from_milliseconds(1000));
}

TEST_CASE(updates_are_required_until_the_clock_stops_and_frames_are_presented)
{
    never_destroyed_event_loop();

    auto pool = MUST(Media::VideoFramePool::create());
    auto clock = MUST(Media::MonotonicMediaClock::try_create());
    clock->seek(AK::Duration::from_milliseconds(1000));

    auto sink = MUST(Media::DisplayingVideoSink::try_create(clock->time_reader()));
    auto producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(producer));
    sink->set_ticking(true);

    // A seek in flight keeps updates required while the clock is stopped.
    sink->seek(AK::Duration::from_milliseconds(1000));
    EXPECT(sink->update(MonotonicTime::now()).may_require_updates);

    // Resolving the seek with a presentable frame leaves nothing due at the stopped clock.
    producer->append_output(create_test_frame(*pool, AK::Duration::from_milliseconds(1000), AK::Duration::from_milliseconds(33)), Media::PipelineStatus::HaveData);
    auto result = sink->update(MonotonicTime::now());
    EXPECT(result.new_frame_available);
    EXPECT(!result.may_require_updates);

    // A running clock requires updates regardless of pending frames.
    clock->resume();
    EXPECT(sink->update(MonotonicTime::now()).may_require_updates);

    clock->pause();
    EXPECT(!sink->update(MonotonicTime::now()).may_require_updates);
}

TEST_CASE(paused_sink_before_its_first_frame_stays_suspended)
{
    auto& loop = never_destroyed_event_loop();

    auto pool = MUST(Media::VideoFramePool::create());
    auto clock = MUST(Media::MonotonicMediaClock::try_create());

    auto sink = MUST(Media::DisplayingVideoSink::try_create(clock->time_reader()));
    Vector<Media::PipelineStatus> dispatched_statuses;
    sink->set_state_change_handler([&dispatched_statuses](Media::PipelineStatus status, Media::PipelineCheckpoint) {
        dispatched_statuses.append(status);
    });
    auto producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(producer));
    sink->set_ticking(true);

    // The first frame starts after the paused time, so the seek resolves with nothing to present yet.
    sink->seek(AK::Duration::zero());
    producer->append_output(create_test_frame(*pool, AK::Duration::from_milliseconds(40), AK::Duration::from_milliseconds(40)), Media::PipelineStatus::HaveData);
    EXPECT(sink->update(MonotonicTime::now()).new_frame_available);
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);
    EXPECT(!sink->update(MonotonicTime::now()).new_frame_available);
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);
    EXPECT(sink->current_frame() == nullptr);
    EXPECT_EQ(dispatched_statuses, (Vector { Media::PipelineStatus::HaveData }));

    // A suspension while paused must not be undone, since no frame is due until the clock moves.
    producer->append_output(nullptr, Media::PipelineStatus::Suspended);
    producer->wake();
    auto seek_count_at_suspension = producer->seek_count();
    for (auto i = 0; i < 3; i++)
        EXPECT(!sink->update(MonotonicTime::now()).may_require_updates);
    EXPECT_EQ(producer->seek_count(), seek_count_at_suspension);

    // Once the clock advances, the sink needs its frame again and resumes the input.
    clock->resume();
    sink->update(MonotonicTime::now());
    EXPECT_EQ(producer->seek_count(), seek_count_at_suspension + 1);
}

TEST_CASE(seek_within_the_displayed_frame_resumes_a_suspended_input)
{
    auto& loop = never_destroyed_event_loop();

    auto pool = MUST(Media::VideoFramePool::create());
    auto clock = MUST(Media::MonotonicMediaClock::try_create());
    clock->seek(AK::Duration::from_milliseconds(1000));

    auto sink = MUST(Media::DisplayingVideoSink::try_create(clock->time_reader()));
    Vector<Media::PipelineStatus> dispatched_statuses;
    sink->set_state_change_handler([&dispatched_statuses](Media::PipelineStatus status, Media::PipelineCheckpoint) {
        dispatched_statuses.append(status);
    });
    auto producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(producer));
    sink->set_ticking(true);

    producer->append_output(create_test_frame(*pool, AK::Duration::from_milliseconds(1000), AK::Duration::from_milliseconds(33)), Media::PipelineStatus::HaveData);
    EXPECT(sink->update(MonotonicTime::now()).new_frame_available);
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);

    producer->append_output(nullptr, Media::PipelineStatus::Suspended);
    producer->wake();
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);

    auto seek_count_before_seek = producer->seek_count();
    dispatched_statuses.clear();
    sink->seek(AK::Duration::from_milliseconds(1010));
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);
    EXPECT_EQ(producer->seek_count(), seek_count_before_seek + 1);
    EXPECT(dispatched_statuses.is_empty());
}

TEST_CASE(held_late_frame_waiting_on_input_reports_pending)
{
    auto& loop = never_destroyed_event_loop();

    auto pool = MUST(Media::VideoFramePool::create());
    auto clock = MUST(Media::MonotonicMediaClock::try_create());
    clock->seek(AK::Duration::from_milliseconds(1000));

    auto sink = MUST(Media::DisplayingVideoSink::try_create(clock->time_reader()));
    Vector<Media::PipelineStatus> dispatched_statuses;
    sink->set_state_change_handler([&dispatched_statuses](Media::PipelineStatus status, Media::PipelineCheckpoint) {
        dispatched_statuses.append(status);
    });
    auto producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(producer));
    sink->set_ticking(true);

    producer->append_output(create_test_frame(*pool, AK::Duration::from_milliseconds(1000), AK::Duration::from_milliseconds(33)), Media::PipelineStatus::HaveData);
    producer->append_output(create_test_frame(*pool, AK::Duration::from_milliseconds(1033), AK::Duration::from_milliseconds(33)), Media::PipelineStatus::HaveData);
    EXPECT(sink->update(MonotonicTime::now()).new_frame_available);
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);
    EXPECT_EQ(dispatched_statuses, (Vector { Media::PipelineStatus::HaveData }));

    // The clock passes the held frame while the input has nothing after it, so the sink is waiting for data.
    clock->seek(AK::Duration::from_milliseconds(1100));
    dispatched_statuses.clear();
    EXPECT(!sink->update(MonotonicTime::now()).new_frame_available);
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);
    EXPECT_EQ(sink->current_frame()->timestamp(), AK::Duration::from_milliseconds(1000));
    EXPECT_EQ(dispatched_statuses, (Vector { Media::PipelineStatus::Pending }));
}

TEST_CASE(seek_past_the_cached_frames_waits_for_the_frame_at_the_target)
{
    auto& loop = never_destroyed_event_loop();

    auto pool = MUST(Media::VideoFramePool::create());
    auto clock = MUST(Media::MonotonicMediaClock::try_create());
    clock->seek(AK::Duration::from_milliseconds(1000));

    auto sink = MUST(Media::DisplayingVideoSink::try_create(clock->time_reader()));
    Vector<Media::PipelineStatus> dispatched_statuses;
    sink->set_state_change_handler([&dispatched_statuses](Media::PipelineStatus status, Media::PipelineCheckpoint) {
        dispatched_statuses.append(status);
    });
    auto producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(producer));
    sink->set_ticking(true);

    producer->append_output(create_test_frame(*pool, AK::Duration::from_milliseconds(1000), AK::Duration::from_milliseconds(33)), Media::PipelineStatus::HaveData);
    producer->append_output(create_test_frame(*pool, AK::Duration::from_milliseconds(1033), AK::Duration::from_milliseconds(33)), Media::PipelineStatus::HaveData);
    EXPECT(sink->update(MonotonicTime::now()).new_frame_available);
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);

    // The target lies after the cached frames end, but before the later one's conservative end.
    clock->seek(AK::Duration::from_milliseconds(1080));
    dispatched_statuses.clear();
    sink->seek(AK::Duration::from_milliseconds(1080));
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);
    EXPECT(dispatched_statuses.is_empty());

    producer->append_output(create_test_frame(*pool, AK::Duration::from_milliseconds(1066), AK::Duration::from_milliseconds(33)), Media::PipelineStatus::HaveData);
    producer->wake();
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);
    EXPECT_EQ(sink->current_frame()->timestamp(), AK::Duration::from_milliseconds(1066));
    EXPECT_EQ(dispatched_statuses, (Vector { Media::PipelineStatus::HaveData }));
}

TEST_CASE(frames_passed_while_waiting_on_a_late_frame_are_counted_as_dropped)
{
    never_destroyed_event_loop();

    auto pool = MUST(Media::VideoFramePool::create());
    auto clock = MUST(Media::MonotonicMediaClock::try_create());
    clock->seek(AK::Duration::from_milliseconds(1000));

    auto sink = MUST(Media::DisplayingVideoSink::try_create(clock->time_reader()));
    auto producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(producer));
    sink->set_ticking(true);

    producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(1000), AK::Duration::from_milliseconds(40)));
    EXPECT(sink->update(MonotonicTime::now()).new_frame_available);
    EXPECT_EQ(sink->take_frame_counts().presented, 1u);

    // Both frames are late, and the second waits for a frame after it to replace it.
    clock->seek(AK::Duration::from_milliseconds(1200));
    for (auto timestamp : { 1040, 1080 })
        producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(timestamp), AK::Duration::from_milliseconds(40)));
    EXPECT(!sink->update(MonotonicTime::now()).new_frame_available);
    EXPECT_EQ(sink->current_frame()->timestamp(), AK::Duration::from_milliseconds(1000));
    auto frame_counts = sink->take_frame_counts();
    EXPECT_EQ(frame_counts.presented, 0u);
    EXPECT_EQ(frame_counts.dropped, 1u);
    EXPECT(sink->take_frame_counts().is_zero());
}

TEST_CASE(frame_past_its_duration_is_presented_until_the_next_frame_is_due)
{
    never_destroyed_event_loop();

    auto pool = MUST(Media::VideoFramePool::create());
    auto clock = MUST(Media::MonotonicMediaClock::try_create());
    clock->seek(AK::Duration::from_milliseconds(1000));

    auto sink = MUST(Media::DisplayingVideoSink::try_create(clock->time_reader()));
    auto producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(producer));
    sink->set_ticking(true);

    producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(1000), AK::Duration::from_milliseconds(40)));
    EXPECT(sink->update(MonotonicTime::now()).new_frame_available);
    EXPECT_EQ(sink->take_frame_counts().presented, 1u);

    // With reordered frames, a container can give a frame a duration of a single tick, although the frame after it
    // isn't due for another 40ms.
    clock->seek(AK::Duration::from_milliseconds(1060));
    producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(1040), AK::Duration::from_milliseconds(1)));
    producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(1080), AK::Duration::from_milliseconds(40)));
    EXPECT(sink->update(MonotonicTime::now()).new_frame_available);
    EXPECT_EQ(sink->current_frame()->timestamp(), AK::Duration::from_milliseconds(1040));
    auto frame_counts = sink->take_frame_counts();
    EXPECT_EQ(frame_counts.presented, 1u);
    EXPECT_EQ(frame_counts.dropped, 0u);
}

TEST_CASE(frames_passed_by_an_update_landing_on_time_are_counted_as_presented)
{
    never_destroyed_event_loop();

    auto pool = MUST(Media::VideoFramePool::create());
    auto clock = MUST(Media::MonotonicMediaClock::try_create());
    clock->seek(AK::Duration::from_milliseconds(1000));

    auto sink = MUST(Media::DisplayingVideoSink::try_create(clock->time_reader()));
    auto producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(producer));
    sink->set_ticking(true);

    producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(1000), AK::Duration::from_milliseconds(4)));
    EXPECT(sink->update(MonotonicTime::now()).new_frame_available);
    EXPECT_EQ(sink->take_frame_counts().presented, 1u);

    // Updates spaced further apart than the frames make the oldest ones late, but the frame landed on is on time.
    clock->seek(AK::Duration::from_milliseconds(1016));
    for (auto timestamp : { 1004, 1008, 1012, 1016 })
        producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(timestamp), AK::Duration::from_milliseconds(4)));
    EXPECT(sink->update(MonotonicTime::now()).new_frame_available);
    EXPECT_EQ(sink->current_frame()->timestamp(), AK::Duration::from_milliseconds(1016));
    auto frame_counts = sink->take_frame_counts();
    EXPECT_EQ(frame_counts.presented, 4u);
    EXPECT_EQ(frame_counts.dropped, 0u);
}

TEST_CASE(frames_passed_by_a_seek_within_the_cached_frames_are_not_counted)
{
    auto& loop = never_destroyed_event_loop();

    auto pool = MUST(Media::VideoFramePool::create());
    auto clock = MUST(Media::MonotonicMediaClock::try_create());
    clock->seek(AK::Duration::from_milliseconds(1000));

    auto sink = MUST(Media::DisplayingVideoSink::try_create(clock->time_reader()));
    auto producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(producer));
    sink->set_ticking(true);

    // A long frame followed by a short one, so that a seek within the long one's conservative end lands after the
    // short one's.
    producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(1000), AK::Duration::from_milliseconds(100)));
    producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(1100), AK::Duration::from_milliseconds(10)));
    EXPECT(sink->update(MonotonicTime::now()).new_frame_available);
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);
    EXPECT_EQ(sink->take_frame_counts().presented, 1u);

    producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(1110), AK::Duration::from_milliseconds(40)));
    clock->seek(AK::Duration::from_milliseconds(1120));
    sink->seek(AK::Duration::from_milliseconds(1120));
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);
    EXPECT_EQ(sink->current_frame()->timestamp(), AK::Duration::from_milliseconds(1110));
    auto frame_counts = sink->take_frame_counts();
    EXPECT_EQ(frame_counts.presented, 1u);
    EXPECT_EQ(frame_counts.dropped, 0u);
}

TEST_CASE(resuming_ticking_seeks_past_frames_held_behind_the_clock)
{
    never_destroyed_event_loop();

    auto pool = MUST(Media::VideoFramePool::create());
    auto clock = MUST(Media::MonotonicMediaClock::try_create());
    clock->seek(AK::Duration::from_milliseconds(1000));

    auto sink = MUST(Media::DisplayingVideoSink::try_create(clock->time_reader()));
    auto producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(producer));
    sink->set_ticking(true);
    auto seeks_before_resuming = producer->seek_count();

    producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(1000), AK::Duration::from_milliseconds(40)));
    producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(1040), AK::Duration::from_milliseconds(40)));
    EXPECT(sink->update(MonotonicTime::now()).new_frame_available);
    EXPECT_EQ(sink->take_frame_counts().presented, 1u);

    // The displayed frame still covers the clock, so there is nothing to skip.
    sink->set_ticking(false);
    sink->set_ticking(true);
    EXPECT_EQ(producer->seek_count(), seeks_before_resuming);

    sink->set_ticking(false);
    clock->seek(AK::Duration::from_milliseconds(1200));
    sink->set_ticking(true);
    EXPECT_EQ(producer->seek_count(), seeks_before_resuming + 1);

    producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(1200), AK::Duration::from_milliseconds(40)));
    EXPECT(sink->update(MonotonicTime::now()).new_frame_available);
    EXPECT_EQ(sink->current_frame()->timestamp(), AK::Duration::from_milliseconds(1200));
    auto frame_counts = sink->take_frame_counts();
    EXPECT_EQ(frame_counts.presented, 1u);
    EXPECT_EQ(frame_counts.dropped, 0u);
}

// A sink that is not ticking reports its input's suspension at once, while the status of its last update is still waiting
// to be dispatched. That status is older than the suspension, so it must not be dispatched after it.
TEST_CASE(a_suspension_is_not_followed_by_the_status_it_replaced)
{
    auto& loop = never_destroyed_event_loop();

    auto clock = MUST(Media::MonotonicMediaClock::try_create());
    auto sink = MUST(Media::DisplayingVideoSink::try_create(clock->time_reader()));
    Vector<Media::PipelineStatus> dispatched_statuses;
    sink->set_state_change_handler([&dispatched_statuses](Media::PipelineStatus status, Media::PipelineCheckpoint) {
        dispatched_statuses.append(status);
    });
    auto producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(producer));
    sink->set_ticking(true);
    sink->set_ticking(false);

    producer->append_output(nullptr, Media::PipelineStatus::Blocked);
    (void)sink->update(MonotonicTime::now());

    producer->consume();
    producer->append_output(nullptr, Media::PipelineStatus::Suspended);
    producer->wake();
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);

    EXPECT(!dispatched_statuses.is_empty());
    if (!dispatched_statuses.is_empty())
        EXPECT_EQ(dispatched_statuses.last(), Media::PipelineStatus::Suspended);
}

// A sink reports its status in a deferred task, so a wake can arrive before that report is dispatched. The sink is
// already presenting a frame by then, and must not take further frames while it is not ticking.
TEST_CASE(wakes_before_a_status_is_dispatched_leave_frames_held_behind_the_clock)
{
    auto& loop = never_destroyed_event_loop();

    auto pool = MUST(Media::VideoFramePool::create());
    auto clock = MUST(Media::MonotonicMediaClock::try_create());
    clock->seek(AK::Duration::from_milliseconds(1000));

    auto sink = MUST(Media::DisplayingVideoSink::try_create(clock->time_reader()));
    auto producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(producer));
    sink->set_ticking(true);

    producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(1000), AK::Duration::from_milliseconds(40)));
    EXPECT(sink->update(MonotonicTime::now()).new_frame_available);
    EXPECT_EQ(sink->take_frame_counts().presented, 1u);

    sink->set_ticking(false);
    clock->seek(AK::Duration::from_milliseconds(1200));
    for (auto timestamp : { 1040, 1080, 1120, 1160 })
        producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(timestamp), AK::Duration::from_milliseconds(40)));
    producer->wake();
    EXPECT_EQ(sink->current_frame()->timestamp(), AK::Duration::from_milliseconds(1000));
    EXPECT(sink->take_frame_counts().is_zero());
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);
}

TEST_CASE(wakes_while_not_ticking_leave_frames_held_behind_the_clock)
{
    auto& loop = never_destroyed_event_loop();

    auto pool = MUST(Media::VideoFramePool::create());
    auto clock = MUST(Media::MonotonicMediaClock::try_create());
    clock->seek(AK::Duration::from_milliseconds(1000));

    auto sink = MUST(Media::DisplayingVideoSink::try_create(clock->time_reader()));
    auto producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(producer));
    sink->set_ticking(true);

    producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(1000), AK::Duration::from_milliseconds(40)));
    EXPECT(sink->update(MonotonicTime::now()).new_frame_available);
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);
    EXPECT_EQ(sink->take_frame_counts().presented, 1u);

    sink->set_ticking(false);
    clock->seek(AK::Duration::from_milliseconds(1200));
    for (auto timestamp : { 1040, 1080, 1120, 1160 })
        producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(timestamp), AK::Duration::from_milliseconds(40)));
    producer->wake();
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);
    EXPECT_EQ(sink->current_frame()->timestamp(), AK::Duration::from_milliseconds(1000));
    EXPECT(sink->take_frame_counts().is_zero());

    auto seeks_before_resuming = producer->seek_count();
    sink->set_ticking(true);
    EXPECT_EQ(producer->seek_count(), seeks_before_resuming + 1);
}

TEST_CASE(seek_while_not_ticking_resolves_once_a_frame_covers_the_target)
{
    auto& loop = never_destroyed_event_loop();

    auto pool = MUST(Media::VideoFramePool::create());
    auto clock = MUST(Media::MonotonicMediaClock::try_create());
    clock->seek(AK::Duration::from_milliseconds(1000));

    auto sink = MUST(Media::DisplayingVideoSink::try_create(clock->time_reader()));
    Vector<Media::PipelineStatus> dispatched_statuses;
    sink->set_state_change_handler([&dispatched_statuses](Media::PipelineStatus status, Media::PipelineCheckpoint) {
        dispatched_statuses.append(status);
    });
    auto producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(producer));
    sink->set_ticking(true);

    producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(1000), AK::Duration::from_milliseconds(40)));
    EXPECT(sink->update(MonotonicTime::now()).new_frame_available);
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);

    sink->set_ticking(false);
    clock->seek(AK::Duration::from_milliseconds(1200));
    dispatched_statuses.clear();
    sink->seek(AK::Duration::from_milliseconds(1200));

    // The first frame back falls short of the target, so the seek stays pending.
    producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(1120), AK::Duration::from_milliseconds(40)));
    producer->wake();
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);
    EXPECT(dispatched_statuses.is_empty());

    producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(1160), AK::Duration::from_milliseconds(80)));
    producer->wake();
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);
    EXPECT_EQ(sink->current_frame()->timestamp(), AK::Duration::from_milliseconds(1160));
    EXPECT_EQ(dispatched_statuses, (Vector { Media::PipelineStatus::HaveData }));
}

TEST_CASE(frames_passed_catching_up_after_resuming_from_suspension_are_not_counted)
{
    auto& loop = never_destroyed_event_loop();

    auto pool = MUST(Media::VideoFramePool::create());
    auto clock = MUST(Media::MonotonicMediaClock::try_create());
    clock->seek(AK::Duration::from_milliseconds(1000));

    auto sink = MUST(Media::DisplayingVideoSink::try_create(clock->time_reader()));
    auto producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(producer));
    sink->set_ticking(true);

    producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(1000), AK::Duration::from_milliseconds(40)));
    EXPECT(sink->update(MonotonicTime::now()).new_frame_available);
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);
    EXPECT_EQ(sink->take_frame_counts().presented, 1u);

    producer->append_output(nullptr, Media::PipelineStatus::Suspended);
    producer->wake();

    // A running clock makes the update resume the input with a seek.
    clock->seek(AK::Duration::from_milliseconds(2000));
    clock->resume();
    auto seeks_before_resuming = producer->seek_count();
    sink->update(MonotonicTime::now());
    EXPECT_EQ(producer->seek_count(), seeks_before_resuming + 1);
    producer->consume();

    // The clock passes the frame at the target before it arrives, and the following frames trail behind it.
    clock->seek(AK::Duration::from_milliseconds(2100));
    producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(2000), AK::Duration::from_milliseconds(40)));
    EXPECT(sink->update(MonotonicTime::now()).new_frame_available);
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);

    clock->seek(AK::Duration::from_milliseconds(2200));
    for (auto timestamp : { 2040, 2080 })
        producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(timestamp), AK::Duration::from_milliseconds(40)));
    sink->update(MonotonicTime::now());
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);

    producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(2200), AK::Duration::from_milliseconds(40)));
    EXPECT(sink->update(MonotonicTime::now()).new_frame_available);
    EXPECT_EQ(sink->current_frame()->timestamp(), AK::Duration::from_milliseconds(2200));
    EXPECT_EQ(sink->take_frame_counts().dropped, 0u);
}

TEST_CASE(frames_replaced_within_an_update_are_presented_when_the_last_one_is_on_time)
{
    never_destroyed_event_loop();

    auto pool = MUST(Media::VideoFramePool::create());
    auto clock = MUST(Media::MonotonicMediaClock::try_create());
    clock->seek(AK::Duration::from_milliseconds(1000));

    auto sink = MUST(Media::DisplayingVideoSink::try_create(clock->time_reader()));
    auto producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(producer));
    sink->set_ticking(true);

    producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(1000), AK::Duration::from_milliseconds(40)));
    EXPECT(sink->update(MonotonicTime::now()).new_frame_available);
    EXPECT_EQ(sink->take_frame_counts().presented, 1u);

    // Both frames are due and neither is late, so the update passes over the first.
    clock->seek(AK::Duration::from_milliseconds(1090));
    for (auto timestamp : { 1040, 1080 })
        producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(timestamp), AK::Duration::from_milliseconds(40)));
    EXPECT(sink->update(MonotonicTime::now()).new_frame_available);
    EXPECT_EQ(sink->current_frame()->timestamp(), AK::Duration::from_milliseconds(1080));
    auto frame_counts = sink->take_frame_counts();
    EXPECT_EQ(frame_counts.presented, 2u);
    EXPECT_EQ(frame_counts.dropped, 0u);
}

TEST_CASE(frames_passed_for_a_late_frame_ending_the_stream_are_counted_as_presented)
{
    never_destroyed_event_loop();

    auto pool = MUST(Media::VideoFramePool::create());
    auto clock = MUST(Media::MonotonicMediaClock::try_create());
    clock->seek(AK::Duration::from_milliseconds(1000));

    auto sink = MUST(Media::DisplayingVideoSink::try_create(clock->time_reader()));
    auto producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(producer));
    sink->set_ticking(true);

    producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(1000), AK::Duration::from_milliseconds(40)));
    EXPECT(sink->update(MonotonicTime::now()).new_frame_available);
    EXPECT_EQ(sink->take_frame_counts().presented, 1u);

    // A long frame that is still on time is replaced by a short one that is already late, but is presented because
    // the stream ends after it.
    clock->seek(AK::Duration::from_milliseconds(1150));
    producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(1040), AK::Duration::from_milliseconds(100)));
    producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(1100), AK::Duration::from_milliseconds(10)));
    producer->append_output(nullptr, Media::PipelineStatus::EndOfStream);
    EXPECT(sink->update(MonotonicTime::now()).new_frame_available);
    EXPECT_EQ(sink->current_frame()->timestamp(), AK::Duration::from_milliseconds(1100));
    auto frame_counts = sink->take_frame_counts();
    EXPECT_EQ(frame_counts.presented, 2u);
    EXPECT_EQ(frame_counts.dropped, 0u);
}

TEST_CASE(frames_out_of_order_with_a_passed_frame_are_not_counted)
{
    never_destroyed_event_loop();

    auto pool = MUST(Media::VideoFramePool::create());
    auto clock = MUST(Media::MonotonicMediaClock::try_create());
    clock->seek(AK::Duration::from_milliseconds(1000));

    auto sink = MUST(Media::DisplayingVideoSink::try_create(clock->time_reader()));
    auto producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(producer));
    sink->set_ticking(true);

    producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(1000), AK::Duration::from_milliseconds(40)));
    EXPECT(sink->update(MonotonicTime::now()).new_frame_available);
    EXPECT_EQ(sink->take_frame_counts().presented, 1u);

    // The frame at 1020 follows the current frame, but precedes the late frame skipped before it.
    clock->seek(AK::Duration::from_milliseconds(1200));
    for (auto timestamp : { 1040, 1020, 1180 })
        producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(timestamp), AK::Duration::from_milliseconds(40)));
    EXPECT(sink->update(MonotonicTime::now()).new_frame_available);
    EXPECT_EQ(sink->current_frame()->timestamp(), AK::Duration::from_milliseconds(1180));
    auto frame_counts = sink->take_frame_counts();
    EXPECT_EQ(frame_counts.presented, 2u);
    EXPECT_EQ(frame_counts.dropped, 0u);
}

// The input reaching its end leaves the last frame on screen until its interval ends, and only an update after that
// can report the end of the stream.
TEST_CASE(updates_are_required_until_the_last_frame_finishes_presenting)
{
    never_destroyed_event_loop();

    auto pool = MUST(Media::VideoFramePool::create());
    auto clock = MUST(Media::MonotonicMediaClock::try_create());
    clock->seek(AK::Duration::from_milliseconds(1000));

    auto sink = MUST(Media::DisplayingVideoSink::try_create(clock->time_reader()));
    auto producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(producer));
    sink->set_ticking(true);

    sink->seek(AK::Duration::from_milliseconds(1000));
    producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(1000), AK::Duration::from_milliseconds(100)));
    producer->append_output(nullptr, Media::PipelineStatus::EndOfStream);
    EXPECT(sink->update(MonotonicTime::now()).new_frame_available);

    clock->resume();
    EXPECT(sink->update(MonotonicTime::now()).may_require_updates);

    clock->seek(AK::Duration::from_milliseconds(1200));
    EXPECT(!sink->update(MonotonicTime::now()).may_require_updates);
}

// Until the sink knows whether it ticks, starting its input either way could be wrong, so it holds the input and any
// seeks back and reports that it is waiting, which keeps the clock from starting.
TEST_CASE(undecided_sink_leaves_its_input_unstarted)
{
    auto& loop = never_destroyed_event_loop();

    auto clock = MUST(Media::MonotonicMediaClock::try_create());
    auto sink = MUST(Media::DisplayingVideoSink::try_create(clock->time_reader()));
    Vector<Media::PipelineStatus> dispatched_statuses;
    sink->set_state_change_handler([&](Media::PipelineStatus status, Media::PipelineCheckpoint) { dispatched_statuses.append(status); });
    auto producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(producer));

    clock->seek(AK::Duration::from_milliseconds(500));
    sink->seek(AK::Duration::from_milliseconds(500));
    (void)sink->update(MonotonicTime::now());
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);
    EXPECT(!sink->is_ticking());
    EXPECT_EQ(producer->start_count(), 0u);
    EXPECT_EQ(producer->suspend_count(), 0u);
    EXPECT_EQ(producer->seek_count(), 0u);
    EXPECT(dispatched_statuses.is_empty());

    sink->set_ticking(true);
    EXPECT_EQ(producer->start_count(), 1u);
    EXPECT_EQ(producer->suspend_count(), 0u);
    EXPECT_EQ(producer->seek_count(), 1u);
}

TEST_CASE(sink_first_decided_not_to_tick_suspends_its_input)
{
    auto& loop = never_destroyed_event_loop();

    auto clock = MUST(Media::MonotonicMediaClock::try_create());
    auto sink = MUST(Media::DisplayingVideoSink::try_create(clock->time_reader()));
    Vector<Media::PipelineStatus> dispatched_statuses;
    sink->set_state_change_handler([&](Media::PipelineStatus status, Media::PipelineCheckpoint) { dispatched_statuses.append(status); });
    auto producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(producer));
    sink->seek(AK::Duration::zero());

    sink->set_ticking(false);
    EXPECT_EQ(producer->start_count(), 0u);
    EXPECT_EQ(producer->suspend_count(), 1u);
    EXPECT_EQ(producer->seek_count(), 0u);

    producer->append_output(nullptr, Media::PipelineStatus::Suspended);
    producer->wake();
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);
    EXPECT_EQ(dispatched_statuses, Vector { Media::PipelineStatus::Suspended });

    // Playing on while unticked leaves the input suspended.
    clock->resume();
    sink->notify_clock_resumed();
    EXPECT_EQ(producer->seek_count(), 0u);

    // Ticking resumes the input at the current time.
    sink->set_ticking(true);
    EXPECT_EQ(producer->seek_count(), 1u);
}

// A sink that is connected after its ticking was decided starts its input right away.
TEST_CASE(sink_decided_before_connecting_starts_its_input_on_connect)
{
    never_destroyed_event_loop();

    auto clock = MUST(Media::MonotonicMediaClock::try_create());
    auto ticking_sink = MUST(Media::DisplayingVideoSink::try_create(clock->time_reader()));
    ticking_sink->set_ticking(true);
    auto ticking_producer = ScriptedVideoProducer::create();
    MUST(ticking_sink->connect_input(ticking_producer));
    EXPECT_EQ(ticking_producer->start_count(), 1u);
    EXPECT_EQ(ticking_producer->seek_count(), 1u);

    auto unticked_sink = MUST(Media::DisplayingVideoSink::try_create(clock->time_reader()));
    unticked_sink->set_ticking(false);
    auto unticked_producer = ScriptedVideoProducer::create();
    MUST(unticked_sink->connect_input(unticked_producer));
    EXPECT_EQ(unticked_producer->suspend_count(), 1u);
    EXPECT_EQ(unticked_producer->seek_count(), 0u);
}

// Seeking a sink that isn't ticking would otherwise wake its suspended input only to decode frames that nothing shows.
TEST_CASE(unticked_sink_resolves_a_seek_without_waking_its_suspended_input)
{
    auto& loop = never_destroyed_event_loop();

    auto pool = MUST(Media::VideoFramePool::create());
    auto clock = MUST(Media::MonotonicMediaClock::try_create());
    clock->seek(AK::Duration::from_milliseconds(1000));
    auto sink = MUST(Media::DisplayingVideoSink::try_create(clock->time_reader()));
    Vector<Media::PipelineStatus> dispatched_statuses;
    sink->set_state_change_handler([&](Media::PipelineStatus status, Media::PipelineCheckpoint) { dispatched_statuses.append(status); });
    auto producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(producer));
    sink->set_ticking(true);

    producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(1000), AK::Duration::from_milliseconds(40)));
    EXPECT(sink->update(MonotonicTime::now()).new_frame_available);
    producer->append_output(nullptr, Media::PipelineStatus::Suspended);
    sink->set_ticking(false);
    producer->wake();
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);
    auto seeks_before = producer->seek_count();

    dispatched_statuses.clear();
    clock->seek(AK::Duration::zero());
    sink->seek(AK::Duration::zero());
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);
    EXPECT_EQ(producer->seek_count(), seeks_before);
    EXPECT_EQ(dispatched_statuses, Vector { Media::PipelineStatus::Suspended });
    // The frame from before the seek stays until the sink catches up.
    EXPECT_EQ(sink->current_frame()->timestamp(), AK::Duration::from_milliseconds(1000));

    sink->set_ticking(true);
    EXPECT_EQ(producer->seek_count(), seeks_before + 1);
    EXPECT_EQ(producer->last_seek_timestamp(), AK::Duration::zero());
}

// The frame a sink keeps may show data that a seek invalidates, so such a seek reaches the input even when it isn't
// ticking.
TEST_CASE(unticked_sink_passes_on_a_seek_that_invalidates_held_data)
{
    auto& loop = never_destroyed_event_loop();

    auto pool = MUST(Media::VideoFramePool::create());
    auto clock = MUST(Media::MonotonicMediaClock::try_create());
    auto sink = MUST(Media::DisplayingVideoSink::try_create(clock->time_reader()));
    auto producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(producer));
    sink->set_ticking(true);
    producer->append_frame(create_test_frame(*pool, AK::Duration::zero(), AK::Duration::from_milliseconds(40)));
    (void)sink->update(MonotonicTime::now());
    producer->append_output(nullptr, Media::PipelineStatus::Suspended);
    sink->set_ticking(false);
    producer->wake();
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);

    auto seeks_before = producer->seek_count();
    sink->seek(AK::Duration::zero(), Media::InvalidateHeldData::Yes);
    EXPECT_EQ(producer->seek_count(), seeks_before + 1);
}

TEST_CASE(frame_is_up_to_date_once_a_ticking_sink_has_caught_up)
{
    never_destroyed_event_loop();

    auto pool = MUST(Media::VideoFramePool::create());
    auto clock = MUST(Media::MonotonicMediaClock::try_create());
    clock->seek(AK::Duration::from_milliseconds(1000));
    auto sink = MUST(Media::DisplayingVideoSink::try_create(clock->time_reader()));
    auto producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(producer));
    EXPECT(!sink->frame_is_up_to_date());

    // A sink that has just begun ticking has yet to bring its frame to the clock, even once it has updated.
    sink->set_ticking(true);
    EXPECT(!sink->frame_is_up_to_date());
    (void)sink->update(MonotonicTime::now());
    EXPECT(!sink->frame_is_up_to_date());
    producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(1000), AK::Duration::from_milliseconds(40)));
    (void)sink->update(MonotonicTime::now());
    EXPECT(sink->frame_is_up_to_date());

    // A seek from upstream leaves the frame from before it, which is up to date until the seek resolves.
    sink->seek(AK::Duration::from_milliseconds(3000));
    EXPECT(sink->frame_is_up_to_date());
    producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(3000), AK::Duration::from_milliseconds(40)));
    clock->seek(AK::Duration::from_milliseconds(3000));
    (void)sink->update(MonotonicTime::now());
    EXPECT(sink->frame_is_up_to_date());

    sink->set_ticking(false);
    EXPECT(!sink->frame_is_up_to_date());

    // Catching up to a clock that moved while the sink wasn't ticking takes a seek of the sink's own.
    clock->seek(AK::Duration::from_milliseconds(5000));
    sink->set_ticking(true);
    (void)sink->update(MonotonicTime::now());
    EXPECT(!sink->frame_is_up_to_date());
    producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(5000), AK::Duration::from_milliseconds(40)));
    (void)sink->update(MonotonicTime::now());
    EXPECT(sink->frame_is_up_to_date());
    EXPECT_EQ(sink->current_frame()->timestamp(), AK::Duration::from_milliseconds(5000));

    // A clock that stays within the frame needs no catching up.
    sink->set_ticking(false);
    sink->set_ticking(true);
    (void)sink->update(MonotonicTime::now());
    EXPECT(sink->frame_is_up_to_date());
}

// A screenshot catches a sink up to its clock without ticking it.
TEST_CASE(unticked_sink_catches_up_to_its_clock_on_request)
{
    auto& loop = never_destroyed_event_loop();

    auto pool = MUST(Media::VideoFramePool::create());
    auto clock = MUST(Media::MonotonicMediaClock::try_create());
    auto sink = MUST(Media::DisplayingVideoSink::try_create(clock->time_reader()));
    auto producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(producer));
    sink->set_ticking(false);
    producer->append_output(nullptr, Media::PipelineStatus::Suspended);
    producer->wake();
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);

    // Paused at a time the sink has no frame for, nothing but a request makes it seek.
    clock->seek(AK::Duration::from_milliseconds(2000));
    (void)sink->update(MonotonicTime::now());
    EXPECT_EQ(producer->seek_count(), 0u);

    sink->catch_up_to_clock();
    EXPECT_EQ(producer->seek_count(), 1u);
    EXPECT(sink->is_catching_up());

    producer->consume();
    producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(2000), AK::Duration::from_milliseconds(40)));
    producer->wake();
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);
    EXPECT(!sink->is_catching_up());
    EXPECT_EQ(sink->current_frame()->timestamp(), AK::Duration::from_milliseconds(2000));
    EXPECT(!sink->frame_is_up_to_date());

    // A frame that already shows the clock's time needs no seek.
    sink->catch_up_to_clock();
    EXPECT_EQ(producer->seek_count(), 1u);
    EXPECT(!sink->is_catching_up());
}

TEST_CASE(sink_reports_changes_to_its_freshness)
{
    auto& loop = never_destroyed_event_loop();

    auto pool = MUST(Media::VideoFramePool::create());
    auto clock = MUST(Media::MonotonicMediaClock::try_create());
    auto sink = MUST(Media::DisplayingVideoSink::try_create(clock->time_reader()));
    size_t changes = 0;
    sink->set_on_freshness_changed([&] { changes++; });
    auto producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(producer));

    // An undecided sink and an unticked one are equally behind the clock.
    sink->set_ticking(false);
    EXPECT_EQ(changes, 0u);

    // Ticking starts a catch-up, and the frame is up to date once that is done.
    clock->seek(AK::Duration::from_milliseconds(1000));
    sink->set_ticking(true);
    EXPECT_EQ(changes, 1u);
    EXPECT(sink->is_catching_up());
    producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(1000), AK::Duration::from_milliseconds(40)));
    producer->wake();
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);
    EXPECT(sink->frame_is_up_to_date());
    EXPECT_EQ(changes, 2u);

    sink->set_ticking(true);
    EXPECT_EQ(changes, 2u);
    sink->set_ticking(false);
    EXPECT_EQ(changes, 3u);
}

// A blocked catch-up isn't counted as catching up, so an input that suspends during it changes the sink's freshness.
TEST_CASE(sink_reports_its_freshness_when_its_input_suspends_during_a_blocked_catch_up)
{
    auto& loop = never_destroyed_event_loop();

    auto clock = MUST(Media::MonotonicMediaClock::try_create());
    auto sink = MUST(Media::DisplayingVideoSink::try_create(clock->time_reader()));
    size_t changes = 0;
    sink->set_on_freshness_changed([&] { changes++; });
    auto producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(producer));
    sink->set_ticking(false);
    producer->append_output(nullptr, Media::PipelineStatus::Suspended);
    producer->wake();
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);

    clock->seek(AK::Duration::from_milliseconds(2000));
    sink->catch_up_to_clock();
    producer->consume();
    producer->append_output(nullptr, Media::PipelineStatus::Blocked);
    producer->wake();
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);
    EXPECT(!sink->is_catching_up());

    auto changes_before_suspending = changes;
    producer->consume();
    producer->append_output(nullptr, Media::PipelineStatus::Suspended);
    producer->wake();
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);
    EXPECT(sink->is_catching_up());
    EXPECT_EQ(changes, changes_before_suspending + 1);
}

TEST_CASE(sink_reconnected_to_a_new_input_takes_its_frames)
{
    auto& loop = never_destroyed_event_loop();

    auto pool = MUST(Media::VideoFramePool::create());
    auto clock = MUST(Media::MonotonicMediaClock::try_create());
    clock->seek(AK::Duration::from_milliseconds(1000));
    auto sink = MUST(Media::DisplayingVideoSink::try_create(clock->time_reader()));
    auto first_producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(first_producer));
    sink->set_ticking(true);

    // The frame after the current one waits in the sink until the clock reaches it.
    first_producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(1000), AK::Duration::from_milliseconds(40)));
    first_producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(1040), AK::Duration::from_milliseconds(40)));
    (void)sink->update(MonotonicTime::now());
    EXPECT_EQ(sink->current_frame()->timestamp(), AK::Duration::from_milliseconds(1000));
    EXPECT(sink->frame_is_up_to_date());
    sink->disconnect_input(first_producer);

    // The new input starts with a catch-up, which the sink reports.
    size_t changes = 0;
    sink->set_on_freshness_changed([&] { changes++; });
    auto second_producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(second_producer));
    EXPECT(!sink->frame_is_up_to_date());
    EXPECT_EQ(changes, 1u);
    auto frame = create_test_frame(*pool, AK::Duration::from_milliseconds(1000), AK::Duration::from_milliseconds(40));
    second_producer->append_frame(frame);
    (void)sink->update(MonotonicTime::now());
    EXPECT(!sink->is_catching_up());
    EXPECT_EQ(sink->current_frame().ptr(), frame.ptr());
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);
}

// A catch-up that the previous input left blocked says nothing about the new input's catch-up.
TEST_CASE(sink_reconnected_after_a_blocked_catch_up_catches_up_its_new_input)
{
    auto& loop = never_destroyed_event_loop();

    auto pool = MUST(Media::VideoFramePool::create());
    auto clock = MUST(Media::MonotonicMediaClock::try_create());
    clock->seek(AK::Duration::from_milliseconds(1000));
    auto sink = MUST(Media::DisplayingVideoSink::try_create(clock->time_reader()));
    auto first_producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(first_producer));
    sink->set_ticking(true);
    first_producer->append_output(nullptr, Media::PipelineStatus::Blocked);
    (void)sink->update(MonotonicTime::now());
    EXPECT(!sink->is_catching_up());
    sink->disconnect_input(first_producer);

    auto second_producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(second_producer));
    EXPECT(sink->is_catching_up());
    EXPECT(!sink->frame_is_up_to_date());

    second_producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(1000), AK::Duration::from_milliseconds(40)));
    (void)sink->update(MonotonicTime::now());
    EXPECT(!sink->is_catching_up());
    EXPECT(sink->frame_is_up_to_date());
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);
}

// Data that has yet to arrive holds a catch-up up indefinitely, so the frame from before it counts as up to date.
TEST_CASE(catch_up_that_waits_for_data_leaves_the_frame_up_to_date)
{
    auto& loop = never_destroyed_event_loop();

    auto pool = MUST(Media::VideoFramePool::create());
    auto clock = MUST(Media::MonotonicMediaClock::try_create());
    auto sink = MUST(Media::DisplayingVideoSink::try_create(clock->time_reader()));
    auto producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(producer));
    sink->set_ticking(true);
    producer->append_frame(create_test_frame(*pool, AK::Duration::zero(), AK::Duration::from_milliseconds(40)));
    (void)sink->update(MonotonicTime::now());
    EXPECT(sink->frame_is_up_to_date());

    sink->set_ticking(false);
    clock->seek(AK::Duration::from_milliseconds(3000));
    sink->set_ticking(true);
    EXPECT(sink->is_catching_up());
    EXPECT(!sink->frame_is_up_to_date());

    producer->append_output(nullptr, Media::PipelineStatus::Blocked);
    producer->wake();
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);
    EXPECT(!sink->is_catching_up());
    EXPECT(sink->frame_is_up_to_date());
    EXPECT_EQ(sink->current_frame()->timestamp(), AK::Duration::zero());
}

// A sink that stops ticking dispatches its input's statuses directly, which can overtake a status that an earlier update
// left to be dispatched later. The later one must not report the earlier checkpoint after the newer one.
TEST_CASE(deferred_status_does_not_report_an_older_checkpoint)
{
    auto& loop = never_destroyed_event_loop();

    auto clock = MUST(Media::MonotonicMediaClock::try_create());
    auto sink = MUST(Media::DisplayingVideoSink::try_create(clock->time_reader()));
    Vector<Media::PipelineCheckpoint> dispatched_checkpoints;
    sink->set_state_change_handler([&](Media::PipelineStatus, Media::PipelineCheckpoint checkpoint) { dispatched_checkpoints.append(checkpoint); });
    auto producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(producer));
    sink->set_ticking(true);
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);
    dispatched_checkpoints.clear();

    producer->append_output(nullptr, Media::PipelineStatus::Suspended, 1);
    (void)sink->update(MonotonicTime::now());

    sink->set_ticking(false);
    producer->consume();
    producer->append_output(nullptr, Media::PipelineStatus::Suspended, 2);
    producer->wake();
    loop.pump(Core::EventLoop::WaitMode::PollForEvents);
    EXPECT_EQ(dispatched_checkpoints, Vector<Media::PipelineCheckpoint> { 2 });
}

namespace {

// Numbers that look random and are the same every time.
struct Noise {
    u32 state { 1 };

    // A duration from `least` to `most`, in microseconds.
    AK::Duration between(i64 least, i64 most)
    {
        state = state * 1664525u + 1013904223u;
        auto span = static_cast<u64>(most - least + 1);
        return AK::Duration::from_microseconds(least + static_cast<i64>((static_cast<u64>(state >> 8) * span) >> 24));
    }
};

// A video played on a display by a clock that the test moves. The display's ticks update the sink, and the test looks
// at which frame is on show after each.
//
// The times of the frames are whole milliseconds, as a WebM file has them: 0, 17, 33, 50 for 60 frames a second.
struct VideoOnADisplay {
    VideoOnADisplay(i64 frame_length_ns, i64 tick_interval_ns, Media::VideoFrameSelection selection, AK::Duration time_of_video_at_first_tick = {})
        : frame_length_ns(frame_length_ns)
        , tick_interval_ns(tick_interval_ns)
        , time_of_video_at_first_tick(time_of_video_at_first_tick)
        , pool(MUST(Media::VideoFramePool::create()))
        , clock(MUST(Media::MediaTimeWriter::create()))
        , sink(MUST(Media::DisplayingVideoSink::try_create(MUST(Media::MediaTimeReader::create(clock.buffer())))))
        , producer(ScriptedVideoProducer::create())
    {
        sink->set_frame_selection(selection);
        MUST(sink->connect_input(producer));
        set_clock_error({});
        sink->set_ticking(true);
    }

    AK::Duration timestamp_of(i64 frame) const
    {
        return AK::Duration::from_milliseconds((frame * frame_length_ns + 500'000) / 1'000'000);
    }

    // The decoder is some frames ahead of the sink.
    void keep_frames_ready()
    {
        while (producer->output_count() < frames_kept_ready) {
            auto timestamp = timestamp_of(frames_made);
            producer->append_frame(create_test_frame(*pool, timestamp, timestamp_of(frames_made + 1) - timestamp));
            ++frames_made;
        }
    }

    // The clock goes as the wall clock does, and is this far ahead of where it should be.
    void set_clock_error(AK::Duration error)
    {
        clock.publish_monotonic_anchor(first_tick_at, time_of_video_at_first_tick + error, 1.0f, Media::MediaTimeProgression::Advancing);
    }

    MonotonicTime time_of_tick(i64 number) const
    {
        return first_tick_at + AK::Duration::from_nanoseconds(number * tick_interval_ns);
    }

    // Updates the sink for the tick with this number, `late` after the tick's time. Answers the frame on show after it.
    i64 tick(i64 number, AK::Duration late = {}, AK::Duration clock_error = {})
    {
        keep_frames_ready();
        set_clock_error(clock_error);
        auto frame_time = time_of_tick(number);
        (void)sink->update(frame_time + late, Media::DisplayingVideoSinkTick { .frame_time = frame_time, .frame_interval = AK::Duration::from_nanoseconds(tick_interval_ns) });
        return frame_on_show();
    }

    // Updates the sink as anything but a tick of its display does. Answers the frame on show after it.
    i64 update_at(MonotonicTime now)
    {
        (void)sink->update(now);
        return frame_on_show();
    }

    i64 frame_on_show() const
    {
        auto frame = sink->current_frame();
        if (frame == nullptr)
            return -1;
        return (frame->timestamp().to_nanoseconds() + frame_length_ns / 2) / frame_length_ns;
    }

    // The frames on show after each of `count` ticks from `first`, each a little late and by a clock that is a little
    // off, as they are.
    Vector<i64> frames_at_ticks(i64 first, i64 count, i64 latest_tick_us, i64 clock_error_us, Noise& noise)
    {
        Vector<i64> frames;
        for (i64 number = first; number < first + count; ++number)
            frames.append(tick(number, noise.between(0, latest_tick_us), noise.between(-clock_error_us, clock_error_us)));
        return frames;
    }

    i64 frame_length_ns;
    i64 tick_interval_ns;
    AK::Duration time_of_video_at_first_tick;
    size_t frames_kept_ready { 3 };
    i64 frames_made { 0 };
    MonotonicTime first_tick_at { MonotonicTime::now() };
    NonnullRefPtr<Media::VideoFramePool> pool;
    Media::MediaTimeWriter clock;
    NonnullRefPtr<Media::DisplayingVideoSink> sink;
    NonnullRefPtr<ScriptedVideoProducer> producer;
};

// How often the frame on show went on by none, by one and by more from one tick to the next.
struct Steps {
    size_t none { 0 };
    size_t one { 0 };
    size_t more { 0 };

    static Steps of(Vector<i64> const& frames)
    {
        Steps steps;
        for (size_t i = 1; i < frames.size(); ++i) {
            auto step = frames[i] - frames[i - 1];
            if (step == 0)
                ++steps.none;
            else if (step == 1)
                ++steps.one;
            else
                ++steps.more;
        }
        return steps;
    }
};

// For how many ticks each frame was on show, without the first and the last frame, which the ticks looked at cut off.
Vector<size_t> ticks_on_show(Vector<i64> const& frames)
{
    Vector<size_t> runs;
    size_t run = 0;
    for (size_t i = 0; i < frames.size(); ++i) {
        ++run;
        if (i + 1 == frames.size() || frames[i + 1] != frames[i]) {
            runs.append(run);
            run = 0;
        }
    }
    if (runs.size() <= 2)
        return {};
    runs.remove(runs.size() - 1);
    runs.remove(0);
    return runs;
}

constexpr i64 ns_at_60 = 16'666'667;
constexpr i64 ns_at_30 = 33'333'333;
constexpr i64 ns_at_59_94 = 16'683'350;
constexpr i64 ns_at_180 = 5'555'556;
constexpr i64 ns_at_200 = 5'000'000;

constexpr auto for_the_screen = Media::VideoFrameSelection::ForTheScreen;
constexpr auto at_update = Media::VideoFrameSelection::AtUpdate;

// Where the times of the frames fall against the ticks: on them, a hair to either side, and anywhere between.
constexpr Array<i64, 10> offsets_us = { 0, 200, -200, 900, -900, 4000, 8333, 12500, 16000, 16500 };

}

TEST_CASE(a_video_at_the_rate_of_the_display_shows_each_frame_for_one_tick)
{
    never_destroyed_event_loop();

    for (auto offset_us : offsets_us) {
        VideoOnADisplay video { ns_at_60, ns_at_60, for_the_screen, AK::Duration::from_microseconds(offset_us) };
        Noise noise;
        // The first ticks find the frame that the sink begins with.
        (void)video.frames_at_ticks(0, 20, 3000, 1000, noise);
        // Ticks up to 3 ms late, by a clock that jumps up to 1 ms either way, as that of a sound device does.
        auto steps = Steps::of(video.frames_at_ticks(20, 1200, 3000, 1000, noise));
        EXPECT_EQ(steps.none, 0u);
        EXPECT_EQ(steps.more, 0u);
        EXPECT_EQ(steps.one, 1199u);
    }
}

TEST_CASE(a_video_whose_frames_are_chosen_at_each_update_shows_some_twice_and_leaves_some_out)
{
    never_destroyed_event_loop();

    // The times of the frames fall a millisecond and a half after the ticks, which is when the sink is updated for
    // them, up to 3 ms late. This is what keeping in step with the ticks is there against.
    VideoOnADisplay video { ns_at_60, ns_at_60, at_update, AK::Duration::from_microseconds(-1500) };
    Noise noise;
    (void)video.frames_at_ticks(0, 20, 3000, 1000, noise);
    auto steps = Steps::of(video.frames_at_ticks(20, 1200, 3000, 1000, noise));
    EXPECT(steps.none > 100);
    EXPECT(steps.more > 100);

    // The same video and the same ticks, with its frames chosen for the screen.
    VideoOnADisplay paced_video { ns_at_60, ns_at_60, for_the_screen, AK::Duration::from_microseconds(-1500) };
    Noise same_noise;
    (void)paced_video.frames_at_ticks(0, 20, 3000, 1000, same_noise);
    auto paced_steps = Steps::of(paced_video.frames_at_ticks(20, 1200, 3000, 1000, same_noise));
    EXPECT_EQ(paced_steps.none, 0u);
    EXPECT_EQ(paced_steps.more, 0u);
}

TEST_CASE(a_video_at_half_the_rate_of_the_display_shows_each_frame_for_two_ticks)
{
    never_destroyed_event_loop();

    for (auto offset_us : offsets_us) {
        VideoOnADisplay video { ns_at_30, ns_at_60, for_the_screen, AK::Duration::from_microseconds(offset_us) };
        Noise noise;
        (void)video.frames_at_ticks(0, 60, 3000, 1000, noise);
        auto frames = video.frames_at_ticks(60, 1200, 3000, 1000, noise);
        EXPECT_EQ(Steps::of(frames).more, 0u);
        for (auto ticks : ticks_on_show(frames))
            EXPECT_EQ(ticks, 2u);
    }
}

TEST_CASE(a_video_at_a_third_of_the_rate_of_the_display_shows_each_frame_for_three_ticks)
{
    never_destroyed_event_loop();

    // 60 frames a second on a display of 180 Hz, whose ticks are 5.6 ms apart: ticks up to 1 ms late, by a clock that
    // jumps up to half a millisecond.
    for (auto offset_us : Array<i64, 8> { 0, 200, -200, 900, -900, 2500, 4000, 5300 }) {
        VideoOnADisplay video { ns_at_60, ns_at_180, for_the_screen, AK::Duration::from_microseconds(offset_us) };
        Noise noise;
        (void)video.frames_at_ticks(0, 40, 1000, 500, noise);
        auto frames = video.frames_at_ticks(40, 1800, 1000, 500, noise);
        EXPECT_EQ(Steps::of(frames).more, 0u);
        for (auto ticks : ticks_on_show(frames))
            EXPECT_EQ(ticks, 3u);
    }
}

TEST_CASE(a_video_whose_rate_does_not_go_into_that_of_the_display_shows_each_frame_for_the_ticks_on_either_side)
{
    never_destroyed_event_loop();

    // 60 frames a second on a display of 200 Hz: three and a third ticks to a frame, so three ticks, three and four.
    VideoOnADisplay video { ns_at_60, ns_at_200, for_the_screen };
    Noise noise;
    (void)video.frames_at_ticks(0, 40, 0, 0, noise);
    auto frames = video.frames_at_ticks(40, 2000, 0, 0, noise);
    EXPECT_EQ(Steps::of(frames).more, 0u);
    auto runs = ticks_on_show(frames);
    size_t of_three = 0;
    size_t of_four = 0;
    for (size_t i = 0; i < runs.size(); ++i) {
        EXPECT(runs[i] == 3 || runs[i] == 4);
        of_three += runs[i] == 3 ? 1 : 0;
        of_four += runs[i] == 4 ? 1 : 0;
        // NB: The times of the frames are whole milliseconds, so two of four may meet, but never three.
        if (i >= 2)
            EXPECT(!(runs[i] == 4 && runs[i - 1] == 4 && runs[i - 2] == 4));
    }
    EXPECT(of_three > of_four);
    EXPECT(of_four > runs.size() / 4);
}

TEST_CASE(a_video_a_little_slower_than_the_display_shows_a_frame_twice_now_and_then)
{
    never_destroyed_event_loop();

    // 59.94 frames a second on a display of 60 Hz: a frame is shown twice every 16.7 seconds, and only then.
    VideoOnADisplay video { ns_at_59_94, ns_at_60, for_the_screen };
    Noise noise;
    (void)video.frames_at_ticks(0, 20, 3000, 1000, noise);
    auto frames = video.frames_at_ticks(20, 4000, 3000, 1000, noise);
    auto steps = Steps::of(frames);
    EXPECT_EQ(steps.more, 0u);
    EXPECT(steps.none >= 3);
    EXPECT(steps.none <= 5);
    Optional<size_t> last_twice;
    for (size_t i = 1; i < frames.size(); ++i) {
        if (frames[i] != frames[i - 1])
            continue;
        // NB: A tick is lost every 1000 ticks, and where frames are due at is one of sixteen places in a tick.
        if (last_twice.has_value())
            EXPECT(i - *last_twice > 750);
        last_twice = i;
    }
}

TEST_CASE(a_video_a_little_faster_than_the_display_leaves_a_frame_out_now_and_then)
{
    never_destroyed_event_loop();

    // 60 frames a second on a display of 59.94 Hz.
    VideoOnADisplay video { ns_at_60, ns_at_59_94, for_the_screen };
    Noise noise;
    (void)video.frames_at_ticks(0, 20, 3000, 1000, noise);
    auto frames = video.frames_at_ticks(20, 4000, 3000, 1000, noise);
    auto steps = Steps::of(frames);
    EXPECT_EQ(steps.none, 0u);
    EXPECT(steps.more >= 3);
    EXPECT(steps.more <= 5);
    Optional<size_t> last_left_out;
    for (size_t i = 1; i < frames.size(); ++i) {
        if (frames[i] - frames[i - 1] == 1)
            continue;
        EXPECT_EQ(frames[i] - frames[i - 1], 2);
        if (last_left_out.has_value())
            EXPECT(i - *last_left_out > 750);
        last_left_out = i;
    }
}

TEST_CASE(a_video_goes_on_from_where_it_would_have_been_after_ticks_that_did_not_come)
{
    never_destroyed_event_loop();

    for (auto offset_us : offsets_us) {
        VideoOnADisplay video { ns_at_60, ns_at_60, for_the_screen, AK::Duration::from_microseconds(offset_us) };
        // NB: Enough frames for the sink to find the one that is due after three ticks without an update.
        video.frames_kept_ready = 5;
        Noise noise;
        auto before = video.frames_at_ticks(0, 100, 3000, 1000, noise).last();
        // Three ticks did not come: something kept the thread for 50 ms.
        auto after = video.frames_at_ticks(103, 100, 3000, 1000, noise);
        EXPECT_EQ(after.first(), before + 4);
        auto steps = Steps::of(after);
        EXPECT_EQ(steps.none, 0u);
        EXPECT_EQ(steps.more, 0u);
    }
}

TEST_CASE(an_update_between_two_ticks_shows_no_frame_that_the_tick_before_it_would_not_have)
{
    never_destroyed_event_loop();

    for (auto offset_us : offsets_us) {
        VideoOnADisplay video { ns_at_60, ns_at_60, for_the_screen, AK::Duration::from_microseconds(offset_us) };
        Noise noise;
        (void)video.frames_at_ticks(0, 20, 3000, 1000, noise);
        auto frame = video.frame_on_show();
        for (i64 number = 20; number < 620; ++number) {
            EXPECT_EQ(video.tick(number, noise.between(0, 3000), noise.between(-1000, 1000)), frame + 1);
            ++frame;
            // The tick of another display, a frame that the decoder finished: the sink is updated at any time between.
            EXPECT_EQ(video.update_at(video.time_of_tick(number) + noise.between(3000, 16000)), frame);
            EXPECT_EQ(video.update_at(video.time_of_tick(number) + noise.between(3000, 16000)), frame);
        }
    }
}

TEST_CASE(a_frame_that_the_decoder_had_too_late_for_its_tick_is_shown_when_it_comes)
{
    never_destroyed_event_loop();

    VideoOnADisplay video { ns_at_60, ns_at_60, for_the_screen, AK::Duration::from_microseconds(8000) };
    Noise noise;
    (void)video.frames_at_ticks(0, 40, 0, 0, noise);
    auto frame = video.frame_on_show();

    // The decoder falls behind: the sink takes the frames that were ready, and then a tick comes without one.
    video.frames_kept_ready = 0;
    i64 number = 40;
    while (video.tick(number) == frame + 1) {
        ++frame;
        ++number;
        VERIFY(number < 50);
    }
    EXPECT_EQ(video.frame_on_show(), frame);

    // The frame comes 6 ms after the tick that it was for, and goes on show then, not a tick later.
    video.frames_kept_ready = 1;
    video.keep_frames_ready();
    EXPECT_EQ(video.update_at(video.time_of_tick(number) + AK::Duration::from_milliseconds(6)), frame + 1);

    // The frames after it come at their ticks again.
    video.frames_kept_ready = 3;
    EXPECT_EQ(video.tick(number + 1), frame + 2);
    EXPECT_EQ(video.tick(number + 2), frame + 3);
}

TEST_CASE(a_sink_without_ticks_for_a_while_chooses_frames_at_each_update_again)
{
    never_destroyed_event_loop();

    VideoOnADisplay video { ns_at_60, ns_at_60, for_the_screen, AK::Duration::from_microseconds(8000) };
    Noise noise;
    (void)video.frames_at_ticks(0, 20, 0, 0, noise);
    auto frame = video.frame_on_show();

    // Nothing paints the video any more, so no display ticks for it, and a timer updates it.
    auto last_tick_at = video.time_of_tick(19);
    video.keep_frames_ready();
    EXPECT_EQ(video.update_at(last_tick_at + AK::Duration::from_milliseconds(60)), frame);
    for (i64 update = 0; update < 100; ++update) {
        video.keep_frames_ready();
        (void)video.update_at(last_tick_at + AK::Duration::from_milliseconds(150 + update * 17));
    }
    // 1.85 seconds after the last tick, the video is 110 frames on.
    EXPECT(video.frame_on_show() >= frame + 108);
    EXPECT(video.frame_on_show() <= frame + 111);
}

TEST_CASE(the_frame_that_a_seek_ends_at_is_chosen_by_its_time_alone)
{
    never_destroyed_event_loop();

    auto pool = MUST(Media::VideoFramePool::create());
    auto clock = MUST(Media::MediaTimeWriter::create());
    auto sink = MUST(Media::DisplayingVideoSink::try_create(MUST(Media::MediaTimeReader::create(clock.buffer()))));
    sink->set_frame_selection(for_the_screen);
    auto producer = ScriptedVideoProducer::create();
    MUST(sink->connect_input(producer));
    auto now = MonotonicTime::now();
    auto tick_interval = AK::Duration::from_nanoseconds(ns_at_60);
    // A video that plays, stopped a millisecond and a half before the time of its next frame.
    clock.publish_monotonic_anchor(now, AK::Duration::from_microseconds(1015'500), 1.0f, Media::MediaTimeProgression::Stopped);
    sink->set_ticking(true);
    sink->seek(AK::Duration::from_microseconds(1015'500));
    producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(1000), AK::Duration::from_milliseconds(17)));
    producer->append_frame(create_test_frame(*pool, AK::Duration::from_milliseconds(1017), AK::Duration::from_milliseconds(16)));

    // The frame that holds the time is shown, not the one that is nearly due, however the display ticks.
    for (i64 number = 0; number < 5; ++number) {
        auto frame_time = now + AK::Duration::from_nanoseconds(number * ns_at_60);
        (void)sink->update(frame_time, Media::DisplayingVideoSinkTick { .frame_time = frame_time, .frame_interval = tick_interval });
        EXPECT_EQ(sink->current_frame()->timestamp(), AK::Duration::from_milliseconds(1000));
    }
}

namespace {

constexpr auto dropped = Media::VideoFrameCounting::PassedOverFramesAreDropped;
constexpr auto presented = Media::VideoFrameCounting::PassedOverFramesArePresented;

}

TEST_CASE(a_video_at_twice_the_rate_of_its_display_drops_every_other_frame)
{
    never_destroyed_event_loop();

    // 60 frames a second on a display of 30 Hz: every tick takes two frames and shows the second.
    VideoOnADisplay video { ns_at_60, ns_at_30, for_the_screen, AK::Duration::from_milliseconds(5) };
    video.sink->set_frame_counting(dropped);
    video.frames_kept_ready = 5;
    Noise noise;
    (void)video.frames_at_ticks(0, 40, 0, 0, noise);
    (void)video.sink->take_frame_counts();

    auto frames = video.frames_at_ticks(40, 100, 0, 0, noise);
    for (size_t i = 1; i < frames.size(); ++i)
        EXPECT_EQ(frames[i], frames[i - 1] + 2);
    auto counts = video.sink->take_frame_counts();
    EXPECT_EQ(counts.presented, 100u);
    EXPECT_EQ(counts.dropped, 100u);
}

TEST_CASE(a_sink_that_is_not_told_otherwise_counts_the_frames_it_passes_over_as_presented)
{
    never_destroyed_event_loop();

    VideoOnADisplay video { ns_at_60, ns_at_30, for_the_screen, AK::Duration::from_milliseconds(5) };
    video.sink->set_frame_counting(presented);
    video.frames_kept_ready = 5;
    Noise noise;
    (void)video.frames_at_ticks(0, 40, 0, 0, noise);
    (void)video.sink->take_frame_counts();

    (void)video.frames_at_ticks(40, 100, 0, 0, noise);
    auto counts = video.sink->take_frame_counts();
    EXPECT_EQ(counts.presented, 200u);
    EXPECT_EQ(counts.dropped, 0u);
}

TEST_CASE(a_video_in_step_with_its_display_drops_no_frame)
{
    never_destroyed_event_loop();

    for (auto offset_us : offsets_us) {
        VideoOnADisplay video { ns_at_60, ns_at_60, for_the_screen, AK::Duration::from_microseconds(offset_us) };
        video.sink->set_frame_counting(dropped);
        Noise noise;
        (void)video.frames_at_ticks(0, 40, 3000, 1000, noise);
        (void)video.sink->take_frame_counts();

        (void)video.frames_at_ticks(40, 600, 3000, 1000, noise);
        auto counts = video.sink->take_frame_counts();
        EXPECT_EQ(counts.presented, 600u);
        EXPECT_EQ(counts.dropped, 0u);
    }
}

TEST_CASE(a_video_whose_frames_are_chosen_at_each_update_drops_the_frames_it_leaves_out)
{
    never_destroyed_event_loop();

    // The old choice, with frames whose times fall on the ticks: what it leaves out is counted now.
    VideoOnADisplay video { ns_at_60, ns_at_60, at_update, AK::Duration::from_microseconds(-1500) };
    video.sink->set_frame_counting(dropped);
    Noise noise;
    Vector<i64> frames;
    frames.append(video.frames_at_ticks(0, 40, 3000, 1000, noise).last());
    (void)video.sink->take_frame_counts();

    frames.extend(video.frames_at_ticks(40, 600, 3000, 1000, noise));
    auto steps = Steps::of(frames);
    EXPECT(steps.more > 0);
    auto counts = video.sink->take_frame_counts();
    EXPECT_EQ(counts.presented, steps.one + steps.more);
    EXPECT_EQ(counts.presented + counts.dropped, static_cast<u64>(frames.last() - frames.first()));
}

TEST_CASE(ticks_that_do_not_come_drop_the_frames_of_their_time)
{
    never_destroyed_event_loop();

    VideoOnADisplay video { ns_at_60, ns_at_60, for_the_screen, AK::Duration::from_milliseconds(8) };
    video.sink->set_frame_counting(dropped);
    video.frames_kept_ready = 5;
    Noise noise;
    auto before = video.frames_at_ticks(0, 100, 0, 0, noise).last();
    (void)video.sink->take_frame_counts();

    // Three ticks did not come: something kept the thread for 50 ms, and the display went on showing the video.
    EXPECT_EQ(video.tick(103), before + 4);
    auto counts = video.sink->take_frame_counts();
    EXPECT_EQ(counts.presented, 1u);
    EXPECT_EQ(counts.dropped, 3u);
}

TEST_CASE(a_video_that_no_display_shows_drops_no_frame)
{
    never_destroyed_event_loop();

    // Nothing paints the video, and a timer updates its sink every 50 ms: three frames to an update.
    VideoOnADisplay video { ns_at_60, ns_at_60, for_the_screen, AK::Duration::from_milliseconds(8) };
    video.sink->set_frame_counting(dropped);
    video.frames_kept_ready = 5;
    for (i64 update = 0; update < 40; ++update) {
        video.keep_frames_ready();
        (void)video.update_at(video.time_of_tick(update * 3));
    }
    auto counts = video.sink->take_frame_counts();
    EXPECT(counts.presented > 100);
    EXPECT_EQ(counts.dropped, 0u);
}

TEST_CASE(the_frames_of_the_time_that_no_display_showed_a_video_are_not_dropped)
{
    never_destroyed_event_loop();

    VideoOnADisplay video { ns_at_60, ns_at_60, for_the_screen, AK::Duration::from_milliseconds(8) };
    video.sink->set_frame_counting(dropped);
    video.frames_kept_ready = 5;
    Noise noise;
    auto before = video.frames_at_ticks(0, 100, 0, 0, noise).last();
    (void)video.sink->take_frame_counts();

    // The video goes out of sight, where a timer updates it every 50 ms, and is painted again.
    for (i64 number : { 103, 106, 109, 112 }) {
        video.keep_frames_ready();
        (void)video.update_at(video.time_of_tick(number));
    }
    EXPECT_EQ(video.tick(113), before + 14);
    EXPECT_EQ(video.tick(114), before + 15);
    auto counts = video.sink->take_frame_counts();
    EXPECT_EQ(counts.presented, 15u);
    EXPECT_EQ(counts.dropped, 0u);

    // From then on the display shows it, and what a tick passes over is dropped.
    EXPECT_EQ(video.tick(117), before + 18);
    counts = video.sink->take_frame_counts();
    EXPECT_EQ(counts.presented, 1u);
    EXPECT_EQ(counts.dropped, 2u);
}
