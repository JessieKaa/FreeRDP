/* SPDX-License-Identifier: Apache-2.0
 * WeCom X11 IME fallback. Never change the server's show state or unmap a popup.
 */
#include <freerdp/config.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <X11/Xatom.h>
#include "xfreerdp.h"
#include "xf_ime.h"
#ifdef WITH_XEXT
#include <X11/extensions/shape.h>
#endif

void xf_ime_reset(xfContext* xfc)
{
	const char* mode = getenv("RAILPLUS_IME");
	xfc->railplusImeEnabled = mode && strcmp(mode, "wecom") == 0;
	xfc->railplusImeExternal = FALSE;
	xfc->railplusImeOpacity = None;
	xfc->railplusImeCompositor = None;
}

static BOOL is_main(const xfAppWindow* w)
{
	return w && !w->override_redirect && !w->is_transient && w->title &&
	       !w->ownerWindowId && !(w->dwStyle & WS_CHILD) && strcmp(w->title, "企业微信") == 0;
}

static BOOL is_candidate(const xfAppWindow* w, const xfAppWindow* main)
{
	if (!main || w == main || !w->handle || !w->is_mapped || !w->override_redirect ||
	    !w->windowStyleKnown || w->ownerWindowId || (w->dwStyle & WS_CHILD) ||
	    !(w->dwExStyle & (WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW)) ||
	    (w->title && w->title[0] && strcmp(w->title, "RdpRailWindow") != 0))
		return FALSE;
	/* This profile targets the observed 45px single-line candidate strip only.
	 * Its left edge can extend past the main window. Require majority overlap. */
	if (w->height != 45 || w->width < 90 || w->width >= main->width || main->height <= 90)
		return FALSE;
	const INT64 x = (INT64)w->x - main->x;
	const INT64 y = (INT64)w->y - main->y;
	return x + w->width / 2 >= 0 && x + w->width / 2 < main->width &&
	       y + w->height / 2 >= main->height / 2 && y + w->height / 2 < main->height;
}

#ifdef WITH_XEXT
static BOOL can_mask(xfContext* xfc)
{
	if (!xfc->display)
		return FALSE;
	if (!xfc->railplusImeOpacity)
	{
		int event = 0, error = 0, major = 0, minor = 0;
		if (!XShapeQueryExtension(xfc->display, &event, &error) ||
		    !XShapeQueryVersion(xfc->display, &major, &minor) || (major == 1 && minor < 1))
			return FALSE;
		char selection[48];
		snprintf(selection, sizeof(selection), "_NET_WM_CM_S%d", xfc->screen_number);
		xfc->railplusImeCompositor = XInternAtom(xfc->display, selection, False);
		xfc->railplusImeOpacity = XInternAtom(xfc->display, "_NET_WM_WINDOW_OPACITY", False);
	}
	return xfc->railplusImeOpacity && XGetSelectionOwner(xfc->display, xfc->railplusImeCompositor) != None;
}

