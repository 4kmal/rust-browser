/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "HeadlessTest.h"
#include <AK/LexicalPath.h>
#include <AK/ScopeGuard.h>
#include <LibCore/EventLoop.h>
#include <LibGfx/SystemTheme.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebView/Application.h>
#include <LibWebView/HeadlessWebView.h>
#include <LibWebView/Utilities.h>
#include <stdlib.h>

namespace {

class TestApplication : public Test::HeadlessApplication {
    WEB_VIEW_APPLICATION(TestApplication)

public:
    explicit TestApplication(Optional<ByteString> ladybird_binary_path)
        : Test::HeadlessApplication(move(ladybird_binary_path))
    {
    }

    virtual void create_platform_options(WebView::BrowserOptions& browser_options, WebView::RequestServerOptions&, WebView::WebContentOptions& web_content_options) override
    {
        // NB: Without a headless mode, a tab whose process ends shows the crash screen, as a browser window's tab does.
        browser_options.headless_mode.clear();
        browser_options.disable_sql_database = WebView::DisableSQLDatabase::Yes;
        web_content_options.is_test_mode = WebView::IsTestMode::Yes;
    }
};

}

// The Compositor cuts the connection of a page process that sends it what it rejects. The page process takes that for
// the loss of the Compositor, and waits for another one. The browser hears of the cut from the Compositor and ends the
// process, so the tab shows the crash screen, and the page can be loaded again.
TEST_CASE(a_tab_whose_process_the_compositor_cut_off_shows_the_crash_screen)
{
    Test::HeadlessTestEnvironment environment { "TestPageCutOffByCompositor"sv };
    auto const& test_directory = environment.directory();
    VERIFY(setenv("XDG_DATA_HOME", test_directory.characters(), 1) == 0);

    // The Compositor that this starts rejects the first WebGL frame presented to it, and takes the ones after it.
    VERIFY(setenv("LADYBIRD_COMPOSITOR_REJECTS_WEBGL_FRAME", "1", 1) == 0);
    ScopeGuard forget_switch = [] { VERIFY(unsetenv("LADYBIRD_COMPOSITOR_REJECTS_WEBGL_FRAME") == 0); };

    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());
    auto theme_path = LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Default.ini"sv);
    auto theme = TRY_OR_FAIL(Gfx::load_system_theme(theme_path.string()));
    auto view = WebView::HeadlessWebView::create(theme, { 800, 600 });
    size_t loads_finished = 0;
    view->on_load_finish = [&](auto const&) { ++loads_finished; };
    Core::EventLoop::current().spin_until([&] { return loads_finished >= 1; });

    // The page makes its WebGL context and draws a frame at every rendering opportunity once start() is called, and
    // says so after eight of them. A page that gets no context says that instead.
    auto url = URL::Parser::basic_parse(
        "data:text/html,<title>Draws</title><canvas id=c width=64 height=64></canvas><script>"
        "var frames=0;"
        "function start(){"
        "var gl=document.getElementById('c').getContext('webgl');"
        "if(gl===null){alert('none');return;}"
        "function draw(){gl.clearColor(0,frames&1,0,1);gl.clear(gl.COLOR_BUFFER_BIT);frames++;"
        "if(frames===8)alert('drew');requestAnimationFrame(draw);}"
        "draw();}"
        "</script>"sv)
                   .release_value();

    Optional<WebView::ViewImplementation::WebContentCrashReason> crash_reason;
    view->on_web_content_crashed = [&](auto reason) { crash_reason = reason; };
    bool got_no_context = false;
    bool drew_eight_frames = false;
    view->on_request_alert = [&](Utf16String const& message) {
        if (message == "none"_utf16)
            got_no_context = true;
        if (message == "drew"_utf16)
            drew_eight_frames = true;
        view->alert_closed();
    };

    view->load_from_browser_ui(url);
    Core::EventLoop::current().spin_until([&] { return loads_finished >= 2; });
    view->run_javascript("start()"_string);
    Core::EventLoop::current().spin_until([&] { return crash_reason.has_value() || got_no_context; });
    EXPECT(!got_no_context);
    if (got_no_context)
        return;

    EXPECT(crash_reason == WebView::ViewImplementation::WebContentCrashReason::RejectedIPC);
    Core::EventLoop::current().spin_until([&] { return view->crash_overlay_active(); });
    EXPECT_EQ(view->crash_overlay_failed_url(), url.serialize());

    // Loaded again, the page draws on: the frames it presents now come after the one that was rejected.
    crash_reason.clear();
    drew_eight_frames = false;
    view->reload();
    Core::EventLoop::current().spin_until([&] { return loads_finished >= 3; });
    view->run_javascript("start()"_string);
    Core::EventLoop::current().spin_until([&] { return drew_eight_frames || crash_reason.has_value() || got_no_context; });
    EXPECT(drew_eight_frames);
    EXPECT(!crash_reason.has_value());
    EXPECT(!got_no_context);
    EXPECT(!view->crash_overlay_active());

    view->on_request_alert = nullptr;
    view->on_web_content_crashed = nullptr;
}
