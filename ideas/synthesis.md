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

## Historical and modern dock patterns

[NeXTSTEP](nextstep.md) used lasting app slots to start a stopped app
or retrieve its windows. [RISC OS](risc-os.md) gave devices and apps
distinct positions on one bar. Carry those two choices forward as
stable pins and legible roles. Replace fixed slot counts and
pointer-only scrolling with the existing plans for named overflow reachable by keyboard.

[GNOME Shell](gnome-shell.md) keeps status persistent and opens an
Activities overview for browsing, search and switching. [ChromeOS](chromeos.md)
gives the Shelf, searchable Launcher and status area distinct entry
points. Their designs support a visible launch affordance, an existing
shortcut into Go, and a browse path for users who do not yet know the
command they want.

## Raycast and Go

| Tamlinux surface | User task |
| --- | --- |
| Persistent bar and pins | Glance at status or use a familiar app slot. P03 adds focus and grouped window choices. |
| Start and Quick Launch | Browse a small curated list of actions and destinations. |
| Go and Apps | Use the existing menu service to find an app, command or route by name. Preserve select/input callers. |

[Raycast](raycast.md) demonstrates focused search, one clear primary
action and named secondary actions. For [P01](../plans/P01-native-dock.md),
preserve the existing behaviors first. Go opens from Meta+Space and
the bar, Apps has Ctrl+F12, and Start opens Quick Launch and Settings.
The 0.7.8 menu already searches labels and aliases and exposes named
routes. [Tamlinux bindings](https://github.com/greenermoose/tamlinux/blob/bb2b6c327646438240246d0a214b7bfe6c7463d3/src/desktop/session/tam-pane.lua#L211-L214) · [Raycast search](https://manual.raycast.com/search-bar)

[P04](../plans/P04-go-search.md) adds predictable exact-route and alias
ranking, explicit favorites, and named actions that return to the
current query and selection. The Windows route shares P03's live
window model and activates the exact selected window. [Raycast action panel](https://manual.raycast.com/action-panel) · [Raycast window navigation](https://manual.raycast.com/navigation#switch-windows)

## Quick controls and reveal

[P05](../plans/P05-quick-controls.md) draws on the macOS and Windows
control panels and the actionable status icons in RISC OS. It gathers
common network, audio, and display actions while retaining the direct
widget paths, tray drawer, and notification history.

[P06](../plans/P06-reveal-and-polish.md) draws on
[Dash to Dock](dash-to-dock.md), [DankMaterialShell](dank-material-shell.md),
[nwg-dock-hyprland](nwg-dock-hyprland.md), and Omarchy for simple
reveal with a narrow pointer target, keyboard access, and popup hold.
The same bar can stay visible or reveal on configured outputs.

## Ideas to revisit

- Geometry-driven hiding needs reliable geometry and overlap events.
  Vertical edges need a layout, overflow, and popup trial at mixed
  scales. Drag-to-pin needs keyboard reordering and safe persistence.
- Output filters need reliable output membership across window moves.
  Per-workspace filtering needs window-to-tag membership,
  click-to-minimize needs compositor support, and thumbnails need a
  capture contract that handles lock and window closure.
- Launch acknowledgement needs a way to distinguish a pending request
  from success when an app reuses a running process. Quick Launch
  can carry web and routine shortcuts through existing catalog routes.
  Direct keyboard access to app and status areas needs a shortcut
  conflict check.
- Learned ranking, recent-file indexing, extension distribution,
  and global app menus stay outside the delivery roadmap.
