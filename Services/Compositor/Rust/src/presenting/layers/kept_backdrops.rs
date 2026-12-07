/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

//! The filtered backdrops a context keeps of the effects its frames composite.
//!
//! An effect with a backdrop filter that the compositor composites around the layers of its content reads what is
//! composited below it, past each of its pixels. A frame that repaints any of what the effect reads therefore
//! composites all of it anew and filters it again (`LayerUpdate::damage_grown_over_what_composited_effects_read`), even
//! where all that changed is inside the effect, as an animation in a frosted bar is.
//!
//! Where the painter filters the backdrop in place, the surface a frame is composited into holds, right after the
//! effect is entered, all that is composited below the effect with the backdrop filtered. A frame that filters a
//! backdrop it filtered the frame before keeps those pixels of what the effect reads in a surface of the effect. While
//! nothing they depend on changes (`content_hash_of_backdrop`), the frames after it do not grow their damage over what
//! the effect reads, and enter the effect over the kept pixels, which go in place of what they repaint of them, instead
//! of having the painter filter the backdrop.

use super::precomposited_effects::HasherOfSurfaceContent;
use super::{LayerCompositingInFrame, LayerUpdate, rect_in_frame_of_node_reach};
use crate::presenting::{inflated, size_of};
use crate::surfaces::painting_surface::PaintingSurface;
use libcompositing_rust::display_list::layers::{BandIndex, LayerIdentity, PlacementNodeIdentity, PlacementNodeIndex};
use libgfx_rust::{Color, IntPoint, IntRect, IntSize};
use std::collections::HashMap;
use std::rc::Rc;

/// Whether a context keeps the filtered backdrops of the effects its frames composite. With
/// LADYBIRD_BACKDROP_FILTER_REUSE=off in the environment it keeps none, and every frame that repaints something a
/// backdrop filter reads filters all of it anew, as before: for comparing how a page runs and looks either way.
fn filtered_backdrops_are_kept() -> bool {
    #[cfg(test)]
    if NO_FILTERED_BACKDROP_IS_KEPT_ON_THIS_THREAD.get() {
        return false;
    }
    static NONE_IS_KEPT: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    !*NONE_IS_KEPT.get_or_init(|| {
        std::env::var("LADYBIRD_BACKDROP_FILTER_REUSE").is_ok_and(|value| value.eq_ignore_ascii_case("off"))
    })
}

#[cfg(test)]
thread_local! {
    // What the environment variable asks for, for the frames a test works out on its own thread.
    static NO_FILTERED_BACKDROP_IS_KEPT_ON_THIS_THREAD: std::cell::Cell<bool> = const { std::cell::Cell::new(false) };
}

/// Names the backdrop of a composited effect from one stack to the next: the placement node of the effect, and which of
/// the node's bands holds the layers inside the effect.
pub(crate) type KeptBackdropIdentity = (PlacementNodeIdentity, u32);

/// A composited effect of a frame whose backdrop filter reads within a rect the frame knows.
#[derive(Clone, Copy, Debug, PartialEq)]
pub(super) struct BackdropReadOfFrame {
    pub(super) placement_node_index: PlacementNodeIndex,
    /// Which of the frame's read reaches of composited effects is what the effect reads.
    pub(super) read_reach_index: usize,
}

/// A composited effect of a frame whose filtered backdrop can be kept from one frame to the next.
#[derive(Clone, Copy, Debug, PartialEq)]
pub(crate) struct BackdropOfFrame {
    /// The band of the effect in the stack the frame draws with.
    pub(super) band_index: BandIndex,
    pub(super) identity: KeptBackdropIdentity,
    /// What the effect reads and draws of the frame, which is what a surface keeps of the backdrop.
    pub(super) read_reach_in_frame: IntRect,
    /// Which of the frame's read reaches of composited effects that is.
    pub(super) read_reach_index: usize,
    /// Of all that the pixels of the read reach depend on once the effect is entered.
    pub(super) content_hash: u64,
    /// Whether a surface of the context holds the filtered backdrop of the frame.
    pub(super) is_kept: bool,
    /// Whether the frame before had the same backdrop, so that the frame after is likely to have it too.
    pub(super) stayed_since_frame_before: bool,
}

/// What a frame is composited into and over, besides its layers.
#[derive(Clone, Copy)]
pub(super) struct FrameUnderBackdrops {
    pub(super) rect_of_raster_shown: IntRect,
    pub(super) surface_clear_color: Color,
    pub(super) root_group_color: Color,
}

