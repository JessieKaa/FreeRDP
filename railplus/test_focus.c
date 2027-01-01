/* Deterministic X11 focus changes without connecting to a display or sending input. */
#include <freerdp/config.h>
#include <X11/Xatom.h>
#include <stdio.h>
#include <stdlib.h>
#include <winpr/synch.h>
#include <winpr/sysinfo.h>
#include "xfreerdp.h"
#include "xf_event.h"

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "Failed: %s\n", #expr); return 1; } } while (0)

enum { ROOT = 10, REMOTE = 20, LOCAL = 30, LOCAL_CHILD = 31 };
static Window focus = LOCAL_CHILD;
static Window active = REMOTE;
static xfAppWindow remote = { .windowId = 12, .handle = REMOTE };
static unsigned sent;

int __wrap_XGetInputFocus(Display* d, Window* out, int* revert)
{
	(void)d;
	*out = focus;
	*revert = RevertToNone;
	return 1;
}

int __wrap_XFindContext(Display* d, XID id, XContext context, XPointer* data)
{
	(void)d;
	(void)context;
	if (id != REMOTE)
		return XCNOENT;
	*data = (XPointer)&remote;
	return 0;
}

Status __wrap_XQueryTree(Display* d, Window w, Window* root, Window* parent, Window** children,
                         unsigned int* count)
{
	(void)d;
	*root = ROOT;
	*parent = w == LOCAL_CHILD ? LOCAL : ROOT;
	*children = NULL;
	*count = 0;
	return 1;
}

int __wrap_XGetWindowProperty(Display* d, Window w, Atom a, long off, long len, Bool del,
                              Atom want, Atom* type, int* format, unsigned long* n,
                              unsigned long* rest, unsigned char** prop)
{
	(void)d; (void)a; (void)off; (void)len;
	if (w != ROOT || del || want != XA_WINDOW)
		abort();
	*type = XA_WINDOW;
	*format = 32;
	*n = 1;
	*rest = 0;
	Window* result = malloc(sizeof(Window));
	if (!result)
		abort();
	*result = active;
	*prop = (unsigned char*)result;
	return Success;
}

static UINT activate(RailClientContext* rail, const RAIL_ACTIVATE_ORDER* order)
{
	(void)rail;
	if (order->windowId != remote.windowId || sent > 1 || order->enabled != (sent == 1))
		abort();
	sent++;
	return 0;
}

int main(void)
{
	Screen screen = { .root = ROOT };
	_XPrivDisplay display = calloc(1, sizeof(*display));
	CHECK(display);
	display->screens = &screen;
	display->nscreens = 1;
	RailClientContext rail = { .ClientActivate = activate };
	xfContext xfc = { 0 };
	xfc.display = (Display*)display;
	xfc.log = WLog_Get("railplus.test");
	xfc.mutex = CreateMutex(NULL, FALSE, NULL);
	xfc.railWindows = HashTable_New(TRUE);
	CHECK(xfc.mutex && xfc.railWindows);
	xfc.rail = &rail;
	xfc.remote_app = TRUE;
	xfc.railplusFocusNetActive = 99;
	xfc.railplusFocusSyncWindow = REMOTE;
	remote.xfc = &xfc;
	xf_lock_x11(&xfc);
	CHECK(xf_event_focus_sync_timeout(&xfc) == INFINITE);
	/* Focus has moved to a child of a local app but Muffin still reports RemoteApp. */
	xfc.railplusFocusCheck = TRUE;
	xfc.railplusFocusDeadline = GetTickCount64() + 1000;
	xf_event_focus_sync_poll(&xfc);
	CHECK(sent == 0 && xfc.railplusFocusAttempts == 0);
	xfc.railplusFocusDeadline = 0;
	xf_event_focus_sync_poll(&xfc);
	CHECK(sent == 0 && xfc.railplusFocusCheck && xfc.railplusFocusAttempts == 1);
	CHECK(xf_event_focus_sync_timeout(&xfc) <= 40);
	active = LOCAL;
	xfc.railplusFocusDeadline = 0;
	xf_event_focus_sync_poll(&xfc);
	CHECK(sent == 1 && xfc.railplusFocusSyncInactive);
	CHECK(xf_event_focus_sync_timeout(&xfc) == INFINITE);
	focus = active = REMOTE;
	xfc.railplusFocusCheck = TRUE;
	xf_event_focus_sync_poll(&xfc);
	CHECK(sent == 2 && !xfc.railplusFocusSyncInactive);
	xfc.railplusFocusCheck = TRUE;
	xf_event_focus_sync_poll(&xfc);
	CHECK(sent == 2 && !xfc.railplusFocusCheck);
	focus = LOCAL_CHILD;
	active = LOCAL;
	xfc.railplusFocusGrab = TRUE;
	xfc.railplusFocusGrabSince = GetTickCount64();
	xfc.railplusFocusCheck = TRUE;
	xf_event_focus_sync_poll(&xfc);
	CHECK(sent == 2);
	xfc.railplusFocusGrab = FALSE;
	focus = None;
	xfc.railplusFocusCheck = TRUE;
	for (int i = 0; i < 16 && xfc.railplusFocusCheck; i++)
	{
		xfc.railplusFocusDeadline = 0;
		xf_event_focus_sync_poll(&xfc);
	}
	CHECK(sent == 2 && xf_event_focus_sync_timeout(&xfc) == INFINITE);
	xf_unlock_x11(&xfc);
	HashTable_Free(xfc.railWindows);
	CloseHandle(xfc.mutex);
	free(display);
	puts("PASS: delayed WM change, deactivate/restore, internal focus, grab, bounded retry");
	return 0;
}
