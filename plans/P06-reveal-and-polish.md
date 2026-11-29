# P06 Edge reveal and polish

**Status:** Planned after PH05. Current development version is 0.1.0.

## Goal

Make the bar easy to find and use, including when someone chooses
to keep it out of view. See [Dash to Dock](../ideas/dash-to-dock.md)
and [DankMaterialShell](../ideas/dank-material-shell.md).

## Versions

- **0.8.0** keeps the persistent bar as the default and adds opt-in
  overlay reveal for configured outputs at the existing top or bottom
  edge. Use a narrow edge input region for pointer dwell. Show the bar
  on explicit keyboard invocation through a bindable reveal command,
  with focus on its controls. Keep existing menu shortcuts available.
- Keep the revealed bar up while the pointer is on it, a popup is open,
  or keyboard navigation is active. Hide it when those conditions end.
  Give explicit hide precedence. Yield the pointer target to fullscreen
  content and keep the exclusive zone at zero throughout reveal mode.
- Use the Tamlinux theme consistently across the bar, popup, and app
  chooser. Check legible labels, icon sizing, contrast, visible focus,
  and distinct running and focused states at supported scales.

## Acceptance

- Exercise both edges, pointer and keyboard reveal, popup hold,
  explicit hide, fullscreen, locking, and output removal in both
  visibility modes. Check that reveal keeps the work area stable,
  the edge behaves per output, and input outside the active region
  reaches the application.
- Walk through Go, app switching, tray, and quick controls using only
  the keyboard and repeat at mixed scale. Compare idle CPU and memory
  with the persistent mode under the same session conditions and
  record the result with Fred's desktop trial.

## Dependencies and risks

Requires the earlier phases and a demonstrated tam-atom and tam-pane
contract for bounded input regions and fullscreen ordering. Use
compositor events and end the dwell timer when the target is inactive.
Keep persistent mode available if the reveal proof is pending.
Geometry-driven hiding and additional edges stay in
[ideas](../ideas/synthesis.md).
