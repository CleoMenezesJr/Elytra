/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/kmalloc.h>
#include <AK/ByteString.h>
#include <AK/Function.h>
#include <AK/Utf16String.h>
#include <AK/Vector.h>
#include <LibWebView/PasskeyPrompts.h>
#include <LibWebView/ViewImplementation.h>

#include <adwaita.h>

namespace Ladybird {

// Takes the user through signing in with a passkey, or creating one: each step of the ceremony is a dialog of the tab
// that the site is in. Leaving a step any way but by its answer gives the site no answer.
class PasskeyPrompt {
public:
    AK_ALLOC_WITH_KMALLOC;

    explicit PasskeyPrompt(GtkWidget& parent);
    ~PasskeyPrompt();

    void show_choice(WebView::PasskeyChoiceKind, String const& site, Vector<Utf16String> const& options, WebView::PasskeyChoiceCallback);
    void show_security_key_prompt(WebView::SecurityKeyPromptKind, String const& site, ReadonlyBytes qr_code, Function<void()> on_cancel);
    void show_phone_state(WebView::PhonePromptState);
    void show_pin_prompt(WebView::PinPromptReason, String const& site, Function<void(Optional<String>)> on_pin);
    void show_message(WebView::PasskeyMessage, String const& site);

    // The ceremony went on, or ended, without the user: the step closes, and the site waits for no answer from it.
    void dismiss();

private:
    enum class Step : u8 {
        None,
        Choice,
        SecurityKey,
        Pin,
        Message,
    };

    AdwAlertDialog* begin_step(Step, char const* icon_name, ByteString const& title, ByteString const& body);
    void present();
    void present_for_form_control(ByteString const& title, GtkWidget* choices);
    void close_dialog();
    void leave();
    void give_no_answer();

    bool can_submit_pin() const;
    void update_pin_response();
    void submit_pin();

    GtkWidget& m_parent;
    Step m_step { Step::None };
    AdwAlertDialog* m_dialog { nullptr };
    GtkWidget* m_form_control_popover { nullptr };

    WebView::PasskeyChoiceCallback m_on_choice;
    Function<void(Optional<String>)> m_on_pin;
    Function<void()> m_on_cancel;

    GtkWidget* m_qr_code { nullptr };
    GtkLabel* m_phone_status { nullptr };
    AdwPasswordEntryRow* m_pin_row { nullptr };
    AdwPasswordEntryRow* m_pin_confirmation_row { nullptr };
    size_t m_shortest_pin { 0 };
};

}