/// The bands that a frame enters once, with no other effect entered, each with where the first layer inside it is
/// among the layers the frame composites, which is given the composited bands around each, innermost first. The base
/// layer, which is composited before any band is entered, is inside none of them.
fn bands_entered_once_outside_every_other_band(
    composited_bands_around_layers_innermost_first: &[Vec<BandIndex>],
) -> Vec<(BandIndex, usize)> {
    struct LayersInsideBand {
        band_index: BandIndex,
        first_position: usize,
        last_position: usize,
        count: usize,
    }
    let mut outermost_bands: Vec<LayersInsideBand> = Vec::new();
    let mut bands_inside_other_bands: Vec<BandIndex> = Vec::new();
    for (position, bands_around) in composited_bands_around_layers_innermost_first.iter().enumerate() {
        let Some((&outermost, inside_outermost)) = bands_around.split_last() else {
            continue;
        };
        bands_inside_other_bands.extend(inside_outermost);
        match outermost_bands.iter_mut().find(|layers| layers.band_index == outermost) {
            Some(layers) => {
                layers.last_position = position;
                layers.count += 1;
            }
            None => outermost_bands.push(LayersInsideBand {
                band_index: outermost,
                first_position: position,
                last_position: position,
                count: 1,
            }),
        }
    }
    outermost_bands
        .into_iter()
        .filter(|layers| !bands_inside_other_bands.contains(&layers.band_index))
        .filter(|layers| layers.last_position - layers.first_position + 1 == layers.count)
        .filter(|layers| layers.first_position > 0)
        .map(|layers| (layers.band_index, layers.first_position))
        .collect()
}

/// The effects of the frame whose filtered backdrop can be kept: those the frame composites, in the pixels of the
/// raster, around layers it composites one after another with no other effect entered, and that filter a backdrop
/// within a rect the frame knows. None of them is kept yet: `KeptBackdropsOf::note_frame` tells which are.
pub(super) fn backdrops_of_frame(
    layer_update: &LayerUpdate,
    backdrop_reads: &[BackdropReadOfFrame],
    frame: FrameUnderBackdrops,
    is_hidden: impl Fn(&LayerIdentity) -> bool,
) -> Vec<BackdropOfFrame> {
    let painted = &layer_update.layers;
    if backdrop_reads.is_empty() || painted.raster_to_frame.is_some() || !filtered_backdrops_are_kept() {
        return Vec::new();
    }
    let stack = &painted.stack;
    let bands_around_layers: Vec<Vec<BandIndex>> = painted
        .compositing_of_layers
        .iter()
        .map(|compositing| {
            stack
                .composited_bands_around_layer_innermost_first(compositing.layer_index)
                .collect()
        })
        .collect();
    // What an effect reads is one read reach for every band of its node, which the damage of a frame grows over
    // unless the frame keeps the backdrop of each. So only the backdrop of a node of one band is kept.
    let node_has_one_band = |band_index: BandIndex| {
        let node_index = stack.bands[band_index.0].placement_node_index;
        bands_around_layers
            .iter()
            .flatten()
            .all(|&other| other == band_index || stack.bands[other.0].placement_node_index != node_index)
    };
    bands_entered_once_outside_every_other_band(&bands_around_layers)
        .into_iter()
        .filter(|&(band_index, _)| node_has_one_band(band_index))
        .filter_map(|(band_index, first_position_inside)| {
            let band = &stack.bands[band_index.0];
            let read = backdrop_reads
                .iter()
                .find(|read| read.placement_node_index == band.placement_node_index)?;
            let read_reach_in_frame = layer_update.read_reaches_of_composited_effects_in_frame[read.read_reach_index];
            if read_reach_in_frame.is_empty() || !frame.rect_of_raster_shown.contains_rect(read_reach_in_frame) {
                return None;
            }
            Some(BackdropOfFrame {
                band_index,
                identity: (
                    stack.nodes[band.placement_node_index.0].identity,
                    band.band_ordinal_in_node,
                ),
                read_reach_in_frame,
                read_reach_index: read.read_reach_index,
                content_hash: content_hash_of_backdrop(
                    layer_update,
                    band_index,
                    &painted.compositing_of_layers[..first_position_inside],
                    read_reach_in_frame,
                    frame,
                    &is_hidden,
                ),
                is_kept: false,
                stayed_since_frame_before: false,
            })
        })
        .collect()
}

