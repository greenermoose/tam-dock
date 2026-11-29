# nwg-dock-hyprland

## What it is

A small MIT-licensed Go and GTK3 dock using gtk-layer-shell. Its upstream
README documents pinned and running apps, focus highlighting, output
selection, exclusive and overlay modes, and a pointer hotspot.
[Upstream README](https://github.com/nwg-piotr/nwg-dock-hyprland/blob/master/README.md)

## Ideas worth taking

- **Adopt ([P03, 0.5.0](../plans/P03-grouped-app-switching.md)).** Plan
  for a compositor app ID that does not match a desktop entry. A window
  with an unresolved ID can still be selected using its title and a
  generic icon. Launch only through a resolved desktop entry.
- **Consider.** Named-output visibility and a simple hotspot are
  candidates after grouped switching gets a desktop trial.

## Things to avoid

- **Reject.** Hyprland IPC as a native dock dependency would tie the
  task buttons to the wrong compositor. Treat app IDs as identifiers
  and resolve them through the existing desktop-entry lookup.

## Where to look

The README describes output and hotspot flags and gives examples of
class-to-desktop-entry mismatches in troubleshooting.
