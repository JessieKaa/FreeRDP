/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * X11 RAILPLUS IME candidate window masking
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

#include <freerdp/config.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <X11/Xlib.h>
#include <X11/Xatom.h>
#ifdef WITH_XEXT
#include <X11/extensions/shape.h>
#endif
#ifdef WITH_XFIXES
#include <X11/extensions/Xfixes.h>
#endif

#include <winpr/crt.h>

#include "xf_ime.h"
#include "xf_rail.h"
#include "xf_window.h"
#include "xfreerdp.h"

/* UTF-8 bytes of the WeCom main window title "Qiye Weixin". */
#define XF_IME_WECOM_TITLE "\xE4\xBC\x81\xE4\xB8\x9A\xE5\xBE\xAE\xE4\xBF\xA1"
#define XF_IME_OPACITY_ATOM "_NET_WM_WINDOW_OPACITY"
#define XF_IME_ACTIVE_ATOM "_NET_ACTIVE_WINDOW"

static BOOL xf_ime_shape_supported(xfContext* xfc)
{
#ifdef WITH_XEXT
	if (!xfc || !xfc->display)
		return FALSE;
	if (!xfc->railplusImeShapeChecked)
	{
		int eventBase = 0;
		int errorBase = 0;
		xfc->railplusImeShapeAvailable =
		    XShapeQueryExtension(xfc->display, &eventBase, &errorBase) ? TRUE : FALSE;
		xfc->railplusImeShapeChecked = TRUE;
	}
	return xfc->railplusImeShapeAvailable;
#else
	(void)xfc;
	return FALSE;
#endif
}

static Atom xf_ime_opacity_atom(xfContext* xfc)
{
	if (!xfc || !xfc->display)
		return None;
	if (xfc->railplusImeOpacity == None)
		xfc->railplusImeOpacity =
		    XInternAtom(xfc->display, XF_IME_OPACITY_ATOM, False);
	return xfc->railplusImeOpacity;
}

static Atom xf_ime_active_atom(xfContext* xfc)
{
	if (!xfc || !xfc->display)
		return None;
	if (xfc->railplusImeNetActive == None)
		xfc->railplusImeNetActive = XInternAtom(xfc->display, XF_IME_ACTIVE_ATOM, True);
	return xfc->railplusImeNetActive;
}

BOOL xf_ime_enabled(xfContext* xfc)
{
	if (!xfc || !xfc->remote_app)
		return FALSE;
	if (xfc->railplusImeMode == 0)
	{
		const char* env = getenv("RAILPLUS_IME");
		xfc->railplusImeMode = ((env != nullptr) && (strcmp(env, "wecom") == 0)) ? 2 : 1;
	}
	return xfc->railplusImeMode == 2;
}

void xf_ime_reset(xfContext* xfc)
{
	if (!xfc)
		return;
	xfc->railplusImeMode = 0;
	xfc->railplusImeOpacity = None;
	xfc->railplusImeNetActive = None;
	xfc->railplusImeRootEvents = FALSE;
	xfc->railplusImeShapeChecked = FALSE;
	xfc->railplusImeShapeAvailable = FALSE;
}

static void xf_ime_state_clear(xfImeWindowState* state)
{
	if (!state)
		return;
	free(state->opacityData);
	free(state->inputRects);
	memset(state, 0, sizeof(*state));
	state->opacityType = None;
}

void xf_ime_window_reset(xfAppWindow* appWindow)
{
	if (!appWindow)
		return;
	xf_ime_state_clear(&appWindow->ime);
	appWindow->ime.masked = FALSE;
}

