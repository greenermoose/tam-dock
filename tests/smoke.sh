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
trap 'rm -rf "$runtime"' EXIT
for edge in top bottom; do
	cat > "$runtime/run.sh" <<RUN
#!/bin/sh
"$binary" --position "$edge" --smoke --menu tests/menu.jsonc
echo \$? > "$runtime/status"
RUN
	chmod +x "$runtime/run.sh"
	env -u DISPLAY -u WAYLAND_DISPLAY XDG_RUNTIME_DIR="$runtime" \
		WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_HEADLESS_OUTPUTS=2 \
		"$pane" -d -c /dev/null -s "$runtime/run.sh" > "$runtime/log" 2>&1 &
	pid=$!
	for _ in $(seq 1 50); do
		test ! -s "$runtime/status" || break
		sleep 0.1
	done
	kill -TERM "$pid" 2>/dev/null || :
	wait "$pid" || :
	if ! test -f "$runtime/status" || ! test "$(cat "$runtime/status")" = 0 ||
	   ! test "$(grep -c 'layer surface mapped: org.tamlinux.dock (layer 2, excl 34, kb 0)' "$runtime/log")" = 2 ||
	   ! grep -q 'layer surface mapped: org.tamlinux.dock-menu (layer 3, excl 0, kb 1)' "$runtime/log"; then
		cat "$runtime/log" >&2
		exit 1
	fi
	rm -f "$runtime/status"
	echo "headless: $edge dock mapped on both outputs and menu on the first"
done
