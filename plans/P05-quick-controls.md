# P05 Quick controls

**Status:** Planned after PH04. Current development version is 0.1.0.

## Goal

Give users one place for common network, audio, and display controls.
See the [macOS](../ideas/macos.md) and [Windows](../ideas/windows.md)
comparisons.

## Versions

- **0.7.0** adds an optional **Quick Controls** entry in the existing
  layout and a named Go route to the same panel. Open inward on the
  initiating output, with keyboard navigation and focus return.
- Provide Wi-Fi status and toggle, output volume and mute, and display
  brightness where supported. Link to each existing full panel for
  detailed settings. Read and change state through P02's existing
  services and helpers. Show unavailable controls as disabled.
- Keep direct widget actions, tray overflow, and the notification
  history entry independently reachable. Put Quick Controls in the
  bar overflow when its configured entry runs out of room.

## Acceptance

- Open the panel from Go, the bar, and overflow with pointer and
  keyboard. Check both bar edges, narrow and mixed-scale outputs,
  dismissal, and focus return.
- Change a value from Quick Controls and from its existing full panel.
  Verify both show the service's state. Disconnect a device or make
  a helper unavailable and verify the panel reports availability
  without leaving a stale control active.
- Check tray overflow and notification history with the app strip
  enabled and under width pressure. Record Fred's desktop trial.

## Dependencies and risks

Requires P02's native panels and service contracts and follows P04's
menu milestone. Shared state prevents conflicting settings or
duplicate device actions.