static void mask(xfContext* xfc, xfAppWindow* w)
{
	Display* d = xfc->display;
	Window owner = None;
	if (!can_mask(xfc) || XGetTransientForHint(d, w->handle, &owner))
		return;
	Atom type = None;
	int format = 0;
	unsigned long count = 0, left = 0;
	unsigned char* value = NULL;
	if (XGetWindowProperty(d, w->handle, xfc->NET_WM_WINDOW_TYPE, 0, 1, False, XA_ATOM,
	                       &type, &format, &count, &left, &value) != Success)
		return;
	Atom kind = None;
	if (type == XA_ATOM && format == 32 && count == 1 && value)
		memcpy(&kind, value, sizeof(kind));
	XFree(value);
	if (!kind || kind != xfc->NET_WM_WINDOW_TYPE_DROPDOWN_MENU)
		return;

	/* Never replace a custom input region: it might belong to a real interactive menu. */
	int n = 0, order = 0;
	XRectangle* rects = XShapeGetRectangles(d, w->handle, ShapeInput, &n, &order);
	const BOOL full = rects && n == 1 && !rects[0].x && !rects[0].y &&
	                  rects[0].width == w->width && rects[0].height == w->height;
	XFree(rects);
	if (!full)
		return;
	value = NULL;
	if (XGetWindowProperty(d, w->handle, xfc->railplusImeOpacity, 0, 1, False, XA_CARDINAL,
	                       &type, &format, &count, &left, &value) != Success)
		return;
	if (type != None && (type != XA_CARDINAL || format != 32 || count != 1 || left || !value))
	{
		XFree(value);
		return;
	}
	w->ime.opacityPresent = type != None;
	if (w->ime.opacityPresent)
		memcpy(&w->ime.opacity, value, sizeof(w->ime.opacity));
	XFree(value);
	const unsigned long zero = 0;
	XChangeProperty(d, w->handle, xfc->railplusImeOpacity, XA_CARDINAL, 32, PropModeReplace,
	                (const unsigned char*)&zero, 1);
	XShapeCombineRectangles(d, w->handle, ShapeInput, 0, 0, NULL, 0, ShapeSet, Unsorted);
	w->ime.masked = TRUE;
	WLog_Print(xfc->log, WLOG_INFO, "RAILPLUS_IME masked candidate");
}
#endif

void xf_ime_restore(xfContext* xfc, xfAppWindow* w)
{
#ifdef WITH_XEXT
	if (w->ime.masked && w->handle && xfc->display)
	{
		if (w->ime.opacityPresent)
			XChangeProperty(xfc->display, w->handle, xfc->railplusImeOpacity, XA_CARDINAL, 32,
			                PropModeReplace, (const unsigned char*)&w->ime.opacity, 1);
		else
			XDeleteProperty(xfc->display, w->handle, xfc->railplusImeOpacity);
		XShapeCombineMask(xfc->display, w->handle, ShapeInput, 0, 0, None, ShapeSet);
		w->ime.masked = FALSE;
		WLog_Print(xfc->log, WLOG_INFO, "RAILPLUS_IME restored candidate");
	}
#else
	(void)xfc;
	(void)w;
#endif
}

typedef struct
{
	xfContext* xfc;
	const xfAppWindow* main;
} ImeCheck;

static BOOL find_main(const void* key, void* value, void* arg)
{
	(void)key;
	ImeCheck* check = arg;
	if (is_main(value))
	{
		if (check->main)
		{
			check->main = NULL;
			return FALSE;
		}
		check->main = value;
	}
	return TRUE;
}

static BOOL evaluate(const void* key, void* value, void* arg)
{
	(void)key;
	xfAppWindow* w = value;
	ImeCheck* check = arg;
	if (w && !is_candidate(w, check->main))
		xf_ime_restore(check->xfc, w);
#ifdef WITH_XEXT
	else if (w && !w->ime.masked)
		mask(check->xfc, w);
#endif
	return TRUE;
}

static void evaluate_all(xfContext* xfc)
{
	ImeCheck check = { .xfc = xfc };
	if (xfc->railplusImeExternal && !HashTable_Foreach(xfc->railWindows, find_main, &check))
		check.main = NULL;
	if (!HashTable_Foreach(xfc->railWindows, evaluate, &check))
		WLog_Print(xfc->log, WLOG_WARN, "RAILPLUS_IME evaluation interrupted");
}

void xf_ime_reevaluate_locked(xfContext* xfc)
{
	if (xfc->railplusImeExternal && xfc->railWindows)
		evaluate_all(xfc);
}

void xf_ime_external(xfContext* xfc, BOOL external)
{
	if (!xfc->railplusImeEnabled || !xfc->railWindows || xfc->railplusImeExternal == external)
		return;
	xf_AppWindowsLock(xfc, TRUE);
	xfc->railplusImeExternal = external;
	evaluate_all(xfc);
	xf_AppWindowsUnlock(xfc, TRUE);
	XFlush(xfc->display);
}
