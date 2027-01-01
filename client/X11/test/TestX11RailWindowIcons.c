/* FreeRDP: Licensed under the Apache License, Version 2.0. */
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../xf_rail_window_icons.h"

#define CHECK(condition)                                                          \
	do                                                                            \
	{                                                                             \
		if (!(condition))                                                         \
		{                                                                         \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
			return 1;                                                             \
		}                                                                         \
	} while (0)

static long* make_icon(uint32_t width, uint32_t height, uint32_t color)
{
	const uint64_t pixels = (uint64_t)width * height;
	if (pixels > (SIZE_MAX / sizeof(long)) - 2)
		return NULL;

	const size_t count = (size_t)pixels + 2;
	long* icon = (long*)malloc(count * sizeof(long));
	if (!icon)
		return NULL;

	icon[0] = (long)width;
	icon[1] = (long)height;
	for (size_t i = 2; i < count; i++)
		icon[i] = (long)color;
	return icon;
}

static int update(xfRailWindowIcons** icons, const long* property, size_t count, int expectedChanged)
{
	int changed = -1;
	if (!xf_rail_window_icons_update(icons, property, count, &changed))
		return 0;
	return changed == expectedChanged;
}

static int test_duplicate_and_replace(void)
{
	xfRailWindowIcons* icons = NULL;
	long* first = make_icon(16, 16, 0x11223344u);
	CHECK(first);

	/* The window icon and cached icon paths can both deliver the same data. */
	CHECK(update(&icons, first, 2 + 16 * 16, 1));
	CHECK(xf_rail_window_icons_count(icons) == 1);
	CHECK(update(&icons, first, 2 + 16 * 16, 0));
	CHECK(xf_rail_window_icons_count(icons) == 1);

	unsigned long* property = NULL;
	size_t nelements = 0;
	CHECK(xf_rail_window_icons_serialize(icons, &property, &nelements));
	CHECK(nelements == 2 + 16 * 16);
	CHECK(property[0] == 16);
	CHECK(property[1] == 16);
	CHECK(property[2] == 0x11223344u);
	free(property);

	long* replacement = make_icon(16, 16, 0x55667788u);
	CHECK(replacement);
	CHECK(update(&icons, replacement, 2 + 16 * 16, 1));
	CHECK(xf_rail_window_icons_count(icons) == 1);
	CHECK(xf_rail_window_icons_serialize(icons, &property, &nelements));
	CHECK(nelements == 2 + 16 * 16);
	CHECK(property[2] == 0x55667788u);

	free(property);
	free(first);
	free(replacement);
	xf_rail_window_icons_free(icons);
	return 0;
}

static int test_bounds_and_eviction(void)
{
	xfRailWindowIcons* icons = NULL;
	long* input[XF_RAIL_WINDOW_ICON_MAX_SIZES + 1] = { 0 };

	for (uint32_t i = 0; i < XF_RAIL_WINDOW_ICON_MAX_SIZES + 1; i++)
	{
		input[i] = make_icon(i + 1, 2, 0x10000000u + i);
		CHECK(input[i]);
		CHECK(update(&icons, input[i], 2 + (i + 1) * 2, 1));
	}

	CHECK(xf_rail_window_icons_count(icons) == XF_RAIL_WINDOW_ICON_MAX_SIZES);
	unsigned long* property = NULL;
	size_t nelements = 0;
	CHECK(xf_rail_window_icons_serialize(icons, &property, &nelements));
	CHECK(nelements > 0);
	const unsigned long expectedWidths[XF_RAIL_WINDOW_ICON_MAX_SIZES] = { 2, 3, 4,
	                                                                     5, 6, 7, 8, 9 };
	size_t pos = 0;
	for (size_t i = 0; i < XF_RAIL_WINDOW_ICON_MAX_SIZES; i++)
	{
		CHECK(property[pos] == expectedWidths[i]);
		CHECK(property[pos + 1] == 2);
		pos += 2 + property[pos] * property[pos + 1];
	}
	CHECK(pos == nelements);
	free(property);

	/* Exactly 1 MiB of CARDINAL data is accepted. */
	const uint32_t maxElements = XF_RAIL_WINDOW_ICON_MAX_BYTES / 4;
	long* maxIcon = make_icon(2, maxElements / 2 - 1, 0xabcdef01u);
	CHECK(maxIcon);
	CHECK(xf_rail_window_icons_bytes(NULL) == 0);
	CHECK(xf_rail_window_icons_count(NULL) == 0);
	CHECK(update(&icons, maxIcon, maxElements, 1));
	CHECK(xf_rail_window_icons_count(icons) == 1);
	CHECK(xf_rail_window_icons_bytes(icons) == XF_RAIL_WINDOW_ICON_MAX_BYTES);

	long* small = make_icon(1, 1, 0x01020304u);
	CHECK(small);
	CHECK(update(&icons, small, 3, 1));
	CHECK(xf_rail_window_icons_count(icons) == 1);
	CHECK(xf_rail_window_icons_bytes(icons) == 3 * 4);
	CHECK(xf_rail_window_icons_serialize(icons, &property, &nelements));
	CHECK(nelements == 3);
	CHECK(property[0] == 1 && property[1] == 1);
	free(property);

	/* An icon larger than the total budget is rejected without changing the store. */
	long* oversized = (long*)calloc(maxElements + 1, sizeof(long));
	CHECK(oversized);
	/* 3 * 87381 + 2 = maxElements + 1: a valid icon 4 bytes over the budget. */
	oversized[0] = 3;
	oversized[1] = 87381;
	int changed = -1;
	CHECK(!xf_rail_window_icons_update(&icons, oversized, maxElements + 1, &changed));
	CHECK(changed == 0);
	CHECK(xf_rail_window_icons_count(icons) == 1);
	CHECK(xf_rail_window_icons_bytes(icons) == 3 * 4);

	free(oversized);
	free(maxIcon);
	free(small);
	for (size_t i = 0; i < XF_RAIL_WINDOW_ICON_MAX_SIZES + 1; i++)
		free(input[i]);
	xf_rail_window_icons_free(icons);
	return 0;
}

