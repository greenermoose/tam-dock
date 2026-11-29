# macOS

## What it is

Apple's proprietary desktop operating system. This review uses Apple's
macOS 27 documentation and interface guidance for the menu bar, Dock,
Control Center and window switching.

## How the surfaces work

- **Menu bar.** The top bar puts the Apple system menu and the active
  application's commands on the leading side. System status and controls
  live at the trailing end. Control Center gathers controls such as Wi-Fi,
  sound and display settings. Frequently used controls can be promoted
  to the bar. The date and time open Notification Center.
  The leading side changes with app focus while the trailing side stays a
  familiar place to check the system. [Desktop, menu bar and Dock](https://support.apple.com/guide/mac-help/desktop-menu-bar-and-dock-mchlws12345m2/mac) · [Control Center](https://support.apple.com/en-mide/guide/mac-help/mchl50f94f8f/27/mac/27)
- **Dock.** The separate surface defaults to the bottom and can move to
  either side. It combines favorites, running apps, optional recent apps,
  and places such as Downloads and Trash. Separators distinguish these
  roles. An optional dot marks an open app, and badges convey attention.
  Clicking an app brings its windows forward. A secondary click can
  show windows and app actions. Minimized windows can appear at the end
  or collapse into their app icon. [Desktop & Dock settings](https://support.apple.com/en-gb/guide/mac-help/mchlp1119/mac) · [Dock menus](https://developer.apple.com/design/human-interface-guidelines/dock-menus)
- **Keyboard and visibility.** Control–F2 focuses the menu bar,
  Control–F3 the Dock, and Control–F8 the status menus. Some keyboards
  need Fn as well. Command–Tab switches apps, while Command–backtick
  cycles windows in the active app. Menu-bar hiding can differ on the
  desktop and in full screen. Dock auto-hide has its own setting.
  With separate Spaces enabled, the Dock is available on all displays.
  [Keyboard shortcuts](https://support.apple.com/en-us/102650) · [Menu bar settings](https://support.apple.com/en-bw/guide/mac-help/mchlad96d366/mac) · [Desktop & Dock settings](https://support.apple.com/en-mt/guide/mac-help/mchlp1119/27/mac/27)

## Ideas worth taking

- **Adopt ([P01, 0.2.0](../plans/P01-native-dock.md)).** The separate
  keyboard paths make it clear where focus is going. Carry that clarity
  into the existing Tamlinux menu and overflow controls with named
  entries, visible focus and a predictable return from a popup.
- **Adopt ([P03, 0.5.0](../plans/P03-grouped-app-switching.md)).** Keep
  pinned slots stable and distinguish the slot from its current running
  state. Offer named window choices when an app has several windows.
- **Consider.** A compact control panel with common controls also
  accessible directly from the bar could reduce crowding after
  [P02 parity](../plans/P02-desktop-parity.md). Keep a distinct notification
  entry point. If hide/reveal is pursued, define desktop and fullscreen
  behavior separately and give reveal a keyboard path.

## Things to avoid

- **Reject.** Importing a global application menu would make the bar
  responsible for commands owned by every app. That is outside the
  native bar's role.
- **Reject.** Allowing lower-priority items to disappear as the menu bar
  crowds would make essential Tamlinux controls hard to find. Provide an
  explicit overflow. Leave magnification and recent-app suggestions out
  of the initial switcher. [Apple menu bar guidance](https://developer.apple.com/design/human-interface-guidelines/the-menu-bar)
- **Reject.** Interpreting the Dock's open-app indicator as a process
  signal in tam-dock would misstate what Wayland reports. Mark the
  presence of live windows.

## Where to look

Use Apple's linked user guides for the layout and settings, and its
interface guidance for menu-bar space and Dock context actions.