static BOOL xf_ime_save_opacity(xfContext* xfc, Window handle, xfImeWindowState* state)
{
	if (!state)
		return FALSE;
	const Atom atom = xf_ime_opacity_atom(xfc);
	if (atom == None)
		return FALSE;

	Atom type = None;
	int format = 0;
	unsigned long nitems = 0;
	unsigned long bytes = 0;
	unsigned char* prop = nullptr;
	const int rc = XGetWindowProperty(xfc->display, handle, atom, 0, 16, False, AnyPropertyType,
	                                  &type, &format, &nitems, &bytes, &prop);
	if (rc != Success)
	{
		if (prop)
			XFree(prop);
		return FALSE;
	}

	if ((type == None) || (nitems == 0) || !prop)
	{
		if (prop)
			XFree(prop);
		state->opacityPresent = FALSE;
		return TRUE;
	}

	if (bytes != 0)
	{
		XFree(prop);
		return FALSE;
	}

	size_t elementSize = 0;
	if (format == 32)
		elementSize = sizeof(long);
	else if (format == 16)
		elementSize = sizeof(short);
	else if (format == 8)
		elementSize = sizeof(unsigned char);
	else
	{
		XFree(prop);
		return FALSE;
	}

	const size_t size = (size_t)nitems * elementSize;
	BYTE* copy = (BYTE*)malloc(size);
	if (!copy)
	{
		XFree(prop);
		return FALSE;
	}
	memcpy(copy, prop, size);
	XFree(prop);

	state->opacityPresent = TRUE;
	state->opacityType = type;
	state->opacityFormat = format;
	state->opacityNitems = nitems;
	state->opacityData = copy;
	return TRUE;
}

#ifdef WITH_XEXT
static BOOL xf_ime_get_shape(xfContext* xfc, Window handle, int kind, XRectangle** rects,
                             int* count)
{
	*rects = nullptr;
	*count = 0;
	if (!xf_ime_shape_supported(xfc) || (handle == 0))
		return FALSE;

	int ordering = 0;
	int n = 0;
	XRectangle* list = XShapeGetRectangles(xfc->display, handle, kind, &n, &ordering);
	if (n < 0)
		n = 0;
	if (!list)
		n = 0;
	*rects = list;
	*count = n;
	return TRUE;
}

static BOOL xf_ime_rects_equal(const XRectangle* a, int na, const XRectangle* b, int nb)
{
	if ((na != nb) || (na < 0))
		return FALSE;
	for (int i = 0; i < na; i++)
	{
		if ((a[i].x != b[i].x) || (a[i].y != b[i].y) || (a[i].width != b[i].width) ||
		    (a[i].height != b[i].height))
			return FALSE;
	}
	return TRUE;
}
#endif

static BOOL xf_ime_save_input(xfContext* xfc, Window handle, xfImeWindowState* state)
{
#ifdef WITH_XEXT
	if (!state)
		return FALSE;

	XRectangle* inputRects = nullptr;
	int inputCount = 0;
	XRectangle* boundingRects = nullptr;
	int boundingCount = 0;
	if (!xf_ime_get_shape(xfc, handle, ShapeInput, &inputRects, &inputCount))
		return FALSE;
	if (!xf_ime_get_shape(xfc, handle, ShapeBounding, &boundingRects, &boundingCount))
	{
		if (inputRects)
			XFree(inputRects);
		return FALSE;
	}

	const BOOL isDefault = xf_ime_rects_equal(inputRects, inputCount, boundingRects, boundingCount);
	if (boundingRects)
		XFree(boundingRects);

	if (isDefault)
	{
		if (inputRects)
			XFree(inputRects);
		state->inputDefault = TRUE;
		return TRUE;
	}

	XRectangle* copy = nullptr;
	if (inputCount > 0)
	{
		const size_t size = (size_t)inputCount * sizeof(XRectangle);
		copy = (XRectangle*)malloc(size);
		if (!copy)
		{
			if (inputRects)
				XFree(inputRects);
			return FALSE;
		}
		memcpy(copy, inputRects, size);
	}
	if (inputRects)
		XFree(inputRects);

	state->inputDefault = FALSE;
	state->inputRects = copy;
	state->inputCount = (size_t)inputCount;
	return TRUE;
#else
	(void)xfc;
	(void)handle;
	(void)state;
	return FALSE;
#endif
}

