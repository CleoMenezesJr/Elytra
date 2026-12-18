/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibCore/BrowserVersion.h>
#include <AK/ByteBuffer.h>
#include <UI/Gtk/PasskeyPrompt.h>

#include <string.h>

namespace Ladybird {

static constexpr size_t SHORTEST_SECURITY_KEY_PIN = 4;
static constexpr int QR_CODE_SIDE = 208;
static constexpr int QR_CODE_QUIET_ZONE = 4;

static char const* const PERSON_ICON = "avatar-default-symbolic";
static char const* const PASSKEY_ICON = "dialog-password-symbolic";
static char const* const SECURITY_KEY_ICON = "media-removable-symbolic";

static Optional<int> qr_code_size(ReadonlyBytes modules)
{
    // NB: A QR code has from 21 to 177 modules on a side.
    for (int size = 21; size <= 177; size += 4) {
        if (modules.size() == static_cast<size_t>(size) * size)
            return size;
    }
    return {};
}

// The QR code is drawn dark on light, whatever the style, with the margin that a camera needs around it. Each module is
// a square of whole pixels, at twice the size it shows at, so that it stays sharp on a screen that scales.
static GtkWidget* qr_code_picture(ReadonlyBytes modules, int size)
{
    auto side_in_modules = size + 2 * QR_CODE_QUIET_ZONE;
    auto pixels_per_module = max(1, (2 * QR_CODE_SIDE + side_in_modules - 1) / side_in_modules);
    auto side = side_in_modules * pixels_per_module;

    auto buffer = MUST(ByteBuffer::create_uninitialized(static_cast<size_t>(side) * side));
    for (int y = 0; y < side; ++y) {
        for (int x = 0; x < side; ++x) {
            auto module_x = x / pixels_per_module - QR_CODE_QUIET_ZONE;
            auto module_y = y / pixels_per_module - QR_CODE_QUIET_ZONE;
            bool dark = module_x >= 0 && module_y >= 0 && module_x < size && module_y < size && modules[static_cast<size_t>(module_y) * size + module_x];
            buffer[static_cast<size_t>(y) * side + x] = dark ? 0 : 255;
        }
    }

    auto* bytes = g_bytes_new(buffer.data(), buffer.size());
    auto* texture = gdk_memory_texture_new(side, side, GDK_MEMORY_G8, bytes, side);
    g_bytes_unref(bytes);

    auto* picture = gtk_picture_new_for_paintable(GDK_PAINTABLE(texture));
    g_object_unref(texture);
    gtk_picture_set_can_shrink(GTK_PICTURE(picture), TRUE);
    gtk_widget_set_size_request(picture, QR_CODE_SIDE, QR_CODE_SIDE);
    gtk_widget_set_halign(picture, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(picture, "card");
    gtk_accessible_update_property(GTK_ACCESSIBLE(picture), GTK_ACCESSIBLE_PROPERTY_LABEL, "QR code to scan with your phone", -1);
    return picture;
}

PasskeyPrompt::PasskeyPrompt(GtkWidget& parent)
    : m_parent(parent)
{
}

PasskeyPrompt::~PasskeyPrompt()
{
    // NB: The tab goes, and the site hears that the user gave no answer.
    close_dialog();
    give_no_answer();
}

void PasskeyPrompt::close_dialog()
{
    auto* dialog = exchange(m_dialog, nullptr);
    m_qr_code = nullptr;
    m_phone_status = nullptr;
    m_pin_row = nullptr;
    m_pin_confirmation_row = nullptr;
    if (auto* popover = exchange(m_form_control_popover, nullptr)) {
        gtk_popover_popdown(GTK_POPOVER(popover));
        gtk_widget_unparent(popover);
    }
    if (!dialog)
        return;
    g_signal_handlers_disconnect_by_data(dialog, this);
    adw_dialog_force_close(ADW_DIALOG(dialog));
}

AdwAlertDialog* PasskeyPrompt::begin_step(Step step, char const* icon_name, ByteString const& title, ByteString const& body)
{
    // NB: The next step of the ceremony takes the place of the one before, which was answered already.
    close_dialog();
    m_step = step;

    m_dialog = ADW_ALERT_DIALOG(adw_alert_dialog_new(title.characters(), body.is_empty() ? nullptr : body.characters()));

    auto* content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    auto* icon = gtk_image_new_from_icon_name(icon_name);
    gtk_image_set_pixel_size(GTK_IMAGE(icon), 48);
    gtk_widget_add_css_class(icon, "dim-label");
    gtk_box_append(GTK_BOX(content), icon);
    adw_alert_dialog_set_extra_child(m_dialog, content);

    // NB: A step that the user leaves by Escape, or by Cancel, gives the site no answer.
    g_signal_connect_swapped(m_dialog, "closed", G_CALLBACK(+[](PasskeyPrompt* self, AdwDialog* dialog) {
        if (self->m_dialog != ADW_ALERT_DIALOG(dialog))
            return;
        self->m_dialog = nullptr;
        self->leave();
    }),
        this);
    return m_dialog;
}

void PasskeyPrompt::present()
{
    adw_dialog_present(ADW_DIALOG(m_dialog), &m_parent);
}

void PasskeyPrompt::leave()
{
    m_step = Step::None;
    close_dialog();
    give_no_answer();
}

void PasskeyPrompt::give_no_answer()
{
    auto on_choice = move(m_on_choice);
    auto on_pin = move(m_on_pin);
    auto on_cancel = move(m_on_cancel);
    if (on_choice)
        on_choice({});
    if (on_pin)
        on_pin({});
    if (on_cancel)
        on_cancel();
}

void PasskeyPrompt::show_choice(WebView::PasskeyChoiceKind kind, String const& site, Vector<Utf16String> const& options, WebView::PasskeyChoiceCallback on_choice)
{
    if (options.is_empty()) {
        auto* dialog = begin_step(Step::Choice, PASSKEY_ICON, ByteString::formatted("No Passkey for {}", site),
            "Passkeys from other browsers are not available in " BROWSER_NAME ". Sign in another way, then create a passkey here.");
        m_on_choice = move(on_choice);
        adw_alert_dialog_add_response(dialog, "ok", "_OK");
        present();
        return;
    }

    using enum WebView::PasskeyChoiceKind;
    bool is_other_ways = kind == OtherWaysToSignIn || kind == OtherWaysToCreate || kind == PasskeysNotRead;
    bool is_for_new_passkey = kind == Authenticator || kind == OtherWaysToCreate;
    ByteString body = is_for_new_passkey ? "Choose where to keep the passkey." : "Choose a passkey to sign in with.";
    if (is_other_ways)
        body = BROWSER_NAME " could not confirm that it is you.";
    if (kind == PasskeysNotRead)
        body = BROWSER_NAME " could not read your passkeys. The keyring that keeps them can be locked.";
    auto title = is_for_new_passkey ? ByteString::formatted("Create a Passkey for {}", site) : ByteString::formatted("Sign In to {}", site);

    // NB: A choice offered for a form control is a popover over the page, which leaves the keyboard to the page.
    bool is_for_form_control = kind == AccountForFormControl;
    AdwAlertDialog* dialog = nullptr;
    if (is_for_form_control) {
        close_dialog();
        m_step = Step::Choice;
    } else {
        dialog = begin_step(Step::Choice, PASSKEY_ICON, title, body);
    }
    m_on_choice = move(on_choice);

    auto* list = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_NONE);
    gtk_widget_add_css_class(list, "boxed-list");
    for (size_t index = 0; index < options.size(); ++index) {
        bool is_last = index + 1 == options.size();
        auto const* icon = PERSON_ICON;
        if (is_for_new_passkey || is_other_ways)
            icon = index == 0 ? PASSKEY_ICON : SECURITY_KEY_ICON;
        else if (kind == AccountOrSecurityKey && is_last)
            icon = SECURITY_KEY_ICON;

        auto label = options[index].to_utf8().to_byte_string();
        auto* row = adw_action_row_new();
        adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(row), FALSE);
        adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), label.characters());
        adw_action_row_add_prefix(ADW_ACTION_ROW(row), gtk_image_new_from_icon_name(icon));
        adw_action_row_add_suffix(ADW_ACTION_ROW(row), gtk_image_new_from_icon_name("go-next-symbolic"));
        gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), TRUE);
        g_object_set_data(G_OBJECT(row), "option-index", GUINT_TO_POINTER(static_cast<guint>(index)));
        gtk_list_box_append(GTK_LIST_BOX(list), row);
    }
    g_signal_connect_swapped(list, "row-activated", G_CALLBACK(+[](PasskeyPrompt* self, GtkListBoxRow* row) {
        auto index = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(row), "option-index"));
        auto on_choice = move(self->m_on_choice);
        // NB: The step closes with its answer given, and the next step of the ceremony comes on its own.
        self->m_step = Step::None;
        self->close_dialog();
        if (on_choice)
            on_choice(static_cast<u32>(index));
    }),
        this);

    // NB: A long list scrolls, so that the dialog fits the window.
    auto* scrolled = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scrolled), TRUE);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scrolled), 6 * 52);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), list);
    if (is_for_form_control) {
        present_for_form_control(title, scrolled);
        return;
    }
    gtk_box_append(GTK_BOX(adw_alert_dialog_get_extra_child(dialog)), scrolled);

    adw_alert_dialog_add_response(dialog, "cancel", "_Cancel");
    adw_alert_dialog_set_close_response(dialog, "cancel");
    present();
}

