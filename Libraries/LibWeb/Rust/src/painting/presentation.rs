/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

//! A navigable's presenter, which keeps what the navigable's compositor context holds, and the presentation of one frame
//! of the navigable: the presenter and the seal of what the frame is built from, which what presents the frame beside
//! the event loop owns while it is away from the navigable.
//!
//! Only the owner of a frame's presentation presents it, on the Paint thread, so frames reach the compositor in the order
//! their presentations were presented. The navigable reads what the presenter presented on the main thread.

use crate::paint_stage::Presenting;
use crate::painting::display_list::chunks::{Chunk, ChunkId, KeptChunks};
use crate::painting::display_list::commands::CompositorContextId;
use crate::painting::display_list::layers::planning::InputsOfLayerPlan;
use crate::painting::display_list::layers::{LayerPlan, compositor_takes_plans_within};
use crate::painting::display_list::storage::{DisplayListStorage, ListChunk};
use crate::painting::display_list_resources::DisplayListResources;
use crate::painting::paint_passes::ClockTickVisualContexts;
use crate::painting::record::RecordingOutput;
use crate::painting::record::order_tree::RecordedChunk;
use crate::painting::vector_image_records::{VectorImageRecords, chunk_holding_vector_image_records};
use crate::painting::visual_context::VisualContextTree;
use libcompositing_rust::display_list::window::RecordedWindow;
use libcompositing_rust::ipc_types::compositor_web_content_server::messages::{
    ApplyScrollRequests, PresentFrame, UpdateDisplayList, UpdateScrollState, UpdateVisualContextTree,
};
use libcompositing_rust::ipc_types::{
    Compositing_AsyncScrollingMetadata, Compositing_DisplayListProperties, Compositing_KeyboardScrollState,
    Compositing_ScrollRequest, LayerPlanOnWire,
};
use libcompositing_rust::scrolling::ScrollStateSnapshot;
use libgfx_rust::IntRect;
use libgfx_rust::font::FontHandle;
use libgfx_rust::image_frame::ImageFrameHandle;
use libipc_rust::wire::{Decode, Decoder};
use std::collections::HashMap;
use std::ffi::c_void;
use std::sync::{Arc, Mutex, MutexGuard};

/// Whether a display list that repeats the one the compositor holds is sent again where a recording gave it another
/// id, as every such list was before: LADYBIRD_REPEATED_DISPLAY_LISTS=send.
fn sends_repeated_display_lists() -> bool {
    static SENDS: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *SENDS.get_or_init(|| {
        sends_repeated_display_lists_for(std::env::var("LADYBIRD_REPEATED_DISPLAY_LISTS").ok().as_deref())
    })
}

fn sends_repeated_display_lists_for(setting: Option<&str>) -> bool {
    setting == Some("send")
}

/// What presented a navigable's last frame: the recording of a frame a rendering update committed, or a tick of the
/// document's clock lane.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(u8)]
pub enum FfiPresentedBy {
    None,
    Commit,
    Clock,
}

/// `Web::HTML::PaintConfig`, which the presenter keeps for the display list the compositor context holds.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
#[repr(C)]
pub struct FfiPaintConfig {
    pub paint_overlay: bool,
    pub should_show_line_box_borders: bool,
    pub should_show_caret_hit_test_debug_overlay: bool,
    pub force_dark_enabled: bool,
    pub force_dark_foreground_threshold: i32,
    pub force_dark_background_threshold: i32,
    pub has_canvas_fill_rect: bool,
    pub canvas_fill_rect: IntRect,
}

/// The display list a navigable's compositor context holds, which the presenter presented last.
struct CompositorDisplayList {
    output: Arc<RecordingOutput>,
    /// What its commands draw, at any depth.
    command_resources: DisplayListResources,
}

/// What a navigable's presenter keeps of the frames it presented.
#[derive(Default)]
struct PresenterState {
    compositor_display_list: Option<CompositorDisplayList>,
    compositor_display_list_paint_config: Option<FfiPaintConfig>,
    last_frame_presented_by: Option<FfiPresentedBy>,
    last_keyboard_scroll_state_generation: Option<u64>,
    /// The generation of the last frame a rendering update committed that the presenter presented.
    last_committed_generation: u64,
    /// The scroll offsets the last frame the presenter presented sent the compositor.
    last_presented_scroll_state: Option<ScrollStateSnapshot>,
    /// Whether the tree the compositor took last has a scroll node for the viewport. The compositor keeps the scroll
    /// offset of a node it knows as its own, and places the viewport by it.
    compositor_scrolls_viewport: bool,
}

/// A navigable's presenter, which its navigable and what presents a frame of it beside the event loop share: the Paint
/// thread presents, and the main thread reads what it presented.
#[derive(Default)]
pub struct NavigablePresenter {
    state: Mutex<PresenterState>,
}

impl NavigablePresenter {
    fn state(&self) -> MutexGuard<'_, PresenterState> {
        self.state.lock().unwrap_or_else(std::sync::PoisonError::into_inner)
    }
}

/// What a frame is built from that its navigable and document held where the frame began, sealed there: the frame reaches
/// neither of them again before it is presented.
pub(crate) struct Seal {
    paint_config: FfiPaintConfig,
    /// The structural epoch of the visual context tree a new display list is cut from, or of the one the compositor's
    /// display list takes where the document's tree changed since it took one.
    visual_context_tree_structural_epoch: Option<u64>,
    /// Whether the document's tree changed since the compositor took one.
    sends_visual_context_tree: bool,
    /// Whether presenting the frame sent the compositor other scroll offsets than the frame presented before it.
    presented_other_scroll_offsets: bool,
    /// The scrolls the navigable asked for since the frame before, which the compositor applies once it has the frame's
    /// boxes. Only the frame a rendering update commits carries them.
    scroll_requests: Vec<Compositing_ScrollRequest>,
    /// What keyboard scrolling targets, for a top-level traversable.
    keyboard_scroll_state: Option<Compositing_KeyboardScrollState>,
    /// The recording a recording of the frame copies paint commands from.
    paint_command_cache_source: Option<Arc<RecordingOutput>>,
    /// Whether a recording of the frame becomes the one the next recording copies from.
    publishes_recording: bool,
    context_id: CompositorContextId,
    present_viewport_rect: Option<IntRect>,
    presented_by: FfiPresentedBy,
    /// The recording the frame presented, once it is presented.
    published: Option<Arc<RecordingOutput>>,
    /// Whether the frame sends a visual context tree the compositor's display list was not recorded against, for a test.
    visual_context_tree_mismatches_for_testing: bool,
    /// The frame a rendering update committed, counted per navigable, or the one a clock lane's frames start from: a
    /// lane's frame of an older one than the presenter presented last shows what the screen no longer shows.
    generation: u64,
}

/// What C++ seals of a frame where it begins (see [`Seal`]).
#[repr(C)]
pub struct FfiSeal {
    pub presenter: *const NavigablePresenter,
    pub paint_config: FfiPaintConfig,
    pub has_visual_context_tree_structural_epoch: bool,
    pub visual_context_tree_structural_epoch: u64,
    pub sends_visual_context_tree: bool,
    /// The scroll requests, IPC-encoded as a `Vector<Compositing::ScrollRequest>`.
    pub encoded_scroll_requests: *const u8,
    pub encoded_scroll_requests_size: usize,
    /// The keyboard scroll state, IPC-encoded as an `Optional<Compositing::KeyboardScrollState>`.
    pub encoded_keyboard_scroll_state: *const u8,
    pub encoded_keyboard_scroll_state_size: usize,
    pub context_id: u64,
    pub has_present_viewport_rect: bool,
    pub present_viewport_rect: IntRect,
    pub generation: u64,
    pub visual_context_tree_mismatches_for_testing: bool,
}