static BOOL xf_ime_save_state(xfContext* xfc, Window handle, xfImeWindowState* state)
{
	if (!xf_ime_save_opacity(xfc, handle, state))
		return FALSE;
	if (!xf_ime_save_input(xfc, handle, state))
		return FALSE;
	state->saved = TRUE;
	return TRUE;
}

static BOOL xf_ime_apply_opacity(xfContext* xfc, Window handle)
{
	const Atom atom = xf_ime_opacity_atom(xfc);
	if (atom == None)
		return FALSE;
	unsigned long zero = 0;
	XChangeProperty(xfc->display, handle, atom, XA_CARDINAL, 32, PropModeReplace,
	                (const unsigned char*)&zero, 1);
	return TRUE;
}

static BOOL xf_ime_apply_input(xfContext* xfc, Window handle)
{
#ifdef WITH_XEXT
	if (!xf_ime_shape_supported(xfc))
		return FALSE;
#ifdef WITH_XFIXES
	int eventBase = 0;
	int errorBase = 0;
	if (XFixesQueryExtension(xfc->display, &eventBase, &errorBase))
	{
		XserverRegion region = XFixesCreateRegion(xfc->display, nullptr, 0);
		if (region)
		{
			XFixesSetWindowShapeRegion(xfc->display, handle, ShapeInput, 0, 0, region);
			XFixesDestroyRegion(xfc->display, region);
			return TRUE;
		}
	}
#endif
	XRectangle dummy = { 0, 0, 0, 0 };
	XShapeCombineRectangles(xfc->display, handle, ShapeInput, 0, 0, &dummy, 0, ShapeSet, 0);
	return TRUE;
#else
	(void)xfc;
	(void)handle;
	return FALSE;
#endif
}

static BOOL xf_ime_apply_mask(xfContext* xfc, Window handle)
{
	if (!xf_ime_apply_opacity(xfc, handle))
		return FALSE;
	if (!xf_ime_apply_input(xfc, handle))
		return FALSE;
	return TRUE;
}

static void xf_ime_state_restore(xfContext* xfc, Window handle, const xfImeWindowState* state)
{
	if (!xfc || !xfc->display || (handle == 0) || !state || !state->saved)
		return;

	const Atom atom = xf_ime_opacity_atom(xfc);
	if (atom != None)
	{
		if (state->opacityPresent && state->opacityData && (state->opacityNitems > 0))
			XChangeProperty(xfc->display, handle, atom, state->opacityType, state->opacityFormat,
			                PropModeReplace, state->opacityData, (int)state->opacityNitems);
		else
			XDeleteProperty(xfc->display, handle, atom);
	}

#ifdef WITH_XEXT
	if (xf_ime_shape_supported(xfc))
	{
		if (state->inputDefault)
			XShapeCombineMask(xfc->display, handle, ShapeInput, 0, 0, None, ShapeSet);
		else
		{
			XRectangle dummy = { 0, 0, 0, 0 };
			XShapeCombineRectangles(xfc->display, handle, ShapeInput, 0, 0,
			                        (state->inputCount > 0) ? state->inputRects : &dummy,
			                        (int)state->inputCount, ShapeSet, 0);
		}
	}
#endif
}

static BOOL xf_ime_restore_window_locked(xfContext* xfc, xfAppWindow* appWindow)
{
	if (!appWindow)
		return FALSE;
	if (!appWindow->ime.masked && !appWindow->ime.saved)
		return TRUE;

	if (appWindow->handle && appWindow->ime.saved)
		xf_ime_state_restore(xfc, appWindow->handle, &appWindow->ime);

	xf_ime_state_clear(&appWindow->ime);
	appWindow->ime.masked = FALSE;
	return TRUE;
}

