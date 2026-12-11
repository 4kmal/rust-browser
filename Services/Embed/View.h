/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Forward.h>
#include <AK/Optional.h>
#include <AK/OwnPtr.h>
#include <AK/Vector.h>
#include <Embed/Surface.h>
#include <LibCore/Forward.h>
#include <LibGfx/Rect.h>
#include <LibWebView/HeadlessWebView.h>

namespace Embed {

class Server;

// A page of the host's. Its frames go to the host in a surface, and what the page tells a browser's window goes there
// as messages.
class View final : public WebView::HeadlessWebView {
public:
    static NonnullOwnPtr<View> create(Server&, u32 id, Core::AnonymousBuffer theme, Web::DevicePixelSize, double device_pixel_ratio);
    virtual ~View() override;

    u32 id() const { return m_id; }

    void set_size(Web::DevicePixelSize, double device_pixel_ratio);
    // A page that is not shown sends no frames, other than the ones the host asks for.
    void set_shown(bool);
    // Sends all of the page as a frame that carries this number.
    void take_snapshot(u64 snapshot_id);

    void did_open_surface(StringView name);
    void did_copy_frame(u64 sequence_number);

    // The page asked for a window at that address, which the host is told and the helper does not open.
    void tell_of_window_for(URL::URL const&);

    // Stops the view from telling the host anything more, before it goes.
    void fall_silent();

private:
    View(Server&, u32 id, Core::AnonymousBuffer theme, Web::DevicePixelSize, double device_pixel_ratio);

    // ^ViewImplementation
    virtual void did_accept_presented_backing_store(i32 bitmap_id, Gfx::IntRect damage_rect) override;
    virtual void insert_clipboard_item(Web::Clipboard::SystemClipboardItem) override;

    String open_window_for(WebView::CanonicalTraversable&);

    void tell(JsonObject);
    void report_history();
    void report_audibility(bool is_audible);
    void schedule_frame_flush();
    void flush_frame();

    Server& m_server;
    u32 m_id { 0 };
    bool m_silent { false };
    bool m_shown { true };

    bool m_has_reported_history { false };
    bool m_can_go_back { false };
    bool m_can_go_forward { false };
    // What the host was last told of the page's sound, and the timer that looks again after a crash.
    bool m_is_audible { false };
    RefPtr<Core::Timer> m_audibility_timer;

    // The surface the host reads frames from, and the one that takes its place once the host has opened it.
    OwnPtr<Surface> m_surface;
    OwnPtr<Surface> m_next_surface;
    u64 m_surface_count { 0 };

    bool m_frame_flush_scheduled { false };
    // Nothing is written to the surface between a frame and the host's word that it copied the frame.
    Optional<u64> m_frame_in_flight;
    u64 m_frame_count { 0 };
    // The part of the page that changed since the last frame the host was sent.
    Optional<Gfx::IntRect> m_pending_damage;
    bool m_whole_frame_is_pending { true };
    Vector<u64> m_pending_snapshots;
    RefPtr<Core::Timer> m_snapshot_timer;
    bool m_snapshots_wait_no_longer { false };
    bool m_told_of_frames_out_of_reach { false };
};

}
