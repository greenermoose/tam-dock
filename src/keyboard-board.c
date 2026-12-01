/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "keyboard-board.h"
#include "dock-util.h"

#include <ctype.h>
#include <glib.h>
#include <json-c/json.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <tam.h>

enum {
	KB_UNIT = 38,
	KB_GUTTER = 3,
	KB_LED_POLL_MS = 500,
	KB_IPC_LIMIT = 262144,
	KB_MAX_BINDS = 512,
	KB_MAX_CELLS = 200,
	KB_MAX_ACTIONS = 4
};

struct kb_device {
	char name[128];
	char short_name[128];
	char bus[8];
	char bus_label[24];
	char vendor[16];
	char product[16];
	char handlers[128];
	int key_count;
	int event_idx;
	bool has_leds;
};

struct kb_cell {
	char id[32];
	char label[24];
	char secondary[24];
	char led[24];
	int code; /* Linux evdev keycode, or -1 for firmware-local/LED */
	int extra_codes[KB_MAX_ACTIONS];
	int extra_count;
	double x, y, w, h;
	bool is_led;
	bool is_dead;
};

struct kb_bind {
	char mods[64];
	char key[48];
	char chord[128];
	char action[128];
	char desc[160];
	int evdev; /* -1 if non-key or unmapped */
	bool on_board;
};

struct kb_board {
	char layout_id[64];
	char layout_name[128];
	char match_kind[32];
	bool exact;
	double width_units;
	double height_units;
	struct kb_cell cells[KB_MAX_CELLS];
	size_t cell_count;
};

struct kb_panel_view {
	atom_widget *root;
	atom_widget *win;
	atom_widget *canvas;
	atom_widget *status_label;
	atom_widget *search_entry;
	atom_widget *capture_toggle;
	atom_widget *capture_hint;
	atom_widget *results_host;
	atom_widget *results_box;
	atom_widget *orphan_btn;
	atom_widget *orphan_host;
	atom_widget *orphan_box;
	void (*close_cb)(void);
	int led_timer;
	bool caps_on;
	bool num_on;
	bool capture_on;
	bool orphans_open;
	bool held[512];
	int hover_idx;
	int selected_idx;
	int pressed_code;
	double last_unit;
	char query[128];
};

static struct kb_device cur_dev;
static bool has_dev;
static struct kb_board cur_board;
static struct kb_bind binds[KB_MAX_BINDS];
static size_t bind_count;
static bool binds_loaded;
static tam_exec_proc_t *binds_job;
static struct kb_panel_view *open_panel;
static char *cached_tooltip;

/* ---------- text & device helpers ---------- */

static char *read_trim(const char *path)
{
	g_autofree char *raw = NULL;
	if (!path || !g_file_get_contents(path, &raw, NULL, NULL) || !raw)
		return NULL;
	g_strstrip(raw);
	return g_steal_pointer(&raw);
}

static bool is_noise_name(const char *name)
{
	if (!name || !*name)
		return true;
	g_autofree char *low = g_ascii_strdown(name, -1);
	static const char *const noise[] = {
		"virtual", "fcitx", "power button", "video bus", "sleep button",
		"at raw set", "consumer control", "system control", NULL
	};
	for (size_t i = 0; noise[i]; i++)
		if (strstr(low, noise[i]))
			return true;
	return false;
}

static int count_hex_bits(const char *s)
{
	static const int lut[16] = { 0,1,1,2,1,2,2,3,1,2,2,3,2,3,3,4 };
	int n = 0;
	for (; s && *s; s++) {
		char c = *s;
		if (c >= '0' && c <= '9')
			n += lut[c - '0'];
		else if (c >= 'a' && c <= 'f')
			n += lut[10 + (c - 'a')];
		else if (c >= 'A' && c <= 'F')
			n += lut[10 + (c - 'A')];
	}
	return n;
}

static const char *bus_label_for(const char *bus)
{
	if (!strcmp(bus, "0001")) return "PCI";
	if (!strcmp(bus, "0003")) return "USB";
	if (!strcmp(bus, "0005")) return "Bluetooth";
	if (!strcmp(bus, "0010")) return "ISA";
	if (!strcmp(bus, "0011")) return "PS/2";
	if (!strcmp(bus, "0018")) return "I2C";
	if (!strcmp(bus, "0019")) return "Host";
	return bus;
}

static void make_short_name(const char *name, char out[128])
{
	g_auto(GStrv) words = g_strsplit(name ? name : "", " ", -1);
	GString *s = g_string_new(NULL);
	for (size_t i = 0; words[i]; i++) {
		const char *w = words[i];
		if (!*w)
			continue;
		if (!g_ascii_strcasecmp(w, "USB") ||
		    !g_ascii_strcasecmp(w, "Keyboard") ||
		    !g_ascii_strcasecmp(w, "LiteOn"))
			continue;
		if (s->len)
			g_string_append_c(s, ' ');
		g_string_append(s, w);
	}
	if (s->len)
		g_strlcpy(out, s->str, 128);
	else
		g_strlcpy(out, name ? name : "Keyboard", 128);
	g_string_free(s, true);
}

