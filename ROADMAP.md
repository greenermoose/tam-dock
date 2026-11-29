# tam-dock roadmap

tam-dock is the native Wayland bar, menu, and dock for Tamlinux.

- **Current version:** 0.1.6 on dev. The native preview supports selection and text-input prompts. Fred accepted the 0.1.0 prototype on 2026-11-29.
- **Next** — Walk through native menu parity on both edges for 0.2.0.
- **Versioning** — Bump the patch version with each code change in a development series. Only the next two slices have tentative patch numbers. Assign later patches as work lands. The named minor milestones below mark capability and acceptance targets. Tamlinux releases have their own version sequence.

## Phase summary

| Phase | Series | Goal | Plan | Status |
| --- | --- | --- | --- | --- |
| PH01 | 0.1.x–0.2.x | Native layout and menu parity | [P01](plans/P01-native-dock.md) | In progress |
| PH02 | 0.3.x–0.4.x | Widget and panel parity and session integration | [P02](plans/P02-desktop-parity.md) | Planned |
| PH03 | 0.5.x | Optional grouped app switching | [P03](plans/P03-grouped-app-switching.md) | Planned |
| PH04 | 0.6.x | Go search, actions, and window switching | [P04](plans/P04-go-search.md) | Planned |
| PH05 | 0.7.x | Quick controls for network, audio, and display | [P05](plans/P05-quick-controls.md) | Planned |
| PH06 | 0.8.x | Optional edge reveal and desktop polish | [P06](plans/P06-reveal-and-polish.md) | Planned |

## Decided

- On 2026-11-28, Fred chose parity first. Grouped app switching follows the replacement trial. [Dock research synthesis](ideas/synthesis.md)
- On 2026-11-28, Fred chose an optional app strip in the existing bar and separate milestones for Go, quick controls, and reveal.

## Phases and milestones

### Phase PH01: Native dock and menu — [P01](plans/P01-native-dock.md)

#### 0.1.x — Native bar foundation

1. **0.1.0, accepted.** Top and bottom layer surfaces, clock, desktop-entry pins, and prototype Go. Fred passed the desktop trial on both edges after the fractional-scale pointer fix in tam-pane 0.4.7. [Trial record](work/W7-bottom-edge-input)
2. **0.1.1, in development.** Reload the three layout groups, edge, visibility, output selection, and work-area reservation. Keep the last valid layout after an invalid edit. Center the clock or configured anchor when the groups fit. [Development record](work/W8-live-layout)
3. **0.1.2, in development.** Go uses a grabbing layer popup on the initiating output. Seat-driven checks cover inward placement, pointer and keyboard input, outside dismissal, and focus return. [Development record](work/W10-anchored-go)
4. **0.1.3, in development.** When the groups no longer fit, keep the center anchor and a named overflow control. List displaced controls in layout order with a named Go entry. Restore the full row as width returns.
5. **0.1.4, in development.** Go, Start, Quick Launch, and Apps share the native menu. An isolated preview exercises the existing tam-pane gestures. [Development record](work/W12-menu-routes)
6. **0.1.5, in development.** Catalogs reload live. Native routes resolve aliases, evaluate guards and checked state, and populate Font and Text Size. [Development record](work/W13-menu-catalog)
7. **0.1.6, desktop trial passed.** Native select and input preserve the existing result files and cancellation. Fred passed the nested preview on 2026-11-29. [Development record](work/W14-menu-prompts)

Exercise both edges, asymmetric groups, narrow and mixed-scale outputs, and output removal and return. Change the edge or hide the bar with a popup open and verify it closes before its anchor disappears. Verify the configured work area and that widget clicks still invoke their own actions.

#### 0.2.x — Layout and menu parity

1. Finish narrow-output layout and route Go, Start, Quick Launch, and Apps through the same native menu. Preserve blank-area right-click, Meta+Space for Go, Ctrl+F12 for Apps, and the existing Start binding.
2. Load the shipped catalog and user extensions. Match the Tamlinux 0.7.8 behavior for browse routes, labels and aliases, guarded and checked rows, and shipped providers. Keep routes browsable with an empty query.
3. Preserve the existing selection and text-input results and cancellation behavior. Keep one transient menu on the initiating output with visible focus. Close it on Escape, selection, or outside click and return focus where possible.

**0.2.0 milestone.** Walk through top and bottom layouts and all four menu routes with keyboard and pointer. Exercise extension reload, providers, guarded and checked rows, select and input success and cancellation, and output removal with a menu open.

### Phase PH02: Desktop parity — [P02](plans/P02-desktop-parity.md)

#### 0.3.x — Widgets and panels

1. Bring up workspaces, indicators, clock, and version first. Use the existing tam-pane tag semantics to track active and occupied workspaces per output.
2. Port weather, tides, keyboard layout, agents, and system info. Preserve the widget IDs, settings, and helper contracts from Tamlinux 0.7.8 and use native tam-keys for the keyboard board.
3. Port network, Bluetooth, audio, display, tray, and power along with their panels and actions. Keep tray pins and icon slots stable, preserve the drawer and context menus, and open panels inward from either edge.