// The user is in a form control of the page, and can go on typing there, as with the Qt frontend's popover.
// FIXME: Point at the form control rather than the top of the page, once the page says where it is.
void PasskeyPrompt::present_for_form_control(ByteString const& title, GtkWidget* choices)
{
    auto* content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_top(content, 6);
    gtk_widget_set_margin_bottom(content, 6);
    gtk_widget_set_margin_start(content, 6);
    gtk_widget_set_margin_end(content, 6);
    gtk_widget_set_size_request(content, 320, -1);
    auto* heading = gtk_label_new(title.characters());
    gtk_label_set_wrap(GTK_LABEL(heading), TRUE);
    gtk_widget_add_css_class(heading, "heading");
    gtk_box_append(GTK_BOX(content), heading);
    gtk_box_append(GTK_BOX(content), choices);
    auto* cancel = gtk_button_new_with_mnemonic("_Cancel");
    g_signal_connect_swapped(cancel, "clicked", G_CALLBACK(+[](PasskeyPrompt* self) { self->leave(); }), this);
    gtk_box_append(GTK_BOX(content), cancel);

    m_form_control_popover = gtk_popover_new();
    gtk_popover_set_child(GTK_POPOVER(m_form_control_popover), content);
    // NB: A popover that hides on clicks elsewhere would take the keyboard, so this one stays until it is answered or
    //     the ceremony goes on without it.
    gtk_popover_set_autohide(GTK_POPOVER(m_form_control_popover), FALSE);
    gtk_popover_set_position(GTK_POPOVER(m_form_control_popover), GTK_POS_BOTTOM);
    gtk_widget_set_parent(m_form_control_popover, &m_parent);
    GdkRectangle top_of_page { gtk_widget_get_width(&m_parent) / 2, 0, 1, 1 };
    gtk_popover_set_pointing_to(GTK_POPOVER(m_form_control_popover), &top_of_page);
    gtk_popover_popup(GTK_POPOVER(m_form_control_popover));
    gtk_widget_grab_focus(&m_parent);
}

