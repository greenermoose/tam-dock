# P04 Go search and actions

**Status:** Planned after PH03. Current development version is 0.1.0.

## Goal

Help users find a command, app, or live window in the existing Go menu.
Keep Start and Quick Launch available for browsing familiar actions.
See the [Raycast comparison](../ideas/raycast.md).

## Versions

- **0.6.0** ranks exact routes and aliases above partial matches in Go.
  Keep the existing order among equally ranked results. Show explicit
  favorites in configured order when the query is empty. Store them as
  stable catalog or desktop-entry IDs in existing menu settings and
  omit missing or unavailable entries.
- Focus search on open and let Enter invoke the selected result's
  primary action. Label whether a result opens a route, runs a command,
  or launches an app. Offer a short, keyboard-operable action list with
  Add or Remove Favorite and any named desktop-entry actions for that
  app. Back or Escape from the list restores the query and selection.
- Add a **Windows** route that searches live titles and app names using
  P03's window model, including when the app strip is off. Activate the
  exact selected window. Remove closed results and keep the query if
  the selected window disappears. Hide the route when the management
  protocol is unavailable.

## Acceptance

- Use an exact route or alias that also matches a similarly named app.
  Verify deterministic order, empty-query favorites, and the handling
  of favorites made unavailable by catalog changes or guards.
- Exercise browse routes, keyboard-only action selection and dismissal,
  app launch, and existing select/input results and cancellation.
- Search two windows of one app, close the selected window before
  activation, and verify that the query survives without another
  window being activated or an application launching. Repeat with
  the strip disabled and record Fred's desktop trial.

## Dependencies and risks

Requires the parity menu and the P03 live window model. Reuse the
existing catalog, desktop-entry launcher, and menu command routing.
An unavailable selection must never become an action on another row.