static bool parse_proc_devices(const char *text, struct kb_device *best)
{
	if (!text)
		return false;
	bool found = false;
	struct kb_device cur;
	memset(&cur, 0, sizeof(cur));
	cur.event_idx = -1;
	bool has_id = false, has_name = false, has_kbd = false, has_key = false;

	g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
	for (size_t i = 0; ; i++) {
		const char *line = lines[i];
		bool end = !line || !*line;
		if (end) {
			if (has_id && has_name && has_kbd && has_key &&
			    !is_noise_name(cur.name)) {
				if (!found || cur.key_count > best->key_count) {
					*best = cur;
					found = true;
				}
			}
			memset(&cur, 0, sizeof(cur));
			cur.event_idx = -1;
			has_id = has_name = has_kbd = has_key = false;
			if (!line)
				break;
			continue;
		}
		if (g_str_has_prefix(line, "I: ")) {
			char b[16] = "", v[16] = "", p[16] = "";
			if (sscanf(line, "I: Bus=%15s Vendor=%15s Product=%15s", b, v, p) == 3) {
				g_autofree char *bl = g_ascii_strdown(b, -1);
				g_autofree char *vl = g_ascii_strdown(v, -1);
				g_autofree char *pl = g_ascii_strdown(p, -1);
				g_strlcpy(cur.bus, bl, sizeof(cur.bus));
				g_strlcpy(cur.bus_label, bus_label_for(bl), sizeof(cur.bus_label));
				g_strlcpy(cur.vendor, vl, sizeof(cur.vendor));
				g_strlcpy(cur.product, pl, sizeof(cur.product));
				has_id = true;
			}
		} else if (g_str_has_prefix(line, "N: Name=\"")) {
			const char *s = line + 9;
			const char *e = strrchr(s, '"');
			if (e && e > s) {
				size_t n = MIN((size_t)(e - s), sizeof(cur.name) - 1);
				memcpy(cur.name, s, n);
				cur.name[n] = '\0';
				make_short_name(cur.name, cur.short_name);
				has_name = true;
			}
		} else if (g_str_has_prefix(line, "H: Handlers=")) {
			const char *h = line + 12;
			g_strlcpy(cur.handlers, h, sizeof(cur.handlers));
			has_kbd = strstr(h, "kbd") != NULL;
			cur.has_leds = strstr(h, "leds") != NULL;
			const char *ev = strstr(h, "event");
			if (ev && g_ascii_isdigit(ev[5]))
				cur.event_idx = (int)strtol(ev + 5, NULL, 10);
		} else if (g_str_has_prefix(line, "B: KEY=")) {
			cur.key_count = count_hex_bits(line + 7);
			has_key = true;
		}
	}
	return found;
}

static void detect_device(void)
{
	g_autofree char *raw = NULL;
	const char *override = g_getenv("TAMLINUX_KEYBOARD_DEVICES");
	const char *path = (override && *override) ? override : "/proc/bus/input/devices";
	if (g_file_get_contents(path, &raw, NULL, NULL) && raw)
		has_dev = parse_proc_devices(raw, &cur_dev);
	else
		has_dev = false;
	g_free(cached_tooltip);
	if (has_dev)
		cached_tooltip = g_strdup_printf("%s - %s\n\nfred.keyboard v%s",
			cur_dev.short_name, cur_dev.bus_label, KEYBOARD_BOARD_VERSION);
	else
		cached_tooltip = g_strdup_printf("Keyboard explorer\n\nfred.keyboard v%s",
			KEYBOARD_BOARD_VERSION);
}

static bool read_led(int event_idx, const char *led_name)
{
	if (event_idx < 0 || !led_name)
		return false;
	g_autofree char *path = g_strdup_printf("/sys/class/leds/input%d::%s/brightness",
		event_idx, led_name);
	g_autofree char *val = read_trim(path);
	return val && strtol(val, NULL, 10) > 0;
}

/* ---------- layout directory & JSON loading ---------- */

static char *find_layouts_dir(void)
{
	const char *env = g_getenv("TAMLINUX_KEYBOARD_LAYOUTS");
	if (env && *env && g_file_test(env, G_FILE_TEST_IS_DIR))
		return g_strdup(env);
	g_autofree char *idx = dock_plugin_helper("fred.keyboard", "layouts/index.json");
	if (idx)
		return g_path_get_dirname(idx);
	static const char *const fallbacks[] = {
		"/usr/lib/tamlinux/current/share/tamlinux/plugins/fred.keyboard/layouts",
		"../tamlinux/src/desktop/plugins/fred.keyboard/layouts",
		"/home/fred/Code/tamlinux/tamlinux/src/desktop/plugins/fred.keyboard/layouts",
		NULL
	};
	for (size_t i = 0; fallbacks[i]; i++)
		if (g_file_test(fallbacks[i], G_FILE_TEST_IS_DIR))
			return g_strdup(fallbacks[i]);
	return NULL;
}

static bool load_board_json(const char *path, struct kb_board *board, bool exact, const char *match_kind)
{
	g_autofree char *raw = NULL;
	gsize len = 0;
	if (!path || !g_file_get_contents(path, &raw, &len, NULL) || !raw)
		return false;
	json_object *doc = dock_json_parse_strict(raw, len, json_type_object);
	if (!doc)
		return false;
	memset(board, 0, sizeof(*board));
	g_strlcpy(board->layout_id, dock_json_str(doc, "id", "pc104"), sizeof(board->layout_id));
	g_strlcpy(board->layout_name, dock_json_str(doc, "name", board->layout_id), sizeof(board->layout_name));
	g_strlcpy(board->match_kind, match_kind ? match_kind : "fallback", sizeof(board->match_kind));
	board->exact = exact;

	json_object *rows = dock_json_member(doc, "rows");
	json_object *row_heights = dock_json_member(doc, "rowHeights");
	json_object *row_gaps = dock_json_member(doc, "rowGaps");
	if (!json_object_is_type(rows, json_type_array)) {
		json_object_put(doc);
		return false;
	}
	double y_cursor = 0.0;
	size_t nrows = json_object_array_length(rows);
	for (size_t r = 0; r < nrows; r++) {
		json_object *row = json_object_array_get_idx(rows, r);
		if (!json_object_is_type(row, json_type_array))
			continue;
		double row_h = 1.0;
		if (json_object_is_type(row_heights, json_type_array) &&
		    r < json_object_array_length(row_heights)) {
			double v = json_object_get_double(json_object_array_get_idx(row_heights, r));
			if (v > 0)
				row_h = v;
		}
		double gap_after = 0.0;
		if (json_object_is_type(row_gaps, json_type_array) &&
		    r < json_object_array_length(row_gaps))
			gap_after = json_object_get_double(json_object_array_get_idx(row_gaps, r));

		double x = 0.0;
		size_t ncols = json_object_array_length(row);
		for (size_t c = 0; c < ncols && board->cell_count < KB_MAX_CELLS; c++) {
			json_object *cj = json_object_array_get_idx(row, c);
			if (!json_object_is_type(cj, json_type_object))
				continue;
			json_object *xj = dock_json_member(cj, "x");
			if (xj)
				x = json_object_get_double(xj);
			else
				x += dock_json_num(cj, "gap", 0.0);
			double w = dock_json_num(cj, "w", 1.0);
			if (w <= 0)
				w = 1.0;
			double h = dock_json_num(cj, "h", row_h);
			if (h <= 0)
				h = row_h;
			double y_off = dock_json_num(cj, "y", 0.0);

			struct kb_cell *cell = &board->cells[board->cell_count++];
			memset(cell, 0, sizeof(*cell));
			g_strlcpy(cell->id, dock_json_str(cj, "id", ""), sizeof(cell->id));
			const char *lbl = dock_json_str(cj, "label", NULL);
			g_strlcpy(cell->label, lbl ? lbl : cell->id, sizeof(cell->label));
			g_strlcpy(cell->secondary, dock_json_str(cj, "secondaryLabel", ""), sizeof(cell->secondary));
			g_strlcpy(cell->led, dock_json_str(cj, "led", ""), sizeof(cell->led));
			cell->is_led = cell->led[0] != '\0';
			json_object *code_j = dock_json_member(cj, "code");
			if (code_j && (json_object_is_type(code_j, json_type_int) ||
			    json_object_is_type(code_j, json_type_double)))
				cell->code = json_object_get_int(code_j);
			else
				cell->code = -1;
			cell->is_dead = !cell->is_led && cell->code < 0;

			json_object *acts = dock_json_member(cj, "actions");
			if (json_object_is_type(acts, json_type_array)) {
				size_t na = json_object_array_length(acts);
				for (size_t a = 0; a < na && cell->extra_count < KB_MAX_ACTIONS; a++) {
					json_object *aj = json_object_array_get_idx(acts, a);
					json_object *ac = dock_json_member(aj, "code");
					if (ac && json_object_is_type(ac, json_type_int))
						cell->extra_codes[cell->extra_count++] = json_object_get_int(ac);
				}
			}

			cell->x = x;
			cell->y = y_cursor + y_off;
			cell->w = w;
			cell->h = h;
			x += w;
			if (x > board->width_units)
				board->width_units = x;
			if (cell->y + cell->h > board->height_units)
				board->height_units = cell->y + cell->h;
		}
		y_cursor += row_h + gap_after;
		if (y_cursor > board->height_units)
			board->height_units = y_cursor;
	}
	json_object_put(doc);
	return board->cell_count > 0;
}