void PasskeyPrompt::show_security_key_prompt(WebView::SecurityKeyPromptKind kind, String const& site, ReadonlyBytes qr_code, Function<void()> on_cancel)
{
    auto size = qr_code_size(qr_code);
    auto title = kind == WebView::SecurityKeyPromptKind::SignIn ? ByteString::formatted("Sign In to {}", site) : ByteString::formatted("Create a Passkey for {}", site);
    ByteString body = size.has_value()
        ? "Scan this code with the camera of your phone, or connect your security key and touch it."
        : "Connect your security key and touch it.";
    auto* dialog = begin_step(Step::SecurityKey, size.has_value() ? PASSKEY_ICON : SECURITY_KEY_ICON, title, body);
    m_on_cancel = move(on_cancel);

    auto* content = GTK_BOX(adw_alert_dialog_get_extra_child(dialog));
    if (size.has_value()) {
        m_qr_code = qr_code_picture(qr_code, *size);
        gtk_box_append(content, m_qr_code);
        m_phone_status = GTK_LABEL(gtk_label_new(nullptr));
        gtk_label_set_wrap(m_phone_status, TRUE);
        gtk_label_set_justify(m_phone_status, GTK_JUSTIFY_CENTER);
        gtk_widget_set_visible(GTK_WIDGET(m_phone_status), FALSE);
        gtk_box_append(content, GTK_WIDGET(m_phone_status));
    } else {
        // The browser waits for the touch of the key.
        auto* spinner = adw_spinner_new();
        gtk_widget_set_size_request(spinner, 32, 32);
        gtk_widget_set_halign(spinner, GTK_ALIGN_CENTER);
        gtk_box_append(content, spinner);
    }

    adw_alert_dialog_add_response(dialog, "cancel", "_Cancel");
    adw_alert_dialog_set_close_response(dialog, "cancel");
    present();
}

