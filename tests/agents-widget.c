/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../src/agents-widget.c"

#include <assert.h>
#include <glib/gstdio.h>

static void test_formatting(void)
{
	g_autofree char *t0 = format_token_count(42);
	g_autofree char *t1 = format_token_count(1500);
	g_autofree char *t2 = format_token_count(24500000);
	g_autofree char *t3 = format_token_count(1200000000LL);
	assert(!strcmp(t0, "42"));
	assert(!strcmp(t1, "1.5K"));
	assert(!strcmp(t2, "24.5M"));
	assert(!strcmp(t3, "1.2B"));

	g_autofree char *m1 = friendly_model_name("claude-opus-4-8-20261101");
	g_autofree char *m2 = friendly_model_name("gpt-5.6-sol");
	g_autofree char *m3 = friendly_model_name("deepseek-r1");
	g_autofree char *m4 = friendly_model_name("");
	assert(!strcmp(m1, "Opus 4.8"));
	assert(!strcmp(m2, "GPT 5.6 Sol"));
	assert(!strcmp(m3, "DeepSeek R1"));
	assert(!strcmp(m4, "Unknown"));

	g_autofree char *w1 = window_title("Session (5-hour)", "");
	g_autofree char *w2 = window_title("7-day weekly", "");
	g_autofree char *w3 = window_title("Monthly (billing cycle)", "");
	g_autofree char *w4 = window_title("Opus 5 (1M context)", "Opus 5");
	assert(!strcmp(w1, "Session"));
	assert(!strcmp(w2, "Weekly"));
	assert(!strcmp(w3, "Monthly"));
	assert(!strcmp(w4, "Opus 5"));

	g_autofree char *c1 = format_money(12.5, "USD");
	g_autofree char *c2 = format_money(7.0, "eur");
	g_autofree char *c3 = format_money(3.25, "CAD");
	assert(!strcmp(c1, "$12.50"));
	assert(!strcmp(c2, "\xe2\x82\xac" "7.00"));
	assert(!strcmp(c3, "CAD 3.25"));

	gint64 future = parse_iso_ms("2030-01-05T12:30:00Z");
	gint64 base = parse_iso_ms("2030-01-03T10:15:00Z");
	g_autofree char *rl = reset_line("2030-01-05T12:30:00Z", future, base);
	assert(g_str_has_prefix(rl, "Resets in 2d 2h 15m at "));
	g_autofree char *expired = reset_line("2030-01-05T12:30:00Z", base, future);
	assert(!*expired);
}

static void test_sync_aggregation(void)
{
	gint64 now = parse_iso_ms("2026-11-30T15:00:00Z");
	const char *s1 =
		"{\"deviceId\":\"desktop\",\"providers\":{"
		"\"claude\":{\"providerName\":\"Claude\",\"scope\":\"device\","
		"\"todayPrompts\":10,\"todaySessions\":2,\"todayTotalTokens\":1000,"
		"\"totalPrompts\":100,\"totalSessions\":20,\"activeDays\":5,"
		"\"activeDates\":[\"2026-11-29\",\"2026-11-30\"],"
		"\"recentDays\":[{\"date\":\"2026-11-30\",\"messageCount\":1000}],"
		"\"modelUsage\":{\"claude-opus-4-8\":{\"inputTokens\":400,\"outputTokens\":600}}},"
		"\"acct\":{\"providerName\":\"Acct\",\"scope\":\"account\","
		"\"todayPrompts\":5,\"totalPrompts\":50,\"activeDays\":3}}}";
	const char *s2 =
		"{\"deviceId\":\"laptop\",\"providers\":{"
		"\"claude\":{\"providerName\":\"Claude\",\"scope\":\"device\","
		"\"todayPrompts\":7,\"todaySessions\":1,\"todayTotalTokens\":500,"
		"\"totalPrompts\":40,\"totalSessions\":8,\"activeDays\":2,"
		"\"activeDates\":[\"2026-11-30\",\"2026-11-28\"],"
		"\"recentDays\":[{\"date\":\"2026-11-30\",\"messageCount\":500}],"
		"\"modelUsage\":{\"claude-opus-4-8\":{\"inputTokens\":100,\"outputTokens\":200}}},"
		"\"acct\":{\"providerName\":\"Acct\",\"scope\":\"account\","
		"\"todayPrompts\":8,\"totalPrompts\":60,\"activeDays\":4}}}";
	GPtrArray *snaps = g_ptr_array_new_with_free_func(put_json);
	g_ptr_array_add(snaps, dock_json_parse_strict(s1, strlen(s1), json_type_object));
	g_ptr_array_add(snaps, dock_json_parse_strict(s2, strlen(s2), json_type_object));
	json_object *agg = aggregate_snapshots(snaps, now);
	assert(agg != NULL);
	assert(json_i64(agg, "deviceCount") == 2);
	json_object *provs = dock_json_member(agg, "providers");
	json_object *claude = dock_json_member(provs, "claude");
	assert(json_i64(claude, "todayPrompts") == 17);
	assert(json_i64(claude, "todayTotalTokens") == 1500);
	assert(json_i64(claude, "activeDays") == 5);
	json_object *acct = dock_json_member(provs, "acct");
	assert(json_i64(acct, "todayPrompts") == 8);
	assert(json_i64(acct, "totalPrompts") == 60);
	json_object_put(agg);
	g_ptr_array_unref(snaps);
}

