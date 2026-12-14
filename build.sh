#!/usr/bin/env bash
# Rebuild the patched hyprbars against the installed Hyprland and swap it into
# the running session. Run after every Hyprland update: a plugin built for
# another Hyprland version won't load, and the title bars fall back to the
# packaged (unpatched) plugin, or vanish if that is out of date too.
set -euo pipefail
cd "$(dirname "$0")/hyprbars"
make clean >/dev/null 2>&1 || true
make all
lib="$HOME/.local/lib/libhyprbars-geovane.so"
mkdir -p "${lib%/*}"
# Never overwrite a loaded .so in place: write beside it and rename.
install -m755 hyprbars.so "$lib.new" && mv -f "$lib.new" "$lib"
if [[ -n ${HYPRLAND_INSTANCE_SIGNATURE:-} ]]; then
  for loaded in $(grep -ho '/[^ ]*hyprbars[^ ]*\.so' /proc/"$(pgrep -x Hyprland)"/maps | sort -u); do
    hyprctl plugin unload "$loaded" >/dev/null
  done
  # Load it directly, then reload for the settings. Leaving the load to the
  # config's hl.plugin.load during a reload loses the bars until next login.
  hyprctl plugin load "$lib" >/dev/null
  hyprctl reload >/dev/null
  hyprctl configerrors
fi
echo "hyprbars-geovane built for Hyprland $(pkg-config --modversion hyprland)"