void PasskeyPrompt::show_phone_state(WebView::PhonePromptState state)
{
    if (m_step != Step::SecurityKey || !m_qr_code || !m_phone_status)
        return;

    char const* status = nullptr;
    switch (state) {
    case WebView::PhonePromptState::ShowsQRCode:
        break;
    case WebView::PhonePromptState::BluetoothIsOff:
        status = "Turn on Bluetooth on this computer to use your phone.";
        break;
    case WebView::PhonePromptState::BluetoothIsNotAllowed:
        status = "Allow " BROWSER_NAME " to use Bluetooth in the settings of this computer to use your phone.";
        break;
    case WebView::PhonePromptState::NoBluetooth:
        status = "This computer has no Bluetooth, so it cannot use your phone.";
        break;
    case WebView::PhonePromptState::Connecting:
        status = "Connecting to your phone…";
        break;
    case WebView::PhonePromptState::WaitingForUser:
        status = "Continue on your phone.";
        break;
    }
    // NB: A phone that scanned the QR code has no more use for it, and no other phone can use it.
    gtk_widget_set_visible(m_qr_code, status == nullptr);
    gtk_label_set_text(m_phone_status, status ? status : "");
    gtk_widget_set_visible(GTK_WIDGET(m_phone_status), status != nullptr);
}

void PasskeyPrompt::show_pin_prompt(WebView::PinPromptReason reason, String const& site, Function<void(Optional<String>)> on_pin)
{
    ByteString title;
    ByteString body;
    m_shortest_pin = WebView::shortest_browser_pin;
    switch (reason) {
    case WebView::PinPromptReason::SecurityKeyRequired:
    case WebView::PinPromptReason::SecurityKeyWrong:
        title = "Enter the PIN of Your Security Key";
        body = ByteString::formatted("Your security key needs its PIN for {}.", site);
        m_shortest_pin = SHORTEST_SECURITY_KEY_PIN;
        break;
    case WebView::PinPromptReason::NewBrowserPin:
        title = "Choose a PIN for Your Passkeys";
        body = ByteString::formatted(BROWSER_NAME " asks for this PIN each time you use a passkey that it keeps. Use at least {} characters. If you forget the PIN, those passkeys are lost.", WebView::shortest_browser_pin);
        break;
    case WebView::PinPromptReason::BrowserPinRequired:
    case WebView::PinPromptReason::BrowserPinWrong:
        title = "Enter the PIN of Your Passkeys";
        body = ByteString::formatted(BROWSER_NAME " needs the PIN of your passkeys for {}.", site);
        break;
    }

    auto* dialog = begin_step(Step::Pin, reason == WebView::PinPromptReason::SecurityKeyRequired || reason == WebView::PinPromptReason::SecurityKeyWrong ? SECURITY_KEY_ICON : PASSKEY_ICON, title, body);
    m_on_pin = move(on_pin);
    auto* content = GTK_BOX(adw_alert_dialog_get_extra_child(dialog));

    if (reason == WebView::PinPromptReason::SecurityKeyWrong || reason == WebView::PinPromptReason::BrowserPinWrong) {
        // NB: Nothing gives back a PIN of the browser that the user forgot. The only way on is a new PIN, and the user
        //     gets to choose one when the browser keeps no passkeys.
        auto const* text = reason == WebView::PinPromptReason::BrowserPinWrong
            ? "That PIN was not correct. Try again. If you forgot the PIN, remove your passkeys in Settings to choose a new one."
            : "That PIN was not correct. Try again.";
        auto* error = gtk_label_new(text);
        gtk_label_set_wrap(GTK_LABEL(error), TRUE);
        gtk_label_set_justify(GTK_LABEL(error), GTK_JUSTIFY_CENTER);
        gtk_widget_add_css_class(error, "error");
        gtk_box_append(content, error);
    }

    auto* list = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_NONE);
    gtk_widget_add_css_class(list, "boxed-list");
    m_pin_row = ADW_PASSWORD_ENTRY_ROW(adw_password_entry_row_new());
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(m_pin_row), "PIN");
    gtk_list_box_append(GTK_LIST_BOX(list), GTK_WIDGET(m_pin_row));
    // NB: A new PIN that the user mistyped would cost them the passkeys that it then keeps.
    if (reason == WebView::PinPromptReason::NewBrowserPin) {
        m_pin_confirmation_row = ADW_PASSWORD_ENTRY_ROW(adw_password_entry_row_new());
        adw_preferences_row_set_title(ADW_PREFERENCES_ROW(m_pin_confirmation_row), "PIN Again");
        gtk_list_box_append(GTK_LIST_BOX(list), GTK_WIDGET(m_pin_confirmation_row));
    }
    gtk_box_append(content, list);

    for (auto* row : { m_pin_row, m_pin_confirmation_row }) {
        if (!row)
            continue;
        g_signal_connect_swapped(row, "changed", G_CALLBACK(+[](PasskeyPrompt* self) { self->update_pin_response(); }), this);
        g_signal_connect_swapped(row, "entry-activated", G_CALLBACK(+[](PasskeyPrompt* self) { self->submit_pin(); }), this);
    }

    adw_alert_dialog_add_responses(dialog, "cancel", "_Cancel", "continue", "C_ontinue", nullptr);
    adw_alert_dialog_set_response_appearance(dialog, "continue", ADW_RESPONSE_SUGGESTED);
    adw_alert_dialog_set_default_response(dialog, "continue");
    adw_alert_dialog_set_close_response(dialog, "cancel");
    g_signal_connect_swapped(dialog, "response::continue", G_CALLBACK(+[](PasskeyPrompt* self) { self->submit_pin(); }), this);
    update_pin_response();
    present();
    gtk_widget_grab_focus(GTK_WIDGET(m_pin_row));
}

