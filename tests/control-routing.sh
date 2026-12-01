#!/bin/sh
set -eu
binary=$(realpath "$1")
pane=${TAM_PANE:-../tam-pane/build/tam-pane}
if [ ! -x "$pane" ]; then
	echo 'control-routing: skipped (tam-pane build unavailable)'
	exit 0
fi

runtime=$(mktemp -d)
cleanup() {
	for process in "${dock_pid:-}" "${pid:-}"; do
		[ -n "$process" ] || continue
		kill -TERM "$process" 2>/dev/null || :
		wait "$process" 2>/dev/null || :
	done
	rm -rf "$runtime"
}
trap cleanup EXIT

mkdir -m 700 "$runtime/live" "$runtime/home"
mkdir -p "$runtime/config/tamlinux/shell"
live="$runtime/live"
export HOME="$runtime/home"
export XDG_CONFIG_HOME="$runtime/config"
export TAMLINUX_CLOCK_OFFLINE=1 TAMLINUX_WEATHER_OFFLINE=1 TAMLINUX_TIDES_OFFLINE=1
export TAMLINUX_AGENTS_OFFLINE=1 TAMLINUX_NETWORK_OFFLINE=1 TAMLINUX_BLUETOOTH_OFFLINE=1
export TAMLINUX_AUDIO_OFFLINE=1 TAMLINUX_DISPLAY_OFFLINE=1 TAMLINUX_TRAY_OFFLINE=1
export TAMLINUX_POWER_OFFLINE=1 TAMLINUX_DISK_SPEEDTEST_OFFLINE=1

cat > "$XDG_CONFIG_HOME/tamlinux/shell/layout.json" <<'JSON'
{
  "centerAnchor": "fred.clock",
  "position": "top",
  "transparent": false,
  "layout": {
    "left": ["tamlinux.menu", "fred.weather"],
    "center": ["fred.clock"],
    "right": ["tamlinux.network", "tamlinux.audio", "tamlinux.power"]
  }
}
JSON

printf '' > "$live/init.lua"
env -u DISPLAY -u WAYLAND_DISPLAY XDG_RUNTIME_DIR="$live" \
	WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_HEADLESS_OUTPUTS=1 \
	"$pane" -d -c "$live/init.lua" > "$live/pane.log" 2>&1 &
pid=$!
for _ in $(seq 1 50); do
	set -- "$live"/tam-pane/*.sock
	test -S "$1" && break
	sleep 0.1
done
ipc=$1
test -S "$ipc"
display=$(basename "$ipc" .sock)

export XDG_RUNTIME_DIR="$live"
export WAYLAND_DISPLAY="$display"
export TAM_PANE_SOCKET="$ipc"
export TAMLINUX_BAR_LAYOUT="$XDG_CONFIG_HOME/tamlinux/shell/layout.json"

"$binary" --menu "$(realpath tests/menu.jsonc)" --menu-control > "$live/dock.log" 2>&1 &
dock_pid=$!

for _ in $(seq 1 50); do
	if "$binary" menu ping >/dev/null 2>&1; then
		break
	fi
	sleep 0.1
done

test "$("$binary" menu ping)" = "ok"
test "$("$binary" menu refresh)" = "ok"
status_out=$("$binary" menu status)
case "$status_out" in
	*owner=tam-dock*) ;;
	*) echo "unexpected menu status: $status_out" >&2; exit 1 ;;
esac

test "$("$binary" menu summon root)" = "ok"
test "$("$binary" menu toggle root)" = "ok"
test "$("$binary" menu close)" = "ok"

test "$("$binary" shell refreshIndicators)" = "1"
test "$("$binary" shell toggle fred.clock)" = "ok"
test "$("$binary" shell hide fred.clock)" = "ok"
test "$("$binary" shell toggle fred.monitor)" = "ok"
test "$("$binary" shell hide tamlinux.display)" = "ok"
test "$("$binary" shell summon tamlinux.disk-speedtest)" = "ok"
test "$("$binary" shell hide tamlinux.disk-speedtest)" = "ok"

test "$("$binary" shell togglePanelAt right 1)" = "tamlinux.network"
test "$("$binary" shell hide tamlinux.network)" = "ok"
test "$("$binary" shell togglePanelAt right 9)" = "unknown"

test "$("$binary" shell call tamlinux.power togglePercentage)" = "ok"
test "$("$binary" shell call tamlinux.network showQr)" = "ok"
test "$("$binary" shell call tamlinux.network speedTest)" = "ok"
test "$("$binary" shell hide tamlinux.network)" = "ok"
test "$("$binary" shell call tamlinux.network bogus)" = "unknown"

test "$("$binary" shell setBarPosition bottom)" = "bottom"
grep -Fq '"position": "bottom"' "$TAMLINUX_BAR_LAYOUT"
test "$("$binary" shell setBarPosition top)" = "top"
test "$("$binary" shell setBarPosition left)" = "unknown"

test "$("$binary" shell toggleBarTransparency)" = "transparent"
grep -Fq '"transparent": true' "$TAMLINUX_BAR_LAYOUT"
test "$("$binary" shell toggleBarTransparency)" = "opaque"

test "$("$binary" shell setBar off)" = "hidden"
test -f "$HOME/.local/state/tamlinux/toggles/bar-off"
test "$("$binary" shell toggleBar)" = "shown"
test ! -f "$HOME/.local/state/tamlinux/toggles/bar-off"

echo 'control-routing: ok'
