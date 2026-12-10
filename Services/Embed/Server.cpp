/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Array.h>
#include <AK/JsonArray.h>
#include <AK/JsonValue.h>
#include <AK/Utf16String.h>
#include <AK/Utf8View.h>
#include <Embed/Keys.h>
#include <Embed/Server.h>
#include <LibCore/EventLoop.h>
#include <LibCore/Process.h>
#include <LibCore/Version.h>
#include <LibThreading/Thread.h>
#include <LibURL/URL.h>
#include <LibWebCommon/Page/InputEvent.h>
#include <LibWebView/URL.h>

#include <AK/Windows.h>

namespace Embed {

static constexpr double smallest_pixel_ratio = 0.25;
static constexpr double largest_pixel_ratio = 5;
// How long the helper may take to end once it is to end.
static constexpr u32 milliseconds_to_leave_in = 5000;

// The messages about a view that the host sends once the view exists.
static constexpr Array messages_about_a_view {
    "viewport"sv,
    "navigate"sv,
    "back"sv,
    "forward"sv,
    "reload"sv,
    "stop"sv,
    "mouse"sv,
    "key"sv,
    "text"sv,
    "ime"sv,
    "focus"sv,
    "visible"sv,
    "mute"sv,
    "snapshot"sv,
    "discard"sv,
    "restore"sv,
    "destroy"sv,
    "surface_ack"sv,
    "frame_ack"sv,
};

static StringView string_field(JsonObject const& message, StringView key)
{
    auto value = message.get_string(key);
    return value.has_value() ? value->bytes_as_string_view() : StringView {};
}

static bool is_size_of_a_page(Optional<u32> width, Optional<u32> height, Optional<double> pixel_ratio)
{
    auto is_side = [](Optional<u32> side) {
        return side.has_value() && *side >= 1 && *side <= static_cast<u32>(Surface::largest_side);
    };
    return is_side(width) && is_side(height) && pixel_ratio.has_value() && *pixel_ratio >= smallest_pixel_ratio && *pixel_ratio <= largest_pixel_ratio;
}

Server::Server(Core::AnonymousBuffer theme, NonnullOwnPtr<Pipe> pipe)
    : m_theme(move(theme))
    , m_pipe(move(pipe))
{
}

Server::~Server() = default;

void Server::start()
{
    m_pipe->on_line = [this](ByteString line) {
        did_read_line(line);
    };
    m_pipe->on_end = [this](Pipe::End end) {
        leave(end == Pipe::End::LineTooLong ? ExitCode::MessageOfNoUse : ExitCode::Done);
    };

    auto version = Core::Version::read_long_version_string();
    auto version_number = version.bytes_as_string_view();
    if (version_number.starts_with("Version "sv))
        version_number = version_number.substring_view(8);

    JsonObject hello;
    hello.set("t"sv, "hello"sv);
    hello.set("protocol"sv, protocol_version);
    hello.set("product"sv, "Oxide"sv);
    hello.set("version"sv, version_number);
    hello.set("pid"sv, static_cast<u32>(GetCurrentProcessId()));
    // What this helper does that the first one to speak this protocol did not.
    JsonArray abilities;
    abilities.must_append("sound"sv);
    abilities.must_append("mute"sv);
    hello.set("can"sv, move(abilities));
    say(hello);

    m_pipe->start_reading();
}

void Server::close_views()
{
    m_views.clear();
}

JsonObject Server::message_about(StringView type, u32 view)
{
    JsonObject message;
    message.set("t"sv, type);
    message.set("view"sv, view);
    return message;
}

void Server::say(JsonObject const& message)
{
    if (m_is_leaving)
        return;
    // A host that is gone has nothing more to draw for.
    auto line = message.serialized();
    if (!m_pipe->write_line(line.bytes_as_string_view()))
        leave(ExitCode::Done);
}

void Server::say_error(StringView about, StringView text, Optional<u32> view)
{
    JsonObject message;
    message.set("t"sv, "error"sv);
    message.set("about"sv, about);
    message.set("message"sv, text);
    if (view.has_value())
        message.set("view"sv, *view);
    say(message);
}

void Server::did_ask_for_tab(WebView::ViewImplementation const& source_view, URL::URL const& url)
{
    for (auto& entry : m_views) {
        if (static_cast<WebView::ViewImplementation const*>(entry.value.ptr()) == &source_view) {
            entry.value->tell_of_window_for(url);
            return;
        }
    }
}

void Server::leave(ExitCode exit_code)
{
    if (m_is_leaving)
        return;
    m_is_leaving = true;

    for (auto& entry : m_views)
        entry.value->fall_silent();

    // NB: Ending takes the engine's own processes along. None of them may keep the helper from ending, since the host
    //     has no other sign that it is rid of it.
    auto watchdog = Threading::Thread::construct("Embed leave"sv, [exit_code]() -> intptr_t {
        Sleep(milliseconds_to_leave_in);
        Core::Process::terminate_immediately(exit_code);
    });
    watchdog->start();
    watchdog->detach();

    Core::EventLoop::current().quit(exit_code);
}

void Server::did_read_line(ByteString const& line)
{
    if (m_is_leaving || line.is_empty())
        return;

    auto json = JsonValue::from_string(line);
    if (json.is_error() || !json.value().is_object()) {
        leave(ExitCode::MessageOfNoUse);
        return;
    }
    handle(json.value().as_object());
}

void Server::handle(JsonObject const& message)
{
    auto type = string_field(message, "t"sv);
    if (type.is_empty())
        return;

    // Nothing else is said before both sides have said hello.
    if (!m_host_said_hello) {
        if (type != "hello"sv)
            return;
        auto protocol = message.get_u32("protocol"sv);
        if (!protocol.has_value() || *protocol != protocol_version) {
            leave(ExitCode::Done);
            return;
        }
        m_host_said_hello = true;
        return;
    }

    if (type == "bye"sv) {
        leave(ExitCode::Done);
        return;
    }
    if (type == "create"sv) {
        create_view(message);
        return;
    }
    // A message of a type we do not know is not for us.
    if (!messages_about_a_view.contains_slow(type))
        return;

    auto id = message.get_u32("view"sv);
    auto view = id.has_value() ? m_views.find(*id) : m_views.end();
    if (view == m_views.end()) {
        // The host may still be acknowledging the frames of a view that it has just had destroyed.
        if (type != "surface_ack"sv && type != "frame_ack"sv)
            say_error(type, "There is no such view"sv, id);
        return;
    }
    handle_for_view(*view->value, type, message);
}

void Server::create_view(JsonObject const& message)
{
    auto id = message.get_u32("view"sv);
    if (!id.has_value() || *id == 0 || m_used_view_ids.contains(*id)) {
        say_error("create"sv, "That is not the number of a new view"sv, id);
        return;
    }
    m_used_view_ids.set(*id);

    auto width = message.get_u32("width"sv);
    auto height = message.get_u32("height"sv);
    auto pixel_ratio = message.get_double_with_precision_loss("ratio"sv);
    if (!is_size_of_a_page(width, height, pixel_ratio)) {
        say_error("create"sv, "A page cannot be of that size"sv, id);
        return;
    }

    auto view = View::create(*this, *id, m_theme, { static_cast<int>(*width), static_cast<int>(*height) }, *pixel_ratio);
    auto& created_view = *view;
    m_views.set(*id, move(view));
    say(message_about("created"sv, *id));

    auto url_text = string_field(message, "url"sv);
    if (url_text.is_empty())
        return;
    if (auto url = WebView::sanitize_url(url_text); url.has_value())
        created_view.load_from_browser_ui(*url);
    else
        say_error("navigate"sv, "That is not an address"sv, id);
}

void Server::handle_for_view(View& view, StringView type, JsonObject const& message)
{
    if (type == "viewport"sv) {
        auto width = message.get_u32("width"sv);
        auto height = message.get_u32("height"sv);
        auto pixel_ratio = message.get_double_with_precision_loss("ratio"sv);
        if (!is_size_of_a_page(width, height, pixel_ratio)) {
            say_error(type, "A page cannot be of that size"sv, view.id());
            return;
        }
        view.set_size({ static_cast<int>(*width), static_cast<int>(*height) }, *pixel_ratio);
        return;
    }

    if (type == "navigate"sv) {
        if (auto url = WebView::sanitize_url(string_field(message, "url"sv)); url.has_value())
            view.load_from_browser_ui(*url);
        else
            say_error(type, "That is not an address"sv, view.id());
        return;
    }

    if (type == "back"sv) {
        view.traverse_the_history_by_delta(-1);
        return;
    }
    if (type == "forward"sv) {
        view.traverse_the_history_by_delta(1);
        return;
    }
    if (type == "reload"sv) {
        view.reload();
        return;
    }
    if (type == "stop"sv) {
        view.stop_loading();
        return;
    }

    if (type == "mouse"sv) {
        send_mouse_event(view, message);
        return;
    }
    if (type == "key"sv) {
        send_key_event(view, message);
        return;
    }

    if (type == "text"sv) {
        // FIXME: What the user pastes arrives here too. It should reach the page as a paste, which a page may handle
        //        in its own way.
        if (auto text = string_field(message, "text"sv); !text.is_empty())
            view.commit_text_from_input_method(Utf16String::from_utf8(text));
        return;
    }

    if (type == "ime"sv) {
        auto kind = string_field(message, "kind"sv);
        // FIXME: Place the caret inside the text being composed, which the engine takes no position for.
        if (kind == "set"sv)
            view.set_marked_text_from_input_method(Utf16String::from_utf8(string_field(message, "text"sv)));
        else if (kind == "cancel"sv)
            view.unmark_text_from_input_method();
        else
            say_error(type, "That is not something an input method does"sv, view.id());
        return;
    }

    if (type == "focus"sv) {
        view.set_has_system_focus(message.get_bool("focused"sv).value_or(false));
        return;
    }
    if (type == "visible"sv) {
        view.set_shown(message.get_bool("visible"sv).value_or(true));
        return;
    }
    if (type == "mute"sv) {
        // A message that does not say which is not taken for either: unmuting a page by mistake is heard.
        if (auto muted = message.get_bool("muted"sv); muted.has_value())
            view.set_page_mute_state(*muted ? Web::HTML::MuteState::Muted : Web::HTML::MuteState::Unmuted);
        else
            say_error(type, "A mute needs true or false"sv, view.id());
        return;
    }

    if (type == "snapshot"sv) {
        if (auto snapshot_id = message.get_u64("id"sv); snapshot_id.has_value())
            view.take_snapshot(*snapshot_id);
        else
            say_error(type, "A snapshot needs a number"sv, view.id());
        return;
    }

    if (type == "surface_ack"sv) {
        view.did_open_surface(string_field(message, "name"sv));
        return;
    }
    if (type == "frame_ack"sv) {
        if (auto sequence_number = message.get_u64("seq"sv); sequence_number.has_value())
            view.did_copy_frame(*sequence_number);
        return;
    }

    if (type == "destroy"sv) {
        auto id = view.id();
        view.fall_silent();
        m_views.remove(id);
        say(message_about("destroyed"sv, id));
        return;
    }

    // FIXME: Let a page's processes and memory go for `discard`, and bring the page back for `restore`.
    if (type == "discard"sv || type == "restore"sv) {
        say_error(type, "This version keeps every page loaded"sv, view.id());
        return;
    }
}

void Server::send_mouse_event(View& view, JsonObject const& message)
{
    auto kind = string_field(message, "kind"sv);

    Web::MouseEvent event {};
    if (kind == "move"sv) {
        event.type = Web::MouseEvent::Type::MouseMove;
    } else if (kind == "down"sv) {
        event.type = Web::MouseEvent::Type::MouseDown;
    } else if (kind == "up"sv) {
        event.type = Web::MouseEvent::Type::MouseUp;
    } else if (kind == "wheel"sv) {
        event.type = Web::MouseEvent::Type::MouseWheel;
    } else if (kind == "leave"sv) {
        event.type = Web::MouseEvent::Type::MouseLeave;
    } else {
        say_error("mouse"sv, "That is not something a mouse does"sv, view.id());
        return;
    }

    Gfx::IntPoint position { message.get_i32("x"sv).value_or(0), message.get_i32("y"sv).value_or(0) };
    event.position = position.to_type<Web::DevicePixels>();
    // NB: The host places the page on its own screen, which a page is told nothing of.
    event.screen_position = event.position;
    event.buttons = buttons_from_protocol(message.get_u32("buttons"sv).value_or(0));
    event.modifiers = modifiers_from_protocol(message.get_u32("mods"sv).value_or(0));

    if (kind == "down"sv || kind == "up"sv) {
        event.button = button_from_protocol(string_field(message, "button"sv));
        event.click_count = clamp(message.get_i32("clicks"sv).value_or(1), 1, 3);
    }

    if (kind == "wheel"sv) {
        // The host counts the wheel's travel in device pixels, and the engine in the pixels of a page that is not
        // scaled.
        auto pixel_ratio = view.device_pixel_ratio();
        event.wheel_delta_x = message.get_i32("dx"sv).value_or(0) / pixel_ratio;
        event.wheel_delta_y = message.get_i32("dy"sv).value_or(0) / pixel_ratio;
        event.wheel_tick_120ths_x = Web::wheel_tick_120ths_from_pixel_delta(event.wheel_delta_x, Web::WheelDeltaPrecision::Discrete);
        event.wheel_tick_120ths_y = Web::wheel_tick_120ths_from_pixel_delta(event.wheel_delta_y, Web::WheelDeltaPrecision::Discrete);
        event.wheel_delta_precision = Web::WheelDeltaPrecision::Discrete;
    }

    view.enqueue_input_event(move(event));
}

void Server::send_key_event(View& view, JsonObject const& message)
{
    auto kind = string_field(message, "kind"sv);
    auto virtual_key = message.get_u32("vk"sv);
    if ((kind != "down"sv && kind != "up"sv) || !virtual_key.has_value()) {
        say_error("key"sv, "That is not something a key does"sv, view.id());
        return;
    }
    auto is_press = kind == "down"sv;

    auto modifiers = modifiers_from_protocol(message.get_u32("mods"sv).value_or(0));
    auto has_shortcut_modifier = (modifiers & (Web::UIEvents::Mod_Ctrl | Web::UIEvents::Mod_Alt | Web::UIEvents::Mod_Super)) != 0;

    // What the press types, which is nothing for a release.
    auto text = is_press ? string_field(message, "text"sv) : StringView {};
    u32 first_code_point = 0;
    size_t code_point_count = 0;
    for (auto code_point : Utf8View { text }) {
        if (code_point_count == 0)
            first_code_point = code_point;
        ++code_point_count;
    }

    Web::KeyEvent event {};
    event.type = is_press ? Web::KeyEvent::Type::KeyDown : Web::KeyEvent::Type::KeyUp;
    event.key = key_code_from_virtual_key(*virtual_key);
    event.modifiers = modifiers;
    event.repeat = is_press && message.get_bool("repeat"sv).value_or(false);

    if (code_point_count == 1) {
        event.code_point = first_code_point;
        event.should_insert_text = true;
    } else if (code_point_count == 0) {
        // A key that types nothing by itself is still read by its character: Enter, Tab and the like do their work
        // through it, and a shortcut is told by its letter.
        event.code_point = code_point_of_virtual_key(*virtual_key, (modifiers & Web::UIEvents::Mod_Shift) != 0);
        auto is_letter_or_digit = event.code_point > ' ' && event.code_point != 0x7F;
        event.should_insert_text = is_press && event.code_point != 0 && !is_letter_or_digit && !has_shortcut_modifier;
    }
    view.enqueue_input_event(move(event));

    // A press that types more than one character types them after the key itself.
    if (code_point_count > 1)
        view.commit_text_from_input_method(Utf16String::from_utf8(text));
}

}
