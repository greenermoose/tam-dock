/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "sysinfo-widget.h"
#include "dock-util.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <linux/if_link.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysinfo.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <tam.h>
#include <time.h>
#include <unistd.h>

#define SYSINFO_VERSION "2.0.5"
#define STATIC_CACHE_TTL 300
#define MAX_CACHE_BYTES 65536
#define PANEL_REFRESH_MS 2500
#define PHRASE_MS 3500
#define TOOLTIP_STALE_MS 2000

static const char *const phrases[] = {
	"Crunching numbers", "Herding cores", "Chilling silicon", "Pumping cycles",
	"Dispatching threads", "Wrangling watts", "Polling sensors", "Synthesizing electrons"
};

struct panel_view {
	atom_widget *root;
	atom_widget *content;
	atom_widget *phrase_label;
	void (*close_cb)(void);
	guint refresh_timer;
	guint phrase_timer;
	size_t phrase_index;
};

static bool enabled;
static bool offline;
static void (*changed_cb)(void);
static json_object *stats;
static char *tooltip;
static gint64 last_probe_ms;
static struct panel_view *open_panel;
static tam_exec_proc_t *profile_job;
static char *cache_override;

/* ---------- small helpers ---------- */

static gint64 now_ms(void)
{
	return g_get_real_time() / 1000;
}

static char *read_file_trim(const char *path, const char *fallback)
{
	g_autofree char *raw = NULL;
	gsize len = 0;
	if (!path || !g_file_get_contents(path, &raw, &len, NULL) || !raw)
		return g_strdup(fallback ? fallback : "");
	g_strstrip(raw);
	return g_steal_pointer(&raw);
}

static char *read_child(const char *dir, const char *name, const char *fallback)
{
	g_autofree char *path = g_build_filename(dir, name, NULL);
	return read_file_trim(path, fallback);
}

static double parse_double(const char *s, double fallback)
{
	if (!s || !*s)
		return fallback;
	char *end = NULL;
	errno = 0;
	double v = strtod(s, &end);
	return (errno || end == s) ? fallback : v;
}

static long parse_long(const char *s, long fallback)
{
	if (!s || !*s)
		return fallback;
	char *end = NULL;
	errno = 0;
	long v = strtol(s, &end, 10);
	return (errno || end == s) ? fallback : v;
}

static char *join_spaced(char *s)
{
	if (!s)
		return g_strdup("");
	GString *out = g_string_new(NULL);
	bool space = false;
	for (const char *p = s; *p; p++) {
		if (g_ascii_isspace(*p)) {
			space = out->len > 0;
			continue;
		}
		if (space) {
			g_string_append_c(out, ' ');
			space = false;
		}
		g_string_append_c(out, *p);
	}
	return g_string_free(out, false);
}

static bool glob_foreach(const char *pattern, void (*fn)(const char *path, void *data), void *data)
{
	glob_t g;
	memset(&g, 0, sizeof(g));
	if (glob(pattern, 0, NULL, &g) != 0) {
		globfree(&g);
		return false;
	}
	for (size_t i = 0; i < g.gl_pathc; i++)
		fn(g.gl_pathv[i], data);
	globfree(&g);
	return true;
}

/* ---------- secure cache ---------- */

static char *cache_dir_path(void)
{
	if (cache_override && *cache_override)
		return g_strdup(cache_override);
	const char *runtime = g_getenv("XDG_RUNTIME_DIR");
	if (runtime && *runtime && g_file_test(runtime, G_FILE_TEST_IS_DIR))
		return g_build_filename(runtime, "tamlinux", "sysinfo", NULL);
	const char *cache = g_getenv("XDG_CACHE_HOME");
	if (cache && *cache)
		return g_build_filename(cache, "tamlinux", "sysinfo", NULL);
	return g_build_filename(g_get_home_dir(), ".cache", "tamlinux", "sysinfo", NULL);
}

static bool safe_cache_name(const char *name)
{
	return name && *name && strcmp(name, ".") && strcmp(name, "..") &&
		strchr(name, '/') == NULL;
}

static int open_cache_dir(void)
{
	g_autofree char *path = cache_dir_path();
	if (g_mkdir_with_parents(path, 0700) != 0 && errno != EEXIST)
		return -1;
	int dfd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (dfd < 0)
		return -1;
	struct stat st;
	if (fstat(dfd, &st) != 0 || !S_ISDIR(st.st_mode) ||
	    st.st_uid != getuid() || (st.st_mode & 077) != 0) {
		close(dfd);
		return -1;
	}
	return dfd;
}

static bool write_private_file(const char *name, const void *data, size_t len)
{
	if (!safe_cache_name(name) || len > MAX_CACHE_BYTES)
		return false;
	int dfd = open_cache_dir();
	if (dfd < 0)
		return false;
	guint32 rnd = g_random_int();
	g_autofree char *temp = g_strdup_printf(".%s.%08x.tmp", name, rnd);
	bool ok = false;
	int fd = openat(dfd, temp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (fd >= 0) {
		const char *p = data;
		size_t left = len;
		bool wrote = true;
		while (left) {
			ssize_t n = write(fd, p, left);
			if (n < 0) {
				if (errno == EINTR)
					continue;
				wrote = false;
				break;
			}
			p += (size_t)n;
			left -= (size_t)n;
		}
		if (wrote)
			fsync(fd);
		close(fd);
		if (wrote && renameat(dfd, temp, dfd, name) == 0) {
			fsync(dfd);
			ok = true;
			temp = NULL;
		} else {
			unlinkat(dfd, temp, 0);
		}
	}
	close(dfd);
	return ok;
}

static GBytes *read_private_file(const char *name, double max_age)
{
	if (!safe_cache_name(name))
		return NULL;
	int dfd = open_cache_dir();
	if (dfd < 0)
		return NULL;
	GBytes *out = NULL;
	int fd = openat(dfd, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
	if (fd >= 0) {
		struct stat st;
		if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) &&
		    st.st_uid == getuid() && (st.st_mode & 077) == 0 &&
		    st.st_size <= MAX_CACHE_BYTES &&
		    (max_age < 0 || (time(NULL) - st.st_mtime) <= max_age)) {
			g_autofree char *buf = g_malloc((size_t)st.st_size + 1);
			ssize_t n = read(fd, buf, (size_t)st.st_size);
			if (n == st.st_size) {
				buf[n] = '\0';
				out = g_bytes_new_take(g_steal_pointer(&buf), (size_t)n);
			}
		}
		close(fd);
	}
	close(dfd);
	return out;
}

/* ---------- formatting (unit-tested) ---------- */

static char *format_uptime(double seconds)
{
	int total_h = (int)(seconds / 3600.0);
	int mins = (int)(fmod(seconds, 3600.0) / 60.0);
	int days = total_h / 24;
	if (days > 0)
		return g_strdup_printf("%dd %dh %dm", days, total_h % 24, mins);
	return g_strdup_printf("%dh %dm", total_h, mins);
}

static double cpu_usage_from_delta(const double *prev, const double *cur, size_t n)
{
	if (!prev || !cur || n < 4)
		return -1.0;
	double idle = (cur[3] - prev[3]) + (n > 4 ? (cur[4] - prev[4]) : 0.0);
	double total = 0.0;
	for (size_t i = 0; i < n; i++)
		total += cur[i] - prev[i];
	if (total <= 0.0)
		return -1.0;
	double usage = (1.0 - (idle / total)) * 100.0;
	if (usage < 0.0)
		usage = 0.0;
	if (usage > 100.0)
		usage = 100.0;
	return usage;
}

static char *format_temp(json_object *obj, const char *key)
{
	json_object *v = dock_json_member(obj, key);
	if (!json_object_is_type(v, json_type_double) && !json_object_is_type(v, json_type_int))
		return g_strdup("--");
	return g_strdup_printf("%.1f\xc2\xb0""C", json_object_get_double(v));
}

static char *build_tooltip(json_object *doc)
{
	json_object *system = dock_json_member(doc, "system");
	json_object *cpu = dock_json_member(doc, "cpu");
	json_object *memory = dock_json_member(doc, "memory");
	json_object *storage = dock_json_member(doc, "storage");
	json_object *network = dock_json_member(doc, "network");
	const char *vendor = dock_json_str(system, "vendor", "");
	const char *product = dock_json_str(system, "product", "");
	g_autofree char *prod = (*product)
		? g_strdup_printf("%s%s%s", vendor, *vendor ? " " : "", product)
		: g_strdup("System Hardware");
	g_autofree char *cpu_s = NULL;
	json_object *usage = dock_json_member(cpu, "usage_percent");
	if (json_object_is_type(usage, json_type_double) || json_object_is_type(usage, json_type_int))
		cpu_s = g_strdup_printf("%.1f%%", json_object_get_double(usage));
	else
		cpu_s = g_strdup("--");
	g_autofree char *ram_s = NULL;
	json_object *avail = dock_json_member(memory, "avail_gb");
	if (json_object_is_type(avail, json_type_double) || json_object_is_type(avail, json_type_int))
		ram_s = g_strdup_printf("%.1f GB available", json_object_get_double(avail));
	else
		ram_s = g_strdup("--");
	g_autofree char *disk_s = NULL;
	json_object *free_gb = dock_json_member(storage, "free_gb");
	if (json_object_is_type(free_gb, json_type_double) || json_object_is_type(free_gb, json_type_int))
		disk_s = g_strdup_printf("%.1f GB free", json_object_get_double(free_gb));
	else
		disk_s = g_strdup("--");
	g_autofree char *net_s = NULL;
	if (json_object_get_boolean(dock_json_member(network, "available"))) {
		const char *iface = dock_json_str(network, "iface", "?");
		json_object *rx = dock_json_member(network, "rx_kbps");
		json_object *tx = dock_json_member(network, "tx_kbps");
		g_autofree char *rx_s = (json_object_is_type(rx, json_type_double) ||
			json_object_is_type(rx, json_type_int))
			? g_strdup_printf("%.1f", json_object_get_double(rx)) : g_strdup("--");
		g_autofree char *tx_s = (json_object_is_type(tx, json_type_double) ||
			json_object_is_type(tx, json_type_int))
			? g_strdup_printf("%.1f", json_object_get_double(tx)) : g_strdup("--");
		net_s = g_strdup_printf("%s \xe2\x86\x93%s \xe2\x86\x91%s KB/s", iface, rx_s, tx_s);
	} else {
		net_s = g_strdup("net unavailable");
	}
	return g_strdup_printf("%s\nCPU %s \xc2\xb7 RAM %s \xc2\xb7 Disk %s \xc2\xb7 %s\n\nfred.sysinfo v%s",
		prod, cpu_s, ram_s, disk_s, net_s, SYSINFO_VERSION);
}