/// Decodes `T` from `size` IPC-encoded bytes at `bytes`, which hold no attachment.
///
/// # Safety
///
/// `bytes` must point to `size` bytes, or be null with `size` 0.
unsafe fn decode_ipc_bytes<T: Decode>(bytes: *const u8, size: usize) -> T {
    // SAFETY: Guaranteed by the caller.
    let bytes = unsafe { ak::slice_from_raw_parts(bytes, size) };
    Decoder::new(bytes, std::iter::empty())
        .decode()
        .expect("C++ encodes what it seals")
}

/// What presents one frame of a navigable beside the event loop: the navigable's presenter, and what the frame is built
/// from.
pub(crate) struct Presentation {
    presenter: Arc<NavigablePresenter>,
    seal: Box<Seal>,
    /// Where the document's boxes were scrolled to as the frame was sealed, which seeds the offsets of the boxes new to
    /// the compositor.
    scroll_state: ScrollStateSnapshot,
    /// The visual context tree the frames presented from the seal take to the compositor where a clock tick's update
    /// left one, or the render state's where a frame without a recording sends it. A frame with a recording goes with
    /// the tree it was recorded against otherwise.
    taken_visual_context_tree: Option<Arc<VisualContextTree>>,
}

/// What one frame hands the compositor, in the order it hands it.
struct CompositorFrame {
    context_id: CompositorContextId,
    display_list_update: Option<DisplayListUpdate>,
    visual_context_tree_update: Option<VisualContextTreeUpdate>,
    scroll_state_update: Option<ScrollStateUpdate>,
    scroll_requests: Vec<Compositing_ScrollRequest>,
    present_viewport_rect: Option<IntRect>,
}

/// The fonts and the image frames that a display list or a visual context tree draws, which the compositor is told of
/// ahead of it.
struct DrawnResources {
    fonts: Vec<FontHandle>,
    image_frames: Vec<ImageFrameHandle>,
}

struct DisplayListUpdate {
    output: Arc<RecordingOutput>,
    properties: Compositing_DisplayListProperties,
    async_scrolling_metadata: Compositing_AsyncScrollingMetadata,
    visual_context_tree: Arc<VisualContextTree>,
    resources: DrawnResources,
    scroll_state: ScrollStateSnapshot,
    keyboard_scroll_state: Compositing_KeyboardScrollState,
}

struct VisualContextTreeUpdate {
    visual_context_tree: Arc<VisualContextTree>,
    resources: DrawnResources,
    scroll_state: ScrollStateSnapshot,
    keyboard_scroll_state: Compositing_KeyboardScrollState,
}

struct ScrollStateUpdate {
    visual_context_tree_structural_epoch: u64,
    scroll_state: ScrollStateSnapshot,
    keyboard_scroll_state: Compositing_KeyboardScrollState,
}

pub(crate) fn empty_keyboard_scroll_state() -> Compositing_KeyboardScrollState {
    Compositing_KeyboardScrollState {
        generation: 0,
        target: None,
        page_scroll_distance: 0.0,
        arrow_scroll_distance: 0.0,
    }
}

fn empty_async_scrolling_metadata() -> Compositing_AsyncScrollingMetadata {
    Compositing_AsyncScrollingMetadata {
        document_id: None,
        viewport_rect: IntRect::default(),
        wheel_event_listener_state_generation: 0,
        has_blocking_wheel_event_listeners: false,
        has_blocking_wheel_event_region_covering_viewport: false,
        viewport_keeps_horizontal_scrolls: false,
        viewport_keeps_vertical_scrolls: false,
        device_pixels_per_css_pixel: 1.0,
    }
}

/// Whether `visual_context_tree` gives the compositor a scroll node for the viewport.
fn scrolls_viewport(visual_context_tree: &VisualContextTree) -> bool {
    visual_context_tree
        .compositor_scroll_table()
        .nodes
        .iter()
        .any(|node| node.is_viewport)
}

/// What travels beside the tape of `output`'s display list.
pub(crate) fn display_list_properties_of(output: &RecordingOutput) -> Compositing_DisplayListProperties {
    Compositing_DisplayListProperties {
        id: output.display_list_id,
        compatible_visual_context_tree_structural_epoch: output.recorded_structural_epoch,
        surface_clear_color: output.surface_clear_color,
        root_group_color: output.root_group_color,
        window: output.window.as_deref().map(RecordedWindow::to_ipc),
    }
}

impl PresenterState {
    /// A clock lane's frame that starts from an older frame than the last one a rendering update committed shows what the
    /// screen no longer shows: it is not presented, and the compositor hears nothing of it.
    fn is_stale(&self, seal: &Seal) -> bool {
        seal.presented_by == FfiPresentedBy::Clock && seal.generation < self.last_committed_generation
    }

    fn note_presented(&mut self, seal: &mut Seal, scroll_state: &ScrollStateSnapshot) {
        seal.presented_other_scroll_offsets = !self
            .last_presented_scroll_state
            .as_ref()
            .is_some_and(|last| last.holds_the_offsets_of(scroll_state));
        if seal.presented_other_scroll_offsets {
            self.last_presented_scroll_state = Some(scroll_state.clone());
        }
        if seal.presented_by == FfiPresentedBy::Commit {
            self.last_committed_generation = self.last_committed_generation.max(seal.generation);
        }
    }

    /// The image frames that the filters of `visual_context_tree` draw and `drawn` lacks, as the display list the
    /// compositor has holds them.
    fn filter_image_frames_missing_from(
        &self,
        drawn: &DisplayListResources,
        visual_context_tree: &VisualContextTree,
    ) -> Vec<ImageFrameHandle> {
        let mut image_frames = Vec::new();
        visual_context_tree.for_each_effects_filter_image_frame_id(&mut |id| {
            if drawn.image_frames.contains_key(&id) {
                return;
            }
            let held = self
                .compositor_display_list
                .as_ref()
                .and_then(|display_list| display_list.command_resources.image_frames.get(&id));
            if let Some(image_frame) = held {
                image_frames.push(image_frame.clone());
            }
        });
        image_frames
    }

    /// Builds the frame that brings the compositor context `seal` names up to date with `published`, the display list a
    /// recording just published, or with what changed for the one the compositor has where none was published, from what
    /// `seal` sealed, the visual context tree the frame goes with, and the scroll state sealed beside it, which seeds the
    /// offsets of the boxes new to the compositor.
    fn build_frame(
        &mut self,
        seal: &Seal,
        published: Option<&Arc<RecordingOutput>>,
        visual_context_tree: &Arc<VisualContextTree>,
        scroll_state: &ScrollStateSnapshot,
    ) -> CompositorFrame {
        self.build_frame_sending_repeated_display_lists(
            sends_repeated_display_lists(),
            seal,
            published,
            visual_context_tree,
            scroll_state,
        )
    }

