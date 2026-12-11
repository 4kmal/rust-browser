/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonObject.h>
#include <Embed/Keys.h>
#include <Embed/Server.h>
#include <Embed/View.h>
#include <LibCore/EventLoop.h>
#include <LibCore/Timer.h>
#include <LibGfx/Bitmap.h>
#include <LibGfx/SharedImageBuffer.h>
#include <LibURL/URL.h>
#include <LibWebCommon/HTML/ColorPickerUpdateState.h>
#include <LibWebCommon/HTML/VisibilityState.h>
#include <LibWebView/PageBackingStores.h>
#include <LibWebView/TabIndicators.h>

namespace Embed {

// How long a window a page asked for may take to say where it goes.
static constexpr auto time_for_a_window_to_go_somewhere = AK::Duration::from_seconds(3);
// How long a snapshot waits for a frame of the size the host asked for last. The host gives up after 1.2 seconds.
static constexpr auto time_for_a_snapshot_to_wait = AK::Duration::from_milliseconds(800);

// The helper opens no windows. A window that a page asks for lives only until it says where it goes, which the host is
// told, and is closed then: the host decides whether that address gets a page of its own.
class RequestedWindow final : public WebView::HeadlessWebView {
public:
    static NonnullOwnPtr<RequestedWindow> create(Core::AnonymousBuffer theme, Web::DevicePixelSize size, WebView::CanonicalTraversable& traversable)
    {
        auto window = adopt_own(*new RequestedWindow(move(theme), size));
        window->initialize_tab(Web::HTML::VisibilityState::Visible, traversable);
        // Nobody sees this window, and the host cannot mute a page it was never told of: it is not heard either.
        window->set_page_mute_state(Web::HTML::MuteState::Muted);
        window->m_give_up_timer = Core::Timer::create_single_shot(time_for_a_window_to_go_somewhere, [weak_window = window->make_weak_ptr<RequestedWindow>()] {
            if (weak_window)
                weak_window->close_soon();
        });
        window->m_give_up_timer->start();
        return window;
    }

    Function<void(URL::URL const&)> on_destination;

private:
    RequestedWindow(Core::AnonymousBuffer theme, Web::DevicePixelSize size)
        : WebView::HeadlessWebView(move(theme), size)
    {
        // A window that is about to go opens no windows of its own.
        on_new_web_view = [](auto, auto, auto&) {
            return String {};
        };

        on_url_change = [this](URL::URL const& url) {
            if (m_told_of_destination || url.equals(URL::about_blank()))
                return;
            m_told_of_destination = true;
            if (on_destination)
                on_destination(url);
            close_soon();
        };
    }

    void close_soon()
    {
        if (handle().is_empty() || !page().is_open())
            return;
        request_close();
        schedule_forced_close();
    }

