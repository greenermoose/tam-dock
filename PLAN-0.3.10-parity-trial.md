# tam-dock 0.3.10 parity-trial rehearsal

## Goal

Run the next tam-dock slice: the agent-executable half of 0.3.10 — a
development rehearsal of the native widget and panel parity trial on dev
at 0.3.9, with Fred's desktop trial left pending as the gate.

## Success Criteria

- All ported widgets and panels (clock, weather, tides, keyboard,
  agents, sysinfo, network, Bluetooth, audio, display, tray, power,
  Overflow grid) pass their unit checks and the combined
  `playpen/widgets` demo against fixtures with no new warnings.
- Narrow-width, Overflow-grid, both-edges, and stock-vs-override layout
  behavior is exercised and recorded, including disconnected-device and
  no-battery states.
- A short dev-trial record exists in `work/` per `work/README-work`,
  and `ROADMAP.md` / `plans/P02-desktop-parity.md` show 0.3.10 as
  development-rehearsed with Fred's desktop trial still pending.
- `VERSION` stays at 0.3.9: no code change ships in this slice unless
  the rehearsal finds a bug, in which case the fix gets its own patch
  bump per the roadmap's versioning rule.

## Approach

Do not port anything new. 0.3.9 already ported power
(`src/power-widget.c`, closed-env `tam-battery-status` /
`tam-powerprofiles-list` polls, `TAMLINUX_POWER_OFFLINE` fixtures) and
all 0.2.x–0.3.8 widgets are dev-done with desktop trials pending
(`work/W32-native-power`, `work/WHATNOW`, `ROADMAP.md`). The smallest
viable slice is therefore a read-only-first rehearsal: re-run the
repo's own gates, drive every panel through the combined demo, and
write down what only Fred's hardware session can still prove. Keep the
seat-unsafe progressive bar icons deferred (seat proofs already
rejected the paths tried so far) and keep the tam-keys physical board
as a separate repo's follow-up.

## Steps

1. Re-establish the baseline: `git status --short --branch`, confirm
   dev at 0.3.9 with a clean tree, and re-read the 0.3.10 acceptance
   lines in `plans/P02-desktop-parity.md`.
2. Run the repo gates outside the sandbox (the sandbox blocks Wayland
   sockets, per `work/W32-native-power`): `make test`, then the
   headless Go/Overflow seat proofs on both edges.
3. Drive `playpen/widgets` through every panel with sample data:
   weather curve and forecast, keyboard controls, agents, version,
   sysinfo, network (connected plus disconnected fixture), Bluetooth
   (no-adapter and powered-off fixtures), audio (muted, no-sink,
   headphones), display, tray (connected and no-items fixtures), power
   (battery-present then `power-no-battery.json`), and the
   three-column Overflow grid with full-width Go. Shrink the playpen
   window to force Overflow.
4. Check layout parity: stock Tamlinux 0.7.8 layout versus a user
   override, per-output workspaces, inward-opening panels from top and
   bottom edges, and existing `tam-menu` / `tam-shell` bar, menu, and
   panel calls.
5. Write the dev-trial record in `work/` following `work/README-work`
   (next W-number, continuing W32), update `ROADMAP.md` and `P02` to
   mark 0.3.10 development-rehearsed with the desktop trial pending,
   and list every state only Fred can prove (live battery presence,
   profile set, percentage persistence, live tray items).

## Validation Plan

- `make test` outside the sandbox: expect all unit binaries green,
  zero new warnings (one pre-existing `tides-widget -Wswitch` warning
  is known).
- Headless Go/Overflow seat proofs on both edges: expect pass, run
  outside the sandbox.
- `playpen/widgets` walkthrough with fixtures: expect every panel
  opens inward, keyboard reaches every Overflow row and action,
  disconnected and no-battery states render their defined empty
  states, and no helper escapes its closed environment.
- Manual check that cannot be automated here: Fred's desktop trial on
  a battery machine with `powerprofilesctl` and live StatusNotifier
  items — recorded as pending, not claimed.

## Risks / Open Questions

- Risk: the rehearsal finds a real widget bug. Mitigation: fix it as a
  separate patch-bumped slice per the versioning rule; do not fold new
  behavior into the trial record.
- Risk: tray and power live states cannot be proven headless on this
  host (no battery, no live StatusNotifier items). Mitigation: fixture
  states stand in for the dev rehearsal; Fred's trial remains the
  gate.
- Open questions: none. Scope is deliberately 0.3.10 rehearsal only;
  progressive bar icons and the tam-keys board stay out.
