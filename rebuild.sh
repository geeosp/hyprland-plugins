#!/usr/bin/env bash
# Rebuild our Hyprland plugins when the installed Hyprland or their source has
# changed. Run after Omarchy updates by the post-update hook.
#
# It only builds and installs, and never touches the running session: after an
# update the Hyprland running is still the old one, which a plugin built for the
# new one can't load into. The new plugins load at the next login.
#
#   rebuild.sh [--force]
set -uo pipefail
src="$(cd "$(dirname "$0")" && pwd)"
lib="${PLUGIN_LIB_DIR:-$HOME/.local/lib}"
mkdir -p "$lib"

# The package release too: Omarchy patches Hyprland without a new version.
hyprland="$(pacman -Q hyprland | awk '{print $2}')"
failed=()

build() { # build <folder> <built file> <installed name>
  local dir="$src/$1" out="$lib/$3" stamp="$lib/$3.built-for" want log
  want="$hyprland $(cat "$dir"/*.cpp "$dir"/*.hpp "$dir/Makefile" 2>/dev/null | sha256sum | cut -d' ' -f1)"
  if [[ ${force:-} != 1 && -e $out && $(cat "$stamp" 2>/dev/null) == "$want" ]]; then
    echo "   $1: up to date"
    return
  fi
  echo "   $1: building for Hyprland $hyprland"
  log="$(mktemp)"
  rm -f "$dir/$2"
  if make -C "$dir" all >"$log" 2>&1 && install -m755 "$dir/$2" "$out.new" && mv -f "$out.new" "$out"; then
    echo "$want" > "$stamp"
    rm -f "$log"
  else
    rm -f "$out.new"
    # One built for another Hyprland mustn't load into this one. Out of the way,
    # the config falls back to the packaged plugin, or goes without. One built
    # for this Hyprland, from older source, stays in use.
    if [[ $(cut -d' ' -f1 "$stamp" 2>/dev/null) != "$hyprland" ]]; then
      [[ -e $out ]] && mv -f "$out" "$out.old"
      rm -f "$stamp"
    fi
    echo "!! $1: build failed, see $log"
    failed+=("$1")
  fi
}

[[ ${1:-} == --force ]] && force=1
echo "==> Hyprland plugins"
build hyprbars hyprbars.so libhyprbars-geovane.so
build offscreen-capture offscreen-capture.so libhypr-offscreen-capture.so
build live-drag live-drag.so libhypr-live-drag.so
build click-focus click-focus.so libhypr-click-focus.so

if (( ${#failed[@]} )); then
  omarchy-notification-send -u critical "Hyprland plugins need attention" "Could not rebuild: ${failed[*]}" 2>/dev/null || true
  exit 1
fi
