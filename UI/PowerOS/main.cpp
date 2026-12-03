/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Hex.h>
#include <AK/LexicalPath.h>
#include <LibCore/Environment.h>
#include <LibCore/EventLoop.h>
#include <LibCore/Process.h>
#include <LibCore/System.h>
#include <LibGfx/SystemTheme.h>
#include <LibIPC/Encoder.h>
#include <LibIPC/Transport.h>
#include <LibMain/Main.h>
#include <LibWebCommon/WebView/Utilities.h>
#include <UI/PowerOS/BrowserWindow.h>
#include <UI/PowerOS/HubConnection.h>

// The PowerOS UI: a window of the system's own gadgets, which shows the page of a view of the Hub's - the browser,
// which this starts as a process of its own, as the Qt UI does on Linux, and talks to over a socket.

static ErrorOr<ByteString> hub_executable_path()
{
    for (auto const& path : TRY(WebView::get_paths_for_helper_process("ladybird-hub"sv))) {
        if (!Core::System::access(path, X_OK).is_error())
            return path;
    }
    return Error::from_string_literal("Unable to find the Hub");
}

// What the Hub is to know of this UI: a window and its pages, with none of the platform's services a desktop has.
static Hub::UIInfo ui_info()
{
    Hub::UIInfo info {};
    info.interface_color_scheme = Web::CSS::PreferredColorScheme::Light;
    info.scrollbars_always_shown = true;
    info.preferred_languages = { "en"_string };
    return info;
}

ErrorOr<int> ladybird_main(Main::Arguments arguments)
{
    MUST(Core::System::signal(SIGPIPE, SIG_IGN));
    AK::set_rich_debug_enabled(true);
    WebView::platform_init();

    auto& event_loop = Core::EventLoop::initialize_for_current_thread();

    IPC::MessageBuffer ui_info_buffer;
    IPC::Encoder encoder { ui_info_buffer };
    TRY(encoder.encode(ui_info()));

    Vector<ByteString> hub_arguments;
    for (auto argument : arguments.strings.slice(1))
        hub_arguments.append(argument);
    hub_arguments.append(ByteString::formatted("--ui-info={}", encode_hex(ui_info_buffer.data().span())));
    hub_arguments.append(ByteString::formatted("--ui-pid={}", Core::System::getpid()));

    // The Hub's end of the socket is handed to it on the same number, which it is told of.
    int socket_fds[2] {};
    TRY(Core::System::socketpair(AF_LOCAL, SOCK_STREAM | SOCK_CLOEXEC, 0, socket_fds));
    Core::ProcessSpawnOptions spawn_options {
        .name = "ladybird-hub"sv,
        .executable = TRY(hub_executable_path()),
        .arguments = hub_arguments,
    };
    spawn_options.file_actions.append(Core::FileAction::DupFd { .write_fd = socket_fds[1], .fd = socket_fds[1] });
    TRY(Core::Environment::set("SOCKET_TAKEOVER"sv, ByteString::formatted("ipc:{}", socket_fds[1]), Core::Environment::Overwrite::Yes));
    auto process = TRY(Core::Process::spawn(spawn_options));
    TRY(Core::Environment::unset("SOCKET_TAKEOVER"sv));
    TRY(Core::System::close(socket_fds[1]));

    auto hub = adopt_ref(*new Ladybird::HubConnection(TRY(IPC::Transport::adopt_fd(socket_fds[0]))));
    // The Hub can find that there is nothing for us to do, as when asked for its usage: it ends then, and how it
    // ended is how we end.
    auto state_or_error = hub->try_initialize();
    if (state_or_error.is_error())
        return TRY(process.wait_for_termination());
    auto state = state_or_error.release_value();
    hub->did_initialize();

    OwnPtr<Ladybird::BrowserWindow> window = TRY(Ladybird::BrowserWindow::create({ 960, 640 }));
    hub->set_window(window.ptr());

    auto theme_path = LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Default.ini"sv);
    auto size = window->viewport_size();
    auto view = hub->create_view({
        .is_private = WebView::IsPrivate::No,
        .device_pixel_ratio = 1.0,
        .maximum_frames_per_second = 60,
        .display_id = {},
        .screen_shows_high_dynamic_range = false,
        .system_theme = TRY(Gfx::load_system_theme(theme_path.string())),
        .screen_rects = WebView::ViewImplementation::ScreenRects { .rects = { { 0, 0, size.width(), size.height() } }, .available_rects = { { 0, 0, size.width(), size.height() } }, .main_screen_index = 0 },
        .owner_view_id = {},
        .websites_prefer_dark = false,
        .is_tab = true,
    });
    window->attach_view(view.view_id());

    // What the browser was started with, or the new tab page.
    auto const& urls = state.urls;
    window->load(urls.is_empty() ? URL::URL::about("newtab"sv) : urls.first());
    hub->async_ui_did_start();

    auto exit_status = event_loop.exec();
    hub->set_window(nullptr);
    window = nullptr;
    return exit_status;
}
