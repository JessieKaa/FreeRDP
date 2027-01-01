/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * X11 RAIL per-window _NET_WM_ICON storage
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "xf_rail_window_icons.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct
{
	uint32_t* data;
	size_t length;
} xfRailWindowIconEntry;

struct xf_rail_window_icons
{
	/* Entries are ordered from least to most recently updated. */
	xfRailWindowIconEntry entries[XF_RAIL_WINDOW_ICON_MAX_SIZES];
	size_t count;
	size_t bytes;
};

static int validate_property(const long* property, size_t nelements, uint32_t* width,
                             uint32_t* height)
{
	const size_t maxElements = XF_RAIL_WINDOW_ICON_MAX_BYTES / sizeof(uint32_t);

	if (!property || (nelements < 2) || (nelements > maxElements))
		return 0;

	const uint32_t w = (uint32_t)property[0];
	const uint32_t h = (uint32_t)property[1];
	if ((w == 0) || (h == 0))
		return 0;

	const uint64_t pixels = (uint64_t)w * (uint64_t)h;
	if (pixels > (maxElements - 2))
		return 0;

	if (((size_t)pixels + 2) != nelements)
		return 0;

	*width = w;
	*height = h;
	return 1;
}

static int same_icon(const xfRailWindowIconEntry* entry, const long* property,
                     uint32_t width, uint32_t height)
{
	if (!entry || !entry->data || (entry->length < 2))
		return 0;
	if ((entry->data[0] != width) || (entry->data[1] != height))
		return 0;

	for (size_t i = 2; i < entry->length; i++)
	{
		if (entry->data[i] != (uint32_t)property[i])
			return 0;
	}
	return 1;
}

int xf_rail_window_icons_update(xfRailWindowIcons** icons, const long* property,
                                size_t nelements, int* changed)
{
	if (changed)
		*changed = 0;
	if (!icons)
		return 0;

	uint32_t width = 0;
	uint32_t height = 0;
	if (!validate_property(property, nelements, &width, &height))
		return 0;

	xfRailWindowIcons* store = *icons;
	if (store)
	{
		for (size_t i = 0; i < store->count; i++)
		{
			if (same_icon(&store->entries[i], property, width, height))
				return 1;
		}
	}

	const size_t newBytes = nelements * sizeof(uint32_t);
	uint32_t* copy = (uint32_t*)malloc(newBytes);
	if (!copy)
		return 0;
	for (size_t i = 0; i < nelements; i++)
		copy[i] = (uint32_t)property[i];

	if (!store)
	{
		store = (xfRailWindowIcons*)calloc(1, sizeof(xfRailWindowIcons));
		if (!store)
		{
			free(copy);
			return 0;
		}
		*icons = store;
	}

	/* A newer icon for an existing size replaces the old icon. */
	for (size_t i = 0; i < store->count; i++)
	{
		const xfRailWindowIconEntry* entry = &store->entries[i];
		if ((entry->data[0] == width) && (entry->data[1] == height))
		{
			free(entry->data);
			store->bytes -= entry->length * sizeof(uint32_t);
			store->count--;
			memmove(&store->entries[i], &store->entries[i + 1],
			        (store->count - i) * sizeof(xfRailWindowIconEntry));
			store->entries[store->count].data = NULL;
			store->entries[store->count].length = 0;
			break;
		}
	}

	/* Keep the most recently supplied sizes within both limits. */
	while ((store->count >= XF_RAIL_WINDOW_ICON_MAX_SIZES) ||
	       (store->bytes > (XF_RAIL_WINDOW_ICON_MAX_BYTES - newBytes)))
	{
		xfRailWindowIconEntry* oldest = &store->entries[0];
		free(oldest->data);
		store->bytes -= oldest->length * sizeof(uint32_t);
		store->count--;
		memmove(&store->entries[0], &store->entries[1],
		        store->count * sizeof(xfRailWindowIconEntry));
		store->entries[store->count].data = NULL;
		store->entries[store->count].length = 0;
	}

	xfRailWindowIconEntry* entry = &store->entries[store->count];
	entry->data = copy;
	entry->length = nelements;
	store->count++;
	store->bytes += newBytes;
	if (changed)
		*changed = 1;
	return 1;
}

const uint32_t* xf_rail_window_icons_best(const xfRailWindowIcons* icons, uint32_t limit)
{
	const xfRailWindowIconEntry* best = NULL;
	if (!icons)
		return NULL;
	for (size_t i = 0; i < icons->count; i++)
	{
		const xfRailWindowIconEntry* entry = &icons->entries[i];
		if (entry->data[0] <= limit && entry->data[1] <= limit &&
		    (!best || entry->length > best->length))
			best = entry;
	}
	return best ? best->data : NULL;
}

void xf_rail_window_icons_free(xfRailWindowIcons* icons)
{
	if (!icons)
		return;

	for (size_t i = 0; i < icons->count; i++)
		free(icons->entries[i].data);
	free(icons);
}

int xf_rail_window_icons_serialize(const xfRailWindowIcons* icons, unsigned long** property,
                                   size_t* nelements)
{
	if (property)
		*property = NULL;
	if (nelements)
		*nelements = 0;
	if (!icons || !property || !nelements)
		return 0;

	if (icons->bytes > XF_RAIL_WINDOW_ICON_MAX_BYTES)
		return 0;

	const size_t length = icons->bytes / sizeof(uint32_t);
	if (length > (SIZE_MAX / sizeof(unsigned long)))
		return 0;
	if (length == 0)
		return 1;

	unsigned long* result = (unsigned long*)malloc(length * sizeof(unsigned long));
	if (!result)
		return 0;

	size_t pos = 0;
	for (size_t i = 0; i < icons->count; i++)
	{
		const xfRailWindowIconEntry* entry = &icons->entries[i];
		for (size_t j = 0; j < entry->length; j++)
			result[pos++] = (unsigned long)entry->data[j];
	}

	*property = result;
	*nelements = length;
	return 1;
}

size_t xf_rail_window_icons_count(const xfRailWindowIcons* icons)
{
	return icons ? icons->count : 0;
}

size_t xf_rail_window_icons_bytes(const xfRailWindowIcons* icons)
{
	return icons ? icons->bytes : 0;
}