static bool resolve_and_load_board(struct kb_board *board)
{
	g_autofree char *dir = find_layouts_dir();
	if (!dir)
		return false;
	g_autofree char *idx_path = g_build_filename(dir, "index.json", NULL);
	g_autofree char *raw = NULL;
	gsize len = 0;
	if (!g_file_get_contents(idx_path, &raw, &len, NULL) || !raw) {
		g_autofree char *fb = g_build_filename(dir, "pc104-standin.json", NULL);
		return load_board_json(fb, board, false, "fallback");
	}
	json_object *reg = dock_json_parse_strict(raw, len, json_type_object);
	json_object *entries = dock_json_member(reg, "layouts");
	const char *chosen_file = NULL;
	const char *match_kind = "fallback";
	bool exact = false;

	g_autofree char *sys_vendor = read_trim("/sys/class/dmi/id/sys_vendor");
	g_autofree char *sys_sku = read_trim("/sys/class/dmi/id/product_sku");

	if (has_dev && json_object_is_type(entries, json_type_array)) {
		size_t n = json_object_array_length(entries);
		/* 1. USB vendor:product */
		for (size_t i = 0; i < n && !chosen_file; i++) {
			json_object *e = json_object_array_get_idx(entries, i);
			json_object *m = dock_json_member(e, "match");
			const char *v = dock_json_str(m, "vendor", "");
			const char *p = dock_json_str(m, "product", "");
			if (*v && *p && !g_ascii_strcasecmp(v, cur_dev.vendor) &&
			    !g_ascii_strcasecmp(p, cur_dev.product)) {
				chosen_file = dock_json_str(e, "file", NULL);
				match_kind = "usb-id";
				exact = true;
			}
		}
		/* 2. Laptop system SKU + bus + name */
		for (size_t i = 0; i < n && !chosen_file; i++) {
			json_object *e = json_object_array_get_idx(entries, i);
			json_object *m = dock_json_member(e, "match");
			const char *sv = dock_json_str(m, "systemVendor", "");
			const char *ss = dock_json_str(m, "systemSku", "");
			const char *mb = dock_json_str(m, "bus", "");
			const char *np = dock_json_str(m, "namePattern", "");
			if (*sv && *ss && *mb && *np && sys_vendor && sys_sku &&
			    !g_ascii_strcasecmp(sv, sys_vendor) &&
			    !g_ascii_strcasecmp(ss, sys_sku) &&
			    !g_ascii_strcasecmp(mb, cur_dev.bus) &&
			    !g_ascii_strcasecmp(np, cur_dev.name)) {
				chosen_file = dock_json_str(e, "file", NULL);
				match_kind = "system-sku";
				exact = true;
			}
		}
		/* 3. Name pattern */
		g_autofree char *low_name = g_ascii_strdown(cur_dev.name, -1);
		for (size_t i = 0; i < n && !chosen_file; i++) {
			json_object *e = json_object_array_get_idx(entries, i);
			json_object *m = dock_json_member(e, "match");
			const char *ss = dock_json_str(m, "systemSku", "");
			const char *np = dock_json_str(m, "namePattern", "");
			if (!*ss && *np) {
				g_autofree char *low_np = g_ascii_strdown(np, -1);
				if (strstr(low_name, low_np)) {
					chosen_file = dock_json_str(e, "file", NULL);
					match_kind = "name-pattern";
					exact = true;
				}
			}
		}
	}

	g_autofree char *file_path = g_build_filename(dir,
		chosen_file ? chosen_file : "pc104-standin.json", NULL);
	bool ok = load_board_json(file_path, board, exact, match_kind);
	json_object_put(reg);
	return ok;
}

/* ---------- keysym -> evdev mapping & bind parsing ---------- */

