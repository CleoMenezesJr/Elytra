/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Function.h>
#include <LibCore/Platform/MemoryPressure.h>
#include <UI/Gtk/BackgroundTabLoader.h>
#include <UI/Gtk/Tab.h>

#include <glib.h>

namespace Ladybird {

// A few loads at once keep the network busy without competing with the tab the user looks at.
static constexpr size_t maximum_tabs_loading = 4;
// The user goes through the tabs one at a time, so a few loaded tabs ahead of them are enough.
static constexpr size_t maximum_unseen_loaded_tabs = 8;
// A load that hasn't started by then never will, such as of a file that the user downloads. A load that takes longer
// than that gives its turn to the next tab.
static constexpr guint load_start_timeout_ms = 5'000;
static constexpr guint load_timeout_ms = 30'000;
static constexpr guint memory_pressure_retry_ms = 5'000;
// A loaded tab that the user hasn't selected by then may be one they never will, so it stops holding back the tabs
// after it. This matches how long a hidden tab is kept before it may be discarded.
static constexpr guint unseen_tab_timeout_ms = 10 * 60 * 1'000;

// NB: The loader lives as long as the application, so a timeout may call back into it whenever it fires.
static void after(guint milliseconds, Function<void()> callback)
{
    auto* data = new Function<void()>(move(callback));
    g_timeout_add_once(milliseconds, [](gpointer data) {
        auto* callback = static_cast<Function<void()>*>(data);
        (*callback)();
        delete callback;
    },
        data);
}

static bool remove_tab(Vector<WeakPtr<Tab>>& tabs, Tab const& tab)
{
    return tabs.remove_all_matching([&](auto const& other) { return other.ptr() == &tab; });
}

void BackgroundTabLoader::enqueue(Tab& tab)
{
    if (tab.is_loaded())
        return;
    m_queued_tabs.append(tab);
    load_more_tabs();
}

void BackgroundTabLoader::did_select_tab(Tab& tab)
{
    // NB: A selected tab that is still loading keeps its turn until its load ends, so that the next tab's load doesn't
    //     compete with it.
    // NB: A selected tab that was still queued is loading now, and has its turn too.
    if (remove_tab(m_queued_tabs, tab))
        count_as_loading(tab);
    remove_tab(m_unseen_loaded_tabs, tab);
    load_more_tabs();
}

void BackgroundTabLoader::did_change_loading(Tab& tab)
{
    auto* loading_tab = find_loading_tab(tab);
    if (!loading_tab)
        return;
    if (tab.is_loading())
        loading_tab->load_started = true;
    else if (loading_tab->load_started)
        finish_loading(tab);
}

void BackgroundTabLoader::did_close_tab()
{
    // NB: The tab is gone only once the window returns to the main loop.
    after(0, [this] { load_more_tabs(); });
}

void BackgroundTabLoader::load_more_tabs()
{
    m_queued_tabs.remove_all_matching([](auto const& tab) { return !tab || tab->is_loaded(); });
    m_loading_tabs.remove_all_matching([](auto const& loading_tab) { return !loading_tab.tab; });
    m_unseen_loaded_tabs.remove_all_matching([](auto const& tab) { return !tab; });

    while (!m_queued_tabs.is_empty() && !m_waiting_for_memory) {
        if (m_loading_tabs.size() >= maximum_tabs_loading || m_unseen_loaded_tabs.size() >= maximum_unseen_loaded_tabs)
            return;

        // The tabs that are left wait until the system has the memory for them again, or until the user selects them.
        if (Core::Platform::system_memory_pressure() == Core::Platform::MemoryPressure::Critical) {
            m_waiting_for_memory = true;
            after(memory_pressure_retry_ms, [this] {
                m_waiting_for_memory = false;
                load_more_tabs();
            });
            return;
        }

        auto tab = m_queued_tabs.take_first();
        start_loading(*tab);
    }
}

void BackgroundTabLoader::start_loading(Tab& tab)
{
    m_unseen_loaded_tabs.append(tab);
    after(unseen_tab_timeout_ms, [this, tab = tab.make_weak_ptr()] {
        if (tab && remove_tab(m_unseen_loaded_tabs, *tab))
            load_more_tabs();
    });
    count_as_loading(tab);
    tab.ensure_loaded();
}

void BackgroundTabLoader::count_as_loading(Tab& tab)
{
    m_loading_tabs.append({ .tab = tab, .load_started = false });
    after(load_start_timeout_ms, [this, tab = tab.make_weak_ptr()] {
        if (auto* loading_tab = tab ? find_loading_tab(*tab) : nullptr; loading_tab && !loading_tab->load_started)
            finish_loading(*tab);
    });
    after(load_timeout_ms, [this, tab = tab.make_weak_ptr()] {
        if (tab)
            finish_loading(*tab);
    });
}

BackgroundTabLoader::LoadingTab* BackgroundTabLoader::find_loading_tab(Tab const& tab)
{
    auto it = m_loading_tabs.find_if([&](auto const& loading_tab) { return loading_tab.tab.ptr() == &tab; });
    return it.is_end() ? nullptr : &*it;
}

void BackgroundTabLoader::finish_loading(Tab const& tab)
{
    if (!find_loading_tab(tab))
        return;
    m_loading_tabs.remove_all_matching([&](auto const& other) { return other.tab.ptr() == &tab; });
    load_more_tabs();
}

}
