# GNOME Shell

## What it is

The shell for the GNOME desktop. This review covers the stock top bar,
Activities overview and dash in GNOME's user help and GNOME 40 and 45
release notes. [GNOME Shell](https://gitlab.gnome.org/GNOME/gnome-shell) · [GNOME 40](https://release.gnome.org/40/) · [GNOME 45](https://release.gnome.org/45/)

The persistent top bar provides Activities, calendar and notifications,
and system controls. Super or the Activities control opens the overview,
where a user can type to search, browse apps, choose windows, or change
workspaces. The dash combines stable favorites with unpinned running
apps, which GNOME 40 added a separator to distinguish. Alt+F2 opens a
separate command prompt. [Desktop tour](https://help.gnome.org/gnome-help/shell-introduction.html) · [Opening applications](https://help.gnome.org/gnome-help/shell-apps-open.html) · [GNOME keyboard shortcuts](https://help.gnome.org/gnome-help/shell-keyboard-shortcuts.html)

## Ideas worth taking

- **Adopt ([P01, 0.2.0](../plans/P01-native-dock.md)).** Provide a visible
  path into the menu and an established keyboard shortcut. Keep
  browsing available alongside type-to-search, so discovery works
  without already knowing an app or command name.
- **Adopt ([P03, 0.5.0](../plans/P03-grouped-app-switching.md)).** Keep
  favorites stable and distinguish them from windows that happen to
  be open, even when they share an app-switching area.

## Things to avoid

- **Reject for dock parity.** Compositing a live window overview and
  dragging windows between workspaces would expand the dock into
  workspace management. Leave those interactions to a future
  compositor-led design.

## Where to look

Use GNOME's linked desktop tour for navigation and the GNOME 40
release notes for the overview and dash design.
