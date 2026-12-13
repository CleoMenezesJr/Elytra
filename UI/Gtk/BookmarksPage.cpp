/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonObject.h>
#include <LibCore/File.h>
#include <UI/Gtk/Application.h>
#include <UI/Gtk/BookmarksPage.h>
#include <UI/Gtk/Bookmarks.h>
#include <UI/Gtk/MenuBuilder.h>
#include <UI/Gtk/Tab.h>

#include <adwaita.h>
#include <string.h>

namespace Ladybird {

static BookmarkStore& store()
{
    return ApplicationCore::bookmark_store();
}

static GtkWidget* dialog_parent()
{
    if (auto* tab = Application::the().active_tab())
        return tab->view().widget();
    return nullptr;
}

BookmarksPage::BookmarksPage(u64 web_ui_id)
    : WebUIPage(web_ui_id)
    , BookmarkStoreObserver(store())
{
}

void BookmarksPage::received_message(String const& name, JsonValue const& data)
{
    if (name == "loadBookmarks"sv)
        load_bookmarks();
    else if (name == "moveItem"sv)
        move_item(data);
    else if (name == "newFolder"sv)
        new_folder(data);
    else if (name == "showContextMenu"sv)
        show_context_menu(data);
    else if (name == "importBookmarks"sv)
        import_bookmarks(data);
    else if (name == "exportBookmarks"sv)
        export_bookmarks(data);
    else
        warnln("Received message from about:bookmarks for unrecognized interface: {}", name);
}

void BookmarksPage::bookmarks_changed()
{
    load_bookmarks();
}

void BookmarksPage::load_bookmarks()
{
    auto items = store().serialize_items([](String const& favicon_hash) {
        return store().favicon_png(favicon_hash);
    });
    send_message("loadBookmarks"_string, move(items));
}

void BookmarksPage::move_item(JsonValue const& data)
{
    if (!data.is_object())
        return;
    auto const& object = data.as_object();

    auto id = object.get_string("id"sv);
    auto index = object.get_integer<size_t>("index"sv);
    if (!id.has_value() || !index.has_value())
        return;

    auto target_folder_id = object.get_string("targetFolderId"sv);
    store().move_item(*id, target_folder_id, *index);
}

void BookmarksPage::new_folder(JsonValue const& data)
{
    Optional<String> target_folder_id;
    if (data.is_object()) {
        if (auto folder_id = data.as_object().get_string("targetFolderId"sv); folder_id.has_value())
            target_folder_id = *folder_id;
    }

    Bookmarks::show_folder_dialog(dialog_parent(), {}, target_folder_id, [](Optional<String> title, Optional<String> folder_id) {
        store().add_folder(move(title), folder_id);
    });
}

void BookmarksPage::import_bookmarks(JsonValue const& data)
{
    if (!data.is_array())
        return;
    store().import_items(data.as_array());
}

static void show_export_error(Error const& error)
{
    auto body = ByteString::formatted("{}", error);
    auto* dialog = adw_alert_dialog_new("Could Not Export Bookmarks", body.characters());
    adw_alert_dialog_add_response(ADW_ALERT_DIALOG(dialog), "close", "_Close");
    adw_dialog_present(ADW_DIALOG(dialog), dialog_parent());
}

// The page makes the file, which the user saves where they like, as GNOME Web's export does.
void BookmarksPage::export_bookmarks(JsonValue const& data)
{
    if (!data.is_string())
        return;

    auto* dialog = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dialog, "Export Bookmarks");
    gtk_file_dialog_set_initial_name(dialog, "bookmarks.html");
    if (auto const* downloads = g_get_user_special_dir(G_USER_DIRECTORY_DOWNLOAD)) {
        auto* folder = g_file_new_for_path(downloads);
        gtk_file_dialog_set_initial_folder(dialog, folder);
        g_object_unref(folder);
    }

    auto* bookmarks = new String(data.as_string());
    auto* parent = dialog_parent();
    auto* window = parent ? GTK_WINDOW(gtk_widget_get_root(parent)) : nullptr;
    gtk_file_dialog_save(dialog, window, nullptr, [](GObject* source, GAsyncResult* result, gpointer user_data) {
        OwnPtr<String> bookmarks = adopt_own(*static_cast<String*>(user_data));
        g_autoptr(GFile) file = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(source), result, nullptr);
        if (!file)
            return;
        g_autofree char* path = g_file_get_path(file);
        if (!path)
            return;

        auto output = Core::File::open(StringView { path, strlen(path) }, Core::File::OpenMode::Write | Core::File::OpenMode::Truncate);
        if (output.is_error()) {
            show_export_error(output.error());
            return;
        }
        if (auto written = output.value()->write_until_depleted(bookmarks->bytes()); written.is_error())
            show_export_error(written.error());
    },
        bookmarks);
    g_object_unref(dialog);
}

void BookmarksPage::show_context_menu(JsonValue const& data)
{
    if (!data.is_object())
        return;
    auto const& object = data.as_object();

    auto client_x = object.get_integer<i32>("clientX"sv);
    auto client_y = object.get_integer<i32>("clientY"sv);
    auto* tab = Application::the().active_tab();
    if (!client_x.has_value() || !client_y.has_value() || !tab)
        return;

    auto target_folder_id = object.get_string("targetFolderId"sv).copy();
    Optional<BookmarkItem const&> item;
    Optional<String> parent_folder_id;
    // NB: Empty space shows the menu for the folder being shown.
    if (auto id = object.get_string("id"sv); id.has_value()) {
        item = store().find_item_by_id(*id);
        if (!item.has_value())
            return;
        parent_folder_id = object.get_string("parentFolderId"sv).copy();
    }

    MenuBuilder menu { "context"sv };
    Bookmarks::build_context_menu(menu, item, move(target_folder_id), move(parent_folder_id));

    auto& view = tab->view();
    auto device_pixel_ratio = view.device_pixel_ratio();
    view.show_context_menu(menu, { static_cast<int>(*client_x * device_pixel_ratio), static_cast<int>(*client_y * device_pixel_ratio) });
}

}
