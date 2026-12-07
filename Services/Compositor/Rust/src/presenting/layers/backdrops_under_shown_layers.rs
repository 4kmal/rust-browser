/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

//! The backdrops a frame filters under layers the window server shows.
//!
//! A window server that filters nothing below its layers cannot composite an effect with a backdrop filter by itself.
//! A frame that held every layer inside such an effect painted and presented its store whenever one of them moved or
//! changed, as an animation in a frosted bar does in every frame.
//!
//! Where compositing the layers of a frame filters the backdrop straight onto the frame's surface (LibCompositing's
//! `frame_filters_backdrop_of_effect_onto_its_surface`), what the effect holds goes over the filtered backdrop as it
//! is, whoever composites it. So the frame holds all that is below the effect and filters the backdrop into its store
//! with nothing of the effect over it, and the window server shows the layers inside the effect over the store, within
//! the clips the effect is entered within. A frame in which only those layers move or change then draws nothing.
//! `LayerStack::layers_the_window_server_shows` tells which layers the frame holds for that, and the placement of the
//! effect (`WindowServerPlacementOfEffect::frame_filters_backdrop`) which effects it is done for: those inside no
//! other composited effect, entered once. Where the window server does not smooth the corners of a rounded clip as
//! the painter does (`WindowServerCompositing::smooths_rounded_clips`), the frame goes on compositing what one cuts.

use super::LayerUpdate;
use super::kept_backdrops::{
    BackdropReadOfFrame, KeptBackdropIdentity, write_effect_of_band_in_frame, write_rounded_clips_of_band_in_frame,
};
use super::precomposited_effects::HasherOfSurfaceContent;
use libcompositing_rust::display_list::layers::{BandIndex, LayerIdentity};
use libgfx_rust::{IntPoint, IntRect};

/// Whether frames filter backdrops under layers the window server shows. With LADYBIRD_BACKDROP_FILTER_LAYERS=held in
/// the environment a frame holds every layer inside an effect whose backdrop filter the window server cannot apply,
/// as before: for comparing how a page runs and looks either way.
pub(super) fn frames_filter_backdrops_under_shown_layers() -> bool {
    #[cfg(test)]
    if FRAMES_HOLD_LAYERS_INSIDE_BACKDROP_FILTERS_ON_THIS_THREAD.get() {
        return false;
    }
    static FRAMES_HOLD_LAYERS: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    !*FRAMES_HOLD_LAYERS.get_or_init(|| {
        std::env::var("LADYBIRD_BACKDROP_FILTER_LAYERS").is_ok_and(|value| value.eq_ignore_ascii_case("held"))
    })
}

#[cfg(test)]
thread_local! {
    // What the environment variable asks for, for the frames a test works out on its own thread.
    static FRAMES_HOLD_LAYERS_INSIDE_BACKDROP_FILTERS_ON_THIS_THREAD: std::cell::Cell<bool> =
        const { std::cell::Cell::new(false) };
}

/// A composited effect whose backdrop a frame filters into what it holds, while the window server shows layers of the
/// frame inside the effect over that.
#[derive(Clone, Copy, Debug, PartialEq)]
pub(crate) struct BackdropUnderShownLayers {
    /// The band of the effect in the stack the frame draws with.
    pub(super) band_index: BandIndex,
    pub(super) identity: KeptBackdropIdentity,
    /// Where the first layer inside the effect is among the layers the frame composites, which is above the base
    /// layer. All that the frame composites below the effect comes before it.
    pub(super) position_of_first_layer_inside: usize,
    /// What the effect reads and draws of the frame, which is where the store holds the filtered backdrop.
    pub(super) read_reach_in_frame: IntRect,
    /// Of what the effect is and where the frame composites it, whatever is composited below it.
    pub(super) hash_of_effect_in_frame: u64,
}

/// Of the bands around the layers of a frame, those with a layer inside that the window server shows, each with the
/// position of the first layer inside it. `layers` tells of each layer of the frame, from the base layer up, the bands
/// around it and whether the window server shows it.
fn bands_with_layer_window_server_shows(layers: &[(Vec<BandIndex>, bool)]) -> Vec<(BandIndex, usize)> {
    struct LayersInsideBand {
        band_index: BandIndex,
        first_position: usize,
        window_server_shows_one: bool,
    }
    let mut bands: Vec<LayersInsideBand> = Vec::new();
    for (position, (bands_around, window_server_shows_layer)) in layers.iter().enumerate() {
        for &band_index in bands_around {
            match bands.iter_mut().find(|band| band.band_index == band_index) {
                Some(band) => band.window_server_shows_one |= *window_server_shows_layer,
                None => bands.push(LayersInsideBand {
                    band_index,
                    first_position: position,
                    window_server_shows_one: *window_server_shows_layer,
                }),
            }
        }
    }
    bands
        .into_iter()
        .filter(|band| band.window_server_shows_one)
        .map(|band| (band.band_index, band.first_position))
        .collect()
}