    /// [`Self::build_frame`], where `sends_repeated_display_lists` says whether a display list that repeats the one the
    /// compositor holds under another id is sent again.
    fn build_frame_sending_repeated_display_lists(
        &mut self,
        sends_repeated_display_lists: bool,
        seal: &Seal,
        published: Option<&Arc<RecordingOutput>>,
        visual_context_tree: &Arc<VisualContextTree>,
        scroll_state: &ScrollStateSnapshot,
    ) -> CompositorFrame {
        // Keyboard eligibility belongs to this publication, not to the cached paint commands. Refresh it even if recording
        // was skipped or repeated the display list, and send it with the corresponding scroll state.
        let mut keyboard_scroll_state = empty_keyboard_scroll_state();
        if let Some(sealed_state) = &seal.keyboard_scroll_state {
            keyboard_scroll_state = sealed_state.clone();
            self.last_keyboard_scroll_state_generation = Some(sealed_state.generation);
        }

        self.last_frame_presented_by = Some(seal.presented_by);
        let mut frame = CompositorFrame {
            context_id: seal.context_id,
            display_list_update: None,
            visual_context_tree_update: None,
            scroll_state_update: None,
            scroll_requests: Vec::new(),
            present_viewport_rect: seal.present_viewport_rect,
        };
        let display_list_is_unchanged = published.is_some_and(|published| {
            self.compositor_display_list
                .as_ref()
                .is_some_and(|held| held.output.display_list_id == published.display_list_id)
        });
        // A recording gives its display list a new id wherever anything it reads changed, as the document's hit-test
        // items do with every write to a page. Where the list still holds what the compositor's does, the compositor
        // keeps its own, under its id, and takes only the tree the frame goes with, which a display list always brings
        // along.
        let tree_scrolls_viewport = scrolls_viewport(visual_context_tree);
        // A tree that brings the compositor its first scroll node for the viewport, or takes it away, leaves the
        // viewport where the display list says.
        let compositor_keeps_viewport_scroll_offset = self.compositor_scrolls_viewport && tree_scrolls_viewport;
        let repeats_compositor_display_list = !display_list_is_unchanged
            && !sends_repeated_display_lists
            && published.is_some_and(|published| {
                self.compositor_display_list.as_ref().is_some_and(|held| {
                    visual_context_tree.structural_epoch == held.output.recorded_structural_epoch
                        && published.repeats_display_list_of(&held.output, compositor_keeps_viewport_scroll_offset)
                })
            });
        let compositor_keeps_its_display_list = display_list_is_unchanged || repeats_compositor_display_list;
        if let Some(published) = published.filter(|_| !compositor_keeps_its_display_list) {
            let output = published.clone();
            let command_resources = output.resources.with_vector_image_resources();
            let mut image_frames: Vec<ImageFrameHandle> = command_resources.image_frames.values().cloned().collect();
            image_frames.extend(self.filter_image_frames_missing_from(&command_resources, visual_context_tree));
            let resources = DrawnResources {
                fonts: command_resources.fonts.values().cloned().collect(),
                image_frames,
            };
            let async_scrolling_metadata = output
                .async_scrolling_metadata
                .clone()
                .unwrap_or_else(empty_async_scrolling_metadata);
            frame.display_list_update = Some(DisplayListUpdate {
                properties: display_list_properties_of(&output),
                async_scrolling_metadata,
                visual_context_tree: visual_context_tree.clone(),
                resources,
                scroll_state: scroll_state.clone(),
                keyboard_scroll_state,
                output: output.clone(),
            });
            self.compositor_display_list = Some(CompositorDisplayList {
                output,
                command_resources,
            });
            self.compositor_display_list_paint_config = Some(seal.paint_config);
            self.compositor_scrolls_viewport = tree_scrolls_viewport;
            return frame;
        }

        if compositor_keeps_its_display_list {
            self.compositor_display_list_paint_config = Some(seal.paint_config);
        }
        if repeats_compositor_display_list && let Some(published) = published {
            // The presenter goes on with the recording that came last, which holds what the filters of its tree draw:
            // the compositor knows the same list by the id of the one it was sent.
            self.compositor_display_list = Some(CompositorDisplayList {
                output: published.clone(),
                command_resources: published.resources.with_vector_image_resources(),
            });
        }
        if seal.sends_visual_context_tree || repeats_compositor_display_list {
            let held_epoch = self
                .compositor_display_list
                .as_ref()
                .map(|display_list| display_list.output.recorded_structural_epoch);
            assert!(
                seal.visual_context_tree_mismatches_for_testing
                    || held_epoch.is_none_or(|epoch| epoch == visual_context_tree.structural_epoch),
                "a frame sends a tree of the structure the compositor's display list was recorded against"
            );
            let resources = DrawnResources {
                fonts: Vec::new(),
                image_frames: self
                    .filter_image_frames_missing_from(&DisplayListResources::default(), visual_context_tree),
            };
            frame.visual_context_tree_update = Some(VisualContextTreeUpdate {
                visual_context_tree: visual_context_tree.clone(),
                resources,
                scroll_state: scroll_state.clone(),
                keyboard_scroll_state,
            });
            self.compositor_scrolls_viewport = tree_scrolls_viewport;
        } else {
            frame.scroll_state_update = Some(ScrollStateUpdate {
                visual_context_tree_structural_epoch: visual_context_tree.structural_epoch,
                scroll_state: scroll_state.clone(),
                keyboard_scroll_state,
            });
        }
        frame
    }
}

impl Presentation {
    /// The presentation of a frame `ffi` sealed, with `scroll_state`, the scroll state of the document, and
    /// `paint_command_cache_source`, the recording a recording of the frame copies from, whose recording becomes the
    /// next one's source where `publishes_recording`.
    ///
    /// # Safety
    ///
    /// `ffi` must name a live presenter, and buffers of the sizes it gives.
    pub(crate) unsafe fn adopt(
        ffi: &FfiSeal,
        scroll_state: &ScrollStateSnapshot,
        paint_command_cache_source: Option<Arc<RecordingOutput>>,
        publishes_recording: bool,
    ) -> Self {
        // SAFETY: Guaranteed by the caller.
        let presenter = unsafe {
            Arc::increment_strong_count(ffi.presenter);
            Arc::from_raw(ffi.presenter)
        };
        Self {
            presenter,
            seal: Box::new(Seal {
                paint_config: ffi.paint_config,
                visual_context_tree_structural_epoch: ffi
                    .has_visual_context_tree_structural_epoch
                    .then_some(ffi.visual_context_tree_structural_epoch),
                sends_visual_context_tree: ffi.sends_visual_context_tree,
                presented_other_scroll_offsets: false,
                // SAFETY: Guaranteed by the caller.
                scroll_requests: unsafe {
                    decode_ipc_bytes(ffi.encoded_scroll_requests, ffi.encoded_scroll_requests_size)
                },
                // SAFETY: Guaranteed by the caller.
                keyboard_scroll_state: unsafe {
                    decode_ipc_bytes(
                        ffi.encoded_keyboard_scroll_state,
                        ffi.encoded_keyboard_scroll_state_size,
                    )
                },
                paint_command_cache_source,
                publishes_recording,
                context_id: CompositorContextId(ffi.context_id),
                present_viewport_rect: ffi.has_present_viewport_rect.then_some(ffi.present_viewport_rect),
                presented_by: FfiPresentedBy::Commit,
                published: None,
                visual_context_tree_mismatches_for_testing: ffi.visual_context_tree_mismatches_for_testing,
                generation: ffi.generation,
            }),
            scroll_state: scroll_state.clone(),
            taken_visual_context_tree: None,
        }
    }

    /// Whether presenting the frame sent the compositor other scroll offsets than the frame presented before it.
    pub(crate) fn presented_other_scroll_offsets(&self) -> bool {
        self.seal.presented_other_scroll_offsets
    }

    /// The structural epoch of the visual context tree the sealed frames go with: the one the compositor has, or the one
    /// a clock tick's update last left the seal.
    pub(crate) fn visual_context_tree_structural_epoch(&self) -> Option<u64> {
        self.seal.visual_context_tree_structural_epoch
    }

    /// What the clock lane of the frame this presented presents its frames with: the presenter, and a seal of frames
    /// that start from this one, or none where the compositor shows another display list than this frame records from.
    /// On the Paint thread, once this presented.
    pub(crate) fn for_clock_lane(&self) -> Option<Self> {
        let state = self.presenter.state();
        // A lane records the document again as the frame's recording did, or as the one an unrecorded frame keeps, which
        // the compositor has to show: a clock frame presented before the committed one may have taken its place.
        let committed = &self.seal;
        let source = committed
            .published
            .as_ref()
            .or(committed.paint_command_cache_source.as_ref())?;
        let held = state.compositor_display_list.as_ref()?;
        if held.output.display_list_id != source.display_list_id {
            return None;
        }
        let seal = Seal {
            paint_config: committed.paint_config,
            visual_context_tree_structural_epoch: Some(held.output.recorded_structural_epoch),
            sends_visual_context_tree: false,
            presented_other_scroll_offsets: false,
            scroll_requests: Vec::new(),
            keyboard_scroll_state: committed.keyboard_scroll_state.clone(),
            paint_command_cache_source: Some(held.output.clone()),
            publishes_recording: false,
            context_id: committed.context_id,
            present_viewport_rect: committed.present_viewport_rect,
            presented_by: FfiPresentedBy::Clock,
            published: None,
            visual_context_tree_mismatches_for_testing: false,
            generation: committed.generation,
        };
        drop(state);
        Some(Self {
            presenter: self.presenter.clone(),
            seal: Box::new(seal),
            scroll_state: self.scroll_state.clone(),
            taken_visual_context_tree: None,
        })
    }

