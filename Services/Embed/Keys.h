/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/StringView.h>
#include <AK/Types.h>
#include <LibGfx/Cursor.h>
#include <LibWebCommon/UIEvents/KeyCode.h>
#include <LibWebCommon/UIEvents/MouseButton.h>

namespace Embed {

// The key that a Windows virtual-key code names, or Key_Invalid for one a page has no use for.
Web::UIEvents::KeyCode key_code_from_virtual_key(u32 virtual_key);

// The code point a key carries when its press types no text of its own: what the page reads the key by.
u32 code_point_of_virtual_key(u32 virtual_key, bool shift);

// The protocol counts the modifier keys as Shift 1, Ctrl 2, Alt 4 and Windows 8.
Web::UIEvents::KeyModifier modifiers_from_protocol(u32 modifiers);

// The protocol counts the mouse buttons as the engine does: left 1, right 2, middle 4, back 8, forward 16.
Web::UIEvents::MouseButton buttons_from_protocol(u32 buttons);
Web::UIEvents::MouseButton button_from_protocol(StringView name);

// The CSS `cursor` keyword for the pointer a page asks for.
StringView cursor_keyword(Gfx::Cursor const&);

}