/// Writes which effect the band is of, what the effect is and does in its space, and where the frame composites it:
/// through which transform of its space, and within which composite clip.
pub(super) fn write_effect_of_band_in_frame(
    hasher: &mut HasherOfSurfaceContent,
    layer_update: &LayerUpdate,
    band_index: BandIndex,
) {
    let painted = &layer_update.layers;
    let stack = &painted.stack;
    let band = &stack.bands[band_index.0];
    let node = &stack.nodes[band.placement_node_index.0];
    hasher.write((node.identity, band.band_ordinal_in_node));
    hasher.write(painted.content_hash_by_composited_node.get(&node.identity));
    hasher.write_space_to_frame(layer_update.spaces_to_frame[node.raster_space_index.0]);
    hasher.write_rect_in_raster(
        stack.composite_clip_of_node_in_viewport(band.placement_node_index, &layer_update.composite_offsets),
    );
}

/// Writes the rounded clips the frame composites the effect of the band within.
pub(super) fn write_rounded_clips_of_band_in_frame(
    hasher: &mut HasherOfSurfaceContent,
    layer_update: &LayerUpdate,
    band_index: BandIndex,
) {
    let stack = &layer_update.layers.stack;
    let node_of_effect = stack.bands[band_index.0].placement_node_index;
    for (rounded_clip_rect, corner_radii) in
        stack.rounded_composite_clips_of_node_in_viewport(node_of_effect, &layer_update.composite_offsets)
    {
        hasher.write((rounded_clip_rect, corner_radii));
    }
}

/// A hash of what the pixels of `read_reach_in_frame` hold once a frame has entered the effect of the band: how the
/// effect filters its backdrop and where, and of each layer the frame composites below the effect and that can show
/// in what the effect reads, where it is composited, the effects it is composited inside, and the tiles it shows there
/// or what its records draw. What other composited effects read of what the effect reads counts as read by the effect.
pub(super) fn content_hash_of_backdrop(
    layer_update: &LayerUpdate,
    band_index: BandIndex,
    layers_composited_below: &[LayerCompositingInFrame],
    read_reach_in_frame: IntRect,
    frame: FrameUnderBackdrops,
    is_hidden: &impl Fn(&LayerIdentity) -> bool,
) -> u64 {
    let painted = &layer_update.layers;
    let stack = &painted.stack;
    let (composite_offsets, spaces_to_frame) = (&layer_update.composite_offsets, &layer_update.spaces_to_frame);
    let mut hasher = HasherOfSurfaceContent::of_surface_holding_from(IntPoint::default());
    hasher.write((
        frame.rect_of_raster_shown,
        frame.surface_clear_color,
        frame.root_group_color,
        layer_update.frame_allows_lcd_text,
        read_reach_in_frame,
    ));
    write_effect_of_band_in_frame(&mut hasher, layer_update, band_index);
    write_rounded_clips_of_band_in_frame(&mut hasher, layer_update, band_index);

    let read_through_other_effects =
        layer_update.damage_grown_over_all_that_composited_effects_read(read_reach_in_frame);
    for compositing in layers_composited_below {
        let is_composited = compositing.is_held_by_frame() && !is_hidden(&compositing.identity);
        hasher.write((compositing.identity, is_composited));
        if !is_composited {
            continue;
        }
        let layer_index = compositing.layer_index;
        // A filter the layer is composited inside spreads what the layer shows as far as it reads.
        let read_of_layer = inflated(
            read_through_other_effects,
            layer_update.composited_filter_read_reach_by_layer[layer_index.0],
        );
        // An effect below is composited wherever its node reaches, whatever the layers inside it show there.
        for band_around in stack.composited_bands_around_layer_innermost_first(layer_index) {
            let node_reach_in_frame = rect_in_frame_of_node_reach(
                stack,
                stack.bands[band_around.0].placement_node_index,
                composite_offsets,
                spaces_to_frame,
                frame.rect_of_raster_shown,
            );
            if !node_reach_in_frame.intersected(read_of_layer).is_empty() {
                write_effect_of_band_in_frame(&mut hasher, layer_update, band_around);
            }
        }
        let mut wrote_where_layer_is_composited = false;
        let mut write_where_layer_is_composited = |hasher: &mut HasherOfSurfaceContent| {
            if std::mem::replace(&mut wrote_where_layer_is_composited, true) {
                return;
            }
            hasher.write_space_to_frame(compositing.space_to_frame);
            hasher.write_rect_in_raster(compositing.composite_clip);
            for (rounded_clip_rect, corner_radii) in &compositing.rounded_composite_clips {
                hasher.write((rounded_clip_rect, corner_radii));
            }
        };
        match painted.media_replayed_by_identity.get(&compositing.identity) {
            Some(media_replayed) => {
                let reach = compositing.layer_in(stack).reach;
                if !compositing.rect_in_frame(reach, read_of_layer).is_empty() {
                    write_where_layer_is_composited(&mut hasher);
                    hasher.write((media_replayed.content_hash, media_replayed.reach_in_frame));
                }
            }
            None => {
                for tile in layer_update.shown_tiles_of_layer(layer_index) {
                    if compositing
                        .rect_in_frame(tile.part_of_cell_needed, read_of_layer)
                        .is_empty()
                    {
                        continue;
                    }
                    write_where_layer_is_composited(&mut hasher);
                    hasher.write((tile.coord, tile.content_hash, tile.part_of_cell_needed));
                }
            }
        }
    }
    hasher.finish()
}

