/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Vector.h>
#include <AK/WeakPtr.h>
#include <AK/kmalloc.h>

namespace Ladybird {

class Tab;

// Tabs that open in the background, such as links or a folder of bookmarks, wait to load, as there are often far more
// of them than the system has the memory for. This loads a few at a time, in order, and only a few more than the user
// has looked at. A tab that the user selects loads at once. As in the Qt frontend.
class BackgroundTabLoader {
public:
    AK_ALLOC_WITH_KMALLOC;

    void enqueue(Tab&);
    void did_select_tab(Tab&);
    void did_change_loading(Tab&);
    // A closed tab no longer holds back the tabs after it.
    void did_close_tab();

private:
    struct LoadingTab {
        WeakPtr<Tab> tab;
        bool load_started { false };
    };

    void load_more_tabs();
    void start_loading(Tab&);
    void count_as_loading(Tab&);
    LoadingTab* find_loading_tab(Tab const&);
    void finish_loading(Tab const&);

    Vector<WeakPtr<Tab>> m_queued_tabs;
    Vector<LoadingTab> m_loading_tabs;
    // The tabs that loaded in the background and that the user hasn't selected yet.
    Vector<WeakPtr<Tab>> m_unseen_loaded_tabs;
    bool m_waiting_for_memory { false };
};

}
