/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "sysinfo-widget.h"
#include "dock-util.h"
#include "dock-data.h"
#include <sys/param.h>
#include "power-profiles.h"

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
	size_t refresh_timer;
	size_t phrase_timer;
	size_t phrase_index;
};

static bool enabled;
static bool offline;
static void (*changed_cb)(void);
static dock_json *stats;
static char *tooltip;
static int64_t last_probe_ms;
static struct panel_view *open_panel;
static char *cache_override;

/* ---------- small helpers ---------- */

static int compare_string_slots(const void *a, const void *b)
{
	return dock_strcmp(*(char *const *)a, *(char *const *)b);
}

static bool is_directory(const char *path)
{
	struct stat info;
	return path && stat(path, &info) == 0 && S_ISDIR(info.st_mode);
}

static int64_t now_ms(void)
{
	return dock_wall_us() / 1000;
}

static char *read_file_trim(const char *path, const char *fallback)
{
	DOCK_OWNED(char) *raw = NULL;
	size_t len = 0;
	if (!path || !(raw = tam_fs_read(path, 1 << 20, &len)) || !raw)
		return dock_duplicate(fallback ? fallback : "");
	dock_strip(raw);
	return dock_take_string(&raw);
}

static char *read_child(const char *dir, const char *name, const char *fallback)
{
	DOCK_OWNED(char) *path = dock_path(dir, name, NULL);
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
		return dock_duplicate("");
	dock_text *out = dock_text_new(NULL);
	bool space = false;
	for (const char *p = s; *p; p++) {
		if (ascii_space(*p)) {
			space = dock_text_len(out) > 0;
			continue;
		}
		if (space) {
			dock_text_char(out, ' ');
			space = false;
		}
		dock_text_char(out, *p);
	}
	return dock_text_take(out);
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
		return dock_duplicate(cache_override);
	const char *runtime = getenv("XDG_RUNTIME_DIR");
	if (runtime && *runtime && is_directory(runtime))
		return dock_path(runtime, "tamlinux", "sysinfo", NULL);
	const char *cache = getenv("XDG_CACHE_HOME");
	if (cache && *cache)
		return dock_path(cache, "tamlinux", "sysinfo", NULL);
	DOCK_OWNED(char) *home = dock_home_dir();
	return dock_path(home, ".cache", "tamlinux", "sysinfo", NULL);
}

static bool safe_cache_name(const char *name)
{
	return name && *name && strcmp(name, ".") && strcmp(name, "..") &&
		strchr(name, '/') == NULL;
}

