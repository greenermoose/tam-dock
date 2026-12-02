# tam-dock roadmap

tam-dock is the native Wayland bar, menu, and dock for Tamlinux.

- **Current version:** 0.4.3 on dev. Adds `tests/rollback-rehearsal.sh` proving a full `tam-dock` → `quickshell` → `tam-dock` round-trip on headless `tam-pane` with the same `layout.json`, `settings.json`, and `bar-off` state, repeating bar, menu, and panel IPC checks under both owners; pins `tam-dock 0.4.3` in `tamlinux/components.lock`.
- **Next** — Fred's desktop parity trial (gates native replacement and starting PH03 `0.5.0` grouped app switching). [P02](plans/P02-desktop-parity.md)
- **Versioning** — Bump the patch version with each code change in a development series. Each minor series starts at patch 0. Planned patch numbers show the intended order and may move as work lands. The phase plans describe the scope and acceptance checks for each series. Tamlinux releases have their own version sequence.

## Phase summary

| Phase | Versions | Goal | Plan | Status |
| --- | --- | --- | --- | --- |
| PH01 | 0.1.x–0.2.0 | Native layout and menu parity | [P01](plans/P01-native-dock.md) | Complete |
| PH02 | 0.2.1–0.4.x | Widget and panel parity and session integration | [P02](plans/P02-desktop-parity.md) | In progress |
| PH03 | 0.5.x | Optional grouped app switching | [P03](plans/P03-grouped-app-switching.md) | Planned |
| PH04 | 0.6.x | Go search, actions, and window switching | [P04](plans/P04-go-search.md) | Planned |
| PH05 | 0.7.x | Quick controls for network, audio, and display | [P05](plans/P05-quick-controls.md) | Planned |
| PH06 | 0.8.x | Optional edge reveal and desktop polish | [P06](plans/P06-reveal-and-polish.md) | Planned |

## Decided

- On 2026-11-28, Fred chose parity first. Grouped app switching follows the replacement trial. [Dock research synthesis](ideas/synthesis.md)
- On 2026-11-28, Fred chose an optional app strip in the existing bar and separate milestones for Go, quick controls, and reveal.

## Phases and milestones

### Phase PH01 — Native dock and menu — [P01](plans/P01-native-dock.md)

#### 0.1.x — Native bar foundation

| Version | Milestone | Status |
| --- | --- | --- |
| **0.1.0** | Top and bottom layer surfaces, clock, desktop-entry pins, and prototype Go. Fred passed the desktop trial on both edges after the fractional-scale pointer fix in tam-pane 0.4.7. [Trial record](work/W7-bottom-edge-input) | Done (2026-11-29) |
| **0.1.1** | Reload the three layout groups, edge, visibility, output selection, and work-area reservation. Keep the last valid layout after an invalid edit. Center the clock or configured anchor when the groups fit. [Development record](work/W8-live-layout) | Done (2026-11-29) |
| **0.1.2** | Go uses a grabbing layer popup on the initiating output. Seat-driven checks cover inward placement, pointer and keyboard input, outside dismissal, and focus return. [Development record](work/W10-anchored-go) | Done (2026-11-29) |
| **0.1.3** | When the groups no longer fit, keep the center anchor and a named overflow control. List displaced controls in layout order with a named Go entry. Restore the full row as width returns. | Done (2026-11-29) |
| **0.1.4** | Go, Start, Quick Launch, and Apps share the native menu. An isolated preview exercises the existing tam-pane gestures. [Development record](work/W12-menu-routes) | Done (2026-11-29) |
| **0.1.5** | Catalogs reload live. Native routes resolve aliases, evaluate guards and checked state, and populate Font and Text Size. [Development record](work/W13-menu-catalog) | Done (2026-11-29) |
| **0.1.6** | Native select and input preserve the existing result files and cancellation. Fred passed the nested preview on 2026-11-29. [Development record](work/W14-menu-prompts) | Done (2026-11-29) |

Exercise both edges, asymmetric groups, narrow and mixed-scale outputs, and output removal and return. Change the edge or hide the bar with a popup open and verify it closes before its anchor disappears. Verify the configured work area and that widget clicks still invoke their own actions.

### Phase PH02 — Desktop parity — [P02](plans/P02-desktop-parity.md)

#### 0.2.x — Menu parity and first native widgets

