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

`config.h` is ours: it stands in for the one that Epiphany's build generates.

To update them, copy them again from the newer Epiphany commit and record it here. Keep the changes that the frontend
needs outside of these files.