    /// Has the frames presented from the seal take `visual_contexts` to the compositor, the tree with which a clock
    /// tick's update left the one the seal held.
    pub(crate) fn take_visual_context_tree(&mut self, visual_contexts: ClockTickVisualContexts) {
        let ClockTickVisualContexts {
            tree,
            scroll_offsets,
            restructured,
        } = visual_contexts;
        // A tree of another structure takes a new display list recorded against it. And a tree a tick updated takes the
        // scroll offsets of its own nodes, which the frame was recorded with. A frame that records nothing seals no tree,
        // and takes the render state's: the compositor's display list was cut from a tree of its structure.
        if let Some(scroll_offsets) = scroll_offsets {
            self.scroll_state = ScrollStateSnapshot::from_device_offsets(scroll_offsets);
        }
        if !restructured && let Some(epoch) = self.seal.visual_context_tree_structural_epoch {
            assert_eq!(
                tree.structural_epoch, epoch,
                "a tree of the same structure keeps its structural epoch"
            );
        }
        self.seal.visual_context_tree_structural_epoch = Some(tree.structural_epoch);
        // A frame whose display list is the one the compositor has takes the tree on its own.
        self.seal.sends_visual_context_tree = true;
        self.taken_visual_context_tree = Some(tree);
    }

    /// Presents the sealed frame without a recording: the display list the compositor has stands, with
    /// `visual_context_tree`, the render state's tree, where the seal sends one.
    pub(crate) fn present_unrecorded(
        &mut self,
        visual_context_tree: Option<Arc<VisualContextTree>>,
        presenting: &mut Presenting,
    ) {
        if let Some(tree) = visual_context_tree {
            self.take_visual_context_tree(ClockTickVisualContexts {
                tree,
                scroll_offsets: None,
                restructured: false,
            });
        }
        let presenter = self.presenter.clone();
        let mut state = presenter.state();
        if state.is_stale(&self.seal) {
            return;
        }
        let tree = self
            .taken_visual_context_tree
            .clone()
            .or_else(|| {
                state
                    .compositor_display_list
                    .as_ref()
                    .and_then(|display_list| display_list.output.visual_context_tree.clone())
            })
            .unwrap_or_else(|| Arc::new(VisualContextTree::create_identity()));
        let mut frame = state.build_frame(&self.seal, None, &tree, &self.scroll_state);
        frame.scroll_requests = std::mem::take(&mut self.seal.scroll_requests);
        state.note_presented(&mut self.seal, &self.scroll_state);
        drop(state);
        presenting.post_frame(frame);
    }

    /// Presents the sealed frame with the recording that left `output`. The frame goes with the tree a clock tick's update
    /// left, or else the one the recording was recorded against: a recording that repeats the display list it published
    /// before publishes that list again.
    pub(crate) fn present(&mut self, output: &Arc<RecordingOutput>, presenting: &mut Presenting) {
        let tree = self
            .taken_visual_context_tree
            .clone()
            .or_else(|| output.visual_context_tree.clone())
            .expect("a recording was recorded against a tree");
        debug_assert_eq!(
            tree.structural_epoch, output.recorded_structural_epoch,
            "a frame goes with a tree of the structure its recording was recorded against"
        );
        let presenter = self.presenter.clone();
        let mut state = presenter.state();
        if state.is_stale(&self.seal) {
            return;
        }
        let replaces_paint_command_cache_source = self.seal.publishes_recording
            && !self
                .seal
                .paint_command_cache_source
                .as_ref()
                .is_some_and(|source| source.display_list_id == output.display_list_id);
        let mut frame = state.build_frame(&self.seal, Some(output), &tree, &self.scroll_state);
        if replaces_paint_command_cache_source {
            self.seal.paint_command_cache_source = Some(output.clone());
        }
        self.seal.published = Some(output.clone());
        frame.scroll_requests = std::mem::take(&mut self.seal.scroll_requests);
        state.note_presented(&mut self.seal, &self.scroll_state);
        drop(state);
        presenting.post_frame(frame);
    }
}

/// What a display list or a visual context tree draws goes ahead of it, in messages the C++ of the compositor takes,
/// which C++ encodes. Answers whether the compositor could still be reached.
fn post_resources_ahead(
    poster: &crate::paint_stage::CompositorPoster,
    context_id: CompositorContextId,
    resources: &DrawnResources,
) -> bool {
    poster.post_fonts_and_image_frames(context_id, &resources.fonts, &resources.image_frames)
}

impl Presenting<'_> {
    /// Hands `frame` to the compositor, or drops it while the compositor cannot be reached or where its context was
    /// destroyed.
    fn post_frame(&mut self, frame: CompositorFrame) {
        if self.context_was_destroyed(frame.context_id) {
            return;
        }
        let Some((poster, sent_display_list_chunks)) = self.poster_and_sent_display_list_chunks() else {
            return;
        };
        if !post_frame_through(poster, sent_display_list_chunks, frame) {
            self.lose_compositor();
        }
    }
}

/// What the compositor keeps of the display lists sent for one context, which a display list sends the chunks it lacks
/// of, and the chunks that draw SVG images as they were sent, with the records of the images in them. Beside those, the
/// list the compositor holds and the plan of its layers, which the Paint thread plans as it sends what the plan reads.
#[derive(Default)]
pub(crate) struct SentDisplayListChunks {
    kept: KeptChunks,
    holding_vector_image_records: HashMap<ChunkId, Arc<Chunk>>,
    /// The chunks the compositor keeps as it replays them, with what plans of layers work out of each chunk alone,
    /// which the lists of those chunks share.
    list_chunks: HashMap<ChunkId, Arc<ListChunk>>,
    /// The display list sent last, as the compositor replays it.
    held_list: Option<DisplayListSent>,
}

struct DisplayListSent {
    display_list_id: u64,
    recorded_structural_epoch: u64,
    list: Arc<DisplayListStorage>,
    /// The plan of its layers sent last with it, a visual context tree or a scroll state, or none where it or the tree
    /// sent last went without one.
    layer_plan: Option<LayerPlanSent>,
}

/// A plan of layers sent to the compositor, and what it was made from.
struct LayerPlanSent {
    inputs: InputsOfLayerPlan,
    plan: Arc<LayerPlan>,
}

impl LayerPlanSent {
    fn on_wire(&self) -> LayerPlanOnWire {
        LayerPlanOnWire::Planned(self.plan.clone())
    }
}

impl SentDisplayListChunks {
    /// `chunk` as the compositor replays it, with the records of `vector_images`, the SVG images it draws, in it.
    fn as_sent(&mut self, chunk: &RecordedChunk, vector_images: &HashMap<u64, Arc<VectorImageRecords>>) -> Arc<Chunk> {
        let latest = chunk.latest();
        if !chunk.draws_vector_image_placeholders() {
            return Arc::clone(latest);
        }
        // A chunk's name says which SVG images it draws, whose records never change.
        Arc::clone(
            self.holding_vector_image_records
                .entry(latest.id)
                .or_insert_with(|| Arc::new(chunk_holding_vector_image_records(latest, vector_images))),
        )
    }

