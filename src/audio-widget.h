/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOCK_AUDIO_WIDGET_H
#define DOCK_AUDIO_WIDGET_H

#include <atom/atom.h>
#include <json-c/json.h>
#include <stdbool.h>

#define AUDIO_ID "tamlinux.audio"
#define AUDIO_GLYPH_MUTE "\xee\xbb\xa8"           /*  */
#define AUDIO_GLYPH_HEADPHONES "\xf3\xb0\x8b\x8b" /* 󰋋 */
#define AUDIO_GLYPH_HIGH "\xef\x80\xa8"           /*  */
#define AUDIO_GLYPH_MED "\xef\x80\xa7"            /*  */
#define AUDIO_GLYPH_LOW "\xef\x80\xa6"            /*  */
#define AUDIO_GLYPH_SPEAKER "\xf3\xb0\x93\x83"    /* 󰓃 */
#define AUDIO_GLYPH_BT "\xf3\xb0\x82\xaf"         /* 󰂯 */
#define AUDIO_GLYPH_DISPLAY "\xf3\xb0\x8d\xb9"    /* 󰍹 */
#define AUDIO_GLYPH_MIC "\xf3\xb0\x8d\xac"        /* 󰍬 */
#define AUDIO_GLYPH_MIC_MUTE "\xf3\xb0\x8d\xad"   /* 󰍭 */
#define AUDIO_GLYPH_CAMERA "\xf3\xb0\x84\x80"     /* 󰄀 */

void audio_start(void (*changed)(void));
void audio_stop(void);
void audio_update(json_object *settings, bool enabled);
bool audio_visible(void);
const char *audio_label(void);
const char *audio_tooltip(void);
void audio_refresh(void);
void audio_toggle_mute(void);
bool audio_panel(atom_widget *parent, void (*close_cb)(void));

#endif
