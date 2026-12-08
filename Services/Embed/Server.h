/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/HashMap.h>
#include <AK/HashTable.h>
#include <AK/JsonObject.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/Optional.h>
#include <Embed/Pipe.h>
#include <Embed/View.h>
#include <LibCore/AnonymousBuffer.h>
#include <LibWebView/Forward.h>

namespace Embed {

// What the helper's exit code tells the host.
enum ExitCode : int {
    // The host said goodbye, or its pipe closed.
    Done = 0,
    ArgumentsOfNoUse = 2,
    PipeNotOpened = 3,
    // The host sent something there is no going on from.
    MessageOfNoUse = 4,
};

// The helper's side of the embed protocol, version 1: the pages it draws for the host, and what the two say to each
// other about them. Fork/embed/protocol.md has the protocol.
class Server {
    AK_MAKE_NONCOPYABLE(Server);
    AK_MAKE_NONMOVABLE(Server);

public:
    static constexpr u32 protocol_version = 1;

    Server(Core::AnonymousBuffer theme, NonnullOwnPtr<Pipe>);
    ~Server();

    // Says hello to the host, and starts to listen to it.
    void start();
    // Closes every page, once the event loop has ended.
    void close_views();

    static JsonObject message_about(StringView type, u32 view);
    void say(JsonObject const&);
    void say_error(StringView about, StringView message, Optional<u32> view = {});

    // A page asked the browser, rather than the engine, for a tab: the host is told as it is of any window.
    void did_ask_for_tab(WebView::ViewImplementation const& source_view, URL::URL const&);

private:
    void did_read_line(ByteString const&);
    void handle(JsonObject const&);
    void create_view(JsonObject const&);
    void handle_for_view(View&, StringView type, JsonObject const&);
    void send_mouse_event(View&, JsonObject const&);
    void send_key_event(View&, JsonObject const&);
    void leave(ExitCode);

    Core::AnonymousBuffer m_theme;
    NonnullOwnPtr<Pipe> m_pipe;
    bool m_host_said_hello { false };
    bool m_is_leaving { false };
    HashMap<u32, NonnullOwnPtr<View>> m_views;
    // NB: The host never uses a view's number twice, so a message about a view that is gone is never taken for a new
    //     view's.
    HashTable<u32> m_used_view_ids;
};

}
