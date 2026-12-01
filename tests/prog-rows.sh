#!/bin/sh
# Progressive-rows ladder proof: with the 15-control widgets layout, a
# wide output shows the full bar, a middle output shows a progressive
# row, and a tiny output falls back to compact or Overflow-only. Needs
# the sibling tam-pane build; skips when it is unavailable.
set -eu
binary=$(realpath "$1")
pane=${TAM_PANE:-../tam-pane/build/tam-pane}
if [ ! -x "$pane" ]; then
	echo 'prog-rows: skipped (tam-pane build unavailable)'
	exit 0
fi
runtime=$(mktemp -d)
cleanup() {
	for process in ${dockpid:-} ${pid:-}; do
		[ -n "$process" ] || continue
		kill -TERM "$process" 2>/dev/null || :
		wait "$process" 2>/dev/null || :
	done
	rm -rf "$runtime"
}
trap cleanup EXIT
unset TAMLINUX_MENU_DEFAULT TAMLINUX_MENU_EXTENSION
unset TAMLINUX_OUTPUT TAMLINUX_BAR_EXCLUSIVE TAMLINUX_BAR_LAYOUT TAM_PANE_SOCKET
unset TAMLINUX_NETWORK_FIXTURE TAMLINUX_NETWORK_SPAWN_COUNT
unset TAMLINUX_BLUETOOTH_FIXTURE TAMLINUX_BLUETOOTH_SPAWN_COUNT
unset TAMLINUX_AUDIO_FIXTURE TAMLINUX_AUDIO_SPAWN_COUNT
unset TAMLINUX_DISPLAY_FIXTURE TAMLINUX_DISPLAY_SPAWN_COUNT
unset TAMLINUX_TRAY_FIXTURE
export TAMLINUX_CLOCK_OFFLINE=1 TAMLINUX_WEATHER_OFFLINE=1 TAMLINUX_TIDES_OFFLINE=1 TAMLINUX_AGENTS_OFFLINE=1
export TAMLINUX_NETWORK_OFFLINE=1 TAMLINUX_BLUETOOTH_OFFLINE=1 TAMLINUX_AUDIO_OFFLINE=1 TAMLINUX_DISPLAY_OFFLINE=1 TAMLINUX_TRAY_OFFLINE=1
export HOME="$runtime/home" XDG_CONFIG_HOME="$runtime/config"
mkdir -p "$HOME" "$XDG_CONFIG_HOME" "$runtime/helpers" "$runtime/bin"
ln -s "$(realpath tests/widget-helper)" "$runtime/helpers/tam-shell"
ln -s "$(realpath tests/widget-helper)" "$runtime/helpers/tam-pane"
ln -s "$(realpath tests/weather-notice)" "$runtime/helpers/tam-notification-send"
ln -s "$(realpath tests/clock-recorder)" "$runtime/bin/tam-agent"
ln -s "$(realpath tests/weather-location)" "$runtime/bin/tam-weather-location"
for fixture in weather tides agents sysinfo network bluetooth audio display tray power; do
	sh "tests/$fixture-fixture" "$runtime"
done
printf '%s\n' '{"position":"top","centerAnchor":"fred.clock","layout":{"left":["fred.workspaces"],"center":["fred.tamversion","fred.clock","tamlinux.keyboard-layout","fred.weather","fred.tides"],"right":["fred.sysinfo","tamlinux.network","tamlinux.bluetooth","tamlinux.audio","tamlinux.display","tamlinux.power","tamlinux.tray","fred.agents","fred.keyboard"]}}' > "$runtime/layout.json"
cat > "$runtime/init.lua" <<'LUA'
tp.monitor{ output = "HEADLESS-1", mode = "3000x720" }
tp.monitor{ output = "HEADLESS-2", mode = "600x480" }
tp.monitor{ output = "HEADLESS-3", mode = "200x480" }
LUA
mkdir -m 700 "$runtime/live"
env -u DISPLAY -u WAYLAND_DISPLAY XDG_RUNTIME_DIR="$runtime/live" \
	WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_HEADLESS_OUTPUTS=3 \
	"$pane" -d -c "$runtime/init.lua" > "$runtime/pane.log" 2>&1 &
pid=$!
for _ in $(seq 1 50); do
	set -- "$runtime/live"/tam-pane/*.sock
	test -S "$1" && break
	sleep 0.1
done
ipc=$1
if ! test -S "$ipc"; then
	cat "$runtime/pane.log" >&2
	exit 1
fi
display=$(basename "$ipc" .sock)
TAMLINUX_DOCK_ROW_LOG="$runtime/rows.log" \
XDG_RUNTIME_DIR="$runtime/live" WAYLAND_DISPLAY="$display" \
HOME="$runtime/home" XDG_CACHE_HOME="$runtime" XDG_STATE_HOME="$runtime" \
XDG_CONFIG_HOME="$runtime" XDG_DATA_HOME="$runtime" TAMLINUX_BIN="$runtime/bin" \
TAMLINUX_BAR_LAYOUT="$runtime/layout.json" \
TAMLINUX_MENU_DEFAULT="$(realpath tests/menu.jsonc)" \
TAMLINUX_SYSINFO_FIXTURE="$runtime/sysinfo-fixture.json" \
TAMLINUX_NETWORK_FIXTURE="$runtime/network-fixture.json" \
TAMLINUX_BLUETOOTH_FIXTURE="$runtime/bluetooth-fixture.json" \
TAMLINUX_AUDIO_FIXTURE="$runtime/audio-fixture.json" \
TAMLINUX_DISPLAY_FIXTURE="$runtime/display-fixture.json" \
TAMLINUX_TRAY_FIXTURE="$runtime/tray-fixture.json" \
TAMLINUX_POWER_FIXTURE="$runtime/power-fixture.json" \
PATH="$runtime/helpers:$PATH" "$binary" > "$runtime/dock.log" 2>&1 &
dockpid=$!
for _ in $(seq 1 100); do
	if test -f "$runtime/rows.log"; then
		lines=$(wc -l < "$runtime/rows.log")
	else
		lines=0
	fi
	test "$lines" -ge 3 && break
	sleep 0.1
done
kill -TERM "$dockpid"
wait "$dockpid" 2>/dev/null || :
dockpid=
rows="$runtime/rows.log"
fail() {
	echo "prog-rows: $1" >&2
	cat "$rows" >&2
	exit 1
}
grep -q ' 3000 full$' "$rows" || fail 'wide output never showed the full bar'
grep -q ' 600 prog[0-9]*$' "$rows" || fail 'middle output never showed a progressive row'
grep -Eq ' 200 (compact|only)$' "$rows" || fail 'tiny output never fell back to compact or Overflow-only'
grep -q ' 3000 prog' "$rows" && fail 'wide output showed a progressive row'
grep -q ' 3000 compact' "$rows" && fail 'wide output showed the compact row'
grep -q ' 3000 only' "$rows" && fail 'wide output showed the Overflow-only row'
grep -q ' 600 full$' "$rows" && fail 'middle output showed the full bar'
grep -q ' 200 full$' "$rows" && fail 'tiny output showed the full bar'
grep -q ' 200 prog' "$rows" && fail 'tiny output showed a progressive row'
echo 'prog-rows: full, progressive, and fallback rows selected by width'
