/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

//! A log of how a page's frames come about, for finding where frames are lost while something moves.
//!
//! Once a second, for each context that a tick of its display wanted a frame of: how many ticks came, how many wanted
//! a frame, how many of them while an animation of the compositor's own ran (a wheel scroll, a fling), how many frames
//! were painted, how many tiles were rastered for them, how many ticks were held back because the GPU had not finished
//! the frame before, how long the painting took, how long the GPU took from there, and how many display lists came
//! from the page meanwhile, and how many visual context trees without one.
//!
//! And for each plan of layers a frame takes into use: which of the nodes the compositor animates the plan gives no
//! layers of their own, and why, where that is not what the plan before said. Content of such a node stays in the tiles
//! of the layer around it, which are rastered anew for every frame it moves in.

use libcompositing_rust::display_list::layers::planning::BEGINNING_OF_LINE_OF_ANIMATION_WITHOUT_LAYER;
use std::collections::HashMap;
use std::time::{Duration, Instant};

/// LADYBIRD_FRAME_LOG=1 turns the log on.
pub fn is_wanted() -> bool {
    std::env::var_os("LADYBIRD_FRAME_LOG").is_some_and(|value| !value.is_empty() && value != "0")
}

#[derive(Default)]
pub struct FramePaceLog {
    seconds: HashMap<u64, Second>,
    // By the token of a frame: its context, and when it went to the GPU.
    frames_with_the_gpu: HashMap<u64, (u64, Instant)>,
    // By context: what the plan it took into use last tells of animations without layers.
    animations_without_layers: HashMap<u64, Vec<String>>,
}

/// What painting a frame took.
#[derive(Clone, Copy, Debug, Default)]
pub struct PaintingOfFrame {
    pub took: Duration,
    pub tiles_rastered: u64,
    /// How many of them took the place of other content that their layer held there: what a scroll alone does not
    /// bring, and content that changes where it is does.
    pub tiles_rastered_in_place_of_other_content: u64,
    pub took_plan_of_layers_into_use: bool,
}

struct Second {
    began: Instant,
    ticks: u32,
    ticks_that_wanted_a_frame: u32,
    of_them_while_animating: u32,
    ticks_held_back: u32,
    painting: Vec<Duration>,
    tiles_rastered: u64,
    tiles_rastered_in_place_of_other_content: u64,
    frames_that_rastered: u32,
    frames_with_new_plan_of_layers: u32,
    gpu: Vec<Duration>,
    display_lists: u32,
    trees_alone: u32,
}

impl Second {
    fn beginning(at: Instant) -> Self {
        Self {
            began: at,
            ticks: 0,
            ticks_that_wanted_a_frame: 0,
            of_them_while_animating: 0,
            ticks_held_back: 0,
            painting: Vec::new(),
            tiles_rastered: 0,
            tiles_rastered_in_place_of_other_content: 0,
            frames_that_rastered: 0,
            frames_with_new_plan_of_layers: 0,
            gpu: Vec::new(),
            display_lists: 0,
            trees_alone: 0,
        }
    }

    fn has_anything(&self) -> bool {
        self.ticks_that_wanted_a_frame > 0 || !self.painting.is_empty()
    }

    fn line(&mut self, context_id: u64, until: Instant) -> String {
        format!(
            "Compositor: frames of context {context_id} in {:.2} s: {} ticks, {} wanted a frame ({} while animating), \
             {} painted, {} held back by the frame before; {} tiles rastered in {} frames ({} of them in place of \
             other content), {} frames with a new plan of layers; painting {}; GPU {}; {} display lists, {} trees \
             alone",
            until.saturating_duration_since(self.began).as_secs_f64(),
            self.ticks,
            self.ticks_that_wanted_a_frame,
            self.of_them_while_animating,
            self.painting.len(),
            self.ticks_held_back,
            self.tiles_rastered,
            self.frames_that_rastered,
            self.tiles_rastered_in_place_of_other_content,
            self.frames_with_new_plan_of_layers,
            spread_of(&mut self.painting),
            spread_of(&mut self.gpu),
            self.display_lists,
            self.trees_alone,
        )
    }
}

fn spread_of(times: &mut [Duration]) -> String {
    if times.is_empty() {
        return "of none".to_string();
    }
    times.sort_unstable();
    let milliseconds = |time: Duration| time.as_secs_f64() * 1000.0;
    format!(
        "median {:.1} ms, 99% {:.1}, longest {:.1}",
        milliseconds(times[times.len() / 2]),
        milliseconds(times[(times.len() * 99 / 100).min(times.len() - 1)]),
        milliseconds(times[times.len() - 1]),
    )
}

impl FramePaceLog {
    fn second_of(&mut self, context_id: u64, now: Instant) -> &mut Second {
        self.seconds.entry(context_id).or_insert_with(|| Second::beginning(now))
    }