/// The surfaces a context keeps of the filtered backdrops of the effects its frames composite.
pub(crate) type KeptBackdrops = KeptBackdropsOf<Rc<PaintingSurface>>;

pub(crate) struct KeptBackdropsOf<Surface> {
    by_identity: HashMap<KeptBackdropIdentity, KeptBackdrop<Surface>>,
}

impl<Surface> Default for KeptBackdropsOf<Surface> {
    fn default() -> Self {
        Self {
            by_identity: HashMap::new(),
        }
    }
}

struct KeptBackdrop<Surface> {
    /// None until a frame had a backdrop of the effect.
    content_hash_of_latest_frame: Option<u64>,
    /// The surface of the backdrop, which stays for the next backdrop of its size once what it holds is gone.
    surface: Option<(Surface, IntSize)>,
    /// The hash of the backdrop the surface holds, and what of the frame it holds at its top left. None once a frame
    /// had another backdrop: the stores then hold that one, and may no longer hold this one where it is asked for
    /// again.
    held: Option<(u64, IntRect)>,
}

impl<Surface> KeptBackdropsOf<Surface> {
    /// Takes in the backdrops of a frame, in place of those of the frame before: tells of each whether a surface holds
    /// it and whether the frame before had it, lets go of what the surfaces hold of other backdrops, and of the
    /// surfaces of effects whose backdrop the frame cannot keep.
    pub(super) fn note_frame(&mut self, backdrops: &mut [BackdropOfFrame]) {
        self.by_identity
            .retain(|identity, _| backdrops.iter().any(|backdrop| backdrop.identity == *identity));
        for backdrop in backdrops {
            let kept = self.by_identity.entry(backdrop.identity).or_insert(KeptBackdrop {
                content_hash_of_latest_frame: None,
                surface: None,
                held: None,
            });
            backdrop.stayed_since_frame_before = kept.content_hash_of_latest_frame == Some(backdrop.content_hash);
            kept.content_hash_of_latest_frame = Some(backdrop.content_hash);
            if kept.held != Some((backdrop.content_hash, backdrop.read_reach_in_frame)) {
                kept.held = None;
            }
            backdrop.is_kept = kept.held.is_some() && kept.surface.is_some();
        }
    }

    /// The surface that holds the filtered backdrop of the frame, where one does.
    pub(super) fn surface_holding(&self, backdrop: &BackdropOfFrame) -> Option<&Surface> {
        let kept = self.by_identity.get(&backdrop.identity)?;
        if kept.held != Some((backdrop.content_hash, backdrop.read_reach_in_frame)) {
            return None;
        }
        kept.surface.as_ref().map(|(surface, _)| surface)
    }

    /// A surface of the effect that holds nothing a frame needs and is as large as the backdrop.
    pub(super) fn spare_surface_for(&self, backdrop: &BackdropOfFrame) -> Option<&Surface> {
        let kept = self.by_identity.get(&backdrop.identity)?;
        match &kept.surface {
            Some((surface, size)) if kept.held.is_none() && *size == size_of(backdrop.read_reach_in_frame) => {
                Some(surface)
            }
            _ => None,
        }
    }

