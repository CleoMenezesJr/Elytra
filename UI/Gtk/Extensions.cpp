/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/ByteString.h>
#include <AK/HashMap.h>
#include <LibGfx/Bitmap.h>
#include <LibGfx/ShareableBitmap.h>
#include <UI/Gtk/Extensions.h>

namespace Ladybird::Extensions {

static Vector<Hub::ExtensionAction> s_actions;
static bool s_has_loaded_extensions { false };

Vector<Hub::ExtensionAction> const& actions()
{
    return s_actions;
}

bool has_loaded_extensions()
{
    return s_has_loaded_extensions;
}

void set_actions(Vector<Hub::ExtensionAction> actions, bool has_loaded_extensions)
{
    s_actions = move(actions);
    s_has_loaded_extensions = has_loaded_extensions;
}

Optional<Hub::ExtensionAction const&> action_for(StringView extension_id)
{
    for (auto const& action : s_actions) {
        if (action.extension_id == extension_id)
            return action;
    }
    return {};
}

Hub::ExtensionActionState const& state_for(Hub::ExtensionAction const& action, Optional<u64> tab_id)
{
    if (tab_id.has_value()) {
        for (auto const& tab : action.tabs) {
            if (tab.tab_id == *tab_id)
                return tab.state;
        }
    }
    return action.state;
}

GdkTexture* icon_texture(Hub::ExtensionActionState const& state)
{
    if (!state.icon.has_value())
        return nullptr;
    auto const* bitmap = state.icon->bitmap();
    if (!bitmap)
        return nullptr;

    auto premultiplied = bitmap->alpha_type() == Gfx::AlphaType::Premultiplied;
    GdkMemoryFormat format;
    switch (bitmap->format()) {
    case Gfx::BitmapFormat::RGBA8888:
        format = premultiplied ? GDK_MEMORY_R8G8B8A8_PREMULTIPLIED : GDK_MEMORY_R8G8B8A8;
        break;
    case Gfx::BitmapFormat::BGRx8888:
        format = GDK_MEMORY_B8G8R8X8;
        break;
    case Gfx::BitmapFormat::RGBx8888:
        format = GDK_MEMORY_R8G8B8X8;
        break;
    default:
        format = premultiplied ? GDK_MEMORY_B8G8R8A8_PREMULTIPLIED : GDK_MEMORY_B8G8R8A8;
        break;
    }
    auto* bytes = g_bytes_new(bitmap->scanline_u8(0), bitmap->pitch() * bitmap->height());
    auto* texture = gdk_memory_texture_new(bitmap->width(), bitmap->height(), format, bytes, bitmap->pitch());
    g_bytes_unref(bytes);
    return texture;
}

// NB: Everything that the prompt shows comes from the Hub, which words it and names what the package asks for in it, so
//     all of it is plain text, which is never read as markup.
static GtkWidget* plain_label(String const& text, char const* css_class = nullptr)
{
    auto* label = gtk_label_new(text.to_byte_string().characters());
    gtk_label_set_wrap(GTK_LABEL(label), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(label), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_xalign(GTK_LABEL(label), 0);
    if (css_class)
        gtk_widget_add_css_class(label, css_class);
    return label;
}

static void add_permission_groups(GtkBox* box, Vector<Hub::ExtensionPermissionGroup> const& groups)
{
    for (auto const& group : groups) {
        gtk_box_append(box, plain_label(group.heading, "heading"));
        for (auto const& line : group.lines) {
            auto* label = plain_label(MUST(String::formatted("• {}", line)));
            gtk_widget_set_margin_start(label, 12);
            gtk_box_append(box, label);
        }
    }
}

static void answer_install(u64 request_id, bool accepted)
{
    if (auto* hub = HubConnection::the_if_connected())
        hub->async_answer_extension_install(request_id, accepted);
}

void show_install_prompt(Hub::ExtensionInstallPrompt const& prompt, GtkWidget* parent)
{
    auto heading = prompt.is_reapproval ? "Review Extension?"sv : prompt.is_update ? "Update Extension?"sv : "Add Extension?"sv;
    auto* dialog = adw_alert_dialog_new(ByteString(heading).characters(), nullptr);

    auto* content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_box_append(GTK_BOX(content), plain_label(prompt.title, "title-4"));
    gtk_box_append(GTK_BOX(content), plain_label(prompt.version_line, "dim-label"));

    // NB: What the extension may do is listed in full, and long lists scroll.
    auto* permissions = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_box_append(GTK_BOX(permissions), plain_label(prompt.intro));
    add_permission_groups(GTK_BOX(permissions), prompt.groups);
    if (prompt.kept_intro.has_value()) {
        // NB: What an update keeps was accepted before, so it is shown once asked for, after what is new.
        auto* kept = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        add_permission_groups(GTK_BOX(kept), prompt.kept_groups);
        auto* expander = gtk_expander_new(prompt.kept_intro->to_byte_string().characters());
        gtk_expander_set_child(GTK_EXPANDER(expander), kept);
        gtk_box_append(GTK_BOX(permissions), expander);
    }
    auto* scrolled_window = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled_window), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scrolled_window), TRUE);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scrolled_window), 320);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled_window), permissions);
    gtk_box_append(GTK_BOX(content), scrolled_window);

    if (prompt.replaces_folder_copy)
        gtk_box_append(GTK_BOX(content), plain_label("Replaces the copy loaded from a folder and erases its data."_string));
    gtk_box_append(GTK_BOX(content), plain_label(prompt.notice, "caption"));

    adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(dialog),
        "cancel", "_Cancel",
        "install", prompt.is_reapproval ? "_Allow" : prompt.is_update ? "_Update" : "_Add",
        nullptr);
    adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(dialog), "install", ADW_RESPONSE_SUGGESTED);

    // NB: Nobody vouches for an unsigned extension, so the user does, before it can be added.
    if (!prompt.is_signed) {
        auto* trust = gtk_check_button_new_with_mnemonic("I _trust this extension");
        gtk_box_append(GTK_BOX(content), trust);
        adw_alert_dialog_set_response_enabled(ADW_ALERT_DIALOG(dialog), "install", FALSE);
        g_signal_connect(trust, "toggled", G_CALLBACK(+[](GtkCheckButton* button, gpointer dialog) {
            adw_alert_dialog_set_response_enabled(ADW_ALERT_DIALOG(dialog), "install", gtk_check_button_get_active(button));
        }),
            dialog);
    }
    adw_alert_dialog_set_extra_child(ADW_ALERT_DIALOG(dialog), content);
    // NB: The default answer installs nothing, so that a key pressed by mistake as the prompt appears adds nothing.
    adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(dialog), "cancel");
    adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(dialog), "cancel");

    // NB: The dialog gives one answer, the close response when it goes away unanswered, so the Hub never hears a
    //     decline before an acceptance.
    adw_alert_dialog_choose(ADW_ALERT_DIALOG(dialog), parent, nullptr, [](GObject* source, GAsyncResult* result, gpointer data) {
        auto request_id = static_cast<u64>(reinterpret_cast<uintptr_t>(data));
        auto const* response = adw_alert_dialog_choose_finish(ADW_ALERT_DIALOG(source), result);
        answer_install(request_id, response && !strcmp(response, "install"));
    },
        reinterpret_cast<gpointer>(static_cast<uintptr_t>(prompt.request_id)));
}

