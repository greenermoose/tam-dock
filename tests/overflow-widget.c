/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "../src/dock-util.h"

#include <assert.h>
#include <stdio.h>

#define N 96

static size_t trues(const bool *kept, size_t count)
{
	size_t n = 0;
	for (size_t i = 0; i < count; i++)
		n += kept[i] ? 1 : 0;
	return n;
}

static void test_empty(void)
{
	bool kept[N] = { true };
	prog_keep(0, SIZE_MAX, 5, kept);
	/* Nothing to fill; must not crash. */
	assert(trues(kept, 0) == 0);
}

static void test_no_anchor(void)
{
	bool kept[N] = { false };
	prog_keep(6, SIZE_MAX, 2, kept);
	for (size_t i = 0; i < 4; i++)
		assert(!kept[i]);
	assert(kept[4] && kept[5]);
}

static void test_anchor_middle(void)
{
	/* Playpen order: workspaces(0) tamversion(1) clock(2, anchor) ...
	 * agents(13) keyboard(14). Keep the anchor plus the two trailing. */
	bool kept[N] = { false };
	prog_keep(15, 2, 2, kept);
	for (size_t i = 0; i < 13; i++)
		assert(kept[i] == (i == 2));
	assert(kept[13] && kept[14]);
}

static void test_anchor_first(void)
{
	bool kept[N] = { false };
	prog_keep(4, 0, 2, kept);
	assert(kept[0] && !kept[1] && kept[2] && kept[3]);
}

static void test_anchor_last(void)
{
	bool kept[N] = { false };
	prog_keep(4, 3, 2, kept);
	assert(!kept[0] && kept[1] && kept[2] && kept[3]);
}

static void test_keep_zero(void)
{
	bool kept[N] = { false };
	prog_keep(5, 2, 0, kept);
	for (size_t i = 0; i < 5; i++)
		assert(kept[i] == (i == 2));
}

static void test_keep_all(void)
{
	bool kept[N] = { false };
	prog_keep(4, 1, 7, kept);
	for (size_t i = 0; i < 4; i++)
		assert(kept[i]);
}

static void test_bad_anchor(void)
{
	/* Out-of-range anchors keep no anchor, only the trailing keep. */
	bool kept[N] = { false };
	prog_keep(4, 9, 2, kept);
	assert(!kept[0] && !kept[1] && kept[2] && kept[3]);
}

static void test_leading_widget_overflows(void)
{
	/* Seat-proof shape: weather first, then pins, no anchor. The
	 * leading widget must fall into Overflow on a narrow bar. */
	bool kept[N] = { false };
	prog_keep(19, SIZE_MAX, 5, kept);
	for (size_t i = 0; i < 14; i++)
		assert(!kept[i]);
	for (size_t i = 14; i < 19; i++)
		assert(kept[i]);
}

int main(void)
{
	test_empty();
	test_no_anchor();
	test_anchor_middle();
	test_anchor_first();
	test_anchor_last();
	test_keep_zero();
	test_keep_all();
	test_bad_anchor();
	test_leading_widget_overflows();
	puts("overflow: prog_keep keeps the anchor plus trailing controls");
	return 0;
}