static int open_cache_dir(void)
{
	DOCK_OWNED(char) *path = cache_dir_path();
	if (!tam_fs_mkdir_p(path, 0700) && errno != EEXIST)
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
	uint32_t rnd;
	if (tam_random_bytes(&rnd, sizeof rnd) < 0) {
		close(dfd);
		return false;
	}
	DOCK_OWNED(char) *temp = dock_format(".%s.%08x.tmp", name, rnd);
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

static char *read_private_file(const char *name, double max_age, size_t *length)
{
	if (!safe_cache_name(name))
		return NULL;
	int dfd = open_cache_dir();
	if (dfd < 0)
		return NULL;
	char *out = NULL;
	int fd = openat(dfd, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
	if (fd >= 0) {
		struct stat st;
		if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) &&
		    st.st_uid == getuid() && (st.st_mode & 077) == 0 &&
		    st.st_size <= MAX_CACHE_BYTES &&
		    (max_age < 0 || (time(NULL) - st.st_mtime) <= max_age)) {
			DOCK_OWNED(char) *buf = malloc((size_t)st.st_size + 1);
			ssize_t n = buf ? read(fd, buf, (size_t)st.st_size) : -1;
			if (n == st.st_size) {
				buf[n] = '\0';
				out = dock_take_string(&buf);
				*length = (size_t)n;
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
		return dock_format("%dd %dh %dm", days, total_h % 24, mins);
	return dock_format("%dh %dm", total_h, mins);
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

static char *format_temp(dock_json *obj, const char *key)
{
	dock_json *v = dock_json_member(obj, key);
	if (!dock_json_is_type(v, DOCK_JSON_DOUBLE) && !dock_json_is_type(v, DOCK_JSON_INT))
		return dock_duplicate("--");
	return dock_format("%.1f\xc2\xb0""C", dock_json_get_double(v));
}

static char *build_tooltip(dock_json *doc)
{
	dock_json *system = dock_json_member(doc, "system");
	dock_json *cpu = dock_json_member(doc, "cpu");
	dock_json *memory = dock_json_member(doc, "memory");
	dock_json *storage = dock_json_member(doc, "storage");
	dock_json *network = dock_json_member(doc, "network");
	const char *vendor = dock_json_str(system, "vendor", "");
	const char *product = dock_json_str(system, "product", "");
	DOCK_OWNED(char) *prod = (*product)
		? dock_format("%s%s%s", vendor, *vendor ? " " : "", product)
		: dock_duplicate("System Hardware");
	DOCK_OWNED(char) *cpu_s = NULL;
	dock_json *usage = dock_json_member(cpu, "usage_percent");
	if (dock_json_is_type(usage, DOCK_JSON_DOUBLE) || dock_json_is_type(usage, DOCK_JSON_INT))
		cpu_s = dock_format("%.1f%%", dock_json_get_double(usage));
	else
		cpu_s = dock_duplicate("--");
	DOCK_OWNED(char) *ram_s = NULL;
	dock_json *avail = dock_json_member(memory, "avail_gb");
	if (dock_json_is_type(avail, DOCK_JSON_DOUBLE) || dock_json_is_type(avail, DOCK_JSON_INT))
		ram_s = dock_format("%.1f GB available", dock_json_get_double(avail));
	else
		ram_s = dock_duplicate("--");
	DOCK_OWNED(char) *disk_s = NULL;
	dock_json *free_gb = dock_json_member(storage, "free_gb");
	if (dock_json_is_type(free_gb, DOCK_JSON_DOUBLE) || dock_json_is_type(free_gb, DOCK_JSON_INT))
		disk_s = dock_format("%.1f GB free", dock_json_get_double(free_gb));
	else
		disk_s = dock_duplicate("--");
	DOCK_OWNED(char) *net_s = NULL;
	if (dock_json_get_boolean(dock_json_member(network, "available"))) {
		const char *iface = dock_json_str(network, "iface", "?");
		dock_json *rx = dock_json_member(network, "rx_kbps");
		dock_json *tx = dock_json_member(network, "tx_kbps");
		DOCK_OWNED(char) *rx_s = (dock_json_is_type(rx, DOCK_JSON_DOUBLE) ||
			dock_json_is_type(rx, DOCK_JSON_INT))
			? dock_format("%.1f", dock_json_get_double(rx)) : dock_duplicate("--");
		DOCK_OWNED(char) *tx_s = (dock_json_is_type(tx, DOCK_JSON_DOUBLE) ||
			dock_json_is_type(tx, DOCK_JSON_INT))
			? dock_format("%.1f", dock_json_get_double(tx)) : dock_duplicate("--");
		net_s = dock_format("%s \xe2\x86\x93%s \xe2\x86\x91%s KB/s", iface, rx_s, tx_s);
	} else {
		net_s = dock_duplicate("net unavailable");
	}
	return dock_format("%s\nCPU %s \xc2\xb7 RAM %s \xc2\xb7 Disk %s \xc2\xb7 %s\n\nfred.sysinfo v%s",
		prod, cpu_s, ram_s, disk_s, net_s, SYSINFO_VERSION);
}

/* ---------- probe ---------- */

static void set_str(dock_json *obj, const char *key, const char *value)
{
	dock_json_object_add(obj, key, dock_json_new_string(value ? value : ""));
}

static void set_int(dock_json *obj, const char *key, int value)
{
	dock_json_object_add(obj, key, dock_json_new_int(value));
}

static void set_double(dock_json *obj, const char *key, double value)
{
	dock_json_object_add(obj, key, dock_json_new_double(value));
}

static void set_null(dock_json *obj, const char *key)
{
	dock_json_object_add(obj, key, dock_json_new_null());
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
	DOCK_OWNED(char) *clean = join_spaced(model);
	dock_copy(model, clean, 256);
	if (dock_has_prefix(model, "AMD "))
		memmove(model, model + 4, strlen(model + 4) + 1);
	else if (dock_has_prefix(model, "Intel "))
		memmove(model, model + 6, strlen(model + 6) + 1);
}

static void collect_core_id(const char *path, void *data)
{
	dock_table *ids = data;
	DOCK_OWNED(char) *v = read_file_trim(path, "");
	if (*v)
		dock_table_put(ids, v, NULL);
}

struct cache_acc {
	dock_table *slices;
};

static void collect_cache_index(const char *path, void *data)
{
	struct cache_acc *acc = data;
	DOCK_OWNED(char) *lvl = read_child(path, "level", "");
	DOCK_OWNED(char) *sz = read_child(path, "size", "");
	DOCK_OWNED(char) *cid = read_child(path, "id", "");
	if (!*lvl || !*sz)
		return;
	DOCK_OWNED(char) *base = dock_basename(path);
	DOCK_OWNED(char) *key = dock_format("%s:%s", lvl, *cid ? cid : base);
	dock_table_put(acc->slices, key, dock_take_string(&sz));
}

static dock_json *cpu_static(void)
{
	dock_json *cpu = dock_json_new_object();
	char full[256] = "Generic CPU";
	int threads = 0;
	DOCK_OWNED(char) *cpuinfo = NULL;
	if ((cpuinfo = tam_fs_read("/proc/cpuinfo", 1 << 20, NULL)) && cpuinfo) {
		DOCK_OWNED(string_list) lines = dock_split(cpuinfo, "\n", -1);
		for (int i = 0; lines[i]; i++) {
			if (dock_has_prefix(lines[i], "processor"))
				threads++;
			if ((!strcmp(full, "Generic CPU")) &&
			    (dock_has_prefix(lines[i], "model name") ||
			     dock_has_prefix(lines[i], "Processor") ||
			     dock_has_prefix(lines[i], "Model"))) {
				char *colon = strchr(lines[i], ':');
				if (colon) {
					dock_copy(full, colon + 1, sizeof(full));
					dock_strip(full);
				}
			}
		}
	}
	if (threads <= 0)
		threads = (int)sysconf(_SC_NPROCESSORS_ONLN);
	DOCK_OWNED(dock_table) *cores = dock_table_new(false);
	glob_foreach("/sys/devices/system/cpu/cpu[0-9]*/topology/core_id", collect_core_id, cores);
	int core_count = (int)tam_map_len(cores ? cores->map : NULL);
	if (core_count <= 0)
		core_count = threads;
	char short_model[256];
	dock_copy(short_model, full, sizeof(short_model));
	short_cpu_model(short_model);
	if (!*short_model)
		dock_copy(short_model, full, sizeof(short_model));

	DOCK_OWNED(dock_table) *slices = dock_table_new(true);
	struct cache_acc acc = { .slices = slices };
	glob_foreach("/sys/devices/system/cpu/cpu[0-9]*/cache/index*", collect_cache_index, &acc);
	long totals[10] = {0};
	tam_map_iter_t it = TAM_MAP_ITER_INIT;
	tam_sv_t key_view;
	void *v;
	while (slices && tam_map_next(slices->map, &it, &key_view, &v)) {
		const char *key = key_view.ptr;
		const char *sz = v;
		char lvl[8] = {0};
		sscanf(key, "%7[^:]", lvl);
		int num = 0;
		char unit = 'K';
		if (sscanf(sz, "%d%c", &num, &unit) < 1)
			continue;
		unit = (char)ascii_upper(unit);
		long bytes = num;
		if (unit == 'K')
			bytes *= 1024;
		else if (unit == 'M')
			bytes *= 1024 * 1024;
		char *end;
		long level = strtol(lvl, &end, 10);
		if (end != lvl && !*end && level > 0 && level < 10 &&
		    bytes > 0 && totals[level] <= LONG_MAX - bytes)
			totals[level] += bytes;
	}
	dock_text *cache = dock_text_new(NULL);
	for (size_t i = 1; i < 10; ++i) {
		long bytes = totals[i];
		if (!bytes)
			continue;
		if (dock_text_len(cache))
			dock_text_append(cache, " / ");
		if (bytes >= 1024 * 1024)
			dock_text_printf(cache, "%ldM", (long)llround(bytes / (1024.0 * 1024.0)));
		else
			dock_text_printf(cache, "%ldK", (long)llround(bytes / 1024.0));
	}
	if (!dock_text_len(cache))
		dock_text_assign(cache, "--");

	DOCK_OWNED(char) *min_f = read_file_trim(
		"/sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_min_freq", "400000");
	DOCK_OWNED(char) *max_f = read_file_trim(
		"/sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq", "4000000");
	struct utsname uts;
	uname(&uts);

	set_str(cpu, "model", short_model);
	set_str(cpu, "full_model", full);
	set_int(cpu, "cores", core_count);
	set_int(cpu, "threads", threads);
	DOCK_OWNED(char) *topo = dock_format("%dC / %dT", core_count, threads);
	set_str(cpu, "topology", topo);
	set_str(cpu, "architecture", uts.machine);
	set_str(cpu, "cache", cache->text);
	set_int(cpu, "min_limit_mhz", (int)llround(parse_double(min_f, 400000) / 1000.0));
	set_int(cpu, "max_limit_mhz", (int)llround(parse_double(max_f, 4000000) / 1000.0));
	dock_text_free(cache);
	return cpu;
}

static dock_json *dmi_static(void)
{
	dock_json *sys = dock_json_new_object();
	const char *base = "/sys/class/dmi/id";
	DOCK_OWNED(char) *vendor = read_child(base, "sys_vendor", "Unknown Vendor");
	DOCK_OWNED(char) *product = read_child(base, "product_name", "Standard PC");
	DOCK_OWNED(char) *board = read_child(base, "board_name", "Motherboard");
	DOCK_OWNED(char) *bios_ver = read_child(base, "bios_version", "--");
	DOCK_OWNED(char) *bios_date = read_child(base, "bios_date", "--");
	DOCK_OWNED(char) *ec = read_child(base, "ec_firmware_release", "");
	DOCK_OWNED(char) *chassis_raw = read_child(base, "chassis_type", "3");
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
	DOCK_OWNED(char) *ec_ver = (*ec) ? dock_format("v%s", ec) : dock_duplicate("--");
	set_str(sys, "ec_version", ec_ver);
	DOCK_OWNED(char) *chassis = dock_format("%s (%s)", chassis_name, uts.machine);
	set_str(sys, "chassis", chassis);
	return sys;
}

static char *root_disk_model(void)
{
	DOCK_OWNED(char) *mounts = NULL;
	char root_dev[256] = "";
	if ((mounts = tam_fs_read("/proc/mounts", 1 << 20, NULL)) && mounts) {
		DOCK_OWNED(string_list) lines = dock_split(mounts, "\n", -1);
		for (int i = 0; lines[i]; i++) {
			DOCK_OWNED(string_list) parts = dock_split(lines[i], " \t", 3);
			if (parts[0] && parts[1] && !strcmp(parts[1], "/")) {
				dock_copy(root_dev, parts[0], sizeof(root_dev));
				break;
			}
		}
	}
	char disk[128] = "";
	if (dock_has_prefix(root_dev, "/dev/")) {
		DOCK_OWNED(char) *real = dock_read_link(root_dev);
		DOCK_OWNED(char) *base = dock_basename(real ? real : root_dev);
		DOCK_OWNED(char) *slaves = dock_format("/sys/block/%s/slaves", base);
		if (is_directory(slaves)) {
			DOCK_OWNED(DIR) *d = opendir(slaves);
			const char *name = d ? dock_dir_next(d) : NULL;
			if (name)
				dock_copy(disk, name, sizeof(disk));
		} else {
			dock_copy(disk, base, sizeof(disk));
		}
	}
	if (dock_has_prefix(disk, "nvme")) {
		char keep[32];
		if (sscanf(disk, "%31[^p]", keep) == 1)
			dock_copy(disk, keep, sizeof(disk));
	} else {
		size_t n = 0;
		while (disk[n] && ascii_alpha(disk[n]))
			n++;
		disk[n] = '\0';
	}
	DOCK_OWNED(char) *model = NULL;
	if (*disk) {
		DOCK_OWNED(char) *p = dock_format("/sys/block/%s/device/model", disk);
		model = read_file_trim(p, "");
	}
	if (!model || !*model) {
		DOCK_OWNED(DIR) *block = opendir("/sys/block");
		const char *name;
		while (block && (name = dock_dir_next(block))) {
			if (!dock_has_prefix(name, "nvme") && !dock_has_prefix(name, "sd"))
				continue;
			if (strchr(name, 'p'))
				continue;
			DOCK_OWNED(char) *p = dock_format("/sys/block/%s/device/model", name);
			free(model);
			model = read_file_trim(p, "");
			if (model && *model)
				break;
		}
	}
	DOCK_OWNED(char) *clean = join_spaced(model && *model ? model : "System Drive");
	if (strcasestr(clean, "KINGSTON OM3PGP4"))
		return dock_duplicate("Kingston OM3PGP4 (1TB NVMe)");
	return dock_take_string(&clean);
}

static char *clean_pci_name(const char *cls, const char *vendor, const char *device)
{
	DOCK_OWNED(char) *desc = NULL;
	if (vendor && *vendor && device && strcasestr(device, vendor))
		desc = dock_duplicate(device);
	else
		desc = dock_format("%s %s", vendor ? vendor : "", device ? device : "");
	dock_text *s = dock_text_new(desc);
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
		while ((hit = strcasestr(s->text, pats[i]))) {
			size_t len = strlen(reps[i]);
			size_t pattern_len = strlen(pats[i]);
			memcpy(hit, reps[i], len);
			memset(hit + len, ' ', pattern_len - len);
		}
	}
	DOCK_OWNED(char) *out = join_spaced(s->text);
	dock_text_free(s);
	if (strstr(out, "RTL8125"))
		return dock_duplicate("Realtek RTL8125 2.5GbE");
	if (strstr(out, "AX210"))
		return dock_duplicate("Intel Wi-Fi 6E AX210");
	if (strstr(out, "Lucienne"))
		return dock_duplicate("AMD Radeon Vega (Lucienne)");
	if (strstr(out, "HDMI/DP Audio") || strstr(out, "HD Audio"))
		return dock_duplicate("AMD HD Audio");
	return dock_take_string(&out);
	(void)cls;
}

static dock_list *split_mm_fields(const char *line)
{
	dock_list *fields = dock_list_new(free);
	const char *p = line;
	while (*p) {
		while (*p && ascii_space(*p))
			p++;
		if (!*p)
			break;
		if (*p == '"') {
			p++;
			dock_text *field = dock_text_new(NULL);
			while (*p && *p != '"') {
				if (*p == '\\' && p[1]) {
					p++;
					dock_text_char(field, *p++);
				} else {
					dock_text_char(field, *p++);
				}
			}
			if (*p == '"')
				p++;
			dock_list_add(fields, dock_text_take(field));
		} else {
			const char *start = p;
			while (*p && !ascii_space(*p))
				p++;
			dock_list_add(fields, strndup(start, (size_t)(p - start)));
		}
	}
	return fields;
}

static dock_json *pci_static(void)
{
	dock_list *eth = dock_list_new(free);
	dock_list *wifi = dock_list_new(free);
	dock_list *gpu = dock_list_new(free);
	dock_list *audio = dock_list_new(free);
	if ((access("/usr/bin/lspci", X_OK) == 0)) {
		const char *argv[] = {"/usr/bin/env", "-i", "PATH=/usr/bin:/bin", "LC_ALL=C.UTF-8",
			"/usr/bin/lspci", "-mm", NULL};
		tam_exec_opts_t opts = { .timeout_ms = 1500, .max_output = MAX_CACHE_BYTES };
		tam_exec_result_t res = tam_exec_opts(argv, &opts);
		if (res.exit_code == 0 && res.stdout_buf) {
			DOCK_OWNED(string_list) lines = dock_split(res.stdout_buf, "\n", -1);
			for (int i = 0; lines[i]; i++) {
				if (!*lines[i])
					continue;
				DOCK_OWNED(dock_list) *fields = split_mm_fields(lines[i]);
				if (fields->len < 4)
					continue;
				const char *cls = (fields)->data[1];
				const char *vendor = (fields)->data[2];
				const char *device = (fields)->data[3];
				DOCK_OWNED(char) *cleaned = clean_pci_name(cls, vendor, device);
				if (strstr(cls, "Ethernet"))
					dock_list_add(eth, dock_take_string(&cleaned));
				else if (strstr(cls, "Network controller") || strstr(cls, "Wireless"))
					dock_list_add(wifi, dock_take_string(&cleaned));
				else if (strstr(cls, "VGA") || strstr(cls, "3D") || strstr(cls, "Display"))
					dock_list_add(gpu, dock_take_string(&cleaned));
				else if (strstr(cls, "Audio"))
					dock_list_add(audio, dock_take_string(&cleaned));
			}
		}
		tam_exec_result_free(&res);
	}
	dock_text *eth_summary = dock_text_new(NULL);
	for (size_t i = 0; i < eth->len; ++i) {
		const char *name = eth->data[i];
		bool seen = false;
		size_t count = 1;
		for (size_t j = 0; j < i; ++j)
			seen |= !strcmp(name, eth->data[j]);
		if (seen)
			continue;
		for (size_t j = i + 1; j < eth->len; ++j)
			count += !strcmp(name, eth->data[j]);
		if (dock_text_len(eth_summary))
			dock_text_append(eth_summary, ", ");
		if (count > 1)
			dock_text_printf(eth_summary, "%zux ", count);
		dock_text_append(eth_summary, name);
	}
	if (!dock_text_len(eth_summary))
		dock_text_assign(eth_summary, "--");
	dock_json *pci = dock_json_new_object();
	set_str(pci, "ethernet", eth_summary->text);
	set_str(pci, "wifi", wifi->len ? (wifi)->data[0] : "--");
	set_str(pci, "graphics", gpu->len ? (gpu)->data[0] : "Integrated Graphics");
	set_str(pci, "audio", audio->len ? (audio)->data[0] : "HD Audio");
	dock_text_free(eth_summary);
	dock_list_free(eth);
	dock_list_free(wifi);
	dock_list_free(gpu);
	dock_list_free(audio);
	return pci;
}

static dock_json *static_data(bool force)
{
	if (!force) {
		size_t len = 0;
		DOCK_OWNED(char) *cached = read_private_file("static_cache.json", STATIC_CACHE_TTL, &len);
		if (cached) {
			const char *bytes = cached;
			dock_json *doc = dock_json_parse_strict(bytes, len, DOCK_JSON_OBJECT);
			if (doc && dock_json_member(doc, "cpu") && dock_json_member(doc, "system"))
				return doc;
			dock_json_put(doc);
		}
	}
	dock_json *data = dock_json_new_object();
	dock_json_object_add(data, "cpu", cpu_static());
	dock_json_object_add(data, "system", dmi_static());
	DOCK_OWNED(char) *disk = root_disk_model();
	set_str(data, "storage_model", disk);
	dock_json_object_add(data, "pci", pci_static());
	const char *dump = dock_json_format(data, DOCK_JSON_COMPACT);
	if (dump)
		write_private_file("static_cache.json", dump, strlen(dump));
	return data;
}

static void collect_freq(const char *path, void *data)
{
	tam_vec_t *freqs = data;
	DOCK_OWNED(char) *raw = read_file_trim(path, "");
	double v = parse_double(raw, 0) / 1000.0;
	if (v > 0)
		tam_vec_push(freqs, &v);
}

static char *read_power_profile(void)
{
	if (!offline && dock_profiles_current()->active[0])
		return strdup(dock_profiles_current()->active);
	DOCK_OWNED(char) *sysfs = read_file_trim("/sys/firmware/acpi/platform_profile", "");
	if (*sysfs)
		return dock_take_string(&sysfs);
	DOCK_OWNED(char) *ini = read_file_trim("/var/lib/power-profiles-daemon/state.ini", "");
	if (*ini) {
		DOCK_OWNED(string_list) lines = dock_split(ini, "\n", -1);
		for (int i = 0; lines[i]; i++) {
			const char *line = lines[i];
			while (ascii_space(*line))
				line++;
			if (dock_has_prefix(line, "Profile="))
				return dock_duplicate(line + 8);
		}
	}
	return dock_duplicate("balanced");
}

static size_t parse_proc_stat_cpu(const char *stat, double out[7])
{
	if (!stat || !dock_has_prefix(stat, "cpu "))
		return 0;
	const char *p = stat + 4;
	size_t n = 0;
	while (*p && *p != '\n' && n < 7) {
		while (*p == ' ' || *p == '\t')
			p++;
		if (!*p || *p == '\n')
			break;
		char *end = NULL;
		double v = strtod(p, &end);
		if (end == p)
			break;
		out[n++] = v;
		p = end;
	}
	return n;
}

static dock_json *dynamic_cpu(dock_json *cpu_static_obj)
{
	dock_json *cpu = dock_json_new_object();
	dock_json_object_foreach(cpu_static_obj, key, val) {
		dock_json_object_add(cpu, key, dock_json_get(val));
	}
	DOCK_OWNED(tam_vec_t) *freqs = dock_vec_new(sizeof(double));
	glob_foreach("/sys/devices/system/cpu/cpu[0-9]*/cpufreq/scaling_cur_freq", collect_freq, freqs);
	double avg = 0, min_f = 0, max_f = 0;
	if (freqs->len) {
		min_f = max_f = DOCK_VEC_AT(freqs, double, 0);
		for (size_t i = 0; i < freqs->len; i++) {
			double f = DOCK_VEC_AT(freqs, double, i);
			avg += f;
			if (f < min_f)
				min_f = f;
			if (f > max_f)
				max_f = f;
		}
		avg /= freqs->len;
	}
	DOCK_OWNED(char) *gov = read_file_trim(
		"/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor", "performance");
	set_int(cpu, "avg_freq_mhz", (int)llround(avg));
	set_int(cpu, "min_freq_mhz", (int)llround(min_f));
	set_int(cpu, "max_freq_mhz", (int)llround(max_f));
	set_str(cpu, "governor", gov);

	double cur[7] = {0};
	DOCK_OWNED(char) *stat = read_file_trim("/proc/stat", "");
	size_t nvals = parse_proc_stat_cpu(stat, cur);
	double usage = -1.0;
	double now = (double)dock_wall_us() / 1000000.0;
	size_t len = 0;
	DOCK_OWNED(char) *cached = read_private_file("cpu_stat.json", 60.0, &len);
	if (cached && nvals >= 4) {
		const char *bytes = cached;
		dock_json *old = dock_json_parse_strict(bytes, len, DOCK_JSON_OBJECT);
		dock_json *vals = dock_json_member(old, "vals");
		double prev_time = dock_json_num(old, "time", 0);
		double dt = now - prev_time;
		if (dock_json_is_type(vals, DOCK_JSON_ARRAY) && dt >= 0.05 && dt <= 60.0) {
			size_t pn = dock_json_array_length(vals);
			double prev[7] = {0};
			size_t use = MIN(pn, nvals);
			for (size_t i = 0; i < use; i++)
				prev[i] = dock_json_get_double(dock_json_array_get_idx(vals, i));
			usage = cpu_usage_from_delta(prev, cur, use);
		}
		dock_json_put(old);
	}
	if (usage < 0.0 && nvals >= 4) {
		struct timespec ts = { .tv_sec = 0, .tv_nsec = 40 * 1000 * 1000 };
		nanosleep(&ts, NULL);
		DOCK_OWNED(char) *stat2 = read_file_trim("/proc/stat", "");
		double cur2[7] = {0};
		size_t n2 = parse_proc_stat_cpu(stat2, cur2);
		usage = cpu_usage_from_delta(cur, cur2, MIN(nvals, n2));
		memcpy(cur, cur2, sizeof(cur));
		nvals = n2;
		now = (double)dock_wall_us() / 1000000.0;
	}
	if (usage < 0.0)
		usage = 0.0;
	set_double(cpu, "usage_percent", round(usage * 10.0) / 10.0);

	dock_json *store = dock_json_new_object();
	dock_json *arr = dock_json_new_array();
	for (size_t i = 0; i < nvals; i++)
		dock_json_array_add(arr, dock_json_new_double(cur[i]));
	dock_json_object_add(store, "vals", arr);
	set_double(store, "time", now);
	const char *dump = dock_json_format(store, DOCK_JSON_COMPACT);
	if (dump)
		write_private_file("cpu_stat.json", dump, strlen(dump));
	dock_json_put(store);

	struct sysinfo si;
	DOCK_OWNED(char) *load_str = NULL;
	if (sysinfo(&si) == 0) {
		const double scale = (double)(1UL << SI_LOAD_SHIFT);
		load_str = dock_format("%.2f, %.2f, %.2f",
			si.loads[0] / scale, si.loads[1] / scale, si.loads[2] / scale);
	} else {
		load_str = dock_duplicate("0.00, 0.00, 0.00");
	}
	set_str(cpu, "load_avg", load_str);
	DOCK_OWNED(char) *profile = read_power_profile();
	set_str(cpu, "power_profile", profile);
	return cpu;
}

static void scan_hwmon(dock_json *temps, dock_json *gpu_telem)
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
	tam_vec_t *lan = dock_vec_new(sizeof(double));
	DOCK_OWNED(DIR) *dir = opendir("/sys/class/hwmon");
	const char *name;
	dock_list *entries = dock_list_new(free);
	while (dir && (name = dock_dir_next(dir)))
		dock_list_add(entries, dock_duplicate(name));
	dock_list_sort(entries, compare_string_slots);
	for (size_t i = 0; i < entries->len; i++) {
		DOCK_OWNED(char) *path = dock_path("/sys/class/hwmon",
			(entries)->data[i], NULL);
		DOCK_OWNED(char) *hname = read_child(path, "name", "");
		if (!strcmp(hname, "k10temp") || !strcmp(hname, "zenpower") ||
		    !strcmp(hname, "coretemp") || !strcmp(hname, "cpu_thermal") ||
		    !strcmp(hname, "soc_thermal")) {
			DOCK_OWNED(DIR) *tdir = opendir(path);
			dock_list *temps_paths = dock_list_new(free);
			const char *tn;
			while (tdir && (tn = dock_dir_next(tdir))) {
				if (dock_has_prefix(tn, "temp") && dock_has_suffix(tn, "_input"))
					dock_list_add(temps_paths, dock_duplicate(tn));
			}
			dock_list_sort(temps_paths, compare_string_slots);
			for (size_t j = 0; j < temps_paths->len; j++) {
				DOCK_OWNED(char) *raw = read_child(path,
					(temps_paths)->data[j], "");
				double val = round(parse_long(raw, 0) / 1000.0 * 10.0) / 10.0;
				if (val > 0) {
					set_double(temps, "cpu", val);
					break;
				}
			}
			dock_list_free(temps_paths);
		} else if (!strcmp(hname, "amdgpu") || !strcmp(hname, "nouveau") ||
			   !strcmp(hname, "i915") || !strcmp(hname, "xe") || !strcmp(hname, "nvidia")) {
			DOCK_OWNED(char) *raw = read_child(path, "temp1_input", "");
			double val = round(parse_long(raw, 0) / 1000.0 * 10.0) / 10.0;
			if (val > 0)
				set_double(temps, "gpu", val);
			DOCK_OWNED(char) *pwr = read_child(path, "power1_input", "");
			if (*pwr)
				set_double(gpu_telem, "power_w",
					round(parse_long(pwr, 0) / 1000000.0 * 10.0) / 10.0);
			DOCK_OWNED(char) *clk = read_child(path, "freq1_input", "");
			if (*clk)
				set_int(gpu_telem, "clock_mhz",
					(int)llround(parse_long(clk, 0) / 1000000.0));
			DOCK_OWNED(char) *volt = read_child(path, "in0_input", "");
			if (*volt)
				set_double(gpu_telem, "voltage_v",
					round(parse_long(volt, 0) / 1000.0 * 100.0) / 100.0);
		} else if (!strcmp(hname, "nvme")) {
			DOCK_OWNED(char) *raw = read_child(path, "temp1_input", "");
			double val = round(parse_long(raw, 0) / 1000.0 * 10.0) / 10.0;
			if (val > 0)
				set_double(temps, "nvme", val);
		} else if (dock_has_prefix(hname, "iwlwifi")) {
			DOCK_OWNED(char) *raw = read_child(path, "temp1_input", "");
			double val = round(parse_long(raw, 0) / 1000.0 * 10.0) / 10.0;
			if (val > 0)
				set_double(temps, "wifi", val);
		} else if (dock_has_prefix(hname, "r8169") || dock_has_prefix(hname, "e1000") ||
			   dock_has_prefix(hname, "igc")) {
			DOCK_OWNED(char) *raw = read_child(path, "temp1_input", "");
			double val = round(parse_long(raw, 0) / 1000.0 * 10.0) / 10.0;
			if (val > 0)
				tam_vec_push(lan, &val);
		} else if (dock_has_prefix(hname, "acpitz") &&
			   !dock_json_is_type(dock_json_member(temps, "cpu"), DOCK_JSON_DOUBLE)) {
			DOCK_OWNED(char) *raw = read_child(path, "temp1_input", "");
			double val = round(parse_long(raw, 0) / 1000.0 * 10.0) / 10.0;
			if (val > 0)
				set_double(temps, "cpu", val);
		}
	}
	dock_list_free(entries);
	if (lan->len >= 1)
		set_double(temps, "lan1", DOCK_VEC_AT(lan, double, 0));
	if (lan->len >= 2)
		set_double(temps, "lan2", DOCK_VEC_AT(lan, double, 1));
	dock_vec_free(lan);
}

static void memory_storage(dock_json *memory, dock_json *storage, const char *model)
{
	long mem_total = 0, mem_avail = 0, swap_total = 0, swap_free = 0;
	DOCK_OWNED(char) *meminfo = NULL;
	if ((meminfo = tam_fs_read("/proc/meminfo", 1 << 20, NULL)) && meminfo) {
		DOCK_OWNED(string_list) lines = dock_split(meminfo, "\n", -1);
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

static bool netlink_best_iface(char best_iface[64], int64_t *best_rx, int64_t *best_tx)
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
	int64_t best_total = -1;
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
			    dock_has_prefix(iface, "veth") ||
			    dock_has_prefix(iface, "br-"))
				continue;
			int64_t rx = (int64_t)st64.rx_bytes;
			int64_t tx = (int64_t)st64.tx_bytes;
			int64_t total = rx + tx;
			if (total > best_total) {
				best_total = total;
				dock_copy(best_iface, iface, 64);
				*best_rx = rx;
				*best_tx = tx;
			}
		}
	}
	close(fd);
	return best_total >= 0;
}