// The permission prompts on display, by the Hub's request, which the Hub can take back before the user answers.
static HashMap<u64, AdwDialog*> s_permission_prompts;

void show_permission_prompt(Hub::ExtensionPermissionPrompt const& prompt, GtkWidget* parent)
{
    auto* dialog = adw_alert_dialog_new(prompt.title.to_byte_string().characters(), nullptr);

    auto* permissions = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_box_append(GTK_BOX(permissions), plain_label(prompt.intro));
    add_permission_groups(GTK_BOX(permissions), prompt.groups);
    auto* scrolled_window = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled_window), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scrolled_window), TRUE);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scrolled_window), 320);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled_window), permissions);
    adw_alert_dialog_set_extra_child(ADW_ALERT_DIALOG(dialog), scrolled_window);

    adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(dialog),
        "deny", "_Deny",
        "allow", "_Allow",
        nullptr);
    adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(dialog), "allow", ADW_RESPONSE_SUGGESTED);
    // NB: The default answer grants nothing, so that a key pressed by mistake as the prompt appears grants nothing.
    adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(dialog), "deny");
    adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(dialog), "deny");

    s_permission_prompts.set(prompt.request_id, ADW_DIALOG(dialog));
    // NB: A prompt that goes away unanswered denies. The Hub ignores the answer to a prompt that was answered already.
    adw_alert_dialog_choose(ADW_ALERT_DIALOG(dialog), parent, nullptr, [](GObject* source, GAsyncResult* result, gpointer data) {
        auto request_id = static_cast<u64>(reinterpret_cast<uintptr_t>(data));
        auto const* response = adw_alert_dialog_choose_finish(ADW_ALERT_DIALOG(source), result);
        s_permission_prompts.remove(request_id);
        if (auto* hub = HubConnection::the_if_connected())
            hub->async_answer_extension_permission_prompt(request_id, response && !strcmp(response, "allow"));
    },
        reinterpret_cast<gpointer>(static_cast<uintptr_t>(prompt.request_id)));
}

