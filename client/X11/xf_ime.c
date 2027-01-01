/* SPDX-License-Identifier: Apache-2.0
 * WeCom X11 IME fallback. Never change the server's show state or unmap a popup.
 */
#include <freerdp/config.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <X11/Xatom.h>
#include <X11/keysym.h>
#include "xfreerdp.h"
#include "xf_ime.h"
#ifdef WITH_XEXT
#include <X11/extensions/shape.h>
#endif

static const char* phase_name(xfImePhase phase)
{
	switch (phase)
	{
		case XF_IME_PHASE_PLAIN:
			return "plain";
		case XF_IME_PHASE_SELECTED:
			return "selected";
		case XF_IME_PHASE_AWAIT:
			return "await";
	}
	return "unknown";
}

/* Diagnostics only: log transition reasons, never keys, contents or raw ids. */
static void set_phase(xfContext* xfc, xfImePhase phase, const char* reason)
{
	const xfImePhase previous = xfc->railplusImePhase;
	if (previous == phase)
		return;
	xfc->railplusImePhase = phase;
	if (phase == XF_IME_PHASE_PLAIN)
		xfc->railplusImeReturnRestore = FALSE;
	WLog_Print(xfc->log, WLOG_INFO, "RAILPLUS_IME phase %s->%s (%s)", phase_name(previous),
	           phase_name(phase), reason);
}

void xf_ime_reset(xfContext* xfc)
{
	const char* mode = getenv("RAILPLUS_IME");
	xfc->railplusImeEnabled = mode && strcmp(mode, "wecom") == 0;
	xfc->railplusImeExternal = FALSE;
	xfc->railplusImeDismissed = None;
	xfc->railplusImePhase = XF_IME_PHASE_PLAIN;
	xfc->railplusImeReturnRestore = FALSE;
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
	/* A floating input strip may cross either edge or appear in the upper half
	 * (611px strip with only 266px inside the main window was observed). */
	if (w->height != 45 || w->width < 90 || w->width >= main->width || main->height <= 90)
		return FALSE;
	const INT64 x = (INT64)w->x - main->x;
	const INT64 y = (INT64)w->y - main->y;
	const INT64 left = x > 0 ? x : 0;
	const INT64 right = x + w->width < main->width ? x + w->width : main->width;
	return (right - left) * 3 >= w->width && y + w->height / 2 >= 0 &&
	       y + w->height / 2 < main->height;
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
	if (xfc->railplusImeDismissed == w->handle ||
	    (xfc->railplusImePhase != XF_IME_PHASE_PLAIN && w->ime.masked))
	{
		if (xfc->railplusImeDismissed == w->handle)
			xfc->railplusImeDismissed = None;
		set_phase(xfc, XF_IME_PHASE_PLAIN, "lifecycle restore");
	}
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
	if (w && ((!check->xfc->railplusImeExternal && check->xfc->railplusImeDismissed != w->handle) ||
	          !is_candidate(w, check->main)))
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
	if ((xfc->railplusImeExternal || xfc->railplusImeDismissed) &&
	    !HashTable_Foreach(xfc->railWindows, find_main, &check))
		check.main = NULL;
	if (!HashTable_Foreach(xfc->railWindows, evaluate, &check))
		WLog_Print(xfc->log, WLOG_WARN, "RAILPLUS_IME evaluation interrupted");
}

void xf_ime_reevaluate_locked(xfContext* xfc)
{
	if ((xfc->railplusImeExternal || xfc->railplusImeDismissed) && xfc->railWindows)
		evaluate_all(xfc);
}

typedef struct
{
	const xfAppWindow* main;
	xfAppWindow* popup;
} ImeSelection;

static BOOL find_candidate(const void* key, void* value, void* arg)
{
	(void)key;
	ImeSelection* s = arg;
	if (is_candidate(value, s->main))
	{
		if (s->popup)
			return FALSE;
		s->popup = value;
	}
	return TRUE;
}

/* RAIL has no composition-commit callback here. Treat a selection gesture as
 * provisional only for a unique, positively identified WeCom input strip.
 * No key values, coordinates or window contents are retained or logged. */
static void selection(xfContext* xfc, Window target, BOOL mouse)
{
	if (!xfc->railplusImeEnabled || !xfc->railWindows || !target || xfc->railplusImeExternal)
		return;
	xf_AppWindowsLock(xfc, TRUE);
	ImeCheck check = { .xfc = xfc };
	if (HashTable_Foreach(xfc->railWindows, find_main, &check) && check.main &&
	    (mouse || check.main->handle == target))
	{
		ImeSelection s = { .main = check.main };
		if (HashTable_Foreach(xfc->railWindows, find_candidate, &s) && s.popup &&
		    (!mouse || s.popup->handle == target))
		{
			if (!s.popup->ime.masked)
			{
#ifdef WITH_XEXT
				mask(xfc, s.popup);
				if (s.popup->ime.masked)
				{
					xfc->railplusImeDismissed = s.popup->handle;
					set_phase(xfc, XF_IME_PHASE_SELECTED, "selection gesture");
				}
#endif
			}
			else if (xfc->railplusImeDismissed == s.popup->handle &&
			         xfc->railplusImePhase == XF_IME_PHASE_AWAIT)
				set_phase(xfc, XF_IME_PHASE_SELECTED, "selection gesture during wait");
		}
	}
	xf_AppWindowsUnlock(xfc, TRUE);
}

