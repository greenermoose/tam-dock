# RISC OS

## What it is

A historical desktop operating system. This review covers the Window
Manager icon bar contract in the RISC OS Programmer's Reference Manual
and the RISC OS 6 guide to configuring it.

The bottom icon bar had filesystems and devices at the left and
application icons at the right. Position and priority rules kept
related icons adjacent. The application or service responsible for
an icon handled its clicks. When the bar filled, moving the pointer
near an edge could scroll it.
[Window Manager reference](https://www.riscos.com/support/developers/prm/wimp.html) · [RISC OS 6 window settings](https://www.riscos.com/support/users/userguide6/config/windows.htm)

## Ideas worth taking

- **Adopt ([P02, 0.3.0](../plans/P02-desktop-parity.md)).** Keep
  roles legible when controls share one surface. Related status
  items and the tray stay in stable groups. Optional app tasks can
  then occupy their own area in [P03](../plans/P03-grouped-app-switching.md).
- **Consider.** The device icons show how a visible status item can
  also be an action target. Apply that principle to existing panels
  before considering a permanent devices area.

## Things to avoid

- **Reject.** Pointer-only edge scrolling gives little indication of
  which controls are hidden and leaves a keyboard user without a path.
  The [P01 overflow](../plans/P01-native-dock.md) should expose its
  contents under a named control.

## Where to look

See “The icon bar” in the Window Manager reference for registration,
positioning and input, and the configuration guide for edge scrolling.