/* ---------- probe ---------- */

static void set_str(json_object *obj, const char *key, const char *value)
{
	json_object_object_add(obj, key, json_object_new_string(value ? value : ""));
}

static void set_int(json_object *obj, const char *key, int value)
{
	json_object_object_add(obj, key, json_object_new_int(value));
}

static void set_double(json_object *obj, const char *key, double value)
{
	json_object_object_add(obj, key, json_object_new_double(value));
}

static void set_null(json_object *obj, const char *key)
{
	json_object_object_add(obj, key, json_object_new_null());
}

static void short_cpu_model(char *model)
{
	static const char *const junk[] = {
		"(R)", "(TM)", "Core(TM)", "Processor", "CPU",
		"with Radeon Graphics", "with Radeon Vega Graphics",
		"Dual-Core", "Quad-Core", "Octa-Core", "Hexa-Core", NULL
	};
	for (size_t i = 0; junk[i]; i++) {
		char *hit;
		while ((hit = strcasestr(model, junk[i]))) {
			size_t n = strlen(junk[i]);
			memmove(hit, hit + n, strlen(hit + n) + 1);
		}
	}
	g_autofree char *clean = join_spaced(model);
	g_strlcpy(model, clean, 256);
	if (g_str_has_prefix(model, "AMD "))
		memmove(model, model + 4, strlen(model + 4) + 1);
	else if (g_str_has_prefix(model, "Intel "))
		memmove(model, model + 6, strlen(model + 6) + 1);
}

static void collect_core_id(const char *path, void *data)
{
	GHashTable *ids = data;
	g_autofree char *v = read_file_trim(path, "");
	if (*v)
		g_hash_table_add(ids, g_strdup(v));
}

struct cache_acc {
	GHashTable *slices;
};

static void collect_cache_index(const char *path, void *data)
{
	struct cache_acc *acc = data;
	g_autofree char *lvl = read_child(path, "level", "");
	g_autofree char *sz = read_child(path, "size", "");
	g_autofree char *cid = read_child(path, "id", "");
	if (!*lvl || !*sz)
		return;
	g_autofree char *base = g_path_get_basename(path);
	g_autofree char *key = g_strdup_printf("%s:%s", lvl, *cid ? cid : base);
	g_hash_table_insert(acc->slices, g_steal_pointer(&key), g_steal_pointer(&sz));
}

static json_object *cpu_static(void)
{
	json_object *cpu = json_object_new_object();
	char full[256] = "Generic CPU";
	int threads = 0;
	g_autofree char *cpuinfo = NULL;
	if (g_file_get_contents("/proc/cpuinfo", &cpuinfo, NULL, NULL) && cpuinfo) {
		g_auto(GStrv) lines = g_strsplit(cpuinfo, "\n", -1);
		for (int i = 0; lines[i]; i++) {
			if (g_str_has_prefix(lines[i], "processor"))
				threads++;
			if ((!strcmp(full, "Generic CPU")) &&
			    (g_str_has_prefix(lines[i], "model name") ||
			     g_str_has_prefix(lines[i], "Processor") ||
			     g_str_has_prefix(lines[i], "Model"))) {
				char *colon = strchr(lines[i], ':');
				if (colon) {
					g_strlcpy(full, colon + 1, sizeof(full));
					g_strstrip(full);
				}
			}
		}
	}
	if (threads <= 0)
		threads = (int)g_get_num_processors();
	g_autoptr(GHashTable) cores = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	glob_foreach("/sys/devices/system/cpu/cpu[0-9]*/topology/core_id", collect_core_id, cores);
	int core_count = (int)g_hash_table_size(cores);
	if (core_count <= 0)
		core_count = threads;
	char short_model[256];
	g_strlcpy(short_model, full, sizeof(short_model));
	short_cpu_model(short_model);
	if (!*short_model)
		g_strlcpy(short_model, full, sizeof(short_model));

	g_autoptr(GHashTable) slices = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	struct cache_acc acc = { .slices = slices };
	glob_foreach("/sys/devices/system/cpu/cpu[0-9]*/cache/index*", collect_cache_index, &acc);
	GHashTable *level_totals = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	GHashTableIter it;
	gpointer k, v;
	g_hash_table_iter_init(&it, slices);
	while (g_hash_table_iter_next(&it, &k, &v)) {
		const char *key = k;
		const char *sz = v;
		char lvl[8] = {0};
		sscanf(key, "%7[^:]", lvl);
		int num = 0;
		char unit = 'K';
		if (sscanf(sz, "%d%c", &num, &unit) < 1)
			continue;
		unit = (char)g_ascii_toupper(unit);
		long bytes = num;
		if (unit == 'K')
			bytes *= 1024;
		else if (unit == 'M')
			bytes *= 1024 * 1024;
		long prev = GPOINTER_TO_SIZE(g_hash_table_lookup(level_totals, lvl));
		g_hash_table_insert(level_totals, g_strdup(lvl), GSIZE_TO_POINTER((gsize)(prev + bytes)));
	}
	GList *levels = g_list_sort(g_hash_table_get_keys(level_totals), (GCompareFunc)g_strcmp0);
	GString *cache = g_string_new(NULL);
	for (GList *l = levels; l; l = l->next) {
		long bytes = (long)GPOINTER_TO_SIZE(g_hash_table_lookup(level_totals, l->data));
		if (cache->len)
			g_string_append(cache, " / ");
		if (bytes >= 1024 * 1024)
			g_string_append_printf(cache, "%ldM", (long)llround(bytes / (1024.0 * 1024.0)));
		else
			g_string_append_printf(cache, "%ldK", (long)llround(bytes / 1024.0));
	}
	g_list_free(levels);
	g_hash_table_unref(level_totals);
	if (!cache->len)
		g_string_assign(cache, "--");

	g_autofree char *min_f = read_file_trim(
		"/sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_min_freq", "400000");
	g_autofree char *max_f = read_file_trim(
		"/sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq", "4000000");
	struct utsname uts;
	uname(&uts);

	set_str(cpu, "model", short_model);
	set_str(cpu, "full_model", full);
	set_int(cpu, "cores", core_count);
	set_int(cpu, "threads", threads);
	g_autofree char *topo = g_strdup_printf("%dC / %dT", core_count, threads);
	set_str(cpu, "topology", topo);
	set_str(cpu, "architecture", uts.machine);
	set_str(cpu, "cache", cache->str);
	set_int(cpu, "min_limit_mhz", (int)llround(parse_double(min_f, 400000) / 1000.0));
	set_int(cpu, "max_limit_mhz", (int)llround(parse_double(max_f, 4000000) / 1000.0));
	g_string_free(cache, true);
	return cpu;
}

static json_object *dmi_static(void)
{
	json_object *sys = json_object_new_object();
	const char *base = "/sys/class/dmi/id";
	g_autofree char *vendor = read_child(base, "sys_vendor", "Unknown Vendor");
	g_autofree char *product = read_child(base, "product_name", "Standard PC");
	g_autofree char *board = read_child(base, "board_name", "Motherboard");
	g_autofree char *bios_ver = read_child(base, "bios_version", "--");
	g_autofree char *bios_date = read_child(base, "bios_date", "--");
	g_autofree char *ec = read_child(base, "ec_firmware_release", "");
	g_autofree char *chassis_raw = read_child(base, "chassis_type", "3");
	int code = (int)parse_long(chassis_raw, 3);
	const char *chassis_name = "Desktop";
	switch (code) {
	case 1: chassis_name = "Other"; break;
	case 2: chassis_name = "Unknown"; break;
	case 3: chassis_name = "Desktop"; break;
	case 8: chassis_name = "Portable"; break;
	case 9: chassis_name = "Laptop"; break;
	case 10: chassis_name = "Notebook"; break;
	case 31: chassis_name = "Convertible"; break;
	case 34: chassis_name = "Mini PC"; break;
	default: break;
	}
	struct utsname uts;
	uname(&uts);
	set_str(sys, "vendor", vendor);
	set_str(sys, "product", product);
	set_str(sys, "board", board);
	set_str(sys, "bios_version", bios_ver);
	set_str(sys, "bios_date", bios_date);
	g_autofree char *ec_ver = (*ec) ? g_strdup_printf("v%s", ec) : g_strdup("--");
	set_str(sys, "ec_version", ec_ver);
	g_autofree char *chassis = g_strdup_printf("%s (%s)", chassis_name, uts.machine);
	set_str(sys, "chassis", chassis);
	return sys;
}