**0.3.0 milestone.** Exercise the stock layout and a user override, workspaces across outputs, disconnected devices, and tray actions. Verify widget actions and existing bar, menu, and panel calls in the native trial.

#### 0.4.x — Session integration and cutover

1. Pin tam-atom, tam-dock, and native tam-keys in the Tamlinux source assembly. Start the selected surface owner through the existing UWSM user session.
2. Route the existing tam-menu and tam-shell bar, menu, and panel calls to that owner. For native ownership, disable the corresponding Quickshell surfaces while keeping its other services active.
3. Rehearse the pinned source install and switch back to Quickshell on tam-pane using the same layout and settings.

**0.4.0 milestone.** Check login and logout, readiness and restart, app launches in the graphical application scope, one owner per command, and a single reservation wherever the layout requests one. Repeat the desktop checks after rollback. Fred's parity trial gates replacement and precedes the app strip.

### Phase PH03: 0.5.x Grouped app switching — [P03](plans/P03-grouped-app-switching.md)

1. Add tam-atom's binding to tam-pane's foreign-toplevel management protocol. Apply complete state batches, invalidate closed handles, and keep exact-window activation available to other dock surfaces.
2. Add the opt-in running-apps entry to the existing bar. Keep pins in place, merge only verified desktop-entry matches, and send unpinned groups to the app strip. Give unresolved windows a generic icon and titled row. Use labeled overflow when the groups run out of room.
3. Launch from a stopped pin, activate a single match, or open a titled keyboard chooser for several matches. Distinguish running and focused states beyond color. If the protocol is absent, hide the running-apps entry and keep pins usable for launching.

**0.5.0 milestone.** Test zero, one, and multiple matches, unresolved app IDs, overflow, focus return, and activation across tags and outputs. Confirm that closing a chooser target removes it without launching a replacement, and verify that activation is refused while locked.

### Phase PH04: 0.6.x Go search and actions — [P04](plans/P04-go-search.md)

1. Focus the query on open. Rank exact routes and aliases ahead of partial matches and preserve the existing order within ties. Show available, explicitly saved favorites in configured order on an empty query.
2. Label routes, commands, and app launches. Let Enter perform the primary action. Add a keyboard-accessible list for favorite changes and named desktop-entry actions. Restore the query and selection when returning from it.
3. Reuse the 0.5.x window model for a Windows route that searches titles and app names even with the strip disabled. Hide the route if the management protocol is unavailable. Activate the exact selected window. Remove closed rows and keep the query if the selected window disappears.

**0.6.0 milestone.** Test an exact alias against a similarly named app, favorites made unavailable by catalog changes, and keyboard-only action selection and dismissal. Verify existing browse, select, and input behavior. Close a selected window before activation and verify that no other row runs.

### Phase PH05: 0.7.x Quick Controls — [P05](plans/P05-quick-controls.md)

1. Add an optional bar entry and a named Go route to the same inward-opening panel. Put the configured bar entry in overflow under width pressure.
2. Use the 0.3.x panel services for Wi-Fi status and toggle, output volume and mute, and brightness where supported. Link to the corresponding full panels and disable controls when their device or helper is unavailable.
3. Keep direct widget actions, tray overflow, and notification history independently reachable.

**0.7.0 milestone.** Open the panel from Go, the bar, and overflow using pointer and keyboard on both edges. Check narrow and mixed-scale outputs and focus return. Change settings from the quick and full panels, verify they agree with the service state, and repeat with a device disconnected.

### Phase PH06: 0.8.x Edge reveal and polish — [P06](plans/P06-reveal-and-polish.md)

1. Prove bounded input regions and fullscreen ordering in tam-atom and tam-pane. Keep the persistent bar as the default. Add opt-in reveal per output at the configured top or bottom edge, with pointer dwell and a bindable keyboard command.
2. Keep the bar visible while the pointer is on it, a popup is open, or keyboard navigation is active. Give explicit hide precedence and let fullscreen content take the pointer target. Keep the exclusive zone at zero in reveal mode.
3. Apply the Tamlinux theme across the bar, popups, and app chooser. Check labels, icons, contrast, visible focus, and running and focused cues at supported scales.

**0.8.0 milestone.** Verify correct behavior across outputs, including locks, fullscreen, and output removal. Check that the application receives input outside the active edge region and that work-area geometry stays stable. Walk through Go, app switching, tray, and Quick Controls using only the keyboard. Compare idle CPU and memory against persistent mode under the same session conditions.

## How a milestone is done

Run the checks in its linked phase plan and record Fred's desktop trial
against the exact dock version. Update the phase plan and roadmap with the
result. Update `VERSION` with the code change that advances it.
