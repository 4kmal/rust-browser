/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

//! The recorder of one WebGL context: it takes the place of GL for the implementation of the context, writes what
//! is asked of it as records into a buffer that it shares with the replayer, and publishes them in batches. A call
//! that returns something is a synchronous round trip, which everything recorded before it is flushed for.

use core::cell::{Cell, RefCell};
use core::num::NonZeroUsize;
use core::ptr;
use core::sync::atomic::{AtomicU64, Ordering};
use std::collections::VecDeque;
use std::rc::Rc;
use std::sync::OnceLock;
use std::time::{Duration, Instant};

use libcompositing_rust::webgl::vocabulary::{CommandType, MAX_COMMAND_STRUCT_SIZE};
use libcompositing_rust::webgl::wire::{
    Command, DataSpan, HEADER_SIZE, InlineData, Record, SyncReply, SyncRequest, encode_sync_request,
    padded_record_size, resolve_data_span,
};
use libcompositing_rust::webgl::{DEFAULT_SHARED_DATA_REGION_CAPACITY, SHARED_DATA_REGION_OFFSET};

use super::transport::{SharedMemory, Transport};
use crate::web_gl::constants::GL_OUT_OF_MEMORY;

pub(crate) const MAX_PENDING_COMMAND_BYTES: usize = 4 * 1024 * 1024;

/// Each frame that waits for a flush holds the descriptor of its pixels.
pub(crate) const MAX_PENDING_FRAMES: usize = 64;

/// What is kept free in the region of records for the command that names a frame, before the frame is added to the
/// pending ones. Making room only when the command is recorded could flush in between, and that flush would publish
/// the frame with the wrong batch.
const RESERVED_RECORD_SIZE_FOR_FRAME_COMMAND: usize = 256;
const _: () = assert!(HEADER_SIZE + MAX_COMMAND_STRUCT_SIZE <= RESERVED_RECORD_SIZE_FOR_FRAME_COMMAND);

/// How many unexecuted flushes the recorder remembers the start of. A flush that is published with as many
/// unexecuted is taken for one with the flush before it, which only frees the bytes of both later.
pub(crate) const MAX_REMEMBERED_UNEXECUTED_FLUSHES: usize = 256;

/// Records that were published and that the replayer was not seen to have executed yet.
#[derive(Clone, Copy)]
struct UnexecutedFlush {
    /// Once the replayer has executed the flush with this number, it no longer reads these records.
    sequence_number: u64,
    /// Where the records start in the region of records.
    start: usize,
}

/// How the recorder keeps to the pace of the replayer.
#[derive(Clone, Copy)]
pub(super) struct Pacing {
    /// Unset, the cursor only goes back to the start of the region of records once everything published is
    /// executed, and at the end of the region the recorder waits for that.
    pub(super) region_of_records_is_a_ring: bool,
    /// With this many frames presented and not executed, script is better not asked for another one: see
    /// `unexecuted_frames()`. Without a number, the recorder leaves the pace of script alone.
    pub(super) most_unexecuted_frames: Option<NonZeroUsize>,
}

/// How the frames that were presented stand with the replayer, for whoever asks script for frames.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
#[repr(u8)]
pub(crate) enum UnexecutedFrames {
    /// The replayer has executed every frame, or the recorder leaves the pace of script alone.
    None = 0,
    /// The replayer is at work on frames, and another one is welcome.
    Some = 1,
    /// Script is better not asked for another frame.
    AsManyAsThereMayBe = 2,
}

impl Pacing {
    /// One frame for the replayer to execute and one for it to go on with, so that it does not stand still while
    /// script is asked for another frame and records it.
    const MOST_UNEXECUTED_FRAMES: Option<NonZeroUsize> = NonZeroUsize::new(2);

    #[cfg(test)]
    pub(super) const DEFAULT: Self = Self {
        region_of_records_is_a_ring: true,
        most_unexecuted_frames: Self::MOST_UNEXECUTED_FRAMES,
    };
}

/// What LADYBIRD_WEBGL_PACING_LOG=1 prints about, for every so many frames.
#[derive(Default)]
struct PacingLog {
    frames: u32,
    most_unexecuted_frames: usize,
    waits_for_room: u32,
    time_waited: Duration,
    longest_wait: Duration,
}

const FRAMES_PER_LINE_OF_PACING_LOG: u32 = 120;

pub(crate) struct Proxy<T: Transport> {
    transport: RefCell<Rc<T>>,
    lost: Cell<bool>,
    pending_local_error: Cell<u32>,
    next_object_id: Cell<u32>,