/// The effects whose backdrop the frame filters under layers the window server shows: those the window server
/// composites around layers it is given while the frame filters their backdrop, with a layer inside that the window
/// server shows and that is not hidden from view.
pub(super) fn backdrops_under_shown_layers_of_frame(
    layer_update: &LayerUpdate,
    backdrop_reads: &[BackdropReadOfFrame],
    rect_of_raster_shown: IntRect,
    is_hidden: impl Fn(&LayerIdentity) -> bool,
) -> Vec<BackdropUnderShownLayers> {
    let painted = &layer_update.layers;
    let stack = &painted.stack;
    let placements = &painted.window_server_placements_of_effects;
    let frame_filters_backdrop_of_band = |band_index: &BandIndex| {
        placements.frame_filters_backdrop_of_effect_of_node(stack.bands[band_index.0].placement_node_index)
    };
    if !stack
        .composited_effects
        .iter()
        .any(|composited| placements.frame_filters_backdrop_of_effect_of_node(composited.placement_node_index))
    {
        return Vec::new();
    }
    let layers: Vec<(Vec<BandIndex>, bool)> = painted
        .compositing_of_layers
        .iter()
        .map(|compositing| {
            let bands_whose_backdrop_frame_filters = stack
                .composited_bands_around_layer_innermost_first(compositing.layer_index)
                .filter(frame_filters_backdrop_of_band)
                .collect();
            let window_server_shows_layer = !compositing.is_held_by_frame() && !is_hidden(&compositing.identity);
            (bands_whose_backdrop_frame_filters, window_server_shows_layer)
        })
        .collect();
    bands_with_layer_window_server_shows(&layers)
        .into_iter()
        .map(|(band_index, position_of_first_layer_inside)| {
            let band = &stack.bands[band_index.0];
            // A filter whose reach the frame does not know can read anything the frame shows.
            let read_reach_in_frame = backdrop_reads
                .iter()
                .find(|read| read.placement_node_index == band.placement_node_index)
                .map_or(rect_of_raster_shown, |read| {
                    layer_update.read_reaches_of_composited_effects_in_frame[read.read_reach_index]
                });
            let mut hasher = HasherOfSurfaceContent::of_surface_holding_from(IntPoint::default());
            write_effect_of_band_in_frame(&mut hasher, layer_update, band_index);
            write_rounded_clips_of_band_in_frame(&mut hasher, layer_update, band_index);
            BackdropUnderShownLayers {
                band_index,
                identity: (
                    stack.nodes[band.placement_node_index.0].identity,
                    band.band_ordinal_in_node,
                ),
                position_of_first_layer_inside,
                read_reach_in_frame,
                hash_of_effect_in_frame: hasher.finish(),
            }
        })
        .collect()
}

/// Where a frame must repaint what it holds as it filters another backdrop under shown layers than the latest frame
/// did, or the same one elsewhere: what each such effect read and reads. The window server moves the layers inside
/// such an effect, which damages nothing the frame holds, so nothing else tells that the effect itself moved or
/// changed.
pub(super) fn stale_rect_of_backdrops_under_shown_layers(
    of_latest_frame: &[BackdropUnderShownLayers],
    of_frame: &[BackdropUnderShownLayers],
) -> IntRect {
    let mut stale_rect = IntRect::default();
    for backdrop in of_frame {
        let latest = of_latest_frame
            .iter()
            .find(|latest| latest.identity == backdrop.identity);
        let is_filtered_as_in_latest_frame = latest.is_some_and(|latest| {
            latest.read_reach_in_frame == backdrop.read_reach_in_frame
                && latest.hash_of_effect_in_frame == backdrop.hash_of_effect_in_frame
        });
        if is_filtered_as_in_latest_frame {
            continue;
        }
        stale_rect = stale_rect
            .united(backdrop.read_reach_in_frame)
            .united(latest.map_or(IntRect::default(), |latest| latest.read_reach_in_frame));
    }
    for latest in of_latest_frame {
        if !of_frame.iter().any(|backdrop| backdrop.identity == latest.identity) {
            stale_rect = stale_rect.united(latest.read_reach_in_frame);
        }
    }
    stale_rect
}