static char *root_disk_model(void)
{
	g_autofree char *mounts = NULL;
	char root_dev[256] = "";
	if (g_file_get_contents("/proc/mounts", &mounts, NULL, NULL) && mounts) {
		g_auto(GStrv) lines = g_strsplit(mounts, "\n", -1);
		for (int i = 0; lines[i]; i++) {
			g_auto(GStrv) parts = g_strsplit_set(lines[i], " \t", 3);
			if (parts[0] && parts[1] && !strcmp(parts[1], "/")) {
				g_strlcpy(root_dev, parts[0], sizeof(root_dev));
				break;
			}
		}
	}
	char disk[128] = "";
	if (g_str_has_prefix(root_dev, "/dev/")) {
		g_autofree char *real = g_file_read_link(root_dev, NULL);
		g_autofree char *base = g_path_get_basename(real ? real : root_dev);
		g_autofree char *slaves = g_strdup_printf("/sys/block/%s/slaves", base);
		if (g_file_test(slaves, G_FILE_TEST_IS_DIR)) {
			g_autoptr(GDir) d = g_dir_open(slaves, 0, NULL);
			const char *name = d ? g_dir_read_name(d) : NULL;
			if (name)
				g_strlcpy(disk, name, sizeof(disk));
		} else {
			g_strlcpy(disk, base, sizeof(disk));
		}
	}
	if (g_str_has_prefix(disk, "nvme")) {
		char keep[32];
		if (sscanf(disk, "%31[^p]", keep) == 1)
			g_strlcpy(disk, keep, sizeof(disk));
	} else {
		size_t n = 0;
		while (disk[n] && g_ascii_isalpha(disk[n]))
			n++;
		disk[n] = '\0';
	}
	g_autofree char *model = NULL;
	if (*disk) {
		g_autofree char *p = g_strdup_printf("/sys/block/%s/device/model", disk);
		model = read_file_trim(p, "");
	}
	if (!model || !*model) {
		g_autoptr(GDir) block = g_dir_open("/sys/block", 0, NULL);
		const char *name;
		while (block && (name = g_dir_read_name(block))) {
			if (!g_str_has_prefix(name, "nvme") && !g_str_has_prefix(name, "sd"))
				continue;
			if (strchr(name, 'p'))
				continue;
			g_autofree char *p = g_strdup_printf("/sys/block/%s/device/model", name);
			g_free(model);
			model = read_file_trim(p, "");
			if (model && *model)
				break;
		}
	}
	g_autofree char *clean = join_spaced(model && *model ? model : "System Drive");
	if (strcasestr(clean, "KINGSTON OM3PGP4"))
		return g_strdup("Kingston OM3PGP4 (1TB NVMe)");
	return g_steal_pointer(&clean);
}

static char *clean_pci_name(const char *cls, const char *vendor, const char *device)
{
	g_autofree char *desc = NULL;
	if (vendor && *vendor && device && strcasestr(device, vendor))
		desc = g_strdup(device);
	else
		desc = g_strdup_printf("%s %s", vendor ? vendor : "", device ? device : "");
	GString *s = g_string_new(desc);
	const char *const pats[] = {
		"Semiconductor Co., Ltd.", "Semiconductor Co.,Ltd.", "Corporation",
		"Advanced Micro Devices, Inc. [AMD/ATI]", "Advanced Micro Devices, Inc. [AMD]",
		"Advanced Micro Devices, Inc.", "Intel(R)", "(802.11ax)", "[Typhoon Peak]",
		"2x2", "Controller", NULL
	};
	const char *const reps[] = {
		"", "", "", "AMD", "AMD", "AMD", "Intel", "", "", "", "", NULL
	};
	for (size_t i = 0; pats[i]; i++) {
		char *hit;
		while ((hit = strcasestr(s->str, pats[i]))) {
			size_t at = (size_t)(hit - s->str);
			g_string_erase(s, (gssize)at, (gssize)strlen(pats[i]));
			g_string_insert(s, (gssize)at, reps[i]);
		}
	}
	g_autofree char *out = join_spaced(s->str);
	g_string_free(s, true);
	if (strstr(out, "RTL8125"))
		return g_strdup("Realtek RTL8125 2.5GbE");
	if (strstr(out, "AX210"))
		return g_strdup("Intel Wi-Fi 6E AX210");
	if (strstr(out, "Lucienne"))
		return g_strdup("AMD Radeon Vega (Lucienne)");
	if (strstr(out, "HDMI/DP Audio") || strstr(out, "HD Audio"))
		return g_strdup("AMD HD Audio");
	return g_steal_pointer(&out);
	(void)cls;
}

static GPtrArray *split_mm_fields(const char *line)
{
	GPtrArray *fields = g_ptr_array_new_with_free_func(g_free);
	const char *p = line;
	while (*p) {
		while (*p && g_ascii_isspace(*p))
			p++;
		if (!*p)
			break;
		if (*p == '"') {
			p++;
			GString *field = g_string_new(NULL);
			while (*p && *p != '"') {
				if (*p == '\\' && p[1]) {
					p++;
					g_string_append_c(field, *p++);
				} else {
					g_string_append_c(field, *p++);
				}
			}
			if (*p == '"')
				p++;
			g_ptr_array_add(fields, g_string_free(field, false));
		} else {
			const char *start = p;
			while (*p && !g_ascii_isspace(*p))
				p++;
			g_ptr_array_add(fields, g_strndup(start, (gsize)(p - start)));
		}
	}
	return fields;
}

static json_object *pci_static(void)
{
	GPtrArray *eth = g_ptr_array_new_with_free_func(g_free);
	GPtrArray *wifi = g_ptr_array_new_with_free_func(g_free);
	GPtrArray *gpu = g_ptr_array_new_with_free_func(g_free);
	GPtrArray *audio = g_ptr_array_new_with_free_func(g_free);
	if (g_file_test("/usr/bin/lspci", G_FILE_TEST_IS_EXECUTABLE)) {
		const char *argv[] = {"/usr/bin/env", "-i", "PATH=/usr/bin:/bin", "LC_ALL=C.UTF-8",
			"/usr/bin/lspci", "-mm", NULL};
		tam_exec_opts_t opts = { .timeout_ms = 1500, .max_output = MAX_CACHE_BYTES };
		tam_exec_result_t res = tam_exec_opts(argv, &opts);
		if (res.exit_code == 0 && res.stdout_buf) {
			g_auto(GStrv) lines = g_strsplit(res.stdout_buf, "\n", -1);
			for (int i = 0; lines[i]; i++) {
				if (!*lines[i])
					continue;
				g_autoptr(GPtrArray) fields = split_mm_fields(lines[i]);
				if (fields->len < 4)
					continue;
				const char *cls = g_ptr_array_index(fields, 1);
				const char *vendor = g_ptr_array_index(fields, 2);
				const char *device = g_ptr_array_index(fields, 3);
				g_autofree char *cleaned = clean_pci_name(cls, vendor, device);
				if (strstr(cls, "Ethernet"))
					g_ptr_array_add(eth, g_steal_pointer(&cleaned));
				else if (strstr(cls, "Network controller") || strstr(cls, "Wireless"))
					g_ptr_array_add(wifi, g_steal_pointer(&cleaned));
				else if (strstr(cls, "VGA") || strstr(cls, "3D") || strstr(cls, "Display"))
					g_ptr_array_add(gpu, g_steal_pointer(&cleaned));
				else if (strstr(cls, "Audio"))
					g_ptr_array_add(audio, g_steal_pointer(&cleaned));
			}
		}
		tam_exec_result_free(&res);
	}
	g_autoptr(GHashTable) eth_counts = g_hash_table_new_full(g_str_hash, g_str_equal, NULL, NULL);
	for (guint i = 0; i < eth->len; i++) {
		char *name = g_ptr_array_index(eth, i);
		g_hash_table_insert(eth_counts, name,
			GINT_TO_POINTER(GPOINTER_TO_INT(g_hash_table_lookup(eth_counts, name)) + 1));
	}
	GString *eth_summary = g_string_new(NULL);
	GHashTableIter it;
	gpointer k, v;
	g_hash_table_iter_init(&it, eth_counts);
	while (g_hash_table_iter_next(&it, &k, &v)) {
		if (eth_summary->len)
			g_string_append(eth_summary, ", ");
		int cnt = GPOINTER_TO_INT(v);
		if (cnt > 1)
			g_string_append_printf(eth_summary, "%dx %s", cnt, (char *)k);
		else
			g_string_append(eth_summary, (char *)k);
	}
	if (!eth_summary->len)
		g_string_assign(eth_summary, "--");
	json_object *pci = json_object_new_object();
	set_str(pci, "ethernet", eth_summary->str);
	set_str(pci, "wifi", wifi->len ? g_ptr_array_index(wifi, 0) : "--");
	set_str(pci, "graphics", gpu->len ? g_ptr_array_index(gpu, 0) : "Integrated Graphics");
	set_str(pci, "audio", audio->len ? g_ptr_array_index(audio, 0) : "HD Audio");
	g_string_free(eth_summary, true);
	g_ptr_array_unref(eth);
	g_ptr_array_unref(wifi);
	g_ptr_array_unref(gpu);
	g_ptr_array_unref(audio);
	return pci;
}

static json_object *static_data(bool force)
{
	if (!force) {
		g_autoptr(GBytes) cached = read_private_file("static_cache.json", STATIC_CACHE_TTL);
		if (cached) {
			gsize len = 0;
			const char *bytes = g_bytes_get_data(cached, &len);
			json_object *doc = dock_json_parse_strict(bytes, len, json_type_object);
			if (doc && dock_json_member(doc, "cpu") && dock_json_member(doc, "system"))
				return doc;
			json_object_put(doc);
		}
	}
	json_object *data = json_object_new_object();
	json_object_object_add(data, "cpu", cpu_static());
	json_object_object_add(data, "system", dmi_static());
	g_autofree char *disk = root_disk_model();
	set_str(data, "storage_model", disk);
	json_object_object_add(data, "pci", pci_static());
	const char *dump = json_object_to_json_string_ext(data, JSON_C_TO_STRING_PLAIN);
	if (dump)
		write_private_file("static_cache.json", dump, strlen(dump));
	return data;
}

static void collect_freq(const char *path, void *data)
{
	GArray *freqs = data;
	g_autofree char *raw = read_file_trim(path, "");
	double v = parse_double(raw, 0) / 1000.0;
	if (v > 0)
		g_array_append_val(freqs, v);
}

