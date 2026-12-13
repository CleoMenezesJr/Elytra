/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <UI/Qt/RemoteView.h>

#include <QObject>

class QAction;
class QMenu;
class QWidget;

namespace Ladybird {

// The Qt frontend's side of a RemoteView: the actions that follow the view's state, and the icons that follow the
// widget's palette.
class QtRemoteView : public RemoteView {
public:
    QtRemoteView(QWidget&, Optional<u64> view_id, Hub::View::InitialState);
    virtual ~QtRemoteView() override;

    QAction& navigate_back_action() { return *m_navigate_back_action; }
    QAction& navigate_forward_action() { return *m_navigate_forward_action; }
    QAction& toggle_bookmark_action() { return *m_toggle_bookmark_action; }
    virtual void update_bookmark_action() override;
    QAction& reset_zoom_action() { return *m_reset_zoom_action; }
    QAction& copy_link_to_highlight_action() { return *m_copy_link_to_highlight_action; }
    QAction& translate_action() { return *m_translate_action; }
    void populate_translation_menu(QMenu&) const;
    void update_action_icons();

protected:
    virtual void did_change_state(Hub::ViewState const& previous_state) override;
    virtual void link_to_highlight_changed() override;

private:
    void update_view_actions();
    void create_translation_actions();
    void update_translation_actions();
    void update_bookmark_icon(bool is_bookmarked);
    void update_translation_icon();

    QWidget& m_widget;
    QObject m_action_owner;
    QAction* m_navigate_back_action { nullptr };
    QAction* m_navigate_forward_action { nullptr };
    QAction* m_toggle_bookmark_action { nullptr };
    QAction* m_reset_zoom_action { nullptr };
    QAction* m_copy_link_to_highlight_action { nullptr };
    QAction* m_translate_action { nullptr };
    // One of each per target language, in the order of the state's translation targets.
    Vector<QAction*> m_translate_to_actions;
    Vector<QAction*> m_download_languages_actions;
    QAction* m_show_original_action { nullptr };
    QAction* m_prefer_higher_quality_action { nullptr };
    QAction* m_edit_preferred_languages_action { nullptr };
};

}
