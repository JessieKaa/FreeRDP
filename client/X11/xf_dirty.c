/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * X11 dirty rectangle merge helper (railplus rp8)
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

#include "xf_dirty.h"

static BOOL rect_valid(const RECTANGLE_16* r)
{
	return (r->right > r->left) && (r->bottom > r->top);
}

static BOOL rect_equal(const RECTANGLE_16* a, const RECTANGLE_16* b)
{
	return (a->left == b->left) && (a->top == b->top) && (a->right == b->right) &&
	       (a->bottom == b->bottom);
}

/**
 * Try to merge two strictly adjacent rectangles into a without adding pixels.
 * Returns TRUE and updates a on success.
 */
static BOOL rect_merge_into(RECTANGLE_16* a, const RECTANGLE_16* b)
{
	const BOOL sameColumns = (a->left == b->left) && (a->right == b->right);
	if (sameColumns)
	{
		if (a->bottom == b->top)
		{
			if (b->bottom <= a->bottom)
				return FALSE;
			a->bottom = b->bottom;
			return TRUE;
		}
		if (b->bottom == a->top)
		{
			if (b->top >= a->top)
				return FALSE;
			a->top = b->top;
			return TRUE;
		}
		return FALSE;
	}

	const BOOL sameRows = (a->top == b->top) && (a->bottom == b->bottom);
	if (sameRows)
	{
		if (a->right == b->left)
		{
			if (b->right <= a->right)
				return FALSE;
			a->right = b->right;
			return TRUE;
		}
		if (b->right == a->left)
		{
			if (b->left >= a->left)
				return FALSE;
			a->left = b->left;
			return TRUE;
		}
		return FALSE;
	}
	return FALSE;
}

UINT32 xf_dirty_merge(const RECTANGLE_16* src, UINT32 count, RECTANGLE_16* dst, UINT32 capacity)
{
	RECTANGLE_16 work[XF_DIRTY_LIMIT];
	UINT32 n = 0;
	UINT32 i = 0;

	if (!src || !dst || (capacity == 0))
		return 0;
	if ((count == 0) || (count > XF_DIRTY_LIMIT))
		return 0;

	for (i = 0; i < count; i++)
	{
		if (!rect_valid(&src[i]))
			return 0;
		work[i] = src[i];
	}
	n = count;

	BOOL merged = FALSE;
	BOOL changed = TRUE;
	/* Each successful step removes at least one rectangle, so the outer loop
	 * runs at most count-1 times. */
	while (changed && (n > 1))
	{
		changed = FALSE;
		for (i = 0; i < n && !changed; i++)
		{
			UINT32 j = 0;
			for (j = i + 1; j < n; j++)
			{
				if (rect_equal(&work[i], &work[j]))
				{
					for (UINT32 k = j; k + 1 < n; k++)
						work[k] = work[k + 1];
					n--;
					merged = TRUE;
					changed = TRUE;
					break;
				}
				if (rect_merge_into(&work[i], &work[j]))
				{
					for (UINT32 k = j; k + 1 < n; k++)
						work[k] = work[k + 1];
					n--;
					merged = TRUE;
					changed = TRUE;
					break;
				}
			}
		}
	}

	if (!merged || (n == 0) || (n > capacity))
		return 0;

	for (i = 0; i < n; i++)
		dst[i] = work[i];

	return n;
}