static char *read_power_profile(void)
{
	g_autofree char *sysfs = read_file_trim("/sys/firmware/acpi/platform_profile", "");
	if (*sysfs)
		return g_steal_pointer(&sysfs);
	g_autofree char *ini = read_file_trim("/var/lib/power-profiles-daemon/state.ini", "");
	if (*ini) {
		g_auto(GStrv) lines = g_strsplit(ini, "\n", -1);
		for (int i = 0; lines[i]; i++) {
			const char *line = lines[i];
			while (g_ascii_isspace(*line))
				line++;
			if (g_str_has_prefix(line, "Profile="))
				return g_strdup(line + 8);
		}
	}
	const char *busctl[] = {"/usr/bin/env", "-i", "PATH=/usr/bin:/bin", "LC_ALL=C.UTF-8",
		"/usr/bin/busctl", "get-property", "net.hadess.PowerProfiles",
		"/net/hadess/PowerProfiles", "net.hadess.PowerProfiles", "ActiveProfile", NULL};
	tam_exec_opts_t opts = { .timeout_ms = 200, .max_output = 4096 };
	tam_exec_result_t res = tam_exec_opts(busctl, &opts);
	if (res.exit_code == 0 && res.stdout_buf) {
		char *q1 = strchr(res.stdout_buf, '"');
		char *q2 = q1 ? strchr(q1 + 1, '"') : NULL;
		if (q1 && q2) {
			char *out = g_strndup(q1 + 1, (gsize)(q2 - q1 - 1));
			tam_exec_result_free(&res);
			return out;
		}
	}
	tam_exec_result_free(&res);
	const char *pp[] = {"/usr/bin/env", "-i", "PATH=/usr/bin:/bin", "LC_ALL=C.UTF-8",
		"/usr/bin/powerprofilesctl", "get", NULL};
	opts.timeout_ms = 800;
	res = tam_exec_opts(pp, &opts);
	if (res.exit_code == 0 && res.stdout_buf) {
		g_strstrip(res.stdout_buf);
		char *out = g_strdup(res.stdout_buf);
		tam_exec_result_free(&res);
		return out;
	}
	tam_exec_result_free(&res);
	return g_strdup("balanced");
}

static size_t parse_proc_stat_cpu(const char *stat, double out[7])
{
	if (!stat || !g_str_has_prefix(stat, "cpu "))
		return 0;
	const char *p = stat + 4;
	size_t n = 0;
	while (*p && *p != '\n' && n < 7) {
		while (*p == ' ' || *p == '\t')
			p++;
		if (!*p || *p == '\n')
			break;
		char *end = NULL;
		double v = g_ascii_strtod(p, &end);
		if (end == p)
			break;
		out[n++] = v;
		p = end;
	}
	return n;
}

static json_object *dynamic_cpu(json_object *cpu_static_obj)
{
	json_object *cpu = json_object_new_object();
	json_object_object_foreach(cpu_static_obj, key, val) {
		json_object_object_add(cpu, key, json_object_get(val));
	}
	g_autoptr(GArray) freqs = g_array_new(false, false, sizeof(double));
	glob_foreach("/sys/devices/system/cpu/cpu[0-9]*/cpufreq/scaling_cur_freq", collect_freq, freqs);
	double avg = 0, min_f = 0, max_f = 0;
	if (freqs->len) {
		min_f = max_f = g_array_index(freqs, double, 0);
		for (guint i = 0; i < freqs->len; i++) {
			double f = g_array_index(freqs, double, i);
			avg += f;
			if (f < min_f)
				min_f = f;
			if (f > max_f)
				max_f = f;
		}
		avg /= freqs->len;
	}
	g_autofree char *gov = read_file_trim(
		"/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor", "performance");
	set_int(cpu, "avg_freq_mhz", (int)llround(avg));
	set_int(cpu, "min_freq_mhz", (int)llround(min_f));
	set_int(cpu, "max_freq_mhz", (int)llround(max_f));
	set_str(cpu, "governor", gov);

	double cur[7] = {0};
	g_autofree char *stat = read_file_trim("/proc/stat", "");
	size_t nvals = parse_proc_stat_cpu(stat, cur);
	double usage = -1.0;
	double now = (double)g_get_real_time() / 1000000.0;
	g_autoptr(GBytes) cached = read_private_file("cpu_stat.json", 60.0);
	if (cached && nvals >= 4) {
		gsize len = 0;
		const char *bytes = g_bytes_get_data(cached, &len);
		json_object *old = dock_json_parse_strict(bytes, len, json_type_object);
		json_object *vals = dock_json_member(old, "vals");
		double prev_time = dock_json_num(old, "time", 0);
		double dt = now - prev_time;
		if (json_object_is_type(vals, json_type_array) && dt >= 0.05 && dt <= 60.0) {
			size_t pn = json_object_array_length(vals);
			double prev[7] = {0};
			size_t use = MIN(pn, nvals);
			for (size_t i = 0; i < use; i++)
				prev[i] = json_object_get_double(json_object_array_get_idx(vals, i));
			usage = cpu_usage_from_delta(prev, cur, use);
		}
		json_object_put(old);
	}
	if (usage < 0.0 && nvals >= 4) {
		struct timespec ts = { .tv_sec = 0, .tv_nsec = 40 * 1000 * 1000 };
		nanosleep(&ts, NULL);
		g_autofree char *stat2 = read_file_trim("/proc/stat", "");
		double cur2[7] = {0};
		size_t n2 = parse_proc_stat_cpu(stat2, cur2);
		usage = cpu_usage_from_delta(cur, cur2, MIN(nvals, n2));
		memcpy(cur, cur2, sizeof(cur));
		nvals = n2;
		now = (double)g_get_real_time() / 1000000.0;
	}
	if (usage < 0.0)
		usage = 0.0;
	set_double(cpu, "usage_percent", round(usage * 10.0) / 10.0);

	json_object *store = json_object_new_object();
	json_object *arr = json_object_new_array();
	for (size_t i = 0; i < nvals; i++)
		json_object_array_add(arr, json_object_new_double(cur[i]));
	json_object_object_add(store, "vals", arr);
	set_double(store, "time", now);
	const char *dump = json_object_to_json_string_ext(store, JSON_C_TO_STRING_PLAIN);
	if (dump)
		write_private_file("cpu_stat.json", dump, strlen(dump));
	json_object_put(store);

	struct sysinfo si;
	g_autofree char *load_str = NULL;
	if (sysinfo(&si) == 0) {
		const double scale = (double)(1UL << SI_LOAD_SHIFT);
		load_str = g_strdup_printf("%.2f, %.2f, %.2f",
			si.loads[0] / scale, si.loads[1] / scale, si.loads[2] / scale);
	} else {
		load_str = g_strdup("0.00, 0.00, 0.00");
	}
	set_str(cpu, "load_avg", load_str);
	g_autofree char *profile = read_power_profile();
	set_str(cpu, "power_profile", profile);
	return cpu;
}

static void scan_hwmon(json_object *temps, json_object *gpu_telem)
{
	set_null(temps, "cpu");
	set_null(temps, "gpu");
	set_null(temps, "nvme");
	set_null(temps, "wifi");
	set_null(temps, "lan1");
	set_null(temps, "lan2");
	set_null(gpu_telem, "power_w");
	set_null(gpu_telem, "clock_mhz");
	set_null(gpu_telem, "voltage_v");
	GArray *lan = g_array_new(false, false, sizeof(double));
	g_autoptr(GDir) dir = g_dir_open("/sys/class/hwmon", 0, NULL);
	const char *name;
	GPtrArray *entries = g_ptr_array_new_with_free_func(g_free);
	while (dir && (name = g_dir_read_name(dir)))
		g_ptr_array_add(entries, g_strdup(name));
	g_ptr_array_sort(entries, (GCompareFunc)g_strcmp0);
	for (guint i = 0; i < entries->len; i++) {
		g_autofree char *path = g_build_filename("/sys/class/hwmon",
			g_ptr_array_index(entries, i), NULL);
		g_autofree char *hname = read_child(path, "name", "");
		if (!strcmp(hname, "k10temp") || !strcmp(hname, "zenpower") ||
		    !strcmp(hname, "coretemp") || !strcmp(hname, "cpu_thermal") ||
		    !strcmp(hname, "soc_thermal")) {
			g_autoptr(GDir) tdir = g_dir_open(path, 0, NULL);
			GPtrArray *temps_paths = g_ptr_array_new_with_free_func(g_free);
			const char *tn;
			while (tdir && (tn = g_dir_read_name(tdir))) {
				if (g_str_has_prefix(tn, "temp") && g_str_has_suffix(tn, "_input"))
					g_ptr_array_add(temps_paths, g_strdup(tn));
			}
			g_ptr_array_sort(temps_paths, (GCompareFunc)g_strcmp0);
			for (guint j = 0; j < temps_paths->len; j++) {
				g_autofree char *raw = read_child(path,
					g_ptr_array_index(temps_paths, j), "");
				double val = round(parse_long(raw, 0) / 1000.0 * 10.0) / 10.0;
				if (val > 0) {
					set_double(temps, "cpu", val);
					break;
				}
			}
			g_ptr_array_unref(temps_paths);
		} else if (!strcmp(hname, "amdgpu") || !strcmp(hname, "nouveau") ||
			   !strcmp(hname, "i915") || !strcmp(hname, "xe") || !strcmp(hname, "nvidia")) {
			g_autofree char *raw = read_child(path, "temp1_input", "");
			double val = round(parse_long(raw, 0) / 1000.0 * 10.0) / 10.0;
			if (val > 0)
				set_double(temps, "gpu", val);
			g_autofree char *pwr = read_child(path, "power1_input", "");
			if (*pwr)
				set_double(gpu_telem, "power_w",
					round(parse_long(pwr, 0) / 1000000.0 * 10.0) / 10.0);
			g_autofree char *clk = read_child(path, "freq1_input", "");
			if (*clk)
				set_int(gpu_telem, "clock_mhz",
					(int)llround(parse_long(clk, 0) / 1000000.0));
			g_autofree char *volt = read_child(path, "in0_input", "");
			if (*volt)
				set_double(gpu_telem, "voltage_v",
					round(parse_long(volt, 0) / 1000.0 * 100.0) / 100.0);
		} else if (!strcmp(hname, "nvme")) {
			g_autofree char *raw = read_child(path, "temp1_input", "");
			double val = round(parse_long(raw, 0) / 1000.0 * 10.0) / 10.0;
			if (val > 0)
				set_double(temps, "nvme", val);
		} else if (g_str_has_prefix(hname, "iwlwifi")) {
			g_autofree char *raw = read_child(path, "temp1_input", "");
			double val = round(parse_long(raw, 0) / 1000.0 * 10.0) / 10.0;
			if (val > 0)
				set_double(temps, "wifi", val);
		} else if (g_str_has_prefix(hname, "r8169") || g_str_has_prefix(hname, "e1000") ||
			   g_str_has_prefix(hname, "igc")) {
			g_autofree char *raw = read_child(path, "temp1_input", "");
			double val = round(parse_long(raw, 0) / 1000.0 * 10.0) / 10.0;
			if (val > 0)
				g_array_append_val(lan, val);
		} else if (g_str_has_prefix(hname, "acpitz") &&
			   !json_object_is_type(dock_json_member(temps, "cpu"), json_type_double)) {
			g_autofree char *raw = read_child(path, "temp1_input", "");
			double val = round(parse_long(raw, 0) / 1000.0 * 10.0) / 10.0;
			if (val > 0)
				set_double(temps, "cpu", val);
		}
	}
	g_ptr_array_unref(entries);
	if (lan->len >= 1)
		set_double(temps, "lan1", g_array_index(lan, double, 0));
	if (lan->len >= 2)
		set_double(temps, "lan2", g_array_index(lan, double, 1));
	g_array_unref(lan);
}

