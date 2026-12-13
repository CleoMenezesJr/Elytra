/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibWebView/AutocompleteRanker.h>
#include <UI/Gtk/SuggestionProvider.h>
#include <UI/Qt/ApplicationCore.h>
#include <UI/Qt/BookmarkStore.h>

namespace Ladybird {

// The bookmarks as the ranker takes them: every bookmark of every folder, with the path of its folder. They are made
// again only after the bookmarks change.
class BookmarkSuggestions final : public BookmarkStoreObserver {
public:
    static BookmarkSuggestions& the()
    {
        // NB: The observer lets go of the store when the store goes first.
        static auto* suggestions = new BookmarkSuggestions;
        return *suggestions;
    }

    Vector<WebView::AutocompleteSuggestion> suggestions_for(StringView query, size_t max_suggestions)
    {
        if (m_is_stale) {
            m_bookmarks.clear();
            append_bookmarks(ApplicationCore::bookmark_store().root_items(), {});
            m_is_stale = false;
        }
        return WebView::rank_bookmark_suggestions(query.trim_whitespace(), m_bookmarks, WebView::autocomplete_preliminary_limit(max_suggestions));
    }

private:
    BookmarkSuggestions()
        : BookmarkStoreObserver(ApplicationCore::bookmark_store())
    {
    }

    virtual void bookmarks_changed() override { m_is_stale = true; }

    void append_bookmarks(ReadonlySpan<BookmarkItem> items, Optional<String> const& parent_folder)
    {
        auto const& store = ApplicationCore::bookmark_store();
        for (auto const& item : items) {
            if (item.is_bookmark()) {
                auto const& bookmark = item.bookmark();
                m_bookmarks.append({
                    .url = bookmark.url.serialize(URL::ExcludeFragment::Yes),
                    .title = bookmark.title,
                    .folder = parent_folder,
                    .favicon_png = bookmark.favicon_hash.has_value() ? store.favicon_png(*bookmark.favicon_hash) : OptionalNone {},
                });
                continue;
            }

            auto folder = parent_folder;
            if (item.folder().title.has_value() && !item.folder().title->is_empty()) {
                folder = parent_folder.has_value()
                    ? MUST(String::formatted("{} / {}", *parent_folder, *item.folder().title))
                    : *item.folder().title;
            }
            append_bookmarks(item.folder().children, folder);
        }
    }

    Vector<WebView::AutocompleteBookmark> m_bookmarks;
    bool m_is_stale { true };
};

SuggestionProvider::SuggestionProvider(WebView::IsPrivate is_private)
    : m_autocomplete(ApplicationCore::the_core(), is_private)
{
    m_autocomplete.on_autocomplete_query_complete = [this](auto query_id, auto suggestions, auto kind) {
        if (on_suggestions)
            on_suggestions(query_id, move(suggestions), kind);
    };
}

void SuggestionProvider::query(WebView::AutocompleteQueryID query_id, String query, size_t max_suggestions)
{
    auto bookmarks = BookmarkSuggestions::the().suggestions_for(query, max_suggestions);
    m_autocomplete.query_autocomplete_engine(query_id, move(query), max_suggestions, move(bookmarks));
}

void SuggestionProvider::cancel()
{
    m_autocomplete.cancel_pending_query();
}

void SuggestionProvider::record_engagement(WebView::OmniboxEngagement engagement)
{
    m_autocomplete.record_engagement(move(engagement));
}

}