static dock_json *dynamic_network(void)
{
	dock_json *net = dock_json_new_object();
	set_null(net, "iface");
	set_null(net, "rx_kbps");
	set_null(net, "tx_kbps");
	set_null(net, "rx_bytes");
	set_null(net, "tx_bytes");
	dock_json_object_add(net, "available", dock_json_new_boolean(false));
	char best_iface[64] = "";
	int64_t best_rx = 0, best_tx = 0;
	if (!netlink_best_iface(best_iface, &best_rx, &best_tx) || !*best_iface)
		return net;
	set_str(net, "iface", best_iface);
	dock_json_object_add(net, "rx_bytes", dock_json_new_int64(best_rx));
	dock_json_object_add(net, "tx_bytes", dock_json_new_int64(best_tx));
	dock_json_object_add(net, "available", dock_json_new_boolean(true));
	double now = (double)dock_wall_us() / 1000000.0;
	size_t len = 0;
	DOCK_OWNED(char) *prev_raw = read_private_file("network-counters.json", 30, &len);
	if (prev_raw) {
		const char *bytes = prev_raw;
		dock_json *prev = dock_json_parse_strict(bytes, len, DOCK_JSON_OBJECT);
		if (prev && !strcmp(dock_json_str(prev, "iface", ""), best_iface)) {
			double dt = now - dock_json_num(prev, "t", 0);
			if (dt < 0.05)
				dt = 0.05;
			int64_t prx = dock_json_get_int64(dock_json_member(prev, "rx"));
			int64_t ptx = dock_json_get_int64(dock_json_member(prev, "tx"));
			set_double(net, "rx_kbps", round(MAX(best_rx - prx, 0) / 1024.0 / dt * 10.0) / 10.0);
			set_double(net, "tx_kbps", round(MAX(best_tx - ptx, 0) / 1024.0 / dt * 10.0) / 10.0);
		}
		dock_json_put(prev);
	}
	dock_json *store = dock_json_new_object();
	set_str(store, "iface", best_iface);
	dock_json_object_add(store, "rx", dock_json_new_int64(best_rx));
	dock_json_object_add(store, "tx", dock_json_new_int64(best_tx));
	set_double(store, "t", now);
	const char *dump = dock_json_format(store, DOCK_JSON_COMPACT);
	if (dump)
		write_private_file("network-counters.json", dump, strlen(dump));
	dock_json_put(store);
	return net;
}