static void memory_storage(json_object *memory, json_object *storage, const char *model)
{
	long mem_total = 0, mem_avail = 0, swap_total = 0, swap_free = 0;
	g_autofree char *meminfo = NULL;
	if (g_file_get_contents("/proc/meminfo", &meminfo, NULL, NULL) && meminfo) {
		g_auto(GStrv) lines = g_strsplit(meminfo, "\n", -1);
		for (int i = 0; lines[i]; i++) {
			char key[64];
			long val = 0;
			if (sscanf(lines[i], "%63[^:]: %ld", key, &val) != 2)
				continue;
			if (!strcmp(key, "MemTotal"))
				mem_total = val;
			else if (!strcmp(key, "MemAvailable"))
				mem_avail = val;
			else if (!strcmp(key, "SwapTotal"))
				swap_total = val;
			else if (!strcmp(key, "SwapFree"))
				swap_free = val;
		}
	}
	long mem_used = mem_total - mem_avail;
	long swap_used = swap_total - swap_free;
	set_double(memory, "total_gb", round(mem_total / 1024.0 / 1024.0 * 10.0) / 10.0);
	set_double(memory, "used_gb", round(mem_used / 1024.0 / 1024.0 * 10.0) / 10.0);
	set_double(memory, "avail_gb", round(mem_avail / 1024.0 / 1024.0 * 10.0) / 10.0);
	set_double(memory, "used_percent", mem_total ?
		round((mem_used / (double)mem_total) * 1000.0) / 10.0 : 0.0);
	set_double(memory, "swap_total_gb", round(swap_total / 1024.0 / 1024.0 * 10.0) / 10.0);
	set_double(memory, "swap_used_gb", round(swap_used / 1024.0 / 1024.0 * 10.0) / 10.0);
	set_double(memory, "swap_used_percent", swap_total ?
		round((swap_used / (double)swap_total) * 1000.0) / 10.0 : 0.0);

	struct statvfs st;
	double total_gb = 0, free_gb = 0, used_gb = 0;
	if (statvfs("/", &st) == 0) {
		total_gb = round((st.f_blocks * (double)st.f_frsize) / (1024.0 * 1024.0 * 1024.0) * 10.0) / 10.0;
		free_gb = round((st.f_bavail * (double)st.f_frsize) / (1024.0 * 1024.0 * 1024.0) * 10.0) / 10.0;
		used_gb = round((total_gb - free_gb) * 10.0) / 10.0;
	}
	set_str(storage, "model", model ? model : "System Drive");
	set_double(storage, "total_gb", total_gb);
	set_double(storage, "used_gb", used_gb);
	set_double(storage, "free_gb", free_gb);
	set_double(storage, "used_percent", total_gb ?
		round((used_gb / total_gb) * 1000.0) / 10.0 : 0.0);
}

static bool netlink_best_iface(char best_iface[64], gint64 *best_rx, gint64 *best_tx)
{
	int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE);
	if (fd < 0)
		return false;
	struct timeval tv = { .tv_sec = 0, .tv_usec = 200000 };
	(void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	struct sockaddr_nl sa;
	memset(&sa, 0, sizeof(sa));
	sa.nl_family = AF_NETLINK;
	if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
		close(fd);
		return false;
	}
	struct {
		struct nlmsghdr nh;
		struct ifinfomsg ifi;
	} req;
	memset(&req, 0, sizeof(req));
	req.nh.nlmsg_len = NLMSG_LENGTH(sizeof(req.ifi));
	req.nh.nlmsg_type = RTM_GETLINK;
	req.nh.nlmsg_flags = NLM_F_REQUEST | NLM_F_DUMP;
	req.nh.nlmsg_seq = 1;
	req.ifi.ifi_family = AF_UNSPEC;
	if (send(fd, &req, req.nh.nlmsg_len, 0) < 0) {
		close(fd);
		return false;
	}
	char buf[32768];
	gint64 best_total = -1;
	bool done = false;
	while (!done) {
		ssize_t len = recv(fd, buf, sizeof(buf), 0);
		if (len <= 0)
			break;
		for (struct nlmsghdr *nh = (struct nlmsghdr *)buf;
		     NLMSG_OK(nh, (size_t)len); nh = NLMSG_NEXT(nh, len)) {
			if (nh->nlmsg_type == NLMSG_DONE || nh->nlmsg_type == NLMSG_ERROR) {
				done = true;
				break;
			}
			if (nh->nlmsg_type != RTM_NEWLINK)
				continue;
			struct ifinfomsg *ifi = NLMSG_DATA(nh);
			int rta_len = (int)IFLA_PAYLOAD(nh);
			const char *iface = NULL;
			bool has_stats = false;
			struct rtnl_link_stats64 st64;
			memset(&st64, 0, sizeof(st64));
			for (struct rtattr *rta = IFLA_RTA(ifi);
			     RTA_OK(rta, rta_len); rta = RTA_NEXT(rta, rta_len)) {
				if (rta->rta_type == IFLA_IFNAME) {
					iface = (const char *)RTA_DATA(rta);
				} else if (rta->rta_type == IFLA_STATS64 &&
					   RTA_PAYLOAD(rta) >= sizeof(st64)) {
					memcpy(&st64, RTA_DATA(rta), sizeof(st64));
					has_stats = true;
				}
			}
			if (!iface || !*iface || !has_stats ||
			    !strcmp(iface, "lo") ||
			    g_str_has_prefix(iface, "veth") ||
			    g_str_has_prefix(iface, "br-"))
				continue;
			gint64 rx = (gint64)st64.rx_bytes;
			gint64 tx = (gint64)st64.tx_bytes;
			gint64 total = rx + tx;
			if (total > best_total) {
				best_total = total;
				g_strlcpy(best_iface, iface, 64);
				*best_rx = rx;
				*best_tx = tx;
			}
		}
	}
	close(fd);
	return best_total >= 0;
}

static json_object *dynamic_network(void)
{
	json_object *net = json_object_new_object();
	set_null(net, "iface");
	set_null(net, "rx_kbps");
	set_null(net, "tx_kbps");
	set_null(net, "rx_bytes");
	set_null(net, "tx_bytes");
	json_object_object_add(net, "available", json_object_new_boolean(false));
	char best_iface[64] = "";
	gint64 best_rx = 0, best_tx = 0;
	if (!netlink_best_iface(best_iface, &best_rx, &best_tx) || !*best_iface)
		return net;
	set_str(net, "iface", best_iface);
	json_object_object_add(net, "rx_bytes", json_object_new_int64(best_rx));
	json_object_object_add(net, "tx_bytes", json_object_new_int64(best_tx));
	json_object_object_add(net, "available", json_object_new_boolean(true));
	double now = (double)g_get_real_time() / 1000000.0;
	g_autoptr(GBytes) prev_raw = read_private_file("network-counters.json", 30);
	if (prev_raw) {
		gsize len = 0;
		const char *bytes = g_bytes_get_data(prev_raw, &len);
		json_object *prev = dock_json_parse_strict(bytes, len, json_type_object);
		if (prev && !strcmp(dock_json_str(prev, "iface", ""), best_iface)) {
			double dt = now - dock_json_num(prev, "t", 0);
			if (dt < 0.05)
				dt = 0.05;
			gint64 prx = json_object_get_int64(dock_json_member(prev, "rx"));
			gint64 ptx = json_object_get_int64(dock_json_member(prev, "tx"));
			set_double(net, "rx_kbps", round(MAX(best_rx - prx, 0) / 1024.0 / dt * 10.0) / 10.0);
			set_double(net, "tx_kbps", round(MAX(best_tx - ptx, 0) / 1024.0 / dt * 10.0) / 10.0);
		}
		json_object_put(prev);
	}
	json_object *store = json_object_new_object();
	set_str(store, "iface", best_iface);
	json_object_object_add(store, "rx", json_object_new_int64(best_rx));
	json_object_object_add(store, "tx", json_object_new_int64(best_tx));
	set_double(store, "t", now);
	const char *dump = json_object_to_json_string_ext(store, JSON_C_TO_STRING_PLAIN);
	if (dump)
		write_private_file("network-counters.json", dump, strlen(dump));
	json_object_put(store);
	return net;
}