static BOOL xf_ime_opacity_is_masked(xfContext* xfc, Window handle)
{
	const Atom atom = xf_ime_opacity_atom(xfc);
	if (atom == None)
		return FALSE;

	Atom type = None;
	int format = 0;
	unsigned long nitems = 0;
	unsigned long bytes = 0;
	unsigned char* prop = nullptr;
	const int rc = XGetWindowProperty(xfc->display, handle, atom, 0, 1, False, AnyPropertyType,
	                                  &type, &format, &nitems, &bytes, &prop);
	if (rc != Success)
	{
		if (prop)
			XFree(prop);
		return FALSE;
	}

	BOOL zero = (type != None) && (format == 32) && (nitems == 1) && (bytes == 0) &&
	            (prop != nullptr);
	if (zero)
	{
		long value = 0;
		memcpy(&value, prop, sizeof(long));
		zero = (value == 0);
	}
	if (prop)
		XFree(prop);
	return zero;
}

static BOOL xf_ime_copy_state_for_refresh(const xfImeWindowState* oldState, BOOL keepOpacity,
                                          BOOL keepInput, xfImeWindowState* next)
{
	memset(next, 0, sizeof(*next));
	next->opacityType = None;
	next->saved = TRUE;

	if (keepOpacity && oldState->opacityPresent && oldState->opacityData &&
	    (oldState->opacityNitems > 0))
	{
		size_t elementSize = 1;
		if (oldState->opacityFormat == 32)
			elementSize = sizeof(long);
		else if (oldState->opacityFormat == 16)
			elementSize = sizeof(short);
		const size_t size = (size_t)oldState->opacityNitems * elementSize;
		BYTE* copy = (BYTE*)malloc(size);
		if (!copy)
			return FALSE;
		memcpy(copy, oldState->opacityData, size);
		next->opacityPresent = TRUE;
		next->opacityType = oldState->opacityType;
		next->opacityFormat = oldState->opacityFormat;
		next->opacityNitems = oldState->opacityNitems;
		next->opacityData = copy;
	}

	if (keepInput)
	{
		if (oldState->inputDefault)
			next->inputDefault = TRUE;
		else if ((oldState->inputCount > 0) && oldState->inputRects)
		{
			const size_t size = oldState->inputCount * sizeof(XRectangle);
			XRectangle* copy = (XRectangle*)malloc(size);
			if (!copy)
			{
				free(next->opacityData);
				memset(next, 0, sizeof(*next));
				next->opacityType = None;
				return FALSE;
			}
			memcpy(copy, oldState->inputRects, size);
			next->inputRects = copy;
			next->inputCount = oldState->inputCount;
		}
	}
	return TRUE;
}

static BOOL xf_ime_mask_window_locked(xfContext* xfc, xfAppWindow* appWindow)
{
	if (!appWindow || (appWindow->handle == 0))
		return FALSE;

	if (appWindow->ime.masked)
	{
		const BOOL opacityChanged = !xf_ime_opacity_is_masked(xfc, appWindow->handle);
		BOOL inputChanged = FALSE;
#ifdef WITH_XEXT
		if (xf_ime_shape_supported(xfc))
		{
			XRectangle* inputRects = nullptr;
			int inputCount = 0;
			if (xf_ime_get_shape(xfc, appWindow->handle, ShapeInput, &inputRects, &inputCount))
				inputChanged = (inputCount > 0);
			if (inputRects)
				XFree(inputRects);
		}
#endif
		if (!opacityChanged && !inputChanged)
			return TRUE;

		xfImeWindowState next = WINPR_C_ARRAY_INIT;
		if (!xf_ime_copy_state_for_refresh(&appWindow->ime, !opacityChanged, !inputChanged,
		                                   &next))
		{
			xf_ime_state_clear(&next);
			return FALSE;
		}
		if (opacityChanged && !xf_ime_save_opacity(xfc, appWindow->handle, &next))
		{
			xf_ime_state_clear(&next);
			return FALSE;
		}
		if (inputChanged && !xf_ime_save_input(xfc, appWindow->handle, &next))
		{
			xf_ime_state_clear(&next);
			return FALSE;
		}
		next.saved = TRUE;
		if (!xf_ime_apply_mask(xfc, appWindow->handle))
		{
			xf_ime_state_clear(&next);
			return FALSE;
		}

		xf_ime_state_clear(&appWindow->ime);
		appWindow->ime = next;
		appWindow->ime.masked = TRUE;
		return TRUE;
	}

	xfImeWindowState next = WINPR_C_ARRAY_INIT;
	if (!xf_ime_save_state(xfc, appWindow->handle, &next))
	{
		xf_ime_state_clear(&next);
		return FALSE;
	}
	if (!xf_ime_apply_mask(xfc, appWindow->handle))
	{
		xf_ime_state_restore(xfc, appWindow->handle, &next);
		xf_ime_state_clear(&next);
		return FALSE;
	}

	xf_ime_state_clear(&appWindow->ime);
	appWindow->ime = next;
	appWindow->ime.masked = TRUE;
	return TRUE;
}

