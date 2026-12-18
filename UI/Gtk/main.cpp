/*
 * Copyright (c) 2026, Johan Dahlin <jdahlin@gmail.com>
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibCore/System.h>
#include <LibMain/Main.h>
#include <LibWebView/GeolocationProviderPortal.h>
#include <UI/Gtk/Application.h>
#include <UI/Gtk/BrowserWindow.h>
#include <UI/Gtk/Extensions.h>
#include <UI/Qt/HubConnection.h>

#include <unistd.h>

ErrorOr<int> ladybird_main(Main::Arguments arguments)
{
    MUST(Core::System::signal(SIGPIPE, SIG_IGN));
    AK::set_rich_debug_enabled(true);

    // Headless mode has no use for a UI, so the Hub takes over this process.
    if (any_of(arguments.strings, [](auto argument) { return argument.starts_with("--headless"sv); })) {
        auto hub_path = TRY(Ladybird::Application::hub_executable_path());
        execv(hub_path.characters(), arguments.argv);
        return Error::from_syscall("execv"sv, errno);
    }

    if (WebView::GeolocationProviderPortal::should_be_used())
        WebView::GeolocationProviderPortal::install();

    OwnPtr<Ladybird::Application> app = TRY(Ladybird::Application::create(arguments));
    if (auto exit_status = app->exit_status_if_done(); exit_status.has_value())
        return *exit_status;

    // NB: A request for a regular tab can arrive while a private window is active.
    app->on_new_tab = [&](auto const& requested_urls) {
        // NB: An extension package opened with the browser is installed, not shown, and a request for nothing else
        //     opens no tab.
        auto urls = Ladybird::Extensions::take_out_packages(requested_urls);
        Ladybird::Extensions::install_taken_out_packages();
        if (urls.is_empty() && !requested_urls.is_empty()) {
            if (auto* window = app->active_window())
                window->present();
            return;
        }
        auto* window = app->non_private_window();
        if (!window) {
            app->new_window(urls);
            return;
        }
        for (size_t i = 0; i < urls.size(); ++i)
            window->new_tab_from_url(urls[i], i == 0 ? Web::HTML::ActivateTab::Yes : Web::HTML::ActivateTab::No);
        window->present();
    };

    app->on_new_window = [&](auto const& requested_urls, WebView::IsPrivate is_private) {
        auto urls = Ladybird::Extensions::take_out_packages(requested_urls);
        Ladybird::Extensions::install_taken_out_packages();
        app->new_window(urls, is_private);
    };

    auto const& browser_options = Ladybird::Application::browser_options();
    auto startup_urls = Ladybird::Extensions::take_out_packages(browser_options.urls);
    auto asked_for_pages = !browser_options.raw_urls.is_empty() && !startup_urls.is_empty();
    // NB: A private launch leaves the regular session for later: it comes back with the first regular window that the
    //     user opens.
    Ladybird::BrowserWindow* restored_window = nullptr;
    if (browser_options.new_window == WebView::NewWindow::Private)
        app->restore_previous_session_with_first_regular_window();
    else
        restored_window = app->restore_previous_session();

    if (browser_options.new_window == WebView::NewWindow::Private) {
        app->new_window(startup_urls, WebView::IsPrivate::Yes);
    } else if (restored_window) {
        // A whole restored session replaces the usual startup tab, so only the URLs the user passed open with it.
        // With only pinned tabs restored, the usual startup tabs open after them. A restart passes on the URLs that the
        // browser was started with, which are among the restored tabs already.
        auto follows_restart = Ladybird::Application::session_store(WebView::IsPrivate::No).follows_restart();
        auto restored_everything = app->launch_restore_policy() == Ladybird::SessionLaunchPolicy::Everything;
        if (!follows_restart && (!restored_everything || asked_for_pages))
            app->open_startup_tabs(*restored_window, startup_urls);
    } else {
        app->new_window(startup_urls);
    }
    // After a crash, a toast offers to restore the tabs that it closed, as in the Qt frontend.
    app->offer_to_restore_unexpectedly_closed_tabs();

    // NB: Messages to the Hub arrive in order, so this comes after whatever these windows have asked to show.
    if (auto* hub = Ladybird::HubConnection::the_if_connected())
        hub->async_ui_did_start();
    Ladybird::Extensions::install_taken_out_packages();

    auto exit_status = TRY(app->execute());
    app = nullptr;
    return exit_status;
}