    // NB: A call of the transport can mark the context lost, which calls back into the recorder. So nothing below is
    //     borrowed across one: a number is in a Cell, and a vector is taken out of its Cell for as long as it is used.
    shared_command_buffer: RefCell<Option<T::SharedMemory>>,
    /// The start of the shared command buffer, which `shared_command_buffer` keeps mapped, or null without one.
    shared_command_buffer_start: Cell<*mut u8>,
    shared_data_capacity: Cell<usize>,
    wanted_shared_data_capacity: usize,
    shared_data_cursor: Cell<usize>,
    /// Where the records that are not published yet start.
    shared_data_flush_base: Cell<usize>,
    /// Where the room for records at the cursor ends. The region of records is a ring: when the cursor reaches the
    /// end of the region, it starts over at the start, where the replayer has executed what was there, and may then
    /// go up to the oldest records that the replayer has not executed, which lie ahead of it. Otherwise the room
    /// ends where the region does. The replayer may have executed more since this was worked out.
    shared_data_room_end: Cell<usize>,
    /// Oldest first. Their records follow one another in the region, and start over at its start at most once.
    unexecuted_flushes: Cell<VecDeque<UnexecutedFlush>>,
    pacing: Pacing,
    last_published_flush_sequence_number: Cell<u64>,
    /// The frames that were presented and that the replayer was not seen to have executed yet, oldest first: for
    /// each the number of the flush that published the last of its records. Empty where nothing uses them.
    unexecuted_frames: Cell<VecDeque<u64>>,
    pacing_log: Cell<Option<Box<PacingLog>>>,

    /// The records of a context that could not get a shared command buffer.
    out_of_line_commands: Cell<Vec<u8>>,
    pending_frames: Cell<Vec<T::Frame>>,
    sync_request_bytes: Cell<Vec<u8>>,
    sync_reply_bytes: Cell<Vec<u8>>,
    /// By GL name. The strings do not change while a context lives.
    string_cache: RefCell<Vec<(u32, Rc<[u8]>)>>,

    transport_calls_are_deferred: Cell<bool>,
    deferred_record_count: Cell<usize>,
    deferred_flush_is_due: Cell<bool>,
    /// The record that had no room at the cursor while the calls of the transport that make room were deferred.
    deferred_record: Cell<Vec<u8>>,
    /// Memory made before the data of a record was borrowed, for a record that the region is too small for.
    memory_for_deferred_oversized_record: Cell<Option<T::SharedMemory>>,
    /// That memory, with the record written to it, and the size of the record.
    deferred_oversized_record: Cell<Option<(T::SharedMemory, usize)>>,
}

impl<T: Transport> Proxy<T> {
    pub(crate) fn new(transport: T) -> Self {
        let (pacing, pacing_is_logged) = pacing_that_the_environment_asks_for();
        let proxy = Self::with_pacing(transport, DEFAULT_SHARED_DATA_REGION_CAPACITY, pacing);
        if pacing_is_logged {
            proxy.pacing_log.set(Some(Box::default()));
        }
        proxy
    }

    #[cfg(test)]
    pub(super) fn with_shared_data_capacity(transport: T, shared_data_capacity: usize) -> Self {
        Self::with_pacing(transport, shared_data_capacity, Pacing::DEFAULT)
    }

    pub(super) fn with_pacing(transport: T, shared_data_capacity: usize, pacing: Pacing) -> Self {
        let proxy = Self {
            transport: RefCell::new(Rc::new(transport)),
            lost: Cell::new(false),
            pending_local_error: Cell::new(0),
            next_object_id: Cell::new(1),
            shared_command_buffer: RefCell::new(None),
            shared_command_buffer_start: Cell::new(ptr::null_mut()),
            shared_data_capacity: Cell::new(0),
            wanted_shared_data_capacity: shared_data_capacity,
            shared_data_cursor: Cell::new(0),
            shared_data_flush_base: Cell::new(0),
            shared_data_room_end: Cell::new(0),
            unexecuted_flushes: Cell::new(VecDeque::new()),
            pacing,
            last_published_flush_sequence_number: Cell::new(0),
            unexecuted_frames: Cell::new(VecDeque::new()),
            pacing_log: Cell::new(None),
            out_of_line_commands: Cell::new(Vec::new()),
            pending_frames: Cell::new(Vec::new()),
            sync_request_bytes: Cell::new(Vec::new()),
            sync_reply_bytes: Cell::new(Vec::new()),
            string_cache: RefCell::new(Vec::new()),
            transport_calls_are_deferred: Cell::new(false),
            deferred_record_count: Cell::new(0),
            deferred_flush_is_due: Cell::new(false),
            deferred_record: Cell::new(Vec::new()),
            memory_for_deferred_oversized_record: Cell::new(None),
            deferred_oversized_record: Cell::new(None),
        };
        proxy.initialize_shared_command_buffer();
        proxy
    }

