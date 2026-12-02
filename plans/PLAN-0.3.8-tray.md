## Goal

Port the `tamlinux.tray` widget to tam-dock in 0.3.8, following the 0.3.1–0.3.7 slice pattern: one milestone, `VERSION` reads 0.3.8, no progressive-icon or power/tray-menu-scope changes bundled in.

## Success Criteria

- tam-dock 0.3.8 on `dev` shows live tray icons in the bar with stable pin slots, a hover drawer for unpinned items, a manage view (pin/hide persisted through the stock settings keys), and working item context menus including submenu drill-down, matching the Tamlinux 0.7.8 baseline in `tamlinux/src/desktop/shell/bar/widgets/Tray.qml` and `TrayModel.js`.
- Passive items are skipped, shell-owned items (localsend-style exclusions in `TrayModel.js:ownedByShell`) stay hidden, and the widget keeps the stock `tamlinux.tray` ID, `pinned`/`hidden` settings contract, and Overflow access.
- `make test` passes with zero new warnings; the new widget has the same proof cover as display/audio/Bluetooth: unit tests plus headless seat proofs on both bar edges.
- The pending-trial backlog is unchanged and still reproducible through `./playpen/widgets`; progressive icons stay collapsed to clock plus Overflow.

## Approach

Keep this slice to one milestone: 0.3.8 tray. Do not bundle progressive bar icons, power, or Quick Controls. Follow the W24–W30 pattern: new `src/tray-widget.{h,c}` with closed-environment polls/actions, parser/formatter helpers matching the stock behavior, bar glyph plus hover, scrollable panel opening inward from either edge, Overflow access, and offline fixture mode covering at least connected, no-items, and all-hidden states. Wire into `src/main.c` bar/Overflow/panel routing and the `Makefile` as `build/test-tray`; add `tests/tray-widget.c`, fixtures, and a `playpen --widgets` entry; bump `VERSION` to 0.3.8. The one way tray differs from every prior slice: no prior widget needed D-Bus or raster icons, so the first work unit is a bounded scope discovery against in-tree contracts only — what StatusNotifier host path already exists (or can be owned without a new ecosystem dependency) and what raster-icon affordance tam-atom already has — before writing the widget. If no supported icon path exists in-tree, the slice still lands status plus the manage view with disabled icon slots rather than adding a new dependency, same containment rule as brightness in 0.3.7.

## Steps

1. Claim paths inside `~/Code/tamlinux/tam-dock` with `tam-work begin` for `src/tray-widget.*`, `src/main.c`, `Makefile`, `tests/tray-widget.c`, fixtures, `playpen`, `VERSION`, `work/W31-*`; read the W30 handoff and the audio/Bluetooth/display work records for the wiring checklist.
2. Scope the tray contract from in-tree sources only: `Tray.qml` plus `TrayModel.js` (pinned/drawer/hidden buckets, `ownedByShell`, submenu stack with the 250 ms settle, scroll-reset rules), `default-layout.json` (settings keys, stock position), and whatever StatusNotifier-host plus raster-icon affordance already exists in tam-atom/tam-pane; record the chosen widget ID, settings keys, poll/activate/menu argv, and unavailable-state behavior in the new work record.
3. Add `src/tray-widget.{h,c}`: state/parse/format helpers, closed-env polls and actions, bar presence/hover rules, scrollable panel with pinned row plus hover drawer and manage (pin/hide) view, context menus with submenu drill-down, and Overflow entry.
4. Wire bar, panel, back-navigation, and Overflow in `src/main.c`; add the `build/test-tray` target and its `test:` dependency; add unit tests plus fixtures and the playpen layout entry; set `VERSION` to 0.3.8.
5. Run focused checks, then the full suite; fix only regressions in touched paths. Write `work/W31-native-tray` with DONE and HANDOFF (fixture names, playpen path, desktop-trial pending) and update `ROADMAP.md` plus `plans/P02-desktop-parity.md` status lines for 0.3.8 only.

## Validation Plan

- `make test` passes with zero warnings, including the new `build/test-tray` unit binary.
- Headless seat proofs for Go/Overflow plus the tray panel pass on both edges via the existing `tam-pane build/tests/test_input_headless` dock widget seat-proof path used by W29.
- `./playpen/widgets` opens the sample tray panel; swapping the tray fixture previews connected, no-items, and all-hidden states; shrinking the window still yields the W29 icon-grid Overflow with stable hit targets.
- Narrow and mixed-scale outputs, item add/removal while open, popup dismissal, and focus return behave per P02 acceptance; Fred's nested desktop trial for tray stays pending and is recorded, not claimed.

## Risks / Open Questions

- Risk: tray is the first widget needing a live D-Bus host (StatusNotifier registration, icon pixmaps, D-BusMenu) plus raster icon rendering, and neither exists in tam-dock or tam-atom today — every prior slice was closed-env polls with text glyphs. Containment: discover in-tree support first and bound 0.3.8 to what it provides; if the host or icon path needs tam-atom work, that becomes its own sequenced slice and 0.3.8 lands presence plus manage view with icon slots disabled rather than sprawling across repos. None.
- Risk: repeating the W29 seat-proof breakage. Containment: no progressive-icon changes in this slice; any width behavior change gets its own later slice with seat proofs.
- Assumption: brightness-style containment holds — tray ships through contracts found in-tree, otherwise the unsupported part renders disabled instead of adding a dependency.
