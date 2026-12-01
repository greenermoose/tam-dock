## Goal

Do the next `tam-dock` work slice: port the display widget in 0.3.7, following the 0.3.1–0.3.6 pattern, while leaving seat-safe progressive bar icons and the pending desktop trials untouched.

## Success Criteria

- `tam-dock` 0.3.7 on `dev` adds a native display widget, panel, and actions, preserving widget ID, settings, and helper contracts, with brightness included only where a supported path already exists.
- The change follows the established widget pattern and `VERSION` reads 0.3.7 with no unrelated version or roadmap churn.
- `make test` passes with zero warnings, and the new widget has the same proof cover as audio/Bluetooth/network: unit tests plus headless seat proofs on both bar edges.
- The pending-trial backlog is unchanged and still reproducible through `./playpen/widgets`; progressive icons stay collapsed to clock plus Overflow until their own slice.

## Approach

Keep this slice to one milestone: 0.3.7 display. Do not bundle progressive bar icons or tray/power.

- Current state (`work/WHATNOW`, `ROADMAP.md`, `plans/P02-desktop-parity.md`): 0.3.6 on `dev` at `32ace19` is a clean tree; Overflow is a three-column icon grid with full-width Go; audio 0.3.5 is in the tree; progressive “keep more bar icons” was deliberately deferred after breaking seat proofs; next roadmap item is 0.3.7 display.
- Baseline gap: there is no stock `tamlinux.display` widget in `tamlinux/src/desktop/shell/bar/default-layout.json` or `BarLayout.qml`, so the first work unit is a bounded scope discovery against in-tree contracts only: `tam-pane msg monitors/gamma/dispatch`, the nightlight service (`tam-toggle-nightlight --status`), idle/stay-awake indicators, OSD brightness icon/model, and power-panel battery context. No new ecosystem dependency; brightness ships only through a contract found there, otherwise the panel reports unavailable as disabled.
- Implement like W25–W28: new `src/display-widget.{h,c}` with closed-environment polls/actions, parser/formatter helpers matching the stock behavior, bar glyph plus hover, scrollable panel opening inward from either edge, Overflow access, and offline fixture mode via `TAMLINUX_DISPLAY_OFFLINE` / `TAMLINUX_DISPLAY_FIXTURE` covering at least connected, no-output/unavailable, and brightness-unsupported states. Wire into `src/main.c` bar/overflow/panel routing and the `Makefile` as `build/test-display`; add `tests/display-widget.c`, fixtures, and a `playpen --widgets` entry; bump `VERSION` to 0.3.7.
- Respect the W29 lesson: keep the proven compact/Overflow-only rows; do not alter Overflow hit targets or center-anchor fallback in this slice.

## Steps

1. Claim paths inside `~/Code/tamlinux/tam-dock` with `tam-work begin` for `src/display-widget.*`, `src/main.c`, `Makefile`, `tests/display-widget.c`, fixtures, `playpen`, `VERSION`, `work/W30-*`; read the W29 handoff and the audio/Bluetooth work records for the wiring checklist.
2. Scope the display contract from in-tree sources only: outputs via `tam-pane msg`, gamma/nightlight state, and whatever brightness affordance already exists; record the chosen widget ID, settings keys, helper argv, and unavailable-state behavior in the new work record.
3. Add `src/display-widget.{h,c}`: state/parse/format helpers, closed-env polls and actions, bar glyph/hover/visibility rules, scrollable panel with hero plus output rows and brightness controls where supported, keyboard access, and Overflow entry.
4. Wire bar, panel, back-navigation, and Overflow in `src/main.c`; add the `build/test-display` target and its `test:` dependency; add unit tests plus fixtures and the playpen layout entry; set `VERSION` to 0.3.7.
5. Run focused checks, then the full suite; fix only regressions in touched paths. Write `work/W30-native-display` with DONE and HANDOFF (fixture names, playpen path, desktop-trial pending) and update `ROADMAP.md` plus `plans/P02-desktop-parity.md` status lines for 0.3.7 only.

## Validation Plan

- `make test` passes with zero warnings, including the new `build/test-display` unit binary.
- Headless seat proofs for Go/Overflow plus the display panel pass on both edges via the existing `tam-pane build/tests/test_input_headless` dock widget seat proof path used by W29.
- `./playpen/widgets` opens the sample display panel; swapping the display fixture previews connected, unavailable, and brightness-unsupported states; shrinking the window still yields the W29 icon-grid Overflow with stable hit targets.
- Narrow and mixed-scale outputs, output removal/return, popup dismissal, and focus return behave per P02 acceptance; Fred’s nested desktop trial for display stays pending and is recorded, not claimed.

## Risks / Open Questions

- Risk: display has no stock widget baseline, so scope could sprawl into output management or quick-controls territory. Containment: limit 0.3.7 to status display plus existing brightness/nightlight affordances; tray, power, per-app/output management, and Quick Controls stay in their planned versions.
- Risk: repeating the W29 seat-proof breakage. Containment: no progressive-icon changes in this slice; any width behavior change gets its own later slice with seat proofs.
- Assumption: brightness ships only where the discovered in-tree contract supports it; otherwise the control renders disabled. If no supported brightness path exists, the slice still lands display status plus the disabled control rather than adding a new dependency.
