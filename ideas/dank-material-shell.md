# DankMaterialShell

## What it is

A full Wayland shell with a Quickshell QML frontend and Go services,
licensed MIT. This review focuses on the v1.5.3 dock and the earlier
v1.4.0 overflow changes. The upstream repository now resolves under
duxlabs-dev. [Project and license](https://github.com/duxlabs-dev/dux-shell) · [v1.5.3 release](https://github.com/duxlabs-dev/dux-shell/releases/tag/v1.5.3)

## Ideas worth taking

- **Adopt ([P03, 0.5.0](../plans/P03-grouped-app-switching.md)).** Give a
  bounded app strip an overflow path. Upstream added overflow to both
  the standalone and embedded Apps Dock. [v1.4.0 release](https://github.com/duxlabs-dev/dux-shell/releases/tag/v1.4.0)
- **Consider.** When evaluating edge reveal, keep the input region
  bounded and hold the dock visible while a context menu is open.
  Verify those behaviors per output. [v1.5.3 dock](https://github.com/duxlabs-dev/dux-shell/blob/v1.5.3/quickshell/Modules/Dock/Dock.qml) · [v1.5.3 release](https://github.com/duxlabs-dev/dux-shell/releases/tag/v1.5.3)

## Things to avoid

- **Reject for the first reveal experiment.** Intelligent hide requires
  current compositor geometry. Upstream documented stale overlap after
  a geometry-only move. Start any future experiment with simple reveal.
  [Upstream geometry report](https://github.com/duxlabs-dev/dux-shell/issues/3168)

## Where to look

The linked dock and releases cover edge visibility, popup hold, hit
regions and overflow.
