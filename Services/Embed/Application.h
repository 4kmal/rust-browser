/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/Error.h>
#include <AK/LexicalPath.h>
#include <LibWebView/Application.h>

namespace Embed {

class Server;

// The browser around the pages the helper draws, which is as little of one as there can be: it has no window, keeps no
// session, checks for no update and never talks to another browser that uses the same profile.
class Application : public WebView::Application {
    WEB_VIEW_APPLICATION(Application)

public:
    explicit Application(Optional<ByteString> ladybird_binary_path);

    void set_server(Server* server) { m_server = server; }

private:
    virtual void create_platform_arguments(Core::ArgsParser&) override;
    virtual void create_platform_options(WebView::BrowserOptions&, WebView::RequestServerOptions&, WebView::WebContentOptions&) override;

    virtual bool should_coordinate_browser_process() const override { return false; }
    // NB: A permission prompt is one of the things the helper never shows, so nothing may ask the system for one.
    virtual bool should_use_os_geolocation() const override { return false; }

    // The helper saves nothing a page offers.
    virtual ErrorOr<LexicalPath> default_path_for_downloaded_file(ByteString const&) const override;

    // The helper opens no tabs. The host is told of the address, as it is for a window a page asks for.
    virtual void open_url_in_new_tab(URL::URL const&, Web::HTML::ActivateTab, WebView::ViewImplementation const* source_view = nullptr) const override;
    virtual void open_navigation_in_new_tab(Web::HTML::PreparedNavigationDescriptor, Web::HTML::ActivateTab, WebView::ViewImplementation const* source_view = nullptr) const override;

    // Only the option's place among the arguments: main reads the pipe's name before there is an application.
    ByteString m_pipe_name;
    Server* m_server { nullptr };
};

}