static int keysym_to_evdev(const char *key)
{
	if (!key || !*key)
		return -1;
	if (g_str_has_prefix(key, "code:")) {
		long xkb = strtol(key + 5, NULL, 10);
		return xkb >= 8 ? (int)(xkb - 8) : -1;
	}
	if (g_str_has_prefix(key, "mouse:") || g_str_has_prefix(key, "mouse_"))
		return -1;

	/* Single ASCII letter */
	if (key[1] == '\0') {
		char c = (char)g_ascii_tolower(key[0]);
		static const struct { char ch; int ev; } single[] = {
			{'1',2},{'2',3},{'3',4},{'4',5},{'5',6},{'6',7},{'7',8},{'8',9},{'9',10},{'0',11},
			{'-',12},{'=',13},{'q',16},{'w',17},{'e',18},{'r',19},{'t',20},{'y',21},{'u',22},
			{'i',23},{'o',24},{'p',25},{'[',26},{']',27},{'a',30},{'s',31},{'d',32},{'f',33},
			{'g',34},{'h',35},{'j',36},{'k',37},{'l',38},{';',39},{'\'',40},{'`',41},{'\\',43},
			{'z',44},{'x',45},{'c',46},{'v',47},{'b',48},{'n',49},{'m',50},{',',51},{'.',52},{'/',53}
		};
		for (size_t i = 0; i < G_N_ELEMENTS(single); i++)
			if (single[i].ch == c)
				return single[i].ev;
	}

	static const struct { const char *sym; int ev; } named[] = {
		{"Escape", 1}, {"BackSpace", 14}, {"Tab", 15}, {"ISO_Left_Tab", 15},
		{"Return", 28}, {"space", 57}, {"Caps_Lock", 58},
		{"minus", 12}, {"equal", 13}, {"bracketleft", 26}, {"bracketright", 27},
		{"semicolon", 39}, {"apostrophe", 40}, {"grave", 41}, {"backslash", 43},
		{"comma", 51}, {"period", 52}, {"slash", 53},
		{"F1", 59}, {"F2", 60}, {"F3", 61}, {"F4", 62}, {"F5", 63}, {"F6", 64},
		{"F7", 65}, {"F8", 66}, {"F9", 67}, {"F10", 68}, {"F11", 87}, {"F12", 88},
		{"Num_Lock", 69}, {"Scroll_Lock", 70},
		{"KP_7", 71}, {"KP_8", 72}, {"KP_9", 73}, {"KP_Subtract", 74},
		{"KP_4", 75}, {"KP_5", 76}, {"KP_6", 77}, {"KP_Add", 78},
		{"KP_1", 79}, {"KP_2", 80}, {"KP_3", 81}, {"KP_0", 82}, {"KP_Decimal", 83},
		{"KP_Enter", 96}, {"KP_Divide", 98}, {"KP_Multiply", 55},
		{"Print", 99}, {"Pause", 119}, {"Home", 102}, {"Up", 103}, {"Prior", 104},
		{"Page_Up", 104}, {"Left", 105}, {"Right", 106}, {"End", 107},
		{"Down", 108}, {"Next", 109}, {"Page_Down", 109}, {"Insert", 110}, {"Delete", 111},
		{"Menu", 127}, {"Super_L", 125}, {"Super_R", 126},
		{"Control_L", 29}, {"Control_R", 97}, {"Shift_L", 42}, {"Shift_R", 54},
		{"Alt_L", 56}, {"Alt_R", 100},
		{"XF86AudioMute", 113}, {"XF86AudioLowerVolume", 114}, {"XF86AudioRaiseVolume", 115},
		{"XF86AudioMicMute", 190}, {"XF86MonBrightnessDown", 224}, {"XF86MonBrightnessUp", 225},
		{"XF86AudioPlay", 164}, {"XF86AudioNext", 163}, {"XF86AudioPrev", 165},
		{"XF86AudioStop", 166}, {"XF86Calculator", 140}, {"XF86Sleep", 142},
		{"XF86TouchpadToggle", 530}, {"XF86KbdBrightnessUp", 230}, {"XF86KbdBrightnessDown", 229}
	};
	for (size_t i = 0; i < G_N_ELEMENTS(named); i++)
		if (!g_ascii_strcasecmp(named[i].sym, key))
			return named[i].ev;
	return -1;
}

static bool cell_has_code(const struct kb_cell *c, int code)
{
	if (!c || code < 0)
		return false;
	if (c->code == code)
		return true;
	for (int i = 0; i < c->extra_count; i++)
		if (c->extra_codes[i] == code)
			return true;
	return false;
}

static bool board_has_code(const struct kb_board *b, int code)
{
	if (code < 0)
		return false;
	for (size_t i = 0; i < b->cell_count; i++)
		if (cell_has_code(&b->cells[i], code))
			return true;
	return false;
}

static void refresh_bind_board_flags(void)
{
	for (size_t i = 0; i < bind_count; i++)
		binds[i].on_board = board_has_code(&cur_board, binds[i].evdev);
}

static void parse_binds_text(const char *text)
{
	bind_count = 0;
	if (!text)
		return;
	g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
	for (size_t i = 0; lines[i] && bind_count < KB_MAX_BINDS; i++) {
		if (!g_str_has_prefix(lines[i], "bind\t"))
			continue;
		struct kb_bind b;
		memset(&b, 0, sizeof(b));
		g_auto(GStrv) fields = g_strsplit(lines[i], "\t", -1);
		for (size_t j = 1; fields[j]; j++) {
			if (g_str_has_prefix(fields[j], "mods="))
				g_strlcpy(b.mods, fields[j] + 5, sizeof(b.mods));
			else if (g_str_has_prefix(fields[j], "key="))
				g_strlcpy(b.key, fields[j] + 4, sizeof(b.key));
			else if (g_str_has_prefix(fields[j], "action="))
				g_strlcpy(b.action, fields[j] + 7, sizeof(b.action));
			else if (g_str_has_prefix(fields[j], "desc="))
				g_strlcpy(b.desc, fields[j] + 5, sizeof(b.desc));
		}
		if (!b.key[0])
			continue;
		b.evdev = keysym_to_evdev(b.key);
		if (b.mods[0] && strcmp(b.mods, "none") != 0)
			snprintf(b.chord, sizeof(b.chord), "%s+%s", b.mods, b.key);
		else
			g_strlcpy(b.chord, b.key, sizeof(b.chord));
		if (!b.desc[0])
			g_strlcpy(b.desc, b.action, sizeof(b.desc));
		binds[bind_count++] = b;
	}
	binds_loaded = true;
	refresh_bind_board_flags();
}

static void update_results(void);
static void update_orphans(void);

static void binds_done(tam_exec_result_t *res, void *data)
{
	(void)data;
	g_clear_pointer(&binds_job, tam_exec_finish);
	if (!res || !res->stdout_buf)
		return;
	g_autofree char *raw = g_strndup(res->stdout_buf, res->stdout_len);
	parse_binds_text(raw);
	if (open_panel) {
		update_results();
		update_orphans();
		if (open_panel->canvas)
			atom_canvas_redraw(open_panel->canvas);
	}
}