    /// Nothing that was recorded for the lost context reaches the new one.
    pub(crate) fn restore(&self, transport: T) {
        self.transport.replace(Rc::new(transport));
        self.lost.set(false);
        self.out_of_line_commands.take();
        self.pending_frames.take();
        self.string_cache.borrow_mut().clear();
        self.initialize_shared_command_buffer();
    }

    pub(super) fn transport(&self) -> Rc<T> {
        assert!(
            !self.transport_calls_are_deferred.get(),
            "the WebGL transport is not called while the data of a command is borrowed"
        );
        Rc::clone(&self.transport.borrow())
    }

    fn initialize_shared_command_buffer(&self) {
        self.shared_data_cursor.set(0);
        self.shared_data_flush_base.set(0);
        self.with_unexecuted_flushes(VecDeque::clear);
        self.last_published_flush_sequence_number.set(0);
        self.with_unexecuted_frames(VecDeque::clear);

        let transport = self.transport();
        let buffer = transport.create_shared_memory(SHARED_DATA_REGION_OFFSET + self.wanted_shared_data_capacity);
        match &buffer {
            Some(buffer) => {
                assert!(buffer.len() > SHARED_DATA_REGION_OFFSET);
                assert!(buffer.as_ptr().cast::<AtomicU64>().is_aligned());
                transport.set_shared_command_buffer(buffer);
                self.shared_command_buffer_start.set(buffer.as_ptr());
                self.shared_data_capacity.set(buffer.len() - SHARED_DATA_REGION_OFFSET);
            }
            None => {
                self.shared_command_buffer_start.set(ptr::null_mut());
                self.shared_data_capacity.set(0);
            }
        }
        self.shared_data_room_end.set(self.shared_data_capacity.get());
        // NB: The pointer above is into the new buffer already, so the old one is not used once it is unmapped here.
        self.shared_command_buffer.replace(buffer);
    }

    fn has_shared_command_buffer(&self) -> bool {
        !self.shared_command_buffer_start.get().is_null()
    }

    fn executed_flush_sequence_number(&self) -> u64 {
        // SAFETY: Only called with a shared command buffer, which is mapped, larger than a u64 and aligned for one.
        //         The replayer writes the number as an atomic as well.
        unsafe { &*self.shared_command_buffer_start.get().cast::<AtomicU64>() }.load(Ordering::Acquire)
    }

    pub(crate) fn set_lost(&self) {
        self.lost.set(true);
    }

    pub(crate) fn is_lost(&self) -> bool {
        self.lost.get()
    }

    pub(crate) fn canvas_id(&self) -> Option<u64> {
        self.transport().canvas_id()
    }

    pub(super) fn allocate_object_id(&self) -> u32 {
        let id = self.next_object_id.get();
        self.next_object_id.set(id + 1);
        id
    }

    pub(super) fn set_pending_local_error(&self, error: u32) {
        if self.pending_local_error.get() == 0 {
            self.pending_local_error.set(error);
        }
    }

    pub(crate) fn take_pending_local_error(&self) -> u32 {
        self.pending_local_error.replace(0)
    }

    #[inline]
    pub(super) fn record<C: Command>(&self, command: &C) {
        self.record_bytes(C::TYPE, command.as_bytes(), InlineData::NONE);
    }

    #[inline]
    pub(super) fn record_with_data<C: Command>(&self, command: &C, inline_data: InlineData<'_>) {
        self.record_bytes(C::TYPE, command.as_bytes(), inline_data);
    }

    fn record_bytes(&self, command_type: CommandType, payload: &[u8], inline_data: InlineData<'_>) {
        if self.lost.get() {
            return;
        }
        let transport_calls_are_deferred = self.transport_calls_are_deferred.get();
        if transport_calls_are_deferred {
            // NB: What is deferred runs once the record is made. After a second record it would run in the wrong
            //     order: a record that had no room after a record that was made after it.
            assert!(
                self.deferred_record_count.replace(1) == 0,
                "one command is recorded with borrowed data"
            );
        }
        let Some(record) = Record::new(command_type, payload, inline_data) else {
            self.set_pending_local_error(GL_OUT_OF_MEMORY);
            return;
        };

        if !self.has_shared_command_buffer() {
            let mut commands = self.out_of_line_commands.take();
            record.append_to(&mut commands);
            let flush_is_due = commands.len() >= MAX_PENDING_COMMAND_BYTES;
            self.out_of_line_commands.set(commands);
            if flush_is_due {
                self.flush_commands_or_defer();
            }
            return;
        }

        if transport_calls_are_deferred {
            self.rewind_shared_data_cursor_if_all_published_commands_executed();
            if !self.has_room_at_shared_data_cursor(record.size()) {
                let memory = self
                    .memory_for_deferred_oversized_record
                    .take()
                    .filter(|memory| record.size() > self.shared_data_capacity.get() && record.size() <= memory.len());
                if let Some(memory) = memory {
                    // SAFETY: The memory has room for the record, and holds neither its payload nor its data.
                    unsafe { record.write_to(memory.as_ptr()) };
                    self.deferred_oversized_record.set(Some((memory, record.size())));
                    return;
                }
                self.deferred_record.set(record.encoded());
                return;
            }
        } else if record.size() > self.shared_data_capacity.get() {
            self.send_oversized_record(&record);
            return;
        } else {
            self.rewind_shared_data_cursor_if_all_published_commands_executed();
            self.ensure_shared_data_capacity(record.size());
            if self.lost.get() {
                return;
            }
        }

        // SAFETY: The destination has room for the record, which was just made sure of, and neither the payload nor
        //         the data is in the region of records.
        self.write_at_shared_data_cursor(record.size(), |destination| unsafe { record.write_to(destination) });
    }

