# KDE Plasma

## What it is

A full desktop environment. The review covers the Plasma 6 panel and its
Qt Quick Task Manager applet with a C++ model. The inspected task delegate
is GPL-2.0-or-later. [Panel handbook](https://docs.kde.org/stable_kf6/en/plasma-desktop/plasma-desktop/panel.html) · [Task delegate](https://github.com/KDE/plasma-desktop/blob/master/applets/taskmanager/qml/Task.qml)

## Ideas worth taking

- **Adopt ([P01, 0.2.0](../plans/P01-native-dock.md)).** Give keyboard
  users named controls and visible focus when opening the menu or
  overflow. KDE's task delegate exposes a name and state description.
- **Adopt ([P03, 0.5.0](../plans/P03-grouped-app-switching.md)).** Use
  named window choices for groups, and pair color with shape or text
  to indicate running and focused state. [Task Manager options](https://github.com/KDE/plasma-desktop/blob/master/applets/taskmanager/main.xml)

## Things to avoid

- **Reject for 0.5.0.** Per-workspace filters and thumbnail selectors
  require workspace membership and capture capabilities beyond the
  initial window activator.

## Where to look

See the linked Task Manager options for grouping and click behavior and
the task delegate for focus and naming.
