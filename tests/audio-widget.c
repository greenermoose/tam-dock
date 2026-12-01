/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../src/audio-widget.c"

#include <assert.h>
#include <glib/gstdio.h>

static void test_volume_names_and_icons(void)
{
	assert(!strcmp(output_volume_name(0.42, true), "Muted"));
	assert(!strcmp(output_volume_name(0.0, false), "Silenced"));
	assert(!strcmp(output_volume_name(1.0, false), "Concert hall"));
	assert(!strcmp(output_volume_name(0.85, false), "Party mode"));
	assert(!strcmp(output_volume_name(0.70, false), "Cranked up"));
	assert(!strcmp(output_volume_name(0.50, false), "Steady groove"));
	assert(!strcmp(output_volume_name(0.30, false), "Easy listening"));
	assert(!strcmp(output_volume_name(0.15, false), "Murmur"));
	assert(!strcmp(output_volume_name(0.05, false), "Whisper"));

	struct audio_device speakers = { .name = "alsa_output.speaker" };
	g_strlcpy(speakers.description, "Speakers", sizeof(speakers.description));
	assert(!strcmp(output_icon(NULL, 0.5, false), AUDIO_GLYPH_MUTE));
	assert(!strcmp(output_icon(&speakers, 0.8, true), AUDIO_GLYPH_MUTE));
	assert(!strcmp(output_icon(&speakers, 0.8, false), AUDIO_GLYPH_HIGH));
	assert(!strcmp(output_icon(&speakers, 0.5, false), AUDIO_GLYPH_MED));
	assert(!strcmp(output_icon(&speakers, 0.1, false), AUDIO_GLYPH_LOW));
	assert(!strcmp(output_icon(&speakers, 0.0, false), AUDIO_GLYPH_MUTE));

	struct audio_device phones = {0};
	g_strlcpy(phones.name, "bluez_output.headset", sizeof(phones.name));
	g_strlcpy(phones.description, "AirPods Pro", sizeof(phones.description));
	g_strlcpy(phones.product, "AirPods Pro", sizeof(phones.product));
	assert(is_headphones(&phones));
	assert(!strcmp(output_icon(&phones, 0.5, false), AUDIO_GLYPH_HEADPHONES));
	assert(!strcmp(sink_glyph(&phones), AUDIO_GLYPH_HEADPHONES));
	assert(!strcmp(source_glyph(&phones), AUDIO_GLYPH_HEADPHONES));
}

static void test_labels_and_availability(void)
{
	g_autofree char *a = friendly_device_label("sof-soundwire Built-in Audio Analog Stereo Output");
	assert(!strcmp(a, "Analog Stereo"));
	g_autofree char *b = friendly_device_label("Built-in Audio Microphones Input");
	assert(!strcmp(b, "Microphone"));

	struct audio_device dev = {0};
	g_strlcpy(dev.nick, "Speakers", sizeof(dev.nick));
	g_strlcpy(dev.description, "Built-in Audio Analog Stereo", sizeof(dev.description));
	g_strlcpy(dev.name, "alsa_output.speaker", sizeof(dev.name));
	g_autofree char *label = node_label(&dev);
	assert(!strcmp(label, "Speakers"));

	GHashTable *avail = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	parse_sink_availability(
		"speaker\t1\n"
		"hdmi\t0\n"
		"bt\t1\n",
		avail);
	assert(GPOINTER_TO_INT(g_hash_table_lookup(avail, "speaker")) == 1);
	assert(g_hash_table_contains(avail, "hdmi"));
	assert(GPOINTER_TO_INT(g_hash_table_lookup(avail, "hdmi")) == 0);
	g_hash_table_unref(avail);

	assert(is_monitor_source("alsa_output.speaker.monitor"));
	assert(!is_monitor_source("alsa_input.mic"));
	assert(clamp01(-0.2) == 0.0);
	assert(clamp01(1.5) == 1.0);
	assert(clamp01(0.4) == 0.4);
}