typedef enum
{
	XF_IME_SCOPE_OTHER = 0,
	XF_IME_SCOPE_SESSION,
	XF_IME_SCOPE_UNCERTAIN
} xfImeScope;

static xfImeScope xf_ime_scope_locked(xfContext* xfc, Window window)
{
	if (!xfc || !xfc->display || (window == None))
		return XF_IME_SCOPE_UNCERTAIN;

	const Window root = DefaultRootWindow(xfc->display);
	Window current = window;
	for (unsigned int depth = 0; depth < 64; depth++)
	{
		if (current == root)
			return XF_IME_SCOPE_OTHER;
		if (current == None)
			return XF_IME_SCOPE_UNCERTAIN;

		if (xfc->window && (current == xfc->window->handle))
			return XF_IME_SCOPE_SESSION;

		if (xfc->railWindowContext)
		{
			XPointer data = nullptr;
			if (XFindContext(xfc->display, current, xfc->railWindowContext, &data) == 0)
				return XF_IME_SCOPE_SESSION;
		}

		Window rootReturn = None;
		Window parent = None;
		Window* children = nullptr;
		unsigned int numChildren = 0;
		if (!XQueryTree(xfc->display, current, &rootReturn, &parent, &children, &numChildren))
			return XF_IME_SCOPE_UNCERTAIN;
		if (children)
			XFree(children);
		if ((parent == None) || (parent == current))
			return XF_IME_SCOPE_UNCERTAIN;
		current = parent;
	}
	return XF_IME_SCOPE_UNCERTAIN;
}

static BOOL xf_ime_related_locked(xfContext* xfc, Window child, Window ancestor, BOOL* related)
{
	*related = FALSE;
	if (!xfc || !xfc->display || (child == None) || (ancestor == None))
		return FALSE;

	const Window root = DefaultRootWindow(xfc->display);
	Window current = child;
	for (unsigned int depth = 0; depth < 64; depth++)
	{
		if (current == ancestor)
		{
			*related = TRUE;
			return TRUE;
		}
		if (current == None)
			return FALSE;
		if (current == root)
			return TRUE;

		Window rootReturn = None;
		Window parent = None;
		Window* children = nullptr;
		unsigned int numChildren = 0;
		if (!XQueryTree(xfc->display, current, &rootReturn, &parent, &children, &numChildren))
			return FALSE;
		if (children)
			XFree(children);
		if ((parent == None) || (parent == current))
			return FALSE;
		current = parent;
	}
	return FALSE;
}

