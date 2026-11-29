# Windows 11

## What it is

Microsoft's proprietary desktop operating system. This review uses
Microsoft's Windows 11 taskbar and accessibility documentation and
release notes. Taskbar options can vary by update and rollout.

## How the surfaces work

- **One taskbar, distinct regions.** Start, Search and Task View share
  the taskbar with pinned and running apps. App buttons are centered by
  default and can be left-aligned. The trailing status area contains
  the tray and clock. Network, volume and battery open Quick Settings.
  The clock or notification bell opens the calendar and notification
  history. Less-used tray icons can live in a hidden-icon menu.
  [Taskbar settings](https://support.microsoft.com/en-us/windows/experience/personalization/customize-the-taskbar-in-windows)
- **App slots.** A pin launches a stopped app or switches to a running
  one. Underlines mark running apps and the active app has a distinct
  accent. Multiple windows can share a button. Users can configure
  combining and labels. Secondary click gives access to tasks and
  recent items through Jump Lists. A separate taskbar overflow retains
  access to app buttons when the task area fills. [Taskbar settings](https://support.microsoft.com/en-us/windows/experience/personalization/customize-the-taskbar-in-windows) · [Windows 11 grouping update](https://support.microsoft.com/en-us/servicing/os/configuration-updates/2023/08/september-26-2023-windows-configuration-update) · [Taskbar overflow](https://blogs.windows.com/windowsexperience/2022/10/18/making-the-everyday-easier-with-new-experiences-available-in-windows-11/)
- **Keyboard and outputs.** Windows+T enters the apps area, Windows+B
  enters the tray, Windows+A opens Quick Settings, and Windows+N opens
  notifications. Windows+number launches or switches to the app in
  that slot. Shift adds a separate launch action. Taskbar settings can
  show the bar on multiple displays and govern where app buttons
  appear. Microsoft documented gradual rollout of all four taskbar
  edges in an August 2026 update for 24H2 and 25H2. Some features still
  depend on the chosen edge. [Keyboard shortcuts](https://support.microsoft.com/en-us/accessibility/windows/keyboard-shortcuts-in-windows) · [Taskbar keyboard navigation](https://support.microsoft.com/en-us/accessibility/windows/navigate-and-explore-the-windows-taskbar) · [August 2026 update](https://support.microsoft.com/en-us/servicing/os/windows-11/2026/08/kb5120998-windows-11-24h2-25h2-update)

## Ideas worth taking

- **Adopt ([P01, 0.2.0](../plans/P01-native-dock.md)).** Keep overflow
  discoverable by keyboard and reserve space for the center anchor.
  Exercise narrow and mixed-scale outputs. Microsoft documented
  an overflow regression that overlapped the clock or overflowed
  prematurely on mixed-DPI displays. [Microsoft regression notes](https://blogs.windows.com/windows-insider/2022/09/01/announcing-windows-11-insider-preview-build-25193/)
- **Adopt ([P02, 0.3.0](../plans/P02-desktop-parity.md)).** Keep system
  tray overflow reachable independently of app buttons. Status controls
  and app tasks compete for width even when they share one surface.
- **Adopt ([P03, 0.5.0](../plans/P03-grouped-app-switching.md)).** Give
  launch and activation a stable slot, distinguish running and focused
  state by shape or text as well as color, and send additional apps
  to a labeled overflow.
- **Consider.** Evaluate per-output task filters and direct keyboard
  access to the apps and status regions once their interaction with
  existing Tamlinux shortcuts is clear. Desktop-entry actions could
  provide selected app commands from a context menu later.

## Things to avoid

- **Reject for the first switcher.** Thumbnail previews and a general
  recent-document menu introduce capture and history handling. A
  keyboard-operable title list covers the initial window-choice task.
- **Reject.** Copying position-based shortcuts wholesale could collide
  with workspace bindings and teach users slots that change with
  rearrangement. Keep current Tamlinux bindings for parity.

## Where to look

Microsoft's taskbar customization and keyboard navigation guides
describe the regions and actions. Use the release notes for behavior
that depends on a Windows update.
