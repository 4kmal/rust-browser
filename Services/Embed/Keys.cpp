/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/CharacterTypes.h>
#include <Embed/Keys.h>

namespace Embed {

using Web::UIEvents::KeyCode;
using Web::UIEvents::KeyModifier;
using Web::UIEvents::MouseButton;

// NB: These are the numbers of Windows' virtual-key codes, which the protocol carries as they are.
KeyCode key_code_from_virtual_key(u32 virtual_key)
{
    // The digits, the letters and F1 to F12 have the same numbers in both.
    if ((virtual_key >= 0x30 && virtual_key <= 0x39) || (virtual_key >= 0x41 && virtual_key <= 0x5A) || (virtual_key >= 0x70 && virtual_key <= 0x7B))
        return static_cast<KeyCode>(virtual_key);
    // The digits of the number pad.
    if (virtual_key >= 0x60 && virtual_key <= 0x69)
        return static_cast<KeyCode>(0x30 + (virtual_key - 0x60));

    switch (virtual_key) {
    case 0x08:
        return KeyCode::Key_Backspace;
    case 0x09:
        return KeyCode::Key_Tab;
    case 0x0D:
        return KeyCode::Key_Return;
    case 0x10:
    case 0xA0:
        return KeyCode::Key_LeftShift;
    case 0xA1:
        return KeyCode::Key_RightShift;
    case 0x11:
    case 0xA2:
        return KeyCode::Key_LeftControl;
    case 0xA3:
        return KeyCode::Key_RightControl;
    case 0x12:
    case 0xA4:
        return KeyCode::Key_LeftAlt;
    case 0xA5:
        return KeyCode::Key_RightAlt;
    case 0x13:
        return KeyCode::Key_PauseBreak;
    case 0x14:
        return KeyCode::Key_CapsLock;
    case 0x1B:
        return KeyCode::Key_Escape;
    case 0x20:
        return KeyCode::Key_Space;
    case 0x21:
        return KeyCode::Key_PageUp;
    case 0x22:
        return KeyCode::Key_PageDown;
    case 0x23:
        return KeyCode::Key_End;
    case 0x24:
        return KeyCode::Key_Home;
    case 0x25:
        return KeyCode::Key_Left;
    case 0x26:
        return KeyCode::Key_Up;
    case 0x27:
        return KeyCode::Key_Right;
    case 0x28:
        return KeyCode::Key_Down;
    case 0x2C:
        return KeyCode::Key_PrintScreen;
    case 0x2D:
        return KeyCode::Key_Insert;
    case 0x2E:
        return KeyCode::Key_Delete;
    case 0x5B:
        return KeyCode::Key_LeftSuper;
    case 0x5C:
        return KeyCode::Key_RightSuper;
    case 0x5D:
        return KeyCode::Key_Menu;
    case 0x6A:
        return KeyCode::Key_Asterisk;
    case 0x6B:
        return KeyCode::Key_Plus;
    case 0x6D:
    case 0xBD:
        return KeyCode::Key_Minus;
    case 0x6E:
    case 0xBE:
        return KeyCode::Key_Period;
    case 0x6F:
    case 0xBF:
        return KeyCode::Key_Slash;
    case 0x90:
        return KeyCode::Key_NumLock;
    case 0x91:
        return KeyCode::Key_ScrollLock;
    case 0xBA:
        return KeyCode::Key_Semicolon;
    case 0xBB:
        return KeyCode::Key_Equal;
    case 0xBC:
        return KeyCode::Key_Comma;
    case 0xC0:
        return KeyCode::Key_Backtick;
    case 0xDB:
        return KeyCode::Key_LeftBracket;
    case 0xDC:
        return KeyCode::Key_Backslash;
    case 0xDD:
        return KeyCode::Key_RightBracket;
    case 0xDE:
        return KeyCode::Key_Apostrophe;
    default:
        return KeyCode::Key_Invalid;
    }
}

u32 code_point_of_virtual_key(u32 virtual_key, bool shift)
{
    if (virtual_key >= 0x41 && virtual_key <= 0x5A)
        return shift ? virtual_key : to_ascii_lowercase(virtual_key);
    if (virtual_key >= 0x30 && virtual_key <= 0x39)
        return virtual_key;

    switch (virtual_key) {
    case 0x08:
        return '\b';
    case 0x09:
        return '\t';
    case 0x0D:
        // The same for a keyboard that calls Enter a carriage return and one that calls it a line feed.
        return '\n';
    case 0x1B:
        return 0x1B;
    case 0x20:
        return ' ';
    case 0x2E:
        return 0x7F;
    default:
        return 0;
    }
}

KeyModifier modifiers_from_protocol(u32 modifiers)
{
    auto result = KeyModifier::Mod_None;
    if (modifiers & 1)
        result |= KeyModifier::Mod_Shift;
    if (modifiers & 2)
        result |= KeyModifier::Mod_Ctrl;
    if (modifiers & 4)
        result |= KeyModifier::Mod_Alt;
    if (modifiers & 8)
        result |= KeyModifier::Mod_Super;
    return result;
}

MouseButton buttons_from_protocol(u32 buttons)
{
    return static_cast<MouseButton>(buttons & 0x1Fu);
}

MouseButton button_from_protocol(StringView name)
{
    if (name == "left"sv)
        return MouseButton::Primary;
    if (name == "right"sv)
        return MouseButton::Secondary;
    if (name == "middle"sv)
        return MouseButton::Middle;
    if (name == "back"sv)
        return MouseButton::Backward;
    if (name == "forward"sv)
        return MouseButton::Forward;
    return MouseButton::None;
}

StringView cursor_keyword(Gfx::Cursor const& cursor)
{
    // FIXME: Send a page's own image for the pointer, which the protocol has no message for yet.
    if (!cursor.has<Gfx::StandardCursor>())
        return "default"sv;

    switch (cursor.get<Gfx::StandardCursor>()) {
    case Gfx::StandardCursor::Hidden:
        return "none"sv;
    case Gfx::StandardCursor::Crosshair:
        return "crosshair"sv;
    case Gfx::StandardCursor::IBeam:
        return "text"sv;
    case Gfx::StandardCursor::ResizeHorizontal:
        return "ew-resize"sv;
    case Gfx::StandardCursor::ResizeVertical:
        return "ns-resize"sv;
    case Gfx::StandardCursor::ResizeDiagonalTLBR:
        return "nwse-resize"sv;
    case Gfx::StandardCursor::ResizeDiagonalBLTR:
        return "nesw-resize"sv;
    case Gfx::StandardCursor::ResizeColumn:
        return "col-resize"sv;
    case Gfx::StandardCursor::ResizeRow:
        return "row-resize"sv;
    case Gfx::StandardCursor::Hand:
        return "pointer"sv;
    case Gfx::StandardCursor::Help:
        return "help"sv;
    case Gfx::StandardCursor::OpenHand:
        return "grab"sv;
    case Gfx::StandardCursor::Drag:
        return "grabbing"sv;
    case Gfx::StandardCursor::DragCopy:
        return "copy"sv;
    case Gfx::StandardCursor::DragLink:
        return "alias"sv;
    case Gfx::StandardCursor::Move:
        return "move"sv;
    case Gfx::StandardCursor::Wait:
        return "wait"sv;
    case Gfx::StandardCursor::Progress:
        return "progress"sv;
    case Gfx::StandardCursor::Disallowed:
        return "not-allowed"sv;
    case Gfx::StandardCursor::Eyedropper:
        return "crosshair"sv;
    case Gfx::StandardCursor::ZoomIn:
        return "zoom-in"sv;
    case Gfx::StandardCursor::ZoomOut:
        return "zoom-out"sv;
    case Gfx::StandardCursor::None:
    case Gfx::StandardCursor::Arrow:
        return "default"sv;
    }
    return "default"sv;
}

}