/// What a pass over the layers of a frame composites, inside the bands of the effects it enters for it.
#[derive(Clone, Copy, Debug, PartialEq)]
pub(super) enum CompositedOfLayers<Layer> {
    Layer(Layer),
    /// Nothing but the filtered backdrop of the effect entered, whose layers the window server shows.
    BackdropOfEffectAlone,
}

/// What a pass composites of the layers of a frame above the base layer, bottom to top, each with the bands it is
/// composited inside, innermost first. `layers` tells of each of those layers its position among the layers of the
/// frame and whether the pass composites it, and `bands_entered_around` the bands around a layer it composites. The
/// backdrop of each of `backdrops_filtered_with_nothing_inside`, effects the pass composites no layer inside, goes
/// where the first layer inside the effect would: above all that is composited below the effect. Such an effect is
/// inside no other composited effect, so its band is the only one entered for it.
pub(super) fn composited_of_pass<Layer: Copy>(
    layers: impl IntoIterator<Item = (usize, Layer, bool)>,
    bands_entered_around: impl Fn(Layer) -> Vec<BandIndex>,
    backdrops_filtered_with_nothing_inside: &[&BackdropUnderShownLayers],
) -> Vec<(CompositedOfLayers<Layer>, Vec<BandIndex>)> {
    let mut composited = Vec::new();
    for (position, layer, pass_composites_layer) in layers {
        if let Some(backdrop) = backdrops_filtered_with_nothing_inside
            .iter()
            .find(|backdrop| backdrop.position_of_first_layer_inside == position)
        {
            composited.push((CompositedOfLayers::BackdropOfEffectAlone, vec![backdrop.band_index]));
        }
        if pass_composites_layer {
            composited.push((CompositedOfLayers::Layer(layer), bands_entered_around(layer)));
        }
    }
    composited
}

#[cfg(test)]
mod tests {
    use super::super::{CompositionStep, walk_composition};
    use super::*;
    use libcompositing_rust::display_list::layers::PlacementNodeIdentity;

    const BAR: BandIndex = BandIndex(3);
    const FADE_INSIDE_BAR: BandIndex = BandIndex(4);
    const READ_OF_BAR: IntRect = IntRect::new(0, 0, 800, 76);

    fn backdrop_of_bar(read_reach_in_frame: IntRect, hash_of_effect_in_frame: u64) -> BackdropUnderShownLayers {
        BackdropUnderShownLayers {
            band_index: BAR,
            identity: (PlacementNodeIdentity(7), 0),
            position_of_first_layer_inside: 2,
            read_reach_in_frame,
            hash_of_effect_in_frame,
        }
    }

    // A page, a frosted bar with a background and a spinner that fades, and a button painted after the bar.
    #[test]
    fn the_frame_filters_the_backdrop_of_an_effect_with_a_layer_the_window_server_shows() {
        let page = (vec![], false);
        let background_of_bar = |shown: bool| (vec![BAR], shown);
        let spinner = |shown: bool| (vec![FADE_INSIDE_BAR, BAR], shown);
        let button = (vec![], true);
        assert_eq!(
            bands_with_layer_window_server_shows(&[
                page.clone(),
                (vec![], false),
                background_of_bar(true),
                spinner(true),
                button.clone()
            ]),
            [(BAR, 2), (FADE_INSIDE_BAR, 3)]
        );
        // One layer the window server shows is enough, as where the other is hidden from view.
        assert_eq!(
            bands_with_layer_window_server_shows(&[page.clone(), background_of_bar(false), spinner(true)]),
            [(BAR, 1), (FADE_INSIDE_BAR, 2)]
        );
        // The frame composites the effect around the layers inside it where it holds them all.
        assert!(
            bands_with_layer_window_server_shows(&[page, background_of_bar(false), spinner(false), button]).is_empty()
        );
    }