    /// Whether the context can keep the backdrop besides those of the other effects, without its surfaces holding
    /// more than `most_pixels`.
    pub(super) fn can_keep(&self, backdrop: &BackdropOfFrame, most_pixels: u64) -> bool {
        let pixels_of = |size: IntSize| size.width.max(0) as u64 * size.height.max(0) as u64;
        let pixels_of_other_effects: u64 = self
            .by_identity
            .iter()
            .filter(|(identity, _)| **identity != backdrop.identity)
            .filter_map(|(_, kept)| kept.surface.as_ref())
            .map(|(_, size)| pixels_of(*size))
            .sum();
        pixels_of_other_effects + pixels_of(size_of(backdrop.read_reach_in_frame)) <= most_pixels
    }

    /// Takes in `surface`, which now holds the filtered backdrop of the frame that noted `backdrop`.
    pub(super) fn keep(&mut self, backdrop: &BackdropOfFrame, surface: Surface) {
        let Some(kept) = self.by_identity.get_mut(&backdrop.identity) else {
            return;
        };
        kept.surface = Some((surface, size_of(backdrop.read_reach_in_frame)));
        kept.held = Some((backdrop.content_hash, backdrop.read_reach_in_frame));
    }
}

/// What a pass over the layers of a frame does with the filtered backdrops of its effects.
pub(super) struct BackdropsOfPass<'a> {
    /// The backdrops the pass can keep or enter over, which are none for a pass that filters every backdrop anew.
    pub(super) backdrops: &'a [BackdropOfFrame],
    /// Whether the pass enters effects over the backdrops kept, or filters each anew.
    pub(super) enters_over_kept: bool,
    /// How many pixels the surfaces of the context may hold of backdrops.
    pub(super) most_pixels_kept: u64,
    /// The backdrops the pass kept, each with the surface that holds it.
    pub(super) kept_by_pass: Vec<(BackdropOfFrame, Rc<PaintingSurface>)>,
}