static void fetch_binds(void)
{
	if (binds_job)
		return;
	const char *fixture = g_getenv("TAMLINUX_KEYBOARD_BINDS_FIXTURE");
	if (fixture && *fixture) {
		g_autofree char *raw = NULL;
		if (g_file_get_contents(fixture, &raw, NULL, NULL) && raw)
			parse_binds_text(raw);
		return;
	}
	static const char *const keys[] = {
		"HOME", "XDG_RUNTIME_DIR", "WAYLAND_DISPLAY", "TAM_PANE_SOCKET", NULL
	};
	g_auto(GStrv) env = dock_closed_env(keys);
	g_autofree char *pane = dock_tam_helper("tam-pane");
	GPtrArray *argv = g_ptr_array_new();
	for (size_t i = 0; env[i]; i++)
		g_ptr_array_add(argv, env[i]);
	g_ptr_array_add(argv, pane ? pane : "tam-pane");
	g_ptr_array_add(argv, "msg");
	g_ptr_array_add(argv, "binds");
	g_ptr_array_add(argv, NULL);
	tam_exec_opts_t opts = { .timeout_ms = 3000, .max_output = KB_IPC_LIMIT };
	binds_job = tam_exec_start(atom_main_loop(), (const char *const *)argv->pdata,
		&opts, binds_done, NULL);
	g_ptr_array_free(argv, true);
}

/* ---------- cell / bind queries ---------- */

static bool cell_is_bound(const struct kb_cell *c)
{
	if (!c || c->is_led || c->is_dead)
		return false;
	for (size_t i = 0; i < bind_count; i++)
		if (cell_has_code(c, binds[i].evdev))
			return true;
	return false;
}

static bool bind_matches_query(const struct kb_bind *b, const char *q)
{
	if (!q || !*q)
		return false;
	g_autofree char *ql = g_ascii_strdown(q, -1);
	g_autofree char *dl = g_ascii_strdown(b->desc, -1);
	g_autofree char *al = g_ascii_strdown(b->action, -1);
	g_autofree char *cl = g_ascii_strdown(b->chord, -1);
	return strstr(dl, ql) || strstr(al, ql) || strstr(cl, ql);
}

static bool cell_is_marked(const struct kb_cell *c, const char *q)
{
	if (!c || !q || !*q || c->is_led || c->is_dead)
		return false;
	for (size_t i = 0; i < bind_count; i++)
		if (cell_has_code(c, binds[i].evdev) && bind_matches_query(&binds[i], q))
			return true;
	return false;
}

static char *cell_tooltip_text(const struct kb_cell *c)
{
	if (!c || c->is_led)
		return NULL;
	GString *s = g_string_new(c->label);
	if (c->is_dead) {
		g_string_append(s, "\nFirmware-local key (never reaches the OS)");
		return g_string_free(s, false);
	}
	bool any = false;
	for (size_t i = 0; i < bind_count; i++) {
		if (!cell_has_code(c, binds[i].evdev))
			continue;
		if (!any)
			g_string_append_c(s, '\n');
		any = true;
		g_string_append_printf(s, "\n%s  —  %s", binds[i].chord, binds[i].desc);
	}
	if (!any)
		g_string_append(s, "\nNo compositor keybinding");
	return g_string_free(s, false);
}

/* ---------- canvas drawing & interaction ---------- */

static atom_color with_alpha(atom_color c, uint8_t a)
{
	return ((atom_color)a << 24) | (c & 0x00ffffffu);
}

static void draw_board(atom_widget *canvas, struct atom_surface *s,
	struct atom_rect area, void *data)
{
	(void)data;
	if (!open_panel)
		return;
	atom_color bg = atom_widget_color(canvas, "bg");
	atom_color fg = atom_widget_color(canvas, "fg");
	atom_color accent = atom_widget_color(canvas, "accent");
	atom_draw_fill(s, area, bg);

	double unit = atom_widget_px(canvas, KB_UNIT);
	if (cur_board.width_units > 0 && area.w > 0) {
		double ux = (double)area.w / cur_board.width_units;
		if (ux < unit)
			unit = ux;
	}
	if (cur_board.height_units > 0 && area.h > 0) {
		double uy = (double)area.h / cur_board.height_units;
		if (uy < unit)
			unit = uy;
	}
	open_panel->last_unit = unit;
	int gutter = atom_widget_px(canvas, KB_GUTTER);
	if (gutter < 2)
		gutter = 2;
	int rad = atom_widget_px(canvas, 4);
	int b1 = atom_widget_px(canvas, 1);
	int b2 = atom_widget_px(canvas, 2);
	if (b1 < 1) b1 = 1;
	if (b2 < 2) b2 = 2;

	struct atom_font *f_main = atom_widget_font(canvas, ATOM_FONT_SANS, 11);
	struct atom_font *f_small = atom_widget_font(canvas, ATOM_FONT_SANS, 9);