    fn record_encoded(&self, record: &[u8]) {
        if self.lost.get() {
            return;
        }
        if record.len() > self.shared_data_capacity.get() {
            self.flush_commands();
            self.transport().send_commands(record, &[]);
            return;
        }
        self.rewind_shared_data_cursor_if_all_published_commands_executed();
        self.ensure_shared_data_capacity(record.len());
        if self.lost.get() {
            return;
        }
        // SAFETY: The destination has room for the record, which was just made sure of, and the record is not in
        //         the region of records.
        self.write_at_shared_data_cursor(record.len(), |destination| unsafe {
            ptr::copy_nonoverlapping(record.as_ptr(), destination, record.len());
        });
    }

    fn write_at_shared_data_cursor(&self, record_size: usize, write_record_to: impl FnOnce(*mut u8)) {
        let cursor = self.shared_data_cursor.get();
        assert!(record_size <= self.shared_data_room_end.get() - cursor);
        // SAFETY: The region of records is mapped and has the bytes from the cursor on. The replayer reads only what
        //         was published, and has executed what was published from these bytes before.
        let destination = unsafe {
            self.shared_command_buffer_start
                .get()
                .add(SHARED_DATA_REGION_OFFSET + cursor)
        };
        write_record_to(destination);
        let cursor = cursor + record_size;
        self.shared_data_cursor.set(cursor);
        if cursor - self.shared_data_flush_base.get() >= MAX_PENDING_COMMAND_BYTES {
            self.flush_commands_or_defer();
        }
    }

    fn flush_commands_or_defer(&self) {
        if self.transport_calls_are_deferred.get() {
            self.deferred_flush_is_due.set(true);
        } else {
            self.flush_commands();
        }
    }

    fn send_oversized_record(&self, record: &Record<'_>) {
        self.flush_commands();
        let transport = self.transport();
        let Some(memory) = transport.create_shared_memory(record.size()) else {
            transport.send_commands(&record.encoded(), &[]);
            return;
        };
        // SAFETY: The memory has room for the record, and holds neither its payload nor its data.
        unsafe { record.write_to(memory.as_ptr()) };
        transport.send_commands_written_to(&memory, record.size(), &[]);
    }

    /// Runs `record`, which records one command with data that is borrowed from memory of script, without a call of
    /// the transport while it runs, as nothing else may run while the data is borrowed: the calls that the record
    /// needs are made before and after it.
    ///
    /// `data_size_hint` is how many bytes of data the command is expected to carry. Room for a record with as many is
    /// made before the data is borrowed. A record that there is no room for then, whatever the hint was, is copied,
    /// and the copy is put into the stream once the data is given back.
    pub(crate) fn record_with_borrowed_data<R>(&self, data_size_hint: usize, record: impl FnOnce() -> R) -> R {
        if !self.lost.get() && self.has_shared_command_buffer() {
            // NB: Which command it is going to be is not known here, so room is made for the largest struct. A
            //     record that the region is too small for even with the smallest struct is sent on its own, and
            //     needs no room.
            let capacity = self.shared_data_capacity.get();
            let smallest_record_size = padded_record_size(1, data_size_hint);
            let largest_record_size = data_size_hint
                .checked_add(1)
                .and_then(|data_size| padded_record_size(MAX_COMMAND_STRUCT_SIZE, data_size));
            if let (Some(smallest_record_size), Some(largest_record_size)) = (smallest_record_size, largest_record_size)
            {
                if smallest_record_size <= capacity {
                    self.rewind_shared_data_cursor_if_all_published_commands_executed();
                    self.ensure_shared_data_capacity(largest_record_size.min(capacity));
                } else {
                    self.memory_for_deferred_oversized_record
                        .set(self.transport().create_shared_memory(largest_record_size));
                }
            }
        }

        assert!(!self.transport_calls_are_deferred.replace(true));
        self.deferred_record_count.set(0);
        let result = {
            let _deferral = EndOfDeferral(&self.transport_calls_are_deferred);
            record()
        };

        self.memory_for_deferred_oversized_record.take();
        if let Some((memory, size)) = self.deferred_oversized_record.take() {
            self.flush_commands();
            self.transport().send_commands_written_to(&memory, size, &[]);
        }
        let deferred_record = self.deferred_record.take();
        if !deferred_record.is_empty() {
            self.record_encoded(&deferred_record);
        }
        if self.deferred_flush_is_due.replace(false) {
            self.flush_commands();
        }
        result
    }

