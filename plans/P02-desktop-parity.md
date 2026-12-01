# P02 Desktop parity

**Status:** In progress on dev at 0.4.3 (development rehearsed, Fred's desktop parity trial pending).

## Goal

Replace the bar, menu and panels on tam-pane after the parity trial.
Use [Tamlinux 0.7.8](https://github.com/greenermoose/tamlinux/tree/bb2b6c327646438240246d0a214b7bfe6c7463d3/src/desktop/shell)
as the behavior baseline.

## Versions

- **0.2.1** adds the native workspace and indicator controls. The dock
  reads active and occupied tag masks by output and switches tags on
  the clicked output. Active indicators stay visible, and hovering over
  the bar reveals the rest. The existing indicator settings and helper
  commands carry over.

- **0.2.2** ports the Tamlinux version widget with the existing settings
  and notes paths. Hover and bar-click popups leave keyboard focus in
  the application. Overflow opens the same notes in its keyboard menu.

- **0.2.3** ports the clock label, countdown and format settings. The
  native calendar reads the stock agenda cache. The timezone picker and
  all clock actions are available from Overflow. Both edges passed the
  seat checks against the 0.7.8 baseline. Fred passed the nested desktop
  trial with sample events and the timezone picker in Overflow.
  See [W18](../work/W18-native-clock).

- **0.2.4** raises the libtam floor to 0.20.7.

- **0.2.5** ports weather with current conditions, 48-hour and 10-day
  forecast lists, location editing, refresh and notifications. Both
  bar edges and Overflow use the native popup. The desktop trial is
  pending. See [W19](../work/W19-native-weather).

- **0.2.6** ports tides with the shared location settings and draws the
  24-hour curve with tam-atom 0.4.11's canvas. The pointer and the Left,
  Right and Home keys scrub it. Both bar edges and Overflow use the
  native panel. The seat checks passed on both edges, and Fred passed
  the nested preview. See [W20](../work/W20-native-tides) and
  [W21](../work/W21-bar-fixes).

- **0.2.7** fixes two things Fred saw in that preview. Weather showed a
  missing-glyph box because 0.2.5 used Unicode weather symbols that no
  tam-atom font has; it now uses the stock Nerd Font icons. The bar
  window's theme padding pushed the controls below center; the bar now
  has none, and end pieces keep the 10-pixel side inset.

- **0.2.8** completes the calendar panel: local event editing through
  the stock manage-event.py, Note and Journal for the selected day,
  meeting links, Markdown agenda copy, the week-start toggle, and the
  year and life bars with the stock settings keys. The month stays in
  place and only the day scrolls. The calendar opens centered under the
  clock. Fred passed the nested preview; tam-atom 0.4.12 fixed two
  faults it found. See [W22](../work/W22-calendar-panel).

- **0.3.0** restores the hourly weather curve using the tides canvas,
  moves calendar code into its own file, and adds the keyboard layout
  switcher and native tam-keys launcher. The physical board remains a
  tam-keys follow-up. See [W23](../work/W23-weather-calendar-keyboard).
- **0.3.1** ports `fred.agents` with usage JSON discovery, closed-env
  `tam-agent-usage-update` refreshes, multi-device snapshot sync,
  hover summary, right-click `tam-agent --pick`, middle-click cycling,
  native panel (hero, provider switch, balance/limits meters, daily
  bars, model breakdown, keyboard shortcuts), and Overflow access. Also
  fixes audited bugs across existing widgets and factors shared helpers
  into `dock-util`. See [W24](../work/W24-native-agents).
- **0.3.2** ports `fred.sysinfo` with a C-native sysfs/procfs probe (no
  Python helper), secure private cache, hover summary, power-profile
  controls, click-to-copy, btop launch, and Overflow access. See
  [W25](../work/W25-native-sysinfo).
- **0.3.3** ports `tamlinux.network` with closed-env `tam-network-*` /
  `tam-dns` helpers and `nmcli` Wi-Fi actions, bar glyph and hover,
  scrollable panel (hero, details, band, DNS, Wi-Fi list, QR canvas,
  speed test), Overflow access, and offline fixtures that cover the
  disconnected state. See [W26](../work/W26-native-network).
- **0.3.4** ports `tamlinux.bluetooth` with closed-env `bluetoothctl`
  adapter and device polls, `tam-bluetooth-power` /
  `tam-bluetooth-device` actions, discovery with pairable for
  `tam-bt-agent`, audio-sink handoff after connect, bar glyphs and
  hover, scrollable panel (hero, Connected / Paired / Available),
  Overflow access, and offline fixtures for no-adapter and powered-off.
  See [W27](../work/W27-native-bluetooth).
- **0.3.5** ports `tamlinux.audio` with closed-env `pactl` polls,
  `tam-audio-output-sink` / `tam-audio-sink-availability` and
  set-default helpers, bar glyphs and hover, scrollable panel (hero,
  OUTPUT / INPUT with clickable volume bars and device rows), Overflow
  access, and offline fixtures for muted, no-sink and headphones.
  Per-app streams, MPRIS and peak meters are deferred. See
  [W28](../work/W28-native-audio).
- **0.3.6** presents Overflow as a three-column icon grid with a
  full-width Go button, matching a launcher-style layout. Progressive
  “keep more bar icons when there is room” is deferred until a
  seat-safe path exists. See [W29](../work/W29-overflow-grid).
- **0.3.7** ports `tamlinux.display` with output rows from `tam-pane msg
  monitors`, color temperature from `tam-pane msg gamma`, night-light
  state and toggle through `tam-toggle-nightlight`, and brightness steps
  through `brightnessctl` where a backlight device exists. Offline
  fixtures cover no-outputs and brightness-unsupported states. Fred
  passed the desktop trial on 2026-12-01. See [W30](../work/W30-native-display).
- **0.3.8** ports `tamlinux.tray` with a native StatusNotifier host
  over GDBus (no new dependency): pinned icon slots plus a drawer
  chevron on a bar canvas, pin/hide persisted through the
  `settings.entries` tray entry, and context menus with submenu
  drill-down through `com.canonical.dbusmenu`. Passive items are
  skipped, shell-owned items stay hidden, and offline fixtures cover
  connected and no-items states. Desktop trial pending. See
  [W31](../work/W31-native-tray).
- - **0.3.9** ports `tamlinux.power` with closed-env `tam-battery-status`
  and `tam-powerprofiles-list` polls, bar glyph and percentage toggle,
  scrollable panel (hero, stats, power-profile picker), Overflow access,
  and offline fixtures for battery-present and no-battery. Desktop trial
  pending. See [W32](../work/W32-native-power).
- The rest of **0.3.x** covers the parity trial. Preserve widget
  IDs, settings and helper contracts. Keep per-output workspace
  state, tray pins and menus, and panels opening inward from either
  edge. The dev-side rehearsal passed on 2026-12-01 (fixtures,
  both-edge seat proofs, nested demo startup); Fred's desktop trial
  is pending. See [W33](../work/W33-parity-rehearsal).
- **0.3.11** adds seat-safe progressive bar icons without touching any
  widget, panel, or menu contract. Two intermediate rows keep the
  anchor plus the last five or two trailing controls in layout order
  behind a flush-right Overflow button, chosen by measure-then-select
  so the shown row always fits and the bar-end seat click always
  lands; the Overflow grid lists only displaced controls. The keep
  rule is suffix-ordered because the sibling seat proofs require a
  leading widget (weather, tides) to stay reachable from Overflow on
  a narrow bar. Covered by a pure `prog_keep` unit, a headless
  three-width ladder proof (`tests/prog-rows.sh` over 3000/600/200
  px), and a re-run of every 0.3.10 dev gate, all green. Fred's
  desktop trial now covers 0.3.11. See [W34](../work/W34-progressive-icons).
- **0.4.0** pins tam-atom, tam-dock and native Ta tam-keys (0.2.8 with
  `ATOM_PREFIX` support) in the Tamlinux source assembly. Adds
  `surface_owner.py`, `dock_start.py`, and `tamlinux-dock.service` under
  the existing UWSM `graphical-session.target` contract, selecting the
  surface owner from `TAMLINUX_SURFACE_OWNER` or
  `~/.config/tamlinux/shell/owner` (default `quickshell`). Under
  `quickshell`, `tamlinux-dock.service` exits cleanly with status 0 and
  `Restart=on-failure` keeps it idle; under `tam-dock`, it seeds the
  shared `layout.json` and `settings.json` defaults and execs
  `tam-dock --menu-control`. See [W35](../work/W35-session-integration).
- **0.4.1** implements `tamlinux.disk-speedtest` natively in `tam-dock`
  (streaming `tam-disk-speedtest` read/write gauges, re-run, and
  `SIGTERM` cleanup), extends `tam-dock`'s control socket and CLI
  (`tam-dock menu` + `tam-dock shell`) for all menu, bar, and panel IPC
  calls, suppresses the Quickshell bar (`TAMLINUX_BAR=0`), `menu`, and
  `panels` services completely when `tam-dock` is the selected owner
  while keeping all other Quickshell session services active, and routes
  `tam-menu` and `tam-shell` (`menu`, `tamlinux.panels`, and dock-owned
  `tamlinux-shell` methods) to the selected owner. Keeps Quickshell
  selectable on `tam-pane` for rollback using the same layout and
  settings. See [W36](../work/W36-owner-routing).
- **0.4.2** fixes three session-lifecycle defects found during audit
  (self-pipe `SIGTERM`/`SIGINT` teardown unlinking the control socket
  and exiting `0`, `uwsm-app` graphical scope for `tam-keys`, and
  `tam-restart-shell` restarting both units when either is active for
  live owner switching), adds `tests/session-rehearsal.sh`, and
  completes the isolated pinned source-install rehearsal (`make source`,
  `make preflight`, `make install SOURCE_ROOT=...`, `verify.py`, and
  installed-tree `session-rehearsal.sh`). See
  [W37](../work/W37-source-install-rehearsal).
- **0.4.3** adds `tests/rollback-rehearsal.sh` (wired into `make test`)
  rehearsing a full `tam-dock` → `quickshell` → `tam-dock` round-trip on
  headless `tam-pane` with the exact same `layout.json`, `settings.json`,
  and `bar-off` state, repeating bar, menu, and panel IPC checks under
  both owners, and pins `tam-dock 0.4.3` in `tamlinux/components.lock`.
  Fred's desktop parity trial remains the gate before replacement and
  before starting PH03 (`0.5.0`). See
  [W38](../work/W38-rollback-rehearsal).

## Acceptance

- Before native replacement, restore the weather temperature curve with
  the canvas the tide curve uses (0.2.6), and verify that a forecast or
  tide panel can stay open on one output while another output has
  keyboard focus.

- Check the 0.3.x widget and panel actions against the 0.7.8 stock
  layout and a user override. Exercise disconnected devices, tray
  actions, workspace changes across outputs, and existing bar, menu
  and panel commands. Record the development trial.
- For 0.4.0, rehearse the pinned source install and check a single bar
  reservation and one command owner. Verify login and logout, native
  service readiness and restart, app launch scope, existing desktop
  commands, and unrelated session services. Switch back to Quickshell
  on tam-pane and repeat the bar, menu, and panel checks. Fred's
  desktop parity trial gates replacement.

## Dependencies and risks

Requires P01, pinned builds of tam-atom and tam-dock, and native tam-keys.
Keep session ownership on its current contract. A dock milestone is
independent of the Tamlinux release sequence.
