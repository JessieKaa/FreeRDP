/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * X11 RAIL
 *
 * Copyright 2011 Marc-Andre Moreau <marcandre.moreau@gmail.com>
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

#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <X11/Xresource.h>

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include <winpr/cast.h>
#include <winpr/assert.h>
#include <winpr/wlog.h>
#include <winpr/print.h>
#include <winpr/synch.h>
#include <winpr/sysinfo.h>

#include <freerdp/client/rail.h>

#include "xf_window.h"
#include "xf_rail.h"
#include "xf_ime.h"
#include "xf_rail_window_icons.h"
#include "xf_sni.h"
#include "xf_utils.h"

#include <freerdp/log.h>

#include <stdarg.h>
#include <stdio.h>

/* RAILPLUS_FOCUS: diagnostic stays observational, sync adds activation sync and reuses the
 * anonymous diagnostic logging helpers. */
static UINT32 xf_railplus_focus_mode(xfContext* xfc)
{
	if (!xfc)
		return 1;
	if (xfc->railplusFocusDiag == 0)
	{
		const char* env = getenv("RAILPLUS_FOCUS");
		if ((env != nullptr) && (strcmp(env, "diagnostic") == 0))
			xfc->railplusFocusDiag = 2;
		else if ((env != nullptr) && (strcmp(env, "sync") == 0))
			xfc->railplusFocusDiag = 3;
		else
			xfc->railplusFocusDiag = 1;
	}
	return xfc->railplusFocusDiag;
}

BOOL xf_railplus_focus_diag(xfContext* xfc)
{
	const UINT32 mode = xf_railplus_focus_mode(xfc);
	return (mode == 2) || (mode == 3);
}

BOOL xf_railplus_focus_sync(xfContext* xfc)
{
	return xf_railplus_focus_mode(xfc) == 3;
}

UINT32 xf_railplus_focus_app_id(xfContext* xfc, xfAppWindow* window)
{
	if (!window)
		return 0;
	if (window->focusDiagId == 0)
		window->focusDiagId = ++xfc->railplusFocusNext;
	return window->focusDiagId;
}

void xf_railplus_focus_log(xfContext* xfc, const char* fmt, ...)
{
	char message[256] = { 0 };
	va_list ap;
	va_start(ap, fmt);
	(void)vsnprintf(message, sizeof(message), fmt, ap);
	va_end(ap);
	WLog_Print(xfc->log, WLOG_INFO, "RAILPLUS_FOCUS %s", message);
}

WINPR_ATTR_NODISCARD
static const char* error_code2str(UINT32 code)
{
#define EVCASE(x) \
	case x:       \
		return #x
	switch (code)
	{
		EVCASE(RAIL_EXEC_S_OK);
		EVCASE(RAIL_EXEC_E_HOOK_NOT_LOADED);
		EVCASE(RAIL_EXEC_E_DECODE_FAILED);
		EVCASE(RAIL_EXEC_E_NOT_IN_ALLOWLIST);
		EVCASE(RAIL_EXEC_E_FILE_NOT_FOUND);
		EVCASE(RAIL_EXEC_E_FAIL);
		EVCASE(RAIL_EXEC_E_SESSION_LOCKED);
		default:
			return "RAIL_EXEC_E_UNKNOWN";
	}
#undef EVCASE
}

WINPR_ATTR_NODISCARD
static const char* movetype2str(UINT32 code)
{
#define EVCASE(x) \
	case x:       \
		return #x

	switch (code)
	{

		EVCASE(RAIL_WMSZ_LEFT);
		EVCASE(RAIL_WMSZ_RIGHT);
		EVCASE(RAIL_WMSZ_TOP);
		EVCASE(RAIL_WMSZ_TOPLEFT);
		EVCASE(RAIL_WMSZ_TOPRIGHT);
		EVCASE(RAIL_WMSZ_BOTTOM);
		EVCASE(RAIL_WMSZ_BOTTOMLEFT);
		EVCASE(RAIL_WMSZ_BOTTOMRIGHT);
		EVCASE(RAIL_WMSZ_MOVE);
		EVCASE(RAIL_WMSZ_KEYMOVE);
		EVCASE(RAIL_WMSZ_KEYSIZE);
		default:
			return "RAIL_WMSZ_INVALID";
	}
#undef EVCASE
}

struct xf_rail_icon
{
	long* data;
	int length;
};
typedef struct xf_rail_icon xfRailIcon;

struct xf_rail_icon_cache
{
	xfRailIcon* entries;
	UINT32 numCaches;
	UINT32 numCacheEntries;
	xfRailIcon scratch;
};

typedef struct
{
	xfContext* xfc;
	const RECTANGLE_16* rect;
} rail_paint_fn_arg_t;

BOOL xf_rail_enable_remoteapp_mode(xfContext* xfc)
{
	WINPR_ASSERT(xfc);

	/* The channel threads (e.g. RDPGFX) use the windows replaced here.
	 * Keep the lock order of BeginPaint/EndPaint: update lock first, X11 lock second */
	rdp_update_lock(xfc->common.context.update);
	xf_lock_x11(xfc);
	if (!xfc->remote_app)
	{
		rdpGdi* gdi = xfc->common.context.gdi;
		WINPR_ASSERT(gdi);

		const BOOL old = gdi->suppressOutput;
		gdi->suppressOutput = TRUE;
		xfc->remote_app = TRUE;
		xfc->drawable = xf_CreateDummyWindow(xfc);
		xf_DestroyDesktopWindow(xfc, xfc->window);
		xfc->window = nullptr;

		gdi->suppressOutput = old;
	}
	xf_unlock_x11(xfc);
	rdp_update_unlock(xfc->common.context.update);
	return TRUE;
}