    /// The chunks of `chunks_as_sent` the compositor does not keep, once each.
    fn new_chunks<'a>(&self, chunks_as_sent: &'a [Arc<Chunk>]) -> Vec<&'a Chunk> {
        let mut named = std::collections::HashSet::new();
        chunks_as_sent
            .iter()
            .filter(|chunk| !self.kept.keeps(chunk.id) && named.insert(chunk.id))
            .map(|chunk| &**chunk)
            .collect()
    }

    /// Takes in a display list sent that names `chunks_in_paint_order`.
    fn take_in(&mut self, chunks_in_paint_order: &[ChunkId]) {
        self.kept.take_in(chunks_in_paint_order);
        let kept = &self.kept;
        self.holding_vector_image_records.retain(|_, sent| kept.keeps(sent.id));
        self.list_chunks.retain(|id, _| kept.keeps(*id));
    }

    /// The display list of `chunks_as_sent` as the compositor replays it: the same chunks in the same order, so that a
    /// position in it names the same record in both processes.
    fn list_as_sent(&mut self, chunks_as_sent: &[Arc<Chunk>]) -> Option<Arc<DisplayListStorage>> {
        let chunks = chunks_as_sent
            .iter()
            .map(|chunk| {
                self.list_chunks
                    .entry(chunk.id)
                    .or_insert_with(|| Arc::new(ListChunk::of_chunk_made_in_this_process(chunk)))
                    .clone()
            })
            .collect();
        DisplayListStorage::of_chunks(chunks).ok()
    }

    fn held_layer_plan(&self) -> Option<&LayerPlanSent> {
        self.held_list.as_ref()?.layer_plan.as_ref()
    }

    /// The plan of the layers of `list`, which `display_list_id` names, under the other inputs: the plan sent last, where
    /// it was made from inputs that plan alike, and a new one otherwise.
    fn layer_plan_of(
        &self,
        display_list_id: u64,
        list: Arc<DisplayListStorage>,
        visual_context_tree: Arc<VisualContextTree>,
        scroll_state: &ScrollStateSnapshot,
        viewport_rect: IntRect,
    ) -> LayerPlanSent {
        let held_plan = self.held_layer_plan();
        let inputs = InputsOfLayerPlan::new_after(
            held_plan.map(|held| &held.inputs),
            list,
            visual_context_tree,
            scroll_state.device_offsets(),
            viewport_rect,
        );
        match held_plan {
            Some(held) if held.inputs.plan_alike_as(&inputs) => LayerPlanSent {
                plan: if held.plan.display_list_id == display_list_id {
                    held.plan.clone()
                } else {
                    Arc::new(LayerPlan {
                        display_list_id,
                        ..(*held.plan).clone()
                    })
                },
                inputs,
            },
            _ => layer_plan_made_from(display_list_id, inputs),
        }
    }

    /// The plan of the layers of the display list the compositor holds under `visual_context_tree`, or none where the
    /// tree does not fit that list, which the compositor then drops.
    fn layer_plan_of_held_list_under(
        &self,
        visual_context_tree: &Arc<VisualContextTree>,
        scroll_state: &ScrollStateSnapshot,
        viewport_rect: IntRect,
    ) -> Option<LayerPlanSent> {
        let held = self.held_list.as_ref()?;
        if visual_context_tree.structural_epoch != held.recorded_structural_epoch
            || !visual_context_tree.display_list_references_only_live_nodes(held.list.runs())
        {
            return None;
        }
        Some(self.layer_plan_of(
            held.display_list_id,
            held.list.clone(),
            visual_context_tree.clone(),
            scroll_state,
            viewport_rect,
        ))
    }

    /// A new plan of the layers the compositor holds a plan of, where `scroll_state` or `viewport_rect_of_frame`, the
    /// rect the frame is presented within if it is presented, changed what that plan reads. A scroll state without a
    /// plan keeps the plan the compositor holds, and a display list or a tree without one leaves it with none. The
    /// compositor draws a frame within a viewport it takes no plan within as one layer, so such a frame gets no plan.
    fn layer_plan_for_scroll_state(
        &self,
        scroll_state: &ScrollStateSnapshot,
        viewport_rect_of_frame: Option<IntRect>,
    ) -> Option<LayerPlanSent> {
        let held = self.held_layer_plan()?;
        let viewport_rect = viewport_rect_of_frame.unwrap_or(held.inputs.viewport_rect());
        if !compositor_takes_plans_within(viewport_rect) {
            return None;
        }
        let inputs = held
            .inputs
            .with_scroll_offsets_and_viewport_rect(scroll_state.device_offsets(), viewport_rect);
        (!held.inputs.plan_alike_as(&inputs)).then(|| layer_plan_made_from(held.plan.display_list_id, inputs))
    }
}

fn layer_plan_made_from(display_list_id: u64, inputs: InputsOfLayerPlan) -> LayerPlanSent {
    let planned = inputs.plan();
    LayerPlanSent {
        plan: Arc::new(LayerPlan {
            display_list_id,
            viewport_rect: inputs.viewport_rect(),
            note_lines: planned.note_lines_for_layers_overlay(),
            stack: planned.stack_on_wire,
        }),
        inputs,
    }
}

/// Posts the messages of `frame` through `poster`, in order, where `sent_display_list_chunks` says what the compositor
/// keeps of the display lists sent before. Answers whether the compositor could still be reached: a display list that
/// cannot be placed in shared memory is skipped, and the rest of the frame still goes over.
fn post_frame_through(
    poster: &crate::paint_stage::CompositorPoster,
    sent_display_list_chunks: &mut HashMap<CompositorContextId, SentDisplayListChunks>,
    frame: CompositorFrame,
) -> bool {
    let CompositorFrame {
        context_id,
        display_list_update,
        visual_context_tree_update,
        scroll_state_update,
        scroll_requests,
        present_viewport_rect,
    } = frame;
    // A plan is made for the rect the compositor rasters the frame within: at the origin, at the size of the viewport the
    // frame is presented in.
    let viewport_rect_of_frame =
        present_viewport_rect.map(|viewport_rect| IntRect::new(0, 0, viewport_rect.width, viewport_rect.height));
    let viewport_rect_of_layer_plans =
        viewport_rect_of_frame.filter(|viewport_rect| compositor_takes_plans_within(*viewport_rect));
    let sent = sent_display_list_chunks.entry(context_id).or_default();
    if let Some(update) = display_list_update {
        if !post_resources_ahead(poster, context_id, &update.resources) {
            return false;
        }
        // The compositor replays chunks with the records of the SVG images they draw in them.
        let vector_images = &update.output.resources.vector_images;
        let chunks_as_sent: Vec<Arc<Chunk>> = update
            .output
            .chunks
            .iter()
            .map(|chunk| sent.as_sent(chunk, vector_images))
            .collect();
        let chunks_in_paint_order: Vec<ChunkId> = chunks_as_sent.iter().map(|chunk| chunk.id).collect();
        let new_chunks = sent.new_chunks(&chunks_as_sent);
        let display_list_id = update.properties.id;
        let recorded_structural_epoch = update.properties.compatible_visual_context_tree_structural_epoch;
        match poster.share_display_list(
            chunks_in_paint_order.clone(),
            &new_chunks,
            update.properties,
            Some(update.async_scrolling_metadata),
        ) {
            Some(display_list) => {
                let list = sent.list_as_sent(&chunks_as_sent);
                let layer_plan = list
                    .clone()
                    .zip(viewport_rect_of_layer_plans)
                    .map(|(list, viewport_rect)| {
                        sent.layer_plan_of(
                            display_list_id,
                            list,
                            update.visual_context_tree.clone(),
                            &update.scroll_state,
                            viewport_rect,
                        )
                    });
                let message = UpdateDisplayList {
                    context_id,
                    display_list,
                    visual_context_tree: update.visual_context_tree,
                    scroll_state: update.scroll_state,
                    keyboard_scroll_state: update.keyboard_scroll_state,
                    layer_plan: layer_plan.as_ref().map(LayerPlanSent::on_wire),
                };
                if !poster.post(message) {
                    return false;
                }
                sent.take_in(&chunks_in_paint_order);
                sent.held_list = list.map(|list| DisplayListSent {
                    display_list_id,
                    recorded_structural_epoch,
                    list,
                    layer_plan,
                });
            }
            None => {
                ak::warnln!(
                    "WebContent: Could not place {} new display list chunks in shared memory",
                    new_chunks.len()
                );
            }
        }
    }
    if let Some(update) = visual_context_tree_update {
        if !post_resources_ahead(poster, context_id, &update.resources) {
            return false;
        }
        let layer_plan = viewport_rect_of_layer_plans.and_then(|viewport_rect| {
            sent.layer_plan_of_held_list_under(&update.visual_context_tree, &update.scroll_state, viewport_rect)
        });
        let message = UpdateVisualContextTree {
            context_id,
            visual_context_tree: update.visual_context_tree,
            scroll_state: update.scroll_state,
            keyboard_scroll_state: update.keyboard_scroll_state,
            layer_plan: layer_plan.as_ref().map(LayerPlanSent::on_wire),
        };
        if !poster.post(message) {
            return false;
        }
        if let Some(held) = sent.held_list.as_mut() {
            held.layer_plan = layer_plan;
        }
    }
    if let Some(update) = scroll_state_update {
        let layer_plan = sent.layer_plan_for_scroll_state(&update.scroll_state, viewport_rect_of_frame);
        let message = UpdateScrollState {
            context_id,
            visual_context_tree_structural_epoch: update.visual_context_tree_structural_epoch,
            scroll_state: update.scroll_state,
            keyboard_scroll_state: update.keyboard_scroll_state,
            layer_plan: layer_plan.as_ref().map(LayerPlanSent::on_wire),
        };
        if !poster.post(message) {
            return false;
        }
        if let Some(layer_plan) = layer_plan
            && let Some(held) = sent.held_list.as_mut()
        {
            held.layer_plan = Some(layer_plan);
        }
    }
    if !scroll_requests.is_empty()
        && !poster.post(ApplyScrollRequests {
            context_id,
            scroll_requests,
        })
    {
        return false;
    }
    if let Some(viewport_rect) = present_viewport_rect
        && !poster.post(PresentFrame {
            context_id,
            viewport_rect,
        })
    {
        return false;
    }
    true
}

