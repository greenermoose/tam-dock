# tam-dock roadmap

tam-dock is the native Wayland bar, menu, and dock for Tamlinux.

- **Current version:** 0.1.1 (dev)
- **Progress:** PH01 is in progress. Fred accepted the 0.1.0 prototype on 2026-11-29. The 0.1.1 development build adds live layout and output handling.
- **Versioning:** Bump the patch version with each development change in the 0.1.x series. Planned minor versions mark dock milestones. Tamlinux releases have their own version sequence.

## Phase summary

| Phase | Versions | Goal | Plan | Status |
| --- | --- | --- | --- | --- |
| PH01 | 0.1.x–0.2.0 | Native layout and menu parity | [P01](plans/P01-native-dock.md) | In progress |
| PH02 | 0.3.0–0.4.0 | Widget and panel parity and session integration | [P02](plans/P02-desktop-parity.md) | Planned |
| PH03 | 0.5.0 | Optional grouped app switching | [P03](plans/P03-grouped-app-switching.md) | Planned |
| PH04 | 0.6.0 | Go search, actions, and window switching | [P04](plans/P04-go-search.md) | Planned |
| PH05 | 0.7.0 | Quick controls for network, audio, and display | [P05](plans/P05-quick-controls.md) | Planned |
| PH06 | 0.8.0 | Optional edge reveal and desktop polish | [P06](plans/P06-reveal-and-polish.md) | Planned |

## Decided

- **2026-11-28:** Fred chose parity first. Grouped app switching follows the replacement trial. See the [dock research synthesis](ideas/synthesis.md).
- **2026-11-28:** Fred chose an optional app strip in the existing bar and separate milestones for Go, quick controls, and reveal.

## Phases and milestones

### Phase PH01: Native dock and menu (0.1.x–0.2.0) — [P01](plans/P01-native-dock.md)

| Version | Milestone | Status |
| --- | --- | --- |
| 0.1.0 | Layer surfaces, clock, desktop-entry pins, and prototype menu implemented. Live Go opened at both edges after the nested pointer fix. | Accepted 2026-11-29 |
| 0.1.1 | Live three-group layout, centered anchor, output selection, visibility, and reservation | Development |
| 0.2.0 | Compatible layout and complete menu behavior across outputs | Planned |

### Phase PH02: Desktop parity (0.3.0–0.4.0) — [P02](plans/P02-desktop-parity.md)

| Version | Milestone | Status |
| --- | --- | --- |
| 0.3.0 | Tamlinux 0.7.8 widgets, panels, settings, and helper contracts | Planned |
| 0.4.0 | Pinned source builds, session routing, reversible cutover, and Fred's parity trial | Planned |

### Phase PH03: Grouped app switching (0.5.0) — [P03](plans/P03-grouped-app-switching.md)

| Version | Milestone | Status |
| --- | --- | --- |
| 0.5.0 | Optional app strip with stable pins, running groups, and a keyboard window chooser | Planned |

### Phase PH04: Go search and actions (0.6.0) — [P04](plans/P04-go-search.md)

| Version | Milestone | Status |
| --- | --- | --- |
| 0.6.0 | Predictable search, explicit favorites, named actions, and a searchable Windows route | Planned |

### Phase PH05: Quick controls (0.7.0) — [P05](plans/P05-quick-controls.md)

| Version | Milestone | Status |
| --- | --- | --- |
| 0.7.0 | One panel for common network, audio, and display controls, reachable from Go and the bar | Planned |

### Phase PH06: Edge reveal and polish (0.8.0) — [P06](plans/P06-reveal-and-polish.md)

| Version | Milestone | Status |
| --- | --- | --- |
| 0.8.0 | Opt-in pointer and keyboard reveal per output, with a desktop trial for readability, input, and idle use | Planned |

## How a milestone is done

Acceptance checks in its phase plan pass, Fred tries the build, and the
phase plan and roadmap record the result alongside the version. Update
`VERSION` in the same change when a code milestone advances it.
