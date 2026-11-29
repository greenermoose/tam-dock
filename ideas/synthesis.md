# Dock research synthesis

Reviewed 2026-11-28 using upstream source and documentation and local
Tamlinux source. Live performance and usability remain trial criteria.

## Parity first

[Omarchy](omarchy.md) provides two comparisons. Its current Quickshell
bar is a workspace and status surface, and its floating-workspace dock
is an app launcher and switcher. The older [Waybar](waybar.md)
configuration provides a second check on crowded layouts. Preserve the
0.7.8 Tamlinux center anchor, inward panels, tray drawer, and top/bottom
work-area reservation. Give menu and overflow controls visible keyboard
focus and restore focus on dismissal. [P01](../plans/P01-native-dock.md)
covers layout and menu behavior. [P02](../plans/P02-desktop-parity.md)
covers widgets, panels, and the session cutover.
[Tamlinux 0.7.8 bar layout](https://github.com/greenermoose/tamlinux/blob/bb2b6c327646438240246d0a214b7bfe6c7463d3/src/desktop/shell/host/BarLayout.qml)

## Optional app switching after parity

[Ironbar](ironbar.md) and [KDE Plasma](kde-plasma.md) show how stable pins
and grouped window choices can share a layout. [nwg-dock-hyprland](nwg-dock-hyprland.md)
documents desktop-entry mismatches, which need a generic window fallback.
[P03](../plans/P03-grouped-app-switching.md) adopts these ideas after the
parity trial. tam-pane exposes identifiers, titles, activation state and
output membership through wlr foreign-toplevel management. Its activation
handler can switch tags. tam-atom needs a client binding. Minimize and
per-window workspace filtering depend on additional compositor contracts.
[tam-pane implementation](https://github.com/greenermoose/tam-pane/blob/cd4ef418345b3e4c0c9790026928ecc9282d748c/src/foreign_toplevel.c) · [Wayland workspace protocol](https://github.com/wayland-mirror/wayland-protocols/blob/main/staging/ext-workspace/ext-workspace-v1.xml)

## Ideas to revisit

[Dash to Dock](dash-to-dock.md) and [DankMaterialShell](dank-material-shell.md)
show why reveal needs keyboard access, predictable hit regions, and a
hold while a popup is open. Consider simple reveal after app switching.
Leave geometry-driven hiding, vertical layouts, pin dragging, and
thumbnails in ideas until their input, geometry, or capture behavior
can be proved.
