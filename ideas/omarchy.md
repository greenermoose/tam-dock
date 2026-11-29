# Omarchy

## What it is

An MIT-licensed Arch and Hyprland desktop distribution. This review
covers the QML and JavaScript Quickshell bar and dock shipped in 4.5.0,
plus the older Waybar configuration from 3.8.2. [License](https://github.com/omacom/omarchy/blob/v4.5.0/LICENSE) · [Quattro switch to Quickshell](https://github.com/omacom/omarchy/pull/6231)

## Ideas worth taking

- **Adopt ([P01, 0.2.0](../plans/P01-native-dock.md)).** The top bar
  centers its clock independently of the workspace and status groups.
  Other center widgets flow out from either side of the clock. Tamlinux
  0.7.8 already uses this arrangement. Preserve it on asymmetric layouts
  and make crowded controls reachable through overflow. [Shipped layout](https://github.com/omacom/omarchy/blob/v4.5.0/config/omarchy/shell.json) · [Bar documentation](https://github.com/omacom/omarchy/blob/v4.5.0/shell/plugins/bar/README.md)
- **Adopt ([P02, 0.3.0](../plans/P02-desktop-parity.md)).** Keep popups
  opening inward from either bar edge, consistent icon slots, and a tray
  drawer with pinned icons. The drawer keeps background apps reachable
  without a permanently wide tray. [Bar documentation](https://github.com/omacom/omarchy/blob/v4.5.0/shell/plugins/bar/README.md)
- **Adopt ([P03, 0.5.0](../plans/P03-grouped-app-switching.md)).** In 4.5.0
  a separate app dock appears on floating workspaces. It groups running
  windows by app and keeps pins in stable slots. Use the grouping and
  launch-or-focus behavior in the later native app switcher. [Floating workspaces](https://github.com/omacom/omarchy/blob/v4.5.0/manual/04-navigation.md#floating-workspaces) · [Dock model](https://github.com/omacom/omarchy/blob/v4.5.0/shell/plugins/dock/DockModel.js)
- **Consider.** Drag-to-pin, four edges, and edge reveal all introduce
  layout or input behavior beyond the parity trial. The separate dock's
  overlay and narrow hit region provide a reference for a future reveal
  experiment. [Dock window](https://github.com/omacom/omarchy/blob/v4.5.0/shell/plugins/dock/DockWindow.qml)

## Things to avoid

- **Reject.** Copying the special-workspace minimization scheme would
  couple the native dock to Hyprland workspace semantics. tam-pane has
  its own tag model and currently offers activation without minimize.
  [Omarchy dock](https://github.com/omacom/omarchy/blob/v4.5.0/shell/plugins/dock/Dock.qml) · [tam-pane handlers](https://github.com/greenermoose/tam-pane/blob/cd4ef418345b3e4c0c9790026928ecc9282d748c/src/foreign_toplevel.c)

## Where to look

Use the linked release sources for the current bar and dock. See
[Waybar](waybar.md) for Omarchy's 3.8.2 bar.
