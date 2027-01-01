/* SPDX-License-Identifier: Apache-2.0
 * Test reversible X11 properties using the reported WeCom geometry, without a display. */
#include <freerdp/config.h>
#include <X11/Xatom.h>
#include <X11/extensions/shape.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "xfreerdp.h"
#include "xf_ime.h"
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "IME check failed: %s\n", #c); abort(); } } while (0)

enum { CANDIDATE = 11, OPACITY = 12, TYPE = 13, DROPDOWN = 14 };
static BOOL opacitySet, emptyInput, customRegion;
static unsigned long opacity;

Window __wrap_XGetSelectionOwner(Display* d, Atom selection) { return 1; }
Status __wrap_XGetTransientForHint(Display* d, Window w, Window* owner) { return 0; }
int __wrap_XFlush(Display* d) { return 1; }
int __wrap_XGetWindowProperty(Display* d, Window w, Atom prop, long offset, long length, Bool del,
                              Atom want, Atom* type, int* format, unsigned long* count,
                              unsigned long* rest, unsigned char** data)
{
	CHECK(w == CANDIDATE && !del && (prop == TYPE || prop == OPACITY));
	*rest = 0;
	if (prop == OPACITY && !opacitySet)
	{
		*data = NULL;
		*type = None;
		return Success;
	}
	unsigned long* value = malloc(sizeof(*value));
	CHECK(value);
	*value = prop == TYPE ? DROPDOWN : opacity;
	*data = (unsigned char*)value;
	*count = 1;
	*format = 32;
	*type = want;
	return Success;
}
int __wrap_XChangeProperty(Display* d, Window w, Atom prop, Atom type, int format, int mode,
                           const unsigned char* data, int n)
{
	CHECK(w == CANDIDATE && prop == OPACITY && type == XA_CARDINAL && format == 32 && n == 1);
	memcpy(&opacity, data, sizeof(opacity));
	opacitySet = TRUE;
	return 1;
}
int __wrap_XDeleteProperty(Display* d, Window w, Atom prop)
{
	CHECK(w == CANDIDATE && prop == OPACITY);
	opacitySet = FALSE;
	return 1;
}
XRectangle* __wrap_XShapeGetRectangles(Display* d, Window w, int kind, int* count, int* order)
{
	CHECK(w == CANDIDATE && kind == ShapeInput);
	XRectangle* rect = calloc(1, sizeof(*rect));
	CHECK(rect);
	rect->width = customRegion ? 20 : 580;
	rect->height = 45;
	*count = 1;
	return rect;
}
void __wrap_XShapeCombineRectangles(Display* d, Window w, int kind, int x, int y,
                                    XRectangle* rectangles, int n, int op, int ordering)
{
	CHECK(w == CANDIDATE && kind == ShapeInput && op == ShapeSet && n == 0);
	emptyInput = TRUE;
}
void __wrap_XShapeCombineMask(Display* d, Window w, int kind, int x, int y, Pixmap src, int op)
{
	CHECK(w == CANDIDATE && kind == ShapeInput && op == ShapeSet && src == None);
	emptyInput = FALSE;
}
int main(void)
{
	xfContext xfc = { 0 };
	xfc.log = WLog_Get("railplus.test");
	xfc.railWindows = HashTable_New(TRUE);
	xfc.railplusImeEnabled = TRUE;
	xfc.railplusImeOpacity = OPACITY;
	xfc.NET_WM_WINDOW_TYPE = TYPE;
	xfc.NET_WM_WINDOW_TYPE_DROPDOWN_MENU = DROPDOWN;
	xfc.display = (Display*)&xfc; /* never dereferenced by the mock functions */
	xfAppWindow mainWindow = { .windowId = 1, .title = "企业微信", .x = 864, .y = 150,
	                           .width = 986, .height = 747 };
	xfAppWindow popup = { .windowId = 2, .x = 818, .y = 786, .width = 580, .height = 45,
	                      .windowStyleKnown = TRUE, .override_redirect = TRUE, .is_mapped = TRUE,
	                      .dwExStyle = WS_EX_NOACTIVATE, .handle = CANDIDATE, .title = "" };
	CHECK(xfc.railWindows);
	CHECK(HashTable_Insert(xfc.railWindows, &mainWindow.windowId, &mainWindow));
	CHECK(HashTable_Insert(xfc.railWindows, &popup.windowId, &popup));
	xf_ime_external(&xfc, TRUE);
	CHECK(emptyInput && opacitySet && opacity == 0 && popup.is_mapped);
	xf_ime_external(&xfc, FALSE);
	CHECK(!emptyInput && !opacitySet && popup.is_mapped);
	opacity = 0xabcdef01;
	opacitySet = TRUE;
	xf_ime_external(&xfc, TRUE);
	CHECK(emptyInput && opacity == 0);
	popup.height = 90; /* XID reused as a menu while external */
	xf_ime_reevaluate_locked(&xfc);
	CHECK(!emptyInput && opacitySet && opacity == 0xabcdef01);
	popup.height = 45;
	customRegion = TRUE;
	xf_ime_reevaluate_locked(&xfc);
	CHECK(!emptyInput && opacity == 0xabcdef01);
	customRegion = FALSE;
	popup.ownerWindowId = 1;
	xf_ime_reevaluate_locked(&xfc);
	CHECK(!emptyInput && opacity == 0xabcdef01);
	HashTable_Free(xfc.railWindows);
	puts("PASS: IME partial overlap, opacity, input, XID reuse and menu guards");
	return 0;
}
