# Go on the bar and desktop

Go is the first button on every bar layout. Hover uses the dock's
existing focused popup. The menu opens inward from either edge and
closes when the pointer leaves unless an inside click or keypress pins
it. Escape and outside clicks dismiss it.

On empty desktop, tam-pane sends the initiating output and logical
pointer coordinates to subscribers of `desktop.click`. Tam-dock places
the existing Go search and menu there, moving the card inward to keep
it on that display and above a visible bottom bar. Transparent layers
receive outside clicks on all displays while the menu is open. Closing
Go consumes that click.

The desktop gesture needs a tam-pane build with `desktop.click`. The
bar uses the same popup interface as the existing panels. The headless
seat proof covers both edges, mixed output scales, hover and pinning,
pointer-relative placement, hidden bars, and outside dismissal. A
physical desktop trial can use the isolated dock preview.
