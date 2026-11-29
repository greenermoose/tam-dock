# Ironbar

## What it is

An MIT-licensed Rust and GTK4 Wayland bar. The review covers its launcher
module in the 0.18.0 documentation. [Project](https://github.com/JakeStanger/ironbar) · [Launcher module](https://ironb.ar/v0.18.0/modules/launcher/)

## Ideas worth taking

- **Adopt ([P03, 0.5.0](../plans/P03-grouped-app-switching.md)).** Keep
  favorites in configured order as windows open and close. Use one slot
  to launch a stopped pin, focus a single live match, or open a titled
  chooser when several windows match. Pagination shows one way to keep
  a bounded strip usable when it fills.

## Things to avoid

- **Reject for 0.5.0.** Click-to-minimize depends on a minimize handler.
  Keep activation predictable until tam-pane provides that action.

## Where to look

The linked launcher documentation covers favorite order, grouped windows,
click actions, and paging.
