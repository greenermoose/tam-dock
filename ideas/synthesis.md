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

## macOS and Windows

| Question | [macOS](macos.md) | [Windows 11](windows.md) |
| --- | --- | --- |
| Where do actions live? | The top menu bar combines app commands and system status. A separate Dock holds favorites and open apps. | Start, Search, app tasks and the system tray share one taskbar. |
| How is system status exposed? | Control Center groups quick controls and lets users promote some to the bar. Date and time open Notification Center. | The network, volume and battery cluster opens Quick Settings. The clock or bell opens the calendar and notifications. Hidden tray icons have their own drawer. |
| What happens to a pin? | The slot stays put and an optional dot marks an open app. Recents and minimized windows can occupy separate areas. | The same slot can launch or switch. Running and active states have separate cues, and app overflow preserves access when the group fills. |
| How does the keyboard reach it? | Separate commands focus the menu bar, status menus and Dock. | Separate commands focus the apps and tray or open the settings and notifications flyouts. Number shortcuts act directly on app slots. |

The two layouts put app switching in different places, but their keyboard
paths keep system status and apps easy to reach independently. In
[P01](../plans/P01-native-dock.md), keep named overflow and test keyboard
traversal on narrow and mixed-scale outputs. In
[P02](../plans/P02-desktop-parity.md), keep the tray drawer independent
of app overflow and preserve visible entry points for common controls.
Microsoft's mixed-DPI overflow regression is a concrete example of the
clock getting crowded out. [Apple menu bar guidance](https://developer.apple.com/design/human-interface-guidelines/the-menu-bar) · [Microsoft overflow regression](https://blogs.windows.com/windows-insider/2022/09/01/announcing-windows-11-insider-preview-build-25193/)

In [P03](../plans/P03-grouped-app-switching.md), keep each pin in its slot
as windows come and go. Give live windows and focus separate cues and
offer a titled, keyboard-operable chooser for groups. macOS can mark an
app open after its last window closes. tam-dock's marker should describe
the live window state it receives from tam-pane.
[Apple Dock guidance](https://developer.apple.com/design/human-interface-guidelines/dock-menus) · [Microsoft taskbar guide](https://support.microsoft.com/en-us/windows/experience/personalization/customize-the-taskbar-in-windows)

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
