LUAJIT ?= luajit
PREFIX ?= $(HOME)/.local
LIBTAM_DIR ?= ../libtam
ATOM_DIR ?= ../tam-atom
LIBTAM_PREFIX ?= $(HOME)/.local
ATOM_PREFIX ?= $(HOME)/.local
LIBTAM_LIB ?= $(if $(wildcard $(LIBTAM_PREFIX)/lib/libtam-dbus.a),$(LIBTAM_PREFIX)/lib/libtam.a,$(LIBTAM_DIR)/build/libtam.a)
ATOM_LIB ?= $(or $(wildcard $(ATOM_DIR)/build/libatom.a),$(ATOM_PREFIX)/lib/libatom.a)
LIBTAM_INCLUDE ?= $(if $(filter $(LIBTAM_DIR)/build/libtam.a,$(LIBTAM_LIB)),$(LIBTAM_DIR)/include,$(LIBTAM_PREFIX)/include)
ATOM_INCLUDE ?= $(if $(filter $(ATOM_DIR)/build/libatom.a,$(ATOM_LIB)),$(ATOM_DIR)/include,$(ATOM_PREFIX)/include)
PKG_CONFIG ?= pkg-config
LIBTAM_DBUS_LIB ?= $(if $(filter $(LIBTAM_DIR)/build/libtam.a,$(LIBTAM_LIB)),$(LIBTAM_DIR)/build/libtam-dbus.a,$(LIBTAM_PREFIX)/lib/libtam-dbus.a)
PKGS = gio-unix-2.0 gdk-pixbuf-2.0 dbus-1 wayland-client
CPPFLAGS += -I$(ATOM_INCLUDE) -I$(ATOM_DIR)/build/include -I$(LIBTAM_INCLUDE) -Isrc -Ibuild/clipboard \
  $(shell $(PKG_CONFIG) --cflags $(PKGS)) -DDOCK_VERSION='"$(shell cat VERSION)"'
CFLAGS ?= -O2 -g
CFLAGS += -std=c17 -Wall -Wextra -Wpedantic
LDLIBS += $(ATOM_LIB) $(LIBTAM_DBUS_LIB) $(LIBTAM_LIB) $(shell $(PKG_CONFIG) --libs $(PKGS)) -lm

.PHONY: all test check-native install uninstall clean
ifeq ($(LIBTAM_DBUS_LIB),$(LIBTAM_DIR)/build/libtam-dbus.a)
$(LIBTAM_LIB):
	$(MAKE) -C $(LIBTAM_DIR) core

$(LIBTAM_DBUS_LIB): $(LIBTAM_DIR)/src/tam_dbus.c $(LIBTAM_DIR)/include/tam_dbus.h
	$(MAKE) -C $(LIBTAM_DIR) dbus
endif
.DEFAULT_GOAL := all
all: build/tam-dock clipboard

WAYLAND_SCANNER ?= wayland-scanner
WAYLAND_PROTOCOLS = $(shell $(PKG_CONFIG) --variable=pkgdatadir wayland-protocols)
CLIP_XML = $(WAYLAND_PROTOCOLS)/staging/ext-data-control/ext-data-control-v1.xml
CLIP_HEADER = build/clipboard/ext-data-control-v1-client.h
CLIP_PROTOCOL = build/clipboard/ext-data-control-v1.c
CLIP_PROGRAMS = tam-copy tam-paste wl-copy wl-paste

.PHONY: clipboard test-clipboard
clipboard: $(addprefix build/,$(CLIP_PROGRAMS))

$(CLIP_HEADER): $(CLIP_XML)
	mkdir -p $(@D)
	$(WAYLAND_SCANNER) client-header $< $@

$(CLIP_PROTOCOL): $(CLIP_XML)
	mkdir -p $(@D)
	$(WAYLAND_SCANNER) private-code $< $@

build/tam-copy: src/clipboard.c $(CLIP_HEADER) $(CLIP_PROTOCOL) VERSION
	$(CC) $(CFLAGS) $(LDFLAGS) -Ibuild/clipboard \
	  -DDOCK_VERSION='"$(shell cat VERSION)"' \
	  $(shell $(PKG_CONFIG) --cflags wayland-client) \
	  -o $@ $(filter %.c,$^) $(shell $(PKG_CONFIG) --libs wayland-client)

