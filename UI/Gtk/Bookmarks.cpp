/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/NumericLimits.h>
#include <AK/StringBuilder.h>
#include <LibWebView/FaviconStore.h>
#include <LibWebView/HistoryStore.h>
#include <LibWebView/URL.h>
#include <UI/Gtk/Application.h>
#include <UI/Gtk/BrowserWindow.h>
#include <UI/Gtk/Bookmarks.h>
#include <UI/Gtk/MenuBuilder.h>
#include <UI/Gtk/Tab.h>

#include <adwaita.h>
#include <string.h>

namespace Ladybird::Bookmarks {

static BookmarkStore& store()
{
    return ApplicationCore::bookmark_store();
}

// NB: The dialogs belong to the tab on display, which is the one the user acted in.
static GtkWidget* dialog_parent()
{
    if (auto* tab = Application::the().active_tab())
        return tab->view().widget();
    return nullptr;
}

// A new bookmark takes the favicon of its page from the history, or else that of its site, or that of the page on
// display, so that it has one before the user visits it again.
static void load_cached_favicon(BookmarkItem::Bookmark& bookmark)
{
    if (bookmark.favicon_hash.has_value() && !bookmark.favicon_is_site_fallback)
        return;

    auto& history = ApplicationCore::history_store();
    auto& favicon_store = ApplicationCore::favicon_store(WebView::IsPrivate::No);

    auto find_page_favicon = [&history](URL::URL const& url) -> Optional<ByteBuffer> {
        if (auto entry = history.entry_for_url(url); entry.has_value() && !entry->favicon_root_site.has_value())
            return move(entry->favicon_png);
        return {};
    };

    auto page_url = WebView::favicon_page_url(bookmark.url);
    auto page_favicon = find_page_favicon(bookmark.url);
    if (!page_favicon.has_value() && bookmark.url.includes_credentials())
        page_favicon = find_page_favicon(page_url);
    if (page_favicon.has_value()) {
        if (auto hash = favicon_store.add_favicon(page_favicon.release_value()); hash.has_value()) {
            bookmark.favicon_hash = move(hash);
            bookmark.favicon_is_site_fallback = false;
            return;
        }
    }

    if (bookmark.favicon_hash.has_value())
        return;

    if (auto favicon = history.root_favicon_for_url(bookmark.url); favicon.has_value()) {
        bookmark.favicon_hash = favicon_store.add_favicon(favicon.release_value());
        bookmark.favicon_is_site_fallback = bookmark.favicon_hash.has_value();
        return;
    }

    // NB: A loaded page can have an icon even when history is disabled.
    auto* tab = Application::the().active_tab();
    if (!tab)
        return;
    auto& view = tab->view();
    if (view.is_private() == WebView::IsPrivate::No && WebView::favicon_page_url(view.url()).equals(page_url, URL::ExcludeFragment::Yes)) {
        bookmark.favicon_hash = view.favicon_hash();
        bookmark.favicon_is_site_fallback = view.favicon_is_root();
    }
}

void add_bookmark(BookmarkItem::Bookmark bookmark, Optional<String const&> target_folder_id)
{
    load_cached_favicon(bookmark);
    store().add_bookmark(move(bookmark.url), move(bookmark.title), move(bookmark.favicon_hash), target_folder_id, bookmark.favicon_is_site_fallback);
}

static ByteString text_of(GtkWidget* editable)
{
    auto const* text = gtk_editable_get_text(GTK_EDITABLE(editable));
    return ByteString { text, strlen(text) };
}

static Optional<String> optional_text(StringView text)
{
    auto trimmed = text.trim_whitespace();
    if (trimmed.is_empty())
        return {};
    return MUST(String::from_utf8(trimmed));
}

// The folders that an item can go in, as a list of a dropdown: the top of the bookmarks, then every folder, indented
// under the one it is in. A folder cannot go in itself, nor in one that it holds.
struct FolderChoices {
    GtkStringList* names { nullptr };
    Vector<Optional<String>> ids;

    void append_folders(ReadonlySpan<BookmarkItem> items, Optional<StringView> excluded_id, size_t depth)
    {
        for (auto const& item : items) {
            if (!item.is_folder() || (excluded_id.has_value() && item.id == *excluded_id))
                continue;
            StringBuilder name;
            for (size_t i = 0; i < depth; ++i)
                name.append("    "sv);
            auto const& title = item.folder().title;
            name.append(title.has_value() && !title->is_empty() ? title->bytes_as_string_view() : "Untitled Folder"sv);
            auto name_text = name.to_byte_string();
            gtk_string_list_append(names, name_text.characters());
            ids.append(item.id);
            append_folders(item.folder().children, excluded_id, depth + 1);
        }
    }