static BOOL xf_ime_net_active_locked(xfContext* xfc, Window* activeOut)
{
	*activeOut = None;
	const Atom atom = xf_ime_active_atom(xfc);
	if (atom == None)
		return FALSE;

	Atom type = None;
	int format = 0;
	unsigned long nitems = 0;
	unsigned long bytes = 0;
	unsigned char* prop = nullptr;
	if (XGetWindowProperty(xfc->display, DefaultRootWindow(xfc->display), atom, 0, 1, False,
	                       XA_WINDOW, &type, &format, &nitems, &bytes, &prop) != Success)
		return FALSE;
	if (!prop || (type != XA_WINDOW) || (format != 32) || (nitems != 1) || (bytes != 0))
	{
		if (prop)
			XFree(prop);
		return FALSE;
	}

	unsigned long value = 0;
	memcpy(&value, prop, sizeof(unsigned long));
	XFree(prop);
	const Window active = (Window)value;
	if (active == None)
		return FALSE;
	*activeOut = active;
	return TRUE;
}

static BOOL xf_ime_focus_left_locked(xfContext* xfc)
{
	if (!xfc || !xfc->display || !xfc->remote_app)
		return FALSE;

	Window focus = None;
	int revert = 0;
	XGetInputFocus(xfc->display, &focus, &revert);
	if ((focus == None) || (focus == PointerRoot))
		return FALSE;

	const Window root = DefaultRootWindow(xfc->display);
	if (focus == root)
		return FALSE;
	if (xf_ime_scope_locked(xfc, focus) != XF_IME_SCOPE_OTHER)
		return FALSE;

	Window active = None;
	if (xf_ime_net_active_locked(xfc, &active))
	{
		if (xf_ime_scope_locked(xfc, active) != XF_IME_SCOPE_OTHER)
			return FALSE;

		BOOL related = FALSE;
		if (!xf_ime_related_locked(xfc, focus, active, &related))
			return FALSE;
		if (!related)
		{
			if (!xf_ime_related_locked(xfc, active, focus, &related))
				return FALSE;
			if (!related)
				return FALSE;
		}
	}
	return TRUE;
}

static BOOL xf_ime_is_wecom_main(const xfAppWindow* window)
{
	if (!window || !window->windowStyleKnown)
		return FALSE;
	if (window->override_redirect || window->is_transient)
		return FALSE;
	if ((window->title == nullptr) || (strcmp(window->title, XF_IME_WECOM_TITLE) != 0))
		return FALSE;
	if ((window->ownerWindowId != 0) || ((window->dwStyle & WS_CHILD) != 0))
		return FALSE;
	if ((window->dwExStyle & (WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_DLGMODALFRAME)) != 0)
		return FALSE;
	return TRUE;
}

static BOOL xf_ime_is_titleless(const xfAppWindow* window)
{
	if ((window->title == nullptr) || (window->title[0] == '\0'))
		return TRUE;
	return strcmp(window->title, "RdpRailWindow") == 0;
}

static BOOL xf_ime_has_dropdown_type(xfContext* xfc, Window handle)
{
	if (!xfc || !xfc->display || (handle == 0))
		return FALSE;

	Atom propAtom = xfc->NET_WM_WINDOW_TYPE;
	if (propAtom == None)
		propAtom = XInternAtom(xfc->display, "_NET_WM_WINDOW_TYPE", True);
	Atom dropdown = xfc->NET_WM_WINDOW_TYPE_DROPDOWN_MENU;
	if (dropdown == None)
		dropdown = XInternAtom(xfc->display, "_NET_WM_WINDOW_TYPE_DROPDOWN_MENU", True);
	if ((propAtom == None) || (dropdown == None))
		return FALSE;

	Atom type = None;
	int format = 0;
	unsigned long nitems = 0;
	unsigned long bytes = 0;
	unsigned char* prop = nullptr;
	const int rc = XGetWindowProperty(xfc->display, handle, propAtom, 0, 16, False, XA_ATOM,
	                                  &type, &format, &nitems, &bytes, &prop);
	if ((rc != Success) || !prop || (type == None) || (format != 32) || (nitems == 0))
	{
		if (prop)
			XFree(prop);
		return FALSE;
	}

	BOOL found = FALSE;
	const long* values = (const long*)prop;
	for (unsigned long i = 0; i < nitems; i++)
	{
		if ((Atom)values[i] == dropdown)
		{
			found = TRUE;
			break;
		}
	}
	XFree(prop);
	return found;
}

