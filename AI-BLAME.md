# AI blame

This file says how tam-twig records which AI did what: which harness and
model did each piece of work, what it was asked, and which commits came
of it. The repository follows the
[Tamlinux AI blame standard](https://github.com/greenermoose/tamlinux/blob/main/work/ai-blame-standard.md).

Work is handed from session to session in `work/`, as `work/README-work`
describes:

- `work/WHATNOW` says what was just done and what comes next, in detail.
  A new session reads it first.
- Each work session has one plain-text record, `work/W<number>-<name>`.
  It names the AI harness and model with the version checked at the
  time, quotes the prompts that steered the work, lists its commits, and
  says what failed.
- Commits made with AI help carry `Co-authored-by:`, `AI-Tool:` and
  `AI-Model:` trailers, so `git log` and `git blame` show which AI wrote
  each line.
- Transcripts are kept privately by the author.

| Milestone | Tool | Model | Record |
| --- | --- | --- | --- |
| Native prototype | Codex 0.172.0 | gpt-6.2-sol | [W1](work/W1-native-dock) |
| Dock research and parity roadmap | Codex 0.172.0 | gpt-6.2-sol | [W2](work/W2-dock-research) |
| macOS and Windows UI research | Codex 0.172.0 | gpt-6.2-sol | [W3](work/W3-macos-windows) |
| Influential docks and Raycast research | Codex 0.172.0 | gpt-6.2-sol | [W4](work/W4-influential-docks) |
| Dock roadmap and milestones | Codex 0.172.0 | gpt-6.2-sol | [W5](work/W5-dock-roadmap) |
| 0.1.0 prototype desktop trial | Codex 0.172.0 | gpt-6.2-sol | [W6](work/W6-prototype-trial) |
| Bottom-edge pointer verification | Codex 0.172.0 | gpt-6.2-sol | [W7](work/W7-bottom-edge-input) |
| 0.1.1 live layout | Codex 0.172.0 | gpt-6.2-sol | [W8](work/W8-live-layout) |
| Series milestones through 0.8.x | Codex 0.172.0 | gpt-6.2-sol | [W9](work/W9-series-milestones) |
| Anchored go | codex 0.172.0 | gpt-6.2-sol | [W10](work/W10-anchored-go) |
| 0.1.3 narrow-bar overflow | Codex 0.172.0 | gpt-6.2-sol | [W11](work/W11-overflow) |
| 0.1.4 native menu routes and preview | Codex 0.172.0 | gpt-6.2-sol | [W12](work/W12-menu-routes) |
| 0.1.5 native menu catalog parity | Codex 0.172.0 | gpt-6.2-sol | [W13](work/W13-menu-catalog) |
| 0.1.6 native select and input prompts | Codex 0.172.0 | gpt-6.2-sol | [W14](work/W14-menu-prompts) |
| 0.2.0 native menu parity trial | Codex 0.172.0 | gpt-6.2-sol | [W15](work/W15-menu-parity-trial) |
| 0.2.1 Native workspaces and indicators | Codex 0.172.0 | gpt-6.2-sol | [W16](work/W16-native-widgets) |
| 0.2.2 Native Tamlinux version widget | Codex 0.172.0 | gpt-6.2-sol | [W17](work/W17-version-widget) |
| 0.2.3 Native clock and read-only agenda | Codex 0.172.0 | gpt-6.2-sol | [W18](work/W18-native-clock) |
| 0.2.5 Native weather | Codex 0.172.0 | gpt-6.2-sol | [W19](work/W19-native-weather) |
| 0.2.6 Native tides with a drawn curve | Claude Code 2.1.332 | claude-opus-5-5 | [W20](work/W20-native-tides) |
| 0.2.7 Weather icons and bar centering | Claude Code 2.1.332 | claude-opus-5-5 | [W21](work/W21-bar-fixes) |
| 0.2.8 Calendar panel | Claude Code 2.1.332 | claude-opus-5-5 | [W22](work/W22-calendar-panel) |
| 0.3.0 Weather curve, calendar split and keyboard controls | Codex 0.172.0 | gpt-6.2-sol | [W23](work/W23-weather-calendar-keyboard) |
| 0.3.2 Native sysinfo with C-native probe | Cursor 3.32.4 | composer | [W25](work/W25-native-sysinfo) |
| 0.3.3 Native network widget | Cursor | composer | [W26](work/W26-native-network) |
| 0.3.4 Native Bluetooth widget | Cursor | composer | [W27](work/W27-native-bluetooth) |
| 0.3.5 Native audio widget | Cursor | composer | [W28](work/W28-native-audio) |
| 0.3.6 Overflow icon grid | Cursor | composer | [W29](work/W29-overflow-grid) |
| 0.4.2 Source-install and session rehearsal | Antigravity CLI (agy) | Gemini 4 Neon (Medium) | [W37](work/W37-source-install-rehearsal) |
| 0.4.3 Quickshell rollback rehearsal on tam-pane | Antigravity CLI (agy) | Gemini 4 Neon (Medium) | [W38](work/W38-rollback-rehearsal) |
| Dock switches to libtam JSON | Codex 0.172.0 | gpt-6.2-sol | [W39](work/W39-libtam-json) |
| 0.4.4 Native tray and device D-Bus | Codex 0.172.0 | gpt-6.2-sol | [W40](work/W40-native-dbus) |
| 0.4.5 hover stability (avoid forcing Overflow on mouseover) | Antigravity 1.5.22 | gemini-4-neon-medium | [W41](work/W41-hover-no-overflow) |
| Native clipboard commands | Codex 0.173.0 | gpt-6.2-sol | [W42](work/W42-native-clipboard) |
| Scoped desktop app launch | Codex 0.173.0 | gpt-6.2-sol | [W43](work/W43-scoped-app-launch) |
| 0.4.8 hover opens panels ephemeral, click pins them; notes panels fill width, overflowing label text top-aligns | Muse Code | Muse Spark | [W44](work/W44-hover-open-ephemeral) |
| 0.4.9 Dock panel lifetime and layout | Codex 0.173.0 | gpt-6.2-sol | [W46](work/W46-dock-panel-lifetime) |

Codex 0.173.0 with gpt-6.2-sol assisted with the
[LuaJIT test migration](work/W47-luajit-tests).
