/* SPDX-License-Identifier: Apache-2.0
 * Test reversible X11 properties using the reported WeCom geometry, without a display. */
#include <freerdp/config.h>
#include <X11/Xatom.h>
#include <X11/keysym.h>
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
static unsigned short shapeWidth = 580;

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
	rect->width = customRegion ? 20 : shapeWidth;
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
static void expect_masked(const xfContext* xfc, const xfAppWindow* w)
{
	CHECK(emptyInput && opacitySet && opacity == 0 && w->ime.masked && w->is_mapped);
	CHECK(xfc->railplusImeDismissed == w->handle);
}
static void expect_restored(const xfContext* xfc, const xfAppWindow* w, unsigned long saved)
{
	CHECK(!emptyInput && opacitySet && opacity == saved && !w->ime.masked && w->is_mapped);
	CHECK(!xfc->railplusImeDismissed);
}
static void expect_no_restore(xfContext* xfc, xfAppWindow* candidate, xfAppWindow* wrong,
                              Window target)
{
	const KeySym keys[] = { XK_BackSpace, XK_Delete, XK_Left, XK_Up,
	                        XK_Right,     XK_Down,   XK_Prior, XK_Next };
	const unsigned int mods[] = { ControlMask, Mod1Mask, Mod4Mask };
	for (size_t i = 0; i < ARRAYSIZE(keys); i++)
	{
		xf_ime_key(xfc, target, keys[i], 0);
		expect_masked(xfc, candidate);
	}
	for (size_t i = 0; i < ARRAYSIZE(mods); i++)
	{
		xf_ime_key(xfc, target, XK_p, mods[i]);
		xf_ime_server_event(xfc, candidate, XF_IME_PAINT);
		expect_masked(xfc, candidate);
	}
	xf_ime_key(xfc, 999, XK_p, 0);
	xf_ime_server_event(xfc, candidate, XF_IME_SHOW);
	xf_ime_server_event(xfc, candidate, XF_IME_VISIBLE);
	xf_ime_server_event(xfc, candidate, XF_IME_RESIZE);
	xf_ime_server_event(xfc, candidate, XF_IME_PAINT);
	xf_ime_server_event(xfc, wrong, XF_IME_PAINT);
	expect_masked(xfc, candidate);
}
static void expect_letter_restore(xfContext* xfc, xfAppWindow* candidate, xfAppWindow* wrong,
                                  Window target, unsigned long saved, xfImeEvidence evidence)
{
	xf_ime_key(xfc, target, XK_p, 0);
	expect_masked(xfc, candidate);
	xf_ime_server_event(xfc, candidate, XF_IME_SHOW);
	xf_ime_server_event(xfc, candidate, XF_IME_VISIBLE);
	expect_masked(xfc, candidate);
	xf_ime_server_event(xfc, wrong, XF_IME_PAINT);
	expect_masked(xfc, candidate);
	xf_ime_server_event(xfc, candidate, evidence);
	expect_restored(xfc, candidate, saved);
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
	xfAppWindow mainWindow = { .windowId = 1, .handle = 10, .title = "企业微信", .x = 864, .y = 150,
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
	xf_ime_external(&xfc, FALSE);
	/* Observed rp4 residue: center left of main window and above its midline. */
	mainWindow.x = 854;
	mainWindow.y = 122;
	popup.x = 509;
	popup.y = 393;
	popup.width = shapeWidth = 611;
	popup.ownerWindowId = 0;
	xf_ime_key(&xfc, mainWindow.handle, XK_space, ControlMask);
	xf_ime_key(&xfc, mainWindow.handle, XK_a, 0);
	xf_ime_key(&xfc, 999, XK_space, 0);
	xf_ime_click(&xfc, mainWindow.handle);
	CHECK(!emptyInput && !popup.ime.masked);
	xf_ime_external(&xfc, TRUE);
	CHECK(emptyInput && opacity == 0);
	xf_ime_external(&xfc, FALSE);
	CHECK(!emptyInput && opacity == 0xabcdef01);
	const KeySym choices[] = { XK_space, XK_1, XK_Return, XK_Escape, XK_KP_2 };
	for (size_t i = 0; i < ARRAYSIZE(choices); i++)
	{
		xf_ime_key(&xfc, mainWindow.handle, choices[i], 0);
		CHECK(emptyInput && opacity == 0 && xfc.railplusImeDismissed == CANDIDATE);
		expect_masked(&xfc, &popup);
		expect_no_restore(&xfc, &popup, &mainWindow, mainWindow.handle);
		xf_ime_external(&xfc, TRUE);
		xf_ime_server_event(&xfc, &popup, XF_IME_PAINT);
		xf_ime_server_event(&xfc, &popup, XF_IME_RESIZE);
		expect_masked(&xfc, &popup);
		xf_ime_external(&xfc, FALSE);
		CHECK(emptyInput && opacity == 0 && popup.is_mapped);
		expect_masked(&xfc, &popup);
		expect_letter_restore(&xfc, &popup, &mainWindow, mainWindow.handle, 0xabcdef01,
		                      (i % 2) ? XF_IME_RESIZE : XF_IME_PAINT);
		CHECK(!emptyInput && opacity == 0xabcdef01 && !xfc.railplusImeDismissed);
	}
	xf_ime_click(&xfc, CANDIDATE);
	CHECK(emptyInput && opacity == 0);
	popup.is_mapped = FALSE;
	xf_ime_reevaluate_locked(&xfc);
	CHECK(!emptyInput && opacity == 0xabcdef01 && !xfc.railplusImeDismissed);
	popup.is_mapped = TRUE;
	xf_ime_click(&xfc, CANDIDATE);
	expect_masked(&xfc, &popup);
	expect_no_restore(&xfc, &popup, &mainWindow, mainWindow.handle);
	expect_letter_restore(&xfc, &popup, &mainWindow, mainWindow.handle, 0xabcdef01,
	                      XF_IME_RESIZE);
	xf_ime_key(&xfc, mainWindow.handle, XK_space, 0);
	xf_ime_key(&xfc, mainWindow.handle, XK_p, 0);
	expect_masked(&xfc, &popup);
	xf_ime_external(&xfc, TRUE);
	xf_ime_server_event(&xfc, &popup, XF_IME_PAINT);
	xf_ime_server_event(&xfc, &popup, XF_IME_RESIZE);
	xf_ime_server_event(&xfc, &popup, XF_IME_SHOW);
	xf_ime_server_event(&xfc, &popup, XF_IME_VISIBLE);
	expect_masked(&xfc, &popup);
	xf_ime_external(&xfc, FALSE);
	expect_masked(&xfc, &popup);
	xf_ime_server_event(&xfc, &popup, XF_IME_PAINT);
	expect_masked(&xfc, &popup);
	xf_ime_server_event(&xfc, &popup, XF_IME_EMPTY);
	CHECK(!emptyInput && opacitySet && opacity == 0xabcdef01 && !popup.ime.masked &&
	      !xfc.railplusImeDismissed);
	const KeySym cancels[] = { XK_BackSpace, XK_Delete, XK_Escape };
	for (size_t i = 0; i < ARRAYSIZE(cancels); i++)
	{
		xf_ime_key(&xfc, mainWindow.handle, XK_space, 0);
		expect_masked(&xfc, &popup);
		xf_ime_key(&xfc, mainWindow.handle, XK_p, 0);
		expect_masked(&xfc, &popup);
		xf_ime_key(&xfc, mainWindow.handle, cancels[i], 0);
		expect_masked(&xfc, &popup);
		xf_ime_server_event(&xfc, &popup, XF_IME_PAINT);
		xf_ime_server_event(&xfc, &popup, XF_IME_RESIZE);
		expect_masked(&xfc, &popup);
		xf_ime_server_event(&xfc, &popup, XF_IME_HIDE);
		expect_restored(&xfc, &popup, 0xabcdef01);
	}
	opacitySet = FALSE;
	opacity = 0;
	xf_ime_key(&xfc, mainWindow.handle, XK_space, 0);
	expect_masked(&xfc, &popup);
	xf_ime_server_event(&xfc, &popup, XF_IME_EMPTY);
	CHECK(!emptyInput && !opacitySet && !popup.ime.masked && !xfc.railplusImeDismissed);
	opacity = 0xabcdef01;
	opacitySet = TRUE;
	xfAppWindow duplicate = popup;
	duplicate.handle = 99;
	duplicate.windowId = 3;
	CHECK(HashTable_Insert(xfc.railWindows, &duplicate.windowId, &duplicate));
	xf_ime_key(&xfc, mainWindow.handle, XK_space, 0);
	CHECK(!emptyInput && !popup.ime.masked && !duplicate.ime.masked);
	HashTable_Free(xfc.railWindows);
	puts("PASS: IME geometry, selection, evidence, cancellation, opacity, XID reuse and menu guards");
	return 0;
}