	for (size_t i = 0; i < cur_board.cell_count; i++) {
		const struct kb_cell *c = &cur_board.cells[i];
		int cx = area.x + (int)lround(c->x * unit) + gutter / 2;
		int cy = area.y + (int)lround(c->y * unit) + gutter / 2;
		int cw = (int)lround(c->w * unit) - gutter;
		int ch = (int)lround(c->h * unit) - gutter;
		if (cw < 4 || ch < 4)
			continue;
		struct atom_rect r = { cx, cy, cw, ch };
		int cr = c->is_led ? ch / 2 : rad;

		bool led_lit = c->is_led &&
			((!strcmp(c->led, "capslock") && open_panel->caps_on) ||
			 (!strcmp(c->led, "numlock") && open_panel->num_on));
		bool is_held = false;
		if (!c->is_led && !c->is_dead) {
			if (c->code >= 0 && c->code < 512 && open_panel->held[c->code])
				is_held = true;
			for (int k = 0; k < c->extra_count && !is_held; k++)
				if (c->extra_codes[k] >= 0 && c->extra_codes[k] < 512 &&
				    open_panel->held[c->extra_codes[k]])
					is_held = true;
		}
		bool down = !c->is_led && !c->is_dead &&
			(is_held || (int)i == open_panel->selected_idx);
		bool hovered = (int)i == open_panel->hover_idx && !c->is_led;
		bool marked = cell_is_marked(c, open_panel->query);
		bool bound = cell_is_bound(c);

		atom_color fill;
		if (down || led_lit)
			fill = accent;
		else if (marked)
			fill = with_alpha(accent, 96);
		else if (hovered)
			fill = with_alpha(fg, 44);
		else if (bound)
			fill = with_alpha(accent, 42);
		else
			fill = with_alpha(fg, c->is_led ? 20 : 16);

		atom_color border = (down || led_lit || marked || hovered)
			? accent
			: with_alpha(fg, c->is_dead ? 32 : 58);

		atom_draw_rrect(s, r, cr, fill);
		atom_draw_rrect_border(s, r, cr, (marked || down) ? b2 : b1, border);

		atom_color tc = (down || led_lit) ? bg : (c->is_dead ? with_alpha(fg, 100) : fg);
		if (f_main && c->label[0]) {
			int pad = atom_widget_px(canvas, 3);
			int avail = cw - 2 * pad;
			size_t llen = strlen(c->label);
			struct atom_font *f = f_main;
			if (f_small && atom_text_width(f_main, c->label, llen) > avail)
				f = f_small;
			int tw = atom_text_width(f, c->label, llen);
			int tx = cx + pad + (tw < avail ? (avail - tw) / 2 : 0);
			int ty = cy + (ch - f->line_h) / 2 + f->ascent;
			atom_text_draw_fit(s, f, tx, ty, c->label, llen, avail, tc);
		}
		if (c->is_dead && !c->is_led && f_small) {
			const char *mark = "\xe2\x97\x8b"; /* ○ */
			int mw = atom_text_width(f_small, mark, strlen(mark));
			int pad = atom_widget_px(canvas, 3);
			atom_text_draw_fit(s, f_small, cx + cw - mw - pad,
				cy + pad + f_small->ascent, mark, strlen(mark), mw + 2,
				with_alpha(fg, 110));
		}
	}
}

static int hit_cell(atom_widget *canvas, int px, int py)
{
	double unit = (open_panel && open_panel->last_unit > 0.0)
		? open_panel->last_unit : (double)atom_widget_px(canvas, KB_UNIT);
	if (unit <= 0.0)
		return -1;
	for (size_t i = 0; i < cur_board.cell_count; i++) {
		const struct kb_cell *c = &cur_board.cells[i];
		int cx = (int)lround(c->x * unit);
		int cy = (int)lround(c->y * unit);
		int cw = (int)lround(c->w * unit);
		int ch = (int)lround(c->h * unit);
		if (px >= cx && px < cx + cw && py >= cy && py < cy + ch)
			return (int)i;
	}
	return -1;
}

static bool board_input(atom_widget *canvas, const struct atom_canvas_input *in, void *data)
{
	(void)data;
	if (!open_panel)
		return false;
	if (in->type == ATOM_CANVAS_LEAVE) {
		if (open_panel->hover_idx != -1) {
			open_panel->hover_idx = -1;
			atom_tooltip_set(canvas, NULL);
			atom_canvas_redraw(canvas);
		}
		return false;
	}
	if (in->type == ATOM_CANVAS_MOTION) {
		int idx = hit_cell(canvas, in->x, in->y);
		if (idx != open_panel->hover_idx) {
			open_panel->hover_idx = idx;
			g_autofree char *tip = idx >= 0 ? cell_tooltip_text(&cur_board.cells[idx]) : NULL;
			atom_tooltip_set(canvas, tip);
			if (tip)
				atom_tooltip_show(canvas, tip);
			atom_canvas_redraw(canvas);
		}
		return false;
	}
	if (in->type == ATOM_CANVAS_PRESS) {
		int idx = hit_cell(canvas, in->x, in->y);
		open_panel->selected_idx = idx;
		open_panel->pressed_code = -1;
		update_results();
		atom_canvas_redraw(canvas);
		return true;
	}
	if (in->type == ATOM_CANVAS_KEY) {
		if (in->key == ATOM_KEY_ESC && !open_panel->capture_on)
			return false;
		/* Highlight pressed key if it matches a cell by evdev or label */
		open_panel->selected_idx = -1;
		open_panel->pressed_code = (int)in->key;
		update_results();
		atom_canvas_redraw(canvas);
		return true;
	}
	return false;
}

/* ---------- panel controls ---------- */

static void update_results(void)
{
	if (!open_panel || !open_panel->results_host)
		return;
	atom_del(open_panel->results_box);
	open_panel->results_box = atom_box_add(open_panel->results_host, ATOM_VERTICAL);
	if (!open_panel->results_box)
		return;
	atom_box_padding_set(open_panel->results_box, 0);
	atom_box_spacing_set(open_panel->results_box, 2);

	if (open_panel->query[0]) {
		size_t shown = 0;
		for (size_t i = 0; i < bind_count && shown < 10; i++) {
			if (!bind_matches_query(&binds[i], open_panel->query))
				continue;
			g_autofree char *line = g_strdup_printf("%s  —  %s",
				binds[i].chord, binds[i].desc);
			atom_widget *l = atom_label_add(open_panel->results_box, line);
			if (l)
				atom_style(l, "small");
			shown++;
		}
		if (shown == 0) {
			atom_widget *l = atom_label_add(open_panel->results_box, "No matching keybindings.");
			if (l)
				atom_style(l, "small");
		}
		return;
	}

	if (open_panel->selected_idx >= 0 &&
	    (size_t)open_panel->selected_idx < cur_board.cell_count) {
		const struct kb_cell *c = &cur_board.cells[open_panel->selected_idx];
		g_autofree char *hdr = g_strdup_printf("Key: %s", c->label);
		if (open_panel->status_label)
			atom_label_text_set(open_panel->status_label, hdr);
		size_t shown = 0;
		for (size_t i = 0; i < bind_count && shown < 8; i++) {
			if (!cell_has_code(c, binds[i].evdev))
				continue;
			g_autofree char *line = g_strdup_printf("%s  —  %s",
				binds[i].chord, binds[i].desc);
			atom_widget *l = atom_label_add(open_panel->results_box, line);
			if (l)
				atom_style(l, "small");
			shown++;
		}
		if (shown == 0) {
			const char *msg = c->is_dead
				? "Firmware-local key (never reaches the OS)."
				: "No compositor keybinding on this key.";
			atom_widget *l = atom_label_add(open_panel->results_box, msg);
			if (l)
				atom_style(l, "small");
		}
	} else if (open_panel->status_label) {
		atom_label_text_set(open_panel->status_label,
			"Click or hover a key to inspect its bindings.");
	}
}