    bool m_told_of_destination { false };
    RefPtr<Core::Timer> m_give_up_timer;
};

NonnullOwnPtr<View> View::create(Server& server, u32 id, Core::AnonymousBuffer theme, Web::DevicePixelSize size, double device_pixel_ratio)
{
    auto view = adopt_own(*new View(server, id, move(theme), size, device_pixel_ratio));
    view->initialize_tab(Web::HTML::VisibilityState::Visible);
    // The host reads frames from memory it shares with us, which a frame in GPU memory is not in.
    view->set_presents_from_cpu_memory(true);
    return view;
}

View::View(Server& server, u32 id, Core::AnonymousBuffer theme, Web::DevicePixelSize size, double device_pixel_ratio)
    : WebView::HeadlessWebView(move(theme), size)
    , m_server(server)
    , m_id(id)
{
    m_device_pixel_ratio = device_pixel_ratio;

    on_title_change = [this](Utf16String const& title) {
        auto message = Server::message_about("title"sv, m_id);
        message.set("title"sv, title.to_utf8());
        tell(move(message));
    };

    on_url_change = [this](URL::URL const& url) {
        auto message = Server::message_about("address"sv, m_id);
        message.set("url"sv, url.to_string());
        tell(move(message));
        report_history();
    };

    on_loading_state_change = [this](bool is_loading) {
        auto message = Server::message_about("loading"sv, m_id);
        message.set("loading"sv, is_loading);
        tell(move(message));
        report_history();
    };

    on_top_level_navigation_commit = [this] {
        report_history();
    };

    on_browser_history_traversal_complete = [this] {
        report_history();
    };

    on_cursor_change = [this](Gfx::Cursor const& cursor) {
        auto message = Server::message_about("cursor"sv, m_id);
        message.set("cursor"sv, cursor_keyword(cursor));
        tell(move(message));
    };

    on_tab_indicator_change = [this](WebView::TabIndicator indicator, bool is_visible) {
        if (indicator == WebView::TabIndicator::PlayingAudio)
            report_audibility(is_visible);
    };

    on_close = [this] {
        tell(Server::message_about("close"sv, m_id));
    };

    on_web_content_crashed = [this](WebContentCrashReason reason) {
        auto message = Server::message_about("crash"sv, m_id);
        switch (reason) {
        case WebContentCrashReason::ProcessCrash:
            message.set("reason"sv, "The page's process ended"sv);
            break;
        case WebContentCrashReason::RejectedIPC:
            message.set("reason"sv, "The page's process was stopped for what it sent"sv);
            break;
        case WebContentCrashReason::ExceededMemoryLimit:
            message.set("reason"sv, "The page's process used too much memory"sv);
            break;
        }
        tell(move(message));

        // The engine keeps a page's sound indicator up for a while after the page stopped (TabIndicators::LINGER),
        // and only then reports the change. A page whose process ended plays nothing, so the host is told with the
        // crash.
        if (!m_is_audible)
            return;
        report_audibility(false);

        // NB: The engine loads the page again by itself. If that page plays while the indicator is still up, the
        //     engine sees no change and reports none, so we look once the indicator would have gone.
        if (!m_audibility_timer) {
            m_audibility_timer = Core::Timer::create_single_shot(WebView::TabIndicators::LINGER, [weak_this = make_weak_ptr<View>()] {
                if (weak_this)
                    weak_this->report_audibility(weak_this->is_playing_audio());
            });
        }
        m_audibility_timer->restart();
    };

    on_new_web_view = [this](auto, auto, WebView::CanonicalTraversable& traversable) {
        return open_window_for(traversable);
    };

    // The helper shows no dialogs, so a page's dialog is closed as soon as it opens: a confirmation is declined and a
    // question gets no answer.
    on_request_alert = [this](auto const&) {
        Core::deferred_invoke([weak_this = make_weak_ptr<View>()] {
            if (weak_this)
                weak_this->alert_closed();
        });
    };

    on_request_confirm = [this](auto const&) {
        Core::deferred_invoke([weak_this = make_weak_ptr<View>()] {
            if (weak_this)
                weak_this->confirm_closed(false);
        });
    };

    on_request_prompt = [this](auto const&, auto const&) {
        Core::deferred_invoke([weak_this = make_weak_ptr<View>()] {
            if (weak_this)
                weak_this->prompt_closed({});
        });
    };

    // FIXME: Tell the host of these, so that it can show the choice itself. Until then nothing is chosen.
    on_request_file_picker = [this](auto const&, auto) {
        Core::deferred_invoke([weak_this = make_weak_ptr<View>()] {
            if (weak_this)
                weak_this->file_picker_closed({});
        });
    };

    on_request_color_picker = [this](auto) {
        Core::deferred_invoke([weak_this = make_weak_ptr<View>()] {
            if (weak_this)
                weak_this->color_picker_update({}, Web::HTML::ColorPickerUpdateState::Closed);
        });
    };

    on_request_select_dropdown = [this](auto, auto, auto) {
        Core::deferred_invoke([weak_this = make_weak_ptr<View>()] {
            if (weak_this)
                weak_this->select_dropdown_closed({});
        });
    };
}

View::~View() = default;

void View::tell(JsonObject message)
{
    if (!m_silent)
        m_server.say(message);
}

void View::fall_silent()
{
    m_silent = true;
}

String View::open_window_for(WebView::CanonicalTraversable& traversable)
{
    auto window = RequestedWindow::create(m_theme, m_viewport_size, traversable);
    window->on_destination = [this](URL::URL const& url) {
        tell_of_window_for(url);
    };
    return adopt_child_web_view(move(window)).handle();
}

void View::tell_of_window_for(URL::URL const& url)
{
    // NB: The engine opens a window only for a page that the user's input reached, unless popups are allowed.
    auto message = Server::message_about("new_window"sv, m_id);
    message.set("url"sv, url.to_string());
    message.set("user"sv, true);
    tell(move(message));
}

void View::report_history()
{
    auto can_go_back = !session_history_traversal_items(-1).is_empty();
    auto can_go_forward = !session_history_traversal_items(1).is_empty();
    // NB: The first report is sent whatever it says. A host that had another helper before this one may still hold
    //     what that helper's view could do.
    if (m_has_reported_history && can_go_back == m_can_go_back && can_go_forward == m_can_go_forward)
        return;

    m_has_reported_history = true;
    m_can_go_back = can_go_back;
    m_can_go_forward = can_go_forward;
    auto message = Server::message_about("history"sv, m_id);
    message.set("back"sv, can_go_back);
    message.set("forward"sv, can_go_forward);
    tell(move(message));
}

void View::report_audibility(bool is_audible)
{
    if (is_audible == m_is_audible)
        return;

    m_is_audible = is_audible;
    auto message = Server::message_about("audible"sv, m_id);
    message.set("audible"sv, is_audible);
    tell(move(message));
}

void View::set_size(Web::DevicePixelSize size, double device_pixel_ratio)
{
    if (size == m_viewport_size && device_pixel_ratio == m_device_pixel_ratio)
        return;

    m_device_pixel_ratio = device_pixel_ratio;
    reset_viewport_size(size);
}

void View::set_shown(bool shown)
{
    if (m_shown == shown)
        return;

    m_shown = shown;
    set_system_visibility_state(shown ? Web::HTML::VisibilityState::Visible : Web::HTML::VisibilityState::Hidden);
    if (shown) {
        m_whole_frame_is_pending = true;
        schedule_frame_flush();
    }
}

void View::take_snapshot(u64 snapshot_id)
{
    m_pending_snapshots.append(snapshot_id);

    // A page that is being given another size answers with a frame of that size, unless it takes too long over it.
    if (!m_snapshot_timer) {
        m_snapshot_timer = Core::Timer::create_single_shot(time_for_a_snapshot_to_wait, [weak_this = make_weak_ptr<View>()] {
            if (!weak_this)
                return;
            weak_this->m_snapshots_wait_no_longer = true;
            weak_this->flush_frame();
        });
    }
    if (!m_snapshot_timer->is_active())
        m_snapshot_timer->start();

    schedule_frame_flush();
}

void View::did_open_surface(StringView name)
{
    if (!m_next_surface || m_next_surface->name() != name)
        return;

    m_surface = m_next_surface.release_nonnull();
    m_whole_frame_is_pending = true;
    flush_frame();
}

void View::did_copy_frame(u64 sequence_number)
{
    if (!m_frame_in_flight.has_value() || *m_frame_in_flight != sequence_number)
        return;

    m_frame_in_flight.clear();
    if (m_whole_frame_is_pending || m_pending_damage.has_value() || !m_pending_snapshots.is_empty())
        flush_frame();
}

void View::did_accept_presented_backing_store(i32, Gfx::IntRect damage_rect)
{
    m_pending_damage = m_pending_damage.has_value() ? m_pending_damage->united(damage_rect) : damage_rect;
    schedule_frame_flush();
}

void View::schedule_frame_flush()
{
    if (m_frame_flush_scheduled)
        return;

    m_frame_flush_scheduled = true;
    Core::deferred_invoke([weak_this = make_weak_ptr<View>()] {
        if (!weak_this)
            return;
        weak_this->m_frame_flush_scheduled = false;
        weak_this->flush_frame();
    });
}

void View::flush_frame()
{
    if (m_silent)
        return;
    if (!m_shown && m_pending_snapshots.is_empty())
        return;
    // One frame is on its way at most, and none is while the host has yet to open the surface for it.
    if (m_frame_in_flight.has_value() || m_next_surface)
        return;

    auto frame = backing_stores().displayed_frame();
    if (!frame.has_value() || !frame->shared_image_buffer)
        return;
    auto bitmap = frame->shared_image_buffer->bitmap_if_present();
    if (!bitmap) {
        if (!m_told_of_frames_out_of_reach) {
            m_told_of_frames_out_of_reach = true;
            m_server.say_error("frame"sv, "The page's frames are not in memory that can be shared"sv, m_id);
        }
        return;
    }

    // A backing store may be larger than the frame painted into it.
    Gfx::IntSize size {
        min(min(frame->size.width(), bitmap->width()), Surface::largest_side),
        min(min(frame->size.height(), bitmap->height()), Surface::largest_side),
    };
    if (size.is_empty())
        return;
    Gfx::IntRect whole_frame { {}, size };

    if (!m_surface || m_surface->size() != size) {
        auto surface = Surface::create(m_id, ++m_surface_count, size);
        if (surface.is_error()) {
            m_server.say_error("surface"sv, "The memory for the page's frames could not be made"sv, m_id);
            return;
        }
        m_next_surface = surface.release_value();
        // NB: The frame goes into the surface again once the host has opened it, as part of the first frame message.
        m_next_surface->copy_from(*bitmap, whole_frame);

        auto message = Server::message_about("surface"sv, m_id);
        message.set("name"sv, m_next_surface->name());
        message.set("width"sv, size.width());
        message.set("height"sv, size.height());
        message.set("stride"sv, m_next_surface->stride());
        tell(move(message));
        return;
    }

    // A snapshot the host asked for after it asked for another size is a frame of that size.
    Optional<u64> snapshot_id;
    if (!m_pending_snapshots.is_empty()) {
        auto ratio_difference = frame->device_pixel_ratio - m_device_pixel_ratio;
        auto is_of_the_size_asked_for = frame->size == m_viewport_size.to_type<int>() && ratio_difference < 0.001 && ratio_difference > -0.001;
        if (is_of_the_size_asked_for || m_snapshots_wait_no_longer || !m_shown)
            snapshot_id = m_pending_snapshots.take_first();
        if (m_pending_snapshots.is_empty()) {
            m_snapshots_wait_no_longer = false;
            if (m_snapshot_timer)
                m_snapshot_timer->stop();
        }
    }

    auto damage = whole_frame;
    if (!m_whole_frame_is_pending && !snapshot_id.has_value())
        damage = m_pending_damage.value_or({}).intersected(whole_frame);
    if (damage.is_empty()) {
        m_pending_damage.clear();
        return;
    }

    m_surface->copy_from(*bitmap, damage);
    m_pending_damage.clear();
    m_whole_frame_is_pending = false;

    m_frame_in_flight = ++m_frame_count;
    auto message = Server::message_about("frame"sv, m_id);
    message.set("seq"sv, *m_frame_in_flight);
    message.set("x"sv, damage.x());
    message.set("y"sv, damage.y());
    message.set("width"sv, damage.width());
    message.set("height"sv, damage.height());
    if (snapshot_id.has_value())
        message.set("snapshot"sv, *snapshot_id);
    tell(move(message));
}

void View::insert_clipboard_item(Web::Clipboard::SystemClipboardItem item)
{
    // The clipboard is the host's. It is told of the text, and what a page reads back stays inside the helper.
    for (auto const& representation : item.system_clipboard_representations) {
        auto const* text = representation.data.get_pointer<ByteString>();
        if (representation.name != "text/plain"sv || !text)
            continue;

        auto message = Server::message_about("clipboard"sv, m_id);
        message.set("text"sv, String::from_utf8_with_replacement_character(text->view()));
        tell(move(message));
        break;
    }

    HeadlessWebView::insert_clipboard_item(move(item));
}

}
