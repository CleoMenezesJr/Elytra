/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibCore/BrowserVersion.h>
#include <LibURL/Parser.h>
#include <LibWebView/Settings.h>
#include <UI/Gtk/BrowserWindow.h>
#include <UI/Gtk/SiteSecurityDialog.h>
#include <UI/Gtk/Tab.h>
#include <UI/Qt/ApplicationCore.h>

#include <adwaita.h>

namespace Ladybird::SiteSecurityDialog {

// NB: The dialog belongs to the site it was opened for, so it keeps the tab's view only as long as both are open.
struct Context {
    AK_ALLOC_WITH_KMALLOC;

    BrowserWindow& window;
    WeakPtr<RemoteView> view;
    URL::Origin origin;
    String origin_string;
    String host;
    WebView::IsPrivate is_private;
    AdwPreferencesGroup* permissions_group { nullptr };
    Vector<GtkWidget*> permission_rows;
};

static char const* permission_title(Web::Permissions::PermissionName name)
{
    switch (name) {
    case Web::Permissions::PermissionName::Camera:
        return "Webcam Access";
    case Web::Permissions::PermissionName::Geolocation:
        return "Location Access";
    case Web::Permissions::PermissionName::Microphone:
        return "Microphone Access";
    case Web::Permissions::PermissionName::Notifications:
        return "Notifications";
    }
    VERIFY_NOT_REACHED();
}

static char const* autoplay_policy_name(Web::HTML::AutoplayPolicy policy)
{
    switch (policy) {
    case Web::HTML::AutoplayPolicy::AllowAudioAndVideo:
        return "Allow";
    case Web::HTML::AutoplayPolicy::BlockAudio:
        return "Without Sound";
    case Web::HTML::AutoplayPolicy::BlockAudioAndVideo:
        return "Deny";
    }
    VERIFY_NOT_REACHED();
}

static GtkWidget* combo_row(char const* title, Vector<ByteString> const& choices, size_t selected)
{
    auto* list = gtk_string_list_new(nullptr);
    for (auto const& choice : choices)
        gtk_string_list_append(list, choice.characters());
    auto* row = adw_combo_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
    adw_combo_row_set_model(ADW_COMBO_ROW(row), G_LIST_MODEL(list));
    adw_combo_row_set_selected(ADW_COMBO_ROW(row), selected);
    g_object_unref(list);
    return row;
}

// A permission the user never decided and the page never asked for has no row, as in the other frontends.
static void fill_permission_rows(Context& context)
{
    for (auto* row : context.permission_rows)
        adw_preferences_group_remove(context.permissions_group, row);
    context.permission_rows.clear();
    if (!context.view)
        return;

    for (auto const& permission : context.view->site_permission_rows()) {
        struct Choice {
            ByteString name;
            Optional<WebView::PermissionDecision> decision;
        };
        Vector<Choice> choices;
        choices.append({ "Allow", WebView::PermissionDecision::Allow });
        // A one-time grant can be kept while it lasts, but not given from here.
        if (permission.one_time_grant_is_live)
            choices.append({ "Allow This Time", WebView::PermissionDecision::AllowOnce });
        choices.append({ "Deny", WebView::PermissionDecision::Block });
        choices.append({ "Ask", {} });

        Vector<ByteString> names;
        size_t selected = 0;
        for (size_t i = 0; i < choices.size(); ++i) {
            names.append(choices[i].name);
            if (choices[i].decision == permission.decision)
                selected = i;
        }
        auto* row = combo_row(permission_title(permission.name), names, selected);
        auto* data = new Function<void(size_t)>([&context, name = permission.name, choices](size_t index) {
            if (!context.view || index >= choices.size())
                return;
            context.view->set_site_permission(context.origin, name, choices[index].decision);
        });
        g_object_set_data_full(G_OBJECT(row), "ladybird-on-select", data, [](gpointer data) { delete static_cast<Function<void(size_t)>*>(data); });
        g_signal_connect(row, "notify::selected", G_CALLBACK(+[](AdwComboRow* row, GParamSpec*, gpointer) {
            auto* on_select = static_cast<Function<void(size_t)>*>(g_object_get_data(G_OBJECT(row), "ladybird-on-select"));
            (*on_select)(adw_combo_row_get_selected(row));
        }),
            nullptr);
        adw_preferences_group_add(context.permissions_group, row);
        context.permission_rows.append(row);
    }
}

static GtkWidget* create_permissions_page(Context& context)
{
    auto& settings = ApplicationCore::settings();
    auto* page = adw_preferences_page_new();

    context.permissions_group = ADW_PREFERENCES_GROUP(adw_preferences_group_new());
    adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), context.permissions_group);

    // Content blocking, which GNOME Web calls its blocking of advertisements.
    auto blocking = context.view->content_blocking_snapshot();
    auto* blocking_row = adw_switch_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(blocking_row), "Content Blocking");
    if (blocking.enabled() && !blocking.blocked_resources.is_empty()) {
        auto subtitle = ByteString::formatted("{} blocked on this page", blocking.blocked_resources.size());
        adw_action_row_set_subtitle(ADW_ACTION_ROW(blocking_row), subtitle.characters());
    }
    adw_switch_row_set_active(ADW_SWITCH_ROW(blocking_row), blocking.enabled());
    gtk_widget_set_sensitive(blocking_row, blocking.can_toggle());
    g_signal_connect_swapped(blocking_row, "notify::active", G_CALLBACK(+[](Context* context, GParamSpec*) {
        if (!context->view)
            return;
        auto snapshot = context->view->content_blocking_snapshot();
        if (!snapshot.site.has_value() || !snapshot.can_toggle())
            return;
        if (ApplicationCore::settings().set_content_blocker_enabled_for_site(*snapshot.site, !snapshot.enabled()).is_error())
            return;
        context->view->reload();
    }),
        &context);
    adw_preferences_group_add(context.permissions_group, blocking_row);

    // Autoplay follows the default of every site unless the site has a policy of its own.
    auto const& autoplay = settings.autoplay_settings();
    static constexpr Web::HTML::AutoplayPolicy policies[] = { Web::HTML::AutoplayPolicy::AllowAudioAndVideo, Web::HTML::AutoplayPolicy::BlockAudio, Web::HTML::AutoplayPolicy::BlockAudioAndVideo };
    Vector<ByteString> autoplay_names;
    for (auto policy : policies)
        autoplay_names.append(autoplay_policy_name(policy));
    autoplay_names.append(ByteString::formatted("Default ({})", autoplay_policy_name(autoplay.policy)));
    size_t autoplay_selected = 3;
    if (auto site_policy = autoplay.site_filters.get(context.origin_string); site_policy.has_value()) {
        for (size_t i = 0; i < 3; ++i) {
            if (policies[i] == *site_policy)
                autoplay_selected = i;
        }
    }
    auto* autoplay_row = combo_row("Media Autoplay", autoplay_names, autoplay_selected);
    g_signal_connect(autoplay_row, "notify::selected", G_CALLBACK(+[](AdwComboRow* row, GParamSpec*, Context* context) {
        auto index = adw_combo_row_get_selected(row);
        if (index < 3)
            ApplicationCore::settings().add_autoplay_site_filter(context->origin_string, policies[index]);
        else
            ApplicationCore::settings().remove_autoplay_site_filter(context->origin_string);
    }),
        &context);
    adw_preferences_group_add(context.permissions_group, autoplay_row);

    auto* force_dark_row = adw_switch_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(force_dark_row), "Force Dark Style");
    adw_switch_row_set_active(ADW_SWITCH_ROW(force_dark_row), settings.force_dark_for_host(context.host, context.is_private));
    g_signal_connect(force_dark_row, "notify::active", G_CALLBACK(+[](AdwSwitchRow* row, GParamSpec*, Context* context) {
        if (!context->host.is_empty())
            ApplicationCore::settings().set_force_dark_for_host(context->host, adw_switch_row_get_active(row), context->is_private);
    }),
        &context);
    adw_preferences_group_add(context.permissions_group, force_dark_row);

    fill_permission_rows(context);

    auto* buttons_group = adw_preferences_group_new();
    auto* buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_set_halign(buttons, GTK_ALIGN_CENTER);
    auto* reset = gtk_button_new_with_mnemonic("_Reset Permissions");
    gtk_widget_add_css_class(reset, "pill");
    g_signal_connect_swapped(reset, "clicked", G_CALLBACK(+[](Context* context) {
        if (!context->view)
            return;
        context->view->reset_site_permissions(context->origin);
        ApplicationCore::settings().remove_autoplay_site_filter(context->origin_string);
        if (context->is_private == WebView::IsPrivate::Yes)
            ApplicationCore::settings().reset_private_force_dark_for_host(context->host);
        else
            ApplicationCore::settings().reset_host_setting(WebView::HostSetting::ForceDark, context->host);
        fill_permission_rows(*context);
    }),
        &context);
    auto* all = gtk_button_new_with_mnemonic("_All Site Settings");
    gtk_widget_add_css_class(all, "pill");
    g_signal_connect_swapped(all, "clicked", G_CALLBACK(+[](Context* context) {
        context->window.new_tab_from_url(URL::Parser::basic_parse("about:settings#permissions"sv).release_value(), Web::HTML::ActivateTab::Yes);
    }),
        &context);
    gtk_box_append(GTK_BOX(buttons), reset);
    gtk_box_append(GTK_BOX(buttons), all);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(buttons_group), buttons);
    adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(buttons_group));

    return page;
}

