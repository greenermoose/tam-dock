/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../src/network-widget.c"

#include <assert.h>
#include <glib/gstdio.h>

static void test_parsers_and_glyphs(void)
{
	struct status_info st;
	parse_network_status("ethernet\tenp1s0\t\t", &st);
	assert(!strcmp(st.kind, "ethernet"));
	assert(!strcmp(st.label, "enp1s0"));
	assert(st.strength == -1);

	parse_network_status("wifi\tHome Net\t72\t5745", &st);
	assert(!strcmp(st.kind, "wifi"));
	assert(!strcmp(st.label, "Home Net"));
	assert(st.strength == 72);
	assert(!strcmp(st.frequency, "5745"));

	parse_network_status("disconnected\t\t\t", &st);
	assert(!strcmp(st.kind, "disconnected"));
	assert(!st.label[0]);
	assert(st.strength == -1);

	assert(!strcmp(connection_icon("ethernet", -1), NETWORK_GLYPH_ETHERNET));
	assert(!strcmp(connection_icon("disconnected", -1), NETWORK_GLYPH_DISCONNECTED));
	assert(!strcmp(wifi_icon_for(0), wifi_glyphs[0]));
	assert(!strcmp(wifi_icon_for(1), wifi_glyphs[0]));
	assert(!strcmp(wifi_icon_for(20), wifi_glyphs[0]));
	assert(!strcmp(wifi_icon_for(21), wifi_glyphs[1]));
	assert(!strcmp(wifi_icon_for(80), wifi_glyphs[3]));
	assert(!strcmp(wifi_icon_for(81), wifi_glyphs[4]));
	assert(!strcmp(wifi_icon_for(100), wifi_glyphs[4]));
	assert(wifi_icon_index(-1) == 0);

	g_autofree char *ssid = decode_iw_ssid("Cafe\\x20WiFi");
	assert(!strcmp(ssid, "Cafe WiFi"));

	struct details_info det;
	parse_details(
		"iface\twlan0\n"
		"ip\t192.168.1.20\n"
		"gateway\t192.168.1.1\n"
		"type\twifi\n"
		"ssid\tHome\n"
		"rx_bytes\t1000\n"
		"tx_bytes\t500\n"
		"router_ping_ms\t2.1\n"
		"internet_ping_ms\t\n",
		&det);
	assert(det.present);
	assert(!strcmp(det.iface, "wlan0"));
	assert(!strcmp(det.ip, "192.168.1.20"));
	assert(det.has_rx && det.rx_bytes == 1000);
	assert(det.has_router_key && !strcmp(det.router_ping_raw, "2.1"));
	assert(det.has_internet_key && !det.internet_ping_raw[0]);

	parse_details("", &det);
	assert(!det.present);

	struct band_info b;
	parse_band_status("band\t5\navailable\t2.4 5\nselected\tauto\n", &b);
	assert(!strcmp(b.band, "5"));
	assert(!strcmp(b.selected, "auto"));
	assert(b.available_count == 2);
	assert(!strcmp(b.available[0], "2.4"));
	assert(!strcmp(b.available[1], "5"));
	parse_band_status("", &b);
	assert(b.available_count == 0);

	g_autofree char *spd = format_header_speed("2500");
	assert(!strcmp(spd, "2.5gbit"));
	g_autofree char *spd2 = format_header_speed("1000");
	assert(!strcmp(spd2, "1gbit"));
	g_autofree char *spd3 = format_header_speed("100");
	assert(!strcmp(spd3, "100mbit"));

	g_autofree char *bt = band_section_title("auto", "2.4");
	assert(!strcmp(bt, "WI-FI BAND: 2.4GHZ"));
	g_autofree char *bt2 = band_section_title("5", "5");
	assert(!strcmp(bt2, "WI-FI BAND"));

	g_autofree char *bytes = format_bytes(1536);
	assert(!strcmp(bytes, "1.5 KB"));
	g_autofree char *rate = format_rate(1024);
	assert(strstr(rate, "/s"));

	g_autofree char *ping0 = format_ping_latency(-1, false);
	assert(!strcmp(ping0, "--"));
	g_autofree char *ping1 = format_ping_latency(-1, true);
	assert(!strcmp(ping1, "Timeout"));
	g_autofree char *ping2 = format_ping_latency(1.5, true);
	assert(!strcmp(ping2, "1.5 ms"));
	g_autofree char *ping3 = format_ping_latency(12, true);
	assert(!strcmp(ping3, "12 ms"));

	assert(!requires_credentials("open"));
	assert(!requires_credentials("OWE"));
	assert(requires_credentials("WPA2"));
	assert(requires_credentials(""));

	struct wifi_net known = { .known = true, .connected = false };
	struct wifi_net connected = { .known = true, .connected = true };
	assert(can_forget_network(&known));
	assert(!can_forget_network(&connected));
}