static BOOL xf_ime_geometry_near(const xfAppWindow* window, const xfAppWindow* main)
{
	if (!window || !main)
		return FALSE;

	const INT64 cx = window->x;
	const INT64 cy = window->y;
	const INT64 cw = window->width;
	const INT64 ch = window->height;
	const INT64 mx = main->x;
	const INT64 my = main->y;
	const INT64 mw = main->width;
	const INT64 mh = main->height;
	if ((cw <= 0) || (ch <= 0) || (mw <= 0) || (mh <= 0))
		return FALSE;
	if ((cw >= mw) || (ch * 2 >= mh))
		return FALSE;

	/* The observed candidate overhangs the main window on the left; allow partial horizontal
	 * overlap while still requiring most of the candidate to sit over the main window. */
	const INT64 left = (cx > mx) ? cx : mx;
	const INT64 right = (cx + cw < mx + mw) ? (cx + cw) : (mx + mw);
	const INT64 overlapX = right - left;
	if ((overlapX <= 0) || (overlapX * 2 < cw))
		return FALSE;

	/* The input area is in the lower part of the main window. */
	const INT64 inputTop = my + (mh / 2);
	const INT64 inputBottom = my + mh;
	const INT64 top = (cy > inputTop) ? cy : inputTop;
	const INT64 bottom = (cy + ch < inputBottom) ? (cy + ch) : inputBottom;
	const INT64 overlapY = bottom - top;
	if ((overlapY <= 0) || (overlapY * 2 < ch))
		return FALSE;

	return TRUE;
}

static BOOL xf_ime_is_candidate(xfContext* xfc, const xfAppWindow* window,
                                const xfAppWindow* main)
{
	if (!xfc || !window || !main || (window == main))
		return FALSE;
	if (!window->windowStyleKnown || !window->is_mapped)
		return FALSE;
	if ((window->rail_state != WINDOW_SHOW) && (window->rail_state != WINDOW_SHOW_MAXIMIZED))
		return FALSE;
	if (!window->override_redirect || !window->is_transient)
		return FALSE;
	if ((window->dwStyle & WS_CHILD) != 0)
		return FALSE;
	if ((window->dwExStyle & (WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW)) == 0)
		return FALSE;
	if (window->ownerWindowId != 0)
		return FALSE;
	if (!xf_ime_is_titleless(window))
		return FALSE;
	if (window->handle == 0)
		return FALSE;

	Window transient = None;
	if (XGetTransientForHint(xfc->display, window->handle, &transient) != 0)
		return FALSE;
	if (!xf_ime_has_dropdown_type(xfc, window->handle))
		return FALSE;
	if (!xf_ime_geometry_near(window, main))
		return FALSE;
	return TRUE;
}

typedef struct
{
	const xfAppWindow* match;
	UINT32 count;
} xfImeMainSearch;

static BOOL xf_ime_find_main(const void* pvkey, void* value, void* pvarg)
{
	WINPR_UNUSED(pvkey);
	const xfAppWindow* window = (const xfAppWindow*)value;
	xfImeMainSearch* search = (xfImeMainSearch*)pvarg;
	if (!window || !search)
		return TRUE;
	if (!xf_ime_is_wecom_main(window))
		return TRUE;
	if (search->count == 0)
		search->match = window;
	search->count++;
	return search->count < 2;
}

static const xfAppWindow* xf_ime_unique_main_locked(xfContext* xfc)
{
	xfImeMainSearch search = WINPR_C_ARRAY_INIT;
	(void)HashTable_Foreach(xfc->railWindows, xf_ime_find_main, &search);
	if (search.count != 1)
		return nullptr;
	return search.match;
}