static dock_json *usb_peripherals(void)
{
	dock_json *arr = dock_json_new_array();
	DOCK_OWNED(dock_table) *seen = dock_table_new(false);
	DOCK_OWNED(DIR) *dir = opendir("/sys/bus/usb/devices");
	dock_list *names = dock_list_new(free);
	const char *name;
	while (dir && (name = dock_dir_next(dir))) {
		if (!ascii_digit(name[0]))
			continue;
		dock_list_add(names, dock_duplicate(name));
	}
	dock_list_sort(names, compare_string_slots);
	for (size_t i = 0; i < names->len; i++) {
		DOCK_OWNED(char) *base = dock_path("/sys/bus/usb/devices",
			(names)->data[i], NULL);
		DOCK_OWNED(char) *prod_path = dock_path(base, "product", NULL);
		if (!tam_fs_file_exists(prod_path))
			continue;
		DOCK_OWNED(char) *prod = read_file_trim(prod_path, "");
		DOCK_OWNED(char) *mfg = read_child(base, "manufacturer", "");
		DOCK_OWNED(char) *desc = NULL;
		if (*mfg && !strcasestr(prod, mfg))
			desc = dock_format("%s %s", mfg, prod);
		else
			desc = dock_duplicate(prod);
		DOCK_OWNED(char) *clean = join_spaced(desc);
		if (!*clean || strstr(clean, "Host Controller") || strcasestr(clean, "root hub"))
			continue;
		if (dock_table_has(seen, clean))
			continue;
		dock_table_put(seen, clean, NULL);
		dock_json_array_add(arr, dock_json_new_string(clean));
	}
	dock_list_free(names);
	return arr;
}