static int test_lp64_and_windows(void)
{
	xfRailWindowIcons* first = NULL;
	xfRailWindowIcons* second = NULL;
	long icon1[] = { 2, 1, (long)0xffffffffu, (long)0x80000000u };
	long icon2[] = { 2, 1, (long)0xa1b2c3d4u, (long)0x00000001u };

	CHECK(update(&first, icon1, 4, 1));
	CHECK(update(&second, icon2, 4, 1));

	unsigned long* property = NULL;
	size_t nelements = 0;
	CHECK(xf_rail_window_icons_serialize(first, &property, &nelements));
	CHECK(nelements == 4);
	for (size_t i = 0; i < nelements; i++)
		CHECK(property[i] == (unsigned long)(uint32_t)icon1[i]);
	if (sizeof(unsigned long) == 8)
	{
		CHECK((property[2] >> 32) == 0);
		CHECK((property[3] >> 32) == 0);
	}
	free(property);

	CHECK(xf_rail_window_icons_serialize(second, &property, &nelements));
	CHECK(nelements == 4);
	CHECK(property[2] == (unsigned long)(uint32_t)icon2[2]);
	free(property);

	xf_rail_window_icons_free(first);
	xf_rail_window_icons_free(second);
	return 0;
}

static int test_invalid_input(void)
{
	xfRailWindowIcons* icons = NULL;
	long good[] = { 1, 1, 0x12345678u };
	CHECK(update(&icons, good, 3, 1));

	long zeroWidth[] = { 0, 1, 0 };
	long zeroHeight[] = { 1, 0, 0 };
	long badLength[] = { 1, 1, 0, 0 };
	long overflow[] = { (long)UINT32_MAX, (long)UINT32_MAX };
	long overflow2[] = { 0x10000u, 0x10000u };

	CHECK(!xf_rail_window_icons_update(NULL, good, 3, NULL));
	CHECK(!xf_rail_window_icons_update(&icons, NULL, 3, NULL));
	CHECK(!xf_rail_window_icons_update(&icons, good, 0, NULL));
	CHECK(!xf_rail_window_icons_update(&icons, good, 1, NULL));
	CHECK(!xf_rail_window_icons_update(&icons, zeroWidth, 3, NULL));
	CHECK(!xf_rail_window_icons_update(&icons, zeroHeight, 3, NULL));
	CHECK(!xf_rail_window_icons_update(&icons, badLength, 4, NULL));
	CHECK(!xf_rail_window_icons_update(&icons, overflow, 2, NULL));
	CHECK(!xf_rail_window_icons_update(&icons, overflow2, 2, NULL));
	CHECK(xf_rail_window_icons_count(icons) == 1);
	CHECK(xf_rail_window_icons_bytes(icons) == 3 * 4);

	unsigned long* property = NULL;
	size_t nelements = 0;
	CHECK(!xf_rail_window_icons_serialize(NULL, &property, &nelements));
	CHECK(!xf_rail_window_icons_serialize(icons, NULL, &nelements));
	CHECK(!xf_rail_window_icons_serialize(icons, &property, NULL));

	xf_rail_window_icons_free(icons);
	xf_rail_window_icons_free(NULL);
	return 0;
}

int main(void)
{
	if (test_duplicate_and_replace())
		return 1;
	if (test_bounds_and_eviction())
		return 1;
	if (test_lp64_and_windows())
		return 1;
	if (test_invalid_input())
		return 1;
	(void)puts("TestX11RailWindowIcons: OK");
	return 0;
}
