# Runtime

The main loop belongs to tam-atom. Each selected output gets a layer
surface with keyboard interactivity off and a default 34-logical-pixel
reservation. The layout refresh reconciles output selection and
visibility, including when no bar is mapped. Invalid edits retain the
last valid layout. A press on a blank part of the dock opens Go as a
layer-anchored xdg popup on that output. The popup opens inward and owns
keyboard focus until Escape, an action, or an outside press dismisses
it. A layout reload or loss of the bar also closes it.

json-c reads bounded configuration, the installed menu catalog and
user menu overrides. GIO
discovers desktop entries. User application launches go through
uwsm-app and gtk-launch. Trusted catalog actions retain the product's
shell action format and run in the graphical application slice.
