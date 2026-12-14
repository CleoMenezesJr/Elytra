<p align="center"><img src="../UI/Gtk/freedesktop/io.github.cleomenezesjr.Elytra.svg" width="128" alt=""></p>

<h1 align="center">Elytra</h1>

Elytra is my personal test of what a libadwaita web browser could look like on top of the
[Ladybird](https://ladybird.org) engine. It brings back the GTK frontend that Ladybird once had, and tries to follow
the GNOME guidelines, with GNOME Web as the model.

It is not made by or affiliated with the Ladybird project. Please don't report Elytra's bugs to them. The engine is
still young and so is this, so expect rough edges.

## Install

Elytra comes from a Flatpak repository of its own. Its runtime, GNOME 51, comes from Flathub. Add the repository and
install Elytra from it:

```
flatpak remote-add --user --if-not-exists elytra https://cleomenezesjr.github.io/Elytra/elytra-github.flatpakrepo
flatpak install --user elytra io.github.cleomenezesjr.Elytra
```

Or do both at once by opening
[elytra-github.flatpakref](https://cleomenezesjr.github.io/Elytra/elytra-github.flatpakref) with GNOME Software, or:

```
flatpak install --user https://cleomenezesjr.github.io/Elytra/elytra-github.flatpakref
```

Updates then come with your other apps, from GNOME Software or `flatpak update`.

The same repository is also on Codeberg Pages: use `https://cleomenezesjr.codeberg.page/Elytra/elytra-codeberg.flatpakrepo`
instead.

To remove it:

```
flatpak uninstall --user io.github.cleomenezesjr.Elytra
flatpak remote-delete --user elytra
```

## What's here

This repository is Ladybird with one more frontend, in `UI/Gtk`. Everything else comes from upstream, and the branch is
rebased on it often. The parts of the interface copied from GNOME Web are listed in `UI/Gtk/Epiphany/README.md`.

## Building

Elytra builds as a Flatpak on the GNOME 51 runtime. The manifest comes from upstream's:

```
python3 Meta/CMake/flatpak/generate-gtk-manifest.py
flatpak-builder --user --install build Meta/CMake/flatpak/io.github.cleomenezesjr.Elytra.json
flatpak run io.github.cleomenezesjr.Elytra
```

## License

Ladybird is under the BSD 2-Clause license. The files copied from GNOME Web are under the GPL, version 3 or later, so
Elytra as a whole is too.