/// A new presenter, with one reference the caller takes over.
#[unsafe(no_mangle)]
pub extern "C" fn navigable_presenter_create() -> *const NavigablePresenter {
    Arc::into_raw(Arc::new(NavigablePresenter::default()))
}

/// Gives up a reference to `presenter`.
#[unsafe(no_mangle)]
pub extern "C" fn navigable_presenter_release(presenter: crate::css::ffi_support::OwnedArc<NavigablePresenter>) {
    drop(presenter);
}

/// Writes the paint config of the display list the compositor context holds to `out`, and answers whether it holds one.
#[unsafe(no_mangle)]
pub extern "C" fn navigable_presenter_compositor_display_list_paint_config(
    presenter: &NavigablePresenter,
    out: &mut FfiPaintConfig,
) -> bool {
    let Some(paint_config) = presenter.state().compositor_display_list_paint_config else {
        return false;
    };
    *out = paint_config;
    true
}

/// Writes the structural epoch of the visual context tree the display list the compositor context holds was recorded
/// against to `out`, and answers whether it holds one.
#[unsafe(no_mangle)]
pub extern "C" fn navigable_presenter_compositor_display_list_structural_epoch(
    presenter: &NavigablePresenter,
    out: &mut u64,
) -> bool {
    let state = presenter.state();
    let Some(display_list) = state.compositor_display_list.as_ref() else {
        return false;
    };
    *out = display_list.output.recorded_structural_epoch;
    true
}

/// Forgets what the compositor context holds: a new compositor process holds nothing.
#[unsafe(no_mangle)]
pub extern "C" fn navigable_presenter_forget_compositor_display_list(presenter: &NavigablePresenter) {
    let mut state = presenter.state();
    state.compositor_display_list_paint_config = None;
    state.compositor_display_list = None;
}

/// Writes the scroll positions the window of the display list the navigable's compositor context holds was placed at
/// to `receiver` through `write`, for a test: one `(x, y)` in CSS pixels per scroller that was scrolled, in the order
/// of their nodes, and nothing where the list has no window.
///
/// # Safety
/// `write` must be safe to call with `receiver` and a pointer to `byte_count` bytes that live for the call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn navigable_presenter_display_list_window_scroll_positions_for_testing(
    presenter: &NavigablePresenter,
    receiver: *mut c_void,
    write: unsafe extern "C" fn(*mut c_void, *const u8, usize),
) {
    let state = presenter.state();
    let window = state
        .compositor_display_list
        .as_ref()
        .and_then(|display_list| display_list.output.window.as_deref());
    let positions: Vec<String> = window
        .into_iter()
        .flat_map(|window| {
            let scale = window.device_pixels_per_css_pixel as f32;
            window
                .scroll_offsets
                .iter()
                .filter(|offset| offset.x != 0.0 || offset.y != 0.0)
                .map(move |offset| format!("({}, {})", 0.0 - offset.x / scale, 0.0 - offset.y / scale))
        })
        .collect();
    let positions = positions.join(" ");
    // SAFETY: The caller keeps `write` callable with `receiver`, and the bytes live until it returns.
    unsafe { write(receiver, positions.as_ptr(), positions.len()) };
}

/// What presented the navigable's last frame.
#[unsafe(no_mangle)]
pub extern "C" fn navigable_presenter_last_frame_presented_by(presenter: &NavigablePresenter) -> FfiPresentedBy {
    presenter
        .state()
        .last_frame_presented_by
        .unwrap_or(FfiPresentedBy::None)
}