static void update_orphans(void)
{
	if (!open_panel || !open_panel->orphan_btn || !open_panel->orphan_host)
		return;
	size_t orphans = 0;
	for (size_t i = 0; i < bind_count; i++)
		if (binds[i].evdev >= 0 && !binds[i].on_board)
			orphans++;
	g_autofree char *lbl = g_strdup_printf("%s %zu of %zu binds use keys this keyboard does not have",
		open_panel->orphans_open ? "\xe2\x96\xbe" : "\xe2\x96\xb8",
		orphans, bind_count);
	atom_button_text_set(open_panel->orphan_btn, lbl);
	atom_del(open_panel->orphan_box);
	open_panel->orphan_box = NULL;
	if (open_panel->orphans_open && orphans > 0) {
		open_panel->orphan_box = atom_box_add(open_panel->orphan_host, ATOM_VERTICAL);
		if (open_panel->orphan_box) {
			atom_box_padding_set(open_panel->orphan_box, 4);
			atom_box_spacing_set(open_panel->orphan_box, 2);
		}
		size_t shown = 0;
		for (size_t i = 0; i < bind_count && shown < 12 && open_panel->orphan_box; i++) {
			if (binds[i].evdev < 0 || binds[i].on_board)
				continue;
			g_autofree char *line = g_strdup_printf("%s  —  %s",
				binds[i].chord, binds[i].desc);
			atom_widget *l = atom_label_add(open_panel->orphan_box, line);
			if (l)
				atom_style(l, "small");
			shown++;
		}
	}
}

static void search_changed(atom_widget *entry, void *unused)
{
	(void)unused;
	if (!open_panel)
		return;
	const char *t = atom_entry_text_get(entry);
	g_strlcpy(open_panel->query, t ? t : "", sizeof(open_panel->query));
	update_results();
	if (open_panel->canvas)
		atom_canvas_redraw(open_panel->canvas);
}

static void set_capture_mode(bool on)
{
	if (!open_panel)
		return;
	open_panel->capture_on = on;
	if (open_panel->win)
		atom_win_inhibit_shortcuts(open_panel->win, open_panel->capture_on);
	if (open_panel->capture_toggle)
		atom_canvas_redraw(open_panel->capture_toggle);
	if (open_panel->capture_hint)
		atom_label_text_set(open_panel->capture_hint, open_panel->capture_on
			? "On. Bound combinations arrive at this panel instead of running. Switch off or press Esc to exit."
			: "Off. Bound combinations such as Meta+K still run their command and never reach this panel. Switch on to inspect them.");
}

static void draw_capture_switch(atom_widget *canvas, struct atom_surface *s,
	struct atom_rect area, void *data)
{
	(void)data;
	bool on = open_panel && open_panel->capture_on;
	atom_color bg = atom_widget_color(canvas, "bg");
	atom_color fg = atom_widget_color(canvas, "fg");
	atom_color accent = atom_widget_color(canvas, "accent");
	atom_draw_fill(s, area, bg);

	int sw = atom_widget_px(canvas, 44);
	int sh = atom_widget_px(canvas, 24);
	int x = area.x + (area.w - sw) / 2;
	int y = area.y + (area.h - sh) / 2;
	struct atom_rect pill = { x, y, sw, sh };
	int rad = sh / 2;
	int bw = atom_widget_px(canvas, 1);
	if (bw < 1) bw = 1;
	atom_draw_rrect(s, pill, rad, on ? accent : with_alpha(fg, 36));
	atom_draw_rrect_border(s, pill, rad, bw, on ? accent : with_alpha(fg, 90));

	int pad = atom_widget_px(canvas, 3);
	int knob = sh - 2 * pad;
	int kx = on ? (x + sw - pad - knob) : (x + pad);
	struct atom_rect kr = { kx, y + pad, knob, knob };
	atom_draw_rrect(s, kr, knob / 2, on ? bg : fg);
}

static bool capture_switch_input(atom_widget *canvas,
	const struct atom_canvas_input *in, void *data)
{
	(void)canvas;
	(void)data;
	if (in->type == ATOM_CANVAS_PRESS && open_panel) {
		set_capture_mode(!open_panel->capture_on);
		return true;
	}
	return false;
}

static bool kb_key_filter(atom_widget *win, uint32_t code, unsigned mods,
	const char *keysym, bool pressed, void *data)
{
	(void)win;
	(void)mods;
	(void)keysym;
	(void)data;
	if (!open_panel)
		return false;
	if (code < 512)
		open_panel->held[code] = pressed;
	if (pressed) {
		if (code == ATOM_KEY_ESC && !open_panel->capture_on)
			return false;
		/* Find matching cell on board to inspect its bindings */
		for (size_t i = 0; i < cur_board.cell_count; i++) {
			if (cell_has_code(&cur_board.cells[i], (int)code)) {
				open_panel->selected_idx = (int)i;
				break;
			}
		}
		open_panel->pressed_code = (int)code;
		update_results();
	}
	if (open_panel->canvas)
		atom_canvas_redraw(open_panel->canvas);
	if (open_panel->capture_on) {
		if (pressed && code == ATOM_KEY_ESC && mods == 0) {
			set_capture_mode(false);
			return true;
		}
		return true;
	}
	return false;
}

static void toggle_orphans(atom_widget *button, void *unused)
{
	(void)button;
	(void)unused;
	if (!open_panel)
		return;
	open_panel->orphans_open = !open_panel->orphans_open;
	update_orphans();
}

static bool led_tick(void *unused)
{
	(void)unused;
	if (!open_panel)
		return false;
	if (!has_dev || !cur_dev.has_leds)
		return true;
	bool caps = read_led(cur_dev.event_idx, "capslock");
	bool num = read_led(cur_dev.event_idx, "numlock");
	if (caps != open_panel->caps_on || num != open_panel->num_on) {
		open_panel->caps_on = caps;
		open_panel->num_on = num;
		if (open_panel->canvas)
			atom_canvas_redraw(open_panel->canvas);
	}
	return true;
}

static void panel_destroyed(atom_widget *widget, void *data)
{
	(void)widget;
	struct kb_panel_view *view = data;
	if (view->win) {
		atom_win_key_filter_set(view->win, NULL, NULL);
		if (view->capture_on)
			atom_win_inhibit_shortcuts(view->win, false);
	}
	if (view->led_timer)
		atom_loop_timer_cancel(atom_main_loop(), view->led_timer);
	if (open_panel == view)
		open_panel = NULL;
	g_free(view);
}