static void test_lifecycle_and_panel(void)
{
	g_autofree char *tmp = g_dir_make_tmp("tam-dock-agents-XXXXXX", NULL);
	assert(tmp != NULL);
	g_autofree char *dir = g_build_filename(tmp, "tamlinux", "agents", "usage", NULL);
	assert(tam_fs_mkdir_p(dir, 0700));
	g_setenv("XDG_STATE_HOME", tmp, true);
	g_setenv("TAMLINUX_AGENTS_OFFLINE", "1", true);

	assert(atom_init() == 0);
	agents_start(NULL);
	agents_update(NULL, true);
	assert(!agents_visible());

	const char *claude_json =
		"{\"id\":\"claude\",\"name\":\"Claude\",\"ready\":true,\"tierLabel\":\"max\","
		"\"todayPrompts\":12,\"todaySessions\":3,\"todayTotalTokens\":500000,"
		"\"totalPrompts\":90,\"totalSessions\":15,\"activeDays\":10,"
		"\"limits\":[{\"label\":\"Session (5-hour)\",\"percent\":0.92,\"resetsAt\":\"2099-01-01T12:00:00Z\"}],"
		"\"recentDays\":[{\"date\":\"2026-11-30\",\"messageCount\":500000}],"
		"\"modelUsage\":{\"claude-opus-4-8\":{\"inputTokens\":1000,\"outputTokens\":2000,\"cacheReadInputTokens\":497000}}}";
	const char *cursor_json =
		"{\"id\":\"cursor\",\"name\":\"Cursor\",\"ready\":true,\"tierLabel\":\"pro\","
		"\"tokensAvailable\":false,\"todayPrompts\":5,\"todaySessions\":1,\"totalPrompts\":20,"
		"\"limits\":[{\"label\":\"Monthly\",\"percent\":0.40,\"resetsAt\":\"2099-01-10T00:00:00Z\"}],"
		"\"balance\":{\"remaining\":4.0,\"funded\":50.0,\"spent\":46.0,\"currency\":\"USD\",\"estimated\":true},"
		"\"recentDays\":[{\"date\":\"2026-11-30\",\"messageCount\":5}]}";
	g_autofree char *p1 = g_build_filename(dir, "claude.json", NULL);
	g_autofree char *p2 = g_build_filename(dir, "cursor.json", NULL);
	assert(g_file_set_contents(p1, claude_json, -1, NULL));
	assert(g_file_set_contents(p2, cursor_json, -1, NULL));

	agents_update(NULL, true);
	assert(agents_visible());
	assert(agents_alarming());
	const char *tip = agents_tooltip();
	assert(strstr(tip, "AI Agent Usage") && strstr(tip, "Claude 92%") &&
		strstr(tip, "Cursor 40%") && g_str_has_suffix(tip, "\n\nfred.agents v" AGENTS_VERSION));

	/* Disabling claude hides it and switches active provider to cursor. */
	const char *cfg_str = "{\"providers\":{\"claude\":{\"enabled\":false}}}";
	json_object *cfg = dock_json_parse_strict(cfg_str, strlen(cfg_str), json_type_object);
	agents_update(cfg, true);
	assert(agents_visible());
	assert(agents_alarming()); /* cursor balance 4/50 <= 10% */
	assert(!strstr(agents_tooltip(), "Claude"));
	assert(strstr(agents_tooltip(), "Cursor 40%"));
	json_object_put(cfg);

	/* Re-enable both and verify offscreen panel rendering & provider cycling. */
	agents_update(NULL, true);
	atom_widget *win = atom_win_offscreen(400, 500, 120);
	assert(win != NULL);
	assert(agents_panel(win, NULL));
	assert(atom_win_render(win) != NULL);
	agents_next();
	assert(atom_win_render(win) != NULL);
	atom_del(win);

	agents_stop();
	agents_stop(); /* double-stop must be safe */
	atom_shutdown();

	g_unlink(p1);
	g_unlink(p2);
	g_rmdir(dir);
	g_autofree char *d1 = g_build_filename(tmp, "tamlinux", "agents", NULL);
	g_autofree char *d2 = g_build_filename(tmp, "tamlinux", NULL);
	g_rmdir(d1);
	g_rmdir(d2);
	g_rmdir(tmp);
}

int main(void)
{
	test_formatting();
	test_sync_aggregation();
	test_lifecycle_and_panel();
	return 0;
}
