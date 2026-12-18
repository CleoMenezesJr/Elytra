/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibURL/Parser.h>
#include <LibWebView/URL.h>
#include <UI/Gtk/Application.h>
#include <UI/Gtk/BrowserWindow.h>
#include <UI/Gtk/ContextMenu.h>
#include <UI/Gtk/MenuBuilder.h>
#include <UI/Gtk/Tab.h>
#include <UI/Gtk/WebContentView.h>
#include <UI/Qt/ApplicationCore.h>
#include <UI/Qt/HubConnection.h>

namespace Ladybird {

using WebView::ContextMenuKind;
using WebView::ContextMenuMediaAction;
using WebView::ContextMenuRequest;

// NB: A shown menu can outlive its view, so its items find the view again when the user picks them.
template<typename Callback>
static Function<void()> on_view(u64 view_id, Callback callback)
{
    return [view_id, callback = move(callback)]() mutable {
        if (auto* view = RemoteView::find(view_id))
            callback(*view);
    };
}

static void copy_text(ByteString const& text)
{
    if (!text.is_empty())
        ApplicationCore::the_core().copy_text_to_clipboard_for_view(MUST(String::from_byte_string(text)));
}

static void add_copy_url_item(MenuBuilder& menu, StringView label, URL::URL const& url)
{
    menu.add_item(label, [url] { copy_text(WebView::url_text_to_copy(url)); });
}

// A URL from the context menu is the page's, a link's or an image's, so it's navigated to from the page, unless the
// user selected it as text.
static void add_open_in_new_tab_item(MenuBuilder& menu, u64 view_id, StringView label, URL::URL const& url, Optional<Web::HTML::PreparedNavigationDescriptor> const& navigation)
{
    menu.add_item(label, on_view(view_id, [url, navigation](RemoteView& view) {
        if (navigation.has_value())
            view.open_navigation_in_new_tab(*navigation, Web::HTML::ActivateTab::No);
        else
            view.open_url_in_new_tab(url, Web::HTML::ActivateTab::No);
    }));
}

static void add_open_url_items(MenuBuilder& menu, RemoteView& view, URL::URL const& url, Optional<Web::HTML::PreparedNavigationDescriptor> const& navigation)
{
    auto view_id = view.view_id();
    add_open_in_new_tab_item(menu, view_id, "Open Link in New _Tab"sv, url, navigation);
    if (view.is_private() == WebView::IsPrivate::No) {
        menu.add_item("Open Link in New _Window"sv, on_view(view_id, [url, navigation](RemoteView& view) {
            if (navigation.has_value())
                view.open_navigation_in_new_window(*navigation, WebView::IsPrivate::No);
            else
                view.open_url_in_new_window(url, WebView::IsPrivate::No);
        }));
    }
    menu.add_item("Open Link in _Private Window"sv, on_view(view_id, [url, navigation](RemoteView& view) {
        if (!navigation.has_value()) {
            view.open_url_in_new_window(url, WebView::IsPrivate::Yes);
            return;
        }
        // A private window still gets the page as the navigation's initiator, but never the page's URL as its referrer.
        auto private_navigation = *navigation;
        private_navigation.referrer_policy = Web::ReferrerPolicy::ReferrerPolicy::NoReferrer;
        view.open_navigation_in_new_window(move(private_navigation), WebView::IsPrivate::Yes);
    }));
}

static void add_link_items(MenuBuilder& menu, RemoteView& view, Web::HTML::PreparedNavigationDescriptor const& navigation)
{
    auto url = navigation.url;
    auto copy_label = [&] {
        switch (WebView::url_type(url)) {
        case WebView::URLType::Email:
            return "Copy _Email Address"sv;
        case WebView::URLType::Telephone:
            return "Copy _Phone Number"sv;
        case WebView::URLType::Other:
            return "Copy _Link"sv;
        }
        VERIFY_NOT_REACHED();
    }();

    add_open_url_items(menu, view, url, navigation);
    menu.add_section();
    add_copy_url_item(menu, copy_label, url);
    menu.add_item("_Download Linked File"sv, on_view(view.view_id(), [url](RemoteView& view) {
        view.download_url(url, RemoteView::PromptForPath::No);
    }));
    menu.add_item("_Save Link As…"sv, on_view(view.view_id(), [url](RemoteView& view) {
        view.download_url(url, RemoteView::PromptForPath::Yes);
    }));
}

// Text can be edited only in a field, and copied only where there is some.
static void add_text_edit_items(MenuBuilder& menu, u64 view_id, bool is_editable, bool has_selected_text)
{
    if (is_editable)
        menu.add_item("Cu_t"sv, on_view(view_id, [](RemoteView& view) { view.cut_selection(); }), has_selected_text);
    if (is_editable || has_selected_text)
        menu.add_item("_Copy"sv, on_view(view_id, [](RemoteView& view) { view.copy_selection(); }), has_selected_text);
    if (is_editable) {
        menu.add_item("_Paste"sv, on_view(view_id, [](RemoteView& view) { view.paste(Web::Clipboard::PasteMode::AllMimeTypes); }));
        menu.add_item("Paste _Without Formatting"sv, on_view(view_id, [](RemoteView& view) { view.paste(Web::Clipboard::PasteMode::PlainTextOnly); }));
        menu.add_item("Select _All"sv, on_view(view_id, [](RemoteView& view) { view.select_all(); }));
    }
}

static void add_search_item(MenuBuilder& menu, u64 view_id, Optional<String> const& selected_text)
{
    auto const& search_engine = ApplicationCore::settings().search_engine_settings().engine;
    if (!search_engine.has_value() || !selected_text.has_value())
        return;

    auto url = URL::Parser::basic_parse(search_engine->format_search_query_for_navigation(*selected_text));
    if (!url.has_value())
        return;

    // NB: The label shows the page's text, in which an underscore must not become a mnemonic.
    auto label = search_engine->format_search_query_for_display(*selected_text).to_byte_string().replace("_"sv, "__"sv, ReplaceMode::All);
    menu.add_item(label, on_view(view_id, [url = url.release_value()](RemoteView& view) {
        view.open_url_in_new_tab(url, Web::HTML::ActivateTab::Yes);
    }));
}

static void add_spelling_items(MenuBuilder& menu, u64 view_id, ContextMenuRequest const& request)
{
    if (!request.misspelled_word.has_value())
        return;

    menu.add_section();
    for (auto const& guess : request.spelling_guesses) {
        auto label = guess.to_utf8().to_byte_string().replace("_"sv, "__"sv, ReplaceMode::All);
        menu.add_item(label, [view_id, guess] {
            if (auto* hub = HubConnection::the_if_connected())
                hub->async_view_replace_context_menu_misspelling(view_id, guess);
        });
    }
    if (request.spelling_guesses.is_empty())
        menu.add_item("No Guesses Found"sv, [] { }, false);
    menu.add_section();
    menu.add_item("_Ignore Spelling"sv, [view_id, word = *request.misspelled_word] {
        if (auto* hub = HubConnection::the_if_connected())
            hub->async_view_ignore_misspelling(view_id, word);
    });
    menu.add_item("_Learn Spelling"sv, [view_id, word = *request.misspelled_word] {
        if (auto* hub = HubConnection::the_if_connected())
            hub->async_view_learn_misspelling(view_id, word);
    });
}

static void add_copy_link_to_highlight_item(MenuBuilder& menu, u64 view_id, ContextMenuRequest const& request)
{
    // NB: The link is made after the menu opens, so the item copies whatever link the view has by the time it is picked.
    if (!request.makes_link_to_highlight)
        return;
    menu.add_item("Copy Link to _Highlight"sv, on_view(view_id, [](RemoteView& view) {
        if (auto const& url = view.link_to_highlight(); url.has_value())
            copy_text(url->to_byte_string());
    }));
}

// The element is the one under the pointer when the menu opened, so a page that changes while the menu is open still
// has the element the user clicked on.
// NB: The engine only finds the element for a page whose developer tools are open. Otherwise, the tools open and
//     find the element at the point that the menu opened on.
static void add_inspect_element_item(MenuBuilder& menu, u64 view_id, ContextMenuRequest const& request)
{
    menu.add_section();
    // NB: The element opens in the page's own developer tools, under it.
    menu.add_item("I_nspect Element"sv, [view_id, engine_has_element = request.can_inspect_element, position = request.widget_position] {
        auto* view = RemoteView::find(view_id);
        if (!view)
            return;
        Tab* tab = nullptr;
        Application::the().for_each_window([&](BrowserWindow& window) {
            if (!tab)
                tab = window.tab_for_view(*view);
        });
        if (!tab)
            return;
        if (engine_has_element)
            tab->inspect_context_menu_element();
        else
            tab->inspect_element_at(position);
    });
}

static void build_page_menu(MenuBuilder& menu, WebContentView& view, ContextMenuRequest const& request)
{
    auto view_id = view.view_id();
    // The page's own items are left out where the menu is about the text.
    auto is_about_page = !request.is_editable && !request.selected_text.has_value();

    add_spelling_items(menu, view_id, request);
    menu.add_section();
    if (is_about_page) {
        menu.add_item("_Back"sv, on_view(view_id, [](RemoteView& view) { view.traverse_the_history_by_delta(-1); }), view.can_navigate_back());
        menu.add_item("_Forward"sv, on_view(view_id, [](RemoteView& view) { view.traverse_the_history_by_delta(1); }), view.can_navigate_forward());
        menu.add_item("_Reload"sv, on_view(view_id, [](RemoteView& view) { view.reload(); }));
    }
    menu.add_section();
    add_text_edit_items(menu, view_id, request.is_editable, request.selected_text.has_value());
    menu.add_section();
    add_search_item(menu, view_id, request.selected_text);
    add_copy_link_to_highlight_item(menu, view_id, request);
    menu.add_section();
    if (is_about_page)
        menu.add_item("_Save Page As…"sv, on_view(view_id, [](RemoteView& view) { view.download_url(view.url(), RemoteView::PromptForPath::Yes); }), view.url().scheme().is_one_of("http"sv, "https"sv, "file"sv));
    if (is_about_page) {
        menu.add_item("_Take Screenshot…"sv, [view_id] {
            auto* view = RemoteView::find(view_id);
            if (!view)
                return;
            Application::the().for_each_window([&](BrowserWindow& window) {
                if (auto* tab = window.tab_for_view(*view))
                    window.toggle_screenshot(*tab);
            });
        });
    }
    if (is_about_page)
        menu.add_item("_View Page Source"sv, on_view(view_id, [](RemoteView& view) { view.view_source(); }), view.can_view_source());
    // NB: As with the feedback button, the settings decide whether the page offers to report its site.
    if (view.can_report_website_issue() && ApplicationCore::settings().config_variable_as_bool(WebView::ConfigVariableID::ShowFeedbackButton))
        menu.add_item("Report Website _Issue…"sv, on_view(view_id, [](RemoteView& view) { view.report_website_issue(); }));
    add_inspect_element_item(menu, view_id, request);
}

static void build_selected_text_link_menu(MenuBuilder& menu, WebContentView& view, ContextMenuRequest const& request, URL::URL const& url)
{
    auto view_id = view.view_id();
    add_open_url_items(menu, view, url, {});
    menu.add_section();
    add_text_edit_items(menu, view_id, request.is_editable, true);
    menu.add_section();
    add_search_item(menu, view_id, request.selected_text);
    add_copy_link_to_highlight_item(menu, view_id, request);
    add_inspect_element_item(menu, view_id, request);
}

static void build_link_menu(MenuBuilder& menu, WebContentView& view, ContextMenuRequest const& request)
{
    add_link_items(menu, view, *request.link_navigation);
    add_copy_link_to_highlight_item(menu, view.view_id(), request);
    add_inspect_element_item(menu, view.view_id(), request);
}

static void build_image_menu(MenuBuilder& menu, WebContentView& view, ContextMenuRequest const& request)
{
    auto view_id = view.view_id();
    auto const& navigation = *request.navigation;
    auto url = navigation.url;

    if (request.link_navigation.has_value()) {
        add_link_items(menu, view, *request.link_navigation);
        menu.add_section();
    }
    add_open_in_new_tab_item(menu, view_id, "Open _Image in New Tab"sv, url, navigation);
    menu.add_item("_Open Image"sv, on_view(view_id, [navigation](RemoteView& view) { view.load(navigation); }));
    menu.add_section();
    menu.add_item("Copy I_mage"sv, [view_id] {
        if (auto* hub = HubConnection::the_if_connected())
            hub->async_view_copy_context_menu_image(view_id);
    },
        request.image_can_be_copied);
    add_copy_url_item(menu, "Copy Image _Address"sv, url);
    menu.add_item("Save Image _As…"sv, on_view(view_id, [url, image_mime_type = request.image_mime_type](RemoteView& view) {
        view.download_url(url, RemoteView::PromptForPath::Yes, image_mime_type);
    }));
    add_inspect_element_item(menu, view_id, request);
}

static void build_media_menu(MenuBuilder& menu, WebContentView& view, ContextMenuRequest const& request)
{
    auto view_id = view.view_id();
    auto const& media = *request.media;
    auto send = [view_id](ContextMenuMediaAction action) {
        return [view_id, action] {
            if (auto* hub = HubConnection::the_if_connected())
                hub->async_view_do_context_menu_media_action(view_id, action);
        };
    };

    menu.add_item(media.is_playing ? "_Pause"sv : "_Play"sv, send(ContextMenuMediaAction::TogglePlay));
    menu.add_item(media.is_muted ? "Un_mute"sv : "_Mute"sv, send(ContextMenuMediaAction::ToggleMute));
    menu.add_check_item("Show _Controls"sv, media.has_user_agent_controls, send(ContextMenuMediaAction::ToggleControls));
    menu.add_check_item("_Loop"sv, media.is_looping, send(ContextMenuMediaAction::ToggleLoop));

    if (media.playback_rate.has_value()) {
        // The speeds that GNOME's video player offers.
        menu.add_section("Speed"sv);
        static constexpr double speeds[] = { 0.5, 0.75, 1.0, 1.25, 1.5, 2.0 };
        for (auto speed : speeds) {
            auto label = speed == 1.0 ? ByteString { "Normal" } : ByteString::formatted("{}×", speed);
            menu.add_check_item(label, *media.playback_rate == speed, [view_id, speed] {
                if (auto* hub = HubConnection::the_if_connected())
                    hub->async_view_set_context_menu_media_playback_rate(view_id, speed);
            });
        }
    }

    menu.add_section();
    if (media.is_picture_in_picture)
        menu.add_item("Exit P_icture in Picture"sv, send(ContextMenuMediaAction::TogglePictureInPicture));
    else if (media.can_enter_picture_in_picture)
        menu.add_item("P_icture in Picture"sv, send(ContextMenuMediaAction::TogglePictureInPicture));
    if (media.is_video)
        menu.add_item(media.is_fullscreen ? "Exit _Fullscreen"sv : "_Fullscreen"sv, send(ContextMenuMediaAction::ToggleFullscreen));

    menu.add_section();
    if (media.media_url.has_value()) {
        auto url = *media.media_url;
        // NB: The page controls the media URL, so it's opened only as a navigation from the page.
        if (request.navigation.has_value()) {
            add_open_in_new_tab_item(menu, view_id, media.is_video ? "Open Video in New _Tab"sv : "Open Audio in New _Tab"sv, url, request.navigation);
            menu.add_item(media.is_video ? "_Open Video"sv : "_Open Audio"sv, on_view(view_id, [navigation = *request.navigation](RemoteView& view) {
                view.load(navigation);
            }));
        }
        add_copy_url_item(menu, media.is_video ? "Copy Video _Address"sv : "Copy Audio _Address"sv, url);
    }
    add_inspect_element_item(menu, view_id, request);
}

static void build_menu_for_request(MenuBuilder& menu, WebContentView& view, ContextMenuRequest const& request)
{
    switch (request.kind) {
    case ContextMenuKind::Page:
        if (request.selected_text.has_value()) {
            if (auto url = WebView::url_from_text(*request.selected_text); url.has_value()) {
                build_selected_text_link_menu(menu, view, request, *url);
                return;
            }
        }
        break;
    case ContextMenuKind::Link:
        if (request.link_navigation.has_value()) {
            build_link_menu(menu, view, request);
            return;
        }
        break;
    case ContextMenuKind::Image:
        if (request.navigation.has_value()) {
            build_image_menu(menu, view, request);
            return;
        }
        break;
    case ContextMenuKind::Media:
        if (request.media.has_value()) {
            build_media_menu(menu, view, request);
            return;
        }
        break;
    }
    build_page_menu(menu, view, request);
}

// NB: The items of extensions come last, each extension's in a section of its own, named for it once it has more than
//     one. A GtkPopoverMenu that runs actions has no submenus, so the items of a submenu come in order in the section.
void add_extension_menu_items(MenuBuilder& menu, u64 view_id, Vector<WebView::ExtensionMenu> const& extension_menus)
{
    for (auto const& extension_menu : extension_menus) {
        auto const& items = extension_menu.items;
        size_t top_level_count = 0;
        for (auto const& item : items)
            top_level_count += item.parent_id.has_value() ? 0 : 1;
        menu.add_section(top_level_count > 1 ? extension_menu.extension_name.bytes_as_string_view() : StringView {});
        for (auto const& item : items) {
            if (item.type == "separator"sv)
                continue;
            auto has_children = any_of(items, [&](auto const& other) { return other.parent_id == item.id; });
            if (has_children)
                continue;
            auto click = [view_id, item_id = item.id] {
                if (auto* hub = HubConnection::the_if_connected())
                    // FIXME: Pass the modifiers held at the click, which GTK does not give the action of a menu item.
                    hub->async_view_click_extension_menu_item(view_id, item_id, 0);
            };
            // NB: The titles are the extension's text, in which an underscore must not become a mnemonic.
            auto title = item.title.to_byte_string().replace("_"sv, "__"sv, ReplaceMode::All);
            if (item.type.is_one_of("checkbox"sv, "radio"sv))
                menu.add_check_item(title, item.checked, move(click), item.enabled);
            else
                menu.add_item(title, move(click), item.enabled);
        }
    }
}

void build_context_menu(MenuBuilder& menu, WebContentView& view, ContextMenuRequest const& request)
{
    build_menu_for_request(menu, view, request);
    add_extension_menu_items(menu, view.view_id(), request.extension_menus);
}

}
