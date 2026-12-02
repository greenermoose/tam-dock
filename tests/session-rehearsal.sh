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
	if [ -f ../tam-stem/src/desktop/shell/host/dock_start.py ]; then
		tamlinux_dir=$(realpath ../tam-stem)
	else
		tamlinux_dir=$(realpath ../tamlinux)
	fi
	host_dir="$tamlinux_dir/src/desktop/shell/host"
	shell_bin="$tamlinux_dir/src/commands/tam-shell/tam-shell"
	menu_bin="$tamlinux_dir/src/desktop/menu/tam-menu"
	if [ ! -x "$menu_bin" ]; then
		menu_bin="$tamlinux_dir/src/commands/tam-menu/tam-menu"
	fi
	menu_default=$(realpath tests/menu.jsonc)
fi

if [ ! -f "$host_dir/../bar/default-layout.json" ]; then
	echo "rehearsal: skipped (Quickshell assets unavailable, pass a legacy prefix)"
	exit 0
fi

if [ ! -f "$host_dir/dock_start.py" ] || [ ! -f "$host_dir/session_start.py" ] || [ ! -x "$shell_bin" ]; then
	echo 'session-rehearsal: skipped (tamlinux host scripts unavailable)'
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
if [ -x "$menu_bin" ]; then
	ln -s "$menu_bin" "$runtime/bin/tam-menu"
fi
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

# 1. Standby under default quickshell owner: dock_start.py exits 0, no socket, full work area.
printf 'quickshell\n' > "$XDG_CONFIG_HOME/tamlinux/shell/owner"
/usr/bin/python3 -IB "$host_dir/dock_start.py" > "$live/standby.log" 2>&1
grep -Fq 'standing by' "$live/standby.log"
if "$binary" menu ping >/dev/null 2>&1; then
	echo 'session-rehearsal: dock responded while standing by under quickshell' >&2
	exit 1
fi
expect_area full

# 2. Switch owner to tam-dock and verify Quickshell suppression preserves unrelated services.
printf 'tam-dock\n' > "$XDG_CONFIG_HOME/tamlinux/shell/owner"
/usr/bin/python3 -I - "$host_dir" <<'PY'
import sys
sys.path.insert(0, sys.argv[1])
import session_start

env, notes = session_start.session_environment({
    "HOME": "",
    "XDG_CONFIG_HOME": __import__("os").environ["XDG_CONFIG_HOME"],
    "TAMLINUX_SERVICES": "theme,notifications,osd,clipboard,menu,polkit,keybindings,panels",
    "TAMLINUX_PANELS": "audio,bluetooth,network,power,disk-speedtest",
})
assert env["TAMLINUX_BAR"] == "0", env
services = env["TAMLINUX_SERVICES"].split(",")
assert "menu" not in services and "panels" not in services, services
for kept in ("theme", "notifications", "osd", "clipboard", "polkit", "keybindings"):
    assert kept in services, (kept, services)
assert env["TAMLINUX_PANELS"] == "", env
PY

# 3. Login via dock_start.py: seeds defaults, becomes ready, reserves single 34px bar.
/usr/bin/python3 -IB "$host_dir/dock_start.py" > "$live/dock.log" 2>&1 &
dock_pid=$!
wait_ready
test -f "$XDG_CONFIG_HOME/tamlinux/shell/layout.json"
test -f "$XDG_CONFIG_HOME/tamlinux/shell/settings.json"
expect_area top

# 4. One owner per command: tam-shell and tam-menu route to tam-dock.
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

# 5. Logout (SIGTERM): clean exit 0, socket unlinked, reservation released.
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

# 6. Restart on same display: rebinds cleanly and restores readiness + reservation.
/usr/bin/python3 -IB "$host_dir/dock_start.py" > "$live/dock.log" 2>&1 &
dock_pid=$!
wait_ready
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
