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

#ifndef FREERDP_CLIENT_X11_DIRTY_H
#define FREERDP_CLIENT_X11_DIRTY_H

#include <freerdp/types.h>

/** Maximum number of input rectangles accepted by xf_dirty_merge(). */
#define XF_DIRTY_LIMIT 128u

/**
 * Merge strictly adjacent or duplicate dirty rectangles.
 *
 * Rectangles use half-open coordinates: [left, right) x [top, bottom), i.e.
 * right > left and bottom > top for a non-degenerate rectangle (this matches
 * the X11/xf_gfx convention right = x + width).
 *
 * Only the following merges are performed, and each one covers exactly the
 * same set of pixels as its inputs (no extra pixels are ever painted):
 *  - exact duplicates (deduplication);
 *  - vertical merges of rectangles with identical left/right where one
 *    bottom equals the other top (strictly adjacent rows);
 *  - horizontal merges of rectangles with identical top/bottom where one
 *    right equals the other left (strictly adjacent columns).
 * Overlapping, partially aligned, diagonal or gapped rectangles are never
 * merged. Sparse regions therefore never collapse into a larger rectangle.
 *
 * The input is read-only and is never modified. The output is written into a
 * caller-provided buffer (typically a stack array) only when at least one
 * merge happened.
 *
 * @param src       input rectangle array (read-only), may be NULL if count==0
 * @param count     number of input rectangles
 * @param dst       output buffer for merged rectangles, independent of src
 * @param capacity  number of entries available in dst
 *
 * @return number of merged rectangles written to dst (> 0 and <= count),
 *         or 0 when the caller must paint the original rectangles unchanged.
 *         0 is returned if there is nothing to merge, the input is invalid
 *         or degenerate, count exceeds XF_DIRTY_LIMIT, or the merged result
 *         does not fit into capacity. In all 0 cases dst is left untouched.
 *
 * No dynamic memory is allocated and the work is bounded by XF_DIRTY_LIMIT.
 */
UINT32 xf_dirty_merge(const RECTANGLE_16* src, UINT32 count, RECTANGLE_16* dst, UINT32 capacity);

#endif /* FREERDP_CLIENT_X11_DIRTY_H */