static json_object *usb_peripherals(void)
{
	json_object *arr = json_object_new_array();
	g_autoptr(GHashTable) seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	g_autoptr(GDir) dir = g_dir_open("/sys/bus/usb/devices", 0, NULL);
	GPtrArray *names = g_ptr_array_new_with_free_func(g_free);
	const char *name;
	while (dir && (name = g_dir_read_name(dir))) {
		if (!g_ascii_isdigit(name[0]))
			continue;
		g_ptr_array_add(names, g_strdup(name));
	}
	g_ptr_array_sort(names, (GCompareFunc)g_strcmp0);
	for (guint i = 0; i < names->len; i++) {
		g_autofree char *base = g_build_filename("/sys/bus/usb/devices",
			g_ptr_array_index(names, i), NULL);
		g_autofree char *prod_path = g_build_filename(base, "product", NULL);
		if (!g_file_test(prod_path, G_FILE_TEST_EXISTS))
			continue;
		g_autofree char *prod = read_file_trim(prod_path, "");
		g_autofree char *mfg = read_file_trim(g_build_filename(base, "manufacturer", NULL), "");
		g_autofree char *desc = NULL;
		if (*mfg && !strcasestr(prod, mfg))
			desc = g_strdup_printf("%s %s", mfg, prod);
		else
			desc = g_strdup(prod);
		g_autofree char *clean = join_spaced(desc);
		if (!*clean || strstr(clean, "Host Controller") || strcasestr(clean, "root hub"))
			continue;
		if (g_hash_table_contains(seen, clean))
			continue;
		g_hash_table_add(seen, g_strdup(clean));
		json_object_array_add(arr, json_object_new_string(clean));
	}
	g_ptr_array_unref(names);
	return arr;
}

static json_object *probe_stats(bool force_static)
{
	json_object *stat = static_data(force_static);
	json_object *cpu_s = dock_json_member(stat, "cpu");
	json_object *system_s = dock_json_member(stat, "system");
	json_object *pci = dock_json_member(stat, "pci");
	const char *storage_model = dock_json_str(stat, "storage_model", "System Drive");

	json_object *out = json_object_new_object();
	json_object *system = json_object_new_object();
	json_object_object_foreach(system_s, key, val)
		json_object_object_add(system, key, json_object_get(val));
	struct sysinfo si;
	double up_secs = (sysinfo(&si) == 0 && si.uptime >= 0) ? (double)si.uptime : 0.0;
	g_autofree char *uptime = format_uptime(up_secs);
	set_str(system, "uptime", uptime);
	struct utsname uts;
	uname(&uts);
	g_autofree char *release = g_strdup(uts.release);
	char *dash = strchr(release, '-');
	if (dash)
		*dash = '\0';
	g_autofree char *kernel = g_strdup_printf("Linux %s", release);
	set_str(system, "kernel", kernel);
	json_object_object_add(out, "system", system);

	json_object *cpu = dynamic_cpu(cpu_s);
	json_object *temps = json_object_new_object();
	json_object *gpu_telem = json_object_new_object();
	scan_hwmon(temps, gpu_telem);
	json_object *cpu_temp = dock_json_member(temps, "cpu");
	if (json_object_is_type(cpu_temp, json_type_double) || json_object_is_type(cpu_temp, json_type_int))
		json_object_object_add(cpu, "temp_c", json_object_get(cpu_temp));
	else
		set_null(cpu, "temp_c");
	json_object_object_add(out, "cpu", cpu);
	json_object_object_add(out, "temperatures", temps);

	json_object *gpu = json_object_new_object();
	set_str(gpu, "model", dock_json_str(pci, "graphics", "Integrated Graphics"));
	json_object *gt = dock_json_member(temps, "gpu");
	if (json_object_is_type(gt, json_type_double) || json_object_is_type(gt, json_type_int))
		json_object_object_add(gpu, "temp_c", json_object_get(gt));
	else
		set_null(gpu, "temp_c");
	json_object_object_foreach(gpu_telem, gk, gv)
		json_object_object_add(gpu, gk, json_object_get(gv));
	json_object_put(gpu_telem);
	json_object_object_add(out, "gpu", gpu);

	json_object *memory = json_object_new_object();
	json_object *storage = json_object_new_object();
	memory_storage(memory, storage, storage_model);
	json_object_object_add(out, "memory", memory);
	json_object_object_add(out, "storage", storage);
	json_object_object_add(out, "network", dynamic_network());

	json_object *io = json_object_new_object();
	set_str(io, "ethernet", dock_json_str(pci, "ethernet", "--"));
	set_str(io, "wifi", dock_json_str(pci, "wifi", "--"));
	set_str(io, "graphics", dock_json_str(pci, "graphics", "Integrated Graphics"));
	set_str(io, "audio", dock_json_str(pci, "audio", "HD Audio"));
	json_object_object_add(io, "usb_peripherals", usb_peripherals());
	json_object_object_add(out, "io", io);
	json_object_put(stat);
	return out;
}

static json_object *load_offline_fixture(void)
{
	const char *path = g_getenv("TAMLINUX_SYSINFO_FIXTURE");
	if (!path || !*path || !g_path_is_absolute(path))
		return NULL;
	return dock_json_read_file(path, MAX_CACHE_BYTES, json_type_object, NULL);
}

static void publish_stats(json_object *doc)
{
	if (!doc)
		return;
	json_object_put(stats);
	stats = doc;
	last_probe_ms = now_ms();
	g_free(tooltip);
	tooltip = build_tooltip(stats);
	if (changed_cb)
		changed_cb();
}

static void refresh_internal(bool force_static)
{
	if (!enabled)
		return;
	json_object *doc = NULL;
	if (offline) {
		doc = load_offline_fixture();
		if (!doc && stats)
			return;
	}
	if (!doc)
		doc = probe_stats(force_static);
	publish_stats(doc);
}

/* ---------- panel ---------- */

static void free_copy_text(atom_widget *widget, void *data)
{
	(void)widget;
	g_free(data);
}

static void ensure_styles(void)
{
	static bool loaded;
	if (loaded)
		return;
	loaded = true;
	struct atom_theme theme = *atom_theme_get();
	atom_theme_load_string(&theme,
		"[style]\n"
		"label.sysinfo-heading.font = font-small\n"
		"label.sysinfo-heading.fg = accent\n"
		"button.sysinfo-val.font = font-small\n"
		"button.sysinfo-val.bg = #00000000\n"
		"button.sysinfo-val.border = #00000000\n"
		"button.sysinfo-val.pad-x = 4\n"
		"button.sysinfo-val.pad-y = 1\n"
		"button.sysinfo-urgent.font = font-small\n"
		"button.sysinfo-urgent.fg = danger\n"
		"button.sysinfo-urgent.bg = danger-bg\n"
		"button.sysinfo-urgent.border = #5c3027\n"
		"button.sysinfo-urgent.pad-x = 4\n"
		"button.sysinfo-urgent.pad-y = 1\n"
		"button.sysinfo-profile.font = font-small\n"
		"button.sysinfo-profile.pad-y = 4\n"
		"button.sysinfo-profile-active.font = font-small\n"
		"button.sysinfo-profile-active.bg = accent-bg\n"
		"button.sysinfo-profile-active.fg = accent\n"
		"button.sysinfo-profile-active.border = #5c4f26\n"
		"button.sysinfo-profile-active.pad-y = 4\n"
		"button.sysinfo-action.font = font-small\n"
		"button.sysinfo-action.pad-y = 5\n");
	atom_theme_set(&theme);
}

static atom_widget *detail_row(atom_widget *parent, const char *label, const char *value, bool urgent)
{
	atom_widget *row = atom_box_add(parent, ATOM_HORIZONTAL);
	if (!row)
		return NULL;
	atom_box_padding_set(row, 0);
	atom_box_spacing_set(row, 6);
	atom_widget *lbl = atom_label_add(row, label);
	atom_expand(lbl, 1, 0);
	atom_style(lbl, "small");
	const char *text = value && *value ? value : "--";
	atom_widget *val = atom_button_add(row, text);
	if (val) {
		atom_style(val, urgent ? "sysinfo-urgent" : "sysinfo-val");
		char *copy = g_strdup(text);
		atom_data_set(val, copy);
		atom_on(val, ATOM_DESTROY, free_copy_text, copy);
	}
	return val;
}

static void copy_clicked(atom_widget *button, void *unused)
{
	(void)unused;
	const char *text = atom_data_get(button);
	if (text && *text)
		atom_clipboard_set(button, text);
}

static void bind_copy(atom_widget *button)
{
	if (button)
		atom_on(button, ATOM_CLICKED, copy_clicked, NULL);
}

static void pair(atom_widget *col, const char *label, const char *value, bool urgent)
{
	bind_copy(detail_row(col, label, value, urgent));
}

static void render_panel(void);

static void profile_done(tam_exec_result_t *res, void *data)
{
	(void)res;
	(void)data;
	g_clear_pointer(&profile_job, tam_exec_finish);
	refresh_internal(false);
	if (open_panel)
		render_panel();
}

static void set_profile(atom_widget *button, void *data)
{
	(void)button;
	const char *profile = data;
	if (!profile || profile_job)
		return;
	static const char *const keys[] = {
		"HOME", "LC_ALL", "XDG_RUNTIME_DIR", "XDG_CACHE_HOME", NULL
	};
	g_auto(GStrv) env = dock_closed_env(keys);
	GPtrArray *argv = g_ptr_array_new();
	for (size_t i = 0; env[i]; i++)
		g_ptr_array_add(argv, env[i]);
	g_ptr_array_add(argv, "/usr/bin/powerprofilesctl");
	g_ptr_array_add(argv, "set");
	g_ptr_array_add(argv, (char *)profile);
	g_ptr_array_add(argv, NULL);
	tam_exec_opts_t opts = { .timeout_ms = 3000, .max_output = 4096 };
	profile_job = tam_exec_start(atom_main_loop(), (const char *const *)argv->pdata,
		&opts, profile_done, NULL);
	g_ptr_array_free(argv, true);
}

static void open_btop(atom_widget *button, void *unused)
{
	(void)unused;
	g_autofree char *helper = dock_tam_helper("tam-launch-terminal");
	const char *argv[] = { helper ? helper : "tam-launch-terminal", "btop", NULL };
	if (tam_spawn_detached(argv) != 0)
		atom_tooltip_show(button, "Could not open btop");
	if (open_panel && open_panel->close_cb)
		open_panel->close_cb();
}