static dock_json *probe_stats(bool force_static)
{
	dock_json *stat = static_data(force_static);
	dock_json *cpu_s = dock_json_member(stat, "cpu");
	dock_json *system_s = dock_json_member(stat, "system");
	dock_json *pci = dock_json_member(stat, "pci");
	const char *storage_model = dock_json_str(stat, "storage_model", "System Drive");

	dock_json *out = dock_json_new_object();
	dock_json *system = dock_json_new_object();
	dock_json_object_foreach(system_s, key, val)
		dock_json_object_add(system, key, dock_json_get(val));
	struct sysinfo si;
	double up_secs = (sysinfo(&si) == 0 && si.uptime >= 0) ? (double)si.uptime : 0.0;
	DOCK_OWNED(char) *uptime = format_uptime(up_secs);
	set_str(system, "uptime", uptime);
	struct utsname uts;
	uname(&uts);
	DOCK_OWNED(char) *release = dock_duplicate(uts.release);
	char *dash = strchr(release, '-');
	if (dash)
		*dash = '\0';
	DOCK_OWNED(char) *kernel = dock_format("Linux %s", release);
	set_str(system, "kernel", kernel);
	dock_json_object_add(out, "system", system);

	dock_json *cpu = dynamic_cpu(cpu_s);
	dock_json *temps = dock_json_new_object();
	dock_json *gpu_telem = dock_json_new_object();
	scan_hwmon(temps, gpu_telem);
	dock_json *cpu_temp = dock_json_member(temps, "cpu");
	if (dock_json_is_type(cpu_temp, DOCK_JSON_DOUBLE) || dock_json_is_type(cpu_temp, DOCK_JSON_INT))
		dock_json_object_add(cpu, "temp_c", dock_json_get(cpu_temp));
	else
		set_null(cpu, "temp_c");
	dock_json_object_add(out, "cpu", cpu);
	dock_json_object_add(out, "temperatures", temps);

	dock_json *gpu = dock_json_new_object();
	set_str(gpu, "model", dock_json_str(pci, "graphics", "Integrated Graphics"));
	dock_json *gt = dock_json_member(temps, "gpu");
	if (dock_json_is_type(gt, DOCK_JSON_DOUBLE) || dock_json_is_type(gt, DOCK_JSON_INT))
		dock_json_object_add(gpu, "temp_c", dock_json_get(gt));
	else
		set_null(gpu, "temp_c");
	dock_json_object_foreach(gpu_telem, gk, gv)
		dock_json_object_add(gpu, gk, dock_json_get(gv));
	dock_json_put(gpu_telem);
	dock_json_object_add(out, "gpu", gpu);

	dock_json *memory = dock_json_new_object();
	dock_json *storage = dock_json_new_object();
	memory_storage(memory, storage, storage_model);
	dock_json_object_add(out, "memory", memory);
	dock_json_object_add(out, "storage", storage);
	dock_json_object_add(out, "network", dynamic_network());

	dock_json *io = dock_json_new_object();
	set_str(io, "ethernet", dock_json_str(pci, "ethernet", "--"));
	set_str(io, "wifi", dock_json_str(pci, "wifi", "--"));
	set_str(io, "graphics", dock_json_str(pci, "graphics", "Integrated Graphics"));
	set_str(io, "audio", dock_json_str(pci, "audio", "HD Audio"));
	dock_json_object_add(io, "usb_peripherals", usb_peripherals());
	dock_json_object_add(out, "io", io);
	dock_json_put(stat);
	return out;
}