static void test_throughput_and_ping(void)
{
	memset(&status, 0, sizeof(status));
	memset(&details, 0, sizeof(details));
	prev_iface[0] = '\0';
	prev_sample_ms = 0;
	download_rate = upload_rate = 0;
	has_transfer_stats = false;

	struct details_info a = { .present = true, .has_rx = true, .rx_bytes = 1000, .tx_bytes = 500 };
	g_strlcpy(a.iface, "wlan0", sizeof(a.iface));
	apply_throughput(&a);
	assert(has_transfer_stats);
	assert(download_rate == 0 && upload_rate == 0);

	g_usleep(20000);
	struct details_info b = a;
	b.rx_bytes = 3000;
	b.tx_bytes = 1500;
	apply_throughput(&b);
	assert(download_rate > 0);
	assert(upload_rate > 0);

	struct details_info c = a;
	g_strlcpy(c.iface, "eth0", sizeof(c.iface));
	apply_throughput(&c);
	assert(download_rate == 0);

	router_count = internet_count = 0;
	has_internet_ping = false;
	ping_iface[0] = '\0';
	struct details_info p = { .present = true, .has_internet_key = true, .has_router_key = true };
	g_strlcpy(p.iface, "wlan0", sizeof(p.iface));
	g_strlcpy(p.router_ping_raw, "2", sizeof(p.router_ping_raw));
	g_strlcpy(p.internet_ping_raw, "10", sizeof(p.internet_ping_raw));
	apply_ping(&p);
	assert(has_internet_ping);
	assert(internet_latency == 10);
	assert(packet_loss == 0);

	p.internet_ping_raw[0] = '\0';
	apply_ping(&p);
	assert(packet_loss > 0);
}

static void test_wifi_section_titles(void)
{
	GPtrArray *nets = g_ptr_array_new_with_free_func(g_free);
	struct wifi_net *a = g_new0(struct wifi_net, 1);
	a->known = true;
	g_strlcpy(a->ssid, "Home", sizeof(a->ssid));
	struct wifi_net *b = g_new0(struct wifi_net, 1);
	b->known = false;
	g_strlcpy(b->ssid, "Cafe", sizeof(b->ssid));
	g_ptr_array_add(nets, a);
	g_ptr_array_add(nets, b);
	assert(!strcmp(wifi_section_title(nets, 0), "KNOWN NETWORKS"));
	assert(!strcmp(wifi_section_title(nets, 1), "OTHER NETWORKS"));
	g_ptr_array_unref(nets);
}

static void test_closed_env_shape(void)
{
	g_auto(GStrv) env = closed_env_argv();
	assert(env && env[0] && !strcmp(env[0], "/usr/bin/env"));
	assert(env[1] && !strcmp(env[1], "-i"));
	assert(env[2] && g_str_has_prefix(env[2], "PATH="));
	for (size_t i = 0; env[i]; i++)
		assert(!strstr(env[i], "password") && !strstr(env[i], "psk"));
}

static void write_fixture(const char *path, const char *body)
{
	assert(g_file_set_contents(path, body, -1, NULL));
}

