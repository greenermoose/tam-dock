#!/bin/sh
set -eu
export PYTHONDONTWRITEBYTECODE=1
binary=$(realpath "$1")
prefix=${2:-}
pane=${TAM_PANE:-../tam-pane/build/tam-pane}
if [ ! -x "$pane" ]; then
	echo 'rollback-rehearsal: skipped (tam-pane build unavailable)'
	exit 0
fi

qs_bin=${TAMLINUX_QUICKSHELL:-$(command -v quickshell 2>/dev/null || true)}
qs_ipc=${TAMLINUX_QUICKSHELL_IPC:-$(command -v qs 2>/dev/null || true)}
if [ -z "$qs_bin" ] || [ ! -x "$qs_bin" ] || [ -z "$qs_ipc" ] || [ ! -x "$qs_ipc" ]; then
	echo 'rollback-rehearsal: skipped (quickshell/qs unavailable)'
	exit 0
fi

if [ -n "$prefix" ]; then
	shell_dir="$prefix/share/tamlinux/shell"
	host_dir="$shell_dir/host"
	shell_bin="$prefix/bin/tam-shell"
	menu_bin="$prefix/bin/tam-menu"
	menu_default="$prefix/share/tamlinux/menu/default.jsonc"
else
	if [ -f ../tam-stem/src/desktop/shell/host/dock_start.py ]; then
		tamlinux_dir=$(realpath ../tam-stem)
	else
		tamlinux_dir=$(realpath ../tamlinux)
	fi
	shell_dir="$tamlinux_dir/src/desktop/shell"
	host_dir="$shell_dir/host"
	shell_bin="$tamlinux_dir/src/commands/tam-shell/tam-shell"
	menu_bin="$tamlinux_dir/src/desktop/menu/tam-menu"
	menu_default="$tamlinux_dir/src/desktop/menu/default.jsonc"
	if [ ! -f "$menu_default" ]; then
		menu_default=$(realpath tests/menu.jsonc)
	fi
fi

if [ ! -f "$host_dir/../bar/default-layout.json" ]; then
	echo "rehearsal: skipped (Quickshell assets unavailable, pass a legacy prefix)"
	exit 0
fi

if [ ! -f "$host_dir/dock_start.py" ] || [ ! -f "$host_dir/session_start.py" ] ||
   [ ! -x "$shell_bin" ] || [ ! -x "$menu_bin" ]; then
	echo 'rollback-rehearsal: skipped (tamlinux host scripts unavailable)'
	exit 0
fi

runtime=$(mktemp -d)
cleanup() {
	for process in "${dock_pid:-}" "${qs_pid:-}" "${pid:-}"; do
		[ -n "$process" ] || continue
		kill -TERM "$process" 2>/dev/null || :
		wait "$process" 2>/dev/null || :
	done
	rm -rf "$runtime"
}
trap cleanup EXIT

mkdir -m 700 "$runtime/live" "$runtime/home" "$runtime/bin" "$runtime/cache"
mkdir -p "$runtime/config/tamlinux/shell"
live="$runtime/live"
export HOME="$runtime/home"
export XDG_CONFIG_HOME="$runtime/config"
export XDG_CACHE_HOME="$runtime/cache"
export XDG_STATE_HOME="$runtime/home/.local/state"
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
export TAMLINUX_QUICKSHELL="$qs_bin"
export TAMLINUX_QUICKSHELL_IPC="$qs_ipc"
export TAMLINUX_SHELL_DIR="$shell_dir"
export TAMLINUX_MENU_DEFAULT="$menu_default"
export TAMLINUX_BAR_EXCLUSIVE=1
export TAMLINUX_OUTPUT=all
export QT_QPA_PLATFORM=wayland
unset TAMLINUX_SURFACE_OWNER TAMLINUX_BAR_LAYOUT TAMLINUX_BAR

layout_file="$XDG_CONFIG_HOME/tamlinux/shell/layout.json"
settings_file="$XDG_CONFIG_HOME/tamlinux/shell/settings.json"
owner_file="$XDG_CONFIG_HOME/tamlinux/shell/owner"
bar_off_file="$HOME/.local/state/tamlinux/toggles/bar-off"

work_area() {
	"$pane" msg -S "$ipc" monitors | awk -F '\t' -v wanted="$1" '
		$2 == "name=HEADLESS-1" {
			for (i = 2; i <= NF; i++) {
				split($i, pair, "=")
				value[pair[1]] = pair[2]
			}
			inset = value["usable_y"] - value["y"]
			reserved = value["h"] - value["usable_h"]
			ok = (wanted == "top" && inset > 0 && inset == reserved && reserved <= 64) ||
			     (wanted == "bottom" && inset == 0 && reserved > 0 && reserved <= 64) ||
			     (wanted == "full" && inset == 0 && reserved == 0)
		}
		END { exit !ok }'
}

expect_area() {
	for _ in $(seq 1 80); do
		work_area "$1" && return
		sleep 0.1
	done
	echo "rollback-rehearsal: expected $1 work area" >&2
	"$pane" msg -S "$ipc" monitors >&2
	for log in "$live/dock.log" "$live/qs.log" "$live/pane.log"; do
		[ -f "$log" ] && echo "=== $log ===" >&2 && tail -n 40 "$log" >&2 || :
	done
	exit 1
}

