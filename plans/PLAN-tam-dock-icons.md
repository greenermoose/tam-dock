# tam-dock indicator icons (plan)

## Goal

Make `tam-dock` (built from `tam-twig`) render the `tamlinux.indicators` group as icons, matching the Quickshell dock, instead of the current text buttons (`Record`, `Reminder`, `Night Light`, `DND`, `Stay Awake`).

## Success Criteria

- The five indicator bar buttons show one glyph each, using the same codepoints as the Quickshell `BarIndicator` QML: ScreenRecording 󰻂, Reminder 󰢌, NightLight 󰔎, Dnd 󰂛, StayAwake 󰅶.
- Hovering each icon shows a tooltip (mirroring the QML tooltip strings); active/inactive state styling (`accent`/`flat`) and click/probe behavior are unchanged.
- `make test` in `tam-twig` stays green; visual check on top and bottom bars, wide and narrow widths, confirms icons fit and Overflow still works.

## Approach

The root cause is in `tam-twig/src/bar-widgets.c`: the `indicators[]` table stores only a text `label`, and `bar_widgets_add()` passes `indicator->label` to `atom_button_add()`. The fix follows the existing dock pattern for icon buttons (`tam-twig/src/main.c:1330` uses a UTF-8-escaped Nerd Font literal like `"\xf3\xb0\x8c\x8c"` plus `atom_tooltip_set()`; `atom_tooltip_set` is declared in `tam-atom/include/atom/ui.h:375`).

Key decisions:

- **Glyph source**: reuse the QML `activeText`/`inactiveText` codepoints verbatim (each indicator uses the same glyph for both states in the archived QML under `tamlinux/scratch/.../shell/bar/indicators/*.qml`). Encode them as `\x`-escaped UTF-8 literals in C, with a `/* 󰻂 */`-style comment as `main.c` does, so the file stays ASCII-clean.
- **Labels become tooltips, not button text**: keep the current English strings (`Record`, `Night Light`, etc.) as tooltip/accessible text, using the QML tooltip wording (`Stop recording`/`Screen Recording`, reminder tooltip, `Day Light`/`Night Light`, `Allow Notifications`/`Silence Notifications`, `Allow Idle Lock`/`Stay Awake`).
- **No contract change**: probe commands, click actions, `order[]`/`settings` handling, and `bar_widgets_supported()` (`fred.workspaces`, `tamlinux.indicators`) stay as-is; only presentation plus tooltip updates.

## Steps

1. In `tam-twig/src/bar-widgets.c`, extend `struct indicator` with `icon` (and tooltip strings); fill the five rows with the QML codepoints above.
2. In `bar_widgets_add()` (`bar-widgets.c:473`), pass the icon glyph to `atom_button_add()` instead of `indicator->label`, and set the initial tooltip with `atom_tooltip_set()`.
3. In `update_view()` (`bar-widgets.c:325-367`), refresh each indicator button's tooltip on state change (active/inactive), including the dynamic cases: reminder count tooltip and recording stop-vs-menu. Keep the existing `accent`/`flat` styling and `atom_disabled_set()` logic.
4. Check the Overflow path: `overflow_glyph_for()` in `tam-twig/src/main.c:1385` currently maps `tamlinux.indicators` to a generic 󰂕; leave the group tile as-is unless a per-indicator Overflow row needs the same new glyphs.

## Validation Plan

- `make -C tam-twig test` (unit binaries plus `tests/prog-rows.sh`, `tests/smoke.sh`, `tests/control-routing.sh`, session/rollback rehearsals).
- Headless/widget preview: `tam-twig/playpen/widgets` top and bottom, shrink through full/prog/compact/Overflow-only; confirm five icons render, active-state accent still applies, and hover tooltips appear.
- Narrow-width check: icons must stay hittable and displaced indicators must remain reachable via Overflow keyboard (Tab/Enter), per the W34 suffix-order rule.

## Risks / Open Questions

- **Font coverage**: assumes the dock font stack already renders these Nerd Font codepoints (it renders similar glyphs elsewhere, e.g. `main.c` overflow glyphs and `weather_label()`), but a missing-glyph box on the bar font would need a font-config follow-up, not a code change.
- **Dynamic tooltip lifetime**: reminder tooltip text comes from probe output; store it in a static/small buffer with the same lifetime discipline as other widget tooltips (e.g. `audio-widget.c:59`) rather than pointing at freed probe output.
- No open product questions: icon set is fixed by the Quickshell QML reference.

Note: Plan 67 paths referencing `/home/fred/Code/tamlinux/tam-dock/` are stale; the live `tam-dock` binary is built from `/home/fred/Code/tamlinux/tam-twig/` (`VERSION` 0.4.6, `Makefile` target `build/tam-dock`).