static char *fmt_num(json_object *obj, const char *key, const char *suffix, int digits)
{
	json_object *v = dock_json_member(obj, key);
	if (!json_object_is_type(v, json_type_double) && !json_object_is_type(v, json_type_int))
		return g_strdup("--");
	if (digits == 0)
		return g_strdup_printf("%d%s", (int)llround(json_object_get_double(v)), suffix);
	g_autofree char *fmt = g_strdup_printf("%%.%df%%s", digits);
	return g_strdup_printf(fmt, json_object_get_double(v), suffix);
}

static void render_panel(void)
{
	if (!open_panel || !stats)
		return;
	ensure_styles();
	atom_del(open_panel->content);
	open_panel->content = atom_box_add(open_panel->root, ATOM_VERTICAL);
	if (!open_panel->content)
		return;
	atom_expand(open_panel->content, 1, 1);
	atom_box_padding_set(open_panel->content, 0);
	atom_box_spacing_set(open_panel->content, 6);
	atom_widget *scroller = atom_scroller_add(open_panel->content);
	if (!scroller)
		return;
	atom_expand(scroller, 1, 1);
	atom_scroller_keyboard_set(scroller, true);
	atom_widget *col = atom_box_add(scroller, ATOM_VERTICAL);
	if (!col)
		return;
	atom_box_padding_set(col, 4);
	atom_box_spacing_set(col, 6);

	json_object *system = dock_json_member(stats, "system");
	json_object *cpu = dock_json_member(stats, "cpu");
	json_object *temps = dock_json_member(stats, "temperatures");
	json_object *gpu = dock_json_member(stats, "gpu");
	json_object *memory = dock_json_member(stats, "memory");
	json_object *storage = dock_json_member(stats, "storage");
	json_object *network = dock_json_member(stats, "network");
	json_object *io = dock_json_member(stats, "io");

	atom_widget *hero = atom_box_add(col, ATOM_HORIZONTAL);
	atom_box_padding_set(hero, 0);
	atom_box_spacing_set(hero, 12);
	atom_widget *icon = atom_label_add(hero, SYSINFO_GLYPH);
	atom_style(icon, "title");
	atom_widget *hero_text = atom_box_add(hero, ATOM_VERTICAL);
	atom_expand(hero_text, 1, 0);
	atom_box_padding_set(hero_text, 0);
	atom_box_spacing_set(hero_text, 2);
	const char *vendor = dock_json_str(system, "vendor", "");
	const char *product = dock_json_str(system, "product", "");
	g_autofree char *title = (*product)
		? g_strdup_printf("%s%s%s", vendor, *vendor ? " " : "", product)
		: g_strdup("System Hardware");
	atom_widget *title_l = atom_label_add(hero_text, title);
	atom_style(title_l, "title");
	g_autofree char *phrase = g_strdup(phrases[open_panel->phrase_index % G_N_ELEMENTS(phrases)]);
	for (char *p = phrase; *p; p++)
		*p = (char)g_ascii_toupper(*p);
	open_panel->phrase_label = atom_label_add(hero_text, phrase);
	atom_style(open_panel->phrase_label, "small");
	g_autofree char *badge = NULL;
	json_object *temp_c = dock_json_member(cpu, "temp_c");
	json_object *avg_mhz = dock_json_member(cpu, "avg_freq_mhz");
	if (json_object_is_type(temp_c, json_type_double) || json_object_is_type(temp_c, json_type_int)) {
		g_autofree char *ghz = (json_object_is_type(avg_mhz, json_type_double) ||
			json_object_is_type(avg_mhz, json_type_int))
			? g_strdup_printf("%.1f GHz", json_object_get_double(avg_mhz) / 1000.0)
			: g_strdup(dock_json_str(cpu, "topology", "--"));
		badge = g_strdup_printf("%.1f\xc2\xb0""C \xc2\xb7 %s", json_object_get_double(temp_c), ghz);
	} else {
		badge = g_strdup(dock_json_str(cpu, "topology", "--"));
	}
	atom_widget *badge_l = atom_label_add(hero, badge);
	atom_style(badge_l, "small");

	atom_separator_add(col);
	atom_widget *cpu_hdr = atom_label_add(col, "PROCESSOR (CPU)");
	atom_style(cpu_hdr, "sysinfo-heading");
	atom_widget *cpu_row = atom_box_add(col, ATOM_HORIZONTAL);
	atom_box_padding_set(cpu_row, 0);
	atom_box_spacing_set(cpu_row, 16);
	atom_widget *cpu_l = atom_box_add(cpu_row, ATOM_VERTICAL);
	atom_expand(cpu_l, 1, 0);
	atom_box_padding_set(cpu_l, 0);
	atom_box_spacing_set(cpu_l, 2);
	atom_widget *cpu_r = atom_box_add(cpu_row, ATOM_VERTICAL);
	atom_expand(cpu_r, 1, 0);
	atom_box_padding_set(cpu_r, 0);
	atom_box_spacing_set(cpu_r, 2);
	pair(cpu_l, "Model", dock_json_str(cpu, "model", "--"), false);
	pair(cpu_l, "Topology", dock_json_str(cpu, "topology", "--"), false);
	g_autofree char *freq = (json_object_is_type(avg_mhz, json_type_double) ||
		json_object_is_type(avg_mhz, json_type_int))
		? g_strdup_printf("%.2f GHz", json_object_get_double(avg_mhz) / 1000.0) : g_strdup("--");
	pair(cpu_l, "Frequency", freq, false);
	json_object *min_lim = dock_json_member(cpu, "min_limit_mhz");
	json_object *max_lim = dock_json_member(cpu, "max_limit_mhz");
	g_autofree char *lim = (json_object_is_type(min_lim, json_type_int) ||
		json_object_is_type(min_lim, json_type_double))
		? g_strdup_printf("%.2f – %.2f GHz",
			json_object_get_double(min_lim) / 1000.0,
			json_object_get_double(max_lim) / 1000.0)
		: g_strdup("--");
	pair(cpu_l, "Freq Limits", lim, false);
	json_object *usage = dock_json_member(cpu, "usage_percent");
	bool usage_urgent = json_object_is_type(usage, json_type_double) &&
		json_object_get_double(usage) > 85.0;
	g_autofree char *usage_s = fmt_num(cpu, "usage_percent", "%", 1);
	/* fmt_num with % suffix is awkward; fix: */
	g_free(usage_s);
	usage_s = (json_object_is_type(usage, json_type_double) || json_object_is_type(usage, json_type_int))
		? g_strdup_printf("%.1f%%", json_object_get_double(usage)) : g_strdup("--");
	pair(cpu_r, "CPU Usage", usage_s, usage_urgent);
	pair(cpu_r, "Load Avg", dock_json_str(cpu, "load_avg", "--"), false);
	pair(cpu_r, "Governor", dock_json_str(cpu, "governor", "--"), false);
	pair(cpu_r, "Cache", dock_json_str(cpu, "cache", "--"), false);

	atom_widget *profiles = atom_box_add(col, ATOM_HORIZONTAL);
	atom_box_padding_set(profiles, 0);
	atom_box_spacing_set(profiles, 6);
	const char *active = dock_json_str(cpu, "power_profile", "balanced");
	struct { const char *id; const char *label; } opts[] = {
		{"power-saver", "Saver"}, {"balanced", "Balanced"}, {"performance", "Performance"}
	};
	for (size_t i = 0; i < G_N_ELEMENTS(opts); i++) {
		atom_widget *btn = dock_button_add(profiles, opts[i].label, set_profile, (void *)opts[i].id);
		if (btn) {
			atom_expand(btn, 1, 0);
			atom_style(btn, !strcmp(active, opts[i].id) ? "sysinfo-profile-active" : "sysinfo-profile");
		}
	}

	atom_separator_add(col);
	atom_widget *th = atom_label_add(col, "THERMAL SENSORS & POWER");
	atom_style(th, "sysinfo-heading");
	atom_widget *trow = atom_box_add(col, ATOM_HORIZONTAL);
	atom_box_padding_set(trow, 0);
	atom_box_spacing_set(trow, 16);
	atom_widget *tl = atom_box_add(trow, ATOM_VERTICAL);
	atom_expand(tl, 1, 0);
	atom_box_padding_set(tl, 0);
	atom_box_spacing_set(tl, 2);
	atom_widget *tr = atom_box_add(trow, ATOM_VERTICAL);
	atom_expand(tr, 1, 0);
	atom_box_padding_set(tr, 0);
	atom_box_spacing_set(tr, 2);
	g_autofree char *cpu_temp_s = format_temp(temps, "cpu");
	bool temp_urgent = json_object_is_type(dock_json_member(temps, "cpu"), json_type_double) &&
		json_object_get_double(dock_json_member(temps, "cpu")) > 80.0;
	pair(tl, "CPU Temp", cpu_temp_s, temp_urgent);
	g_autofree char *nvme_s = format_temp(temps, "nvme");
	pair(tl, "NVMe Drive", nvme_s, false);
	g_autofree char *lan1_s = format_temp(temps, "lan1");
	pair(tl, "LAN 1", lan1_s, false);
	g_autofree char *pwr_s = fmt_num(gpu, "power_w", " W", 1);
	pair(tl, "GPU Power", pwr_s, false);
	g_autofree char *gpu_temp_s = format_temp(temps, "gpu");
	pair(tr, "GPU Temp", gpu_temp_s, false);
	g_autofree char *wifi_s = format_temp(temps, "wifi");
	pair(tr, "Wi-Fi", wifi_s, false);
	g_autofree char *lan2_s = format_temp(temps, "lan2");
	pair(tr, "LAN 2", lan2_s, false);
	json_object *clk = dock_json_member(gpu, "clock_mhz");
	json_object *volt = dock_json_member(gpu, "voltage_v");
	g_autofree char *clk_s = NULL;
	if (json_object_is_type(clk, json_type_int) || json_object_is_type(clk, json_type_double)) {
		if (json_object_is_type(volt, json_type_double) || json_object_is_type(volt, json_type_int))
			clk_s = g_strdup_printf("%d MHz (%.2fV)", (int)json_object_get_double(clk),
				json_object_get_double(volt));
		else
			clk_s = g_strdup_printf("%d MHz", (int)json_object_get_double(clk));
	} else {
		clk_s = g_strdup("--");
	}
	pair(tr, "GPU Clock", clk_s, false);

	atom_separator_add(col);
	atom_widget *mh = atom_label_add(col, "MOTHERBOARD & FIRMWARE");
	atom_style(mh, "sysinfo-heading");
	atom_widget *mrow = atom_box_add(col, ATOM_HORIZONTAL);
	atom_box_padding_set(mrow, 0);
	atom_box_spacing_set(mrow, 16);
	atom_widget *ml = atom_box_add(mrow, ATOM_VERTICAL);
	atom_expand(ml, 1, 0);
	atom_box_padding_set(ml, 0);
	atom_box_spacing_set(ml, 2);
	atom_widget *mr = atom_box_add(mrow, ATOM_VERTICAL);
	atom_expand(mr, 1, 0);
	atom_box_padding_set(mr, 0);
	atom_box_spacing_set(mr, 2);
	pair(ml, "Motherboard", dock_json_str(system, "board", "--"), false);
	pair(ml, "Chassis", dock_json_str(system, "chassis", "--"), false);
	pair(ml, "Kernel", dock_json_str(system, "kernel", "--"), false);
	g_autofree char *bios = g_strdup_printf("%s (%s)",
		dock_json_str(system, "bios_version", "--"),
		dock_json_str(system, "bios_date", ""));
	pair(mr, "BIOS", bios, false);
	pair(mr, "EC Firmware", dock_json_str(system, "ec_version", "--"), false);
	pair(mr, "System Uptime", dock_json_str(system, "uptime", "--"), false);

	atom_separator_add(col);
	atom_widget *sh = atom_label_add(col, "MEMORY & STORAGE");
	atom_style(sh, "sysinfo-heading");
	atom_widget *srow = atom_box_add(col, ATOM_HORIZONTAL);
	atom_box_padding_set(srow, 0);
	atom_box_spacing_set(srow, 16);
	atom_widget *sl = atom_box_add(srow, ATOM_VERTICAL);
	atom_expand(sl, 1, 0);
	atom_box_padding_set(sl, 0);
	atom_box_spacing_set(sl, 2);
	atom_widget *sr = atom_box_add(srow, ATOM_VERTICAL);
	atom_expand(sr, 1, 0);
	atom_box_padding_set(sr, 0);
	atom_box_spacing_set(sr, 2);
	g_autofree char *ram_use = g_strdup_printf("%.1f / %.1f GB (%d%%)",
		dock_json_num(memory, "used_gb", 0), dock_json_num(memory, "total_gb", 0),
		(int)llround(dock_json_num(memory, "used_percent", 0)));
	pair(sl, "RAM In-Use", ram_use, false);
	g_autofree char *ram_av = g_strdup_printf("%.1f GB", dock_json_num(memory, "avail_gb", 0));
	pair(sl, "RAM Avail", ram_av, false);
	pair(sl, "Drive Model", dock_json_str(storage, "model", "--"), false);
	g_autofree char *swap = g_strdup_printf("%.1f / %.1f GB",
		dock_json_num(memory, "swap_used_gb", 0), dock_json_num(memory, "swap_total_gb", 0));
	pair(sr, "ZRAM / Swap", swap, false);
	g_autofree char *root = g_strdup_printf("%.1f / %.1f GB (%d%%)",
		dock_json_num(storage, "used_gb", 0), dock_json_num(storage, "total_gb", 0),
		(int)llround(dock_json_num(storage, "used_percent", 0)));
	pair(sr, "Root (/)", root, false);
	g_autofree char *free_d = g_strdup_printf("%.1f GB free", dock_json_num(storage, "free_gb", 0));
	pair(sr, "Free Disk", free_d, false);

	atom_separator_add(col);
	atom_widget *ih = atom_label_add(col, "I/O & BUS CONTROLLERS");
	atom_style(ih, "sysinfo-heading");
	atom_widget *irow = atom_box_add(col, ATOM_HORIZONTAL);
	atom_box_padding_set(irow, 0);
	atom_box_spacing_set(irow, 16);
	atom_widget *il = atom_box_add(irow, ATOM_VERTICAL);
	atom_expand(il, 1, 0);
	atom_box_padding_set(il, 0);
	atom_box_spacing_set(il, 2);
	atom_widget *ir = atom_box_add(irow, ATOM_VERTICAL);
	atom_expand(ir, 1, 0);
	atom_box_padding_set(ir, 0);
	atom_box_spacing_set(ir, 2);
	pair(il, "Ethernet", dock_json_str(io, "ethernet", "--"), false);
	pair(il, "Wireless", dock_json_str(io, "wifi", "--"), false);
	g_autofree char *net_s = NULL;
	if (json_object_get_boolean(dock_json_member(network, "available"))) {
		g_autofree char *rx = fmt_num(network, "rx_kbps", "", 1);
		g_autofree char *tx = fmt_num(network, "tx_kbps", "", 1);
		net_s = g_strdup_printf("%s \xe2\x86\x93%s \xe2\x86\x91%s KB/s",
			dock_json_str(network, "iface", "?"), rx, tx);
	} else {
		net_s = g_strdup("unavailable");
	}
	pair(il, "Net rate", net_s, false);
	pair(ir, "Graphics", dock_json_str(io, "graphics", "--"), false);
	pair(ir, "HD Audio", dock_json_str(io, "audio", "--"), false);
	json_object *usb = dock_json_member(io, "usb_peripherals");
	if (json_object_is_type(usb, json_type_array) && json_object_array_length(usb) > 0) {
		GString *joined = g_string_new(NULL);
		for (size_t i = 0; i < json_object_array_length(usb); i++) {
			if (joined->len)
				g_string_append(joined, ", ");
			g_string_append(joined, json_object_get_string(json_object_array_get_idx(usb, i)));
		}
		pair(col, "Connected USB", joined->str, false);
		g_string_free(joined, true);
	}

	atom_separator_add(col);
	atom_widget *btop = dock_button_add(col, "Open System Monitor (btop)", open_btop, NULL);
	if (btop) {
		atom_expand(btop, 1, 0);
		atom_style(btop, "sysinfo-action");
	}
	atom_widget *ver = atom_label_add(col, "fred.sysinfo v" SYSINFO_VERSION);
	atom_style(ver, "small");
}