static void test_status_parser(void)
{
	parse_status_payload(
		"DEFAULT_SINK\tspeaker\n"
		"DEFAULT_SOURCE\tmic\n"
		"---SINKS---\n"
		"["
		"{\"index\":1,\"name\":\"speaker\",\"description\":\"Speakers\","
		"\"mute\":false,\"volume\":{\"front-left\":{\"value_percent\":\"40%\"}},"
		"\"properties\":{\"node.nick\":\"Speakers\"}},"
		"{\"index\":2,\"name\":\"hdmi\",\"description\":\"HDMI\","
		"\"mute\":true,\"volume\":{\"front-left\":{\"value_percent\":\"80%\"}},"
		"\"properties\":{\"device.product.name\":\"Display Port\"}}"
		"]\n"
		"---SOURCES---\n"
		"["
		"{\"index\":3,\"name\":\"mic\",\"description\":\"Mic\","
		"\"mute\":false,\"volume\":{\"front-left\":{\"value_percent\":\"70%\"}},"
		"\"properties\":{\"node.nick\":\"Microphone\"}},"
		"{\"index\":4,\"name\":\"speaker.monitor\",\"description\":\"Monitor\","
		"\"mute\":false,\"volume\":{\"front-left\":{\"value_percent\":\"100%\"}},"
		"\"properties\":{}},"
		"{\"index\":5,\"name\":\"quickshell\",\"description\":\"QS\","
		"\"mute\":false,\"volume\":{\"front-left\":{\"value_percent\":\"10%\"}},"
		"\"properties\":{}}"
		"]\n");
	assert(!strcmp(default_sink, "speaker"));
	assert(!strcmp(default_source, "mic"));
	assert(sinks && sinks->len == 2);
	assert(sources && sources->len == 1);
	struct audio_device *sp = find_by_name(sinks, "speaker");
	assert(sp && !sp->muted && sp->volume > 0.39 && sp->volume < 0.41);
	struct audio_device *hdmi = find_by_name(sinks, "hdmi");
	assert(hdmi && hdmi->muted);
	assert(!strcmp(sink_glyph(hdmi), AUDIO_GLYPH_DISPLAY));
	assert(find_by_name(sources, "mic"));
	assert(!find_by_name(sources, "speaker.monitor"));
	assert(!find_by_name(sources, "quickshell"));
}

static void test_closed_env_shape(void)
{
	g_auto(GStrv) env = closed_env_argv();
	assert(env && env[0] && !strcmp(env[0], "/usr/bin/env"));
	assert(env[1] && !strcmp(env[1], "-i"));
	assert(env[2] && g_str_has_prefix(env[2], "PATH="));
}

static void write_fixture(const char *path, const char *body)
{
	assert(g_file_set_contents(path, body, -1, NULL));
}

static void test_no_sink_fixture(void)
{
	g_autofree char *tmp = g_dir_make_tmp("tam-dock-audio-none-XXXXXX", NULL);
	assert(tmp);
	g_autofree char *fixture = g_build_filename(tmp, "audio-fixture.json", NULL);
	write_fixture(fixture,
		"{\"default_sink\":\"\",\"default_source\":\"\",\"volume_sink\":\"\","
		"\"sinks\":[],\"sources\":[]}");
	g_setenv("TAMLINUX_AUDIO_OFFLINE", "1", true);
	g_setenv("TAMLINUX_AUDIO_FIXTURE", fixture, true);
	g_setenv("TAMLINUX_AUDIO_SPAWN_COUNT", "0", true);
	audio_start(NULL);
	audio_update(NULL, true);
	assert(audio_visible());
	assert(!strcmp(audio_label(), AUDIO_GLYPH_MUTE));
	assert(strstr(audio_tooltip(), "Output: none"));
	assert(g_strcmp0(g_getenv("TAMLINUX_AUDIO_SPAWN_COUNT"), "0") == 0);
	audio_stop();
	g_unsetenv("TAMLINUX_AUDIO_OFFLINE");
	g_unsetenv("TAMLINUX_AUDIO_FIXTURE");
	g_unsetenv("TAMLINUX_AUDIO_SPAWN_COUNT");
	g_unlink(fixture);
	g_rmdir(tmp);
}

