PREFIX ?= $(HOME)/.local
LIBTAM_DIR ?= ../libtam
ATOM_DIR ?= ../tam-atom
LIBTAM_PREFIX ?= $(HOME)/.local
ATOM_PREFIX ?= $(HOME)/.local
LIBTAM_LIB ?= $(or $(wildcard $(LIBTAM_PREFIX)/lib/libtam.a),$(LIBTAM_DIR)/build/libtam.a)
ATOM_LIB ?= $(or $(wildcard $(ATOM_DIR)/build/libatom.a),$(ATOM_PREFIX)/lib/libatom.a)
LIBTAM_INCLUDE ?= $(if $(wildcard $(LIBTAM_PREFIX)/include/tam.h),$(LIBTAM_PREFIX)/include,$(LIBTAM_DIR)/include)
ATOM_INCLUDE ?= $(if $(filter $(ATOM_DIR)/build/libatom.a,$(ATOM_LIB)),$(ATOM_DIR)/include,$(ATOM_PREFIX)/include)
PKG_CONFIG ?= pkg-config
PKGS = gio-unix-2.0
CPPFLAGS += -I$(ATOM_INCLUDE) -I$(ATOM_DIR)/build/include -I$(LIBTAM_INCLUDE) -Isrc \
  $(shell $(PKG_CONFIG) --cflags $(PKGS)) -DDOCK_VERSION='"$(shell cat VERSION)"'
CFLAGS ?= -O2 -g
CFLAGS += -std=c17 -Wall -Wextra -Wpedantic
LDLIBS += $(ATOM_LIB) $(LIBTAM_LIB) $(shell $(PKG_CONFIG) --libs $(PKGS)) -lm

.PHONY: all test install uninstall clean
all: build/tam-dock

JSON_OBJECT = build/dock-json.o

$(JSON_OBJECT): src/dock-json.c src/dock-json.h
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $<

SOURCES = src/main.c src/dock-util.c src/bar-widgets.c src/menu-control.c src/menu-model.c src/menu-runtime.c src/menu-prompt.c src/version-widget.c src/clock-widget.c src/calendar-widget.c src/keyboard-widget.c src/keyboard-board.c src/weather-widget.c src/tides-widget.c src/agents-widget.c src/sysinfo-widget.c src/network-widget.c src/bluetooth-widget.c src/audio-widget.c src/display-widget.c src/monitor-widget.c src/tray-widget.c src/power-widget.c src/disk-speedtest-panel.c

build/tam-dock: $(SOURCES) src/dock-util.h src/bar-widgets.h src/menu-control.h src/menu-model.h src/menu-runtime.h src/menu-prompt.h src/version-widget.h src/clock-widget.h src/calendar-widget.h src/clock-private.h src/keyboard-widget.h src/keyboard-board.h src/weather-widget.h src/tides-widget.h src/agents-widget.h src/sysinfo-widget.h src/network-widget.h src/bluetooth-widget.h src/audio-widget.h src/display-widget.h src/monitor-widget.h src/tray-widget.h src/power-widget.h src/disk-speedtest-panel.h VERSION $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $(SOURCES) $(JSON_OBJECT) $(LDLIBS)

build/test-menu: tests/menu-model.c src/menu-model.c src/menu-runtime.c src/menu-model.h src/menu-runtime.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $(filter %.c,$^) $(JSON_OBJECT) $(LDLIBS)

build/test-version: tests/version-widget.c src/version-widget.c src/version-widget.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $(filter %.c,$^) $(JSON_OBJECT) $(LDLIBS)

build/test-clock: tests/clock-widget.c src/clock-widget.c src/calendar-widget.c src/dock-util.c src/clock-widget.h src/calendar-widget.h src/clock-private.h src/dock-util.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $(filter %.c,$^) $(JSON_OBJECT) $(LDLIBS)

build/test-weather: tests/weather-widget.c src/weather-widget.c src/weather-widget.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $< $(JSON_OBJECT) $(LDLIBS)

build/test-tides: tests/tides-widget.c src/tides-widget.c src/tides-widget.h src/weather-widget.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $< $(JSON_OBJECT) $(LDLIBS)

build/test-keyboard: tests/keyboard-widget.c src/keyboard-widget.c src/keyboard-widget.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $< $(JSON_OBJECT) $(LDLIBS)