/* ---------- public API ---------- */

void keyboard_board_start(void)
{
	detect_device();
	resolve_and_load_board(&cur_board);
}

void keyboard_board_stop(void)
{
	g_clear_pointer(&binds_job, tam_exec_finish);
	g_clear_pointer(&cached_tooltip, g_free);
	open_panel = NULL;
	bind_count = 0;
	binds_loaded = false;
}

const char *keyboard_board_tooltip(void)
{
	if (!cached_tooltip)
		detect_device();
	return cached_tooltip ? cached_tooltip : "Keyboard explorer";
}

bool keyboard_board_panel(atom_widget *parent, atom_widget *win,
	void (*close_cb)(void))
{
	if (!parent)
		return open_panel != NULL;
	detect_device();
	if (cur_board.cell_count == 0)
		resolve_and_load_board(&cur_board);
	fetch_binds();

	atom_widget *root = atom_box_add(parent, ATOM_VERTICAL);
	if (!root)
		return false;
	atom_expand(root, 1, 1);
	atom_box_padding_set(root, 4);
	atom_box_spacing_set(root, 8);

	struct kb_panel_view *view = g_new0(struct kb_panel_view, 1);
	view->root = root;
	view->win = win;
	view->close_cb = close_cb;
	view->hover_idx = -1;
	view->selected_idx = -1;
	view->pressed_code = -1;
	if (has_dev && cur_dev.has_leds) {
		view->caps_on = read_led(cur_dev.event_idx, "capslock");
		view->num_on = read_led(cur_dev.event_idx, "numlock");
	}
	if (atom_on(root, ATOM_DESTROY, panel_destroyed, view) != 0) {
		g_free(view);
		atom_del(root);
		return false;
	}
	open_panel = view;

	/* Header */
	atom_widget *hdr = atom_box_add(root, ATOM_HORIZONTAL);
	atom_box_padding_set(hdr, 0);
	atom_box_spacing_set(hdr, 8);
	g_autofree char *title_s = has_dev
		? g_strdup_printf("%s - %s", cur_dev.short_name, cur_dev.bus_label)
		: g_strdup("Physical Keyboard");
	atom_widget *title = atom_label_add(hdr, title_s);
	atom_style(title, "title");
	atom_expand(title, 1, 0);
	atom_widget *esc = atom_label_add(hdr, "Press Esc to close");
	atom_style(esc, "small");

	g_autofree char *sub_s = g_strdup_printf(
		"Layout: %s - %s. Tinted keys have keybindings - hover a key to see them.",
		cur_board.layout_id[0] ? cur_board.layout_id : "pc104",
		cur_board.exact ? "transcribed for this board" : "stand-in layout");
	atom_widget *sub = atom_label_add(root, sub_s);
	atom_style(sub, "small");

	/* Physical keyboard canvas */
	view->canvas = atom_canvas_add(root, draw_board, NULL);
	if (view->canvas) {
		int cw = cur_board.width_units > 0
			? (int)ceil(cur_board.width_units * KB_UNIT) : 760;
		int ch = cur_board.height_units > 0
			? (int)ceil(cur_board.height_units * KB_UNIT) : 228;
		atom_min_size(view->canvas, cw, ch);
		atom_canvas_input_set(view->canvas, board_input, NULL);
		atom_canvas_cursor_set(view->canvas, ATOM_CANVAS_CURSOR_POINTER);
	}

	/* Status / inspection prompt */
	view->status_label = atom_label_add(root, "Click or hover a key to inspect its bindings.");
	atom_style(view->status_label, "small");

	/* Command search entry */
	view->search_entry = atom_entry_add(root);
	if (view->search_entry) {
		atom_entry_placeholder_set(view->search_entry,
			"Find a command: volume, workspace, screenshot...");
		atom_expand(view->search_entry, 1, 0);
		atom_on(view->search_entry, ATOM_CHANGED, search_changed, NULL);
	}

	/* Search / key inspection results */
	view->results_host = atom_box_add(root, ATOM_VERTICAL);
	atom_box_padding_set(view->results_host, 0);
	atom_box_spacing_set(view->results_host, 0);

	/* Capture mode card */
	atom_widget *cap_card = atom_box_add(root, ATOM_HORIZONTAL);
	atom_style(cap_card, "card");
	atom_box_spacing_set(cap_card, 12);
	atom_widget *cap_text = atom_box_add(cap_card, ATOM_VERTICAL);
	atom_expand(cap_text, 1, 0);
	atom_box_padding_set(cap_text, 0);
	atom_box_spacing_set(cap_text, 2);
	atom_widget *cap_title = atom_label_add(cap_text, "Capture mode");
	atom_style(cap_title, "heading");
	view->capture_hint = atom_label_add(cap_text,
		"Off. Bound combinations such as Meta+K still run their command and never reach this panel. Switch on to inspect them.");
	if (view->capture_hint)
		atom_style(view->capture_hint, "small");
	view->capture_toggle = atom_canvas_add(cap_card, draw_capture_switch, NULL);
	if (view->capture_toggle) {
		atom_min_size(view->capture_toggle, 48, 28);
		atom_canvas_input_set(view->capture_toggle, capture_switch_input, NULL);
		atom_canvas_cursor_set(view->capture_toggle, ATOM_CANVAS_CURSOR_POINTER);
		atom_tooltip_set(view->capture_toggle, "Toggle Capture mode");
	}
	if (view->win)
		atom_win_key_filter_set(view->win, kb_key_filter, NULL);

	/* Orphan binds toggle */
	view->orphan_btn = atom_button_add(root, "Loading binds...");
	if (view->orphan_btn) {
		atom_style(view->orphan_btn, "flat");
		atom_on(view->orphan_btn, ATOM_CLICKED, toggle_orphans, NULL);
	}
	view->orphan_host = atom_box_add(root, ATOM_VERTICAL);
	atom_box_padding_set(view->orphan_host, 0);
	atom_box_spacing_set(view->orphan_host, 0);

	/* Footer */
	atom_widget *ver = atom_label_add(root, "fred.keyboard v" KEYBOARD_BOARD_VERSION);
	atom_style(ver, "small");

	update_results();
	update_orphans();

	if (atom_main_loop())
		view->led_timer = atom_loop_timer(atom_main_loop(), KB_LED_POLL_MS, led_tick, NULL);
	return true;
}
