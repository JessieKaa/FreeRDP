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

#ifndef FREERDP_CLIENT_X11_RAIL_WINDOW_ICONS_H
#define FREERDP_CLIENT_X11_RAIL_WINDOW_ICONS_H

#include <stddef.h>
#include <stdint.h>

#define XF_RAIL_WINDOW_ICON_MAX_SIZES 8u
/* Maximum _NET_WM_ICON payload size in 32-bit CARDINAL values: 1 MiB. */
#define XF_RAIL_WINDOW_ICON_MAX_BYTES (1024u * 1024u)

typedef struct xf_rail_window_icons xfRailWindowIcons;

/* property is an _NET_WM_ICON array of CARDINAL values stored in Xlib's long format. */
int xf_rail_window_icons_update(xfRailWindowIcons** icons, const long* property,
                                size_t nelements, int* changed);
void xf_rail_window_icons_free(xfRailWindowIcons* icons);
/* Borrowed width, height, then ARGB; valid until the next update. */
const uint32_t* xf_rail_window_icons_best(const xfRailWindowIcons* icons, uint32_t limit);

/* Returns a newly allocated Xlib long-format array containing all retained icons. */
int xf_rail_window_icons_serialize(const xfRailWindowIcons* icons, unsigned long** property,
                                   size_t* nelements);

size_t xf_rail_window_icons_count(const xfRailWindowIcons* icons);
size_t xf_rail_window_icons_bytes(const xfRailWindowIcons* icons);

#endif