build/tam-paste build/wl-copy build/wl-paste: build/tam-copy
	ln -sf tam-copy $@

test-clipboard: clipboard
	$(LUAJIT) tests/clipboard.lua

JSON_OBJECT = build/dock-json.o

$(JSON_OBJECT): src/dock-json.c src/dock-json.h
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $<

SOURCES = src/forecast-io.c src/dock-data.c src/dock-bus.c src/network-bus.c src/power-profiles.c src/main.c src/dock-util.c src/bar-widgets.c src/menu-control.c src/menu-model.c src/menu-runtime.c src/menu-prompt.c src/version-widget.c src/clock-widget.c src/calendar-widget.c src/keyboard-widget.c src/keyboard-board.c src/weather-widget.c src/tides-widget.c src/agents-widget.c src/sysinfo-widget.c src/network-widget.c src/bluetooth-widget.c src/audio-widget.c src/display-widget.c src/monitor-widget.c src/tray-widget.c src/power-widget.c src/disk-speedtest-panel.c src/clipboard-history.c src/clipboard-panel.c

build/tam-dock: $(SOURCES) $(CLIP_HEADER) $(CLIP_PROTOCOL) src/forecast-io.h src/dock-util.h src/dock-data.h src/bar-widgets.h src/menu-control.h src/menu-model.h src/menu-runtime.h src/menu-prompt.h src/version-widget.h src/clock-widget.h src/calendar-widget.h src/clock-private.h src/keyboard-widget.h src/keyboard-board.h src/weather-widget.h src/tides-widget.h src/agents-widget.h src/sysinfo-widget.h src/network-widget.h src/bluetooth-widget.h src/audio-widget.h src/display-widget.h src/monitor-widget.h src/tray-widget.h src/power-widget.h src/disk-speedtest-panel.h src/clipboard-history.h src/clipboard-panel.h VERSION src/dock-bus.h src/network-bus.h src/power-profiles.h $(ATOM_LIB) $(LIBTAM_DBUS_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $(SOURCES) $(CLIP_PROTOCOL) $(JSON_OBJECT) $(LDLIBS)

build/test-menu: tests/menu-model.c src/menu-model.c src/menu-runtime.c src/menu-model.h src/menu-runtime.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $(filter %.c,$^) $(JSON_OBJECT) $(LDLIBS)

build/test-version: tests/version-widget.c src/version-widget.c src/version-widget.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $(filter %.c,$^) $(JSON_OBJECT) $(LDLIBS)

build/test-clock: tests/clock-widget.c src/clock-widget.c src/calendar-widget.c src/dock-util.c src/dock-data.c src/dock-data.h src/clock-widget.h src/calendar-widget.h src/clock-private.h src/dock-util.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $(filter %.c,$^) $(JSON_OBJECT) $(LDLIBS)

build/test-weather: tests/weather-widget.c src/weather-widget.c src/weather-widget.h src/forecast-io.c src/forecast-io.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $< src/forecast-io.c $(JSON_OBJECT) $(LDLIBS)

build/test-tides: tests/tides-widget.c src/tides-widget.c src/tides-widget.h src/weather-widget.h src/forecast-io.c src/forecast-io.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $< src/forecast-io.c $(JSON_OBJECT) $(LDLIBS)

build/test-keyboard: tests/keyboard-widget.c src/keyboard-widget.c src/keyboard-widget.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $< $(JSON_OBJECT) $(LDLIBS)

build/test-keyboard-board: tests/keyboard-board.c src/keyboard-board.c src/keyboard-board.h src/dock-util.c src/dock-data.c src/dock-data.h src/dock-util.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/keyboard-board.c src/dock-util.c src/dock-data.c $(JSON_OBJECT) $(LDLIBS)

build/test-agents: tests/agents-widget.c src/agents-widget.c src/agents-widget.h src/dock-util.c src/dock-data.c src/dock-data.h src/dock-util.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/agents-widget.c src/dock-util.c src/dock-data.c $(JSON_OBJECT) $(LDLIBS)

build/test-sysinfo: tests/sysinfo-widget.c src/dock-bus.c src/dock-bus.h src/power-profiles.c src/power-profiles.h $(LIBTAM_DBUS_LIB) src/sysinfo-widget.c src/sysinfo-widget.h src/dock-util.c src/dock-data.c src/dock-data.h src/dock-util.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/sysinfo-widget.c src/dock-util.c src/dock-data.c src/dock-bus.c src/power-profiles.c $(JSON_OBJECT) $(LDLIBS)

build/test-network: tests/network-widget.c src/dock-bus.c src/dock-bus.h src/network-bus.c src/network-bus.h $(LIBTAM_DBUS_LIB) src/network-widget.c src/network-widget.h src/dock-util.c src/dock-data.c src/dock-data.h src/dock-util.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/network-widget.c src/dock-util.c src/dock-data.c src/dock-bus.c src/network-bus.c $(JSON_OBJECT) $(LDLIBS)

build/test-bluetooth: tests/bluetooth-widget.c src/dock-bus.c src/dock-bus.h $(LIBTAM_DBUS_LIB) src/bluetooth-widget.c src/bluetooth-widget.h src/dock-util.c src/dock-data.c src/dock-data.h src/dock-util.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/bluetooth-widget.c src/dock-util.c src/dock-data.c src/dock-bus.c $(JSON_OBJECT) $(LDLIBS)

build/test-audio: tests/audio-widget.c src/audio-widget.c src/audio-widget.h src/dock-util.c src/dock-data.c src/dock-data.h src/dock-util.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/audio-widget.c src/dock-util.c src/dock-data.c $(JSON_OBJECT) $(LDLIBS)

build/test-display: tests/display-widget.c src/display-widget.c src/display-widget.h src/dock-util.c src/dock-data.c src/dock-data.h src/dock-util.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/display-widget.c src/dock-util.c src/dock-data.c $(JSON_OBJECT) $(LDLIBS)

build/test-monitor: tests/monitor-widget.c src/monitor-widget.c src/monitor-widget.h src/dock-util.c src/dock-data.c src/dock-data.h src/dock-util.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/monitor-widget.c src/dock-util.c src/dock-data.c $(JSON_OBJECT) $(LDLIBS)

build/test-tray: tests/tray-widget.c src/dock-bus.c src/dock-bus.h $(LIBTAM_DBUS_LIB) src/tray-widget.c src/tray-widget.h src/dock-util.c src/dock-data.c src/dock-data.h src/dock-util.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/tray-widget.c src/dock-util.c src/dock-data.c src/dock-bus.c $(JSON_OBJECT) $(LDLIBS)

build/test-power: tests/power-widget.c src/dock-bus.c src/dock-bus.h src/power-profiles.c src/power-profiles.h $(LIBTAM_DBUS_LIB) src/power-widget.c src/power-widget.h src/dock-util.c src/dock-data.c src/dock-data.h src/dock-util.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/power-widget.c src/dock-util.c src/dock-data.c src/dock-bus.c src/power-profiles.c $(JSON_OBJECT) $(LDLIBS)

build/test-overflow: tests/overflow-widget.c src/dock-util.c src/dock-data.c src/dock-data.h src/dock-util.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/overflow-widget.c src/dock-util.c src/dock-data.c $(JSON_OBJECT) $(LDLIBS)

build/test-disk-speedtest: tests/disk-speedtest-panel.c src/disk-speedtest-panel.c src/disk-speedtest-panel.h src/dock-util.c src/dock-data.c src/dock-data.h src/dock-util.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/disk-speedtest-panel.c src/dock-util.c src/dock-data.c $(JSON_OBJECT) $(LDLIBS)

build/test-clipboard-history: tests/clipboard-history.c src/clipboard-history.c src/clipboard-history.h $(CLIP_HEADER) $(CLIP_PROTOCOL) src/dock-util.c src/dock-data.c src/dock-data.h src/dock-util.h $(ATOM_LIB) $(LIBTAM_LIB) $(JSON_OBJECT)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/clipboard-history.c src/clipboard-history.c $(CLIP_PROTOCOL) src/dock-util.c src/dock-data.c $(JSON_OBJECT) $(LDLIBS)

build/test-json: tests/dock-json.c $(JSON_OBJECT) $(LIBTAM_LIB)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $^ -lm

NATIVE_OBJECTS = $(addprefix build/native/,dock-bus.o dock-data.o dock-util.o \
  bluetooth-widget.o network-bus.o network-widget.o power-profiles.o \
  power-widget.o sysinfo-widget.o tray-widget.o)

build/native/%.o: src/%.c $(wildcard src/*.h)
	mkdir -p build/native
	$(CC) $(CFLAGS) -I$(ATOM_INCLUDE) -I$(ATOM_DIR)/build/include -I$(LIBTAM_INCLUDE) \
		$(shell $(PKG_CONFIG) --cflags dbus-1) -c -o $@ $<

check-native: $(NATIVE_OBJECTS)
	@symbols=$$(nm -u $(NATIVE_OBJECTS)) && ! printf '%s\n' "$$symbols" | grep -E ' U g_(lib|io|dbus|[[:alnum:]_]+)$$'

build/test-native-device-bus: tests/native-device-bus.c $(NATIVE_OBJECTS) $(JSON_OBJECT) $(ATOM_LIB) $(LIBTAM_DBUS_LIB) $(LIBTAM_LIB)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $< $(NATIVE_OBJECTS) $(JSON_OBJECT) \
		$(ATOM_LIB) $(LIBTAM_DBUS_LIB) $(LIBTAM_LIB) $(shell $(PKG_CONFIG) --libs dbus-1) -lm

test: all test-clipboard check-native build/test-native-device-bus build/test-json build/test-menu build/test-version build/test-clock build/test-weather build/test-tides build/test-keyboard build/test-keyboard-board build/test-agents build/test-sysinfo build/test-network build/test-bluetooth build/test-audio build/test-display build/test-monitor build/test-tray build/test-power build/test-overflow build/test-disk-speedtest build/test-clipboard-history
	TAM_NATIVE_TEST_SYSINFO=$(abspath tests/sysinfo-fixture) $(LUAJIT) tests/run-native.lua --bus
	$(LUAJIT) tests/run-native.lua build/test-json build/test-menu build/test-version build/test-clock build/test-weather build/test-tides build/test-keyboard build/test-keyboard-board build/test-agents build/test-sysinfo build/test-network build/test-bluetooth build/test-audio build/test-display build/test-monitor build/test-tray build/test-power build/test-overflow build/test-disk-speedtest build/test-clipboard-history
	$(LUAJIT) tests/clipboard-panel.lua
	$(LUAJIT) tests/prog-rows.lua build/tam-dock
	$(LUAJIT) tests/smoke.lua build/tam-dock
	$(LUAJIT) tests/control-routing.lua build/tam-dock
	$(LUAJIT) tests/rehearse.lua session build/tam-dock

.PHONY: test-legacy-rollback
test-legacy-rollback: build/tam-dock
	@test -n "$(LEGACY_PREFIX)" || { echo "Set LEGACY_PREFIX to a Quickshell-era payload" >&2; exit 1; }
	$(LUAJIT) tests/rehearse.lua rollback build/tam-dock "$(LEGACY_PREFIX)"

install: all
	install -Dm644 data/dock-layout.json "$(DESTDIR)$(PREFIX)/share/tamlinux/shell/host/dock-layout.json"
	install -Dm755 build/tam-dock "$(DESTDIR)$(PREFIX)/bin/tam-dock"
	for name in $(CLIP_PROGRAMS); do \
	  install -Dm755 build/tam-copy "$(DESTDIR)$(PREFIX)/bin/$$name" || exit; \
	done

uninstall:
	rm -f "$(DESTDIR)$(PREFIX)/share/tamlinux/shell/host/dock-layout.json"
	rm -f "$(DESTDIR)$(PREFIX)/bin/tam-dock" $(addprefix "$(DESTDIR)$(PREFIX)/bin/",$(CLIP_PROGRAMS))

clean:
	rm -rf build