    fn rewind_shared_data_cursor_if_all_published_commands_executed(&self) {
        let cursor = self.shared_data_cursor.get();
        if cursor == 0 || cursor != self.shared_data_flush_base.get() {
            return;
        }
        self.forget_executed_flushes();
    }

    fn with_unexecuted_flushes<O>(&self, use_flushes: impl FnOnce(&mut VecDeque<UnexecutedFlush>) -> O) -> O {
        let mut flushes = self.unexecuted_flushes.take();
        let output = use_flushes(&mut flushes);
        self.unexecuted_flushes.set(flushes);
        output
    }

    fn remember_unexecuted_flush(&self, sequence_number: u64, start: usize) {
        self.with_unexecuted_flushes(|flushes| {
            if flushes.len() >= MAX_REMEMBERED_UNEXECUTED_FLUSHES
                && let Some(newest) = flushes.back_mut()
                // NB: Not the first flush after the cursor started over, whose records lie before all others.
                && start > newest.start
            {
                newest.sequence_number = sequence_number;
                return;
            }
            flushes.push_back(UnexecutedFlush { sequence_number, start });
        });
    }

    /// Asks the replayer how far it is, and works out anew where the room at the cursor ends. With everything
    /// published executed and nothing waiting to be published, the cursor goes back to the start of the region.
    fn forget_executed_flushes(&self) {
        let executed_flush_sequence_number = self.executed_flush_sequence_number();
        let start_of_oldest_unexecuted_flush = self.with_unexecuted_flushes(|flushes| {
            while flushes
                .front()
                .is_some_and(|flush| flush.sequence_number <= executed_flush_sequence_number)
            {
                flushes.pop_front();
            }
            flushes.front().map(|flush| flush.start)
        });

        let capacity = self.shared_data_capacity.get();
        let flush_base = self.shared_data_flush_base.get();
        match start_of_oldest_unexecuted_flush {
            None => {
                if self.shared_data_cursor.get() == flush_base {
                    self.shared_data_cursor.set(0);
                    self.shared_data_flush_base.set(0);
                }
                self.shared_data_room_end.set(capacity);
            }
            // NB: A flush has records, so only one that was published before the cursor last started over can
            //     start at or after where the unpublished records do.
            Some(start) if start >= flush_base => self.shared_data_room_end.set(start),
            Some(_) => self.shared_data_room_end.set(capacity),
        }
    }

    /// Without a call of the transport.
    fn has_room_at_shared_data_cursor(&self, record_size: usize) -> bool {
        let has_room = || record_size <= self.shared_data_room_end.get() - self.shared_data_cursor.get();
        if has_room() {
            return true;
        }
        self.forget_executed_flushes();
        has_room()
    }

    /// Without room at the cursor, what is in the region is published, and the cursor starts over at the start of
    /// the region if the replayer has executed enough of what was there. Only if it has not does the recorder wait
    /// for the replayer to have executed everything, which loses the context if the replayer never will.
    fn ensure_shared_data_capacity(&self, record_size: usize) {
        let capacity = self.shared_data_capacity.get();
        assert!(record_size <= capacity);
        if self.has_room_at_shared_data_cursor(record_size) {
            return;
        }

        self.flush_commands();
        assert!(self.shared_data_cursor.get() == self.shared_data_flush_base.get());
        if self.has_room_at_shared_data_cursor(record_size) {
            return;
        }
        let start_of_oldest_unexecuted_flush =
            self.with_unexecuted_flushes(|flushes| flushes.front().map(|flush| flush.start));
        if self.pacing.region_of_records_is_a_ring
            && let Some(start) = start_of_oldest_unexecuted_flush
            // NB: The cursor has not started over since the oldest of them, so all of them lie behind it.
            && start < self.shared_data_flush_base.get()
            && record_size <= start
        {
            self.shared_data_cursor.set(0);
            self.shared_data_flush_base.set(0);
            self.shared_data_room_end.set(start);
            return;
        }

        if !self.wait_until_published_commands_executed() {
            self.set_lost();
            return;
        }
        assert!(self.executed_flush_sequence_number() >= self.last_published_flush_sequence_number.get());
        self.forget_executed_flushes();
        assert!(self.shared_data_cursor.get() == 0 && self.shared_data_room_end.get() == capacity);
    }

