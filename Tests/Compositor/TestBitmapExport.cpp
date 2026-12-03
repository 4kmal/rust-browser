/*
 * Copyright (c) 2025-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/ByteReader.h>
#include <AK/Try.h>
#include <Compositor/BitmapExport.h>
#include <LibCore/Environment.h>
#include <LibGfx/Bitmap.h>
#include <LibGfx/Color.h>
#include <LibTest/TestCase.h>

TEST_CASE(export_bitmap_to_byte_buffer)
{
    enum class Premultiplied : u8 {
        Yes,
        No,
    };

    struct TestData {
        Vector<Gfx::BitmapFormat> source_formats_to_test;
        Vector<Premultiplied> source_alpha_cases_to_test;
        Gfx::BGRA8888 source_pixels[4];
        Gfx::ExportFormat export_format;
        Vector<Premultiplied> target_alpha_cases_to_test;
        Vector<u8> expected_result;
    };

    Vector<Gfx::BitmapFormat> all_bitmap_formats = {
        Gfx::BitmapFormat::BGRx8888,
        Gfx::BitmapFormat::BGRA8888,
        Gfx::BitmapFormat::RGBx8888,
        Gfx::BitmapFormat::RGBA8888,
    };

    Vector<Gfx::BitmapFormat> alpha_bitmap_formats = {
        Gfx::BitmapFormat::BGRA8888,
        Gfx::BitmapFormat::RGBA8888,
    };

    Vector<Gfx::BitmapFormat> non_alpha_bitmap_formats = {
        Gfx::BitmapFormat::BGRx8888,
        Gfx::BitmapFormat::RGBx8888,
    };

    // FIXME: Some of these test cases seem suspect, particularly with regard to alpha-(un)premultiplication. We should
    // validate whether these actually have the correct behavior.
    TestData subtests[] = {
        {
            alpha_bitmap_formats,
            { Premultiplied::No },
            { 0x00FFFFFF, 0x55FFFFFF, 0xAAFFFFFF, 0xFFFFFFFF },
            Gfx::ExportFormat::Luminance8,
            { Premultiplied::No },
            { 0x00, 0xFF, 0xFF, 0xFF },
        },
        {
            alpha_bitmap_formats,
            { Premultiplied::No },
            { 0x00FFFFFF, 0x55FFFFFF, 0xAAFFFFFF, 0xFFFFFFFF },
            Gfx::ExportFormat::Luminance8,
            { Premultiplied::Yes },
            { 0x00, 0x55, 0xAA, 0xFF },
        },
        {
            non_alpha_bitmap_formats,
            { Premultiplied::No, Premultiplied::Yes },
            { 0x00112233, 0x44556677, 0x8899AABB, 0xCCDDEEFF },
            Gfx::ExportFormat::Luminance8,
            { Premultiplied::No, Premultiplied::Yes },
            { 0x11, 0x55, 0x99, 0xDD },
        },
        {
            non_alpha_bitmap_formats,
            { Premultiplied::No, Premultiplied::Yes },
            { 0x00112233, 0x44556677, 0x8899AABB, 0xCCDDEEFF },
            Gfx::ExportFormat::LuminanceAlpha88,
            { Premultiplied::No, Premultiplied::Yes },
            { 0x11, 0xFF, 0x55, 0xFF, 0x99, 0xFF, 0xDD, 0xFF },
        },
        {
            alpha_bitmap_formats,
            { Premultiplied::No, Premultiplied::Yes },
            { 0x00000000, 0xFF112233, 0x00000000, 0xFFDDEEFF },
            Gfx::ExportFormat::LuminanceAlpha88,
            { Premultiplied::No, Premultiplied::Yes },
            { 0x00, 0x00, 0x11, 0xFF, 0x00, 0x00, 0xDD, 0xFF },
        },
        {
            alpha_bitmap_formats,
            { Premultiplied::No, Premultiplied::Yes },
            { 0x00112233, 0x44556677, 0x8899AABB, 0xCCDDEEFF },
            Gfx::ExportFormat::Alpha8,
            { Premultiplied::No, Premultiplied::Yes },
            { 0x00, 0x44, 0x88, 0xCC },
        },
        {
            non_alpha_bitmap_formats,
            { Premultiplied::No, Premultiplied::Yes },
            { 0x00112233, 0x44556677, 0x8899AABB, 0xCCDDEEFF },
            Gfx::ExportFormat::Alpha8,
            { Premultiplied::No, Premultiplied::Yes },
            { 0xFF, 0xFF, 0xFF, 0xFF },
        },
        {
            non_alpha_bitmap_formats,
            { Premultiplied::No, Premultiplied::Yes },
            { 0xFFFF0000, 0xFF00FF00, 0xFF0000FF, 0xFFFF00FF },
            Gfx::ExportFormat::RGB565,
            { Premultiplied::No, Premultiplied::Yes },
            { 0x00, 0xF8, 0xE0, 0x07, 0x1F, 0x00, 0x1F, 0xF8 },
        },
        {
            alpha_bitmap_formats,
            { Premultiplied::No },
            { 0x33FFFFFF, 0x66FFFFFF, 0x99FFFFFF, 0xCCFFFFFF },
            Gfx::ExportFormat::RGB565,
            { Premultiplied::No, Premultiplied::Yes },
            { 0xA6, 0x31, 0x2C, 0x63, 0xD3, 0x9C, 0x59, 0xCE },
        },
        {
            alpha_bitmap_formats,
            { Premultiplied::Yes },
            { 0x33FF0000, 0x6600FF00, 0x990000FF, 0xCCFF00FF },
            Gfx::ExportFormat::RGB565,
            { Premultiplied::No, Premultiplied::Yes },
            { 0x00, 0xF8, 0xE0, 0x07, 0x1F, 0x00, 0x1F, 0xF8 },
        },
        {
            non_alpha_bitmap_formats,
            { Premultiplied::No, Premultiplied::Yes },
            { 0x00112233, 0x44556677, 0x8899AABB, 0xCCDDEEFF },
            Gfx::ExportFormat::RGBA4444,
            { Premultiplied::No, Premultiplied::Yes },
            { 0x3f, 0x12, 0x7f, 0x56, 0xBF, 0x9A, 0xFF, 0xDE },
        },
        {
            alpha_bitmap_formats,
            { Premultiplied::No },
            { 0x33001122, 0x77445566, 0xBB8899AA, 0xFFCCDDEE },
            Gfx::ExportFormat::RGBA4444,
            { Premultiplied::No },
            { 0x23, 0x01, 0x67, 0x45, 0xAB, 0x89, 0xEF, 0xCD },
        },
        {
            alpha_bitmap_formats,
            { Premultiplied::No },
            { 0x3355AAFF, 0x6655AAFF, 0x9955AAFF, 0xCC55AAFF },
            Gfx::ExportFormat::RGBA4444,
            { Premultiplied::Yes },
            { 0x33, 0x12, 0x66, 0x24, 0x99, 0x36, 0xCC, 0x48 },
        },
        {
            alpha_bitmap_formats,
            { Premultiplied::Yes },
            { 0x33112233, 0x66224466, 0x99336699, 0xCC4488CC },
            Gfx::ExportFormat::RGBA4444,
            { Premultiplied::No },
            { 0xF3, 0x5A, 0xF6, 0x5A, 0xF9, 0x5A, 0xFC, 0x5A },
        },
        {
            alpha_bitmap_formats,
            { Premultiplied::Yes },
            { 0x33001122, 0x77445566, 0xBB8899AA, 0xFFCCDDEE },
            Gfx::ExportFormat::RGBA4444,
            { Premultiplied::Yes },
            { 0x23, 0x01, 0x67, 0x45, 0xAB, 0x89, 0xEF, 0xCD },
        },
        {
            non_alpha_bitmap_formats,
            { Premultiplied::No, Premultiplied::Yes },
            { 0xFFFF0000, 0xFF00FF00, 0xFF0000FF, 0xFFFFFFFF },
            Gfx::ExportFormat::RGBA5551,
            { Premultiplied::No, Premultiplied::Yes },
            { 0x01, 0xF8, 0xC1, 0x07, 0x3F, 0x00, 0xFF, 0xFF },
        },
        {
            alpha_bitmap_formats,
            { Premultiplied::No },
            { 0x7FFFFFFF, 0x80FFFFFF, 0xFEFFFFFF, 0xFFFFFFFF },
            Gfx::ExportFormat::RGBA5551,
            { Premultiplied::No },
            { 0xFE, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF },
        },
        {
            non_alpha_bitmap_formats,
            { Premultiplied::No, Premultiplied::Yes },
            { 0x00112233, 0x44556677, 0x8899AABB, 0xCCDDEEFF },
            Gfx::ExportFormat::RGB888,
            { Premultiplied::No, Premultiplied::Yes },
            { 0x11, 0x22, 0x33, 0x55, 0x66, 0x77, 0x99, 0xAA, 0xBB, 0xDD, 0xEE, 0xFF },
        },
        {
            alpha_bitmap_formats,
            { Premultiplied::No },
            { 0xFFFF0000, 0x80FF0000, 0x00000000, 0xFF0000FF },
            Gfx::ExportFormat::RGB888,
            { Premultiplied::No },
            { 0xFF, 0x00, 0x00, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF },
        },
        {
            alpha_bitmap_formats,
            { Premultiplied::No },
            { 0xFFFF0000, 0x80FF0000, 0x00000000, 0xFF0000FF },
            Gfx::ExportFormat::RGB888,
            { Premultiplied::Yes },
            { 0xFF, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF },
        },
        {
            alpha_bitmap_formats,
            { Premultiplied::No },
            { 0x33001122, 0x77445566, 0xBB8899AA, 0xFFCCDDEE },
            Gfx::ExportFormat::RGBA8888,
            { Premultiplied::No },
            { 0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF },
        },
        {
            alpha_bitmap_formats,
            { Premultiplied::No },
            { 0x3355AAFF, 0x6655AAFF, 0x9955AAFF, 0xCC55AAFF },
            Gfx::ExportFormat::RGBA8888,
            { Premultiplied::Yes },
            { 0x11, 0x22, 0x33, 0x33, 0x22, 0x44, 0x66, 0x66, 0x33, 0x66, 0x99, 0x99, 0x44, 0x88, 0xCC, 0xCC },
        },
        {
            alpha_bitmap_formats,
            { Premultiplied::Yes },
            { 0x33112233, 0x66224466, 0x99336699, 0xCC4488CC },
            Gfx::ExportFormat::RGBA8888,
            { Premultiplied::No },
            { 0x55, 0xAA, 0xFF, 0x33, 0x55, 0xAA, 0xFF, 0x66, 0x55, 0xAA, 0xFF, 0x99, 0x55, 0xAA, 0xFF, 0xCC },
        },
        {
            alpha_bitmap_formats,
            { Premultiplied::Yes },
            { 0x33001122, 0x77445566, 0xBB8899AA, 0xFFCCDDEE },
            Gfx::ExportFormat::RGBA8888,
            { Premultiplied::Yes },
            { 0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF },
        },
        {
            non_alpha_bitmap_formats,
            { Premultiplied::No, Premultiplied::Yes },
            { 0x00112233, 0x44556677, 0x8899AABB, 0xCCDDEEFF },
            Gfx::ExportFormat::Red8,
            { Premultiplied::No, Premultiplied::Yes },
            { 0x11, 0x55, 0x99, 0xDD },
        },
        {
            alpha_bitmap_formats,
            { Premultiplied::No },
            { 0xFFFF0000, 0x80FF0000, 0x00000000, 0xFF0000FF },
            Gfx::ExportFormat::Red8,
            { Premultiplied::Yes },
            { 0xFF, 0x80, 0x00, 0x00 },
        },
        {
            non_alpha_bitmap_formats,
            { Premultiplied::No, Premultiplied::Yes },
            { 0x00112233, 0x44556677, 0x8899AABB, 0xCCDDEEFF },
            Gfx::ExportFormat::RG88,
            { Premultiplied::No, Premultiplied::Yes },
            { 0x11, 0x22, 0x55, 0x66, 0x99, 0xAA, 0xDD, 0xEE },
        },
        {
            alpha_bitmap_formats,
            { Premultiplied::No },
            { 0xFFFF8000, 0x80FF8000, 0x00000000, 0xFF0000FF },
            Gfx::ExportFormat::RG88,
            { Premultiplied::Yes },
            { 0xFF, 0x80, 0x80, 0x40, 0x00, 0x00, 0x00, 0x00 },
        },
        {
            non_alpha_bitmap_formats,
            { Premultiplied::No, Premultiplied::Yes },
            { 0x00112233, 0x44556677, 0x8899AABB, 0xCCDDEEFF },
            Gfx::ExportFormat::RGBA8888,
            { Premultiplied::No, Premultiplied::Yes },
            { 0x11, 0x22, 0x33, 0xFF, 0x55, 0x66, 0x77, 0xFF, 0x99, 0xAA, 0xBB, 0xFF, 0xDD, 0xEE, 0xFF, 0xFF },
        },
    };

    auto alpha_case_name = [](Premultiplied premultiplied) -> StringView {
        return premultiplied == Premultiplied::Yes ? "premultiplied"sv : "unpremultiplied"sv;
    };

    auto flip_y_name = [](u32 flags) -> StringView {
        return flags & Gfx::ExportFlags::FlipY ? "flip Y"sv : "keep Y"sv;
    };

    auto count = 0;
    for (auto const& subtest : subtests) {
        for (auto source_format : subtest.source_formats_to_test) {
            for (auto maybe_flip_y_flag : Vector<int> { 0, Gfx::ExportFlags::FlipY }) {
                for (auto source_alpha_case : subtest.source_alpha_cases_to_test) {
                    for (auto target_alpha_case : subtest.target_alpha_cases_to_test) {
                        auto export_flags = 0;
                        export_flags |= maybe_flip_y_flag;
                        export_flags |= target_alpha_case == Premultiplied::Yes ? Gfx::ExportFlags::PremultiplyAlpha : 0;

                        dbgln("Running subtest {}: {} -> {}, {} -> {}, {}", count++, bitmap_format_name(source_format), export_format_name(subtest.export_format), alpha_case_name(source_alpha_case), alpha_case_name(target_alpha_case), flip_y_name(export_flags));

                        auto source_alpha_type = source_alpha_case == Premultiplied::Yes ? Gfx::AlphaType::Premultiplied : Gfx::AlphaType::Unpremultiplied;
                        auto bitmap = MUST(Gfx::Bitmap::create(source_format, source_alpha_type, { 2, 2 }));
                        auto logical_y0 = maybe_flip_y_flag ? 1 : 0;
                        auto logical_y1 = maybe_flip_y_flag ? 0 : 1;
                        bitmap->set_pixel(0, logical_y0, Color::from_bgra(subtest.source_pixels[0]));
                        bitmap->set_pixel(1, logical_y0, Color::from_bgra(subtest.source_pixels[1]));
                        bitmap->set_pixel(0, logical_y1, Color::from_bgra(subtest.source_pixels[2]));
                        bitmap->set_pixel(1, logical_y1, Color::from_bgra(subtest.source_pixels[3]));

                        auto result = MUST(Gfx::export_bitmap_to_byte_buffer(
                            *bitmap,
                            {},
                            subtest.export_format,
                            export_flags,
                            2,
                            2));

                        EXPECT_EQ(result.width, 2);
                        EXPECT_EQ(result.height, 2);
                        EXPECT_EQ(result.buffer.bytes(), subtest.expected_result);
                    }
                }
            }
        }
    }
}

// Rows that take no arithmetic are copied and the others are drawn. Either must give the bytes that drawing all of
// them gives.
TEST_CASE(export_bitmap_to_byte_buffer_copies_what_drawing_gives)
{
    // With this set there is no copy to compare.
    VERIFY(!Core::Environment::has("LADYBIRD_WEBGL_UPLOAD_CONVERSION"sv));

    enum class RowKind : u8 {
        Opaque,
        Transparent,
        OpaqueOrTransparent,
        Translucent,
        TranslucentInFirstPixelOnly,
        TranslucentInLastPixelOnly,
    };
    struct Content {
        StringView name;
        Vector<RowKind> kinds_of_rows;
    };
    Content contents[] = {
        { "opaque"sv, { RowKind::Opaque } },
        { "transparent"sv, { RowKind::Transparent } },
        { "opaque or transparent"sv, { RowKind::OpaqueOrTransparent } },
        { "translucent"sv, { RowKind::Translucent } },
        { "translucent in the first pixel of each row"sv, { RowKind::TranslucentInFirstPixelOnly } },
        { "translucent in the last pixel of each row"sv, { RowKind::TranslucentInLastPixelOnly } },
        // Rows to draw at either edge, alone and next to each other, with rows to copy in between.
        { "rows of every kind"sv, { RowKind::Translucent, RowKind::Opaque, RowKind::OpaqueOrTransparent, RowKind::Translucent, RowKind::TranslucentInLastPixelOnly, RowKind::Transparent, RowKind::Opaque, RowKind::TranslucentInFirstPixelOnly, RowKind::OpaqueOrTransparent, RowKind::Opaque, RowKind::Translucent } },
        { "rows to copy at either edge"sv, { RowKind::Opaque, RowKind::Translucent, RowKind::OpaqueOrTransparent } },
    };

    Gfx::BitmapFormat bitmap_formats[] = {
        Gfx::BitmapFormat::BGRx8888,
        Gfx::BitmapFormat::BGRA8888,
        Gfx::BitmapFormat::RGBx8888,
        Gfx::BitmapFormat::RGBA8888,
    };
    // The formats that are made from 32 bit RGBA, which is what gets copied.
    Gfx::ExportFormat export_formats[] = {
        Gfx::ExportFormat::RGBA8888,
        Gfx::ExportFormat::RGB888,
        Gfx::ExportFormat::RGBA5551,
        Gfx::ExportFormat::Luminance8,
        Gfx::ExportFormat::LuminanceAlpha88,
    };
    // Widths on either side of what is handled several pixels at a time.
    Gfx::IntSize sizes[] = { { 1, 1 }, { 3, 5 }, { 17, 9 }, { 37, 23 }, { 64, 4 }, { 100, 13 } };

    u32 random_state = 0x2f6b1a05;
    auto random_byte = [&] {
        random_state = random_state * 1664525 + 1013904223;
        return static_cast<u8>(random_state >> 16);
    };

    auto combinations = 0;
    auto differences = 0;
    for (auto const& content : contents) {
        for (auto size : sizes) {
            for (auto source_format : bitmap_formats) {
                for (auto source_alpha_type : { Gfx::AlphaType::Premultiplied, Gfx::AlphaType::Unpremultiplied }) {
                    // A premultiplied color is at most its alpha. One that is not should still come out the same.
                    for (auto colors_are_at_most_alpha : { true, false }) {
                        auto bitmap = MUST(Gfx::Bitmap::create(source_format, source_alpha_type, size));
                        for (int y = 0; y < size.height(); ++y) {
                            auto kind = content.kinds_of_rows[y % content.kinds_of_rows.size()];
                            auto* row = bitmap->scanline_u8(y);
                            for (int x = 0; x < size.width(); ++x) {
                                u8 opaque_or_transparent = random_byte() & 1 ? 0xff : 0;
                                u8 translucent = 1 + random_byte() % 254;
                                u8 alpha = 0;
                                switch (kind) {
                                case RowKind::Opaque:
                                    alpha = 0xff;
                                    break;
                                case RowKind::Transparent:
                                    alpha = 0;
                                    break;
                                case RowKind::OpaqueOrTransparent:
                                    alpha = opaque_or_transparent;
                                    break;
                                case RowKind::Translucent:
                                    alpha = x == size.width() / 2 ? translucent : random_byte();
                                    break;
                                case RowKind::TranslucentInFirstPixelOnly:
                                    alpha = x == 0 ? translucent : opaque_or_transparent;
                                    break;
                                case RowKind::TranslucentInLastPixelOnly:
                                    alpha = x == size.width() - 1 ? translucent : opaque_or_transparent;
                                    break;
                                }
                                // NB: The formats without alpha hold 255 in its place, as Bitmap::set_pixel() writes them.
                                //     Skia is told that their pixels are opaque, and takes that byte as the proof.
                                if (source_format == Gfx::BitmapFormat::BGRx8888 || source_format == Gfx::BitmapFormat::RGBx8888)
                                    alpha = 0xff;
                                for (int channel = 0; channel < 3; ++channel) {
                                    auto color = random_byte();
                                    row[x * 4 + channel] = colors_are_at_most_alpha ? min(color, alpha) : color;
                                }
                                row[x * 4 + 3] = alpha;
                            }
                        }

                        for (auto export_format : export_formats) {
                            for (auto export_flags = 0; export_flags < 4; ++export_flags) {
                                auto copied = MUST(Gfx::export_bitmap_to_byte_buffer(*bitmap, {}, export_format, export_flags, {}, {}));
                                auto drawn = MUST(Gfx::export_bitmap_to_byte_buffer_by_drawing(*bitmap, {}, export_format, export_flags, {}, {}));
                                ++combinations;
                                if (copied.width == drawn.width && copied.height == drawn.height && copied.buffer.bytes() == drawn.buffer.bytes())
                                    continue;
                                if (++differences > 20)
                                    continue;
                                size_t first_difference = 0;
                                while (first_difference < min(copied.buffer.size(), drawn.buffer.size()) && copied.buffer[first_difference] == drawn.buffer[first_difference])
                                    ++first_difference;
                                dbgln("Copying differs from drawing: {}, {}x{}, {} {} -> {} {}, {}, colors {}: byte {} of {} is {:#02x} copied and {:#02x} drawn",
                                    content.name, size.width(), size.height(),
                                    source_alpha_type == Gfx::AlphaType::Premultiplied ? "premultiplied"sv : "unpremultiplied"sv, bitmap_format_name(source_format),
                                    export_flags & Gfx::ExportFlags::PremultiplyAlpha ? "premultiplied"sv : "unpremultiplied"sv, export_format_name(export_format),
                                    export_flags & Gfx::ExportFlags::FlipY ? "flip Y"sv : "keep Y"sv,
                                    colors_are_at_most_alpha ? "at most alpha"sv : "of any value"sv,
                                    first_difference, copied.buffer.size(),
                                    first_difference < copied.buffer.size() ? copied.buffer[first_difference] : 0,
                                    first_difference < drawn.buffer.size() ? drawn.buffer[first_difference] : 0);
                            }
                        }
                    }
                }
            }
        }
    }
    dbgln("Compared {} exports, {} differ", combinations, differences);
    EXPECT_EQ(differences, 0);
}

TEST_CASE(export_bitmap_to_float_red_rg)
{
    auto bitmap = MUST(Gfx::Bitmap::create(Gfx::BitmapFormat::RGBA8888, Gfx::AlphaType::Unpremultiplied, { 2, 1 }));
    bitmap->set_pixel(0, 0, Color(255, 0, 50, 255));
    bitmap->set_pixel(1, 0, Color(0, 255, 100, 255));

    auto red_result = MUST(Gfx::export_bitmap_to_byte_buffer(*bitmap, {}, Gfx::ExportFormat::Red32F, 0, 2, 1));
    EXPECT_EQ(red_result.buffer.size(), 2 * sizeof(float));
    float red_values[2];
    ByteReader::load(red_result.buffer.data(), red_values[0]);
    ByteReader::load(red_result.buffer.data() + sizeof(float), red_values[1]);
    EXPECT_APPROXIMATE(red_values[0], 1.0f);
    EXPECT_APPROXIMATE(red_values[1], 0.0f);

    auto rg_result = MUST(Gfx::export_bitmap_to_byte_buffer(*bitmap, {}, Gfx::ExportFormat::RG32F, 0, 2, 1));
    EXPECT_EQ(rg_result.buffer.size(), 4 * sizeof(float));
    float rg_values[4];
    for (size_t i = 0; i < 4; ++i)
        ByteReader::load(rg_result.buffer.data() + i * sizeof(float), rg_values[i]);
    EXPECT_APPROXIMATE(rg_values[0], 1.0f);
    EXPECT_APPROXIMATE(rg_values[1], 0.0f);
    EXPECT_APPROXIMATE(rg_values[2], 0.0f);
    EXPECT_APPROXIMATE(rg_values[3], 1.0f);
}