typedef struct
{
	xfContext* xfc;
	const xfAppWindow* main;
	BOOL left;
} xfImeEvaluateArg;

static BOOL xf_ime_evaluate_window(const void* pvkey, void* value, void* pvarg)
{
	WINPR_UNUSED(pvkey);
	xfAppWindow* window = (xfAppWindow*)value;
	xfImeEvaluateArg* arg = (xfImeEvaluateArg*)pvarg;
	if (!window || !arg)
		return TRUE;

	const BOOL candidate = arg->left && arg->main && (window != arg->main) &&
	                       xf_ime_is_candidate(arg->xfc, window, arg->main);
	if (candidate)
		(void)xf_ime_mask_window_locked(arg->xfc, window);
	else
		(void)xf_ime_restore_window_locked(arg->xfc, window);
	return TRUE;
}

static void xf_ime_watch_root_locked(xfContext* xfc)
{
	if (!xfc || !xfc->display || xfc->railplusImeRootEvents)
		return;

	XWindowAttributes attributes = WINPR_C_ARRAY_INIT;
	const Window root = DefaultRootWindow(xfc->display);
	if (XGetWindowAttributes(xfc->display, root, &attributes) == 0)
		return;
	if ((attributes.your_event_mask & PropertyChangeMask) == 0)
		XSelectInput(xfc->display, root, attributes.your_event_mask | PropertyChangeMask);
	xfc->railplusImeRootEvents = TRUE;
}

void xf_ime_reevaluate_locked(xfContext* xfc)
{
	if (!xfc || !xfc->railWindows || !xf_ime_enabled(xfc) || !xf_ime_shape_supported(xfc))
		return;

	xf_ime_watch_root_locked(xfc);
	const BOOL left = xf_ime_focus_left_locked(xfc);
	const xfAppWindow* main = left ? xf_ime_unique_main_locked(xfc) : nullptr;
	xfImeEvaluateArg arg = { .xfc = xfc, .main = main, .left = left };
	(void)HashTable_Foreach(xfc->railWindows, xf_ime_evaluate_window, &arg);
	XFlush(xfc->display);
}

void xf_ime_reevaluate(xfContext* xfc)
{
	if (!xfc || !xfc->railWindows || !xf_ime_enabled(xfc) || !xf_ime_shape_supported(xfc))
		return;
	xf_AppWindowsLock(xfc, TRUE);
	xf_ime_reevaluate_locked(xfc);
	xf_AppWindowsUnlock(xfc, TRUE);
}

void xf_ime_event_property(xfContext* xfc, const XPropertyEvent* event)
{
	if (!xfc || !xfc->display || !event || !xf_ime_enabled(xfc) ||
	    !xf_ime_shape_supported(xfc))
		return;

	BOOL relevant = FALSE;
	const Window root = DefaultRootWindow(xfc->display);
	if (event->window == root)
	{
		const Atom active = xf_ime_active_atom(xfc);
		relevant = (active != None) && (event->atom == active);
	}
	else
	{
		const Atom opacity = xf_ime_opacity_atom(xfc);
		relevant = (opacity != None) && (event->atom == opacity);
		if (!relevant && (xfc->NET_WM_WINDOW_TYPE != None))
			relevant = (event->atom == xfc->NET_WM_WINDOW_TYPE);
	}

	if (relevant)
		xf_ime_reevaluate(xfc);
}

void xf_ime_window_destroyed(xfContext* xfc, xfAppWindow* appWindow)
{
	if (!appWindow)
		return;

	if (appWindow->handle && appWindow->ime.saved)
		xf_ime_state_restore(xfc, appWindow->handle, &appWindow->ime);
	xf_ime_state_clear(&appWindow->ime);
	appWindow->ime.masked = FALSE;
}