BOOL xf_rail_disable_remoteapp_mode(xfContext* xfc)
{
	WINPR_ASSERT(xfc);

	/* Also called outside of BeginPaint/EndPaint (logon error info): the window, image, GCs
	 * and pixmaps replaced here are used by DesktopResize and EndPaint on the channel threads.
	 * Keep the lock order of BeginPaint/EndPaint: update lock first, X11 lock second */
	rdp_update_lock(xfc->common.context.update);
	xf_lock_x11(xfc);
	if (xfc->remote_app)
	{
		rdpGdi* gdi = xfc->common.context.gdi;
		WINPR_ASSERT(gdi);

		const BOOL old = gdi->suppressOutput;
		gdi->suppressOutput = TRUE;

		xfc->remote_app = FALSE;
		xf_DestroyDummyWindow(xfc, xfc->drawable);
		xf_destroy_window(xfc);
		xf_create_window(xfc);
		xf_create_image(xfc);

		gdi->suppressOutput = old;
	}
	xf_unlock_x11(xfc);
	rdp_update_unlock(xfc->common.context.update);
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL xf_rail_select_workarea_events(xfContext* xfc)
{
	WINPR_ASSERT(xfc);

	XWindowAttributes attributes = WINPR_C_ARRAY_INIT;
	const Window root = DefaultRootWindow(xfc->display);
	const int rc = LogDynAndXGetWindowAttributes(xfc->log, xfc->display, root, &attributes);
	if (rc != 1)
		return FALSE;

	LogDynAndXSelectInput(xfc->log, xfc->display, root,
	                      attributes.your_event_mask | PropertyChangeMask);
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL xf_rail_get_workarea(xfContext* xfc, xfWorkArea* workArea)
{
	WINPR_ASSERT(xfc);
	WINPR_ASSERT(workArea);

	/* xf_GetWorkArea overwrites xfc->workArea; restore it (RAIL keeps it full). */
	const xfWorkArea saved = xfc->workArea;
	const BOOL rc = xf_GetWorkArea(xfc);
	*workArea = xfc->workArea;
	xfc->workArea = saved;
	return rc;
}

/* Report the real work area so the server maximizes RemoteApp windows within the panel. */
WINPR_ATTR_NODISCARD
static UINT xf_rail_send_workarea(xfContext* xfc)
{
	WINPR_ASSERT(xfc);

	if (!xfc->remote_app || !xfc->rail)
		return CHANNEL_RC_OK;

	xfWorkArea current = WINPR_C_ARRAY_INIT;
	if (!xf_rail_get_workarea(xfc, &current))
		return CHANNEL_RC_OK;

	if ((current.x == xfc->railWorkArea.x) && (current.y == xfc->railWorkArea.y) &&
	    (current.width == xfc->railWorkArea.width) && (current.height == xfc->railWorkArea.height))
	{
		WLog_Print(xfc->log, WLOG_DEBUG,
		           "Suppressing work area %" PRId32 ",%" PRId32 " %" PRIu32 "x%" PRIu32
		           ": unchanged",
		           current.x, current.y, current.width, current.height);
		return CHANNEL_RC_OK;
	}

	const INT64 right = (INT64)current.x + current.width;
	const INT64 bottom = (INT64)current.y + current.height;
	const RAIL_SYSPARAM_ORDER sysparam = { .params = SPI_MASK_SET_WORK_AREA,
		                                   .workArea.left =
		                                       WINPR_CXX_COMPAT_CAST(UINT16, current.x),
		                                   .workArea.top = WINPR_CXX_COMPAT_CAST(UINT16, current.y),
		                                   .workArea.right = WINPR_CXX_COMPAT_CAST(UINT16, right),
		                                   .workArea.bottom =
		                                       WINPR_CXX_COMPAT_CAST(UINT16, bottom) };

	WLog_Print(xfc->log, WLOG_DEBUG,
	           "Sending work area %" PRId32 ",%" PRId32 " %" PRIu32 "x%" PRIu32, current.x,
	           current.y, current.width, current.height);
	const UINT rc = xfc->rail->ClientSystemParam(xfc->rail, &sysparam);
	if (rc == CHANNEL_RC_OK)
		xfc->railWorkArea = current;

	return rc;
}

BOOL xf_rail_schedule_workarea(xfContext* xfc)
{
	WINPR_ASSERT(xfc);

	xfWorkArea current = WINPR_C_ARRAY_INIT;
	if (!xf_rail_get_workarea(xfc, &current))
	{
		WLog_Print(xfc->log, WLOG_DEBUG, "Suppressing work area update: current value unavailable");
		return TRUE;
	}

	return xf_rail_send_workarea(xfc) == CHANNEL_RC_OK;
}

BOOL xf_rail_send_activate(xfContext* xfc, Window xwindow, BOOL enabled)
{
	RAIL_ACTIVATE_ORDER activate = WINPR_C_ARRAY_INIT;
	xfAppWindow* appWindow = xf_AppWindowFromX11Window(xfc, xwindow, TRUE);

	if (!appWindow)
	{
		WLog_Print(xfc->log, WLOG_DEBUG, "xf_rail_send_activate: window no longer exists");
		return FALSE;
	}

	/* Activation must not rewrite window styles/override-redirect hints. */
	WINPR_ASSERT(appWindow->windowId <= UINT32_MAX);
	activate.windowId = (UINT32)appWindow->windowId;
	const UINT32 id = xf_railplus_focus_app_id(xfc, appWindow);
	xf_rail_return_window(appWindow, FALSE, TRUE);

	if (xf_railplus_focus_diag(xfc))
		xf_railplus_focus_log(xfc, "Activate id=%" PRIu32 " enabled=%d", id, enabled ? 1 : 0);

	RailClientContext* rail = xfc->rail;
	if (!rail || !rail->ClientActivate)
		return FALSE;

	activate.enabled = enabled;
	const UINT rc = rail->ClientActivate(rail, &activate);
	return rc == CHANNEL_RC_OK;
}

BOOL xf_rail_send_client_system_command(xfContext* xfc, UINT64 windowId, UINT16 command)
{
	WINPR_ASSERT(xfc);
	WINPR_ASSERT(xfc->rail);
	WINPR_ASSERT(xfc->rail->ClientSystemCommand);
	if (windowId > UINT32_MAX)
		return FALSE;

	const RAIL_SYSCOMMAND_ORDER syscommand = { .windowId = (UINT32)windowId, .command = command };
	const UINT rc = xfc->rail->ClientSystemCommand(xfc->rail, &syscommand);
	return rc == CHANNEL_RC_OK;
}

WINPR_ATTR_NODISCARD
static INT16 clamp(INT32 value)
{
	if (value < INT16_MIN)
		return INT16_MIN;
	if (value > INT16_MAX)
		return INT16_MAX;
	return (INT16)value;
}

WINPR_ATTR_NODISCARD
static INT16 clampu(UINT32 value)
{
	if (value > INT16_MAX)
		return INT16_MAX;
	return (INT16)value;
}

BOOL xf_rail_window_can_resize(const xfAppWindow* appWindow)
{
	WINPR_ASSERT(appWindow);
	/* Missing style information is not an explicit fixed-size contract. */
	if (appWindow->resizeCapabilityKnown)
		return appWindow->canResize;
	return !appWindow->windowStyleKnown || ((appWindow->dwStyle & WS_SIZEBOX) != 0);
}

void xf_rail_update_window_style(xfAppWindow* appWindow, UINT32 style, UINT32 extendedStyle)
{
	WINPR_ASSERT(appWindow);
	/* The server can temporarily strip the frame and visibility bits while
	 * updating activation or show state. Retain the last established capability
	 * until a normal style update supplies it again, including genuine changes
	 * from a resizable framed window to a fixed one. */
	const UINT32 frame = WS_CAPTION | WS_SIZEBOX | WS_VISIBLE;
	if (!appWindow->resizeCapabilityKnown || (style & frame))
	{
		appWindow->canResize = (style & WS_SIZEBOX) != 0;
		appWindow->hasServerFrame = (style & WS_CAPTION) != 0;
		appWindow->resizeCapabilityKnown = TRUE;
	}
	appWindow->dwStyle = style;
	appWindow->dwExStyle = extendedStyle;
	appWindow->windowStyleKnown = TRUE;
}

/**
 * The position of the X window can become out of sync with the RDP window
 * if the X window is moved locally by the window manager.  In this event
 * send an update to the RDP server informing it of the new window position
 * and size.
 */
BOOL xf_rail_adjust_position(xfContext* xfc, xfAppWindow* appWindow)
{
	RAIL_WINDOW_MOVE_ORDER windowMove = WINPR_C_ARRAY_INIT;

	WINPR_ASSERT(xfc);
	WINPR_ASSERT(appWindow);

	if (!appWindow->is_mapped || appWindow->local_move.state != LMS_NOT_ACTIVE)
		return FALSE;

	/* Only the server places override-redirect windows. */
	if (appWindow->override_redirect)
		return TRUE;

	/* NOTE: this geometry report is required - if it is dropped the server no
	 * longer knows where the window manager placed the window and all mouse
	 * events are routed to the wrong coordinates (buttons stop responding).
	 * The window size feedback loop is handled in xf_rail_window_common(). */
	if (appWindow->x != appWindow->windowOffsetX || appWindow->y != appWindow->windowOffsetY ||
	    appWindow->width != (INT64)appWindow->windowWidth ||
	    appWindow->height != (INT64)appWindow->windowHeight)
	{
		WINPR_ASSERT(appWindow->windowId <= UINT32_MAX);
		windowMove.windowId = (UINT32)appWindow->windowId;
		/*
		 * Calculate new size/position for the rail window(new values for
		 * windowOffsetX/windowOffsetY/windowWidth/windowHeight) on the server
		 */
		const INT16 left = clampu(appWindow->resizeMarginLeft);
		const INT16 right = clampu(appWindow->resizeMarginRight);
		const INT16 top = clampu(appWindow->resizeMarginTop);
		const INT16 bottom = clampu(appWindow->resizeMarginBottom);
		windowMove.left = clamp(appWindow->x - left);
		windowMove.top = clamp(appWindow->y - top);
		windowMove.right = clamp(appWindow->x + appWindow->width + right);
		windowMove.bottom = clamp(appWindow->y + appWindow->height + bottom);
		const UINT rc = xfc->rail->ClientWindowMove(xfc->rail, &windowMove);
		return rc == CHANNEL_RC_OK;
	}
	return TRUE;
}

BOOL xf_rail_end_local_move(xfContext* xfc, xfAppWindow* appWindow)
{
	int x = 0;
	int y = 0;
	int child_x = 0;
	int child_y = 0;
	unsigned int mask = 0;
	Window root_window = 0;
	Window child_window = 0;

	WINPR_ASSERT(xfc);
	WINPR_ASSERT(appWindow);

	if ((appWindow->local_move.direction == NET_WM_MOVERESIZE_MOVE_KEYBOARD) ||
	    (appWindow->local_move.direction == NET_WM_MOVERESIZE_SIZE_KEYBOARD))
	{
		RAIL_WINDOW_MOVE_ORDER windowMove = WINPR_C_ARRAY_INIT;

		/*
		 * For keyboard moves send and explicit update to RDP server
		 */
		WINPR_ASSERT(appWindow->windowId <= UINT32_MAX);
		windowMove.windowId = (UINT32)appWindow->windowId;
		/*
		 * Calculate new size/position for the rail window(new values for
		 * windowOffsetX/windowOffsetY/windowWidth/windowHeight) on the server
		 *
		 */
		const INT16 left = clampu(appWindow->resizeMarginLeft);
		const INT16 right = clampu(appWindow->resizeMarginRight);
		const INT16 top = clampu(appWindow->resizeMarginTop);
		const INT16 bottom = clampu(appWindow->resizeMarginBottom);
		const INT16 w = clamp(appWindow->width + right);
		const INT16 h = clamp(appWindow->height + bottom);
		windowMove.left = clamp(appWindow->x - left);
		windowMove.top = clamp(appWindow->y - top);
		windowMove.right = clamp(appWindow->x + w); /* In the update to
		          RDP the position is one past the window */
		windowMove.bottom = clamp(appWindow->y + h);
		const UINT rc = xfc->rail->ClientWindowMove(xfc->rail, &windowMove);
		if (rc != CHANNEL_RC_OK)
			return FALSE;
	}

	/*
	 * Simulate button up at new position to end the local move (per RDP spec)
	 */
	XQueryPointer(xfc->display, appWindow->handle, &root_window, &child_window, &x, &y, &child_x,
	              &child_y, &mask);

	/* only send the mouse coordinates if not a keyboard move or size */
	if ((appWindow->local_move.direction != NET_WM_MOVERESIZE_MOVE_KEYBOARD) &&
	    (appWindow->local_move.direction != NET_WM_MOVERESIZE_SIZE_KEYBOARD))
	{
		if (!freerdp_client_send_button_event(&xfc->common, FALSE, PTR_FLAGS_BUTTON1, x, y))
			return FALSE;
	}

	/*
	 * Proactively update the RAIL window dimensions.  There is a race condition where
	 * we can start to receive GDI orders for the new window dimensions before we
	 * receive the RAIL ORDER for the new window size.  This avoids that race condition.
	 */
	appWindow->windowOffsetX = appWindow->x;
	appWindow->windowOffsetY = appWindow->y;
	appWindow->windowWidth = WINPR_ASSERTING_INT_CAST(uint32_t, appWindow->width);
	appWindow->windowHeight = WINPR_ASSERTING_INT_CAST(uint32_t, appWindow->height);
	appWindow->local_move.state = LMS_TERMINATING;
	return TRUE;
}

BOOL xf_rail_paint_surface(xfContext* xfc, UINT64 windowId, const RECTANGLE_16* rect,
                           BOOL haveX11Lock, BOOL haveWindowLock)
{
	BOOL rc = FALSE;
	BOOL redraw = FALSE;
	REGION16 windowInvalidRegion = WINPR_C_ARRAY_INIT;
	xfAppWindow* appWindow = xf_rail_get_window(xfc, windowId, haveWindowLock, haveX11Lock);

	WINPR_ASSERT(rect);

	if (!appWindow)
		return FALSE;

	const int x = MAX(appWindow->x, 0);
	const int y = MAX(appWindow->y, 0);
	const int w = MAX(appWindow->x + appWindow->width, 0);
	const int h = MAX(appWindow->y + appWindow->height, 0);

	const RECTANGLE_16 windowRect = { .left = WINPR_ASSERTING_INT_CAST(UINT16, MIN(UINT16_MAX, x)),
		                              .top = WINPR_ASSERTING_INT_CAST(UINT16, MIN(UINT16_MAX, y)),
		                              .right = WINPR_ASSERTING_INT_CAST(UINT16, MIN(UINT16_MAX, w)),
		                              .bottom =
		                                  WINPR_ASSERTING_INT_CAST(UINT16, MIN(UINT16_MAX, h)) };

	region16_init(&windowInvalidRegion);
	if (!region16_union_rect(&windowInvalidRegion, &windowInvalidRegion, &windowRect))
		goto fail;
	if (!region16_intersect_rect(&windowInvalidRegion, &windowInvalidRegion, rect))
		goto fail;

	if (!region16_is_empty(&windowInvalidRegion))
	{
		const RECTANGLE_16* extents = region16_extents(&windowInvalidRegion);

		const int l = MAX(0, extents->left - appWindow->x);
		const int t = MAX(0, extents->top - appWindow->y);
		const int r = MAX(0, extents->right - appWindow->x);
		const int b = MAX(0, extents->bottom - appWindow->y);

		const RECTANGLE_16 updateRect = {
			.left = WINPR_ASSERTING_INT_CAST(UINT16, MIN(UINT16_MAX, l)),
			.top = WINPR_ASSERTING_INT_CAST(UINT16, MIN(UINT16_MAX, t)),
			.right = WINPR_ASSERTING_INT_CAST(UINT16, MIN(UINT16_MAX, r)),
			.bottom = WINPR_ASSERTING_INT_CAST(UINT16, MIN(UINT16_MAX, b))
		};

		redraw = xf_UpdateWindowArea(xfc, appWindow, updateRect.left, updateRect.top,
		                             updateRect.right - updateRect.left,
		                             updateRect.bottom - updateRect.top);
		/* Classic GDI reports desktop damage, not per-window content. Only accept
		 * damage confined to this strip; ignore shared desktop/expose repaint. */
		if (xfc->railplusImeDismissed && xfc->railplusImeDismissed == appWindow->handle &&
		    appWindow->surfaceId >= UINT16_MAX && xfc->common.context.gdi &&
		    !xfc->common.context.gdi->gfx && rect->left >= windowRect.left &&
		    rect->top >= windowRect.top && rect->right <= windowRect.right &&
		    rect->bottom <= windowRect.bottom)
			xf_ime_server_event(xfc, appWindow, XF_IME_PAINT);
	}
	rc = TRUE;
fail:
{
	const UINT32 surfaceId = appWindow->surfaceId;
	region16_uninit(&windowInvalidRegion);
	xf_rail_return_window(appWindow, haveWindowLock, haveX11Lock);
	if (redraw)
		xf_AppWindowRepaintFromSurface(xfc, windowId, surfaceId, haveWindowLock, haveX11Lock);
}
	return rc;
}

WINPR_ATTR_NODISCARD
static BOOL rail_paint_fn(const void* pvkey, WINPR_ATTR_UNUSED void* value, void* pvarg)
{
	rail_paint_fn_arg_t* arg = pvarg;
	WINPR_ASSERT(pvkey);
	WINPR_ASSERT(arg);

	const UINT64 key = *(const UINT64*)pvkey;
	return xf_rail_paint_surface(arg->xfc, key, arg->rect, TRUE, TRUE);
}

BOOL xf_rail_paint(xfContext* xfc, const RECTANGLE_16* rect)
{
	rail_paint_fn_arg_t arg = { .xfc = xfc, .rect = rect };

	WINPR_ASSERT(xfc);
	WINPR_ASSERT(rect);

	BOOL rc = FALSE;
	xf_AppWindowsLock(xfc, TRUE);
	if (xfc->railWindows)
		rc = HashTable_Foreach(xfc->railWindows, rail_paint_fn, &arg);
	xf_AppWindowsUnlock(xfc, TRUE);
	return rc;
}

#define window_state_log_style(log, windowState) \
	window_state_log_style_int((log), (windowState), __FILE__, __func__, __LINE__)
static void window_state_log_style_int(wLog* log, const WINDOW_STATE_ORDER* windowState,
                                       const char* file, const char* fkt, size_t line)
{
	const DWORD log_level = WLOG_DEBUG;

	WINPR_ASSERT(log);
	WINPR_ASSERT(windowState);
	if (WLog_IsLevelActive(log, log_level))
	{
		char buffer1[128] = WINPR_C_ARRAY_INIT;
		char buffer2[128] = WINPR_C_ARRAY_INIT;

		window_styles_to_string(windowState->style, buffer1, sizeof(buffer1));
		window_styles_ex_to_string(windowState->extendedStyle, buffer2, sizeof(buffer2));
		WLog_PrintTextMessage(log, log_level, line, file, fkt, "windowStyle={%s, %s}", buffer1,
		                      buffer2);
	}
}

/* RemoteApp Core Protocol Extension */
WINPR_ATTR_NODISCARD
static BOOL xf_rail_window_common(rdpContext* context, const WINDOW_ORDER_INFO* orderInfo,
                                  const WINDOW_STATE_ORDER* windowState)
{
	BOOL rc = FALSE;
	BOOL redraw = FALSE;
	UINT32 surfaceId = 0;
	UINT64 windowId = 0;
	xfContext* xfc = (xfContext*)context;

	WINPR_ASSERT(xfc);
	WINPR_ASSERT(orderInfo);
	WINPR_ASSERT(windowState);

	UINT32 fieldFlags = orderInfo->fieldFlags;
	BOOL position_or_size_updated = FALSE;
	xfAppWindow* appWindow = xf_rail_get_window(xfc, orderInfo->windowId, FALSE, FALSE);

	if (fieldFlags & WINDOW_ORDER_STATE_NEW)
		RP_PERF_COUNT(xfc, RAIL_CREATE);
	else
		RP_PERF_COUNT(xfc, RAIL_UPDATE);

	if (fieldFlags & WINDOW_ORDER_STATE_NEW)
	{
		if (!appWindow)
			appWindow = xf_rail_add_window(xfc, orderInfo->windowId, windowState->windowOffsetX,
			                               windowState->windowOffsetY, windowState->windowWidth,
			                               windowState->windowHeight, 0xFFFFFFFF);

		if (!appWindow)
			goto fail;

		xf_rail_update_window_style(appWindow, windowState->style, windowState->extendedStyle);
		window_state_log_style(xfc->log, windowState);

		/* Ensure window always gets a window title */
		if (fieldFlags & WINDOW_ORDER_FIELD_TITLE)
		{
			char* title = rail_string_to_utf8_string(&windowState->titleInfo);
			if (!title)
			{
				WLog_Print(xfc->log, WLOG_ERROR, "failed to duplicate window title string");
				/* error handled below */
			}

			appWindow->title = title;
		}
		else
		{
			if (!(appWindow->title = _strdup("RdpRailWindow")))
				WLog_Print(xfc->log, WLOG_ERROR, "failed to duplicate default window title string");
		}

		if (!appWindow->title)
			goto fail;

		const BOOL hidden = ((fieldFlags & WINDOW_ORDER_FIELD_SHOW) != 0) &&
		                    (windowState->showState == WINDOW_HIDE);
		if (xf_AppWindowInit(xfc, appWindow, hidden))
			redraw = TRUE;
	}

	if (!appWindow)
		return FALSE;

	surfaceId = appWindow->surfaceId;
	windowId = appWindow->windowId;
	BOOL imeResized = FALSE;

	/* Keep track of any position/size update so that we can force a refresh of the window */
	if ((fieldFlags & WINDOW_ORDER_FIELD_WND_OFFSET) ||
	    (fieldFlags & WINDOW_ORDER_FIELD_WND_SIZE) ||
	    (fieldFlags & WINDOW_ORDER_FIELD_CLIENT_AREA_OFFSET) ||
	    (fieldFlags & WINDOW_ORDER_FIELD_CLIENT_AREA_SIZE) ||
	    (fieldFlags & WINDOW_ORDER_FIELD_WND_CLIENT_DELTA) ||
	    (fieldFlags & WINDOW_ORDER_FIELD_VIS_OFFSET) ||
	    (fieldFlags & WINDOW_ORDER_FIELD_VISIBILITY))
	{
		position_or_size_updated = TRUE;
	}

	/* Update Parameters */

	if (fieldFlags & WINDOW_ORDER_FIELD_WND_OFFSET)
	{
		appWindow->windowOffsetX = windowState->windowOffsetX;
		appWindow->windowOffsetY = windowState->windowOffsetY;
	}

	if (fieldFlags & WINDOW_ORDER_FIELD_WND_SIZE)
	{
		/* Coalesce bursts of server side window size updates.
		 *
		 * When a RemoteApp dialog opens, the server sends a sequence of window
		 * sizes (~45 frames, ~15ms apart) - a window open animation performed
		 * by rdpshell. The client applies every frame and reports the resulting
		 * geometry back, which makes the server shrink the window again by its
		 * frame size. That feedback loop runs away and collapses the dialog to
		 * a 1px wide strip: it "flashes and disappears".
		 *
		 * Keep only the first update of such a burst (which is close to the
		 * real size) and ignore the rest for a second. Positions are still
		 * reported, so mouse input keeps working. */
		const UINT64 now = winpr_GetTickCount64NS() / 1000000ULL;
		const BOOL burst =
		    (appWindow->lastWndSizeUpdate != 0) && ((now - appWindow->lastWndSizeUpdate) < 1000);
		const UINT32 newW = windowState->windowWidth;
		const UINT32 newH = windowState->windowHeight;
		const BOOL degenerate = (newW < 32) || (newH < 32);
		const BOOL hadSane = (appWindow->windowWidth >= 32) && (appWindow->windowHeight >= 32);

		/* A reused IME strip can legitimately change width several times a second. */
		imeResized = xfc->railplusImeDismissed && xfc->railplusImeDismissed == appWindow->handle &&
		             xfc->screen && newH == 45 && newW >= 90 &&
		             newW <= (UINT32)WidthOfScreen(xfc->screen) &&
		             newW != appWindow->windowWidth;
		if ((degenerate && hadSane) || (burst && !imeResized))
		{
			WLog_Print(xfc->log, WLOG_DEBUG,
			           "coalescing RAIL window size %" PRIu32 "x%" PRIu32
			           " (burst=%d degenerate=%d)",
			           newW, newH, burst, degenerate);
		}
		else
		{
			appWindow->windowWidth = newW;
			appWindow->windowHeight = newH;
			appWindow->lastWndSizeUpdate = now;
		}
	}

	if (fieldFlags & WINDOW_ORDER_FIELD_RESIZE_MARGIN_X)
	{
		appWindow->resizeMarginLeft = windowState->resizeMarginLeft;
		appWindow->resizeMarginRight = windowState->resizeMarginRight;
	}

	if (fieldFlags & WINDOW_ORDER_FIELD_RESIZE_MARGIN_Y)
	{
		appWindow->resizeMarginTop = windowState->resizeMarginTop;
		appWindow->resizeMarginBottom = windowState->resizeMarginBottom;
	}

	if (fieldFlags & WINDOW_ORDER_FIELD_OWNER)
	{
		appWindow->ownerWindowId = windowState->ownerWindowId;
	}

	if (fieldFlags & WINDOW_ORDER_FIELD_STYLE)
	{
		xf_rail_update_window_style(appWindow, windowState->style, windowState->extendedStyle);
		window_state_log_style(xfc->log, windowState);
	}

	if (fieldFlags & WINDOW_ORDER_FIELD_SHOW)
	{
		appWindow->showState = windowState->showState;
	}

	if (fieldFlags & WINDOW_ORDER_FIELD_TITLE)
	{
		char* title = rail_string_to_utf8_string(&windowState->titleInfo);
		if (!title)
		{
			WLog_Print(xfc->log, WLOG_ERROR, "failed to duplicate window title string");
			goto fail;
		}

		free(appWindow->title);
		appWindow->title = title;
	}

	if (fieldFlags & WINDOW_ORDER_FIELD_CLIENT_AREA_OFFSET)
	{
		appWindow->clientOffsetX = windowState->clientOffsetX;
		appWindow->clientOffsetY = windowState->clientOffsetY;
	}

	if (fieldFlags & WINDOW_ORDER_FIELD_CLIENT_AREA_SIZE)
	{
		appWindow->clientAreaWidth = windowState->clientAreaWidth;
		appWindow->clientAreaHeight = windowState->clientAreaHeight;
	}

	if (fieldFlags & WINDOW_ORDER_FIELD_WND_CLIENT_DELTA)
	{
		appWindow->windowClientDeltaX = windowState->windowClientDeltaX;
		appWindow->windowClientDeltaY = windowState->windowClientDeltaY;
	}

	if (fieldFlags & WINDOW_ORDER_FIELD_WND_RECTS)
	{
		if (appWindow->windowRects)
		{
			free(appWindow->windowRects);
			appWindow->windowRects = nullptr;
		}

		appWindow->numWindowRects = windowState->numWindowRects;

		if (appWindow->numWindowRects)
		{
			appWindow->windowRects =
			    (RECTANGLE_16*)calloc(appWindow->numWindowRects, sizeof(RECTANGLE_16));

			if (!appWindow->windowRects)
				goto fail;

			CopyMemory(appWindow->windowRects, windowState->windowRects,
			           appWindow->numWindowRects * sizeof(RECTANGLE_16));
		}
	}

	if (fieldFlags & WINDOW_ORDER_FIELD_VIS_OFFSET)
	{
		appWindow->visibleOffsetX = windowState->visibleOffsetX;
		appWindow->visibleOffsetY = windowState->visibleOffsetY;
	}

	if (fieldFlags & WINDOW_ORDER_FIELD_VISIBILITY)
	{
		if (appWindow->visibilityRects)
		{
			free(appWindow->visibilityRects);
			appWindow->visibilityRects = nullptr;
		}

		appWindow->numVisibilityRects = windowState->numVisibilityRects;

		if (appWindow->numVisibilityRects)
		{
			appWindow->visibilityRects =
			    (RECTANGLE_16*)calloc(appWindow->numVisibilityRects, sizeof(RECTANGLE_16));

			if (!appWindow->visibilityRects)
				goto fail;

			CopyMemory(appWindow->visibilityRects, windowState->visibilityRects,
			           appWindow->numVisibilityRects * sizeof(RECTANGLE_16));
		}
	}

	/* Update Window */
	/* A show order can restore a window whose size changed while it was minimized. */
	if (fieldFlags & (WINDOW_ORDER_STATE_NEW | WINDOW_ORDER_FIELD_STYLE |
	                  WINDOW_ORDER_FIELD_WND_SIZE | WINDOW_ORDER_FIELD_SHOW))
		xf_UpdateWindowSizeHints(xfc, appWindow);

	if (fieldFlags & WINDOW_ORDER_FIELD_STYLE)
	{
	}

	if (fieldFlags & WINDOW_ORDER_FIELD_SHOW)
	{
		if (xf_railplus_focus_diag(xfc))
			xf_railplus_focus_log(xfc, "Show id=%" PRIu32 " state=%" PRIu32,
			                      xf_railplus_focus_app_id(xfc, appWindow),
			                      (UINT32)appWindow->showState);
		if (xf_ShowWindow(xfc, appWindow, WINPR_ASSERTING_INT_CAST(UINT8, appWindow->showState)))
			redraw = TRUE;
	}

	if (fieldFlags & WINDOW_ORDER_FIELD_TITLE)
	{
		if (appWindow->title)
			xf_SetWindowText(xfc, appWindow, appWindow->title);
		xf_tray_update_restore(xfc, appWindow);
	}

	if (position_or_size_updated)
	{
		const INT32 visibilityRectsOffsetX =
		    (appWindow->visibleOffsetX -
		     (appWindow->clientOffsetX - appWindow->windowClientDeltaX));
		const INT32 visibilityRectsOffsetY =
		    (appWindow->visibleOffsetY -
		     (appWindow->clientOffsetY - appWindow->windowClientDeltaY));

		/*
		 * The rail server like to set the window to a small size when it is minimized even though
		 * it is hidden in some cases this can cause the window not to restore back to its original
		 * size. Therefore we don't update our local window when that rail window state is minimized
		 */
		if (appWindow->rail_state != WINDOW_SHOW_MINIMIZED)
		{
			const BOOL maximized = (appWindow->dwStyle & WS_MAXIMIZE) != 0;
			/* Leave maximized windows to the WM, which honors the work area. */
			if (maximized || (appWindow->x == (INT64)appWindow->windowOffsetX &&
			                  appWindow->y == (INT64)appWindow->windowOffsetY &&
			                  appWindow->width == (INT64)appWindow->windowWidth &&
			                  appWindow->height == (INT64)appWindow->windowHeight))
			{
				if (xf_UpdateWindowArea(xfc, appWindow, 0, 0,
				                        WINPR_ASSERTING_INT_CAST(int, appWindow->windowWidth),
				                        WINPR_ASSERTING_INT_CAST(int, appWindow->windowHeight)))
					redraw = TRUE;
			}
			else
			{
				if (xf_MoveWindow(xfc, appWindow, appWindow->windowOffsetX,
				                  appWindow->windowOffsetY,
				                  WINPR_ASSERTING_INT_CAST(int, appWindow->windowWidth),
				                  WINPR_ASSERTING_INT_CAST(int, appWindow->windowHeight)))
					redraw = TRUE;
			}

			/* Show a maximized window fully; its frame-inset visibility rects would clip it. */
			if (maximized)
				xf_ClearWindowVisibilityRects(xfc, appWindow);
			else
				xf_SetWindowVisibilityRects(xfc, appWindow, visibilityRectsOffsetX,
				                            visibilityRectsOffsetY, appWindow->visibilityRects,
				                            appWindow->numVisibilityRects);
		}

		if (appWindow->rail_state == WINDOW_SHOW_MAXIMIZED)
		{
			xf_SendClientEvent(xfc, appWindow->handle, xfc->NET_WM_STATE, 4, NET_WM_STATE_ADD,
			                   xfc->NET_WM_STATE_MAXIMIZED_VERT, xfc->NET_WM_STATE_MAXIMIZED_HORZ,
			                   0, 0);
		}
	}

	if (fieldFlags & (WINDOW_ORDER_STATE_NEW | WINDOW_ORDER_FIELD_STYLE))
		xf_SetWindowStyle(xfc, appWindow, appWindow->dwStyle, appWindow->dwExStyle);

	/* A hide/empty region takes precedence over a resize in the same order. */
	if (xfc->railplusImeDismissed && xfc->railplusImeDismissed == appWindow->handle)
	{
		if (xf_railplus_focus_diag(xfc) &&
		    (fieldFlags & (WINDOW_ORDER_FIELD_SHOW | WINDOW_ORDER_FIELD_VISIBILITY | WINDOW_ORDER_FIELD_WND_SIZE)))
			WLog_Print(xfc->log, WLOG_INFO, "RAILPLUS_IME id=%" PRIu32 " flags=%08" PRIx32
			           " show=%" PRIu32 " regions=%" PRIu32 " resized=%d",
			           xf_railplus_focus_app_id(xfc, appWindow), fieldFlags, appWindow->showState,
			           appWindow->numVisibilityRects, imeResized);
		if ((fieldFlags & WINDOW_ORDER_FIELD_SHOW) && appWindow->showState == WINDOW_HIDE)
			xf_ime_server_event(xfc, appWindow, XF_IME_HIDE);
		else if ((fieldFlags & WINDOW_ORDER_FIELD_VISIBILITY) && !appWindow->numVisibilityRects &&
		         appWindow->rail_state != WINDOW_SHOW_MINIMIZED && !(appWindow->dwStyle & WS_MAXIMIZE))
			xf_ime_server_event(xfc, appWindow, XF_IME_EMPTY);
		else if (imeResized)
			xf_ime_server_event(xfc, appWindow, XF_IME_RESIZE);
		else if (fieldFlags & WINDOW_ORDER_FIELD_SHOW)
			xf_ime_server_event(xfc, appWindow, XF_IME_SHOW);
		else if (fieldFlags & WINDOW_ORDER_FIELD_VISIBILITY)
			xf_ime_server_event(xfc, appWindow, XF_IME_VISIBLE);
	}

	/* We should only be using the visibility rects for shaping the window */
	/*if (fieldFlags & WINDOW_ORDER_FIELD_WND_RECTS)
	{
	    xf_SetWindowRects(xfc, appWindow, appWindow->windowRects, appWindow->numWindowRects);
	}*/
	rc = TRUE;
fail:
	xf_rail_return_window(appWindow, FALSE, FALSE);
	if (redraw)
		xf_AppWindowRepaintFromSurface(xfc, windowId, surfaceId, FALSE, FALSE);
	return rc;
}

WINPR_ATTR_NODISCARD
static BOOL xf_rail_window_delete(rdpContext* context, const WINDOW_ORDER_INFO* orderInfo)
{
	xfContext* xfc = (xfContext*)context;
	WINPR_ASSERT(xfc);
	RP_PERF_COUNT(xfc, RAIL_DELETE);
	return xf_rail_del_window(xfc, orderInfo->windowId);
}

static void RailIconCache_Free(xfRailIconCache* cache)
{
	if (!cache)
		return;

	for (UINT32 i = 0; i < cache->numCaches * cache->numCacheEntries; i++)
	{
		xfRailIcon* cur = &cache->entries[i];
		free(cur->data);
	}

	free(cache->scratch.data);
	free(cache->entries);
	free(cache);
}

WINPR_ATTR_MALLOC(RailIconCache_Free, 1)
static xfRailIconCache* RailIconCache_New(wLog* log, rdpSettings* settings)
{
	xfRailIconCache* cache = calloc(1, sizeof(xfRailIconCache));

	if (!cache)
		return nullptr;

	cache->numCaches = freerdp_settings_get_uint32(settings, FreeRDP_RemoteAppNumIconCaches);
	cache->numCacheEntries =
	    freerdp_settings_get_uint32(settings, FreeRDP_RemoteAppNumIconCacheEntries);
	cache->entries = calloc(1ull * cache->numCaches * cache->numCacheEntries, sizeof(xfRailIcon));

	if (!cache->entries)
	{
		WLog_Print(log, WLOG_ERROR,
		           "failed to allocate icon cache %" PRIu32 " x %" PRIu32 " entries",
		           cache->numCaches, cache->numCacheEntries);
		free(cache);
		return nullptr;
	}

	return cache;
}

WINPR_ATTR_NODISCARD
static xfRailIcon* RailIconCache_Lookup(xfRailIconCache* cache, UINT8 cacheId, UINT16 cacheEntry)
{
	WINPR_ASSERT(cache);
	/*
	 * MS-RDPERP 2.2.1.2.3 Icon Info (TS_ICON_INFO)
	 *
	 * CacheId (1 byte):
	 *     If the value is 0xFFFF, the icon SHOULD NOT be cached.
	 *
	 * Yes, the spec says "0xFFFF" in the 2018-03-16 revision,
	 * but the actual protocol field is 1-byte wide.
	 */
	if (cacheId == 0xFF)
		return &cache->scratch;

	if (cacheId >= cache->numCaches)
		return nullptr;

	if (cacheEntry >= cache->numCacheEntries)
		return nullptr;

	return &cache->entries[cache->numCacheEntries * cacheId + cacheEntry];
}

/*
 * _NET_WM_ICON format is defined as "array of CARDINAL" values which for
 * Xlib must be represented with an array of C's "long" values. Note that
 * "long" != "INT32" on 64-bit systems. Therefore we can't simply cast
 * the bitmap data as (unsigned char*), we have to copy all the pixels.
 *
 * The first two values are width and height followed by actual color data
 * in ARGB format (e.g., 0xFFFF0000L is opaque red), pixels are in normal,
 * left-to-right top-down order.
 */
WINPR_ATTR_NODISCARD
static BOOL convert_rail_icon(const ICON_INFO* iconInfo, xfRailIcon* railIcon)
{
	WINPR_ASSERT(iconInfo);
	WINPR_ASSERT(railIcon);

	const UINT64 area = (UINT64)iconInfo->width * iconInfo->height;
	if (!area || area > (XF_RAIL_WINDOW_ICON_MAX_BYTES / sizeof(UINT32)) - 2)
		return FALSE;

	BYTE* nextPixel = nullptr;
	long* pixels = nullptr;
	BYTE* argbPixels = calloc(1ull * iconInfo->width * iconInfo->height, 4);

	if (!argbPixels)
		goto error;

	if (!freerdp_image_copy_from_icon_data(
	        argbPixels, PIXEL_FORMAT_ARGB32, 0, 0, 0,
	        WINPR_ASSERTING_INT_CAST(UINT16, iconInfo->width),
	        WINPR_ASSERTING_INT_CAST(UINT16, iconInfo->height), iconInfo->bitsColor,
	        WINPR_ASSERTING_INT_CAST(UINT16, iconInfo->cbBitsColor), iconInfo->bitsMask,
	        WINPR_ASSERTING_INT_CAST(UINT16, iconInfo->cbBitsMask), iconInfo->colorTable,
	        WINPR_ASSERTING_INT_CAST(UINT16, iconInfo->cbColorTable), iconInfo->bpp))
		goto error;

	{
		const UINT32 nelements = 2 + iconInfo->width * iconInfo->height;
		pixels = realloc(railIcon->data, nelements * sizeof(long));

		if (!pixels)
			goto error;

		railIcon->data = pixels;

		railIcon->length = WINPR_ASSERTING_INT_CAST(int, nelements);
		pixels[0] = iconInfo->width;
		pixels[1] = iconInfo->height;
		nextPixel = argbPixels;

		for (UINT32 i = 2; i < nelements; i++)
		{
			pixels[i] = FreeRDPReadColor(nextPixel, PIXEL_FORMAT_BGRA32);
			nextPixel += 4;
		}
	}

	free(argbPixels);
	return TRUE;
error:
	free(argbPixels);
	return FALSE;
}

static BOOL xf_rail_set_window_icon(xfContext* xfc, xfAppWindow* railWindow,
                                   const xfRailIcon* icon)
{
	WINPR_ASSERT(xfc);
	WINPR_ASSERT(railWindow);
	WINPR_ASSERT(icon);

	RP_PERF_COUNT(xfc, ICON_UPDATE);

	if (!icon->data || (icon->length < 2))
	{
		WLog_Print(xfc->log, WLOG_WARN, "Skipping empty window icon");
		return TRUE;
	}

	int changed = 0;
	if (!xf_rail_window_icons_update(&railWindow->windowIcons, icon->data,
	                                 (size_t)icon->length, &changed))
	{
		WLog_Print(xfc->log, WLOG_WARN, "Skipping invalid or oversized window icon");
		return TRUE;
	}
	if (!changed)
	{
		RP_PERF_COUNT(xfc, ICON_DEDUP);
		return TRUE;
	}
	xf_tray_update_restore(xfc, railWindow);

	unsigned long* property = nullptr;
	size_t nelements = 0;
	if (!xf_rail_window_icons_serialize(railWindow->windowIcons, &property, &nelements))
	{
		WLog_Print(xfc->log, WLOG_WARN, "Unable to serialize window icons");
		return TRUE;
	}

	RP_PERF_COUNT(xfc, ICON_WRITE);
	RP_PERF_COUNT(xfc, PROPERTY);
	LogDynAndXChangeProperty(xfc->log, xfc->display, railWindow->handle, xfc->NET_WM_ICON,
	                         XA_CARDINAL, 32, PropModeReplace, (const unsigned char*)property,
	                         WINPR_ASSERTING_INT_CAST(int, nelements));
	free(property);
	RP_PERF_COUNT(xfc, FLUSH);
	LogDynAndXFlush(xfc->log, xfc->display);
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL xf_rail_window_icon(rdpContext* context, const WINDOW_ORDER_INFO* orderInfo,
                                const WINDOW_ICON_ORDER* windowIcon)
{
	BOOL rc = TRUE;
	xfContext* xfc = (xfContext*)context;
	xfAppWindow* railWindow = xf_rail_get_window(xfc, orderInfo->windowId, FALSE, FALSE);

	if (!railWindow)
		return TRUE;

	WINPR_ASSERT(windowIcon);
	WINPR_ASSERT(windowIcon->iconInfo);
	xfRailIcon* icon = RailIconCache_Lookup(
	    xfc->railIconCache, WINPR_ASSERTING_INT_CAST(UINT8, windowIcon->iconInfo->cacheId),
	    WINPR_ASSERTING_INT_CAST(UINT16, windowIcon->iconInfo->cacheEntry));

	if (!icon)
	{
		WLog_Print(xfc->log, WLOG_WARN, "failed to get icon from cache %02X:%04X",
		           windowIcon->iconInfo->cacheId, windowIcon->iconInfo->cacheEntry);
	}
	else if (!convert_rail_icon(windowIcon->iconInfo, icon))
	{
		WLog_Print(xfc->log, WLOG_WARN, "Skipping undecodable window icon");
		free(icon->data);
		icon->data = nullptr;
		icon->length = 0;
	}
	else
		rc = xf_rail_set_window_icon(xfc, railWindow, icon);
	xf_rail_return_window(railWindow, FALSE, FALSE);
	return rc;
}

WINPR_ATTR_NODISCARD
static BOOL xf_rail_window_cached_icon(rdpContext* context, const WINDOW_ORDER_INFO* orderInfo,
                                       const WINDOW_CACHED_ICON_ORDER* windowCachedIcon)
{
	BOOL rc = TRUE;
	xfContext* xfc = (xfContext*)context;
	WINPR_ASSERT(orderInfo);

	xfAppWindow* railWindow = xf_rail_get_window(xfc, orderInfo->windowId, FALSE, FALSE);

	if (!railWindow)
		return TRUE;

	WINPR_ASSERT(windowCachedIcon);

	xfRailIcon* icon = RailIconCache_Lookup(
	    xfc->railIconCache, WINPR_ASSERTING_INT_CAST(UINT8, windowCachedIcon->cachedIcon.cacheId),
	    WINPR_ASSERTING_INT_CAST(UINT16, windowCachedIcon->cachedIcon.cacheEntry));

	if (!icon)
	{
		WLog_Print(xfc->log, WLOG_WARN, "failed to get icon from cache %02X:%04X",
		           windowCachedIcon->cachedIcon.cacheId, windowCachedIcon->cachedIcon.cacheEntry);
	}
	else
		rc = xf_rail_set_window_icon(xfc, railWindow, icon);
	xf_rail_return_window(railWindow, FALSE, FALSE);
	return rc;
}

enum xf_tray_mode
{
	XF_TRAY_MODE_OFF = 0,
	XF_TRAY_MODE_DIAGNOSTIC,
	XF_TRAY_MODE_SESSION
};

#define XF_TRAY_MAX_ICONS 64u
#define XF_TRAY_MAX_ICON_DIM 256u
#define XF_TRAY_MAX_PAIR_ALIASES 128u
#define XF_TRAY_MAX_OWNER_ALIASES 128u

struct xf_tray_pair_alias
{
	UINT32 ownerWindowId;
	UINT32 notifyIconId;
	UINT32 alias;
	UINT64 lastUsed;
	BOOL used;
};

struct xf_tray_owner_alias
{
	UINT32 ownerWindowId;
	UINT32 alias;
	UINT64 lastUsed;
	BOOL used;
};

struct xf_tray_entry
{
	UINT32 notifyIconId;
	UINT32 ownerWindowId;
	UINT32 version;
	UINT32 pairAlias;
	UINT32 ownerAlias;
	UINT64 key;
	UINT64 createdAtMs;
	BOOL versionExplicit;
	BOOL visible;
	BOOL hasIcon;
	UINT32 width;
	UINT32 height;
	UINT32* argb;
};

struct xf_tray
{
	xfContext* xfc;
	CRITICAL_SECTION lock;
	enum xf_tray_mode mode;
	xfSni* sni;
	struct xf_tray_entry* entries;
	size_t count;
	size_t capacity;
	UINT64 nextKey;
	BOOL localRestore;
	UINT64 restoreKey;
	UINT64 restoreWindow;
	UINT32 nextPairAlias;
	UINT32 nextOwnerAlias;
	UINT64 aliasTick;
	struct xf_tray_pair_alias pairs[XF_TRAY_MAX_PAIR_ALIASES];
	struct xf_tray_owner_alias owners[XF_TRAY_MAX_OWNER_ALIASES];
	UINT64 created;
	UINT64 updated;
	UINT64 deleted;
	UINT64 decodeFailures;
	UINT64 dropped;
	UINT64 clicks;
	UINT64 clickSendFailures;
};

WINPR_ATTR_NODISCARD
static struct xf_tray_entry* xf_tray_find_locked(struct xf_tray* tray, UINT32 ownerWindowId,
                                                 UINT32 notifyIconId)
{
	for (size_t i = 0; i < tray->count; i++)
	{
		const struct xf_tray_entry* entry = &tray->entries[i];
		if ((entry->ownerWindowId == ownerWindowId) && (entry->notifyIconId == notifyIconId))
			return &tray->entries[i];
	}
	return NULL;
}

WINPR_ATTR_NODISCARD
static struct xf_tray_entry* xf_tray_find_key_locked(struct xf_tray* tray, UINT64 key)
{
	for (size_t i = 0; i < tray->count; i++)
	{
		if (tray->entries[i].key == key)
			return &tray->entries[i];
	}
	return NULL;
}

static BOOL xf_tray_pair_alias_active_locked(const struct xf_tray* tray, UINT32 ownerWindowId,
                                            UINT32 notifyIconId)
{
	for (size_t i = 0; i < tray->count; i++)
	{
		const struct xf_tray_entry* entry = &tray->entries[i];
		if ((entry->ownerWindowId == ownerWindowId) && (entry->notifyIconId == notifyIconId))
			return TRUE;
	}
	return FALSE;
}

static BOOL xf_tray_owner_alias_active_locked(const struct xf_tray* tray, UINT32 ownerWindowId)
{
	for (size_t i = 0; i < tray->count; i++)
	{
		if (tray->entries[i].ownerWindowId == ownerWindowId)
			return TRUE;
	}
	return FALSE;
}

WINPR_ATTR_NODISCARD
static UINT32 xf_tray_pair_alias_locked(struct xf_tray* tray, UINT32 ownerWindowId,
                                        UINT32 notifyIconId)
{
	const UINT64 tick = ++tray->aliasTick;
	size_t freeIndex = XF_TRAY_MAX_PAIR_ALIASES;
	size_t victim = 0;
	UINT64 oldest = UINT64_MAX;

	for (size_t i = 0; i < XF_TRAY_MAX_PAIR_ALIASES; i++)
	{
		struct xf_tray_pair_alias* alias = &tray->pairs[i];
		if (alias->used && (alias->ownerWindowId == ownerWindowId) &&
		    (alias->notifyIconId == notifyIconId))
		{
			alias->lastUsed = tick;
			return alias->alias;
		}
		if (!alias->used)
		{
			if (freeIndex == XF_TRAY_MAX_PAIR_ALIASES)
				freeIndex = i;
			continue;
		}
		if (!xf_tray_pair_alias_active_locked(tray, alias->ownerWindowId, alias->notifyIconId) &&
		    (alias->lastUsed < oldest))
		{
			oldest = alias->lastUsed;
			victim = i;
		}
	}

	const size_t index = (freeIndex < XF_TRAY_MAX_PAIR_ALIASES) ? freeIndex : victim;
	struct xf_tray_pair_alias* slot = &tray->pairs[index];
	UINT32 value = tray->nextPairAlias++;
	if (value == 0)
		value = tray->nextPairAlias++;
	slot->used = TRUE;
	slot->ownerWindowId = ownerWindowId;
	slot->notifyIconId = notifyIconId;
	slot->alias = value;
	slot->lastUsed = tick;
	return value;
}

WINPR_ATTR_NODISCARD
static UINT32 xf_tray_owner_alias_locked(struct xf_tray* tray, UINT32 ownerWindowId)
{
	const UINT64 tick = ++tray->aliasTick;
	size_t freeIndex = XF_TRAY_MAX_OWNER_ALIASES;
	size_t victim = 0;
	UINT64 oldest = UINT64_MAX;

	for (size_t i = 0; i < XF_TRAY_MAX_OWNER_ALIASES; i++)
	{
		struct xf_tray_owner_alias* alias = &tray->owners[i];
		if (alias->used && (alias->ownerWindowId == ownerWindowId))
		{
			alias->lastUsed = tick;
			return alias->alias;
		}
		if (!alias->used)
		{
			if (freeIndex == XF_TRAY_MAX_OWNER_ALIASES)
				freeIndex = i;
			continue;
		}
		if (!xf_tray_owner_alias_active_locked(tray, alias->ownerWindowId) &&
		    (alias->lastUsed < oldest))
		{
			oldest = alias->lastUsed;
			victim = i;
		}
	}

	const size_t index = (freeIndex < XF_TRAY_MAX_OWNER_ALIASES) ? freeIndex : victim;
	struct xf_tray_owner_alias* slot = &tray->owners[index];
	UINT32 value = tray->nextOwnerAlias++;
	if (value == 0)
		value = tray->nextOwnerAlias++;
	slot->used = TRUE;
	slot->ownerWindowId = ownerWindowId;
	slot->alias = value;
	slot->lastUsed = tick;
	return value;
}

static struct xf_tray_entry* xf_tray_add_locked(struct xf_tray* tray, UINT32 notifyIconId,
                                                UINT32 ownerWindowId)
{
	if (tray->count >= XF_TRAY_MAX_ICONS)
	{
		tray->dropped++;
		return NULL;
	}

	if (tray->count == tray->capacity)
	{
		size_t capacity = tray->capacity ? tray->capacity * 2 : 8;
		if (capacity > XF_TRAY_MAX_ICONS)
			capacity = XF_TRAY_MAX_ICONS;
		struct xf_tray_entry* entries = realloc(tray->entries, capacity * sizeof(*entries));
		if (!entries)
		{
			tray->dropped++;
			return NULL;
		}
		tray->entries = entries;
		tray->capacity = capacity;
	}

	struct xf_tray_entry* entry = &tray->entries[tray->count++];
	memset(entry, 0, sizeof(*entry));
	entry->notifyIconId = notifyIconId;
	entry->ownerWindowId = ownerWindowId;
	entry->pairAlias = xf_tray_pair_alias_locked(tray, ownerWindowId, notifyIconId);
	entry->ownerAlias = xf_tray_owner_alias_locked(tray, ownerWindowId);
	entry->key = tray->nextKey++;
	entry->visible = TRUE;
	return entry;
}

static void xf_tray_remove_at_locked(struct xf_tray* tray, size_t index)
{
	if (index >= tray->count)
		return;

	struct xf_tray_entry* entry = &tray->entries[index];
	if (tray->sni)
		xf_sni_remove(tray->sni, entry->key);
	free(entry->argb);
	if (index + 1 < tray->count)
	{
		memmove(&tray->entries[index], &tray->entries[index + 1],
		        (tray->count - index - 1) * sizeof(*tray->entries));
	}
	tray->count--;
	memset(&tray->entries[tray->count], 0, sizeof(*tray->entries));
}

static void xf_tray_remove_restore_locked(xfTray* tray)
{
	if (tray->restoreKey)
		xf_sni_remove(tray->sni, tray->restoreKey);
	tray->restoreKey = 0;
	tray->restoreWindow = 0;
}

static BOOL xf_restore_target(const xfAppWindow* window)
{
	return window && !window->override_redirect && !window->is_transient && window->title &&
	       (strcmp(window->title, "企业微信") == 0);
}

void xf_tray_update_restore(xfContext* xfc, const xfAppWindow* window)
{
	xfTray* tray = xfc->tray;
	if (!tray || !tray->localRestore || !tray->sni)
		return;
	EnterCriticalSection(&tray->lock);
	if (!xf_restore_target(window))
	{
		if (tray->restoreKey && tray->restoreWindow == window->windowId)
			xf_tray_remove_restore_locked(tray);
	}
	else if (!tray->restoreKey || tray->restoreWindow == window->windowId)
	{
		const UINT32* icon = xf_rail_window_icons_best(window->windowIcons, XF_TRAY_MAX_ICON_DIM);
		if (icon)
		{
			if (!tray->restoreKey)
			{
				tray->restoreKey = XF_SNI_LOCAL_BIT | tray->nextKey++;
				tray->restoreWindow = window->windowId;
				WLog_Print(xfc->log, WLOG_INFO, "tray: local restore item created");
			}
			xf_sni_update(tray->sni, tray->restoreKey, icon[0], icon[1], &icon[2], TRUE);
		}
	}
	LeaveCriticalSection(&tray->lock);
}

static void xf_tray_clear_locked(struct xf_tray* tray)
{
	if (!tray)
		return;

	xf_tray_remove_restore_locked(tray);
	if (tray->sni)
	{
		for (size_t i = 0; i < tray->count; i++)
			xf_sni_remove(tray->sni, tray->entries[i].key);
	}
	for (size_t i = 0; i < tray->count; i++)
		free(tray->entries[i].argb);
	tray->count = 0;
}

static void xf_tray_clear(xfContext* xfc)
{
	if (!xfc)
		return;

	struct xf_tray* tray = xfc->tray;
	if (!tray)
		return;

	EnterCriticalSection(&tray->lock);
	const size_t active = tray->count;
	const BOOL session = (tray->mode == XF_TRAY_MODE_SESSION);
	xf_tray_clear_locked(tray);
	LeaveCriticalSection(&tray->lock);
	if (active > 0)
	{
		WLog_Print(xfc->log, WLOG_INFO, "tray: cleared %u notify icons (mode=%s)",
		           (unsigned)active, session ? "session" : "diagnostic");
	}
}

WINPR_ATTR_NODISCARD
static UINT32* xf_tray_decode_icon(const ICON_INFO* iconInfo, UINT32* width, UINT32* height)
{
	if (!iconInfo || !width || !height)
		return NULL;

	const UINT32 w = iconInfo->width;
	const UINT32 h = iconInfo->height;
	if ((w == 0) || (h == 0) || (w > XF_TRAY_MAX_ICON_DIM) || (h > XF_TRAY_MAX_ICON_DIM))
		return NULL;
	if (!iconInfo->bitsColor || (iconInfo->bpp == 0))
		return NULL;
	if ((iconInfo->cbBitsColor > UINT16_MAX) || (iconInfo->cbBitsMask > UINT16_MAX) ||
	    (iconInfo->cbColorTable > UINT16_MAX))
		return NULL;

	const size_t npixels = (size_t)w * (size_t)h;
	BYTE* tmp = calloc(npixels, 4);
	if (!tmp)
		return NULL;

	const BOOL ok = freerdp_image_copy_from_icon_data(
	    tmp, PIXEL_FORMAT_ARGB32, 0, 0, 0, (UINT16)w, (UINT16)h, iconInfo->bitsColor,
	    (UINT16)iconInfo->cbBitsColor, iconInfo->bitsMask, (UINT16)iconInfo->cbBitsMask,
	    iconInfo->colorTable, (UINT16)iconInfo->cbColorTable, iconInfo->bpp);
	if (!ok)
	{
		free(tmp);
		return NULL;
	}

	UINT32* argb = malloc(npixels * sizeof(UINT32));
	if (!argb)
	{
		free(tmp);
		return NULL;
	}
	for (size_t i = 0; i < npixels; i++)
		argb[i] = FreeRDPReadColor(tmp + (i * 4), PIXEL_FORMAT_ARGB32);
	free(tmp);

	*width = w;
	*height = h;
	return argb;
}

static void xf_tray_cache_store(xfContext* xfc, const ICON_INFO* iconInfo, UINT32 width,
                                UINT32 height, const UINT32* argb)
{
	if (!xfc || !xfc->railIconCache || !iconInfo || !argb)
		return;
	if ((iconInfo->cacheId > 0xFEu) || (iconInfo->cacheEntry > UINT16_MAX))
		return;

	xfRailIcon* slot = RailIconCache_Lookup(
	    xfc->railIconCache, (UINT8)iconInfo->cacheId, (UINT16)iconInfo->cacheEntry);
	if (!slot)
		return;

	const size_t npixels = (size_t)width * (size_t)height;
	if (npixels > (size_t)(INT_MAX - 2))
		return;

	long* data = realloc(slot->data, (2 + npixels) * sizeof(long));
	if (!data)
		return;
	slot->data = data;
	slot->length = (int)(2 + npixels);
	data[0] = (long)width;
	data[1] = (long)height;
	for (size_t i = 0; i < npixels; i++)
		data[2 + i] = (long)argb[i];
}

WINPR_ATTR_NODISCARD
static UINT32* xf_tray_icon_from_cache(const xfRailIcon* icon, UINT32* width, UINT32* height)
{
	if (!icon || !icon->data || (icon->length < 2) || !width || !height)
		return NULL;
	if ((icon->data[0] <= 0) || (icon->data[1] <= 0))
		return NULL;
	if (((UINT64)icon->data[0] > XF_TRAY_MAX_ICON_DIM) ||
	    ((UINT64)icon->data[1] > XF_TRAY_MAX_ICON_DIM))
		return NULL;

	const UINT32 w = (UINT32)icon->data[0];
	const UINT32 h = (UINT32)icon->data[1];
	const size_t npixels = (size_t)w * (size_t)h;
	if ((size_t)icon->length < (2 + npixels))
		return NULL;

	UINT32* argb = malloc(npixels * sizeof(UINT32));
	if (!argb)
		return NULL;
	for (size_t i = 0; i < npixels; i++)
		argb[i] = (UINT32)icon->data[2 + i];

	*width = w;
	*height = h;
	return argb;
}

WINPR_ATTR_NODISCARD
static UINT32* xf_tray_lookup_cached(xfContext* xfc, const CACHED_ICON_INFO* cachedIcon,
                                     UINT32* width, UINT32* height)
{
	if (!xfc || !xfc->railIconCache || !cachedIcon || !width || !height)
		return NULL;
	if ((cachedIcon->cacheId > 0xFEu) || (cachedIcon->cacheEntry > UINT16_MAX))
		return NULL;

	xfRailIcon* slot = RailIconCache_Lookup(
	    xfc->railIconCache, (UINT8)cachedIcon->cacheId, (UINT16)cachedIcon->cacheEntry);
	return xf_tray_icon_from_cache(slot, width, height);
}

static void xf_tray_owner_diag(xfContext* xfc, UINT32 ownerWindowId, BOOL* known,
                               UINT32* focusAlias)
{
	if (!known || !focusAlias)
		return;
	*known = FALSE;
	*focusAlias = 0;
	if (!xfc || !xfc->railWindows)
		return;

	/* Called after the tray lock is dropped. Same lock order as RAIL window updates. */
	xfAppWindow* window = xf_rail_get_window(xfc, ownerWindowId, FALSE, FALSE);
	if (!window)
		return;
	*known = TRUE;
	*focusAlias = xf_railplus_focus_app_id(xfc, window);
	xf_rail_return_window(window, FALSE, FALSE);
}

WINPR_ATTR_NODISCARD
static BOOL xf_tray_handle_state(xfContext* xfc, const WINDOW_ORDER_INFO* orderInfo,
                                 const NOTIFY_ICON_STATE_ORDER* notifyIconState, BOOL create)
{
	if (!xfc || !orderInfo || !notifyIconState)
		return TRUE;
	struct xf_tray* tray = xfc->tray;
	if (!tray)
		return TRUE;

	EnterCriticalSection(&tray->lock);
	const UINT64 nowMs = winpr_GetTickCount64NS() / 1000000ULL;

	BOOL created = FALSE;
	struct xf_tray_entry* entry =
	    xf_tray_find_locked(tray, orderInfo->windowId, orderInfo->notifyIconId);
	if (!entry)
	{
		entry = xf_tray_add_locked(tray, orderInfo->notifyIconId, orderInfo->windowId);
		if (!entry)
		{
			const size_t active = tray->count;
			LeaveCriticalSection(&tray->lock);
			WLog_Print(xfc->log, WLOG_WARN,
			           "tray: notify icon limit reached, event ignored (active=%u)",
			           (unsigned)active);
			return TRUE;
		}
		entry->createdAtMs = nowMs;
		created = TRUE;
	}

	if (orderInfo->fieldFlags & WINDOW_ORDER_FIELD_NOTIFY_VERSION)
	{
		entry->version = notifyIconState->version;
		entry->versionExplicit = TRUE;
	}
	const UINT64 alias = entry->key;
	const UINT32 pairAlias = entry->pairAlias;
	const UINT32 ownerAlias = entry->ownerAlias;
	const UINT32 version = entry->version;
	const BOOL versionExplicit = entry->versionExplicit;
	BOOL stateChanged = FALSE;
	if (orderInfo->fieldFlags & WINDOW_ORDER_FIELD_NOTIFY_STATE)
	{
		/* NOTIFYICONDATA.dwState: NIS_HIDDEN (0x1) hides the icon */
		const BOOL visible = ((notifyIconState->state & 0x00000001u) == 0);
		if (visible != entry->visible)
		{
			entry->visible = visible;
			stateChanged = TRUE;
		}
	}

	UINT32* argb = NULL;
	UINT32 width = 0;
	UINT32 height = 0;
	BOOL haveIcon = FALSE;
	BOOL decodeFailed = FALSE;
	BOOL cacheHit = FALSE;
	const char* iconSource = "none";
	if (orderInfo->fieldFlags & WINDOW_ORDER_ICON)
	{
		iconSource = "raw";
		argb = xf_tray_decode_icon(&notifyIconState->icon, &width, &height);
		if (!argb)
		{
			decodeFailed = TRUE;
			tray->decodeFailures++;
		}
		else
		{
			haveIcon = TRUE;
			xf_tray_cache_store(xfc, &notifyIconState->icon, width, height, argb);
		}
	}
	else if (orderInfo->fieldFlags & WINDOW_ORDER_CACHED_ICON)
	{
		iconSource = "cached";
		argb = xf_tray_lookup_cached(xfc, &notifyIconState->cachedIcon, &width, &height);
		if (!argb)
		{
			decodeFailed = TRUE;
			tray->decodeFailures++;
		}
		else
		{
			haveIcon = TRUE;
			cacheHit = TRUE;
		}
	}

	BOOL iconChanged = FALSE;
	if (haveIcon && entry->argb && entry->width == width && entry->height == height &&
	    memcmp(entry->argb, argb, (size_t)width * height * sizeof(UINT32)) == 0)
		free(argb);
	else if (haveIcon)
	{
		free(entry->argb);
		entry->argb = argb;
		entry->width = width;
		entry->height = height;
		entry->hasIcon = TRUE;
		iconChanged = TRUE;
	}

	const BOOL sniUpdated = tray->sni && entry->hasIcon && entry->argb &&
	                        (created || iconChanged || stateChanged);
	if (sniUpdated)
	{
		xf_sni_update(tray->sni, entry->key, entry->width, entry->height, entry->argb,
		              entry->visible);
	}

	if (create || created)
		tray->created++;
	else
		tray->updated++;
	const BOOL visible = entry->visible;
	const BOOL hasIcon = entry->hasIcon;
	const UINT32 entryWidth = entry->width;
	const UINT32 entryHeight = entry->height;
	const size_t active = tray->count;

	LeaveCriticalSection(&tray->lock);

	if (decodeFailed)
	{
		if (orderInfo->fieldFlags & WINDOW_ORDER_ICON)
		{
			WLog_Print(xfc->log, WLOG_WARN,
			           "tray: notify icon decode failed (bpp=%u, %ux%u), keeping previous icon",
			           (unsigned)notifyIconState->icon.bpp,
			           (unsigned)notifyIconState->icon.width,
			           (unsigned)notifyIconState->icon.height);
		}
		else
		{
			WLog_Print(xfc->log, WLOG_WARN,
			           "tray: notify icon cached decode failed, keeping previous icon");
		}
	}

	if ((tray->mode == XF_TRAY_MODE_DIAGNOSTIC) || created)
	{
		BOOL ownerKnown = FALSE;
		UINT32 focusAlias = 0;
		xf_tray_owner_diag(xfc, orderInfo->windowId, &ownerKnown, &focusAlias);
		WLog_Print(xfc->log, WLOG_INFO,
		           "tray: %s item=%" PRIu64 " pair=%" PRIu32 " owner=%" PRIu32
		           " version=%" PRIu32 " versionSrc=%s fields=0x%08" PRIx32
		           " visible=%d icon=%s%s%ux%u iconsrc=%s cachehit=%d ownerKnown=%d focus=%" PRIu32
		           " active=%u",
		           (create || created) ? "create" : "update", alias, pairAlias, ownerAlias, version,
		           versionExplicit ? "explicit" : "default", orderInfo->fieldFlags, visible,
		           hasIcon ? "yes " : "no ", sniUpdated ? "sni " : "", entryWidth, entryHeight,
		           iconSource, cacheHit ? 1 : 0, ownerKnown ? 1 : 0, focusAlias, (unsigned)active);
	}
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL xf_tray_handle_delete(xfContext* xfc, const WINDOW_ORDER_INFO* orderInfo)
{
	if (!xfc || !orderInfo)
		return TRUE;
	struct xf_tray* tray = xfc->tray;
	if (!tray)
		return TRUE;

	EnterCriticalSection(&tray->lock);
	const UINT64 nowMs = winpr_GetTickCount64NS() / 1000000ULL;
	UINT64 removed = 0;
	UINT32 pairAlias = 0;
	UINT32 ownerAlias = 0;
	UINT64 lifetimeMs = 0;
	for (size_t i = 0; i < tray->count; i++)
	{
		const struct xf_tray_entry* entry = &tray->entries[i];
		if ((entry->ownerWindowId == orderInfo->windowId) &&
		    (entry->notifyIconId == orderInfo->notifyIconId))
		{
			removed = entry->key;
			pairAlias = entry->pairAlias;
			ownerAlias = entry->ownerAlias;
			if (nowMs >= entry->createdAtMs)
				lifetimeMs = nowMs - entry->createdAtMs;
			xf_tray_remove_at_locked(tray, i);
			tray->deleted++;
			break;
		}
	}
	if (!removed)
	{
		pairAlias = xf_tray_pair_alias_locked(tray, orderInfo->windowId, orderInfo->notifyIconId);
		ownerAlias = xf_tray_owner_alias_locked(tray, orderInfo->windowId);
	}
	const size_t active = tray->count;
	LeaveCriticalSection(&tray->lock);

	BOOL ownerKnown = FALSE;
	UINT32 focusAlias = 0;
	xf_tray_owner_diag(xfc, orderInfo->windowId, &ownerKnown, &focusAlias);

	if (removed)
	{
		WLog_Print(xfc->log, WLOG_INFO,
		           "tray: delete item=%" PRIu64 " pair=%" PRIu32 " owner=%" PRIu32
		           " lifetimeMs=%" PRIu64 " ownerKnown=%d focus=%" PRIu32 " active=%u",
		           removed, pairAlias, ownerAlias, lifetimeMs, ownerKnown ? 1 : 0, focusAlias,
		           (unsigned)active);
	}
	else
	{
		WLog_Print(xfc->log, WLOG_INFO,
		           "tray: notify icon delete for unknown entry ignored pair=%" PRIu32
		           " owner=%" PRIu32 " ownerKnown=%d focus=%" PRIu32 " active=%u",
		           pairAlias, ownerAlias, ownerKnown ? 1 : 0, focusAlias, (unsigned)active);
	}
	return TRUE;
}

void xf_tray_init(xfContext* xfc)
{
	if (!xfc || xfc->tray)
		return;

	enum xf_tray_mode mode = XF_TRAY_MODE_OFF;
	BOOL unknown = FALSE;
	const char* env = getenv("RAILPLUS_TRAY");
	if (env && (env[0] != '\0'))
	{
		if (strcmp(env, "session") == 0)
			mode = XF_TRAY_MODE_SESSION;
		else if (strcmp(env, "diagnostic") == 0)
			mode = XF_TRAY_MODE_DIAGNOSTIC;
		else if (strcmp(env, "off") != 0)
			unknown = TRUE;
	}
	if (unknown)
	{
		WLog_Print(xfc->log, WLOG_WARN, "tray: invalid RAILPLUS_TRAY value, tray disabled");
	}
	if (mode == XF_TRAY_MODE_OFF)
		return;

	struct xf_tray* tray = calloc(1, sizeof(*tray));
	if (!tray)
	{
		WLog_Print(xfc->log, WLOG_WARN, "tray: allocation failed, tray disabled");
		return;
	}

	tray->xfc = xfc;
	tray->mode = mode;
	const char* restore = getenv("RAILPLUS_RESTORE");
	tray->localRestore = restore && (strcmp(restore, "wecom") == 0);
	tray->nextKey = 1;
	tray->nextPairAlias = 1;
	tray->nextOwnerAlias = 1;
	InitializeCriticalSection(&tray->lock);

	if (mode == XF_TRAY_MODE_SESSION)
	{
		tray->sni = xf_sni_new();
		if (!tray->sni)
		{
			WLog_Print(xfc->log, WLOG_WARN,
			           "tray: sni proxy creation failed, running degraded without tray forwarding");
		}
	}

	xfc->tray = tray;
	WLog_Print(xfc->log, WLOG_INFO, "tray: mode=%s sni=%s",
	           mode == XF_TRAY_MODE_SESSION ? "session" : "diagnostic",
	           tray->sni ? "ready" : "unavailable");
}

void xf_tray_free(xfContext* xfc)
{
	if (!xfc)
		return;
	struct xf_tray* tray = xfc->tray;
	if (!tray)
		return;
	xfc->tray = NULL;

	EnterCriticalSection(&tray->lock);
	xf_tray_clear_locked(tray);
	if (tray->sni)
	{
		xf_sni_free(tray->sni);
		tray->sni = NULL;
	}
	free(tray->entries);
	tray->entries = NULL;
	LeaveCriticalSection(&tray->lock);
	DeleteCriticalSection(&tray->lock);
	free(tray);
}

HANDLE xf_tray_event(xfContext* xfc)
{
	if (!xfc)
		return NULL;
	struct xf_tray* tray = xfc->tray;
	if (!tray || (tray->mode != XF_TRAY_MODE_SESSION))
		return NULL;

	HANDLE event = NULL;
	EnterCriticalSection(&tray->lock);
	if (tray->sni)
		event = xf_sni_event(tray->sni);
	LeaveCriticalSection(&tray->lock);
	return event;
}

static void xf_tray_restore(xfContext* xfc, UINT64 key)
{
	/* Window ownership precedes the tray lock everywhere, including deletion. */
	xfTray* tray = xfc->tray;
	xf_AppWindowsLock(xfc, FALSE);
	EnterCriticalSection(&tray->lock);
	xfAppWindow* window = (key == tray->restoreKey) ?
	    xf_rail_get_window(xfc, tray->restoreWindow, TRUE, TRUE) : nullptr;
	LeaveCriticalSection(&tray->lock);
	if (xf_restore_target(window))
	{
		const BOOL hidden = window->rail_state == WINDOW_HIDE;
		if ((hidden || window->minimized || window->rail_state == WINDOW_SHOW_MINIMIZED) &&
		    xfc->rail && xfc->rail->ClientSystemCommand)
		{
			if (!xf_rail_send_client_system_command(xfc, window->windowId, SC_RESTORE))
				WLog_Print(xfc->log, WLOG_WARN, "tray: remote restore request failed");
		}
		/* Never resurrect a withdrawn window with stale pixels. Let RAIL show it. */
		if (!hidden && xfc->display && window->handle)
		{
			XMapRaised(xfc->display, window->handle);
			xf_SendClientEvent(xfc, window->handle,
			                   XInternAtom(xfc->display, "_NET_ACTIVE_WINDOW", False), 3, 2, 0, 0);
		}
	}
	xf_AppWindowsUnlock(xfc, FALSE);
}

void xf_tray_dispatch(xfContext* xfc)
{
	if (!xfc)
		return;
	struct xf_tray* tray = xfc->tray;
	if (!tray || (tray->mode != XF_TRAY_MODE_SESSION) || !tray->sni)
		return;

	for (UINT32 guard = 0; guard < 256; guard++)
	{
		UINT64 key = 0;
		BOOL popped = FALSE;
		BOOL found = FALSE;
		UINT32 ownerWindowId = 0;
		UINT32 notifyIconId = 0;

		EnterCriticalSection(&tray->lock);
		if (tray->sni)
			popped = xf_sni_pop(tray->sni, &key);
		if (popped)
		{
			tray->clicks++;
			struct xf_tray_entry* entry = xf_tray_find_key_locked(tray, key);
			if (entry && entry->visible && entry->hasIcon)
			{
				found = TRUE;
				ownerWindowId = entry->ownerWindowId;
				notifyIconId = entry->notifyIconId;
			}
		}
		LeaveCriticalSection(&tray->lock);

		if (!popped)
			break;
		if (key & XF_SNI_LOCAL_BIT)
		{
			xf_tray_restore(xfc, key);
			continue;
		}
		if (!found)
		{
			WLog_Print(xfc->log, WLOG_WARN, "tray: click for unknown icon ignored");
			continue;
		}

		RailClientContext* rail = xfc->rail;
		if (!rail || !rail->ClientNotifyEvent)
		{
			WLog_Print(xfc->log, WLOG_WARN, "tray: rail notify event unavailable, click dropped");
			continue;
		}

		const UINT32 messages[] = { WM_LBUTTONDOWN, WM_LBUTTONUP };
		BOOL allOk = TRUE;
		for (size_t i = 0; i < ARRAYSIZE(messages); i++)
		{
			const RAIL_NOTIFY_EVENT_ORDER notifyEvent = { ownerWindowId, notifyIconId,
			                                              messages[i] };
			const UINT error = rail->ClientNotifyEvent(rail, &notifyEvent);
			if (error != CHANNEL_RC_OK)
			{
				allOk = FALSE;
				EnterCriticalSection(&tray->lock);
				tray->clickSendFailures++;
				LeaveCriticalSection(&tray->lock);
				WLog_Print(xfc->log, WLOG_WARN,
				           "tray: notify event 0x%08" PRIx32
				           " send failed: error=%" PRIu32,
				           messages[i], error);
			}
		}
		if (allOk)
			WLog_Print(xfc->log, WLOG_INFO, "tray: click forwarded");
	}
}

WINPR_ATTR_NODISCARD
static BOOL
xf_rail_notify_icon_common(rdpContext* context, const WINDOW_ORDER_INFO* orderInfo,
                           const NOTIFY_ICON_STATE_ORDER* notifyIconState, BOOL create)
{
	if (!context)
		return TRUE;
	xfContext* xfc = (xfContext*)context;
	if (!xfc->tray)
		return TRUE;
	return xf_tray_handle_state(xfc, orderInfo, notifyIconState, create);
}

WINPR_ATTR_NODISCARD
static BOOL xf_rail_notify_icon_create(rdpContext* context, const WINDOW_ORDER_INFO* orderInfo,
                                       const NOTIFY_ICON_STATE_ORDER* notifyIconState)
{
	return xf_rail_notify_icon_common(context, orderInfo, notifyIconState, TRUE);
}

WINPR_ATTR_NODISCARD
static BOOL xf_rail_notify_icon_update(rdpContext* context, const WINDOW_ORDER_INFO* orderInfo,
                                       const NOTIFY_ICON_STATE_ORDER* notifyIconState)
{
	return xf_rail_notify_icon_common(context, orderInfo, notifyIconState, FALSE);
}

WINPR_ATTR_NODISCARD
static BOOL xf_rail_notify_icon_delete(rdpContext* context, const WINDOW_ORDER_INFO* orderInfo)
{
	if (!context)
		return TRUE;
	xfContext* xfc = (xfContext*)context;
	if (!xfc->tray)
		return TRUE;
	return xf_tray_handle_delete(xfc, orderInfo);
}

WINPR_ATTR_NODISCARD
static BOOL
xf_rail_monitored_desktop(WINPR_ATTR_UNUSED rdpContext* context,
                          WINPR_ATTR_UNUSED const WINDOW_ORDER_INFO* orderInfo,
                          WINPR_ATTR_UNUSED const MONITORED_DESKTOP_ORDER* monitoredDesktop)
{
	const UINT32 mask = WINDOW_ORDER_TYPE_DESKTOP | WINDOW_ORDER_FIELD_DESKTOP_HOOKED |
	                    WINDOW_ORDER_FIELD_DESKTOP_ARC_BEGAN |
	                    WINDOW_ORDER_FIELD_DESKTOP_ARC_COMPLETED |
	                    WINDOW_ORDER_FIELD_DESKTOP_ACTIVE_WND | WINDOW_ORDER_FIELD_DESKTOP_ZORDER;
	xfContext* xfc = (xfContext*)context;

	if (!context || !orderInfo || !monitoredDesktop)
		return FALSE;

	if ((orderInfo->fieldFlags & WINDOW_ORDER_TYPE_DESKTOP) == 0)
	{
		WLog_Print(xfc->log, WLOG_WARN, "WINDOW_ORDER_TYPE_DESKTOP flag missing!");
		return FALSE;
	}

	if ((orderInfo->fieldFlags & WINDOW_ORDER_FIELD_DESKTOP_ARC_BEGAN) &&
	    (orderInfo->fieldFlags & WINDOW_ORDER_FIELD_DESKTOP_HOOKED))
	{
		// discard all windows/notify icons
		xf_tray_clear(xfc);
		WLog_Print(xfc->log, WLOG_WARN,
		           "TODO: implement WINDOW_ORDER_FIELD_DESKTOP_ARC_BEGAN && "
		           "WINDOW_ORDER_FIELD_DESKTOP_HOOKED");
	}
	else if (orderInfo->fieldFlags & WINDOW_ORDER_FIELD_DESKTOP_HOOKED)
	{
		WLog_Print(xfc->log, WLOG_WARN, "TODO: implement WINDOW_ORDER_FIELD_DESKTOP_HOOKED");
	}
	if (orderInfo->fieldFlags & WINDOW_ORDER_FIELD_DESKTOP_ARC_COMPLETED)
	{
		WLog_Print(xfc->log, WLOG_DEBUG,
		           "WINDOW_ORDER_FIELD_DESKTOP_ARC_COMPLETED -> switch to RAILS mode");
		if (!xf_rail_enable_remoteapp_mode(xfc))
			return FALSE;

		if (!xf_rail_select_workarea_events(xfc))
			return FALSE;

		const char* app =
		    freerdp_settings_get_string(context->settings, FreeRDP_RemoteApplicationProgram);
		if ((app != nullptr) && (strnlen(app, 1) > 0))
		{
			if (client_rail_server_start_cmd(xfc->rail) != CHANNEL_RC_OK)
				return FALSE;
		}
		if (xf_rail_send_workarea(xfc) != CHANNEL_RC_OK)
			return FALSE;
	}
	if (orderInfo->fieldFlags & WINDOW_ORDER_FIELD_DESKTOP_ACTIVE_WND)
	{
		WLog_Print(xfc->log, WLOG_WARN, "TODO: implement WINDOW_ORDER_FIELD_DESKTOP_ACTIVE_WND");
	}
	if (orderInfo->fieldFlags & WINDOW_ORDER_FIELD_DESKTOP_ZORDER)
	{
		if (xf_railplus_focus_diag(xfc))
		{
			xf_railplus_focus_log(xfc, "ZOrder count=%" PRIu32, monitoredDesktop->numWindowIds);
			if (xfc->railplusImeDismissed && monitoredDesktop->windowIds)
			{
				xfAppWindow* ime = xf_AppWindowFromX11Window(xfc, xfc->railplusImeDismissed, FALSE);
				if (ime)
				{
					int rank = -1;
					for (UINT32 i = 0; i < monitoredDesktop->numWindowIds; i++)
						if (monitoredDesktop->windowIds[i] == ime->windowId)
						{
							rank = (int)i;
							break;
						}
					WLog_Print(xfc->log, WLOG_INFO, "RAILPLUS_IME id=%" PRIu32 " zrank=%d",
					           xf_railplus_focus_app_id(xfc, ime), rank);
					xf_rail_return_window(ime, FALSE, FALSE);
				}
			}
		}
		WLog_Print(xfc->log, WLOG_WARN, "TODO: implement WINDOW_ORDER_FIELD_DESKTOP_ZORDER");
	}
	if (orderInfo->fieldFlags & ~mask)
	{
		WLog_Print(xfc->log, WLOG_WARN, "unknown flags 0x%08" PRIx32 "!", orderInfo->fieldFlags);
	}
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL xf_rail_non_monitored_desktop(rdpContext* context,
                                          WINPR_ATTR_UNUSED const WINDOW_ORDER_INFO* orderInfo)
{
	xfContext* xfc = (xfContext*)context;
	const UINT32 mask = WINDOW_ORDER_TYPE_DESKTOP | WINDOW_ORDER_FIELD_DESKTOP_NONE;

	if (!context || !orderInfo)
		return FALSE;

	if ((orderInfo->fieldFlags & WINDOW_ORDER_TYPE_DESKTOP) == 0)
	{
		WLog_Print(xfc->log, WLOG_WARN, "TODO: implement WINDOW_ORDER_TYPE_DESKTOP");
		return FALSE;
	}
	if (orderInfo->fieldFlags & WINDOW_ORDER_FIELD_DESKTOP_NONE)
	{
		WLog_Print(xfc->log, WLOG_WARN, "TODO: implement WINDOW_ORDER_FIELD_DESKTOP_NONE");
	}
	if (orderInfo->fieldFlags & ~mask)
	{
		WLog_Print(xfc->log, WLOG_WARN, "unknown flags 0x%08" PRIx32 "!", orderInfo->fieldFlags);
	}

	return xf_rail_disable_remoteapp_mode(xfc);
}

static void xf_rail_register_update_callbacks(rdpUpdate* update)
{
	WINPR_ASSERT(update);

	rdpWindowUpdate* window = update->window;
	WINPR_ASSERT(window);

	window->WindowCreate = xf_rail_window_common;
	window->WindowUpdate = xf_rail_window_common;
	window->WindowDelete = xf_rail_window_delete;
	window->WindowIcon = xf_rail_window_icon;
	window->WindowCachedIcon = xf_rail_window_cached_icon;
	window->NotifyIconCreate = xf_rail_notify_icon_create;
	window->NotifyIconUpdate = xf_rail_notify_icon_update;
	window->NotifyIconDelete = xf_rail_notify_icon_delete;
	window->MonitoredDesktop = xf_rail_monitored_desktop;
	window->NonMonitoredDesktop = xf_rail_non_monitored_desktop;
}

/* RemoteApp Virtual Channel Extension */

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
WINPR_ATTR_NODISCARD
static UINT xf_rail_server_execute_result(RailClientContext* context,
                                          const RAIL_EXEC_RESULT_ORDER* execResult)
{
	WINPR_ASSERT(context);
	WINPR_ASSERT(execResult);

	xfContext* xfc = (xfContext*)context->custom;
	WINPR_ASSERT(xfc);

	if (execResult->execResult != RAIL_EXEC_S_OK)
	{
		WLog_Print(
		    xfc->log, WLOG_ERROR, "RAIL exec error: execResult=%s [0x%08" PRIx32 "] NtError=0x%X\n",
		    error_code2str(execResult->execResult), execResult->execResult, execResult->rawResult);
		if (!freerdp_settings_get_bool(xfc->common.context.settings,
		                               FreeRDP_RemoteApplicationExecFromPipe))
			freerdp_abort_connect_context(&xfc->common.context);
	}

	return CHANNEL_RC_OK;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
WINPR_ATTR_NODISCARD
static UINT xf_rail_server_system_param(WINPR_ATTR_UNUSED RailClientContext* context,
                                        WINPR_ATTR_UNUSED const RAIL_SYSPARAM_ORDER* sysparam)
{
	WINPR_ASSERT(context);

	xfContext* xfc = (xfContext*)context->custom;
	WINPR_ASSERT(xfc);

	// TODO: Actually apply param
	WLog_Print(xfc->log, WLOG_ERROR, "TODO: implement");
	return CHANNEL_RC_OK;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
WINPR_ATTR_NODISCARD
static UINT xf_rail_server_local_move_size(RailClientContext* context,
                                           const RAIL_LOCALMOVESIZE_ORDER* localMoveSize)
{
	int x = 0;
	int y = 0;
	int direction = 0;
	Window child_window = 0;
	WINPR_ASSERT(context);
	WINPR_ASSERT(localMoveSize);

	xfContext* xfc = (xfContext*)context->custom;
	xfAppWindow* appWindow = xf_rail_get_window(xfc, localMoveSize->windowId, FALSE, FALSE);

	if (!appWindow)
		return ERROR_INTERNAL_ERROR;

	WLog_Print(xfc->log, WLOG_TRACE, "%s [0x%08" PRIx32 "]",
	           movetype2str(localMoveSize->moveSizeType), localMoveSize->moveSizeType);
	switch (localMoveSize->moveSizeType)
	{
		case RAIL_WMSZ_LEFT:
			direction = NET_WM_MOVERESIZE_SIZE_LEFT;
			x = localMoveSize->posX;
			y = localMoveSize->posY;
			break;

		case RAIL_WMSZ_RIGHT:
			direction = NET_WM_MOVERESIZE_SIZE_RIGHT;
			x = localMoveSize->posX;
			y = localMoveSize->posY;
			break;

		case RAIL_WMSZ_TOP:
			direction = NET_WM_MOVERESIZE_SIZE_TOP;
			x = localMoveSize->posX;
			y = localMoveSize->posY;
			break;

		case RAIL_WMSZ_TOPLEFT:
			direction = NET_WM_MOVERESIZE_SIZE_TOPLEFT;
			x = localMoveSize->posX;
			y = localMoveSize->posY;
			break;

		case RAIL_WMSZ_TOPRIGHT:
			direction = NET_WM_MOVERESIZE_SIZE_TOPRIGHT;
			x = localMoveSize->posX;
			y = localMoveSize->posY;
			break;

		case RAIL_WMSZ_BOTTOM:
			direction = NET_WM_MOVERESIZE_SIZE_BOTTOM;
			x = localMoveSize->posX;
			y = localMoveSize->posY;
			break;

		case RAIL_WMSZ_BOTTOMLEFT:
			direction = NET_WM_MOVERESIZE_SIZE_BOTTOMLEFT;
			x = localMoveSize->posX;
			y = localMoveSize->posY;
			break;

		case RAIL_WMSZ_BOTTOMRIGHT:
			direction = NET_WM_MOVERESIZE_SIZE_BOTTOMRIGHT;
			x = localMoveSize->posX;
			y = localMoveSize->posY;
			break;

		case RAIL_WMSZ_MOVE:
			direction = NET_WM_MOVERESIZE_MOVE;
			XTranslateCoordinates(xfc->display, appWindow->handle, RootWindowOfScreen(xfc->screen),
			                      localMoveSize->posX, localMoveSize->posY, &x, &y, &child_window);
			break;

		case RAIL_WMSZ_KEYMOVE:
			direction = NET_WM_MOVERESIZE_MOVE_KEYBOARD;
			x = localMoveSize->posX;
			y = localMoveSize->posY;
			/* FIXME: local keyboard moves not working */
			break;

		case RAIL_WMSZ_KEYSIZE:
			direction = NET_WM_MOVERESIZE_SIZE_KEYBOARD;
			x = localMoveSize->posX;
			y = localMoveSize->posY;
			/* FIXME: local keyboard moves not working */
			break;
		default:
			break;
	}

	if (localMoveSize->isMoveSizeStart)
		xf_StartLocalMoveSize(xfc, appWindow, direction, x, y);
	else
		xf_EndLocalMoveSize(xfc, appWindow);

	xf_rail_return_window(appWindow, FALSE, FALSE);
	return CHANNEL_RC_OK;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
WINPR_ATTR_NODISCARD
static UINT xf_rail_server_min_max_info(RailClientContext* context,
                                        const RAIL_MINMAXINFO_ORDER* minMaxInfo)
{
	WINPR_ASSERT(context);
	WINPR_ASSERT(minMaxInfo);

	xfContext* xfc = (xfContext*)context->custom;
	xfAppWindow* appWindow = xf_rail_get_window(xfc, minMaxInfo->windowId, FALSE, FALSE);

	if (appWindow)
	{
		xf_SetWindowMinMaxInfo(xfc, appWindow, minMaxInfo->maxWidth, minMaxInfo->maxHeight,
		                       minMaxInfo->maxPosX, minMaxInfo->maxPosY, minMaxInfo->minTrackWidth,
		                       minMaxInfo->minTrackHeight, minMaxInfo->maxTrackWidth,
		                       minMaxInfo->maxTrackHeight);
	}
	xf_rail_return_window(appWindow, FALSE, FALSE);

	return CHANNEL_RC_OK;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
WINPR_ATTR_NODISCARD
static UINT
xf_rail_server_language_bar_info(WINPR_ATTR_UNUSED RailClientContext* context,
                                 WINPR_ATTR_UNUSED const RAIL_LANGBAR_INFO_ORDER* langBarInfo)
{
	WINPR_ASSERT(context);

	xfContext* xfc = (xfContext*)context->custom;
	WINPR_ASSERT(xfc);

	WLog_Print(xfc->log, WLOG_ERROR, "TODO: implement");
	return CHANNEL_RC_OK;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
WINPR_ATTR_NODISCARD
static UINT
xf_rail_server_get_appid_response(WINPR_ATTR_UNUSED RailClientContext* context,
                                  WINPR_ATTR_UNUSED const RAIL_GET_APPID_RESP_ORDER* getAppIdResp)
{
	WINPR_ASSERT(context);

	xfContext* xfc = (xfContext*)context->custom;
	WINPR_ASSERT(xfc);

	WLog_Print(xfc->log, WLOG_ERROR, "TODO: implement");
	return CHANNEL_RC_OK;
}

WINPR_ATTR_NODISCARD
static BOOL rail_window_key_equals(const void* key1, const void* key2)
{
	const UINT64* k1 = (const UINT64*)key1;
	const UINT64* k2 = (const UINT64*)key2;

	if (!k1 || !k2)
		return FALSE;

	return *k1 == *k2;
}

WINPR_ATTR_NODISCARD
static UINT32 rail_window_key_hash(const void* key)
{
	const UINT64* k1 = (const UINT64*)key;
	return (UINT32)*k1;
}

static void rail_window_free(void* value)
{
	xfAppWindow* appWindow = (xfAppWindow*)value;

	if (!appWindow)
		return;

	xf_DestroyWindow(appWindow->xfc, appWindow);
}

int xf_rail_init(xfContext* xfc, RailClientContext* rail)
{
	rdpContext* context = (rdpContext*)xfc;

	if (!xfc || !rail)
		return 0;

	xf_lock_x11(xfc);
	xfc->rail = rail;
	xfc->railplusFocusCheck = FALSE;
	xfc->railplusFocusSyncInactive = FALSE;
	xfc->railplusFocusSyncWindow = None;
	xfc->railplusFocusNetActive = None;
	xfc->railplusFocusDeadline = 0;
	xfc->railplusFocusAttempts = 0;
	xfc->railplusFocusGrab = FALSE;
	xfc->railplusFocusGrabSince = 0;
	xf_ime_reset(xfc);
	xf_rail_register_update_callbacks(context->update);
	rail->custom = (void*)xfc;
	rail->ServerExecuteResult = xf_rail_server_execute_result;
	rail->ServerSystemParam = xf_rail_server_system_param;
	rail->ServerLocalMoveSize = xf_rail_server_local_move_size;
	rail->ServerMinMaxInfo = xf_rail_server_min_max_info;
	rail->ServerLanguageBarInfo = xf_rail_server_language_bar_info;
	rail->ServerGetAppIdResponse = xf_rail_server_get_appid_response;
	xfc->railWindowContext = XUniqueContext();
	xfc->railWindows = HashTable_New(TRUE);

	if (!xfc->railWindows)
		goto fail;

	if (!HashTable_SetHashFunction(xfc->railWindows, rail_window_key_hash))
		goto fail;
	{
		wObject* obj = HashTable_KeyObject(xfc->railWindows);
		obj->fnObjectEquals = rail_window_key_equals;
	}
	{
		wObject* obj = HashTable_ValueObject(xfc->railWindows);
		obj->fnObjectFree = rail_window_free;
	}
	xfc->railIconCache = RailIconCache_New(xfc->log, xfc->common.context.settings);

	if (!xfc->railIconCache)
		goto fail;

	xf_unlock_x11(xfc);
	return 1;
fail:
	xf_unlock_x11(xfc);
	xf_rail_uninit(xfc, rail);
	return 0;
}

int xf_rail_uninit(xfContext* xfc, RailClientContext* rail)
{
	WINPR_UNUSED(rail);

	xf_lock_x11(xfc);
	if (xfc->rail)
	{
		xfc->rail->custom = nullptr;
		xfc->rail = nullptr;
	}

	if (xfc->railWindows)
	{
		HashTable_Free(xfc->railWindows);
		xfc->railWindows = nullptr;
	}

	if (xfc->railIconCache)
	{
		RailIconCache_Free(xfc->railIconCache);
		xfc->railIconCache = nullptr;
	}
	xfc->railplusFocusCheck = FALSE;
	xfc->railplusFocusSyncInactive = FALSE;
	xfc->railplusFocusSyncWindow = None;
	xfc->railplusFocusNetActive = None;
	xfc->railplusFocusDeadline = 0;
	xfc->railplusFocusAttempts = 0;
	xfc->railplusFocusGrab = FALSE;
	xfc->railplusFocusGrabSince = 0;
	xf_ime_reset(xfc);
	xf_unlock_x11(xfc);

	return 1;
}

xfAppWindow* xf_rail_add_window(xfContext* xfc, UINT64 id, INT32 x, INT32 y, UINT32 width,
                                UINT32 height, UINT32 surfaceId)
{
	if (!xfc)
		return nullptr;

	xfAppWindow* appWindow = (xfAppWindow*)calloc(1, sizeof(xfAppWindow));

	if (!appWindow)
		return nullptr;

	appWindow->xfc = xfc;
	appWindow->windowId = id;
	appWindow->surfaceId = surfaceId;
	appWindow->x = x;
	appWindow->y = y;
	appWindow->width = WINPR_ASSERTING_INT_CAST(int, width);
	appWindow->height = WINPR_ASSERTING_INT_CAST(int, height);

	xf_AppWindowsLock(xfc, FALSE);
	if (!xf_AppWindowCreate(xfc, appWindow))
		goto fail;

	if (!HashTable_Insert(xfc->railWindows, &appWindow->windowId, (void*)appWindow))
		goto fail;
	return appWindow;
fail:
	rail_window_free(appWindow);
	xf_AppWindowsUnlock(xfc, FALSE);
	return nullptr;
}

BOOL xf_rail_del_window(xfContext* xfc, UINT64 id)
{
	if (!xfc)
		return FALSE;

	xf_AppWindowsLock(xfc, FALSE);
	xfAppWindow* appWindow = xf_rail_get_window(xfc, id, TRUE, FALSE);
	if (xfc->tray)
	{
		EnterCriticalSection(&xfc->tray->lock);
		if (xfc->tray->restoreKey && xfc->tray->restoreWindow == id)
			xf_tray_remove_restore_locked(xfc->tray);
		LeaveCriticalSection(&xfc->tray->lock);
	}
	if (appWindow && (appWindow->handle == xfc->railplusFocusSyncWindow))
		xfc->railplusFocusSyncWindow = None;
	BOOL res = FALSE;
	if (xfc->railWindows)
		res = HashTable_Remove(xfc->railWindows, &id);
	xf_AppWindowsUnlock(xfc, FALSE);
	return res;
}

void xf_rail_return_windowFrom(xfAppWindow* window, BOOL alreadyLocked, BOOL keepX11Lock,
                               const char* file, const char* fkt, size_t line)
{
	if (!window)
		return;

	if (alreadyLocked)
		return;

	xfAppWindowsUnlockFrom(window->xfc, keepX11Lock, file, fkt, line);
}
