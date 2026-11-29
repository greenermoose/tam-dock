# Raycast

## What it is

A proprietary keyboard-driven launcher and command palette. This
review covers Root Search, app actions, keyboard shortcuts and window
selection from Raycast's public manuals. Its role is closest to
Tamlinux Go, the transient menu that opens over the desktop.

## How it works

Root Search opens with the query focused. Typing searches apps and
commands, and Enter performs the selected row's primary action.
Aliases and forward matches can outrank fuzzy title matches. Favorite
rows can appear before typing. The Action Panel exposes named secondary
actions on the selected item, including configuring a hotkey or
copying a deep link. Raycast also learns from use and allows its
ranking history to be reset.
[Search bar](https://manual.raycast.com/search-bar) · [Action Panel](https://manual.raycast.com/action-panel) · [Aliases and hotkeys](https://manual.raycast.com/command-aliases-and-hotkeys)

Raycast's app action launches or raises the app. Its Switch Windows
command separately searches live window titles and app names and
activates the selected window. Optional app shortcuts can toggle
visibility, using platform-specific behavior. Deep links address
installed, enabled commands and may pass explicit arguments.
[Applications](https://manual.raycast.com/applications) · [Window navigation](https://manual.raycast.com/navigation#switch-windows) · [Deeplinks](https://developers.raycast.com/information/lifecycle/deeplinks)

## Ideas worth taking

- **Adopt ([P01, 0.2.0](../plans/P01-native-dock.md)).** Treat Go as the
  keyboard-first path into the existing catalog. Preserve search focus,
  labels and aliases, explicit Enter and Escape behavior, and browse
  routes. Start and Quick Launch remain the short curated path. The
  bar and keyboard open the same menu service, and select/input callers
  keep their return and cancellation semantics.
  [Tamlinux menu model](https://github.com/greenermoose/tamlinux/blob/bb2b6c327646438240246d0a214b7bfe6c7463d3/src/desktop/shell/services/menu/MenuModel.js) · [Menu entry point](https://github.com/greenermoose/tamlinux/blob/bb2b6c327646438240246d0a214b7bfe6c7463d3/src/desktop/menu/tam-menu)
- **Consider after parity.** Keep exact-route and alias behavior
  predictable, then evaluate explicit favorites and a small action
  list for selected results. Show whether a row opens a route,
  runs a command or launches an app. Keep the query when backing
  out of the actions list. Use current menu routes for direct
  invocation before considering another deep-link surface.
- **Consider after [P03](../plans/P03-grouped-app-switching.md).** A
  Windows route could expose the dock's live window model by app
  name and title. It should activate the exact selected window and
  handle a disappeared target without launching a replacement.
  Go would provide broad search, and the dock would keep its quick
  glance and click paths.

For a later trial, check an exact alias against a similarly named app,
check that backing out of secondary actions restores query and selection,
and close a window between search and activation to test stale choices.

## Things to avoid

- **Reject.** A second resident launcher would duplicate menu
  indexing, keyboard entry points and focus ownership. Use Go for
  the query and action interactions.
- **Reject for parity.** Learned ranking, file indexing, extension
  distribution and cloud features add separate state, scope and
  privacy choices. Keep the 0.7.8 lookup behavior as the baseline.
  Keep activation distinct from platform-specific hide or minimize.

## Where to look

The linked Raycast manuals describe the interaction model. Compare
it with Tamlinux's menu model and current Go, Start and Apps routes
before changing any ranking, shortcut or caller contract.
