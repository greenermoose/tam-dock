# NeXTSTEP

## What it is

A historical proprietary workstation operating system. This review covers
the Application Dock in NeXT's December 1990 developer manual.

The Dock reserved twelve application positions along the right edge under
the Workspace Manager icon. A stopped app could keep its position and
launch from it. Activating a running app recovered its obscured or hidden
windows. Unpinned running apps had separate icons. Three dots marked a
stopped pin, while a highlight marked startup. The meaning of the dots
differs from the open-app dot in macOS.
[NeXTstep Concepts, pp. 2-30–2-31 and 2-44](https://bitsavers.org/pdf/next/Release_1_Dec90/NEXTstep_Concepts_Dec90.pdf)

## Ideas worth taking

- **Adopt ([P03, 0.5.0](../plans/P03-grouped-app-switching.md)).** Make
  a pin a stable place to return to. Its default action launches a
  stopped app, activates one live match or offers a choice of windows.
  Give temporary running groups their own area.
- **Consider.** A short launch acknowledgement could help when opening
  is slow. Describe the launch request as pending until it resolves.
  A new window may be delayed or a launch may reuse a running process.

## Things to avoid

- **Reject.** A fixed slot count wastes space on a large display and
  limits a small one. Use the available width and labeled overflow.
  Keep window choices grouped rather than adding freestanding icons
  for each process.

## Where to look

See “The Application Dock” in the linked manual and figure 2-13 for
the historical state cues.
