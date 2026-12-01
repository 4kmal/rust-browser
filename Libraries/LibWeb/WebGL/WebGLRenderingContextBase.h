/*
 * Copyright (c) 2024-2025, Aliaksandr Kalenik <kalenik.aliaksandr@gmail.com>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Optional.h>
#include <AK/RefPtr.h>
#include <AK/Variant.h>
#include <LibCompositing/DisplayList/DisplayListResourceIds.h>
#include <LibCompositing/WebGL/Types.h>
#include <LibGC/Ptr.h>
#include <LibGfx/DecodedImageFrame.h>
#include <LibGfx/Forward.h>
#include <LibGfx/Rect.h>
#include <LibGfx/Size.h>
#include <LibJS/Forward.h>
#include <LibWeb/Bindings/RustInterface.h>
#include <LibWeb/Export.h>
#include <LibWeb/Forward.h>

namespace Web::WebGL {

using Compositing::WebGL::WebGLVersion;

using CanvasOwner = Variant<GC::Ref<HTML::HTMLCanvasElement>, GC::Ref<HTML::OffscreenCanvas>>;
HTML::CanvasHost& canvas_host_for(CanvasOwner const&);

// https://registry.khronos.org/webgl/specs/latest/1.0/#WEBGLCONTEXTATTRIBUTES
// `ContextAttributes` of Bindings/Rust/src/web_gl/exports.rs.
struct ContextAttributes {
    bool alpha { true };
    bool depth { true };
    bool stencil { false };
    bool antialias { true };
    bool premultiplied_alpha { true };
    bool preserve_drawing_buffer { false };
    // 0 is "default", 1 is "low-power" and 2 is "high-performance".
    u8 power_preference { 0 };
    bool fail_if_major_performance_caveat { false };
    bool desynchronized { false };
};

JS::ThrowCompletionOr<ContextAttributes> convert_to_context_attributes(JS::VM&, JS::Value);

// How the WebGL frames that a page has handed over stand with the Compositor.
enum class FramesWithCompositor : u8 {
    // The Compositor has drawn them all.
    None = 0,
    // The Compositor is drawing, and another frame is welcome.
    Some = 1,
    // The Compositor has frames to go on with. Script is better not asked for another one.
    AsManyAsMayBe = 2,
};

// The C++ side of a WebGLRenderingContext or a WebGL2RenderingContext, which are implemented in Rust
// (Libraries/LibWeb/Bindings/Rust/src/web_gl): what the rest of LibWeb calls, and what the Rust code calls back.
class WEB_API WebGLRenderingContextBase : public Bindings::RustInterfaceCell {
public:
    bool is_context_lost() const;
    Optional<Compositing::CanvasId> canvas_id() const;

    void set_size(Gfx::IntSize const&);
    void reset_to_default_state() { }
    void prepare_for_compositing();

    // How the frames of this thread's contexts stand with the Compositor, for whoever asks script for frames.
    static FramesWithCompositor frames_with_compositor();

    void clear_drawing_buffer();
    Optional<Gfx::DecodedImageFrame> read_back_drawing_buffer(Gfx::IntRect const&);

protected:
    static WebGLRenderingContextBase* create(JS::Realm&, CanvasOwner, ContextAttributes const&, WebGLVersion);
};

}
