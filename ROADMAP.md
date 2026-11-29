# tam-dock roadmap

tam-dock is the native Wayland bar, menu, and dock for Tamlinux.

- **Current version:** 0.1.0 (dev)
- **Progress:** The native prototype is implemented. PH01 is in progress.
- **Versioning:** Each planned minor version marks a dock milestone. Tamlinux releases have their own version sequence.

## Phase summary

| Phase | Versions | Goal | Plan | Status |
| --- | --- | --- | --- | --- |
| PH01 | 0.1.0–0.2.0 | Native layout and menu parity | [P01](plans/P01-native-dock.md) | In progress |
| PH02 | 0.3.0–0.4.0 | Widget and panel parity and session integration | [P02](plans/P02-desktop-parity.md) | Planned |
| PH03 | 0.5.0 | Optional grouped app switching | [P03](plans/P03-grouped-app-switching.md) | Planned |

## Decided

- **2026-11-28:** Fred chose parity first. Grouped app switching follows the replacement trial. See the [dock research synthesis](ideas/synthesis.md).

## Phases and milestones

### Phase PH01: Native dock and menu (0.1.0–0.2.0) — [P01](plans/P01-native-dock.md)

| Version | Milestone | Status |
| --- | --- | --- |
| 0.1.0 | Layer surfaces, clock, desktop-entry pins, and prototype menu implemented. Desktop trial pending. | In progress |
| 0.2.0 | Compatible layout and complete menu behavior across outputs | Planned |

### Phase PH02: Desktop parity (0.3.0–0.4.0) — [P02](plans/P02-desktop-parity.md)

| Version | Milestone | Status |
| --- | --- | --- |
| 0.3.0 | Tamlinux 0.7.8 widgets, panels, settings, and helper contracts | Planned |
| 0.4.0 | Pinned source builds, session routing, reversible cutover, and Fred's parity trial | Planned |

### Phase PH03: Grouped app switching (0.5.0) — [P03](plans/P03-grouped-app-switching.md)

| Version | Milestone | Status |
| --- | --- | --- |
| 0.5.0 | Opt-in running groups, stable pins, and click-to-focus | Planned |

## How a milestone is done

Acceptance checks in its phase plan pass, Fred tries the build, and the
phase plan and roadmap record the result alongside the version. Update
`VERSION` in the same change when a code milestone advances it.
