# Waybar

## What it is

An MIT-licensed C++ and GTK Wayland bar with configurable modules. This
review covers the 0.16.0 bar and taskbar manuals and Omarchy's 3.8.2 setup.
Omarchy shipped a 26-pixel top bar with three regions, clickable workspaces,
custom script and signal modules, and a collapsible tray. [Waybar release](https://github.com/Alexays/Waybar/releases/tag/0.16.0) · [Omarchy 3.8.2 configuration](https://github.com/omacom/omarchy/blob/v3.8.2/config/waybar/config.jsonc)

## Ideas worth taking

- **Adopt ([P01, 0.2.0](../plans/P01-native-dock.md)).** Treat centering
  and crowding as separate checks. Waybar's fixed center can move under
  pressure. Protect the configured anchor when the groups fit and offer
  a labeled, keyboard-operable overflow when they collide. [Bar manual](https://github.com/Alexays/Waybar/blob/0.16.0/man/waybar.5.scd.in)
- **Adopt ([P03, 0.5.0](../plans/P03-grouped-app-switching.md)).** Keep the
  task list optional. Waybar offers the foreign-toplevel taskbar as a
  separate module, so a workspace and status bar need not include it.
  [Taskbar manual](https://github.com/Alexays/Waybar/blob/0.16.0/man/waybar-wlr-taskbar.5.scd)

## Things to avoid

- **Reject.** A second bar configuration and script-module format would
  leave users maintaining two layouts and two sets of action contracts.

## Where to look

The linked manuals document output selection, fixed centering, and the
taskbar's compositor protocol.
