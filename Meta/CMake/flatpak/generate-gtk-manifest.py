#!/usr/bin/env python3

# Derives a GNOME-runtime manifest for the Gtk/libadwaita frontend from the upstream Qt manifest, so that the
# dependency modules stay in step with upstream on every rebase.
#
# The app keeps the upstream app-id and is built on its own branch ("gtk"), so that its desktop file and icons
# export as they are, and it can be installed next to the Qt build:
#
#   flatpak run org.ladybird.Ladybird//gtk

import argparse
import json
import pathlib

HERE = pathlib.Path(__file__).resolve().parent

GNOME_VERSION = "51"

# Settings for building on a machine with little memory and disk: no LTO and no separate symbol files.
REPLACED_CONFIG_OPTS = {
    "-DLADYBIRD_ENABLE_LTO=ON": "-DLADYBIRD_ENABLE_LTO=OFF",
    "-DLADYBIRD_GENERATE_SYMBOL_FILES=ON": "-DLADYBIRD_GENERATE_SYMBOL_FILES=OFF",
}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-type", default="Release", help="CMAKE_BUILD_TYPE of the Ladybird module")
    args = parser.parse_args()

    manifest = json.loads((HERE / "org.ladybird.Ladybird.json").read_text())

    manifest["runtime"] = "org.gnome.Platform"
    manifest["runtime-version"] = GNOME_VERSION
    manifest["sdk"] = "org.gnome.Sdk"
    manifest["branch"] = "gtk"

    ladybird = manifest["modules"][-1]
    if ladybird.get("name") != "Ladybird":
        raise SystemExit("The last module of the upstream manifest is no longer Ladybird; update this script")

    opts = []
    for opt in ladybird["config-opts"]:
        if opt.startswith("-DCMAKE_BUILD_TYPE="):
            opt = f"-DCMAKE_BUILD_TYPE={args.build_type}"
        opts.append(REPLACED_CONFIG_OPTS.get(opt, opt))
    opts.append("-DLADYBIRD_GUI_FRAMEWORK=Gtk")
    ladybird["config-opts"] = opts

    # NB: The helper processes keep FONTCONFIG_FILE, which Ladybird lets through to them.
    manifest["finish-args"].append("--env=FONTCONFIG_FILE=/app/share/ladybird/fonts.conf")

    out = HERE / "org.ladybird.Ladybird.Gtk.json"
    out.write_text(json.dumps(manifest, indent=4) + "\n")
    print(out)


if __name__ == "__main__":
    main()
