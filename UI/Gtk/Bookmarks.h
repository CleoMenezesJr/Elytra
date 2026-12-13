/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <UI/Qt/BookmarkStore.h>

#include <gtk/gtk.h>

namespace Ladybird {

class MenuBuilder;
class Tab;

namespace Bookmarks {

// Adds a bookmark, with the favicon that the browser has for its page already.
void add_bookmark(BookmarkItem::Bookmark, Optional<String const&> target_folder_id);

// Asks for the name, the address and the folder of a bookmark, which is a new one unless one is given.
using BookmarkDialogCallback = Function<void(BookmarkItem::Bookmark, Optional<String> target_folder_id)>;
void show_bookmark_dialog(GtkWidget* parent, Optional<BookmarkItem const&> bookmark, Optional<String> folder_id, BookmarkDialogCallback);

// Asks for the name and the folder of a folder, which is a new one unless one is given.
using FolderDialogCallback = Function<void(Optional<String> title, Optional<String> target_folder_id)>;
void show_folder_dialog(GtkWidget* parent, Optional<BookmarkItem const&> folder, Optional<String> folder_id, FolderDialogCallback);

// The folder that holds an item, if it is not at the top of the bookmarks.
Optional<String> folder_id_of(StringView id);

// Edits the bookmark of the page on display, or adds one for it.
void bookmark_page(Tab&);

// The menu of a bookmark, of a folder, or, without an item, of the folder that the items are in.
void build_context_menu(MenuBuilder&, Optional<BookmarkItem const&>, Optional<String> target_folder_id, Optional<String> parent_folder_id);

}

}
