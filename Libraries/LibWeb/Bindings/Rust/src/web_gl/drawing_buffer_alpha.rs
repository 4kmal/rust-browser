/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

//! https://registry.khronos.org/webgl/specs/latest/1.0/#5.2
//!
//! What a context's drawing buffer does with the alpha that the page writes, which the page chooses with the context
//! attributes `alpha` and `premultipliedAlpha` when it creates the context.

use std::sync::OnceLock;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) struct DrawingBufferAlpha {
    /// Whether the drawing buffer keeps the alpha that the page writes. Without it, every pixel is opaque.
    pub(crate) alpha: bool,
    /// Whether the page writes colors that are already multiplied by their alpha. Always true without alpha.
    pub(crate) premultiplied_alpha: bool,
}

impl DrawingBufferAlpha {
    /// For a context whose attributes `alpha` and `premultipliedAlpha` are these.
    pub(crate) fn of_context_attributes(alpha: bool, premultiplied_alpha: bool) -> Self {
        Self::choose(alpha, premultiplied_alpha, ignores_the_context_attributes())
    }

    fn choose(alpha: bool, premultiplied_alpha: bool, ignores_the_context_attributes: bool) -> Self {
        if ignores_the_context_attributes {
            return Self {
                alpha: true,
                premultiplied_alpha: true,
            };
        }
        Self {
            alpha,
            // NB: Without alpha every pixel is opaque, and an opaque color is the same multiplied by its alpha or not.
            premultiplied_alpha: !alpha || premultiplied_alpha,
        }
    }
}

/// With LADYBIRD_WEBGL_CONTEXT_ALPHA=ignore in the environment, every drawing buffer has alpha and holds premultiplied
/// colors, whatever the page asked for: how it was before the two attributes reached the GPU process, for comparing
/// how a page looks with them and without.
fn ignores_the_context_attributes() -> bool {
    static IGNORES: OnceLock<bool> = OnceLock::new();
    *IGNORES.get_or_init(|| {
        std::env::var("LADYBIRD_WEBGL_CONTEXT_ALPHA").is_ok_and(|value| value.eq_ignore_ascii_case("ignore"))
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    fn buffer(alpha: bool, premultiplied_alpha: bool) -> DrawingBufferAlpha {
        DrawingBufferAlpha {
            alpha,
            premultiplied_alpha,
        }
    }

    #[test]
    fn the_drawing_buffer_has_the_alpha_that_the_page_asked_for() {
        assert_eq!(DrawingBufferAlpha::choose(true, true, false), buffer(true, true));
        assert_eq!(DrawingBufferAlpha::choose(true, false, false), buffer(true, false));
        assert_eq!(DrawingBufferAlpha::choose(false, true, false), buffer(false, true));
    }

    #[test]
    fn a_drawing_buffer_without_alpha_is_never_straight() {
        assert_eq!(DrawingBufferAlpha::choose(false, false, false), buffer(false, true));
    }

    #[test]
    fn the_environment_can_give_every_drawing_buffer_premultiplied_alpha() {
        for (alpha, premultiplied_alpha) in [(true, true), (true, false), (false, true), (false, false)] {
            assert_eq!(
                DrawingBufferAlpha::choose(alpha, premultiplied_alpha, true),
                buffer(true, true)
            );
        }
    }
}