wait_menu_ping() {
	for _ in $(seq 1 100); do
		if out=$(tam-menu ping 2>/dev/null) && [ "$out" = "ok" ]; then
			return
		fi
		sleep 0.1
	done
	echo "rollback-rehearsal: tam-menu ping did not become ready" >&2
	for log in "$live/dock.log" "$live/qs.log" "$live/pane.log"; do
		[ -f "$log" ] && echo "=== $log ===" >&2 && tail -n 40 "$log" >&2 || :
	done
	exit 1
}

# 1. Start under tam-dock on tam-pane, verify seeded shared layout/settings and mutate them.
printf 'tam-dock\n' > "$owner_file"
/usr/bin/python3 -IB "$host_dir/dock_start.py" > "$live/dock.log" 2>&1 &
dock_pid=$!
wait_menu_ping
test -f "$layout_file"
test -f "$settings_file"
expect_area top

status_out=$(tam-menu status)
case "$status_out" in
	*owner=tam-dock*) ;;
	*) echo "rollback-rehearsal: unexpected tam-dock status: $status_out" >&2; exit 1 ;;
esac
test "$(tam-menu summon root)" = "ok"
test "$(tam-menu close)" = "ok"
test "$(tam-shell tamlinux.panels toggle fred.clock)" = "ok"
test "$(tam-shell tamlinux.panels hide fred.clock)" = "ok"

test "$(tam-shell tamlinux-shell setBarPosition bottom)" = "bottom"
expect_area bottom
grep -Fq '"position": "bottom"' "$layout_file"

test "$(tam-shell tamlinux-shell toggleBarTransparency)" = "transparent"
grep -Fq '"transparent": true' "$layout_file"

test "$(tam-shell tamlinux-shell setBar off)" = "hidden"
test -f "$bar_off_file"
expect_area full
test "$(tam-shell tamlinux-shell toggleBar)" = "shown"
test ! -f "$bar_off_file"
expect_area bottom

# Clean teardown of tam-dock before rollback.
kill -TERM "$dock_pid"
exit_code=0
wait "$dock_pid" || exit_code=$?
dock_pid=
test "$exit_code" -eq 0
if "$binary" menu ping >/dev/null 2>&1; then
	echo 'rollback-rehearsal: tam-dock still responded after SIGTERM' >&2
	exit 1
fi
expect_area full

# 2. Rollback to Quickshell on the same tam-pane with the exact same layout.json & settings.json.
printf 'quickshell\n' > "$owner_file"
/usr/bin/python3 -IB "$host_dir/dock_start.py" > "$live/standby.log" 2>&1
grep -Fq 'standing by' "$live/standby.log"
if "$binary" menu ping >/dev/null 2>&1; then
	echo 'rollback-rehearsal: tam-dock responded while standing by after rollback' >&2
	exit 1
fi

TAMLINUX_SERVICES=menu,panels \
TAMLINUX_PANELS=audio,bluetooth,network,power \
	/usr/bin/python3 -IB "$host_dir/session_start.py" > "$live/qs.log" 2>&1 &
qs_pid=$!
wait_menu_ping

# Quickshell must honor the bottom position written by tam-dock and parse shared files cleanly.
expect_area bottom
if grep -Fq 'bar-layout-unreadable' "$live/qs.log" || grep -Fq 'settings-unreadable' "$live/qs.log"; then
	echo 'rollback-rehearsal: Quickshell failed to parse shared layout/settings' >&2
	cat "$live/qs.log" >&2
	exit 1
fi
grep -Fq 'position=bottom transparent=true' "$live/qs.log"

# Repeat menu, bar, and panel IPC checks under Quickshell.
qs_status=$(tam-menu status)
case "$qs_status" in
	*owner=tam-dock*) echo "rollback-rehearsal: expected Quickshell owner, got: $qs_status" >&2; exit 1 ;;
	"") echo "rollback-rehearsal: empty Quickshell menu status" >&2; exit 1 ;;
esac
test "$(tam-menu summon root)" = "ok"
test "$(tam-menu close)" = "ok"

test "$(tam-shell tamlinux-shell toggle tamlinux.audio)" = "ok"
test "$(tam-shell tamlinux-shell hide tamlinux.audio)" = "ok"

test "$(tam-shell tamlinux-shell setBarPosition top)" = "top"
expect_area top
grep -Fq '"position": "top"' "$layout_file"

test "$(tam-shell tamlinux-shell toggleBarTransparency)" = "opaque"
grep -Fq '"transparent": false' "$layout_file"

test "$(tam-shell tamlinux-shell setBar off)" = "hidden"
test -f "$bar_off_file"
expect_area full
test "$(tam-shell tamlinux-shell toggleBar)" = "shown"
test ! -f "$bar_off_file"
grep -Fq 'bar-hidden false' "$live/qs.log"

kill -TERM "$qs_pid"
wait "$qs_pid" 2>/dev/null || :
qs_pid=
expect_area full

# 3. Round-trip back to tam-dock: verify it reads Quickshell's updated layout.json cleanly.
printf 'tam-dock\n' > "$owner_file"
/usr/bin/python3 -IB "$host_dir/dock_start.py" > "$live/dock2.log" 2>&1 &
dock_pid=$!
wait_menu_ping
expect_area top
test "$(tam-menu ping)" = "ok"
test "$(tam-shell tamlinux.panels toggle fred.clock)" = "ok"
test "$(tam-shell tamlinux.panels hide fred.clock)" = "ok"

kill -TERM "$dock_pid"
exit_code=0
wait "$dock_pid" || exit_code=$?
dock_pid=
test "$exit_code" -eq 0
expect_area full

echo 'rollback-rehearsal: ok'