static void test_disconnected_fixture(void)
{
	g_autofree char *tmp = g_dir_make_tmp("tam-dock-net-disc-XXXXXX", NULL);
	assert(tmp);
	g_autofree char *fixture = g_build_filename(tmp, "network-fixture.json", NULL);
	write_fixture(fixture,
		"{\"kind\":\"disconnected\",\"label\":\"\",\"signal\":-1,"
		"\"wifi_station\":true,\"wifi_enabled\":true,\"nm_available\":true,"
		"\"dns\":\"DHCP\",\"networks\":[]}");
	g_setenv("TAMLINUX_NETWORK_OFFLINE", "1", true);
	g_setenv("TAMLINUX_NETWORK_FIXTURE", fixture, true);
	g_setenv("TAMLINUX_NETWORK_SPAWN_COUNT", "0", true);
	network_start(NULL);
	network_update(NULL, true);
	assert(!strcmp(network_label(), NETWORK_GLYPH_DISCONNECTED));
	const char *tip = network_tooltip();
	assert(strstr(tip, "Disconnected"));
	assert(!details.present);
	assert(g_strcmp0(g_getenv("TAMLINUX_NETWORK_SPAWN_COUNT"), "0") == 0);
	network_stop();
	g_unsetenv("TAMLINUX_NETWORK_OFFLINE");
	g_unsetenv("TAMLINUX_NETWORK_FIXTURE");
	g_unsetenv("TAMLINUX_NETWORK_SPAWN_COUNT");
	g_unlink(fixture);
	g_rmdir(tmp);
}

static void test_offline_lifecycle(void)
{
	g_autofree char *tmp = g_dir_make_tmp("tam-dock-net-off-XXXXXX", NULL);
	assert(tmp);
	g_autofree char *fixture = g_build_filename(tmp, "network-fixture.json", NULL);
	write_fixture(fixture,
		"{\"kind\":\"wifi\",\"label\":\"Home\",\"signal\":72,\"frequency\":\"5745\","
		"\"iface\":\"wlan0\",\"type\":\"wifi\",\"ip\":\"192.168.1.20\","
		"\"gateway\":\"192.168.1.1\",\"ssid\":\"Home\",\"rx_bytes\":2000000,"
		"\"tx_bytes\":500000,\"router_ping_ms\":2.1,\"internet_ping_ms\":14.0,"
		"\"band\":{\"current\":\"5\",\"selected\":\"auto\",\"available\":[\"2.4\",\"5\"]},"
		"\"dns\":\"Cloudflare\",\"wifi_station\":true,\"wifi_enabled\":true,"
		"\"nm_available\":true,\"networks\":["
		"{\"ssid\":\"Home\",\"signal\":72,\"security\":\"WPA2\",\"connected\":true,\"known\":true},"
		"{\"ssid\":\"Cafe\",\"signal\":40,\"security\":\"WPA2\",\"connected\":false,\"known\":false}"
		"]}");
	g_setenv("TAMLINUX_NETWORK_OFFLINE", "1", true);
	g_setenv("TAMLINUX_NETWORK_FIXTURE", fixture, true);
	g_setenv("TAMLINUX_NETWORK_SPAWN_COUNT", "0", true);
	network_start(NULL);
	network_update(NULL, true);
	assert(!strcmp(status.kind, "wifi"));
	assert(strstr(network_tooltip(), "Home"));
	assert(strstr(network_tooltip(), "192.168.1.20"));
	assert(!strcmp(connection_icon(status.kind, status.strength), wifi_icon_for(72)));
	assert(wifi_nets && wifi_nets->len == 2);
	assert(band.available_count == 2);
	assert(!strcmp(dns_provider, "Cloudflare"));
	network_refresh();
	assert(g_strcmp0(g_getenv("TAMLINUX_NETWORK_SPAWN_COUNT"), "0") == 0);
	network_stop();
	g_unsetenv("TAMLINUX_NETWORK_OFFLINE");
	g_unsetenv("TAMLINUX_NETWORK_FIXTURE");
	g_unsetenv("TAMLINUX_NETWORK_SPAWN_COUNT");
	g_unlink(fixture);
	g_rmdir(tmp);
}

int main(void)
{
	test_parsers_and_glyphs();
	test_throughput_and_ping();
	test_wifi_section_titles();
	test_closed_env_shape();
	test_disconnected_fixture();
	test_offline_lifecycle();
	puts("network-widget: ok");
	return 0;
}