    static FolderChoices create(Optional<StringView> excluded_id)
    {
        FolderChoices choices;
        choices.names = gtk_string_list_new(nullptr);
        gtk_string_list_append(choices.names, "Bookmarks");
        choices.ids.append({});
        choices.append_folders(store().root_items(), excluded_id, 1);
        return choices;
    }

    guint index_of(Optional<String> const& id) const
    {
        for (size_t i = 0; i < ids.size(); ++i) {
            if (ids[i] == id)
                return static_cast<guint>(i);
        }
        return 0;
    }
};

// The state of an open dialog, which goes with the dialog.
struct DialogState {
    GtkWidget* title_row { nullptr };
    GtkWidget* url_row { nullptr };
    GtkWidget* folder_row { nullptr };
    Vector<Optional<String>> folder_ids;
    Optional<BookmarkItem::Bookmark> bookmark;
    BookmarkDialogCallback on_bookmark;
    FolderDialogCallback on_folder;

    Optional<String> selected_folder_id() const
    {
        auto index = adw_combo_row_get_selected(ADW_COMBO_ROW(folder_row));
        if (index == GTK_INVALID_LIST_POSITION || index >= folder_ids.size())
            return {};
        return folder_ids[index];
    }
};

static AdwAlertDialog* create_dialog(char const* heading, char const* save_label, DialogState& state, Optional<StringView> excluded_folder_id, Optional<String> const& folder_id)
{
    auto* dialog = ADW_ALERT_DIALOG(adw_alert_dialog_new(heading, nullptr));

    auto* list = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_NONE);
    gtk_widget_add_css_class(list, "boxed-list");

    state.title_row = adw_entry_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(state.title_row), "Name");
    adw_entry_row_set_activates_default(ADW_ENTRY_ROW(state.title_row), TRUE);
    gtk_list_box_append(GTK_LIST_BOX(list), state.title_row);

    if (state.on_bookmark) {
        state.url_row = adw_entry_row_new();
        adw_preferences_row_set_title(ADW_PREFERENCES_ROW(state.url_row), "Address");
        adw_entry_row_set_input_purpose(ADW_ENTRY_ROW(state.url_row), GTK_INPUT_PURPOSE_URL);
        adw_entry_row_set_activates_default(ADW_ENTRY_ROW(state.url_row), TRUE);
        gtk_list_box_append(GTK_LIST_BOX(list), state.url_row);
    }

    auto choices = FolderChoices::create(excluded_folder_id);
    state.folder_row = adw_combo_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(state.folder_row), "Folder");
    adw_combo_row_set_model(ADW_COMBO_ROW(state.folder_row), G_LIST_MODEL(choices.names));
    adw_combo_row_set_selected(ADW_COMBO_ROW(state.folder_row), choices.index_of(folder_id));
    g_object_unref(choices.names);
    state.folder_ids = move(choices.ids);
    gtk_list_box_append(GTK_LIST_BOX(list), state.folder_row);

    adw_alert_dialog_set_extra_child(dialog, list);
    adw_alert_dialog_add_responses(dialog, "cancel", "_Cancel", "save", save_label, nullptr);
    adw_alert_dialog_set_response_appearance(dialog, "save", ADW_RESPONSE_SUGGESTED);
    adw_alert_dialog_set_default_response(dialog, "save");
    adw_alert_dialog_set_close_response(dialog, "cancel");
    return dialog;
}

// NB: A bookmark goes somewhere, so it cannot be saved without an address that the browser can load.
static void update_bookmark_response(AdwAlertDialog* dialog, DialogState& state)
{
    auto url = WebView::sanitize_url(text_of(state.url_row));
    adw_alert_dialog_set_response_enabled(dialog, "save", url.has_value());
}