build/test-keyboard-board: tests/keyboard-board.c src/keyboard-board.c src/keyboard-board.h src/dock-util.c src/dock-util.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/keyboard-board.c src/dock-util.c $(JSON_OBJECT) $(LDLIBS)

build/test-agents: tests/agents-widget.c src/agents-widget.c src/agents-widget.h src/dock-util.c src/dock-util.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/agents-widget.c src/dock-util.c $(JSON_OBJECT) $(LDLIBS)

build/test-sysinfo: tests/sysinfo-widget.c src/sysinfo-widget.c src/sysinfo-widget.h src/dock-util.c src/dock-util.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/sysinfo-widget.c src/dock-util.c $(JSON_OBJECT) $(LDLIBS)

build/test-network: tests/network-widget.c src/network-widget.c src/network-widget.h src/dock-util.c src/dock-util.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/network-widget.c src/dock-util.c $(JSON_OBJECT) $(LDLIBS)

build/test-bluetooth: tests/bluetooth-widget.c src/bluetooth-widget.c src/bluetooth-widget.h src/dock-util.c src/dock-util.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/bluetooth-widget.c src/dock-util.c $(JSON_OBJECT) $(LDLIBS)

build/test-audio: tests/audio-widget.c src/audio-widget.c src/audio-widget.h src/dock-util.c src/dock-util.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/audio-widget.c src/dock-util.c $(JSON_OBJECT) $(LDLIBS)

build/test-display: tests/display-widget.c src/display-widget.c src/display-widget.h src/dock-util.c src/dock-util.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/display-widget.c src/dock-util.c $(JSON_OBJECT) $(LDLIBS)

build/test-monitor: tests/monitor-widget.c src/monitor-widget.c src/monitor-widget.h src/dock-util.c src/dock-util.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/monitor-widget.c src/dock-util.c $(JSON_OBJECT) $(LDLIBS)

build/test-tray: tests/tray-widget.c src/tray-widget.c src/tray-widget.h src/dock-util.c src/dock-util.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/tray-widget.c src/dock-util.c $(JSON_OBJECT) $(LDLIBS)

build/test-power: tests/power-widget.c src/power-widget.c src/power-widget.h src/dock-util.c src/dock-util.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/power-widget.c src/dock-util.c $(JSON_OBJECT) $(LDLIBS)

build/test-overflow: tests/overflow-widget.c src/dock-util.c src/dock-util.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/overflow-widget.c src/dock-util.c $(JSON_OBJECT) $(LDLIBS)

build/test-disk-speedtest: tests/disk-speedtest-panel.c src/disk-speedtest-panel.c src/disk-speedtest-panel.h src/dock-util.c src/dock-util.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/disk-speedtest-panel.c src/dock-util.c $(JSON_OBJECT) $(LDLIBS)

build/test-json: tests/dock-json.c $(JSON_OBJECT) $(LIBTAM_LIB)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $^ -lm

test: all build/test-json build/test-menu build/test-version build/test-clock build/test-weather build/test-tides build/test-keyboard build/test-keyboard-board build/test-agents build/test-sysinfo build/test-network build/test-bluetooth build/test-audio build/test-display build/test-monitor build/test-tray build/test-power build/test-overflow build/test-disk-speedtest
	build/test-json
	build/test-menu
	build/test-version
	build/test-clock
	build/test-weather
	build/test-tides
	build/test-keyboard
	build/test-keyboard-board
	build/test-agents
	build/test-sysinfo
	build/test-network
	build/test-bluetooth
	build/test-audio
	build/test-display
	build/test-monitor
	build/test-tray
	build/test-power
	build/test-overflow
	build/test-disk-speedtest
	tests/prog-rows.sh build/tam-dock
	tests/smoke.sh build/tam-dock
	tests/control-routing.sh build/tam-dock
	tests/session-rehearsal.sh build/tam-dock
	tests/rollback-rehearsal.sh build/tam-dock

install: all
	install -Dm755 build/tam-dock "$(DESTDIR)$(PREFIX)/bin/tam-dock"

uninstall:
	rm -f "$(DESTDIR)$(PREFIX)/bin/tam-dock"

clean:
	rm -rf build