/// Writes the generation of the keyboard scroll state the last frame handed the compositor to `out`, and answers
/// whether it handed one.
#[unsafe(no_mangle)]
pub extern "C" fn navigable_presenter_last_keyboard_scroll_state_generation(
    presenter: &NavigablePresenter,
    out: &mut u64,
) -> bool {
    let Some(generation) = presenter.state().last_keyboard_scroll_state_generation else {
        return false;
    };
    *out = generation;
    true
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::painting::display_list::builder::DisplayListBuilder;
    use crate::painting::display_list::commands::{ContextRef, EffectNodeIndex, FillRect};
    use libcompositing_rust::node_slot_id::NodeSlotId;
    use libcompositing_rust::visual_context::scroll_state::NO_SCROLL_STATE_SLOT;
    use libcompositing_rust::visual_context::{
        CompositorScrollNodeKind, CompositorScrollNodeRecord, CompositorScrollTable, ScrollData, SpatialData,
        VISUAL_VIEWPORT_NODE_INDEX,
    };
    use libgfx_rust::{Color, CompositingAndBlendingOperator, FloatPoint};

    // A window can be dragged larger than the viewports the compositor takes plans within.
    #[test]
    fn a_frame_presented_within_a_viewport_the_compositor_takes_no_plan_within_gets_no_plan_for_its_scroll_state() {
        let mut builder = DisplayListBuilder::new();
        builder.append(
            &FillRect {
                rect: IntRect::new(0, 0, 800, 600),
                color: Color::from_rgb(0, 128, 0),
                compositing_and_blending_operator: CompositingAndBlendingOperator::Normal,
                background_color_animation_effect: EffectNodeIndex::NONE,
            },
            &[],
            ContextRef::default(),
        );
        let list = DisplayListStorage::of_chunks(vec![Arc::new(ListChunk::copied(
            builder.bytes(),
            builder.command_runs(),
            0,
        ))])
        .unwrap();
        let tree = Arc::new(VisualContextTree::create_identity());
        let viewport_rect = IntRect::new(0, 0, 800, 600);
        let sent = SentDisplayListChunks {
            held_list: Some(DisplayListSent {
                display_list_id: 1,
                recorded_structural_epoch: tree.structural_epoch,
                list: list.clone(),
                layer_plan: Some(layer_plan_made_from(
                    1,
                    InputsOfLayerPlan::new(list, tree, &[], viewport_rect),
                )),
            }),
            ..SentDisplayListChunks::default()
        };
        let scroll_state = ScrollStateSnapshot::default();
        assert!(
            sent.layer_plan_for_scroll_state(&scroll_state, Some(IntRect::new(0, 0, 800, 500)))
                .is_some()
        );
        let viewport_past_the_limit = IntRect::new(0, 0, i32::MAX, 600);
        assert!(!compositor_takes_plans_within(viewport_past_the_limit));
        assert!(
            sent.layer_plan_for_scroll_state(&scroll_state, Some(viewport_past_the_limit))
                .is_none()
        );
    }

    fn chunk_holding(records: &[u8]) -> Arc<RecordedChunk> {
        RecordedChunk::new(Chunk::named(records.to_vec(), Vec::new()), false)
    }

    /// The structural epoch of the trees and recordings below. Each tree made gets an epoch of its own.
    const EPOCH: u64 = 1 << 40;

    fn tree_of_the_epoch() -> Arc<VisualContextTree> {
        let mut tree = VisualContextTree::create_identity();
        tree.structural_epoch = EPOCH;
        Arc::new(tree)
    }

    /// A recording of `chunks` against a tree of the epoch, under `id`.
    fn recording(id: u64, chunks: &[Arc<RecordedChunk>]) -> RecordingOutput {
        RecordingOutput {
            display_list_id: id,
            recorded_structural_epoch: EPOCH,
            chunks: chunks.to_vec().into(),
            async_scrolling_metadata: Some(empty_async_scrolling_metadata()),
            ..Default::default()
        }
    }

    fn window_at(scroll_offset: f32) -> Option<Arc<RecordedWindow>> {
        Some(Arc::new(RecordedWindow::placed_at(
            libgfx_rust::IntSize {
                width: 800,
                height: 600,
            },
            1.0,
            Arc::from([libgfx_rust::FloatPoint {
                x: 0.0,
                y: scroll_offset,
            }]),
        )))
    }

    /// A recording like [`recording`], whose metadata places the viewport at `scroll_offset`.
    fn recording_scrolled_to(id: u64, scroll_offset: i32, chunks: &[Arc<RecordedChunk>]) -> RecordingOutput {
        RecordingOutput {
            async_scrolling_metadata: Some(Compositing_AsyncScrollingMetadata {
                viewport_rect: IntRect::new(0, scroll_offset, 800, 600),
                ..empty_async_scrolling_metadata()
            }),
            ..recording(id, chunks)
        }
    }

    /// A tree of the epoch with a scroll node for the viewport.
    fn tree_that_scrolls_the_viewport() -> Arc<VisualContextTree> {
        let mut tree = VisualContextTree::create_identity();
        let viewport = tree.append_spatial(
            SpatialData::Scroll(ScrollData {
                state_slot: NO_SCROLL_STATE_SLOT,
                owner_paintable: NodeSlotId::INVALID,
            }),
            VISUAL_VIEWPORT_NODE_INDEX,
        );
        tree.set_compositor_scroll_table(CompositorScrollTable {
            nodes: vec![CompositorScrollNodeRecord {
                scroll_node_index: viewport,
                parent_scroll_node_index: VISUAL_VIEWPORT_NODE_INDEX,
                scrollport_rect: IntRect::new(0, 0, 800, 600),
                max_scroll_offset: FloatPoint { x: 0.0, y: 5000.0 },
                scroll_node_kind: CompositorScrollNodeKind::Viewport,
                is_viewport: true,
                can_be_wheel_scrolled_vertically: true,
                ..Default::default()
            }]
            .into(),
            ..Default::default()
        });
        tree.structural_epoch = EPOCH;
        Arc::new(tree)
    }

    #[test]
    fn a_recording_of_the_same_chunks_repeats_the_display_list_whatever_its_id() {
        let held = recording(1, &[chunk_holding(b"canvas"), chunk_holding(b"posts")]);
        // Chunks that another recording made of the same records have the same names.
        let again = recording(2, &[chunk_holding(b"canvas"), chunk_holding(b"posts")]);
        assert!(again.repeats_display_list_of(&held, false));
        // The rows' hit-test items say nothing of what the list draws.
        let with_other_hit_test_items = RecordingOutput {
            hit_test_items_stamp: 9,
            ..recording(3, &[chunk_holding(b"canvas"), chunk_holding(b"posts")])
        };
        assert!(with_other_hit_test_items.repeats_display_list_of(&held, false));
    }

    #[test]
    fn a_recording_that_holds_anything_else_does_not_repeat_the_display_list() {
        let chunks = || [chunk_holding(b"canvas"), chunk_holding(b"posts")];
        let held = RecordingOutput {
            window: window_at(100.0),
            ..recording(1, &chunks())
        };
        let like_held = || RecordingOutput {
            window: window_at(100.0),
            ..recording(2, &chunks())
        };
        assert!(like_held().repeats_display_list_of(&held, false));

        let others = [
            RecordingOutput {
                chunks: [chunk_holding(b"posts"), chunk_holding(b"canvas")].to_vec().into(),
                ..like_held()
            },
            RecordingOutput {
                chunks: [chunk_holding(b"canvas")].to_vec().into(),
                ..like_held()
            },
            RecordingOutput {
                chunks: [chunk_holding(b"canvas"), chunk_holding(b"other posts")]
                    .to_vec()
                    .into(),
                ..like_held()
            },
            RecordingOutput {
                window: window_at(900.0),
                ..like_held()
            },
            RecordingOutput {
                window: None,
                ..like_held()
            },
            RecordingOutput {
                recorded_structural_epoch: held.recorded_structural_epoch + 1,
                ..like_held()
            },
            RecordingOutput {
                surface_clear_color: Some(Color(0xff00_00ff)),
                ..like_held()
            },
            RecordingOutput {
                root_group_color: Color(0xff00_00ff),
                ..like_held()
            },
            RecordingOutput {
                async_scrolling_metadata: Some(Compositing_AsyncScrollingMetadata {
                    viewport_rect: IntRect::new(0, 1, 800, 600),
                    ..empty_async_scrolling_metadata()
                }),
                ..like_held()
            },
            RecordingOutput {
                async_scrolling_metadata: None,
                ..like_held()
            },
            RecordingOutput {
                has_blocking_wheel_event_listeners: true,
                ..like_held()
            },
            RecordingOutput {
                wheel_event_listener_state_generation: 5,
                ..like_held()
            },
        ];
        for (index, other) in others.iter().enumerate() {
            assert!(!other.repeats_display_list_of(&held, false), "recording {index}");
            assert!(
                !held.repeats_display_list_of(other, false),
                "recording {index}, the other way"
            );
        }
    }

    #[test]
    fn chunks_that_can_still_change_are_the_same_only_where_they_are_one_chunk() {
        let unnamed = || RecordedChunk::new(Chunk::default(), true);
        let shared = unnamed();
        let held = recording(1, &[shared.clone()]);
        assert!(recording(2, &[shared]).repeats_display_list_of(&held, false));
        assert!(!recording(3, &[unnamed()]).repeats_display_list_of(&held, false));
    }

    fn seal_of_a_committed_frame(sends_visual_context_tree: bool) -> Seal {
        Seal {
            paint_config: FfiPaintConfig::default(),
            visual_context_tree_structural_epoch: None,
            sends_visual_context_tree,
            presented_other_scroll_offsets: false,
            scroll_requests: Vec::new(),
            keyboard_scroll_state: None,
            paint_command_cache_source: None,
            publishes_recording: true,
            context_id: CompositorContextId(1),
            present_viewport_rect: None,
            presented_by: FfiPresentedBy::Commit,
            published: None,
            visual_context_tree_mismatches_for_testing: false,
            generation: 1,
        }
    }

    /// What a frame hands the compositor: a display list, a tree alone, or a scroll state alone.
    fn parts_of(frame: &CompositorFrame) -> (bool, bool, bool) {
        (
            frame.display_list_update.is_some(),
            frame.visual_context_tree_update.is_some(),
            frame.scroll_state_update.is_some(),
        )
    }

    const DISPLAY_LIST: (bool, bool, bool) = (true, false, false);
    const TREE_ALONE: (bool, bool, bool) = (false, true, false);
    const SCROLL_STATE_ALONE: (bool, bool, bool) = (false, false, true);

    #[test]
    fn a_display_list_that_repeats_the_compositors_under_another_id_goes_as_its_tree_alone() {
        let tree = tree_of_the_epoch();
        let scroll_state = ScrollStateSnapshot::default();
        let chunks = || [chunk_holding(b"canvas"), chunk_holding(b"posts")];
        let seal = seal_of_a_committed_frame(false);
        let mut state = PresenterState::default();
        let present = |state: &mut PresenterState, recording: RecordingOutput| {
            let published = Arc::new(recording);
            let frame =
                state.build_frame_sending_repeated_display_lists(false, &seal, Some(&published), &tree, &scroll_state);
            parts_of(&frame)
        };

        assert_eq!(present(&mut state, recording(1, &chunks())), DISPLAY_LIST);
        // The page wrote something that moved the rows' hit-test items on, and recorded the same list under a new id.
        assert_eq!(present(&mut state, recording(2, &chunks())), TREE_ALONE);
        assert_eq!(
            state.compositor_display_list.as_ref().unwrap().output.display_list_id,
            2
        );
        // The same id again is the list the presenter went on with, which takes nothing but the scroll state.
        assert_eq!(present(&mut state, recording(2, &chunks())), SCROLL_STATE_ALONE);
        // The id of the list the compositor was sent, as a recording made from an older one comes with.
        assert_eq!(present(&mut state, recording(1, &chunks())), TREE_ALONE);
        // A list that draws anything else goes over whole.
        let changed = [chunk_holding(b"canvas"), chunk_holding(b"other posts")];
        assert_eq!(present(&mut state, recording(3, &changed)), DISPLAY_LIST);
        assert_eq!(present(&mut state, recording(4, &changed)), TREE_ALONE);
    }

    #[test]
    fn a_repeated_display_list_goes_over_whole_where_the_setting_says_so_or_the_tree_is_of_another_structure() {
        let tree = tree_of_the_epoch();
        let scroll_state = ScrollStateSnapshot::default();
        let chunks = || [chunk_holding(b"canvas"), chunk_holding(b"posts")];
        let seal = seal_of_a_committed_frame(false);

        let mut state = PresenterState::default();
        for id in 1..=3 {
            let published = Arc::new(recording(id, &chunks()));
            let frame =
                state.build_frame_sending_repeated_display_lists(true, &seal, Some(&published), &tree, &scroll_state);
            assert_eq!(parts_of(&frame), DISPLAY_LIST, "recording {id}");
        }

        let mut state = PresenterState::default();
        let first = Arc::new(recording(1, &chunks()));
        let frame = state.build_frame_sending_repeated_display_lists(false, &seal, Some(&first), &tree, &scroll_state);
        assert_eq!(parts_of(&frame), DISPLAY_LIST);
        let mut restructured = VisualContextTree::create_identity();
        restructured.structural_epoch = EPOCH + 1;
        let restructured = Arc::new(restructured);
        let second = Arc::new(recording(2, &chunks()));
        let frame =
            state.build_frame_sending_repeated_display_lists(false, &seal, Some(&second), &restructured, &scroll_state);
        assert_eq!(parts_of(&frame), DISPLAY_LIST);
    }

    #[test]
    fn a_recording_scrolled_elsewhere_repeats_the_display_list_only_where_the_compositor_keeps_the_offset() {
        let chunks = || [chunk_holding(b"canvas"), chunk_holding(b"posts")];
        let held = recording_scrolled_to(1, 100, &chunks());
        let scrolled_on = recording_scrolled_to(2, 137, &chunks());
        assert!(scrolled_on.repeats_display_list_of(&held, true));
        assert!(held.repeats_display_list_of(&scrolled_on, true));
        assert!(!scrolled_on.repeats_display_list_of(&held, false));

        // The size of the viewport, and the rest of the metadata, are the compositor's to take from a display list.
        let resized = RecordingOutput {
            async_scrolling_metadata: Some(Compositing_AsyncScrollingMetadata {
                viewport_rect: IntRect::new(0, 137, 800, 500),
                ..empty_async_scrolling_metadata()
            }),
            ..recording(3, &chunks())
        };
        assert!(!resized.repeats_display_list_of(&held, true));
        let of_another_scale = RecordingOutput {
            async_scrolling_metadata: Some(Compositing_AsyncScrollingMetadata {
                viewport_rect: IntRect::new(0, 137, 800, 600),
                device_pixels_per_css_pixel: 2.0,
                ..empty_async_scrolling_metadata()
            }),
            ..recording(4, &chunks())
        };
        assert!(!of_another_scale.repeats_display_list_of(&held, true));
        let without_metadata = RecordingOutput {
            async_scrolling_metadata: None,
            ..recording(5, &chunks())
        };
        assert!(!without_metadata.repeats_display_list_of(&held, true));
        assert!(!held.repeats_display_list_of(&without_metadata, true));
    }

    #[test]
    fn a_repeated_display_list_scrolled_elsewhere_goes_as_its_tree_alone_once_the_compositor_scrolls_the_viewport() {
        let scroll_state = ScrollStateSnapshot::default();
        let chunks = || [chunk_holding(b"canvas"), chunk_holding(b"posts")];
        let seal = seal_of_a_committed_frame(false);
        let present = |state: &mut PresenterState, tree: &Arc<VisualContextTree>, recording: RecordingOutput| {
            let published = Arc::new(recording);
            let frame =
                state.build_frame_sending_repeated_display_lists(false, &seal, Some(&published), tree, &scroll_state);
            parts_of(&frame)
        };
        let scrolling = tree_that_scrolls_the_viewport();
        let still = tree_of_the_epoch();

        // The compositor took a scroll node for the viewport with the first list, and keeps its offset from then on.
        let mut state = PresenterState::default();
        assert_eq!(
            present(&mut state, &scrolling, recording_scrolled_to(1, 0, &chunks())),
            DISPLAY_LIST
        );
        assert_eq!(
            present(&mut state, &scrolling, recording_scrolled_to(2, 40, &chunks())),
            TREE_ALONE
        );
        assert_eq!(
            present(&mut state, &scrolling, recording_scrolled_to(3, 80, &chunks())),
            TREE_ALONE
        );
        // A tree without the node leaves the viewport where the display list says, so the list goes over.
        assert_eq!(
            present(&mut state, &still, recording_scrolled_to(4, 120, &chunks())),
            DISPLAY_LIST
        );
        // So does the tree that brings the node back, which the compositor has no offset for yet.
        assert_eq!(
            present(&mut state, &scrolling, recording_scrolled_to(5, 160, &chunks())),
            DISPLAY_LIST
        );
        assert_eq!(
            present(&mut state, &scrolling, recording_scrolled_to(6, 200, &chunks())),
            TREE_ALONE
        );

        // A compositor that never took a scroll node for the viewport takes each such list.
        let mut state = PresenterState::default();
        assert_eq!(
            present(&mut state, &still, recording_scrolled_to(1, 0, &chunks())),
            DISPLAY_LIST
        );
        assert_eq!(
            present(&mut state, &still, recording_scrolled_to(2, 40, &chunks())),
            DISPLAY_LIST
        );
        // Lists that place the viewport alike repeat each other there too.
        assert_eq!(
            present(&mut state, &still, recording_scrolled_to(3, 40, &chunks())),
            TREE_ALONE
        );
    }

    #[test]
    fn only_the_setting_sends_repeated_display_lists() {
        assert!(sends_repeated_display_lists_for(Some("send")));
        assert!(!sends_repeated_display_lists_for(None));
        assert!(!sends_repeated_display_lists_for(Some("")));
        assert!(!sends_repeated_display_lists_for(Some("1")));
    }
}