void xf_ime_click(xfContext* xfc, Window target)
{
	selection(xfc, target, TRUE);
}

void xf_ime_key(xfContext* xfc, Window target, KeySym key, unsigned int modifiers)
{
	if (!xfc->railplusImeEnabled || (modifiers & (ControlMask | Mod1Mask | Mod4Mask)))
		return;
	const BOOL letter = (key >= XK_a && key <= XK_z) || (key >= XK_A && key <= XK_Z);
	const BOOL edit = key == XK_BackSpace || key == XK_Delete;
	const BOOL nav = edit || key == XK_Left || key == XK_Right || key == XK_Up || key == XK_Down ||
	                 key == XK_Prior || key == XK_Next;
	const BOOL cancel = key == XK_Escape;
	const BOOL gesture = key == XK_space || key == XK_Return || key == XK_KP_Enter || cancel ||
	                     (key >= XK_1 && key <= XK_9) || (key >= XK_KP_1 && key <= XK_KP_9);

	if (xfc->railplusImePhase == XF_IME_PHASE_AWAIT)
	{
		/* Cancel the wait so late updates of the old composition cannot resurface the strip. */
		if (edit || cancel || gesture)
		{
			set_phase(xfc, XF_IME_PHASE_SELECTED, "await cancelled");
			return;
		}
		if (letter)
			return;
	}
	if (letter)
	{
		if (xfc->railplusImePhase == XF_IME_PHASE_SELECTED && xfc->railplusImeDismissed)
			set_phase(xfc, XF_IME_PHASE_AWAIT, "composition start; awaiting remote evidence");
		return;
	}
	/* Selected masking ignores navigation/edit keys; they never restore on their own. */
	if (nav)
		return;
	if (gesture && xfc->railplusImePhase == XF_IME_PHASE_PLAIN)
		selection(xfc, target, FALSE);
}

void xf_ime_server_event(xfContext* xfc, xfAppWindow* w, xfImeEvidence evidence)
{
	if (!xfc->railplusImeEnabled || !w)
		return;
	switch (evidence)
	{
		case XF_IME_HIDE:
		case XF_IME_EMPTY:
			xf_ime_restore(xfc, w);
			return;
		case XF_IME_SHOW:
		case XF_IME_VISIBLE:
			/* Repeated show/visible never clears selection masking by itself. */
			return;
		case XF_IME_RESIZE:
		case XF_IME_PAINT:
			break;
		default:
			return;
	}
	if (xfc->railplusImePhase != XF_IME_PHASE_AWAIT || !w->ime.masked ||
	    xfc->railplusImeDismissed != w->handle)
		return;
	if (xfc->railplusImeExternal)
	{
		/* Stay masked while focus is external; restore only when focus returns. */
		xfc->railplusImeReturnRestore = TRUE;
		return;
	}
	set_phase(xfc, XF_IME_PHASE_PLAIN, "remote evidence on awaiting candidate");
	xf_ime_restore(xfc, w);
}

typedef struct
{
	Window handle;
	xfAppWindow* popup;
} ImeHandle;

static BOOL find_handle(const void* key, void* value, void* arg)
{
	(void)key;
	xfAppWindow* w = value;
	ImeHandle* s = arg;
	if (!w || w->handle != s->handle)
		return TRUE;
	s->popup = w;
	return FALSE;
}

void xf_ime_external(xfContext* xfc, BOOL external)
{
	if (!xfc->railplusImeEnabled || !xfc->railWindows || xfc->railplusImeExternal == external)
		return;
	xf_AppWindowsLock(xfc, TRUE);
	xfc->railplusImeExternal = external;
	evaluate_all(xfc);
	if (!external && xfc->railplusImeReturnRestore)
	{
		ImeHandle s = { .handle = xfc->railplusImeDismissed };
		WLog_Print(xfc->log, WLOG_INFO, "RAILPLUS_IME focus returned with pending evidence");
		if (HashTable_Foreach(xfc->railWindows, find_handle, &s) && s.popup &&
		    s.popup->ime.masked)
		{
			set_phase(xfc, XF_IME_PHASE_PLAIN, "focus returned after remote evidence");
			xf_ime_restore(xfc, s.popup);
		}
	}
	xfc->railplusImeReturnRestore = FALSE;
	xf_AppWindowsUnlock(xfc, TRUE);
	XFlush(xfc->display);
}
