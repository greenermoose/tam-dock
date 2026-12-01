#!/bin/sh
set -eu
binary=$(realpath "$1")
test "$("$binary" --version)" = "tam-dock $(cat VERSION)"
if "$binary" --position left; then
	echo 'invalid position was accepted' >&2
	exit 1
fi
pane=${TAM_PANE:-../tam-pane/build/tam-pane}
if [ ! -x "$pane" ]; then
	echo 'headless: skipped (tam-pane build unavailable)'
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
mkdir -p "$HOME" "$XDG_CONFIG_HOME"
input_test=${TAM_PANE_INPUT_TEST:-../tam-pane/build/tests/test_input_headless}
input_runner=${TAM_PANE_INPUT_RUNNER:-../tam-pane/tests/run-input-headless.sh}
if [ -x "$input_test" ] && [ -f "$input_runner" ]; then
	mkdir "$runtime/helpers"
	ln -s "$(realpath tests/widget-helper)" "$runtime/helpers/tam-shell"
	ln -s "$(realpath tests/widget-helper)" "$runtime/helpers/tam-pane"
	ln -s "$(realpath tests/weather-notice)" "$runtime/helpers/tam-notification-send"
	if ! TAM_DOCK_WEATHER_FIXTURE="$(realpath tests/weather-fixture)" \
	    TAM_DOCK_TIDES_FIXTURE="$(realpath tests/tides-fixture)" \
	    TAM_DOCK_WEATHER_BIN="$runtime/helpers" PATH="$runtime/helpers:$PATH" TAM_DOCK_TEST_PANE="$(realpath "$pane")" \
	    TAM_DOCK_PROMPT_PROOF=1 TAM_DOCK_WIDGET_PROOF=1 TAM_DOCK_VERSION_PROOF=1 \
	    TAM_DOCK_TEST_TIMEZONE="$(realpath tests/clock-timezone)" sh "$input_runner" "$input_test" --dock "$binary" \
	    "$(realpath tests/menu.jsonc)" "$(realpath preview/tam-pane.lua)" \
	    > "$runtime/input.log" 2>&1; then
		cat "$runtime/input.log"
		exit 1
	fi
	cat "$runtime/input.log"
	grep -Fq 'headless: dock select and input return results and cancel on both edges' \
		"$runtime/input.log"
	grep -Fq 'headless: workspaces and indicator hover on both edges' "$runtime/input.log"
	grep -Fq 'headless: dock version hover, notes and Overflow on both edges' "$runtime/input.log"
	grep -Fq 'headless: dock clock gestures and Overflow on both edges' "$runtime/input.log"
	grep -Fq 'headless: dock weather hover, gestures and Overflow on both edges' "$runtime/input.log"
	grep -Fq 'headless: dock tides hover, gestures, curve keys and Overflow on both edges' "$runtime/input.log"
else
	echo 'headless: Go input proof skipped (tam-pane input test unavailable)'
fi

mkdir -m 700 "$runtime/live"
live="$runtime/live"
printf 'tp.monitor{ output = "HEADLESS-2", scale = 1.25 }\n' > "$live/init.lua"
env -u DISPLAY -u WAYLAND_DISPLAY XDG_RUNTIME_DIR="$live" \
	WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_HEADLESS_OUTPUTS=2 \
	"$pane" -d -c "$live/init.lua" > "$live/pane.log" 2>&1 &