    #[test]
    fn a_backdrop_under_shown_layers_goes_stale_where_its_effect_moves_or_changes() {
        let backdrop = backdrop_of_bar(READ_OF_BAR, 1);
        assert_eq!(
            stale_rect_of_backdrops_under_shown_layers(&[backdrop], &[backdrop]),
            IntRect::default()
        );
        // The bar slides down: the store holds its backdrop where it was, and lacks it where it is.
        let read_of_bar_farther_down = READ_OF_BAR.translated(0, 100);
        assert_eq!(
            stale_rect_of_backdrops_under_shown_layers(&[backdrop], &[backdrop_of_bar(read_of_bar_farther_down, 2)]),
            READ_OF_BAR.united(read_of_bar_farther_down)
        );
        // The bar blurs more, or within another clip, where it is.
        assert_eq!(
            stale_rect_of_backdrops_under_shown_layers(&[backdrop], &[backdrop_of_bar(READ_OF_BAR, 2)]),
            READ_OF_BAR
        );
        // The frame before filtered no backdrop under shown layers, or another one.
        assert_eq!(
            stale_rect_of_backdrops_under_shown_layers(&[], &[backdrop]),
            READ_OF_BAR
        );
        assert_eq!(
            stale_rect_of_backdrops_under_shown_layers(&[backdrop], &[]),
            READ_OF_BAR
        );
        let panel = BackdropUnderShownLayers {
            identity: (PlacementNodeIdentity(9), 0),
            read_reach_in_frame: IntRect::new(0, 300, 400, 100),
            ..backdrop
        };
        assert_eq!(
            stale_rect_of_backdrops_under_shown_layers(&[backdrop], &[panel]),
            READ_OF_BAR.united(panel.read_reach_in_frame)
        );
    }

    // What a pass does, in order: `E3` enters band 3, `L` leaves the innermost band, a number composites that layer,
    // and `B` composites nothing, for the backdrop the band just entered filtered.
    fn steps_of_pass(
        layers: &[(usize, bool, Vec<BandIndex>)],
        backdrops_filtered_with_nothing_inside: &[&BackdropUnderShownLayers],
    ) -> Vec<String> {
        let composited = composited_of_pass(
            layers
                .iter()
                .map(|(position, pass_composites_layer, _)| (*position, *position, *pass_composites_layer)),
            |position| {
                let (_, _, bands_around) = layers
                    .iter()
                    .find(|(position_of_layer, _, _)| *position_of_layer == position)
                    .expect("the pass asks for the bands of a layer it was given");
                bands_around.clone()
            },
            backdrops_filtered_with_nothing_inside,
        );
        let mut steps = Vec::new();
        walk_composition(composited, |step| {
            steps.push(match step {
                CompositionStep::EnterBandOfCompositedEffect(band_index) => format!("E{}", band_index.0),
                CompositionStep::LeaveInnermostBandEntered => "L".to_string(),
                CompositionStep::Composite(CompositedOfLayers::Layer(position)) => position.to_string(),
                CompositionStep::Composite(CompositedOfLayers::BackdropOfEffectAlone) => "B".to_string(),
            });
        });
        steps
    }

    // The layers of a frame above its base layer: a card of the page at 1, the background of the bar at 2 and its
    // spinner at 3, both inside the bar, and a button painted after the bar at 4.
    #[test]
    fn a_pass_filters_the_backdrop_of_an_effect_it_composites_no_layer_inside_above_all_that_is_below_the_effect() {
        let layers = |held: [bool; 4]| {
            vec![
                (1, held[0], vec![]),
                (2, held[1], vec![BAR]),
                (3, held[2], vec![FADE_INSIDE_BAR, BAR]),
                (4, held[3], vec![]),
            ]
        };
        let backdrop = backdrop_of_bar(READ_OF_BAR, 1);
        // The window server shows the layers of the bar and the button: the frame composites the card, and then enters
        // the bar for its backdrop alone.
        assert_eq!(
            steps_of_pass(&layers([true, false, false, false]), &[&backdrop]),
            ["1", "E3", "B", "L"]
        );
        // A layer the frame holds above the bar goes over the filtered backdrop, outside the bar.
        assert_eq!(
            steps_of_pass(&layers([true, false, false, true]), &[&backdrop]),
            ["1", "E3", "B", "L", "4"]
        );
        // The frame holds every layer: each effect is entered around the layers inside it, as before.
        assert_eq!(
            steps_of_pass(&layers([true, true, true, true]), &[]),
            ["1", "E3", "2", "E4", "3", "L", "L", "4"]
        );
    }

    #[test]
    fn frames_hold_the_layers_inside_backdrop_filters_where_the_environment_asks_for_it() {
        assert!(frames_filter_backdrops_under_shown_layers());
        FRAMES_HOLD_LAYERS_INSIDE_BACKDROP_FILTERS_ON_THIS_THREAD.set(true);
        assert!(!frames_filter_backdrops_under_shown_layers());
        FRAMES_HOLD_LAYERS_INSIDE_BACKDROP_FILTERS_ON_THIS_THREAD.set(false);
    }
}
