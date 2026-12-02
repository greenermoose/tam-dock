#!/bin/sh
set -eu

pane=${TAM_PANE:-../tam-pane/build/tam-pane}
if [ ! -x "$pane" ]; then
	echo 'clipboard: skipped (tam-pane build unavailable)'
	exit 0
fi

runtime=$(mktemp -d)
cleanup() {
	for pid in "${watcher:-}" "${compositor:-}"; do
		[ -n "$pid" ] || continue
		kill "$pid" 2>/dev/null || :
		wait "$pid" 2>/dev/null || :
	done
	rm -rf "$runtime"
}
trap cleanup EXIT
unset DISPLAY WAYLAND_DISPLAY WAYLAND_SOCKET TAM_PANE_SOCKET
export XDG_RUNTIME_DIR="$runtime" HOME="$runtime"
printf '%s\n' 'tp.monitor{ output = "HEADLESS-1", scale = 1 }' > "$runtime/pane.lua"
WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_HEADLESS_OUTPUTS=1 \
	"$pane" -c "$runtime/pane.lua" > "$runtime/compositor.log" 2>&1 &
compositor=$!
i=0
while [ "$i" -lt 100 ]; do
	for socket in "$runtime"/wayland-*; do
		if [ -S "$socket" ]; then
			export WAYLAND_DISPLAY="${socket##*/}"
			break 2
		fi
	done
	i=$((i + 1))
	sleep 0.05
done
if [ -z "${WAYLAND_DISPLAY:-}" ]; then
	cat "$runtime/compositor.log" >&2
	exit 1
fi

timeout 5 build/tam-copy 'ordinary text'
[ "$(timeout 5 build/tam-paste -n -t text)" = 'ordinary text' ]
printf 'primary\n' | timeout 5 build/wl-copy -p --trim-newline
[ "$(timeout 5 build/wl-paste -p -n)" = 'primary' ]
[ "$(timeout 5 build/tam-paste -n)" = 'ordinary text' ]

# Larger than a pipe buffer, includes zero bytes, and must not gain a newline.
printf '\211PNG\r\n\032\n' > "$runtime/image"
dd if=/dev/zero bs=4096 count=128 >> "$runtime/image" 2>/dev/null
timeout 5 build/tam-copy --type image/png < "$runtime/image"
[ "$(timeout 5 build/tam-paste --list-types)" = 'image/png' ]
timeout 5 build/tam-paste > "$runtime/pasted"
cmp "$runtime/image" "$runtime/pasted"

timeout 5 build/tam-copy --sensitive 'private clipboard'
[ "$(timeout 5 build/tam-paste -n)" = 'private clipboard' ]
timeout 10 build/tam-paste --watch sh -c '
	printf "%s:" "$CLIPBOARD_STATE" > "$1.tmp"
	cat >> "$1.tmp"
	mv "$1.tmp" "$1"
' watch "$runtime/event" &
watcher=$!
i=0
while [ ! -f "$runtime/event" ] && [ "$i" -lt 100 ]; do
	i=$((i + 1))
	sleep 0.05
done
[ "$(cat "$runtime/event")" = 'sensitive:' ]

timeout 5 build/tam-copy --clear
if timeout 5 build/tam-paste > "$runtime/empty"; then
	echo 'clipboard: expected empty clipboard after clear' >&2
	exit 1
fi
[ ! -s "$runtime/empty" ]
[ "$(timeout 5 build/tam-paste -p -n)" = 'primary' ]
echo 'clipboard: text, primary, binary, compatibility, sensitive data, and clear passed'