    fn wait_until_published_commands_executed(&self) -> bool {
        let started = self.with_pacing_log(|_| Instant::now());
        let everything_was_executed = self.transport().wait_until_published_commands_executed();
        if let Some(started) = started {
            let waited = started.elapsed();
            self.with_pacing_log(|log| {
                log.waits_for_room += 1;
                log.time_waited += waited;
                log.longest_wait = log.longest_wait.max(waited);
            });
        }
        everything_was_executed
    }

    /// `None` without a log.
    fn with_pacing_log<O>(&self, use_log: impl FnOnce(&mut PacingLog) -> O) -> Option<O> {
        let mut log = self.pacing_log.take()?;
        let output = use_log(&mut log);
        self.pacing_log.set(Some(log));
        Some(output)
    }

    fn with_unexecuted_frames<O>(&self, use_frames: impl FnOnce(&mut VecDeque<u64>) -> O) -> O {
        let mut frames = self.unexecuted_frames.take();
        let output = use_frames(&mut frames);
        self.unexecuted_frames.set(frames);
        output
    }

    /// Whether anything uses the frames that were presented and not executed.
    fn keeps_unexecuted_frames(&self) -> bool {
        if !self.has_shared_command_buffer() {
            return false;
        }
        self.pacing.most_unexecuted_frames.is_some() || self.with_pacing_log(|_| ()).is_some()
    }

    /// Script can record a frame in less time than the replayer takes to draw it, and nothing else holds it back:
    /// the frames would pile up until the region of records is full, each of them shown that much later than it
    /// was drawn for. So whoever asks script for frames goes by this: no frame while there are as many unexecuted
    /// as there may be, and one soon while there are some, so that the replayer does not run out of them.
    ///
    /// NB: Nothing waits here for the replayer. A recorder that held a frame back until the replayer had caught up
    ///     would keep script from being asked for its next frame meanwhile, and the replayer would run out of
    ///     frames to execute.
    pub(crate) fn unexecuted_frames(&self) -> UnexecutedFrames {
        let Some(most_unexecuted_frames) = self.pacing.most_unexecuted_frames else {
            return UnexecutedFrames::None;
        };
        if self.lost.get() || !self.has_shared_command_buffer() {
            return UnexecutedFrames::None;
        }
        let executed_flush_sequence_number = self.executed_flush_sequence_number();
        let unexecuted_frames = self.with_unexecuted_frames(|frames| {
            while frames
                .front()
                .is_some_and(|&frame| frame <= executed_flush_sequence_number)
            {
                frames.pop_front();
            }
            frames.len()
        });
        if unexecuted_frames >= most_unexecuted_frames.get() {
            UnexecutedFrames::AsManyAsThereMayBe
        } else if unexecuted_frames > 0 {
            UnexecutedFrames::Some
        } else {
            UnexecutedFrames::None
        }
    }

    /// Call when everything of a frame is published and the frame is about to be presented.
    fn remember_presented_frame(&self) {
        if !self.keeps_unexecuted_frames() {
            return;
        }
        let executed_flush_sequence_number = self.executed_flush_sequence_number();
        let frame = self.last_published_flush_sequence_number.get();
        let unexecuted_frames = self.with_unexecuted_frames(|frames| {
            // NB: A frame that published nothing is no work for the replayer that the frame before it is not.
            if frames.back() != Some(&frame) {
                frames.push_back(frame);
            }
            while frames
                .front()
                .is_some_and(|&frame| frame <= executed_flush_sequence_number)
            {
                frames.pop_front();
            }
            frames.len()
        });

        let canvas_id = self.canvas_id();
        self.with_pacing_log(|log| {
            log.most_unexecuted_frames = log.most_unexecuted_frames.max(unexecuted_frames);
            log.frames += 1;
            if log.frames < FRAMES_PER_LINE_OF_PACING_LOG {
                return;
            }
            ak::warnln!(
                "WebGL pacing of canvas {:?}: {} frames, at most {} of them presented and not executed; waited {} \
                 times for room, {:.1} ms in all and {:.1} ms at most",
                canvas_id,
                log.frames,
                log.most_unexecuted_frames,
                log.waits_for_room,
                log.time_waited.as_secs_f64() * 1000.0,
                log.longest_wait.as_secs_f64() * 1000.0,
            );
            *log = PacingLog::default();
        });
    }