void show_bookmark_dialog(GtkWidget* parent, Optional<BookmarkItem const&> bookmark, Optional<String> folder_id, BookmarkDialogCallback on_done)
{
    auto* state = new DialogState;
    state->on_bookmark = move(on_done);
    auto is_new = !bookmark.has_value();
    auto* dialog = create_dialog(is_new ? "Add Bookmark" : "Edit Bookmark", is_new ? "_Add" : "_Save", *state, {}, folder_id);

    if (bookmark.has_value()) {
        state->bookmark = bookmark->bookmark();
        auto title = bookmark->bookmark().title.value_or({}).to_byte_string();
        gtk_editable_set_text(GTK_EDITABLE(state->title_row), title.characters());
        auto url = bookmark->bookmark().url.to_byte_string();
        gtk_editable_set_text(GTK_EDITABLE(state->url_row), url.characters());
    } else if (auto* tab = Application::the().active_tab()) {
        // NB: A new bookmark is for the page on display, unless the user changes it.
        auto const& view = tab->view();
        if (view.url() != URL::about_blank()) {
            auto title = tab->display_title();
            gtk_editable_set_text(GTK_EDITABLE(state->title_row), title.characters());
            auto url = view.url().to_byte_string();
            gtk_editable_set_text(GTK_EDITABLE(state->url_row), url.characters());
        }
    }

    g_object_set_data_full(G_OBJECT(dialog), "bookmark-dialog-state", state, [](gpointer data) {
        delete static_cast<DialogState*>(data);
    });
    g_signal_connect_swapped(state->url_row, "changed", G_CALLBACK(+[](AdwAlertDialog* dialog) {
        update_bookmark_response(dialog, *static_cast<DialogState*>(g_object_get_data(G_OBJECT(dialog), "bookmark-dialog-state")));
    }),
        dialog);
    update_bookmark_response(dialog, *state);

    g_signal_connect(dialog, "response::save", G_CALLBACK(+[](AdwAlertDialog* dialog, char const*) {
        auto& state = *static_cast<DialogState*>(g_object_get_data(G_OBJECT(dialog), "bookmark-dialog-state"));
        auto url = WebView::sanitize_url(text_of(state.url_row));
        if (!url.has_value())
            return;
        auto bookmark = state.bookmark.value_or({});
        bookmark.url = url.release_value();
        bookmark.title = optional_text(text_of(state.title_row));
        state.on_bookmark(move(bookmark), state.selected_folder_id());
    }),
        nullptr);
    adw_dialog_present(ADW_DIALOG(dialog), parent);
}

void show_folder_dialog(GtkWidget* parent, Optional<BookmarkItem const&> folder, Optional<String> folder_id, FolderDialogCallback on_done)
{
    auto* state = new DialogState;
    state->on_folder = move(on_done);
    auto is_new = !folder.has_value();
    Optional<StringView> excluded_id;
    if (folder.has_value())
        excluded_id = folder->id.bytes_as_string_view();
    auto* dialog = create_dialog(is_new ? "New Folder" : "Edit Folder", is_new ? "_Create" : "_Save", *state, excluded_id, folder_id);

    if (folder.has_value()) {
        auto title = folder->folder().title.value_or({}).to_byte_string();
        gtk_editable_set_text(GTK_EDITABLE(state->title_row), title.characters());
    }

    g_object_set_data_full(G_OBJECT(dialog), "bookmark-dialog-state", state, [](gpointer data) {
        delete static_cast<DialogState*>(data);
    });
    g_signal_connect(dialog, "response::save", G_CALLBACK(+[](AdwAlertDialog* dialog, char const*) {
        auto& state = *static_cast<DialogState*>(g_object_get_data(G_OBJECT(dialog), "bookmark-dialog-state"));
        state.on_folder(optional_text(text_of(state.title_row)), state.selected_folder_id());
    }),
        nullptr);
    adw_dialog_present(ADW_DIALOG(dialog), parent);
    gtk_widget_grab_focus(state->title_row);
}

static Optional<String> find_folder_id(ReadonlySpan<BookmarkItem> items, StringView id, Optional<String> const& folder_id)
{
    for (auto const& item : items) {
        if (item.id == id)
            return folder_id;
        if (!item.is_folder())
            continue;
        // NB: An item in a folder has that folder, which is never none. One at the top of the bookmarks has none.
        if (auto found = find_folder_id(item.folder().children, id, item.id); found.has_value())
            return found;
    }
    return {};
}

Optional<String> folder_id_of(StringView id)
{
    return find_folder_id(store().root_items(), id, {});
}

static void edit_bookmark(GtkWidget* parent, String const& id, Optional<String> parent_folder_id)
{
    auto current = store().find_item_by_id(id);
    if (!current.has_value() || !current->is_bookmark())
        return;
    show_bookmark_dialog(parent, current, parent_folder_id, [id, parent_folder_id](BookmarkItem::Bookmark bookmark, Optional<String> folder_id) {
        auto saved = store().find_item_by_id(id);
        if (!saved.has_value() || !saved->is_bookmark())
            return;
        // NB: Another address is another page, whose favicon the bookmark takes.
        if (!saved->bookmark().url.equals(bookmark.url, URL::ExcludeFragment::Yes)) {
            bookmark.favicon_hash = {};
            bookmark.favicon_is_site_fallback = false;
            load_cached_favicon(bookmark);
        }
        store().edit_bookmark(id, move(bookmark.url), move(bookmark.title), move(bookmark.favicon_hash), bookmark.favicon_is_site_fallback);
        if (parent_folder_id != folder_id)
            store().move_item(id, folder_id, NumericLimits<size_t>::max());
    });
}

