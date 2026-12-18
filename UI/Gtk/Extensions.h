/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Optional.h>
#include <AK/Vector.h>
#include <LibURL/URL.h>
#include <UI/Qt/HubConnection.h>
#include <adwaita.h>

namespace Ladybird::Extensions {

// The toolbar actions of the extensions, as the Hub last sent them, which every window shows in its extensions menu.
Vector<Hub::ExtensionAction> const& actions();
bool has_loaded_extensions();
void set_actions(Vector<Hub::ExtensionAction>, bool has_loaded_extensions);
Optional<Hub::ExtensionAction const&> action_for(StringView extension_id);

// What the action shows for the tab, which is the tab of the view with the ID.
Hub::ExtensionActionState const& state_for(Hub::ExtensionAction const&, Optional<u64> tab_id);
// The icon of the action, or nothing if the extension has none. The caller owns the texture.
GdkTexture* icon_texture(Hub::ExtensionActionState const&);

// Asks the user whether to add or update the extension, with what it may do, as GNOME Web asks before it installs one.
void show_install_prompt(Hub::ExtensionInstallPrompt const&, GtkWidget* parent);
void choose_file_to_install(GtkWindow* parent);
// Asks the user whether an extension may have the optional permissions that it requested, and answers the Hub.
void show_permission_prompt(Hub::ExtensionPermissionPrompt const&, GtkWidget* parent);
void close_permission_prompt(u64 request_id);

// Takes out the extension packages among URLs the browser was asked to open, such as an .xpi file opened with it from
// the file manager, and returns the rest. The packages are installed once install_taken_out_packages() is called,
// which asks the user first, as installing one from about:extensions does.
Vector<URL::URL> take_out_packages(Vector<URL::URL> const&);
void install_taken_out_packages();

}
