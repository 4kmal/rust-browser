/*
 * Copyright (c) 2024-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Array.h>
#include <AK/ByteReader.h>
#include <AK/Endian.h>
#include <AK/Vector.h>
#include <Compositor/BitmapExport.h>
#include <Compositor/SkiaUtils.h>
#include <LibCore/Environment.h>
#include <LibGfx/Bitmap.h>
#include <LibGfx/ColorSpace.h>

#include <core/SkCanvas.h>
#include <core/SkColorSpace.h>
#include <core/SkImage.h>
#include <core/SkSurface.h>

namespace Gfx {

StringView export_format_name(ExportFormat format)
{
    switch (format) {
#define ENUMERATE_EXPORT_FORMAT(format) \
    case Gfx::ExportFormat::format:     \
        return #format##sv;
        ENUMERATE_EXPORT_FORMATS(ENUMERATE_EXPORT_FORMAT)
#undef ENUMERATE_EXPORT_FORMAT
    }
    VERIFY_NOT_REACHED();
}

static int bytes_per_pixel_for_export_format(ExportFormat format)
{
    switch (format) {
    case ExportFormat::Luminance8:
    case ExportFormat::Alpha8:
    case ExportFormat::Red8:
        return 1;
    case ExportFormat::LuminanceAlpha88:
    case ExportFormat::RG88:
    case ExportFormat::RGB565:
    case ExportFormat::RGBA5551:
    case ExportFormat::RGBA4444:
        return 2;
    case ExportFormat::RGB888:
        return 3;
    case ExportFormat::RGBA8888:
        return 4;
    case ExportFormat::Luminance32F:
    case ExportFormat::Alpha32F:
    case ExportFormat::Red32F:
        return sizeof(float);
    case ExportFormat::LuminanceAlpha32F:
    case ExportFormat::RG32F:
        return 2 * sizeof(float);
    case ExportFormat::RGB32F:
        return 3 * sizeof(float);
    case ExportFormat::RGBA32F:
        return 4 * sizeof(float);
    default:
        VERIFY_NOT_REACHED();
    }
}

static SkColorType export_format_to_skia_color_type(ExportFormat format)
{
    switch (format) {
    case ExportFormat::Alpha8:
        return SkColorType::kAlpha_8_SkColorType;
    case ExportFormat::RGB565:
        return SkColorType::kRGB_565_SkColorType;
    case ExportFormat::RGBA4444:
        return SkColorType::kARGB_4444_SkColorType;
    case ExportFormat::Luminance8:
    case ExportFormat::LuminanceAlpha88:
    case ExportFormat::Red8:
    case ExportFormat::RG88:
    case ExportFormat::RGBA5551:
    case ExportFormat::RGB888:
    case ExportFormat::Luminance32F:
    case ExportFormat::LuminanceAlpha32F:
    case ExportFormat::Alpha32F:
    case ExportFormat::Red32F:
    case ExportFormat::RG32F:
    case ExportFormat::RGB32F:
        // These need to be converted manually because Skia has no color type for them.
        VERIFY_NOT_REACHED();
    case ExportFormat::RGBA8888:
        return SkColorType::kRGBA_8888_SkColorType;
    case ExportFormat::RGBA32F:
        return SkColorType::kRGBA_F32_SkColorType;
    default:
        VERIFY_NOT_REACHED();
    }
}

enum class Conversion : u8 {
    // Copy the pixels that a copy gives the same bytes for as drawing them does, and draw the rest.
    CopyWhereExact,
    DrawEverything,
};

// LADYBIRD_WEBGL_UPLOAD_CONVERSION=draw draws every pixel, as before there was a copy, for comparing the two.
static Conversion conversion_from_environment()
{
    static Conversion const conversion = [] {
        auto value = Core::Environment::get("LADYBIRD_WEBGL_UPLOAD_CONVERSION"sv);
        return value.has_value() && *value == "draw"sv ? Conversion::DrawEverything : Conversion::CopyWhereExact;
    }();
    return conversion;
}

struct RowRange {
    int start { 0 };
    int end { 0 };
};

// NB: The functions below take a pixel as one number, whose lowest byte is the first one in memory and whose highest
//     is the alpha.
static_assert(AK::HostIsLittleEndian);

template<typename Convert>
ALWAYS_INLINE static void convert_row_of_pixels(u8 const* source, u8* destination, int width, Convert convert)
{
    for (int x = 0; x < width; ++x) {
        u32 pixel;
        ByteReader::load(source + x * 4, pixel);
        ByteReader::store(destination + x * 4, convert(pixel));
    }
}

// Converts a row if each of its pixels is opaque or fully transparent, finding that out as it goes: a second pass
// over a large picture costs as much as the copy does. Returns false for a row with any other alpha, after filling
// what it wrote of the row with zeros again.
template<typename Convert>
ALWAYS_INLINE static bool convert_row_of_opaque_and_fully_transparent_pixels(u8 const* source, u8* destination, int width, Convert convert)
{
    // A stretch of the row at a time: without a branch inside it, and giving up after the first that has another
    // alpha, which in a picture with soft edges or see-through parts is usually an early one.
    static constexpr int pixels_in_a_stretch = 64;
    for (int start = 0; start < width; start += pixels_in_a_stretch) {
        auto end = min(start + pixels_in_a_stretch, width);
        u32 bits_of_other_alphas = 0;
        for (int x = start; x < end; ++x) {
            u32 pixel;
            ByteReader::load(source + x * 4, pixel);
            // One more than the alpha has no bit set above the lowest, up to the eighth, for an alpha of 0 or 255 only.
            bits_of_other_alphas |= ((pixel >> 24) + 1) & 0xfe;
            ByteReader::store(destination + x * 4, convert(pixel));
        }
        if (bits_of_other_alphas != 0) {
            __builtin_memset(destination, 0, static_cast<size_t>(end) * 4);
            return false;
        }
    }
    return true;
}

enum class CopiedAlpha : u8 {
    // The bitmap has no alpha, so every pixel is opaque. Skia is told so too, and Bitmap::set_pixel() writes such a
    // pixel with 255 in the place of the alpha.
    Opaque,
    // Premultiplied pixels that stay premultiplied.
    Kept,
    // Pixels that are premultiplied or divided by their alpha on the way. That changes nothing in an opaque pixel and
    // leaves no color in a fully transparent one, and only rows of such pixels are copied.
    OpaqueOrNone,
};

template<typename ToRGBA>
static Vector<RowRange> copy_rows_into_rgba8888_pixels(Bitmap const& bitmap, bool flip_y, CopiedAlpha alpha, u8* pixels, size_t pitch, ToRGBA to_rgba)
{
    auto width = bitmap.width();
    auto height = bitmap.height();
    Vector<RowRange> rows_to_draw;
    for (int y = 0; y < height; ++y) {
        auto const* source = bitmap.scanline_u8(flip_y ? height - y - 1 : y);
        auto* destination = pixels + y * pitch;
        switch (alpha) {
        case CopiedAlpha::Opaque:
            convert_row_of_pixels(source, destination, width, [&](u32 pixel) { return to_rgba(pixel) | 0xff000000; });
            continue;
        case CopiedAlpha::Kept:
            convert_row_of_pixels(source, destination, width, to_rgba);
            continue;
        case CopiedAlpha::OpaqueOrNone:
            // Every bit set for an opaque pixel and none for a fully transparent one.
            if (convert_row_of_opaque_and_fully_transparent_pixels(source, destination, width, [&](u32 pixel) { return to_rgba(pixel) & (0u - (pixel >> 31)); }))
                continue;
            break;
        }
        if (!rows_to_draw.is_empty() && rows_to_draw.last().end == y)
            rows_to_draw.last().end = y + 1;
        else
            rows_to_draw.append({ y, y + 1 });
    }
    return rows_to_draw;
}

// Copies the rows of the bitmap into rows of sRGB RGBA8888 pixels of the same number, where that takes no arithmetic:
// where the bitmap has no alpha, where the pixels keep premultiplied alpha, and where every pixel of the row is either
// opaque or fully transparent. Drawing gives those rows the same bytes, and takes several times as long: it is what a
// page waits for when it loads textures, and what holds back one that uploads a canvas every frame.
// The pixels must all be zero. Returns the rows that it left so for drawing, which is blended with what is there, or
// nothing where it can copy none.
static Optional<Vector<RowRange>> copy_rows_of_bitmap_into_rgba8888_pixels(Bitmap const& bitmap, ColorSpace const& color_space, int flags, int width, int height, void* pixels, size_t pitch)
{
    if (width != bitmap.width() || height != bitmap.height() || !color_space.data().has<Empty>())
        return {};

    auto format = bitmap.format();
    if (format == BitmapFormat::Invalid)
        return {};
    auto alpha = CopiedAlpha::Opaque;
    if (format == BitmapFormat::BGRA8888 || format == BitmapFormat::RGBA8888) {
        bool stays_premultiplied = bitmap.alpha_type() == AlphaType::Premultiplied && (flags & ExportFlags::PremultiplyAlpha);
        alpha = stays_premultiplied ? CopiedAlpha::Kept : CopiedAlpha::OpaqueOrNone;
    }

    // NB: One loop for each order of the colors, so that neither chooses per pixel.
    bool flip_y = flags & ExportFlags::FlipY;
    auto* bytes = static_cast<u8*>(pixels);
    if (format == BitmapFormat::BGRA8888 || format == BitmapFormat::BGRx8888) {
        return copy_rows_into_rgba8888_pixels(bitmap, flip_y, alpha, bytes, pitch, [](u32 pixel) {
            return (pixel & 0xff00ff00) | ((pixel >> 16) & 0xff) | ((pixel & 0xff) << 16);
        });
    }
    return copy_rows_into_rgba8888_pixels(bitmap, flip_y, alpha, bytes, pitch, [](u32 pixel) { return pixel; });
}

static ErrorOr<void> draw_bitmap_into_pixels(Bitmap const& bitmap, ColorSpace const& color_space, SkColorType color_type, int flags, int width, int height, void* pixels, size_t pitch, Conversion conversion)
{
    Optional<Vector<RowRange>> rows_to_draw;
    if (conversion == Conversion::CopyWhereExact && color_type == SkColorType::kRGBA_8888_SkColorType) {
        rows_to_draw = copy_rows_of_bitmap_into_rgba8888_pixels(bitmap, color_space, flags, width, height, pixels, pitch);
        if (rows_to_draw.has_value() && rows_to_draw->is_empty())
            return {};
    }

    auto image = sk_image_from_bitmap(bitmap, color_space);
    if (!image)
        return Error::from_string_literal("Failed to create a Skia image for this Bitmap");

    auto image_info = SkImageInfo::Make(
        width,
        height,
        color_type,
        flags & ExportFlags::PremultiplyAlpha ? SkAlphaType::kPremul_SkAlphaType : SkAlphaType::kUnpremul_SkAlphaType,
        SkColorSpace::MakeSRGB());
    if (color_type == SkColorType::kRGBA_F32_SkColorType && width == bitmap.width() && height == bitmap.height()) {
        if (!image->readPixels(nullptr, image_info, pixels, pitch, 0, 0))
            return Error::from_string_literal("Failed to read the bitmap into floating-point pixels");
        if (flags & ExportFlags::FlipY) {
            auto* bytes = static_cast<u8*>(pixels);
            auto row_size = image_info.minRowBytes();
            for (int y = 0; y < height / 2; ++y) {
                auto* top = bytes + y * pitch;
                auto* bottom = bytes + (height - y - 1) * pitch;
                for (size_t offset = 0; offset < row_size; ++offset)
                    swap(top[offset], bottom[offset]);
            }
        }
        return {};
    }
    auto surface = SkSurfaces::WrapPixels(image_info, pixels, pitch);
    if (!surface)
        return Error::from_string_literal("Failed to create a Skia surface for the exported pixels");
    auto* surface_canvas = surface->getCanvas();
    auto dst_rect = Gfx::to_skia_rect(Gfx::Rect { 0, 0, width, height });

    auto draw_rows = [&](Optional<RowRange> rows) {
        SkAutoCanvasRestore restore { surface_canvas, true };
        if (rows.has_value())
            surface_canvas->clipIRect(SkIRect::MakeLTRB(0, rows->start, width, rows->end));
        if (flags & ExportFlags::FlipY) {
            surface_canvas->translate(0, dst_rect.height());
            surface_canvas->scale(1, -1);
        }
        surface_canvas->drawImageRect(
            image.get(),
            dst_rect,
            Gfx::to_skia_sampling_options(Gfx::ScalingMode::NearestNeighbor));
    };
    if (!rows_to_draw.has_value()) {
        draw_rows({});
        return {};
    }
    for (auto const& rows : *rows_to_draw)
        draw_rows(rows);
    return {};
}

// https://registry.khronos.org/webgl/specs/latest/1.0/#TEXIMAGE2D_HTML
// Next, the source image data is converted to the data type and format specified by the format and type arguments,
// and then transferred to the WebGL implementation.
static ReadonlySpan<size_t> float_components_to_pack(ExportFormat format)
{
    static constexpr Array<size_t, 1> red { 0 };
    static constexpr Array<size_t, 2> rg { 0, 1 };
    static constexpr Array<size_t, 2> luminance_alpha { 0, 3 };
    static constexpr Array<size_t, 1> alpha { 3 };
    static constexpr Array<size_t, 3> rgb { 0, 1, 2 };
    switch (format) {
    case ExportFormat::Luminance32F:
    case ExportFormat::Red32F:
        return red.span();
    case ExportFormat::RG32F:
        return rg.span();
    case ExportFormat::LuminanceAlpha32F:
        return luminance_alpha.span();
    case ExportFormat::Alpha32F:
        return alpha.span();
    case ExportFormat::RGB32F:
        return rgb.span();
    default:
        return {};
    }
}

static ErrorOr<BitmapExportResult> export_bitmap(
    Bitmap const& bitmap,
    ColorSpace const& color_space,
    ExportFormat format,
    int flags,
    Optional<int> target_width,
    Optional<int> target_height,
    Conversion conversion)
{
    int width = target_width.value_or(bitmap.width());
    int height = target_height.value_or(bitmap.height());

    Checked<size_t> buffer_pitch = width;
    int number_of_bytes = bytes_per_pixel_for_export_format(format);
    buffer_pitch *= number_of_bytes;
    if (buffer_pitch.has_overflow())
        return Error::from_string_literal("Gfx::export_bitmap_to_byte_buffer size overflow");

    if (Checked<size_t>::multiplication_would_overflow(buffer_pitch.value(), height))
        return Error::from_string_literal("Gfx::export_bitmap_to_byte_buffer size overflow");

    auto buffer = TRY(ByteBuffer::create_zeroed(buffer_pitch.value() * height));

    if (width > 0 && height > 0) {
        if (auto components = float_components_to_pack(format); !components.is_empty()) {
            Checked<size_t> rgba_pitch = width;
            rgba_pitch *= 4 * sizeof(float);
            if (rgba_pitch.has_overflow() || Checked<size_t>::multiplication_would_overflow(rgba_pitch.value(), height))
                return Error::from_string_literal("Gfx::export_bitmap_to_byte_buffer size overflow");
            auto rgba_buffer = TRY(ByteBuffer::create_zeroed(rgba_pitch.value() * height));
            TRY(draw_bitmap_into_pixels(bitmap, color_space, SkColorType::kRGBA_F32_SkColorType, flags, width, height, rgba_buffer.data(), rgba_pitch.value(), conversion));

            auto* destination = buffer.data();
            for (size_t offset = 0; offset < rgba_buffer.size(); offset += 4 * sizeof(float)) {
                for (auto component : components) {
                    float value;
                    ByteReader::load(rgba_buffer.data() + offset + component * sizeof(float), value);
                    ByteReader::store(destination, value);
                    destination += sizeof(float);
                }
            }
        } else if (format == ExportFormat::RGB888 || format == ExportFormat::RGBA5551 || format == ExportFormat::Luminance8 || format == ExportFormat::LuminanceAlpha88 || format == ExportFormat::Red8 || format == ExportFormat::RG88) {
            // Skia has no color type for 24 bit RGB, for 16 bit RGBA with 1 bit of alpha, for 8-bit red or RG, or for a
            // luminance that's the red channel (its gray color type weighs all three channels), so we draw into 32 bit
            // RGBA and pack that.
            Checked<size_t> rgba_pitch = width;
            rgba_pitch *= 4;
            if (rgba_pitch.has_overflow() || Checked<size_t>::multiplication_would_overflow(rgba_pitch.value(), height))
                return Error::from_string_literal("Gfx::export_bitmap_to_byte_buffer size overflow");
            auto rgba_buffer = TRY(ByteBuffer::create_zeroed(rgba_pitch.value() * height));
            TRY(draw_bitmap_into_pixels(bitmap, color_space, SkColorType::kRGBA_8888_SkColorType, flags, width, height, rgba_buffer.data(), rgba_pitch.value(), conversion));

            for (auto y = 0; y < height; y++) {
                auto const* source_row = rgba_buffer.data() + (y * rgba_pitch.value());
                auto* destination_row = buffer.data() + (y * buffer_pitch.value());
                for (auto x = 0; x < width; x++) {
                    auto const* source = source_row + (x * 4ull);
                    switch (format) {
                    case ExportFormat::RGB888:
                        destination_row[(x * 3ull) + 0] = source[0];
                        destination_row[(x * 3ull) + 1] = source[1];
                        destination_row[(x * 3ull) + 2] = source[2];
                        break;
                    case ExportFormat::RGBA5551: {
                        u16 pixel = ((source[0] >> 3) << 11) | ((source[1] >> 3) << 6) | ((source[2] >> 3) << 1) | (source[3] >> 7);
                        ByteReader::store(destination_row + (x * 2ull), pixel);
                        break;
                    }
                    case ExportFormat::Luminance8:
                    case ExportFormat::Red8:
                        destination_row[x] = source[0];
                        break;
                    case ExportFormat::RG88:
                        destination_row[(x * 2ull) + 0] = source[0];
                        destination_row[(x * 2ull) + 1] = source[1];
                        break;
                    case ExportFormat::LuminanceAlpha88:
                        destination_row[(x * 2ull) + 0] = source[0];
                        destination_row[(x * 2ull) + 1] = source[3];
                        break;
                    default:
                        VERIFY_NOT_REACHED();
                    }
                }
            }
        } else {
            TRY(draw_bitmap_into_pixels(bitmap, color_space, export_format_to_skia_color_type(format), flags, width, height, buffer.data(), buffer_pitch.value(), conversion));
        }
    } else {
        VERIFY(buffer.is_empty());
    }

    return BitmapExportResult {
        .buffer = move(buffer),
        .width = width,
        .height = height,
    };
}

ErrorOr<BitmapExportResult> export_bitmap_to_byte_buffer(Bitmap const& bitmap, ColorSpace const& color_space, ExportFormat format, int flags, Optional<int> target_width, Optional<int> target_height)
{
    return export_bitmap(bitmap, color_space, format, flags, target_width, target_height, conversion_from_environment());
}

ErrorOr<BitmapExportResult> export_bitmap_to_byte_buffer_by_drawing(Bitmap const& bitmap, ColorSpace const& color_space, ExportFormat format, int flags, Optional<int> target_width, Optional<int> target_height)
{
    return export_bitmap(bitmap, color_space, format, flags, target_width, target_height, Conversion::DrawEverything);
}

}