bool PasskeyPrompt::can_submit_pin() const
{
    if (!m_pin_row)
        return false;
    // NB: The vault and a security key count the code points of the PIN in Unicode Normalization Form C. A PIN with
    //     enough bytes can have too few of those.
    auto const* pin = gtk_editable_get_text(GTK_EDITABLE(m_pin_row));
    g_autofree char* normalized = g_utf8_normalize(pin, -1, G_NORMALIZE_NFC);
    if (!normalized || static_cast<size_t>(g_utf8_strlen(normalized, -1)) < m_shortest_pin)
        return false;
    return !m_pin_confirmation_row || strcmp(gtk_editable_get_text(GTK_EDITABLE(m_pin_confirmation_row)), pin) == 0;
}

void PasskeyPrompt::update_pin_response()
{
    if (m_dialog)
        adw_alert_dialog_set_response_enabled(m_dialog, "continue", can_submit_pin());
}

void PasskeyPrompt::submit_pin()
{
    if (!m_on_pin || !can_submit_pin())
        return;
    auto on_pin = move(m_on_pin);
    auto const* text = gtk_editable_get_text(GTK_EDITABLE(m_pin_row));
    auto pin = MUST(String::from_utf8(StringView { text, strlen(text) }));
    // NB: The PIN stays in the dialog no longer than the user needs it there.
    m_step = Step::None;
    close_dialog();
    on_pin(move(pin));
}

void PasskeyPrompt::show_message(WebView::PasskeyMessage message, String const& site)
{
    ByteString title;
    ByteString body;
    switch (message) {
    case WebView::PasskeyMessage::SecurityKeyHasNoPasskey:
        title = ByteString::formatted("No Passkey for {} on This Security Key", site);
        body = "Sign in another way, or use the security key that has your passkey for this site.";
        break;
    case WebView::PasskeyMessage::SecurityKeyAlreadyHasPasskey:
        title = "This Security Key Already Has Your Passkey";
        body = ByteString::formatted("It has a passkey for your account on {}, so it needs no other.", site);
        break;
    case WebView::PasskeyMessage::SecurityKeyPinBlocked:
        title = "This Security Key Takes No More PINs";
        body = "Remove the key and connect it again to try once more. After too many wrong PINs, a key must be reset before it works again.";
        break;
    case WebView::PasskeyMessage::SecurityKeyNotSupported:
        title = ByteString::formatted("This Security Key Cannot Do What {} Asks For", site);
        break;
    case WebView::PasskeyMessage::PhoneHasNoPasskey:
        title = ByteString::formatted("No Passkey for {} on This Phone", site);
        body = "Sign in another way, or use the device that has your passkey for this site.";
        break;
    case WebView::PasskeyMessage::PhoneAlreadyHasPasskey:
        title = "This Phone Already Has Your Passkey";
        body = ByteString::formatted("It has a passkey for your account on {}, so it needs no other.", site);
        break;
    case WebView::PasskeyMessage::PhoneNotSupported:
        title = ByteString::formatted("This Phone Cannot Do What {} Asks For", site);
        break;
    }
    auto* dialog = begin_step(Step::Message, PASSKEY_ICON, title, body);
    adw_alert_dialog_add_response(dialog, "ok", "_OK");
    present();
}

void PasskeyPrompt::dismiss()
{
    if (m_step == Step::None || m_step == Step::Message)
        return;
    // The prompt for the touch of a security key answers only when the user cancels it, and here the user did not.
    m_on_cancel = nullptr;
    give_no_answer();
    m_step = Step::None;
    close_dialog();
}

}
