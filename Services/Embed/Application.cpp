/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <Embed/Application.h>
#include <Embed/Server.h>
#include <LibCore/ArgsParser.h>
#include <LibWebCommon/HTML/PreparedNavigationDescriptor.h>
#include <LibWebView/Options.h>

#include <errno.h>

namespace Embed {

Application::Application(Optional<ByteString> ladybird_binary_path)
    : WebView::Application(move(ladybird_binary_path))
{
}

void Application::create_platform_arguments(Core::ArgsParser& args_parser)
{
    args_parser.add_option(m_pipe_name, "The pipe of the program to draw pages for", "embed-pipe", 0, "name");
}

void Application::create_platform_options(WebView::BrowserOptions& browser_options, WebView::RequestServerOptions&, WebView::WebContentOptions&)
{
    // A browser without a window of its own is what the engine calls headless. The host drives every page, so this is
    // the mode that waits to be driven.
    browser_options.headless_mode = WebView::HeadlessMode::Manual;
    // The host shows the pages to somebody, who hears them as well.
    browser_options.headless_sound = WebView::HeadlessSound::Play;
}

ErrorOr<LexicalPath> Application::default_path_for_downloaded_file(ByteString const&) const
{
    return Error::from_errno(ECANCELED);
}

void Application::open_url_in_new_tab(URL::URL const& url, Web::HTML::ActivateTab, WebView::ViewImplementation const* source_view) const
{
    if (m_server && source_view)
        m_server->did_ask_for_tab(*source_view, url);
}

void Application::open_navigation_in_new_tab(Web::HTML::PreparedNavigationDescriptor navigation, Web::HTML::ActivateTab, WebView::ViewImplementation const* source_view) const
{
    if (m_server && source_view)
        m_server->did_ask_for_tab(*source_view, navigation.url);
}

}
