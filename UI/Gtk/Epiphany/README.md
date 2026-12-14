# Files from GNOME Web (Epiphany)

These files come unchanged from GNOME Web (Epiphany), <https://gitlab.gnome.org/GNOME/epiphany>, and keep its license,
the GNU General Public License, version 3 or later. Since the GTK frontend links them, the `ladybird` binary built with
the GTK frontend is distributed under the GPL-3.0-or-later as a whole.

| File | Source |
| --- | --- |
| `ephy-tab-sidebar.c`, `ephy-tab-sidebar.h` | `src/` in merge request !2266 ("Add a vertical tab sidebar", Christophe Jean), commit `0afa737246a4` |
| `ephy-sidebar-hide-symbolic.svg`, `ephy-sidebar-hide-symbolic-rtl.svg` | `src/resources/` in the same commit |
| `ephy-downloads-paintable.c`, `ephy-downloads-paintable.h`, `ephy-download-symbolic.svg`, `ephy-download-done-symbolic.svg` | `src/` and `src/resources/` of the `interactive-screenshot` branch, commit `63c1e8204` |
| `tab-sidebar.css` | The tab sidebar rules at the end of `src/resources/style.css` in the same commit |
| `ephy-site-menu-button-symbolic.gpa`, `ephy-shield-safe-symbolic.svg`, `ephy-permission-generic-symbolic.svg`, `channel-insecure-symbolic.svg` | `src/resources/` of the `interactive-screenshot` branch, commit `63c1e8204` |
| `incognito.css` | The incognito mode rules at the start of `src/resources/style.css` in the same commit |
| `screenshot.css` | The `.screenshot-toolbar` rules that the `interactive-screenshot` branch (Cleo Menezes Jr.) adds to `src/resources/style.css`, commit `63c1e8204` |

Elytra's application icon, `UI/Gtk/freedesktop/io.github.cleomenezesjr.Elytra.svg`, is GNOME Web's
`data/icons/hicolor/scalable/apps/org.gnome.Epiphany.svg` from commit `6abc33b634ee`, unchanged but for its name.

`config.h` is ours: it stands in for the one that Epiphany's build generates.

`ephy-tab-sidebar.c` and `tab-sidebar.css` are changed from GNOME Web's in one way, in the parts marked "Ladybird":
a tab shows a spinner while its page loads, the indicator of its page (such as the one for sound) before its close
button, and a mark when it needs attention, as the tab bar does. A tab that is only its icon, pinned or in a collapsed
sidebar, shows the indicator in the place of its icon, as a pinned tab of the tab bar does, and a collapsed sidebar lays
its tabs out like the pinned ones.

To update them, copy them again from the newer Epiphany commit and record it here. Keep the changes that the frontend
needs outside of these files.