    pub(crate) fn flush_commands(&self) {
        if self.has_shared_command_buffer() {
            let cursor = self.shared_data_cursor.get();
            let flush_base = self.shared_data_flush_base.get();
            if cursor == flush_base {
                return;
            }
            let flush_sequence_number = self.last_published_flush_sequence_number.get() + 1;
            self.last_published_flush_sequence_number.set(flush_sequence_number);
            self.shared_data_flush_base.set(cursor);
            self.remember_unexecuted_flush(flush_sequence_number, flush_base);
            let frames = self.pending_frames.take();
            self.transport().send_commands_from_shared_buffer(
                flush_base as u64,
                (cursor - flush_base) as u64,
                flush_sequence_number,
                &frames,
            );
            self.keep_capacity_of_pending_frames(frames);
            return;
        }

        let mut commands = self.out_of_line_commands.take();
        if commands.is_empty() {
            return;
        }
        let frames = self.pending_frames.take();
        self.transport().send_commands(&commands, &frames);
        commands.clear();
        self.out_of_line_commands.set(commands);
        self.keep_capacity_of_pending_frames(frames);
    }

    fn keep_capacity_of_pending_frames(&self, mut sent_frames: Vec<T::Frame>) {
        sent_frames.clear();
        self.pending_frames.set(sent_frames);
    }

    /// Returns the index that the command which uses the frame names it by.
    pub(super) fn append_pending_frame(&self, frame: T::Frame) -> u32 {
        if self.with_pending_frames(|frames| frames.len()) >= MAX_PENDING_FRAMES {
            self.flush_commands();
        }
        if self.has_shared_command_buffer() {
            self.ensure_shared_data_capacity(RESERVED_RECORD_SIZE_FOR_FRAME_COMMAND);
        }
        self.with_pending_frames(|frames| {
            let frame_index = u32::try_from(frames.len()).expect("the frames of a message are fewer than 4 billion");
            frames.push(frame);
            frame_index
        })
    }

    fn with_pending_frames<O>(&self, use_frames: impl FnOnce(&mut Vec<T::Frame>) -> O) -> O {
        let mut frames = self.pending_frames.take();
        let output = use_frames(&mut frames);
        self.pending_frames.set(frames);
        output
    }

    /// `None` when the context is lost before or by the call, and when the stream cannot carry the request, which is
    /// a GL_OUT_OF_MEMORY error of the context.
    pub(super) fn sync_call<R: SyncRequest, O>(
        &self,
        request: &R,
        inline_data: InlineData<'_>,
        read_reply: impl FnOnce(R::Reply, &[u8]) -> O,
    ) -> Option<O> {
        if self.lost.get() {
            return None;
        }
        self.flush_commands();

        let mut request_bytes = self.sync_request_bytes.take();
        let mut reply_bytes = self.sync_reply_bytes.take();
        let output = if encode_sync_request(&mut request_bytes, request, inline_data) {
            reply_bytes.clear();
            self.transport().sync_call(&request_bytes, &mut reply_bytes);
            if reply_bytes.is_empty() {
                self.set_lost();
            }
            (!self.lost.get()).then(|| read_reply(R::Reply::from_reply_bytes(&reply_bytes), reply_bytes.as_slice()))
        } else {
            self.set_pending_local_error(GL_OUT_OF_MEMORY);
            None
        };
        self.sync_request_bytes.set(request_bytes);
        self.sync_reply_bytes.set(reply_bytes);
        output
    }

    pub(super) fn cached_string(&self, name: u32) -> Option<Rc<[u8]>> {
        let string_cache = self.string_cache.borrow();
        let (_, string) = string_cache.iter().find(|(cached_name, _)| *cached_name == name)?;
        Some(Rc::clone(string))
    }

    pub(super) fn cache_string(&self, name: u32, string: Rc<[u8]>) {
        self.string_cache.borrow_mut().push((name, string));
    }

    pub(crate) fn present_canvas_for_compositing(&self, preserve_drawing_buffer: bool) {
        self.flush_commands();
        self.remember_presented_frame();
        self.transport().present_canvas(preserve_drawing_buffer);
    }

    pub(crate) fn clear_drawing_buffer(&self) {
        if self.lost.get() {
            return;
        }
        self.flush_commands();
        self.transport().clear_drawing_buffer();
    }

    pub(crate) fn read_back_drawing_buffer(
        &self,
        x: i32,
        y: i32,
        width: i32,
        height: i32,
    ) -> Option<T::DrawingBufferPixels> {
        if self.lost.get() {
            return None;
        }
        self.flush_commands();
        self.transport().read_back_drawing_buffer(x, y, width, height)
    }
}

/// Ends the deferral of the calls of the transport however the record ends, unwinding included.
struct EndOfDeferral<'a>(&'a Cell<bool>);