    /// A tick of the context's display came. Gives the line of the second that ended with this tick, if one did and
    /// anything happened in it.
    pub fn tick_came(&mut self, context_id: u64, now: Instant) -> Option<String> {
        let second = self.second_of(context_id, now);
        let has_ended = now.saturating_duration_since(second.began) >= Duration::from_secs(1);
        let line = (has_ended && second.has_anything()).then(|| second.line(context_id, now));
        if has_ended {
            *second = Second::beginning(now);
        }
        second.ticks += 1;
        line
    }

    /// The tick had a frame of the context to paint.
    pub fn tick_wanted_a_frame(&mut self, context_id: u64, now: Instant, while_animating: bool, was_held_back: bool) {
        let second = self.second_of(context_id, now);
        second.ticks_that_wanted_a_frame += 1;
        second.of_them_while_animating += u32::from(while_animating);
        second.ticks_held_back += u32::from(was_held_back);
    }

    pub fn frame_was_painted(&mut self, context_id: u64, token: u64, painting: PaintingOfFrame, now: Instant) {
        let second = self.second_of(context_id, now);
        second.painting.push(painting.took);
        second.tiles_rastered += painting.tiles_rastered;
        second.tiles_rastered_in_place_of_other_content += painting.tiles_rastered_in_place_of_other_content;
        second.frames_that_rastered += u32::from(painting.tiles_rastered != 0);
        second.frames_with_new_plan_of_layers += u32::from(painting.took_plan_of_layers_into_use);
        self.frames_with_the_gpu.insert(token, (context_id, now));
    }

    /// A frame of the context took a plan of layers into use, which holds these note lines. Gives the lines to log:
    /// what the plan tells of animations without layers, where the plan the context took into use before did not tell
    /// the same.
    pub fn plan_of_layers_was_taken_into_use(&mut self, context_id: u64, note_lines: &[String]) -> Option<String> {
        let told_by_plan: Vec<String> = note_lines
            .iter()
            .filter_map(|line| line.strip_prefix(BEGINNING_OF_LINE_OF_ANIMATION_WITHOUT_LAYER))
            .map(str::to_owned)
            .collect();
        let told_before = self.animations_without_layers.entry(context_id).or_default();
        if *told_before == told_by_plan {
            return None;
        }
        let mut lines = if told_by_plan.is_empty() {
            format!(
                "Compositor: the plan of layers of context {context_id} now gives every animation layers of its own"
            )
        } else {
            format!(
                "Compositor: the plan of layers of context {context_id} gives no layers of their own to {} of the \
                 page's animations:",
                told_by_plan.len()
            )
        };
        for animation_and_why in &told_by_plan {
            lines.push_str("\nCompositor:     animated ");
            lines.push_str(animation_and_why);
        }
        *told_before = told_by_plan;
        Some(lines)
    }

    pub fn gpu_finished_frame(&mut self, token: u64, now: Instant) {
        if let Some((context_id, since)) = self.frames_with_the_gpu.remove(&token) {
            self.second_of(context_id, now)
                .gpu
                .push(now.saturating_duration_since(since));
        }
    }

    pub fn display_list_arrived(&mut self, context_id: u64, now: Instant) {
        self.second_of(context_id, now).display_lists += 1;
    }

    /// A visual context tree arrived for the display list the context holds.
    pub fn tree_alone_arrived(&mut self, context_id: u64, now: Instant) {
        self.second_of(context_id, now).trees_alone += 1;
    }