static void test_muted_fixture(void)
{
	g_autofree char *tmp = g_dir_make_tmp("tam-dock-audio-mute-XXXXXX", NULL);
	assert(tmp);
	g_autofree char *fixture = g_build_filename(tmp, "audio-fixture.json", NULL);
	write_fixture(fixture,
		"{\"default_sink\":\"speaker\",\"default_source\":\"mic\","
		"\"volume_sink\":\"speaker\",\"sinks\":["
		"{\"index\":1,\"name\":\"speaker\",\"description\":\"Speakers\","
		"\"mute\":true,\"volume\":{\"front-left\":{\"value_percent\":\"42%\"}},"
		"\"properties\":{\"node.nick\":\"Speakers\"}}],"
		"\"sources\":["
		"{\"index\":2,\"name\":\"mic\",\"description\":\"Mic\","
		"\"mute\":true,\"volume\":{\"front-left\":{\"value_percent\":\"70%\"}},"
		"\"properties\":{\"node.nick\":\"Microphone\"}}]}");
	g_setenv("TAMLINUX_AUDIO_OFFLINE", "1", true);
	g_setenv("TAMLINUX_AUDIO_FIXTURE", fixture, true);
	g_setenv("TAMLINUX_AUDIO_SPAWN_COUNT", "0", true);
	audio_start(NULL);
	audio_update(NULL, true);
	assert(audio_visible());
	assert(!strcmp(audio_label(), AUDIO_GLYPH_MUTE));
	assert(strstr(audio_tooltip(), "Muted"));
	audio_toggle_mute();
	assert(!volume_sink()->muted);
	assert(!default_source_dev()->muted);
	assert(!strcmp(audio_label(), AUDIO_GLYPH_MED));
	audio_stop();
	g_unsetenv("TAMLINUX_AUDIO_OFFLINE");
	g_unsetenv("TAMLINUX_AUDIO_FIXTURE");
	g_unsetenv("TAMLINUX_AUDIO_SPAWN_COUNT");
	g_unlink(fixture);
	g_rmdir(tmp);
}

static void test_offline_lifecycle(void)
{
	g_autofree char *tmp = g_dir_make_tmp("tam-dock-audio-on-XXXXXX", NULL);
	assert(tmp);
	g_autofree char *fixture = g_build_filename(tmp, "audio-fixture.json", NULL);
	write_fixture(fixture,
		"{\"default_sink\":\"speaker\",\"default_source\":\"mic\","
		"\"volume_sink\":\"speaker\","
		"\"availability\":{\"speaker\":true,\"hdmi\":false},"
		"\"sinks\":["
		"{\"index\":1,\"name\":\"speaker\",\"description\":\"Speakers\","
		"\"mute\":false,\"volume\":{\"front-left\":{\"value_percent\":\"42%\"}},"
		"\"properties\":{\"node.nick\":\"Speakers\"}},"
		"{\"index\":2,\"name\":\"hdmi\",\"description\":\"HDMI\","
		"\"mute\":false,\"volume\":{\"front-left\":{\"value_percent\":\"80%\"}},"
		"\"properties\":{\"device.product.name\":\"Display\"}}],"
		"\"sources\":["
		"{\"index\":3,\"name\":\"mic\",\"description\":\"Mic\","
		"\"mute\":false,\"volume\":{\"front-left\":{\"value_percent\":\"70%\"}},"
		"\"properties\":{\"node.nick\":\"Microphone\"}}]}");
	g_setenv("TAMLINUX_AUDIO_OFFLINE", "1", true);
	g_setenv("TAMLINUX_AUDIO_FIXTURE", fixture, true);
	g_setenv("TAMLINUX_AUDIO_SPAWN_COUNT", "0", true);
	audio_start(NULL);
	audio_update(NULL, true);
	assert(audio_visible());
	assert(!strcmp(audio_label(), AUDIO_GLYPH_MED));
	assert(strstr(audio_tooltip(), "Speakers"));
	assert(strstr(audio_tooltip(), "42%"));
	assert(sink_is_available("speaker"));
	assert(!sink_is_available("hdmi"));
	set_device_volume(volume_sink(), 0.9, false);
	assert(volume_sink()->volume > 0.89);
	assert(!strcmp(audio_label(), AUDIO_GLYPH_HIGH));
	audio_refresh();
	assert(g_strcmp0(g_getenv("TAMLINUX_AUDIO_SPAWN_COUNT"), "0") == 0);
	audio_stop();
	g_unsetenv("TAMLINUX_AUDIO_OFFLINE");
	g_unsetenv("TAMLINUX_AUDIO_FIXTURE");
	g_unsetenv("TAMLINUX_AUDIO_SPAWN_COUNT");
	g_unlink(fixture);
	g_rmdir(tmp);
}

int main(void)
{
	test_volume_names_and_icons();
	test_labels_and_availability();
	test_status_parser();
	test_closed_env_shape();
	test_no_sink_fixture();
	test_muted_fixture();
	test_offline_lifecycle();
	puts("audio-widget: ok");
	return 0;
}