static dock_json *load_offline_fixture(void)
{
	const char *path = getenv("TAMLINUX_SYSINFO_FIXTURE");
	if (!path || !*path || !(path[0] == '/'))
		return NULL;
	return dock_json_read_file(path, MAX_CACHE_BYTES, DOCK_JSON_OBJECT, NULL);
}

static void publish_stats(dock_json *doc)
{
	if (!doc)
		return;
	dock_json_put(stats);
	stats = doc;
	last_probe_ms = now_ms();
	free(tooltip);
	tooltip = build_tooltip(stats);
	if (changed_cb)
		changed_cb();
}

static void refresh_internal(bool force_static)
{
	if (!enabled)
		return;
	dock_json *doc = NULL;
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
	free(data);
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
		char *copy = dock_duplicate(text);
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

static void profiles_changed(void)
{
	refresh_internal(false);
	if (open_panel)
		render_panel();
}

static void set_profile(atom_widget *button, void *data)
{
	const char *profile = data;
	if (!offline && profile && !dock_profiles_set(profile))
		atom_tooltip_show(button, "Power profile is unavailable");
}

static void open_btop(atom_widget *button, void *unused)
{
	(void)unused;
	DOCK_OWNED(char) *helper = dock_tam_helper("tam-launch-terminal");
	const char *argv[] = { helper ? helper : "tam-launch-terminal", "btop", NULL };
	if (tam_spawn_detached(argv) != 0)
		atom_tooltip_show(button, "Could not open btop");
	if (open_panel && open_panel->close_cb)
		open_panel->close_cb();
}

static char *fmt_num(dock_json *obj, const char *key, const char *suffix, int digits)
{
	dock_json *v = dock_json_member(obj, key);
	if (!dock_json_is_type(v, DOCK_JSON_DOUBLE) && !dock_json_is_type(v, DOCK_JSON_INT))
		return dock_duplicate("--");
	if (digits == 0)
		return dock_format("%d%s", (int)llround(dock_json_get_double(v)), suffix);
	DOCK_OWNED(char) *fmt = dock_format("%%.%df%%s", digits);
	return dock_format(fmt, dock_json_get_double(v), suffix);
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

	dock_json *system = dock_json_member(stats, "system");
	dock_json *cpu = dock_json_member(stats, "cpu");
	dock_json *temps = dock_json_member(stats, "temperatures");
	dock_json *gpu = dock_json_member(stats, "gpu");
	dock_json *memory = dock_json_member(stats, "memory");
	dock_json *storage = dock_json_member(stats, "storage");
	dock_json *network = dock_json_member(stats, "network");
	dock_json *io = dock_json_member(stats, "io");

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
	DOCK_OWNED(char) *title = (*product)
		? dock_format("%s%s%s", vendor, *vendor ? " " : "", product)
		: dock_duplicate("System Hardware");
	atom_widget *title_l = atom_label_add(hero_text, title);
	atom_style(title_l, "title");
	DOCK_OWNED(char) *phrase = dock_duplicate(phrases[open_panel->phrase_index % TAM_ARRAY_LEN(phrases)]);
	for (char *p = phrase; *p; p++)
		*p = (char)ascii_upper(*p);
	open_panel->phrase_label = atom_label_add(hero_text, phrase);
	atom_style(open_panel->phrase_label, "small");
	DOCK_OWNED(char) *badge = NULL;
	dock_json *temp_c = dock_json_member(cpu, "temp_c");
	dock_json *avg_mhz = dock_json_member(cpu, "avg_freq_mhz");
	if (dock_json_is_type(temp_c, DOCK_JSON_DOUBLE) || dock_json_is_type(temp_c, DOCK_JSON_INT)) {
		DOCK_OWNED(char) *ghz = (dock_json_is_type(avg_mhz, DOCK_JSON_DOUBLE) ||
			dock_json_is_type(avg_mhz, DOCK_JSON_INT))
			? dock_format("%.1f GHz", dock_json_get_double(avg_mhz) / 1000.0)
			: dock_duplicate(dock_json_str(cpu, "topology", "--"));
		badge = dock_format("%.1f\xc2\xb0""C \xc2\xb7 %s", dock_json_get_double(temp_c), ghz);
	} else {
		badge = dock_duplicate(dock_json_str(cpu, "topology", "--"));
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
	DOCK_OWNED(char) *freq = (dock_json_is_type(avg_mhz, DOCK_JSON_DOUBLE) ||
		dock_json_is_type(avg_mhz, DOCK_JSON_INT))
		? dock_format("%.2f GHz", dock_json_get_double(avg_mhz) / 1000.0) : dock_duplicate("--");
	pair(cpu_l, "Frequency", freq, false);
	dock_json *min_lim = dock_json_member(cpu, "min_limit_mhz");
	dock_json *max_lim = dock_json_member(cpu, "max_limit_mhz");
	DOCK_OWNED(char) *lim = (dock_json_is_type(min_lim, DOCK_JSON_INT) ||
		dock_json_is_type(min_lim, DOCK_JSON_DOUBLE))
		? dock_format("%.2f – %.2f GHz",
			dock_json_get_double(min_lim) / 1000.0,
			dock_json_get_double(max_lim) / 1000.0)
		: dock_duplicate("--");
	pair(cpu_l, "Freq Limits", lim, false);
	dock_json *usage = dock_json_member(cpu, "usage_percent");
	bool usage_urgent = dock_json_is_type(usage, DOCK_JSON_DOUBLE) &&
		dock_json_get_double(usage) > 85.0;
	DOCK_OWNED(char) *usage_s = fmt_num(cpu, "usage_percent", "%", 1);
	/* fmt_num with % suffix is awkward; fix: */
	free(usage_s);
	usage_s = (dock_json_is_type(usage, DOCK_JSON_DOUBLE) || dock_json_is_type(usage, DOCK_JSON_INT))
		? dock_format("%.1f%%", dock_json_get_double(usage)) : dock_duplicate("--");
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
	for (size_t i = 0; i < TAM_ARRAY_LEN(opts); i++) {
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
	DOCK_OWNED(char) *cpu_temp_s = format_temp(temps, "cpu");
	bool temp_urgent = dock_json_is_type(dock_json_member(temps, "cpu"), DOCK_JSON_DOUBLE) &&
		dock_json_get_double(dock_json_member(temps, "cpu")) > 80.0;
	pair(tl, "CPU Temp", cpu_temp_s, temp_urgent);
	DOCK_OWNED(char) *nvme_s = format_temp(temps, "nvme");
	pair(tl, "NVMe Drive", nvme_s, false);
	DOCK_OWNED(char) *lan1_s = format_temp(temps, "lan1");
	pair(tl, "LAN 1", lan1_s, false);
	DOCK_OWNED(char) *pwr_s = fmt_num(gpu, "power_w", " W", 1);
	pair(tl, "GPU Power", pwr_s, false);
	DOCK_OWNED(char) *gpu_temp_s = format_temp(temps, "gpu");
	pair(tr, "GPU Temp", gpu_temp_s, false);
	DOCK_OWNED(char) *wifi_s = format_temp(temps, "wifi");
	pair(tr, "Wi-Fi", wifi_s, false);
	DOCK_OWNED(char) *lan2_s = format_temp(temps, "lan2");
	pair(tr, "LAN 2", lan2_s, false);
	dock_json *clk = dock_json_member(gpu, "clock_mhz");
	dock_json *volt = dock_json_member(gpu, "voltage_v");
	DOCK_OWNED(char) *clk_s = NULL;
	if (dock_json_is_type(clk, DOCK_JSON_INT) || dock_json_is_type(clk, DOCK_JSON_DOUBLE)) {
		if (dock_json_is_type(volt, DOCK_JSON_DOUBLE) || dock_json_is_type(volt, DOCK_JSON_INT))
			clk_s = dock_format("%d MHz (%.2fV)", (int)dock_json_get_double(clk),
				dock_json_get_double(volt));
		else
			clk_s = dock_format("%d MHz", (int)dock_json_get_double(clk));
	} else {
		clk_s = dock_duplicate("--");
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
	DOCK_OWNED(char) *bios = dock_format("%s (%s)",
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
	DOCK_OWNED(char) *ram_use = dock_format("%.1f / %.1f GB (%d%%)",
		dock_json_num(memory, "used_gb", 0), dock_json_num(memory, "total_gb", 0),
		(int)llround(dock_json_num(memory, "used_percent", 0)));
	pair(sl, "RAM In-Use", ram_use, false);
	DOCK_OWNED(char) *ram_av = dock_format("%.1f GB", dock_json_num(memory, "avail_gb", 0));
	pair(sl, "RAM Avail", ram_av, false);
	pair(sl, "Drive Model", dock_json_str(storage, "model", "--"), false);
	DOCK_OWNED(char) *swap = dock_format("%.1f / %.1f GB",
		dock_json_num(memory, "swap_used_gb", 0), dock_json_num(memory, "swap_total_gb", 0));
	pair(sr, "ZRAM / Swap", swap, false);
	DOCK_OWNED(char) *root = dock_format("%.1f / %.1f GB (%d%%)",
		dock_json_num(storage, "used_gb", 0), dock_json_num(storage, "total_gb", 0),
		(int)llround(dock_json_num(storage, "used_percent", 0)));
	pair(sr, "Root (/)", root, false);
	DOCK_OWNED(char) *free_d = dock_format("%.1f GB free", dock_json_num(storage, "free_gb", 0));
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
	DOCK_OWNED(char) *net_s = NULL;
	if (dock_json_get_boolean(dock_json_member(network, "available"))) {
		DOCK_OWNED(char) *rx = fmt_num(network, "rx_kbps", "", 1);
		DOCK_OWNED(char) *tx = fmt_num(network, "tx_kbps", "", 1);
		net_s = dock_format("%s \xe2\x86\x93%s \xe2\x86\x91%s KB/s",
			dock_json_str(network, "iface", "?"), rx, tx);
	} else {
		net_s = dock_duplicate("unavailable");
	}
	pair(il, "Net rate", net_s, false);
	pair(ir, "Graphics", dock_json_str(io, "graphics", "--"), false);
	pair(ir, "HD Audio", dock_json_str(io, "audio", "--"), false);
	dock_json *usb = dock_json_member(io, "usb_peripherals");
	if (dock_json_is_type(usb, DOCK_JSON_ARRAY) && dock_json_array_length(usb) > 0) {
		dock_text *joined = dock_text_new(NULL);
		for (size_t i = 0; i < dock_json_array_length(usb); i++) {
			if (dock_text_len(joined))
				dock_text_append(joined, ", ");
			dock_text_append(joined, dock_json_get_string(dock_json_array_get_idx(usb, i)));
		}
		pair(col, "Connected USB", joined->text, false);
		dock_text_free(joined);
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
		DOCK_OWNED(char) *phrase = dock_duplicate(phrases[open_panel->phrase_index % TAM_ARRAY_LEN(phrases)]);
		for (char *p = phrase; *p; p++)
			*p = (char)ascii_upper(*p);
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
	free(view);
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
	struct panel_view *view = calloc(1, sizeof(struct panel_view));
	view->root = root;
	view->close_cb = close_cb;
	if (atom_on(root, ATOM_DESTROY, panel_destroyed, view) != 0) {
		free(view);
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

void sysinfo_update(dock_json *settings, bool active)
{
	(void)settings;
	bool was = enabled;
	enabled = active;
	offline = dock_strcmp(getenv("TAMLINUX_SYSINFO_OFFLINE"), "1") == 0;
	if (!enabled) {
		dock_profiles_unsubscribe(DOCK_PROFILE_SYSINFO);
		return;
	}
	if (!was || !stats)
		refresh_internal(true);
	if (!offline)
		dock_profiles_subscribe(DOCK_PROFILE_SYSINFO, profiles_changed);
	else
		dock_profiles_unsubscribe(DOCK_PROFILE_SYSINFO);
}

void sysinfo_start(void (*changed)(void))
{
	changed_cb = changed;
	offline = dock_strcmp(getenv("TAMLINUX_SYSINFO_OFFLINE"), "1") == 0;
}

void sysinfo_stop(void)
{
	dock_profiles_unsubscribe(DOCK_PROFILE_SYSINFO);
	dock_json_put(stats);
	stats = NULL;
	DOCK_CLEAR(&tooltip, free);
	DOCK_CLEAR(&cache_override, free);
	changed_cb = NULL;
	enabled = false;
	open_panel = NULL;
}
