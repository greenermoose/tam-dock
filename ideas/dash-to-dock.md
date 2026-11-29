# Dash to Dock

## What it is

A JavaScript GNOME Shell extension, licensed GPL-2.0-or-later. This
review covers the v110 schema and release. [Project and license](https://github.com/ubuntu/dash-to-dock#license) · [v110 release](https://github.com/ubuntu/dash-to-dock/releases/tag/extensions.gnome.org-v110)

## Ideas worth taking

- **Adopt ([P03, 0.5.0](../plans/P03-grouped-app-switching.md)).** Keep
  favorite slots stable when the running set changes. The v110 notes
  describe a fix for pins jumping in panel mode.
- **Consider.** If a later dock gains auto-hide, provide keyboard
  reveal alongside pointer dwell. Four edges and connector-based
  output selection are further options. [v110 settings](https://raw.githubusercontent.com/ubuntu/dash-to-dock/2dfae3474d6984b566ef0c3dab1524a675bbba48/schemas/org.gnome.shell.extensions.dash-to-dock.gschema.xml)

## Things to avoid

- **Reject.** GNOME-specific pressure barriers depend on the shell's
  geometry and input model. Use compositor-supported edge behavior if
  a native reveal design is pursued.

## Where to look

Use the linked schema for visibility, reveal and edge settings and the
release notes for layout regression examples.