void bookmark_page(Tab& tab)
{
    auto* parent = tab.view().widget();
    if (auto existing = store().find_bookmark_by_url(tab.view().url()); existing.has_value()) {
        auto id = existing->id;
        edit_bookmark(parent, id, folder_id_of(id));
        return;
    }
    show_bookmark_dialog(parent, {}, {}, [](BookmarkItem::Bookmark bookmark, Optional<String> folder_id) {
        add_bookmark(move(bookmark), folder_id);
    });
}

static void open_in_new_tab(URL::URL const& url, Web::HTML::ActivateTab activate_tab)
{
    if (auto* tab = Application::the().active_tab()) {
        tab->view().open_url_in_new_tab(url, activate_tab);
        return;
    }
    Application::the().new_window({ url });
}

static void open_folder_in_new_tabs(StringView folder_id)
{
    auto folder = store().find_item_by_id(folder_id);
    if (!folder.has_value() || !folder->is_folder())
        return;

    auto* tab = Application::the().active_tab();
    for (auto const& child : folder->folder().children) {
        if (!child.is_bookmark())
            continue;
        auto const& url = child.bookmark().url;
        // NB: Addresses that another application handles go through the view, which knows how to ask about that.
        if (tab && !WebView::is_url_handled_internally(url))
            tab->view().open_url_in_new_tab(url, Web::HTML::ActivateTab::No);
        else if (tab)
            tab->window().new_tab_from_url(url, Web::HTML::ActivateTab::No);
        else
            tab = Application::the().new_window({ url }).current_tab();
    }
}

void build_context_menu(MenuBuilder& menu, Optional<BookmarkItem const&> item, Optional<String> target_folder_id, Optional<String> parent_folder_id)
{
    auto add_bookmark_item = [&menu, target_folder_id] {
        menu.add_item("Add _Bookmark…"sv, [target_folder_id] {
            show_bookmark_dialog(dialog_parent(), {}, target_folder_id, [](BookmarkItem::Bookmark bookmark, Optional<String> folder_id) {
                add_bookmark(move(bookmark), folder_id);
            });
        });
    };
    auto add_folder_item = [&menu, target_folder_id] {
        menu.add_item("New _Folder…"sv, [target_folder_id] {
            show_folder_dialog(dialog_parent(), {}, target_folder_id, [](Optional<String> title, Optional<String> folder_id) {
                store().add_folder(move(title), folder_id);
            });
        });
    };

    if (!item.has_value()) {
        add_bookmark_item();
        add_folder_item();
        return;
    }

    auto id = item->id;
    if (item->is_bookmark()) {
        auto url = item->bookmark().url;
        menu.add_item("Open in New _Tab"sv, [url] { open_in_new_tab(url, Web::HTML::ActivateTab::Yes); });
        // NB: A private window keeps what it opens away from the other windows.
        if (auto* tab = Application::the().active_tab(); !tab || tab->view().is_private() == WebView::IsPrivate::No)
            menu.add_item("Open in New _Window"sv, [url] { Application::the().new_window({ url }, WebView::IsPrivate::No); });
        menu.add_item("Open in New _Private Window"sv, [url] { Application::the().new_window({ url }, WebView::IsPrivate::Yes); });

        menu.add_section();
        menu.add_item("_Edit…"sv, [id, parent_folder_id] {
            edit_bookmark(dialog_parent(), id, parent_folder_id);
        });
        menu.add_item("_Copy Link"sv, [url] {
            Application::the().copy_text_to_clipboard_for_view(MUST(String::from_byte_string(WebView::url_text_to_copy(url))));
        });
        menu.add_item("_Delete"sv, [id] { store().remove_item(id); });

        menu.add_section();
        add_folder_item();
        return;
    }

    menu.add_item("Open All in _Tabs"sv, [id] { open_folder_in_new_tabs(id); });

    menu.add_section();
    menu.add_item("_Edit Folder…"sv, [id, parent_folder_id] {
        if (auto folder = store().find_item_by_id(id); folder.has_value() && folder->is_folder()) {
            show_folder_dialog(dialog_parent(), folder, parent_folder_id, [id, parent_folder_id](Optional<String> title, Optional<String> folder_id) {
                store().edit_folder(id, move(title));
                if (parent_folder_id != folder_id)
                    store().move_item(id, folder_id, NumericLimits<size_t>::max());
            });
        }
    });
    menu.add_item("_Delete Folder"sv, [id] { store().remove_item(id); });

    menu.add_section();
    add_bookmark_item();
    add_folder_item();
}

}
