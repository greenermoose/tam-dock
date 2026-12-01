/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../src/disk-speedtest-panel.c"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static void test_parse_lines(void)
{
	struct disk_speedtest_state st = {0};

	assert(disk_speedtest_parse_line(&st, "disk Samsung SSD 990 PRO 2TB"));
	assert(strcmp(st.disk_name, "Samsung SSD 990 PRO 2TB") == 0);
	assert(st.phase == DISK_PHASE_IDLE);

	assert(disk_speedtest_parse_line(&st, "read 5120"));
	assert(st.phase == DISK_PHASE_READ);
	assert(st.has_read && fabs(st.read_mbps - 5120.0) < 0.01);

	assert(disk_speedtest_parse_line(&st, "write 4310.5"));
	assert(st.phase == DISK_PHASE_WRITE);
	assert(st.has_write && fabs(st.write_mbps - 4310.5) < 0.01);

	/* Reject malformed or negative lines without clobbering state. */
	assert(!disk_speedtest_parse_line(&st, ""));
	assert(!disk_speedtest_parse_line(&st, "disk "));
	assert(!disk_speedtest_parse_line(&st, "read -5"));
	assert(!disk_speedtest_parse_line(&st, "write NaN"));
	assert(!disk_speedtest_parse_line(&st, "write 123abc"));
	assert(!disk_speedtest_parse_line(&st, "unknown 42"));
	assert(fabs(st.read_mbps - 5120.0) < 0.01);
	assert(fabs(st.write_mbps - 4310.5) < 0.01);
}

static void test_scale_and_format(void)
{
	assert(disk_speedtest_scale_max(0.0) == 500.0);
	assert(disk_speedtest_scale_max(499.0) == 500.0);
	assert(disk_speedtest_scale_max(500.0) == 500.0);
	assert(disk_speedtest_scale_max(501.0) == 1000.0);
	assert(disk_speedtest_scale_max(2500.0) == 2500.0);
	assert(disk_speedtest_scale_max(6000.0) == 10000.0);
	assert(disk_speedtest_scale_max(20000.0) == 15000.0);

	char buf[32];
	disk_speedtest_format_rate(0.0, false, buf, sizeof(buf));
	assert(strcmp(buf, "--") == 0);
	disk_speedtest_format_rate(4.6, true, buf, sizeof(buf));
	assert(strcmp(buf, "4.6 MB/s") == 0);
	disk_speedtest_format_rate(3420.4, true, buf, sizeof(buf));
	assert(strcmp(buf, "3420 MB/s") == 0);
}

static void test_offline_fixture(void)
{
	offline_mode = true;
	fixture_path = NULL;
	run_offline_fixture();
	assert(strcmp(state.disk_name, "Sample NVMe SSD") == 0);
	assert(state.has_read && fabs(state.read_mbps - 3420.0) < 0.01);
	assert(state.has_write && fabs(state.write_mbps - 2890.0) < 0.01);
	assert(state.error[0] == '\0');
}

int main(void)
{
	test_parse_lines();
	test_scale_and_format();
	test_offline_fixture();
	puts("disk-speedtest-panel: ok");
	return 0;
}
