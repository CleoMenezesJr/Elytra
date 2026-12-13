/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/AnyOf.h>
#include <LibUnicode/DisplayNames.h>
#include <LibWebView/PageTranslation.h>
#include <LibWebView/Translator.h>
#include <LibWebView/URL.h>
#include <UI/Qt/Application.h>
#include <UI/Qt/Bookmarks.h>
#include <UI/Qt/ChromeStyle.h>
#include <UI/Qt/Icon.h>
#include <UI/Qt/Menu.h>
#include <UI/Qt/QtRemoteView.h>
#include <UI/Qt/StringUtils.h>
#include <UI/Qt/Theme.h>

#include <QMenu>

namespace Ladybird {

QtRemoteView::QtRemoteView(QWidget& widget, Optional<u64> view_id, Hub::View::InitialState initial_state)
    : RemoteView(view_id, move(initial_state))
    , m_widget(widget)
{
    m_navigate_back_action = create_action(m_action_owner, "Back"sv, [this] {
        traverse_the_history_by_delta(-1);
    });
    m_navigate_forward_action = create_action(m_action_owner, "Forward"sv, [this] {
        traverse_the_history_by_delta(+1);
    });
    set_shortcut_hint(*m_navigate_back_action, *Application::the().navigate_back_action());
    set_shortcut_hint(*m_navigate_forward_action, *Application::the().navigate_forward_action());
    m_toggle_bookmark_action = create_action(m_action_owner, "Toggle Bookmark"sv);
    m_reset_zoom_action = create_action(m_action_owner, "100%"sv, [this] {
        reset_zoom();
    });
    m_reset_zoom_action->setToolTip(QStringLiteral("Reset zoom level"));
    m_copy_link_to_highlight_action = create_action(m_action_owner, "Copy Link to Highlight"sv, [this] {
        if (link_to_highlight().has_value())
            Application::the().set_clipboard_text(MUST(String::from_byte_string(WebView::url_text_to_copy(*link_to_highlight()))));
    });
    create_translation_actions();
    update_translation_icon();

    update_view_actions();
    update_bookmark_action();
}

QtRemoteView::~QtRemoteView() = default;

void QtRemoteView::update_bookmark_action()
{
    auto is_bookmarked = Application::bookmark_store().is_bookmarked(url());
    auto tooltip = is_bookmarked ? QStringLiteral("Remove bookmark") : QStringLiteral("Bookmark this page");
    if (tooltip != m_toggle_bookmark_action->toolTip()) {
        m_toggle_bookmark_action->setToolTip(tooltip);
        update_bookmark_icon(is_bookmarked);
    }
    Application::bookmarks().update_toggle_bookmark_action();
}

// The browser's own strings are English, so languages are named in English.
static String language_display_name(StringView language)
{
    auto primary_language = WebView::primary_language_subtag(language);
    if (auto name = Unicode::language_display_name("en"sv, primary_language, Unicode::LanguageDisplay::Standard); name.has_value())
        return name->to_utf8();
    return MUST(String::from_utf8(primary_language));
}

void QtRemoteView::create_translation_actions()
{
    m_translate_action = create_action(m_action_owner, "Translate"sv);

    for (size_t index = 0; index < WebView::PageTranslation::MAXIMUM_OFFERED_LANGUAGES; ++index) {
        auto translate_to_action = create_action(m_action_owner, "Translate"sv, [this, index] {
            if (index < state().translation_targets.size() && !state().translation_targets[index].needs_download)
                HubConnection::the().async_view_translate_to(view_id(), state().translation_targets[index].language);
            // NB: The check mark shows the language the page is in, which activating an action doesn't change by itself.
            update_view_actions();
        });
        translate_to_action->setCheckable(true);
        translate_to_action->setVisible(false);
        m_translate_to_actions.append(translate_to_action);

        auto download_languages_action = create_action(m_action_owner, "Download"sv, [this, index] {
            if (index < state().translation_targets.size())
                HubConnection::the().async_view_download_translation_languages(view_id(), state().translation_targets[index].language);
        });
        download_languages_action->setVisible(false);
        m_download_languages_actions.append(download_languages_action);
    }
    m_show_original_action = create_action(m_action_owner, "Show Original"sv, [this] {
        HubConnection::the().async_view_show_original(view_id());
    });
    m_prefer_higher_quality_action = create_action(m_action_owner, "Use Higher-Quality Models"sv, [this] {
        HubConnection::the().async_view_prefer_higher_quality_translation(view_id(), !state().translation_prefers_higher_quality);
        // NB: The check mark shows the saved choice, which the Hub sends back with the view's state.
        update_view_actions();
    });
    m_prefer_higher_quality_action->setCheckable(true);
    m_prefer_higher_quality_action->setVisible(false);
    m_edit_preferred_languages_action = create_action(m_action_owner, "Preferred Languages…"sv, [] {
        auto url = URL::about_settings();
        url.set_fragment("editLanguages"sv);
        Application::the().activate_or_open_tab_with_url(url);
    });
}

void QtRemoteView::populate_translation_menu(QMenu& menu) const
{
    menu.clear();
    for (size_t index = 0; index < m_translate_to_actions.size(); ++index) {
        menu.addAction(m_translate_to_actions[index]);
        menu.addAction(m_download_languages_actions[index]);
    }
    menu.addAction(m_show_original_action);
    menu.addSeparator();
    menu.addAction(m_prefer_higher_quality_action);
    menu.addAction(m_edit_preferred_languages_action);
}

void QtRemoteView::update_action_icons()
{
    update_bookmark_icon(Application::bookmark_store().is_bookmarked(url()));
    update_translation_icon();
}

void QtRemoteView::update_bookmark_icon(bool is_bookmarked)
{
    auto star = is_bookmarked ? ChromeIcon::StarFilled : ChromeIcon::Star;
    m_toggle_bookmark_action->setIcon(create_chrome_icon(star, Theme::chrome_palette(m_widget), ChromeStyle::window_activity(m_widget)));
}

void QtRemoteView::update_translation_icon()
{
    m_translate_action->setIcon(create_translate_icon(Theme::chrome_palette(m_widget), state().is_translated));
}

void QtRemoteView::update_translation_actions()
{
    auto const& targets = state().translation_targets;
    // The platform's settings run a download and don't say how far along it is — so the button pulses until it ends.
    auto downloading = any_of(targets, [](auto const& target) { return target.downloading; });
    m_translate_action->setVisible(state().translation_offered);
    if (m_translate_action->property(BUSY_ACTION_PROPERTY).toBool() != downloading) {
        m_translate_action->setProperty(BUSY_ACTION_PROPERTY, downloading);
        Q_EMIT m_translate_action->changed();
    }
    if (state().is_translated)
        m_translate_action->setToolTip(QStringLiteral("Showing translation"));
    else if (downloading)
        m_translate_action->setToolTip(QStringLiteral("Downloading a language to translate this page"));
    else
        m_translate_action->setToolTip(QStringLiteral("Translate this page"));

    auto const& target_language = state().translation_target_language;
    for (size_t index = 0; index < m_translate_to_actions.size(); ++index) {
        auto& translate_to_action = m_translate_to_actions[index];
        auto& download_languages_action = m_download_languages_actions[index];
        if (index >= targets.size()) {
            translate_to_action->setVisible(false);
            download_languages_action->setVisible(false);
            continue;
        }

        auto const& target = targets[index];
        auto name = language_display_name(target.language);
        // The item names the languages to download, and the target when it isn't one of them: "Download Dutch to
        // Translate to English…" for a Dutch page, but "Download Italian to Translate…" for an English one.
        String download_names;
        String download_target;
        if (target.languages_to_download.is_empty()) {
            download_names = "Languages"_string;
            download_target = MUST(String::formatted(" to {}", name));
        } else {
            Vector<String> names;
            for (auto const& language : target.languages_to_download)
                names.append(language_display_name(language));
            download_names = MUST(String::join(" and "sv, names));
            if (!any_of(target.languages_to_download, [&](auto const& language) { return WebView::is_same_language(language, target.language); }))
                download_target = MUST(String::formatted(" to {}", name));
        }

        translate_to_action->setText(qformatted("Translate to {}", name));
        translate_to_action->setChecked(target_language.has_value() && WebView::is_same_language(*target_language, target.language));
        translate_to_action->setVisible(!target.needs_download);

        if (target.needs_download && target.downloading)
            download_languages_action->setText(qformatted("Downloading {} to Translate{}…", download_names, download_target));
        else if (target.needs_download)
            download_languages_action->setText(qformatted("Download {} to Translate{}…", download_names, download_target));
        else if (target.downloading)
            download_languages_action->setText(qformatted("Downloading {} for Faster Translation{}…", download_names, download_target));
        else
            download_languages_action->setText(qformatted("Download {} for Faster Translation{}…", download_names, download_target));
        download_languages_action->setEnabled(!target.downloading);
        download_languages_action->setVisible(target.needs_download || target.faster_after_download);
    }

    m_show_original_action->setEnabled(state().is_translated);

    auto* translator = Application::the().translator();
    auto higher_quality_models_name = translator ? translator->higher_quality_models_name() : Optional<StringView> {};
    if (higher_quality_models_name.has_value())
        m_prefer_higher_quality_action->setText(qformatted("Use {} (Slower)", *higher_quality_models_name));
    m_prefer_higher_quality_action->setChecked(state().translation_prefers_higher_quality);
    m_prefer_higher_quality_action->setVisible(higher_quality_models_name.has_value() && any_of(targets, [](auto const& target) { return target.higher_quality_available; }));
}

void QtRemoteView::update_view_actions()
{
    // NB: The state can come before the view has made its actions.
    if (!m_navigate_back_action)
        return;

    m_navigate_back_action->setEnabled(state().can_navigate_back);
    m_navigate_forward_action->setEnabled(state().can_navigate_forward);
    if (state().zoom_level != 1.0) {
        m_reset_zoom_action->setText(qformatted("{}%", round_to<int>(state().zoom_level * 100)));
        m_reset_zoom_action->setVisible(true);
    } else {
        m_reset_zoom_action->setVisible(false);
    }
    update_translation_actions();
}

void QtRemoteView::did_change_state(Hub::ViewState const& previous_state)
{
    if (m_translate_action && state().is_translated != previous_state.is_translated)
        update_translation_icon();
    update_view_actions();
}

void QtRemoteView::link_to_highlight_changed()
{
    m_copy_link_to_highlight_action->setEnabled(link_to_highlight().has_value());
}

}