static bool panel_refresh_tick(void *unused)
{
	(void)unused;
	if (!open_panel)
		return false;
	refresh_internal(false);
	render_panel();
	return true;
}

static bool phrase_tick(void *unused)
{
	(void)unused;
	if (!open_panel)
		return false;
	open_panel->phrase_index++;
	if (open_panel->phrase_label) {
		g_autofree char *phrase = g_strdup(phrases[open_panel->phrase_index % G_N_ELEMENTS(phrases)]);
		for (char *p = phrase; *p; p++)
			*p = (char)g_ascii_toupper(*p);
		atom_label_text_set(open_panel->phrase_label, phrase);
	}
	return true;
}

static void panel_destroyed(atom_widget *widget, void *data)
{
	(void)widget;
	struct panel_view *view = data;
	if (view->refresh_timer)
		atom_loop_timer_cancel(atom_main_loop(), view->refresh_timer);
	if (view->phrase_timer)
		atom_loop_timer_cancel(atom_main_loop(), view->phrase_timer);
	if (open_panel == view)
		open_panel = NULL;
	g_free(view);
}

bool sysinfo_panel(atom_widget *parent, void (*close_cb)(void))
{
	if (!parent) {
		if (open_panel)
			render_panel();
		return open_panel != NULL;
	}
	atom_widget *root = atom_box_add(parent, ATOM_VERTICAL);
	if (!root)
		return false;
	atom_expand(root, 1, 1);
	atom_box_padding_set(root, 0);
	struct panel_view *view = g_new0(struct panel_view, 1);
	view->root = root;
	view->close_cb = close_cb;
	if (atom_on(root, ATOM_DESTROY, panel_destroyed, view) != 0) {
		g_free(view);
		atom_del(root);
		return false;
	}
	open_panel = view;
	refresh_internal(false);
	render_panel();
	view->refresh_timer = atom_loop_timer(atom_main_loop(), PANEL_REFRESH_MS, panel_refresh_tick, NULL);
	view->phrase_timer = atom_loop_timer(atom_main_loop(), PHRASE_MS, phrase_tick, NULL);
	return true;
}

/* ---------- public API ---------- */

void sysinfo_refresh(void)
{
	refresh_internal(false);
	if (open_panel)
		render_panel();
}

const char *sysinfo_tooltip(void)
{
	if (enabled && (!stats || now_ms() - last_probe_ms > TOOLTIP_STALE_MS))
		refresh_internal(false);
	return tooltip ? tooltip : "System Hardware\n\nfred.sysinfo v" SYSINFO_VERSION;
}

void sysinfo_update(json_object *settings, bool active)
{
	(void)settings;
	bool was = enabled;
	enabled = active;
	offline = g_strcmp0(g_getenv("TAMLINUX_SYSINFO_OFFLINE"), "1") == 0;
	if (!enabled) {
		g_clear_pointer(&profile_job, tam_exec_finish);
		return;
	}
	if (!was || !stats)
		refresh_internal(true);
}

void sysinfo_start(void (*changed)(void))
{
	changed_cb = changed;
	offline = g_strcmp0(g_getenv("TAMLINUX_SYSINFO_OFFLINE"), "1") == 0;
}

void sysinfo_stop(void)
{
	g_clear_pointer(&profile_job, tam_exec_finish);
	json_object_put(stats);
	stats = NULL;
	g_clear_pointer(&tooltip, g_free);
	g_clear_pointer(&cache_override, g_free);
	changed_cb = NULL;
	enabled = false;
	open_panel = NULL;
}