| Version | Milestone | Status |
| --- | --- | --- |
| **0.2.0** | Close PH01 with native menu parity. Verified narrow layouts, Go, Start, Quick Launch, Apps, existing shortcuts, catalog and extension behavior against Tamlinux 0.7.8, prompt results and cancellation, and focus return. Automated checks passed on both edges, and Fred verified right-click and outside dismissal in the nested desktop. [Trial record](work/W15-menu-parity-trial) | Done (2026-11-29) |
| **0.2.1** | Add per-output native workspaces and hover-revealed indicators with existing settings and helper actions. [Work record](work/W16-native-widgets) | Done (2026-11-29) |
| **0.2.2** | Port `fred.tamversion` with milestone labels, identity hover, version notes, and keyboard access in Overflow. [Work record](work/W17-version-widget) | Headless checks passed, desktop trial pending |
| **0.2.3** | Port the clock label, countdown, format cycling, timezone picker, and read-only calendar with keyboard access in Overflow. [Trial record](work/W18-native-clock) | Done (2026-11-29) |
| **0.2.4** | Build against libtam 0.20.7. | Done (2026-11-30) |
| **0.2.5** | Port weather, with current conditions, hourly and daily forecasts, location controls, and keyboard access in Overflow. [Work record](work/W19-native-weather) | Desktop trial pending |
| **0.2.6** | Port tides with the 24-hour curve, pointer and keyboard scrubbing, range bar, four tides, location and units, with keyboard access in Overflow. Preserve its widget ID, settings, and location file. Needs tam-atom 0.4.11. [Work record](work/W20-native-tides) | Done (2026-11-30). Fred passed the nested preview. [Trial record](work/W21-bar-fixes) |
| **0.2.7** | Use the stock weather bar icons and center the bar controls vertically, from Fred's tides trial. [Work record](work/W21-bar-fixes) | Done (2026-11-30) |
| **0.2.8** | Complete the calendar panel with local event editing, journal actions, meeting links, agenda copy, and life-progress controls. Needs tam-atom 0.4.12. [Work record](work/W22-calendar-panel) | Done (2026-11-30). Fred passed the nested preview. |

#### 0.3.x — Remaining widgets and panels

Preserve the Tamlinux 0.7.8 widget IDs, settings, and helper contracts. Panels open inward from either bar edge.

| Version | Milestone | Status |
| --- | --- | --- |
| **0.3.0** | Restore the weather curve, split the calendar source, and port the keyboard layout switcher and native tam-keys launcher. [Work record](work/W23-weather-calendar-keyboard) | Development, desktop trial pending |
| **0.3.1** | Port the agents widget and its actions, fix audited bugs, and factor shared dock utilities. [Work record](work/W24-native-agents) | Development, desktop trial pending |
| **0.3.2** | Port system info with a C-native probe (no Python) and its existing actions. [Work record](work/W25-native-sysinfo) | Development, desktop trial pending |
| **0.3.3** | Port the network widget, panel, and actions. Verify the disconnected state. [Work record](work/W26-native-network) | Development, desktop trial pending |
| **0.3.4** | Port the Bluetooth widget, panel, and actions. Verify unavailable and disconnected devices. [Work record](work/W27-native-bluetooth) | Development, desktop trial pending |
| **0.3.5** | Port the audio widget, panel, and actions for volume, mute, and device selection. [Work record](work/W28-native-audio) | Development, desktop trial pending |
| **0.3.6** | Overflow as a Google-style icon grid with full-width Go. Progressive bar icons deferred until a seat-safe path exists; landed in 0.3.11. [Work record](work/W29-overflow-grid) | Development, desktop trial pending |
| **0.3.7** | Port the display widget, panel, and actions, including brightness where supported. [Work record](work/W30-native-display) | Done (2026-12-01). Fred passed the desktop trial. |
| **0.3.8** | Port the tray, keeping stable pins and icon slots, the drawer, and context menus. [Work record](work/W31-native-tray) | Development, desktop trial pending |
| **0.3.9** | Port the power widget, panel, and actions. [Work record](work/W32-native-power) | Development, desktop trial pending |
| **0.3.10** | Run the native widget and panel parity trial. Check stock and overridden layouts, workspaces across outputs, live helpers, disconnected devices, tray actions, and existing bar, menu, and panel calls. | Development rehearsed (W33), desktop trial pending |
| **0.3.11** | Seat-safe progressive bar icons: two intermediate rows keep the anchor plus the last five or two trailing controls with a flush-right Overflow; the Overflow grid lists only displaced controls. Pure keep-rule unit plus a headless width-ladder proof. | Development, desktop trial pending |

#### 0.4.x — Session integration and cutover

