/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Random.h>
#include <AK/Vector.h>
#include <Embed/Surface.h>
#include <LibGfx/Bitmap.h>

#include <AK/Windows.h>

namespace Embed {

ErrorOr<NonnullOwnPtr<Surface>> Surface::create(u32 view, u64 count, Gfx::IntSize size)
{
    if (size.width() < 1 || size.height() < 1 || size.width() > largest_side || size.height() > largest_side)
        return Error::from_string_literal("A surface cannot be of that size");

    // NB: Nobody can guess the name, so only the host that is told it opens the mapping.
    auto name = TRY(String::formatted("Local\\oxide-embed-{}-{}-{}-{:016x}", GetCurrentProcessId(), view, count, get_random<u64>()));
    auto wide_name = TRY(to_wide_string(name));

    auto byte_count = static_cast<u64>(size.width()) * 4 * static_cast<u64>(size.height());
    auto* mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, static_cast<DWORD>(byte_count >> 32), static_cast<DWORD>(byte_count & 0xFFFFFFFF), wide_name.data());
    if (!mapping)
        return Error::from_windows_error();
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(mapping);
        return Error::from_string_literal("A surface of that name exists already");
    }

    auto* pixels = MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, static_cast<SIZE_T>(byte_count));
    if (!pixels) {
        auto error = Error::from_windows_error();
        CloseHandle(mapping);
        return error;
    }

    return adopt_nonnull_own_or_enomem(new (nothrow) Surface(move(name), size, mapping, static_cast<u8*>(pixels)));
}

Surface::Surface(String name, Gfx::IntSize size, void* mapping, u8* pixels)
    : m_name(move(name))
    , m_size(size)
    , m_mapping(mapping)
    , m_pixels(pixels)
{
}

Surface::~Surface()
{
    if (m_pixels)
        UnmapViewOfFile(m_pixels);
    if (m_mapping)
        CloseHandle(m_mapping);
}

void Surface::copy_from(Gfx::Bitmap const& bitmap, Gfx::IntRect rect)
{
    rect = rect.intersected({ 0, 0, min(m_size.width(), bitmap.width()), min(m_size.height(), bitmap.height()) });
    if (rect.is_empty())
        return;

    auto red_is_low_byte = bitmap.format() == Gfx::BitmapFormat::RGBA8888 || bitmap.format() == Gfx::BitmapFormat::RGBx8888;
    for (int y = rect.y(); y < rect.y() + rect.height(); ++y) {
        auto const* from = bitmap.scanline(y) + rect.x();
        auto* to = reinterpret_cast<u32*>(m_pixels + static_cast<size_t>(y) * stride()) + rect.x();
        // A page is not seen through, whatever its frame holds for alpha.
        if (red_is_low_byte) {
            for (int x = 0; x < rect.width(); ++x) {
                auto pixel = from[x];
                to[x] = 0xFF000000u | (pixel & 0x0000FF00u) | ((pixel & 0xFFu) << 16) | ((pixel >> 16) & 0xFFu);
            }
        } else {
            for (int x = 0; x < rect.width(); ++x)
                to[x] = from[x] | 0xFF000000u;
        }
    }
}

}
