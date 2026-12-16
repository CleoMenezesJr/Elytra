/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Noncopyable.h>
#include <AK/kmalloc.h>
#include <UI/Qt/BookmarkStore.h>

#include <gtk/gtk.h>

namespace Ladybird {

// The bookmarks at the top of the bookmarks, under the header bar, with a menu for each folder. The appearance settings
// say when it shows: always, never, on the new tab page, or while the pointer is over the top of the window.
class BookmarksBar final : public BookmarkStoreObserver {
    AK_MAKE_NONCOPYABLE(BookmarksBar);
    AK_MAKE_NONMOVABLE(BookmarksBar);
    AK_ALLOC_WITH_KMALLOC;

public:
    BookmarksBar();
    virtual ~BookmarksBar() override;

    GtkWidget* widget() const { return m_revealer; }
    // All the bookmarks as a menu, for where the bar has no room, as the sidebar with everything in it.
    GMenuModel* menu() const { return G_MENU_MODEL(m_menu); }

    // Whether the window shows the new tab page, where the bar may show only.
    void set_shows_new_tab_page(bool);
    // Whether the pointer is over the header bar or the bar, where the bar may show only.
    void set_is_hovered(bool);
    void sync_visibility();

private:
    virtual void bookmarks_changed() override;

    void rebuild();
    static void open_in_new_tab_on_middle_click(GtkWidget* button);

    GtkWidget* m_revealer { nullptr };
    GtkWidget* m_box { nullptr };
    GMenu* m_menu { nullptr };
    bool m_shows_new_tab_page { false };
    bool m_is_hovered { false };
    guint m_hide_timeout_id { 0 };
};

}
