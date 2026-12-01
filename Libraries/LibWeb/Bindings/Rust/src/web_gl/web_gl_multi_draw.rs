/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

//! https://registry.khronos.org/webgl/extensions/WEBGL_multi_draw/

use libjs_rust::api::{Gc, Realm, Trace, Vm};

use super::buffer_source::numbers_from_offset;
use super::constants::{GL_INVALID_OPERATION, GL_INVALID_VALUE};
use super::state::{ContextRef, ContextState};
use super::web_gl_rendering_context_overloads::Int32List;
use crate::bindings::interface::{Ref, Wrappable, allocate};
use crate::bindings::{CallContext, WebIdlResult};

#[derive(Trace)]
pub(crate) struct WebGLMultiDraw {
    context: ContextRef,
}

impl Wrappable for WebGLMultiDraw {
    fn relevant_realm(&self) -> Option<Gc<Realm>> {
        self.context.state().canvas().relevant_realm()
    }
}

/// A list that an operation takes, and the offset of the number of its first draw.
struct ListOfDraws<'list> {
    list: &'list Int32List,
    offset: u64,
}

/// The numbers of `drawcount` draws from every list, one list after the other, which is how a multi-draw command
/// carries them. `None`, with the error of the context set, when the draws cannot be taken from the lists.
fn numbers_of_draws(context: &ContextState, drawcount: i32, lists: &[ListOfDraws]) -> Option<Vec<u8>> {
    if context.is_context_lost() {
        return None;
    }
    // NB: The specification says of none of the cases below which error it is. These are the errors of Chromium,
    //     which the conformance tests of the extension were written against. The lists are checked in the order
    //     of the arguments, and an offset at the end of its list is an error even when there is no draw to take.
    let Ok(draw_count) = usize::try_from(drawcount) else {
        context.set_error(GL_INVALID_VALUE);
        return None;
    };
    let mut numbers = Vec::new();
    for (index, ListOfDraws { list, offset }) in lists.iter().enumerate() {
        let numbers_of_list = numbers_from_offset(*list, *offset)
            .ok()
            .filter(|numbers_from_offset| !numbers_from_offset.is_empty())
            .and_then(|numbers_from_offset| numbers_from_offset.copy_of_first(draw_count));
        let Some(numbers_of_list) = numbers_of_list else {
            context.set_error(GL_INVALID_OPERATION);
            return None;
        };
        if index == 0 {
            // NB: Room for the other lists is made only now that a list is known to have a number for every draw,
            //     as a page can ask for any number of draws.
            numbers = numbers_of_list;
            numbers.reserve_exact(numbers.len() * (lists.len() - 1));
        } else {
            numbers.extend_from_slice(&numbers_of_list);
        }
    }
    Some(numbers)
}

#[expect(
    clippy::too_many_arguments,
    reason = "the operations have the arguments that the extension gives them"
)]
impl WebGLMultiDraw {
    pub(crate) fn create(vm: &Vm, context: &ContextState) -> Ref<Self> {
        allocate(vm, |_| Self {
            context: context.context_ref(),
        })
    }

    pub(crate) fn multi_draw_arrays_webgl(
        &self,
        _: &mut CallContext,
        mode: u32,
        firsts_list: Int32List,
        firsts_offset: u64,
        counts_list: Int32List,
        counts_offset: u64,
        drawcount: i32,
    ) -> WebIdlResult<()> {
        let context = self.context.state();
        let lists = [
            ListOfDraws {
                list: &firsts_list,
                offset: firsts_offset,
            },
            ListOfDraws {
                list: &counts_list,
                offset: counts_offset,
            },
        ];
        if let Some(firsts_and_counts) = numbers_of_draws(context, drawcount, &lists) {
            context
                .proxy
                .multi_draw_arrays_angle(mode, drawcount, &firsts_and_counts);
            context.did_update_canvas_content();
        }
        Ok(())
    }

    pub(crate) fn multi_draw_elements_webgl(
        &self,
        _: &mut CallContext,
        mode: u32,
        counts_list: Int32List,
        counts_offset: u64,
        r#type: u32,
        offsets_list: Int32List,
        offsets_offset: u64,
        drawcount: i32,
    ) -> WebIdlResult<()> {
        let context = self.context.state();
        let lists = [
            ListOfDraws {
                list: &counts_list,
                offset: counts_offset,
            },
            ListOfDraws {
                list: &offsets_list,
                offset: offsets_offset,
            },
        ];
        if let Some(counts_and_offsets) = numbers_of_draws(context, drawcount, &lists) {
            context
                .proxy
                .multi_draw_elements_angle(mode, r#type, drawcount, &counts_and_offsets);
            context.did_update_canvas_content();
        }
        Ok(())
    }

    pub(crate) fn multi_draw_arrays_instanced_webgl(
        &self,
        _: &mut CallContext,
        mode: u32,
        firsts_list: Int32List,
        firsts_offset: u64,
        counts_list: Int32List,
        counts_offset: u64,
        instance_counts_list: Int32List,
        instance_counts_offset: u64,
        drawcount: i32,
    ) -> WebIdlResult<()> {
        let context = self.context.state();
        let lists = [
            ListOfDraws {
                list: &firsts_list,
                offset: firsts_offset,
            },
            ListOfDraws {
                list: &counts_list,
                offset: counts_offset,
            },
            ListOfDraws {
                list: &instance_counts_list,
                offset: instance_counts_offset,
            },
        ];
        if let Some(firsts_counts_and_instance_counts) = numbers_of_draws(context, drawcount, &lists) {
            context
                .proxy
                .multi_draw_arrays_instanced_angle(mode, drawcount, &firsts_counts_and_instance_counts);
            context.did_update_canvas_content();
        }
        Ok(())
    }

    pub(crate) fn multi_draw_elements_instanced_webgl(
        &self,
        _: &mut CallContext,
        mode: u32,
        counts_list: Int32List,
        counts_offset: u64,
        r#type: u32,
        offsets_list: Int32List,
        offsets_offset: u64,
        instance_counts_list: Int32List,
        instance_counts_offset: u64,
        drawcount: i32,
    ) -> WebIdlResult<()> {
        let context = self.context.state();
        let lists = [
            ListOfDraws {
                list: &counts_list,
                offset: counts_offset,
            },
            ListOfDraws {
                list: &offsets_list,
                offset: offsets_offset,
            },
            ListOfDraws {
                list: &instance_counts_list,
                offset: instance_counts_offset,
            },
        ];
        if let Some(counts_offsets_and_instance_counts) = numbers_of_draws(context, drawcount, &lists) {
            context.proxy.multi_draw_elements_instanced_angle(
                mode,
                r#type,
                drawcount,
                &counts_offsets_and_instance_counts,
            );
            context.did_update_canvas_content();
        }
        Ok(())
    }
}
