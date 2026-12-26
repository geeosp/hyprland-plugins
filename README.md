# hyprbars-geovane

Fork of [hyprwm/hyprland-plugins](https://github.com/hyprwm/hyprland-plugins); their README is kept as [README.upstream.md](README.upstream.md).

hyprbars from hyprwm/hyprland-plugins, at the commit the AUR package
hyprland-plugin-hyprbars 0.57.2-4.1 builds, with:

- **Hover tint:** the button under the pointer gets a soft tint of its icon
  color; it is stronger while held down.
- **hover_color:** `add_button` takes an optional `hover_color`, a tint of
  the button's own (shown strong) in place of the icon-colored one. The close
  button uses it for red.
- **Act on release:** a button runs its action when the mouse button is
  released over it. Dragging off it cancels. (Touch still acts on press.)

Changes are marked `geovane:` in `hyprbars/barDeco.cpp` and `barDeco.hpp`.

Branches: `upstream` is the untouched source; `main` is upstream plus the
patch. `~/.config/hypr/titlebars.lua` loads `~/.local/lib/libhyprbars-geovane.so`
when it exists, else the packaged `/usr/lib/libhyprbars.so`.

## offscreen-capture

A plugin of our own, in `offscreen-capture/`. Hyprland doesn't capture windows
that are wholly off their screen, as the scrolling layout leaves them, so live
previews (the dock's, Exposé's) showed nothing for them. This hooks
`CScreenshareManager::onOutputCommit` and serves the captures it skips. It draws
nothing unless a client asks. `~/.config/hypr/offscreen-capture.lua` loads it
from `~/.local/lib/libhypr-offscreen-capture.so`. To turn it off right away:

    hyprctl plugin unload ~/.local/lib/libhypr-offscreen-capture.so

## live-drag

A plugin of our own, in `live-drag/`, for the scrolling layout. Dragging a
window shows where it will land: the others make room for it live.

- **Edges snap, the middle floats.** The outer 20% of a window is a drop zone:
  left and right make a new column, top and bottom stack. Anywhere else the
  window is left floating. One floated by a drag snaps back the same way;
  dialogs and windows floated by hand never do.
- **Zones don't move.** They are those of the layout without the dragged window,
  fixed when the drag starts (worked out again only if a window opens, closes or
  is resized, or the strip is scrolled), so only the pointer's place counts.
- **Within 40 px of the start** a tiled window goes back where it was.
- The window stays under the pointer where it was grabbed. This needs
  `binds:drag_center_window = false`.

`DWELL_MS`, `EDGE` and `HOME` in `main.cpp` tune it. It hooks
`CScrollTapeController::calculateCameraOffset`, to keep the view still during a
drag. `~/.config/hypr/live-drag.lua` loads it from
`~/.local/lib/libhypr-live-drag.so`. To turn it off right away:

    hyprctl plugin unload ~/.local/lib/libhypr-live-drag.so

## click-focus

A plugin of our own, in `click-focus/`, that makes click-to-focus
(`input:follow_mouse = 2`) hold. Without it, hovering a window still focuses it
within about half a second.

Hyprland 0.57 can't let a tiled window pick its own size, so when an X11
(XWayland) window asks for one, `CWindow::onConfigureRequest` re-sends the
layout's size and calls `CInputManager::refocus()`. That is a forced refocus:
the keyboard focus goes to the window under the cursor, whatever `follow_mouse`
says. Steam, Spotify and Godot ask all the time. This hooks both functions:
inside a configure request, the refocus updates only the pointer's focus
(`refocusPointer()`). With `follow_mouse = 1` it changes nothing, and every
other refocus is left alone.

`~/.config/hypr/click-focus.lua` loads it from
`~/.local/lib/libhypr-click-focus.so`. To turn it off right away:

    hyprctl plugin unload ~/.local/lib/libhypr-click-focus.so

## After a Hyprland update

    ~/.local/src/hyprbars-geovane/rebuild.sh

Builds our plugins if Hyprland or their source changed, for the next login; an
Omarchy `post-update` hook runs it. `build.sh` builds hyprbars alone and swaps it
into the running session, for working on it.

## Newer upstream source

If upstream changed its README, keep ours: `git checkout --ours README.md` on a conflict, and copy theirs to README.upstream.md.

    git fetch https://github.com/hyprwm/hyprland-plugins.git main
    git checkout upstream && git merge --ff-only FETCH_HEAD   # or the AUR's commit
    git checkout main && git merge upstream && ./build.sh

## Revert to the packaged plugin

    rm ~/.local/lib/libhyprbars-geovane.so
    hyprctl plugin unload ~/.local/lib/libhyprbars-geovane.so && hyprctl reload
