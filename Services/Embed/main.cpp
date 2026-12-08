/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/LexicalPath.h>
#include <Embed/Application.h>
#include <Embed/Pipe.h>
#include <Embed/Server.h>
#include <LibCore/EventLoop.h>
#include <LibGfx/SystemTheme.h>
#include <LibMain/Main.h>
#include <LibWebView/Utilities.h>

#include <AK/Windows.h>

// The engine's processes are the helper's to end. They end with the helper however it ends, since the system closes
// the job with the last handle to it, which is ours.
static void keep_our_processes_in_a_job()
{
    auto* job = CreateJobObjectW(nullptr, nullptr);
    if (!job)
        return;

    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits {};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)) || !AssignProcessToJobObject(job, GetCurrentProcess()))
        CloseHandle(job);
}

// Pages are shown light or dark as Windows asks of programs, read once: the helper does not follow a later change.
static bool windows_asks_programs_to_be_dark()
{
    DWORD programs_are_light = 1;
    DWORD size = sizeof(programs_are_light);
    auto status = RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &programs_are_light, &size);
    return status == ERROR_SUCCESS && programs_are_light == 0;
}

ErrorOr<int> ladybird_main(Main::Arguments arguments)
{
    static constexpr auto pipe_option = "--embed-pipe="sv;
    static constexpr auto prefix_of_a_pipe = "\\\\.\\pipe\\"sv;

    Optional<StringView> pipe_name;
    for (auto argument : arguments.strings) {
        if (argument.starts_with(pipe_option))
            pipe_name = argument.substring_view(pipe_option.length());
    }
    if (!pipe_name.has_value() || !pipe_name->starts_with(prefix_of_a_pipe) || pipe_name->length() == prefix_of_a_pipe.length())
        return static_cast<int>(Embed::ExitCode::ArgumentsOfNoUse);

    // NB: Before anything else, so that a host whose pipe is not there costs us no processes.
    auto pipe = Embed::Pipe::open(*pipe_name);
    if (pipe.is_error())
        return static_cast<int>(Embed::ExitCode::PipeNotOpened);

    keep_our_processes_in_a_job();

    auto app = TRY(Embed::Application::create(arguments, OptionalNone {}));

    auto theme_name = windows_asks_programs_to_be_dark() ? "Dark.ini"sv : "Default.ini"sv;
    auto theme_path = LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, theme_name);
    auto theme = TRY(Gfx::load_system_theme(theme_path.string()));

    Embed::Server server { move(theme), pipe.release_value() };
    app->set_server(&server);
    server.start();

    // NB: Not Application::execute(), which opens a page of its own for a headless browser.
    auto exit_code = Core::EventLoop::current().exec();

    server.close_views();
    app->set_server(nullptr);
    return exit_code;
}