void close_permission_prompt(u64 request_id)
{
    if (auto dialog = s_permission_prompts.get(request_id); dialog.has_value())
        adw_dialog_force_close(*dialog);
}

static Vector<ByteString> s_packages_to_install;

Vector<URL::URL> take_out_packages(Vector<URL::URL> const& urls)
{
    Vector<URL::URL> rest;
    for (auto const& url : urls) {
        if (url.scheme() == "file"sv) {
            auto path = URL::percent_decode(url.serialize_path());
            if (path.ends_with(".xpi"sv, CaseSensitivity::CaseInsensitive)) {
                s_packages_to_install.append(path);
                continue;
            }
        }
        rest.append(url);
    }
    return rest;
}

void install_taken_out_packages()
{
    auto* hub = HubConnection::the_if_connected();
    for (auto& path : s_packages_to_install) {
        if (hub)
            hub->async_install_extension_from_file(path);
    }
    s_packages_to_install.clear();
}

void choose_file_to_install(GtkWindow* parent)
{
    auto* dialog = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dialog, "Install Extension");

    auto* filter = gtk_file_filter_new();
    gtk_file_filter_set_name(filter, "Extensions");
    gtk_file_filter_add_pattern(filter, "*.xpi");
    gtk_file_filter_add_pattern(filter, "*.zip");
    // NB: A file picker of the desktop can hide an extension that it does not know the type of, so the user can turn
    //     the filter off. The Hub checks what the file holds, whatever its name.
    auto* all_files = gtk_file_filter_new();
    gtk_file_filter_set_name(all_files, "All Files");
    gtk_file_filter_add_pattern(all_files, "*");
    auto* filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
    g_list_store_append(filters, filter);
    g_list_store_append(filters, all_files);
    gtk_file_dialog_set_filters(dialog, G_LIST_MODEL(filters));
    gtk_file_dialog_set_default_filter(dialog, filter);
    g_object_unref(filters);
    g_object_unref(filter);
    g_object_unref(all_files);

    gtk_file_dialog_open(dialog, parent, nullptr, +[](GObject* source, GAsyncResult* result, gpointer) {
        auto* file = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), result, nullptr);
        if (!file)
            return;
        if (auto* path = g_file_get_path(file)) {
            if (auto* hub = HubConnection::the_if_connected())
                hub->async_install_extension_from_file(ByteString { path });
            g_free(path);
        }
        g_object_unref(file);
    },
        nullptr);
    g_object_unref(dialog);
}

}