static char const* explanation_for_page_without_site(URL::URL const& url)
{
    if (url.scheme() == "about"sv)
        return BROWSER_NAME " pages have no site settings.";
    if (url.scheme() == "file"sv)
        return "Files on this computer have no site settings.";
    // NB: A page from a website can still have no origin of its own to keep settings for, for example when its
    //     Content-Security-Policy sandboxes it.
    if (url.scheme().is_one_of("http"sv, "https"sv))
        return "This page has no site settings.";
    return "Pages that are not from a website have no site settings.";
}

void present(BrowserWindow& window, Tab& tab)
{
    auto& view = tab.view();
    auto origin = view.permission_origin();

    auto* dialog = adw_dialog_new();
    adw_dialog_set_content_width(dialog, 480);
    adw_dialog_set_content_height(dialog, 600);
    auto* toolbar_view = adw_toolbar_view_new();
    auto* header_bar = adw_header_bar_new();
    adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar_view), header_bar);
    adw_dialog_set_child(dialog, toolbar_view);

    if (origin.is_opaque()) {
        auto* status = adw_status_page_new();
        adw_status_page_set_icon_name(ADW_STATUS_PAGE(status), "ephy-permission-generic-symbolic");
        adw_status_page_set_title(ADW_STATUS_PAGE(status), "No Site Settings");
        adw_status_page_set_description(ADW_STATUS_PAGE(status), explanation_for_page_without_site(view.url()));
        adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar_view), status);
        adw_dialog_set_title(dialog, "Security & Permissions");
        adw_dialog_present(dialog, GTK_WIDGET(window.gtk_window()));
        return;
    }

    auto host = origin.host().serialize().to_byte_string();
    auto* context = new Context {
        .window = window,
        .view = view.make_weak_ptr<RemoteView>(),
        .origin = origin,
        .origin_string = origin.serialize(),
        .host = view.current_host_for_settings(),
        .is_private = view.is_private(),
        .permissions_group = nullptr,
        .permission_rows = {},
    };
    g_signal_connect_swapped(dialog, "closed", G_CALLBACK(+[](Context* context) { delete context; }), context);

    auto* stack = adw_view_stack_new();
    auto* switcher = adw_view_switcher_new();
    adw_view_switcher_set_stack(ADW_VIEW_SWITCHER(switcher), ADW_VIEW_STACK(stack));
    adw_view_switcher_set_policy(ADW_VIEW_SWITCHER(switcher), ADW_VIEW_SWITCHER_POLICY_WIDE);
    adw_header_bar_set_title_widget(ADW_HEADER_BAR(header_bar), switcher);
    adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar_view), stack);

    // NB: Loopback hosts are potentially trustworthy even over plain HTTP, as in the location bar.
    auto is_secure = origin.scheme() == "https"sv || origin.host().is_loopback_or_localhost();
    auto* status = adw_status_page_new();
    adw_status_page_set_title(ADW_STATUS_PAGE(status), host.characters());
    adw_status_page_set_icon_name(ADW_STATUS_PAGE(status), is_secure ? "channel-secure-symbolic" : "channel-insecure-symbolic");
    adw_status_page_set_description(ADW_STATUS_PAGE(status), is_secure ? "Your connection seems to be secure" : "This site has no security. An attacker could see any information you send, or control the content that you see");
    auto* security_page = adw_view_stack_add_titled_with_icon(ADW_VIEW_STACK(stack), status, "security-page", "_Security", "ephy-shield-safe-symbolic");
    adw_view_stack_page_set_use_underline(security_page, TRUE);

    auto* preferences_page = create_permissions_page(*context);
    auto* permissions_page = adw_view_stack_add_titled_with_icon(ADW_VIEW_STACK(stack), preferences_page, "permissions-page", "_Permissions", "ephy-permission-generic-symbolic");
    adw_view_stack_page_set_use_underline(permissions_page, TRUE);

    adw_dialog_present(dialog, GTK_WIDGET(window.gtk_window()));
}

}
