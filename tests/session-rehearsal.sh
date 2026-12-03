#!/bin/sh
set -eu
export PYTHONDONTWRITEBYTECODE=1
binary=$(realpath "$1")
prefix=${2:-}
pane=${TAM_PANE:-../tam-pane/build/tam-pane}
if [ ! -x "$pane" ]; then
	echo 'session-rehearsal: skipped (tam-pane build unavailable)'
	exit 0
fi

if [ -n "$prefix" ]; then
	host_dir="$prefix/share/tamlinux/shell/host"
	shell_bin="$prefix/bin/tam-shell"
	menu_bin="$prefix/bin/tam-menu"
	menu_default="$prefix/share/tamlinux/menu/default.jsonc"
else
	stem_dir=$(realpath ../tam-stem)
	host_dir="$stem_dir/src/desktop/shell/host"
	shell_bin="$stem_dir/src/commands/tam-shell/tam-shell"
	menu_bin="$stem_dir/src/desktop/menu/tam-menu"
	menu_default=$(realpath tests/menu.jsonc)
fi

test -f "$host_dir/dock_start.py"
test -x "$shell_bin"
test -x "$menu_bin"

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

mkdir -m 700 "$runtime/live" "$runtime/home" "$runtime/bin"
mkdir -p "$runtime/config/tamlinux/shell"
live="$runtime/live"
export HOME="$runtime/home"
export XDG_CONFIG_HOME="$runtime/config"
export TAMLINUX_CLOCK_OFFLINE=1 TAMLINUX_WEATHER_OFFLINE=1 TAMLINUX_TIDES_OFFLINE=1
export TAMLINUX_AGENTS_OFFLINE=1 TAMLINUX_NETWORK_OFFLINE=1 TAMLINUX_BLUETOOTH_OFFLINE=1
export TAMLINUX_AUDIO_OFFLINE=1 TAMLINUX_DISPLAY_OFFLINE=1 TAMLINUX_TRAY_OFFLINE=1
export TAMLINUX_POWER_OFFLINE=1 TAMLINUX_DISK_SPEEDTEST_OFFLINE=1

ln -s "$binary" "$runtime/bin/tam-dock"
ln -s "$shell_bin" "$runtime/bin/tam-shell"
ln -s "$menu_bin" "$runtime/bin/tam-menu"
export PATH="$runtime/bin:$PATH"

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
export TAMLINUX_DOCK="$binary"
export TAMLINUX_MENU_DEFAULT="$menu_default"
unset TAMLINUX_SURFACE_OWNER TAMLINUX_BAR_LAYOUT TAMLINUX_BAR_EXCLUSIVE TAMLINUX_OUTPUT

work_area() {
	"$pane" msg -S "$ipc" monitors | awk -F '\t' -v wanted="$1" '
		$2 == "name=HEADLESS-1" {
			for (i = 2; i <= NF; i++) {
				split($i, pair, "=")
				value[pair[1]] = pair[2]
			}
			inset = value["usable_y"] - value["y"]
			reserved = value["h"] - value["usable_h"]
			ok = (wanted == "top" && inset == 34 && reserved == 34) ||
			     (wanted == "bottom" && inset == 0 && reserved == 34) ||
			     (wanted == "full" && inset == 0 && reserved == 0)
		}
		END { exit !ok }'
}

expect_area() {
	for _ in $(seq 1 50); do
		work_area "$1" && return
		sleep 0.1
	done
	echo "session-rehearsal: expected $1 work area" >&2
	"$pane" msg -S "$ipc" monitors >&2
	cat "$live/dock.log" "$live/pane.log" >&2 || :
	exit 1
}

wait_ready() {
	for _ in $(seq 1 50); do
		if "$binary" menu ping >/dev/null 2>&1; then
			return
		fi
		sleep 0.1
	done
	echo "session-rehearsal: tam-dock did not become ready" >&2
	cat "$live/dock.log" >&2 || :
	exit 1
}

# Start the native launcher and check the freshly seeded settings.
/usr/bin/python3 -IB "$host_dir/dock_start.py" > "$live/dock.log" 2>&1 &
dock_pid=$!
wait_ready
test -f "$XDG_CONFIG_HOME/tamlinux/shell/layout.json"
test -f "$XDG_CONFIG_HOME/tamlinux/shell/settings.json"
expect_area top

# One owner per command: tam-shell and tam-menu route to tam-dock.
test "$(tam-shell menu ping)" = "ok"
status_out=$(tam-shell menu status)
case "$status_out" in
	*owner=tam-dock*) ;;
	*) echo "session-rehearsal: unexpected status: $status_out" >&2; exit 1 ;;
esac
test "$(tam-shell tamlinux.panels toggle fred.clock)" = "ok"
test "$(tam-shell tamlinux.panels hide fred.clock)" = "ok"
test "$(tam-shell tamlinux-shell setBarPosition bottom)" = "bottom"
expect_area bottom
test "$(tam-shell tamlinux-shell setBarPosition top)" = "top"
expect_area top

# Exercise repeated widget IDs across every row and rebuild both edges.
layout="$XDG_CONFIG_HOME/tamlinux/shell/layout.json"
/usr/bin/python3 -I - "$layout" <<'PYTEST'
import json
from pathlib import Path
import sys

path = Path(sys.argv[1])
controls = ["fred.keyboard"] * 32
layout = {group: controls for group in ("left", "center", "right")}
data = {"layout": layout, "centerAnchor": "fred.keyboard", "position": "top"}
temporary = path.with_suffix(".tmp")
temporary.write_text(json.dumps(data))
temporary.replace(path)
PYTEST
for edge in bottom top bottom top; do
	test "$(tam-shell tamlinux-shell setBarPosition "$edge")" = "$edge"
	expect_area "$edge"
done
cp "$layout" "$live/expected-layout.json"
cp "$XDG_CONFIG_HOME/tamlinux/shell/settings.json" "$live/expected-settings.json"

# Logout (SIGTERM): clean exit 0, socket unlinked, reservation released.
set -- "$live"/tam-dock/*.sock
test -S "$1"
sock_path=$1
kill -TERM "$dock_pid"
exit_code=0
wait "$dock_pid" || exit_code=$?
dock_pid=
if [ "$exit_code" -ne 0 ]; then
	echo "session-rehearsal: expected clean exit 0 on SIGTERM, got $exit_code" >&2
	exit 1
fi
if [ -e "$sock_path" ]; then
	echo "session-rehearsal: stale control socket left behind: $sock_path" >&2
	exit 1
fi
if "$binary" menu ping >/dev/null 2>&1; then
	echo 'session-rehearsal: dock still responded after SIGTERM' >&2
	exit 1
fi
expect_area full

# Restart on same display: rebinds cleanly and restores readiness + reservation.
/usr/bin/python3 -IB "$host_dir/dock_start.py" > "$live/dock.log" 2>&1 &
dock_pid=$!
wait_ready
cmp "$live/expected-layout.json" "$layout"
cmp "$live/expected-settings.json" "$XDG_CONFIG_HOME/tamlinux/shell/settings.json"
expect_area top
test "$(tam-shell menu ping)" = "ok"
test "$(tam-shell tamlinux.panels toggle fred.clock)" = "ok"
test "$(tam-shell tamlinux.panels hide fred.clock)" = "ok"

kill -TERM "$dock_pid"
exit_code=0
wait "$dock_pid" || exit_code=$?
dock_pid=
test "$exit_code" -eq 0

echo 'session-rehearsal: ok'
