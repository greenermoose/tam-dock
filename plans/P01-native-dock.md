# P01 Native dock and menu

**Status:** Fred accepted the 0.1.0 prototype on 2026-11-29. Live layout landed in 0.1.1 and the anchored Go popup in 0.1.2. Overflow landed in 0.1.3. The 0.2.0 build passed automated checks. Fred's desktop walkthrough is pending. See [W15](../work/W15-menu-parity-trial).

## Goal

Match the Tamlinux 0.7.8 bar layout and menu behavior on tam-pane.
The [research synthesis](../ideas/synthesis.md) explains the center
anchor, overflow and keyboard behavior.

## Versions

- **0.1.0** implemented top/bottom layer surfaces, a clock, desktop-entry
  pins, and a Go menu prototype based on the shipped catalog. It merges
  catalog extensions and filters basic labels. Headless smoke passed.
  The first nested trial found a bottom-edge input failure ([W6](../work/W6-prototype-trial)).
  tam-pane 0.4.7 corrects nested pointer coordinates and Go opened at
  both edges at 1.25× in the [repeat preview](../work/W7-bottom-edge-input).
  Fred passed the repeat trial on 2026-11-29.
- **0.1.1** reads the existing three-group layout and position, output,
  visibility and reservation settings. Reload layout changes live and
  retain the last valid layout on invalid input. Keep the clock or
  configured `centerAnchor` fixed when the groups fit.
- **0.1.3** adds narrow-output overflow. On narrow outputs,
  prioritize the anchor and a labeled keyboard-operable overflow containing
  the other controls in layout order, including a Go entry.
- **0.2.0** preserves blank-area right-click Go and the existing Start and
  Quick Launch routes, catalog overrides, aliases, guarded and checked
  rows, shipped providers, search, and select/input results and cancellation.
  Keep one transient menu open, on the initiating output. Give controls
  visible keyboard focus and dismiss on Escape, selection or outside click,
  restoring focus where the previous surface still exists.
- Keep Meta+Space for Go and Ctrl+F12 for Apps. Put a named Go control
  in the overflow and keep browsing usable with an empty query.

## Acceptance

- Confirm the 0.1.0 surface and menu behavior with the headless smoke
  test and record the desktop trial.
- Check asymmetric groups, narrow screens, mixed scale, unplug and
  replug with a menu open, live edge changes, hide/show and effective
  work area. Widget clicks trigger their own action.
- Exercise Start and Quick Launch, keyboard navigation and focus
  restoration, Go and Apps shortcuts, extension load and reload,
  guards, providers, and select/input success and cancellation.
  Record Fred's desktop trial.

## Dependencies and risks

Use tam-atom's anchored layer popups and explicit focus handling.
Clamp popups to their output in logical coordinates. Close a popup
before replacing its anchor during output removal or a layout reload.