impl BackdropsOfPass<'_> {
    /// A pass that filters every backdrop anew and keeps none.
    pub(super) fn none() -> Self {
        Self {
            backdrops: &[],
            enters_over_kept: false,
            most_pixels_kept: 0,
            kept_by_pass: Vec::new(),
        }
    }

    pub(super) fn of_band(&self, band_index: BandIndex) -> Option<&BackdropOfFrame> {
        self.backdrops.iter().find(|backdrop| backdrop.band_index == band_index)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn backdrop(content_hash: u64) -> BackdropOfFrame {
        BackdropOfFrame {
            band_index: BandIndex(1),
            identity: (PlacementNodeIdentity(7), 0),
            read_reach_in_frame: IntRect::new(0, 0, 800, 76),
            read_reach_index: 0,
            content_hash,
            is_kept: false,
            stayed_since_frame_before: false,
        }
    }

    // The backdrop a frame has, as the context tells of it once it has taken in the frame.
    fn noted(kept: &mut KeptBackdropsOf<u32>, backdrop: BackdropOfFrame) -> BackdropOfFrame {
        let mut backdrops = [backdrop];
        kept.note_frame(&mut backdrops);
        backdrops[0]
    }

    #[test]
    fn a_band_is_entered_once_outside_every_other_where_its_layers_follow_one_another_under_no_other_band() {
        let (frosted, inner, split, around_base) = (BandIndex(1), BandIndex(2), BandIndex(3), BandIndex(4));
        // The base layer, a layer below the bar, the bar and two layers inside it, and a layer above.
        let bar_with_two_layers_inside = [vec![], vec![], vec![frosted], vec![frosted], vec![frosted], vec![]];
        assert_eq!(
            bands_entered_once_outside_every_other_band(&bar_with_two_layers_inside),
            [(frosted, 2)]
        );
        // A band inside another is entered with the layer of the other open.
        let band_inside_another = [vec![], vec![frosted], vec![inner, frosted]];
        assert_eq!(
            bands_entered_once_outside_every_other_band(&band_inside_another),
            [(frosted, 1)]
        );
        // A band left for a layer outside it is entered again, and filters what it drew before with its backdrop.
        let band_entered_twice = [vec![], vec![split], vec![], vec![split]];
        assert!(bands_entered_once_outside_every_other_band(&band_entered_twice).is_empty());
        // The base layer is composited before any band is entered.
        let band_around_base_layer = [vec![around_base], vec![around_base]];
        assert!(bands_entered_once_outside_every_other_band(&band_around_base_layer).is_empty());
    }

    #[test]
    fn a_backdrop_is_kept_from_the_frame_that_keeps_it_until_a_frame_has_another() {
        let mut kept = KeptBackdropsOf::<u32>::default();
        // No frame before had the backdrop of the first frame, so the frame after may well have another.
        let first = noted(&mut kept, backdrop(1));
        assert!(!first.is_kept && !first.stayed_since_frame_before);
        let second = noted(&mut kept, backdrop(1));
        assert!(!second.is_kept && second.stayed_since_frame_before);
        assert_eq!(kept.surface_holding(&second), None);
        assert_eq!(kept.spare_surface_for(&second), None);

        kept.keep(&second, 40);
        assert_eq!(kept.surface_holding(&second), Some(&40));
        let third = noted(&mut kept, backdrop(1));
        assert!(third.is_kept && third.stayed_since_frame_before);
        assert_eq!(kept.surface_holding(&third), Some(&40));
        assert_eq!(kept.spare_surface_for(&third), None);
    }

    // Something below a frosted bar changes for one frame and changes back. The stores hold the bar as the frame
    // between drew it, except where the frames after repaint it: all of what the bar reads, as nothing is kept of it.
    #[test]
    fn a_backdrop_that_comes_back_after_another_is_not_kept() {
        let mut kept = KeptBackdropsOf::<u32>::default();
        noted(&mut kept, backdrop(1));
        let before = noted(&mut kept, backdrop(1));
        kept.keep(&before, 40);

        let between = noted(&mut kept, backdrop(2));
        assert!(!between.is_kept && !between.stayed_since_frame_before);
        assert_eq!(kept.surface_holding(&between), None);
        // The surface stays for the next backdrop of its size.
        assert_eq!(kept.spare_surface_for(&between), Some(&40));

        let back = noted(&mut kept, backdrop(1));
        assert!(!back.is_kept && !back.stayed_since_frame_before);
        assert_eq!(kept.surface_holding(&back), None);
        let still = noted(&mut kept, backdrop(1));
        assert!(!still.is_kept && still.stayed_since_frame_before);
    }

    #[test]
    fn a_backdrop_read_elsewhere_is_another_backdrop_and_needs_a_surface_of_its_size() {
        let mut kept = KeptBackdropsOf::<u32>::default();
        let before = noted(&mut kept, backdrop(1));
        kept.keep(&before, 40);
        let taller = BackdropOfFrame {
            read_reach_in_frame: IntRect::new(0, 0, 800, 100),
            ..backdrop(1)
        };
        let noted_taller = noted(&mut kept, taller);
        assert!(!noted_taller.is_kept);
        assert_eq!(kept.surface_holding(&noted_taller), None);
        assert_eq!(kept.spare_surface_for(&noted_taller), None);
    }

    #[test]
    fn the_surfaces_of_effects_a_frame_does_not_have_are_let_go() {
        let mut kept = KeptBackdropsOf::<u32>::default();
        let of_bar = noted(&mut kept, backdrop(1));
        kept.keep(&of_bar, 40);
        kept.note_frame(&mut []);
        let again = noted(&mut kept, backdrop(1));
        assert!(!again.is_kept && !again.stayed_since_frame_before);
        assert_eq!(kept.spare_surface_for(&again), None);
    }

    #[test]
    fn surfaces_hold_no_more_pixels_of_backdrops_than_they_may() {
        let mut kept = KeptBackdropsOf::<u32>::default();
        let of_bar = backdrop(1);
        let of_panel = BackdropOfFrame {
            band_index: BandIndex(2),
            identity: (PlacementNodeIdentity(8), 0),
            ..backdrop(5)
        };
        let pixels_of_one = 800 * 76;
        let mut backdrops = [of_bar, of_panel];
        kept.note_frame(&mut backdrops);
        assert!(kept.can_keep(&backdrops[0], pixels_of_one));
        kept.keep(&backdrops[0], 40);
        // What the surface of an effect holds already is not counted against keeping its backdrop anew.
        assert!(kept.can_keep(&backdrops[0], pixels_of_one));
        assert!(!kept.can_keep(&backdrops[1], pixels_of_one));
        assert!(kept.can_keep(&backdrops[1], 2 * pixels_of_one));
    }

    #[test]
    fn no_backdrop_is_kept_where_the_environment_asks_for_every_backdrop_to_be_filtered_anew() {
        assert!(filtered_backdrops_are_kept());
        NO_FILTERED_BACKDROP_IS_KEPT_ON_THIS_THREAD.set(true);
        let are_kept = filtered_backdrops_are_kept();
        NO_FILTERED_BACKDROP_IS_KEPT_ON_THIS_THREAD.set(false);
        assert!(!are_kept);
    }
}