    pub fn context_was_removed(&mut self, context_id: u64) {
        self.seconds.remove(&context_id);
        self.animations_without_layers.remove(&context_id);
        self.frames_with_the_gpu
            .retain(|_, (context_of_frame, _)| *context_of_frame != context_id);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn after(start: Instant, milliseconds: u64) -> Instant {
        start + Duration::from_millis(milliseconds)
    }

    // Of every eight tiles a frame rasters, three take the place of other content.
    fn painting(milliseconds: u64, tiles_rastered: u64, took_plan_of_layers_into_use: bool) -> PaintingOfFrame {
        PaintingOfFrame {
            took: Duration::from_millis(milliseconds),
            tiles_rastered,
            tiles_rastered_in_place_of_other_content: tiles_rastered / 8 * 3,
            took_plan_of_layers_into_use,
        }
    }

    #[test]
    fn a_second_of_ticks_gives_one_line_with_what_happened_in_it() {
        let start = Instant::now();
        let mut log = FramePaceLog::default();
        // 200 ticks, 5 ms apart. Every other one wants a frame. Every fourth of those is held back; the others paint
        // for 1 ms and the GPU takes 3 ms more, but for one frame that it takes 30 ms over. Every tenth frame rasters
        // 8 tiles, and the first is drawn with a new plan of layers.
        for tick in 0..200u64 {
            let now = after(start, tick * 5);
            assert_eq!(log.tick_came(7, now), None);
            if tick % 2 == 1 {
                continue;
            }
            let was_held_back = tick % 8 == 6;
            log.tick_wanted_a_frame(7, now, tick < 100, was_held_back);
            if !was_held_back {
                log.frame_was_painted(7, tick, painting(1, if tick % 20 == 0 { 8 } else { 0 }, tick == 0), now);
                log.gpu_finished_frame(tick, now + Duration::from_millis(if tick == 8 { 30 } else { 3 }));
            }
        }
        log.display_list_arrived(7, after(start, 500));
        log.display_list_arrived(7, after(start, 600));
        log.tree_alone_arrived(7, after(start, 700));

        assert_eq!(
            log.tick_came(7, after(start, 1000)).as_deref(),
            Some(
                "Compositor: frames of context 7 in 1.00 s: 200 ticks, 100 wanted a frame (50 while animating), 75 \
                 painted, 25 held back by the frame before; 80 tiles rastered in 10 frames (30 of them in place of \
                 other content), 1 frames with a new plan of layers; painting median 1.0 ms, 99% 1.0, longest 1.0; GPU \
                 median 3.0 ms, 99% 30.0, longest 30.0; 2 display lists, 1 trees alone"
            )
        );
        // The tick that ended the second is the first of the next.
        log.tick_wanted_a_frame(7, after(start, 1000), false, false);
        let line = log.tick_came(7, after(start, 2000)).unwrap();
        assert!(line.contains("in 1.00 s: 1 ticks, 1 wanted a frame (0 while animating), 0 painted"));
    }

    #[test]
    fn contexts_are_told_apart_and_a_second_with_nothing_in_it_gives_no_line() {
        let start = Instant::now();
        let mut log = FramePaceLog::default();
        assert_eq!(log.tick_came(1, start), None);
        assert_eq!(log.tick_came(2, after(start, 100)), None);
        log.tick_wanted_a_frame(2, after(start, 100), true, true);

        // Ticks came for the first context, and none of them wanted a frame.
        assert_eq!(log.tick_came(1, after(start, 1500)), None);
        let line = log.tick_came(2, after(start, 1500)).unwrap();
        assert!(
            line.contains("context 2 in 1.40 s: 1 ticks, 1 wanted a frame (1 while animating), 0 painted, 1 held back")
        );
        assert!(line.contains("painting of none; GPU of none; 0 display lists, 0 trees alone"));
        // The second of the first context began anew at its last tick.
        log.tick_wanted_a_frame(1, after(start, 1600), false, false);
        assert!(
            log.tick_came(1, after(start, 2500))
                .unwrap()
                .contains("context 1 in 1.00 s: 1 ticks, 1 wanted")
        );
    }

    #[test]
    fn a_plan_taken_into_use_tells_its_animations_without_layers_once() {
        let lines = |lines: &[&str]| lines.iter().map(|line| (*line).to_owned()).collect::<Vec<_>>();
        let mut log = FramePaceLog::default();
        // A plan that gives every animation a layer says nothing, whatever else it notes.
        let every_animation_has_a_layer = lines(&["composited e1 space=document: the compositor animates it"]);
        assert_eq!(log.plan_of_layers_was_taken_into_use(4, &[]), None);
        assert_eq!(
            log.plan_of_layers_was_taken_into_use(4, &every_animation_has_a_layer),
            None
        );

        let two_without_layers = lines(&[
            "composited e1 space=document: the compositor animates it",
            "no layer for vertical scroll bar: past the most media that get layers",
            "no layer for animated s7: nothing bounds where it moves",
            "no layer for animated e3: it can show over an earlier canvas or video",
        ]);
        assert_eq!(
            log.plan_of_layers_was_taken_into_use(4, &two_without_layers).as_deref(),
            Some(
                "Compositor: the plan of layers of context 4 gives no layers of their own to 2 of the page's \
                 animations:\n\
                 Compositor:     animated s7: nothing bounds where it moves\n\
                 Compositor:     animated e3: it can show over an earlier canvas or video"
            )
        );
        // The next plan of the context says the same, as the plan of a scroll does, and that of another context does
        // for the first time.
        assert_eq!(log.plan_of_layers_was_taken_into_use(4, &two_without_layers), None);
        assert!(log.plan_of_layers_was_taken_into_use(5, &two_without_layers).is_some());

        assert_eq!(
            log.plan_of_layers_was_taken_into_use(4, &every_animation_has_a_layer)
                .as_deref(),
            Some("Compositor: the plan of layers of context 4 now gives every animation layers of its own")
        );
        // A context that went and came again is told of anew.
        log.context_was_removed(5);
        assert!(log.plan_of_layers_was_taken_into_use(5, &two_without_layers).is_some());
    }

    #[test]
    fn a_frame_that_the_gpu_never_finished_counts_for_nothing_and_a_removed_context_is_forgotten() {
        let start = Instant::now();
        let mut log = FramePaceLog::default();
        log.tick_came(3, start);
        log.tick_wanted_a_frame(3, start, false, false);
        log.frame_was_painted(3, 40, painting(2, 0, false), start);
        // A token that no frame has.
        log.gpu_finished_frame(41, after(start, 5));
        let line = log.tick_came(3, after(start, 1000)).unwrap();
        assert!(line.contains("1 painted"));
        assert!(line.contains("GPU of none"));

        log.context_was_removed(3);
        log.gpu_finished_frame(40, after(start, 1200));
        assert_eq!(log.tick_came(3, after(start, 5000)), None);
    }
}