impl Drop for EndOfDeferral<'_> {
    fn drop(&mut self) {
        self.0.set(false);
    }
}

impl<T: Transport> Drop for Proxy<T> {
    fn drop(&mut self) {
        self.transport().destroy_context();
    }
}

/// The pacing, and whether it is logged. The environment can ask for what the recorder did before it paced itself,
/// for comparing the two: LADYBIRD_WEBGL_COMMAND_REGION=linear for a region of records that is not a ring, and
/// LADYBIRD_WEBGL_FRAMES_AHEAD=unbounded for a recorder that leaves the pace of script alone. A number there is
/// how many frames can be presented and not executed before script is no longer asked for another.
/// LADYBIRD_WEBGL_PACING_LOG=1 prints how far ahead of the replayer the frames were, and how long the recorder
/// waited for room.
fn pacing_that_the_environment_asks_for() -> (Pacing, bool) {
    static PACING: OnceLock<(Pacing, bool)> = OnceLock::new();
    *PACING.get_or_init(|| {
        let variable_is = |name: &str, value: &str| {
            std::env::var(name).is_ok_and(|value_in_environment| value_in_environment.eq_ignore_ascii_case(value))
        };
        let most_unexecuted_frames = match std::env::var("LADYBIRD_WEBGL_FRAMES_AHEAD") {
            Ok(value) if value.eq_ignore_ascii_case("unbounded") => None,
            Ok(value) => value
                .parse()
                .ok()
                .and_then(NonZeroUsize::new)
                .or(Pacing::MOST_UNEXECUTED_FRAMES),
            Err(_) => Pacing::MOST_UNEXECUTED_FRAMES,
        };
        let pacing = Pacing {
            region_of_records_is_a_ring: !variable_is("LADYBIRD_WEBGL_COMMAND_REGION", "linear"),
            most_unexecuted_frames,
        };
        (pacing, variable_is("LADYBIRD_WEBGL_PACING_LOG", "1"))
    })
}

/// The product of the factors that GLFunctions.json gives for the size of a pointer argument.
pub(super) fn payload_size(factors: &[i64]) -> usize {
    factors
        .iter()
        .try_fold(1usize, |size, &factor| size.checked_mul(usize::try_from(factor).ok()?))
        .expect("the size of the data of a WebGL command is validated before the command is recorded")
}

pub(super) fn leading_bytes(bytes: &[u8], size: usize) -> &[u8] {
    bytes
        .get(..size)
        .expect("the data of a WebGL command is as large as the command says")
}

pub(super) fn leading_bytes_mut(bytes: &mut [u8], size: usize) -> &mut [u8] {
    bytes
        .get_mut(..size)
        .expect("the buffer for the output of a WebGL call is as large as the call says")
}

pub(super) fn gen_count(ids: &[u32]) -> i32 {
    i32::try_from(ids.len()).expect("the objects that one WebGL command creates are counted by a GLsizei")
}

/// The replayer ends a string at its first NUL.
pub(super) fn until_nul(string: &[u8]) -> &[u8] {
    let length = string.iter().position(|&byte| byte == 0).unwrap_or(string.len());
    &string[..length]
}

/// # Safety
///
/// The type has no padding, and every bit pattern is a value of it.
pub(crate) unsafe trait PlainNumber: Copy + 'static {}
// SAFETY: The types are primitive numbers.
unsafe impl PlainNumber for u8 {}
// SAFETY: As above.
unsafe impl PlainNumber for i32 {}
// SAFETY: As above.
unsafe impl PlainNumber for u32 {}
// SAFETY: As above.
unsafe impl PlainNumber for f32 {}
// SAFETY: As above.
unsafe impl PlainNumber for i64 {}

pub(crate) fn bytes_of<N: PlainNumber>(numbers: &[N]) -> &[u8] {
    // SAFETY: Per the contract of PlainNumber the numbers are their bytes, all of which are initialized.
    unsafe { ak::slice_from_raw_parts(numbers.as_ptr().cast::<u8>(), size_of_val(numbers)) }
}

pub(super) fn bytes_of_mut<N: PlainNumber>(numbers: &mut [N]) -> &mut [u8] {
    // SAFETY: Per the contract of PlainNumber the numbers are their bytes, and any bytes written are numbers.
    unsafe { ak::slice_from_raw_parts_mut(numbers.as_mut_ptr().cast::<u8>(), size_of_val(numbers)) }
}

pub(super) fn copy_reply_data(reply: &[u8], span: DataSpan, destination: &mut [u8]) {
    let data = resolve_data_span(reply, span);
    assert!(
        data.len() <= destination.len(),
        "the replayer returns no more data than a WebGL call asks for"
    );
    destination[..data.len()].copy_from_slice(data);
}