| Version | Milestone | Status |
| --- | --- | --- |
| **0.4.0** | Pin tam-atom, tam-dock, and native tam-keys in the Tamlinux source assembly. Start the selected surface owner through the existing UWSM user session. [Work record](work/W35-session-integration) | Development, desktop trial pending |
| **0.4.1** | Port `tamlinux.disk-speedtest` natively, extend `tam-dock` control socket/CLI (`menu` + `shell`), route `tam-menu` and `tam-shell` bar/menu/panel calls to the selected owner, and suppress Quickshell bar, `menu`, and `panels` under native ownership. [Work record](work/W36-owner-routing) | Development, desktop trial pending |
| **0.4.2** | Rehearse the pinned source install. Check login, logout, readiness, restart, graphical app launch scope, one owner per command, and a single reservation where requested. [Work record](work/W37-source-install-rehearsal) | Development rehearsed, desktop trial pending |
| **0.4.3** | Rehearse rollback to Quickshell on tam-pane with the same settings and repeat the desktop checks. Record Fred's parity trial before replacement and before starting the app strip. [Work record](work/W38-rollback-rehearsal) | Development rehearsed, desktop trial pending |
| **0.4.4** | Native D-Bus tray, BlueZ, NetworkManager and power-profile backends through libtam | Development |

### Phase PH03 — Grouped app switching (0.5.x) — [P03](plans/P03-grouped-app-switching.md)

| Version | Milestone | Status |
| --- | --- | --- |
| **0.5.0** | Bind the foreign-toplevel management protocol, apply complete state batches, invalidate closed handles, and expose exact-window activation. Add the opt-in running-apps entry and hide it when the protocol is absent. | Planned |
| **0.5.1** | Keep pins in place, merge verified desktop-entry matches, and show unpinned groups in the app strip. Give unresolved windows titled rows and generic icons. Add labeled overflow. | Planned |
| **0.5.2** | Launch from a stopped pin, activate a single match, or open a titled keyboard chooser for multiple matches. Keep pin launching available without the protocol and distinguish running and focused states beyond color. | Planned |
| **0.5.3** | Test pin order, zero/one/multiple matches, unresolved IDs, overflow, focus return, and activation across tags and outputs. Verify closed choices are removed without launching a replacement and activation is refused while locked. | Planned |

### Phase PH04 — Go search and actions (0.6.x) — [P04](plans/P04-go-search.md)

| Version | Milestone | Status |
| --- | --- | --- |
| **0.6.0** | Focus the query on open, rank exact routes and aliases ahead of partial matches, and keep ties stable. Show available saved favorites in configured order on an empty query. | Planned |
| **0.6.1** | Label routes, commands, and app launches. Use Enter for the primary action and offer a keyboard action list for favorite changes and named desktop-entry actions. Restore the query and selection on return. | Planned |
| **0.6.2** | Add a Windows route that searches titles and app names even with the strip off. Activate only the selected window, remove closed rows, and retain the query. Hide the route when the management protocol is unavailable. | Planned |
| **0.6.3** | Check exact alias ranking, unavailable favorites, keyboard actions and dismissal, and existing browse and prompt behavior. Verify a closed selection never invokes another row. | Planned |

### Phase PH05 — Quick Controls (0.7.x) — [P05](plans/P05-quick-controls.md)

| Version | Milestone | Status |
| --- | --- | --- |
| **0.7.0** | Open the same inward-facing panel from a named Go route and an optional bar entry. Keep the entry reachable in Overflow. | Planned |
| **0.7.1** | Add Wi-Fi status and toggle, output volume and mute, and supported brightness controls through the native panel services. Link to each full panel and disable unavailable controls. | Planned |
| **0.7.2** | Keep direct widget actions, tray overflow, and notification history independently reachable under width pressure. | Planned |
| **0.7.3** | Check all three entry points on both edges with pointer and keyboard, narrow and mixed-scale outputs, and focus return. Verify state agrees between quick and full panels, including with a disconnected device. | Planned |

### Phase PH06 — Edge reveal and polish (0.8.x) — [P06](plans/P06-reveal-and-polish.md)

| Version | Milestone | Status |
| --- | --- | --- |
| **0.8.0** | Verify bounded input regions and fullscreen ordering in tam-atom and tam-pane. Keep the persistent bar as default and add opt-in per-output reveal at the configured edge by pointer dwell or a bindable keyboard command. | Planned |
| **0.8.1** | Keep the bar visible during pointer use, open popups, or keyboard navigation. Give explicit hide priority, yield the pointer to fullscreen content, and keep the reveal-mode exclusive zone at zero. | Planned |
| **0.8.2** | Apply the Tamlinux theme to the bar, popups, and app chooser. Check labels, icons, contrast, visible focus, and running and focused cues at supported scales. | Planned |
| **0.8.3** | Check reveal across outputs, locks, fullscreen, and output removal. Verify pointer input outside the active edge and stable work areas. Exercise Go, app switching, tray, and Quick Controls by keyboard, and compare idle CPU and memory with persistent mode. | Planned |

## How a milestone is done

Run the checks in its linked phase plan and record Fred's desktop trial
against the exact dock version. Update the phase plan and roadmap with the
result. Update `VERSION` with the code change that advances it.
