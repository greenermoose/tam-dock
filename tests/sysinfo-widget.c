/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../src/sysinfo-widget.c"

#include <assert.h>
#include <glib/gstdio.h>

static void test_formatters(void)
{
	g_autofree char *u0 = format_uptime(90 * 60);
	g_autofree char *u1 = format_uptime(26 * 3600 + 15 * 60);
	assert(!strcmp(u0, "1h 30m"));
	assert(!strcmp(u1, "1d 2h 15m"));

	double prev[] = {100, 20, 30, 40, 10, 0, 0};
	double cur[] = {200, 40, 50, 60, 20, 0, 0};
	/* diffs 100+20+20+20+10=170, idle 20+10=30 → ~82.4% */
	double usage = cpu_usage_from_delta(prev, cur, 5);
	assert(usage > 80.0 && usage < 85.0);
	assert(cpu_usage_from_delta(prev, prev, 5) < 0.0);

	json_object *doc = json_object_new_object();
	json_object *system = json_object_new_object();
	set_str(system, "vendor", "ASRock");
	set_str(system, "product", "B550M");
	json_object_object_add(doc, "system", system);
	json_object *cpu = json_object_new_object();
	set_double(cpu, "usage_percent", 12.5);
	json_object_object_add(doc, "cpu", cpu);
	json_object *memory = json_object_new_object();
	set_double(memory, "avail_gb", 8.0);
	json_object_object_add(doc, "memory", memory);
	json_object *storage = json_object_new_object();
	set_double(storage, "free_gb", 120.5);
	json_object_object_add(doc, "storage", storage);
	json_object *network = json_object_new_object();
	json_object_object_add(network, "available", json_object_new_boolean(true));
	set_str(network, "iface", "enp1s0");
	set_double(network, "rx_kbps", 1.5);
	set_double(network, "tx_kbps", 0.5);
	json_object_object_add(doc, "network", network);
	g_autofree char *tip = build_tooltip(doc);
	assert(strstr(tip, "ASRock B550M"));
	assert(strstr(tip, "CPU 12.5%"));
	assert(strstr(tip, "8.0 GB available"));
	assert(strstr(tip, "120.5 GB free"));
	assert(strstr(tip, "enp1s0"));
	assert(strstr(tip, "fred.sysinfo v" SYSINFO_VERSION));
	json_object_put(doc);
}

static void test_secure_cache(void)
{
	g_autofree char *tmp = g_dir_make_tmp("tam-dock-sysinfo-XXXXXX", NULL);
	assert(tmp != NULL);
	g_free(cache_override);
	cache_override = g_build_filename(tmp, "cache", NULL);
	const char *payload = "{\"ok\":true}";
	assert(write_private_file("static_cache.json", payload, strlen(payload)));
	g_autoptr(GBytes) got = read_private_file("static_cache.json", STATIC_CACHE_TTL);
	assert(got != NULL);
	gsize len = 0;
	const char *bytes = g_bytes_get_data(got, &len);
	assert(len == strlen(payload));
	assert(!memcmp(bytes, payload, len));
	assert(!write_private_file("../escape", payload, strlen(payload)));
	assert(!read_private_file("../escape", -1));
	g_free(cache_override);
	cache_override = NULL;
	g_autofree char *cache_dir = g_build_filename(tmp, "cache", NULL);
	g_rmdir(cache_dir);
	g_rmdir(tmp);
}

static void test_offline_lifecycle(void)
{
	g_autofree char *tmp = g_dir_make_tmp("tam-dock-sysinfo-off-XXXXXX", NULL);
	assert(tmp != NULL);
	g_autofree char *fixture = g_build_filename(tmp, "fixture.json", NULL);
	const char *body =
		"{\"system\":{\"vendor\":\"Test\",\"product\":\"Box\",\"board\":\"MB\","
		"\"bios_version\":\"1\",\"bios_date\":\"2026\",\"ec_version\":\"--\","
		"\"chassis\":\"Desktop (x86_64)\",\"kernel\":\"Linux 7.3\",\"uptime\":\"1h 0m\"},"
		"\"cpu\":{\"model\":\"Test CPU\",\"topology\":\"8C / 16T\",\"usage_percent\":3.0,"
		"\"load_avg\":\"0.1, 0.2, 0.3\",\"governor\":\"performance\",\"cache\":\"32K / 1M\","
		"\"avg_freq_mhz\":3000,\"min_limit_mhz\":400,\"max_limit_mhz\":4500,"
		"\"power_profile\":\"balanced\",\"temp_c\":42.0},"
		"\"gpu\":{\"model\":\"GPU\",\"power_w\":12.0,\"clock_mhz\":1000,\"voltage_v\":1.0},"
		"\"temperatures\":{\"cpu\":42.0,\"gpu\":40.0,\"nvme\":null,\"wifi\":null,\"lan1\":null,\"lan2\":null},"
		"\"memory\":{\"total_gb\":32.0,\"used_gb\":10.0,\"avail_gb\":22.0,\"used_percent\":31.0,"
		"\"swap_total_gb\":8.0,\"swap_used_gb\":0.0,\"swap_used_percent\":0.0},"
		"\"storage\":{\"model\":\"SSD\",\"total_gb\":500.0,\"used_gb\":100.0,\"free_gb\":400.0,\"used_percent\":20.0},"
		"\"network\":{\"iface\":\"eth0\",\"rx_kbps\":0.0,\"tx_kbps\":0.0,\"available\":true},"
		"\"io\":{\"ethernet\":\"NIC\",\"wifi\":\"--\",\"graphics\":\"GPU\",\"audio\":\"HD Audio\","
		"\"usb_peripherals\":[\"Keyboard\"]}}";
	assert(g_file_set_contents(fixture, body, -1, NULL));
	g_setenv("TAMLINUX_SYSINFO_OFFLINE", "1", true);
	g_setenv("TAMLINUX_SYSINFO_FIXTURE", fixture, true);
	sysinfo_start(NULL);
	sysinfo_update(NULL, true);
	const char *tip = sysinfo_tooltip();
	assert(strstr(tip, "Test Box"));
	assert(strstr(tip, "CPU 3.0%"));
	sysinfo_stop();
	g_unsetenv("TAMLINUX_SYSINFO_OFFLINE");
	g_unsetenv("TAMLINUX_SYSINFO_FIXTURE");
	g_unlink(fixture);
	g_rmdir(tmp);
}

int main(void)
{
	test_formatters();
	test_secure_cache();
	test_offline_lifecycle();
	puts("sysinfo-widget: ok");
	return 0;
}
