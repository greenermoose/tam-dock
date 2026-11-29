# Runtime

The main loop belongs to tam-atom. Each active output gets a layer surface with a 34-logical-pixel exclusive zone and
keyboard interactivity off. A mouse click in a blank part of the dock
maps one overlay on the same output. The overlay owns keyboard focus
until dismissed with Escape, by choosing an action, or by clicking the
same dock again.

json-c reads bounded configuration, the installed menu catalog and
user menu overrides. GIO
discovers desktop entries. User application launches go through
uwsm-app and gtk-launch. Trusted catalog actions retain the product's
shell action format and run in the graphical application slice.