pid=$!
for _ in $(seq 1 50); do
	set -- "$live"/tam-pane/*.sock
	test -S "$1" && break
	sleep 0.1
done
ipc=$1
if ! test -S "$ipc"; then
	cat "$live/pane.log" >&2
	exit 1
fi
display=$(basename "$ipc" .sock)
monitors() {
	"$pane" msg -S "$ipc" monitors
}
work_area() {
	monitors | awk -F '\t' -v target="$1" -v wanted="$2" '
		$2 == "name=" target {
			for (i = 2; i <= NF; i++) {
				split($i, pair, "=")
				value[pair[1]] = pair[2]
			}
			if (wanted == "disabled") ok = !value["enabled"]
			else if (value["enabled"]) {
				inset = value["usable_y"] - value["y"]
				reserved = value["h"] - value["usable_h"]
				ok = (wanted == "top" && inset == 34 && reserved == 34) ||
				     (wanted == "bottom" && inset == 0 && reserved == 34) ||
				     (wanted == "full" && inset == 0 && reserved == 0)
			}
		}
		END { exit !ok }'
}
expect_area() {
	for _ in $(seq 1 50); do
		work_area "$1" "$2" && return
		sleep 0.1
	done
	echo "Expected $2 work area on $1" >&2
	monitors >&2
	cat "$live/dock.log" "$live/pane.log" >&2
	exit 1
}
assert_stable_area() {
	# Span more than a full reload interval.
	for _ in $(seq 1 12); do
		work_area "$1" "$2" || {
			echo "Work area changed after an invalid layout update" >&2
			exit 1
		}
		sleep 0.1
	done
}
start_dock() {
	XDG_RUNTIME_DIR="$live" WAYLAND_DISPLAY="$display" \
		TAMLINUX_OUTPUT="$1" TAMLINUX_BAR_EXCLUSIVE="$2" \
		TAMLINUX_BAR_LAYOUT="$live/layout.json" \
		"$binary" --menu tests/menu.jsonc > "$live/dock.log" 2>&1 &
	dock_pid=$!
}
stop_dock() {
	kill -TERM "$dock_pid"
	wait "$dock_pid" 2>/dev/null || :
	dock_pid=
}
printf '%s\n' '{"position":"top","layout":{"center":["fred.clock"]}}' > "$live/layout.json"
start_dock HEADLESS-2 1
expect_area HEADLESS-2 top
expect_area HEADLESS-1 full
printf '%s\n' '{"position":"bottom","layout":{"center":[{"id":"fred.clock"}]}}' > "$live/next"
mv "$live/next" "$live/layout.json"
expect_area HEADLESS-2 bottom
printf '%s\n' '{"position":"top"} trailing garbage' > "$live/layout.json"
assert_stable_area HEADLESS-2 bottom
printf '%s\n' '{"position":"top","layout":[]}' > "$live/layout.json"
assert_stable_area HEADLESS-2 bottom
rm "$live/layout.json"
assert_stable_area HEADLESS-2 bottom
printf '%s\n' '{"position":"top"}' > "$live/layout.json"
expect_area HEADLESS-2 top
flag="$HOME/.local/state/tamlinux/toggles/bar-off"
mkdir -p "$(dirname "$flag")"
touch "$flag"
expect_area HEADLESS-2 full
rm "$flag"
expect_area HEADLESS-2 top
"$pane" msg -S "$ipc" dispatch monitor disable HEADLESS-2
expect_area HEADLESS-2 disabled
sleep 1.1
kill -0 "$dock_pid"
"$pane" msg -S "$ipc" dispatch monitor enable HEADLESS-2
expect_area HEADLESS-2 top
stop_dock
expect_area HEADLESS-2 full
start_dock first 0
for _ in $(seq 1 50); do
	grep -q 'layer surface mapped: org.tamlinux.dock (layer 2, excl 0, kb 0)' "$live/pane.log" && break
	sleep 0.1
done
test "$(grep -c 'layer surface mapped: org.tamlinux.dock (layer 2, excl 0, kb 0)' "$live/pane.log")" = 1
expect_area HEADLESS-1 full
expect_area HEADLESS-2 full
stop_dock
echo 'headless: live reload, selection, visibility, output return and reservation passed'

# Exercise the preview startup hook as well as the bindings loaded by
# the seat-input harness. This compositor has its own display and socket.
kill -TERM "$pid"
wait "$pid" 2>/dev/null || :
pid=
preview="$runtime/preview"
mkdir -m 700 "$preview"
PATH="$(dirname "$binary"):$PATH" XDG_RUNTIME_DIR="$preview" \
	TAMLINUX_MENU_DEFAULT="$(realpath tests/menu.jsonc)" \
	env -u DISPLAY -u WAYLAND_DISPLAY WLR_BACKENDS=headless WLR_RENDERER=pixman \
	"$pane" -d -c "$(realpath preview/tam-pane.lua)" > "$preview/pane.log" 2>&1 &
pid=$!
for _ in $(seq 1 50); do
	set -- "$preview"/tam-pane/*.sock
	if [ -S "$1" ]; then
		display=$(basename "$1" .sock)
		if XDG_RUNTIME_DIR="$preview" WAYLAND_DISPLAY="$display" \
		    "$binary" menu toggle quick 2> "$preview/control.log"; then
			break
		fi
	fi
	sleep 0.1
done
for _ in $(seq 1 50); do
	if grep -Fq 'layer surface mapped: org.tamlinux.dock.menu (layer 3, excl -1, kb 1)' "$preview/pane.log"; then
		echo 'headless: preview startup opened Quick Launch by alias through its display socket'
		exit 0
	fi
	sleep 0.1
done
cat "$preview/pane.log" "$preview/control.log" >&2
exit 1
