# ChromeOS

## What it is

Google's Chromebook operating system. This review uses its published
user guides for the Shelf, Launcher and status area.

The edge Shelf holds pinned apps and can also hold website shortcuts.
Its Launcher button and the Search or Launcher key open a separate
browsing and search surface. The Shelf can auto-hide. Shift+Alt+L
focuses Shelf navigation, while Shift+Alt+S opens the status area.
The first eight Shelf slots also have numbered shortcuts.
[Shelf and pins](https://support.google.com/chromebook/answer/3113576?hl=en) · [Finding apps](https://support.google.com/chromebook/answer/6206362?hl=en) · [Keyboard shortcuts](https://support.google.com/chromebook/answer/183101?hl=en)

## Ideas worth taking

- **Adopt ([P01, 0.2.0](../plans/P01-native-dock.md)).** Keep the
  search surface reachable by keyboard and from the bar. The Shelf
  and Launcher show how a small set of favorites can coexist with
  whole-catalog discovery.
- **Adopt ([P03, 0.5.0](../plans/P03-grouped-app-switching.md)).** Keep
  pins where users put them and give temporary app groups their own
  space.
- **Consider.** Existing Quick Launch routes could offer shortcuts
  to specific web destinations or routines while the dock keeps its
  desktop-entry pin model.

## Things to avoid

- **Reject for the first switcher.** Mixing recent files, downloads
  and app windows in one strip would make the meaning of a slot
  ambiguous. Keep each route explicit.
- **Reject.** Transplanting numbered Shelf accelerators could compete
  with Tamlinux workspace shortcuts. Keep the current keybindings
  during parity.

## Where to look

The linked Shelf and keyboard guides document pin types, edge
visibility and independent keyboard access to the status area.
