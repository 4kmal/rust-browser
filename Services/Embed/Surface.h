/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Noncopyable.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/String.h>
#include <AK/Types.h>
#include <LibGfx/Forward.h>
#include <LibGfx/Rect.h>
#include <LibGfx/Size.h>

namespace Embed {

// The pixels of one page, in memory that the host reads by name: rows of blue, green, red and alpha, top row first.
class Surface {
    AK_MAKE_NONCOPYABLE(Surface);
    AK_MAKE_NONMOVABLE(Surface);

public:
    AK_ALLOC_WITH_KMALLOC;

    // The largest side of a page, in device pixels.
    static constexpr int largest_side = 8192;

    // `count` tells the surfaces of one view apart.
    static ErrorOr<NonnullOwnPtr<Surface>> create(u32 view, u64 count, Gfx::IntSize);
    ~Surface();

    String const& name() const { return m_name; }
    Gfx::IntSize size() const { return m_size; }
    u32 stride() const { return static_cast<u32>(m_size.width()) * 4; }

    // Copies that part of the frame, which is at least as large as the surface.
    void copy_from(Gfx::Bitmap const&, Gfx::IntRect);

private:
    Surface(String name, Gfx::IntSize, void* mapping, u8* pixels);

    String m_name;
    Gfx::IntSize m_size;
    void* m_mapping { nullptr };
    u8* m_pixels { nullptr };
};

}
