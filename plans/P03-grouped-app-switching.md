# P03 Grouped app switching

**Status:** Planned after PH02. Current development version is 0.1.0.

## Goal

Offer an optional app switcher in the dock after parity. See [Ironbar](../ideas/ironbar.md),
[KDE Plasma](../ideas/kde-plasma.md), and the [research synthesis](../ideas/synthesis.md).

## Versions

- **0.5.0** adds an opt-in running-apps layout entry in the existing bar.
  Show session-wide groups on each dock output, keep pins in place, and place
  unpinned groups in the apps entry. Merge verified desktop-entry matches
  with their pinned slot. Keep unmatched windows selectable with generic
  icons and titled rows. Use a labeled overflow for groups that do not
  fit.
- A stopped pin launches its desktop entry. One live match activates
  directly. Several live matches open a keyboard-operable titled chooser.
  Distinguish the running and focused states with a shape or text as well
  as color. When the window-management protocol is unavailable, pins
  continue to launch and the apps entry stays hidden.
- Keep live window state and exact-window activation independent of the
  rendered strip. Go will reuse both in [P04](P04-go-search.md).

## Acceptance

- Check stable pin order, unpinned groups, unresolved app IDs, overflow,
  zero/one/multiple matches, and launch-only fallback. Exercise activation
  across tags and outputs, title and app-ID changes, output migration
  and removal, and windows closing while the chooser is open. A closed
  choice is removed without launching another app.
- Check Escape and focus restoration, and confirm a locked session
  refuses activation. Record Fred's desktop trial.

## Dependencies and risks

Use a tam-atom client binding to tam-pane's
`zwlr_foreign_toplevel_manager_v1` global. Apply protocol state in
`done` batches and invalidate closed handles. The standard read-only
list provides metadata. Activation needs the management protocol.
Minimize and per-window workspace filtering need further support.
Simple reveal follows in [P06](P06-reveal-and-polish.md). Drag-to-pin and
thumbnails stay in [ideas](../ideas/synthesis.md).
[tam-pane handler source](https://github.com/greenermoose/tam-pane/blob/cd4ef418345b3e4c0c9790026928ecc9282d748c/src/foreign_toplevel.c)
