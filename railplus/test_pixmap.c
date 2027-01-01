/* SPDX-License-Identifier: Apache-2.0
 * Offline simulation of opt-in lazy pixmap allocation/reclaim. No X server needed. */
#include <freerdp/config.h>
#include <X11/Xlib.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xfreerdp.h"
#include "xf_window.h"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "pixmap check failed: %s\n", #c); abort(); } } while (0)

#define WECOM_TITLE "\xE4\xBC\x81\xE4\xB8\x9A\xE5\xBE\xAE\xE4\xBF\xA1"

static int createCalls;
static int freeCalls;
static int drawCalls;
static BOOL createFail;
static Pixmap nextPixmap = 100;
static Pixmap lastFreed;

static void* mockGetSurface(RdpgfxClientContext* context, UINT16 surfaceId);

Pixmap __wrap_XCreatePixmap(Display* display, Drawable drawable, unsigned int width,
                            unsigned int height, unsigned int depth)
{
	(void)display;
	(void)drawable;
	(void)width;
	(void)height;
	(void)depth;
	createCalls++;
	if (createFail)
		return 0;
	return nextPixmap++;
}

int __wrap_XFreePixmap(Display* display, Pixmap pixmap)
{
	(void)display;
	freeCalls++;
	lastFreed = pixmap;
	return 1;
}

int __wrap_XFlush(Display* display)
{
	(void)display;
	return 1;
}

int __wrap_XPutImage(Display* display, Drawable drawable, GC gc, XImage* image, int srcX,
                     int srcY, int dstX, int dstY, unsigned int width, unsigned int height)
{
	(void)display;
	(void)drawable;
	(void)gc;
	(void)image;
	(void)srcX;
	(void)srcY;
	(void)dstX;
	(void)dstY;
	(void)width;
	(void)height;
	drawCalls++;
	return 1;
}

int __wrap_XCopyArea(Display* display, Drawable src, Drawable dst, GC gc, int srcX, int srcY,
                     unsigned int width, unsigned int height, int dstX, int dstY)
{
	(void)display;
	(void)src;
	(void)dst;
	(void)gc;
	(void)srcX;
	(void)srcY;
	(void)width;
	(void)height;
	(void)dstX;
	(void)dstY;
	drawCalls++;
	return 1;
}

static gdiGfxSurface mockSurface;
static void* mockGetSurface(RdpgfxClientContext* context, UINT16 surfaceId)
{
	(void)context;
	(void)surfaceId;
	return &mockSurface;
}

static UINT64 perfCount(const xfContext* xfc, xfPerfMetric metric)
{
	return atomic_load_explicit(&xfc->perf.counts[metric], memory_order_relaxed);
}

static void resetCounters(xfContext* xfc)
{
	for (size_t i = 0; i < XF_PERF_COUNT; i++)
		atomic_store_explicit(&xfc->perf.counts[i], 0, memory_order_relaxed);
	createCalls = 0;
	freeCalls = 0;
	drawCalls = 0;
	createFail = FALSE;
	lastFreed = 0;
}

static xfAppWindow makeAux(xfContext* xfc)
{
	xfAppWindow w;
	memset(&w, 0, sizeof(w));
	w.xfc = xfc;
	w.windowId = 2;
	w.handle = 100;
	w.title = (char*)"RdpRailWindow";
	w.width = 800;
	w.height = 600;
	w.pixmapWidth = 800;
	w.pixmapHeight = 600;
	w.windowStyleKnown = TRUE;
	w.dwStyle = 0;
	w.dwExStyle = WS_EX_TOOLWINDOW;
	w.ownerWindowId = 1;
	w.surfaceId = UINT32_MAX;
	return w;
}

int main(void)
{
	xfContext xfc;
	memset(&xfc, 0, sizeof(xfc));
	rdpGdi gdi;
	memset(&gdi, 0, sizeof(gdi));
	RdpgfxClientContext gfx;
	memset(&gfx, 0, sizeof(gfx));

	unsetenv("RAILPLUS_SHADOW");
	unsetenv("RAILPLUS_IME");
	xfc.log = WLog_Get("railplus.test");
	xfc.display = (Display*)&xfc; /* never dereferenced by the mock X11 functions */
	xfc.depth = 24;
	xfc.drawable = 1;
	xfc.perf.enabled = TRUE;
	xfc.perf.lazyPixmap = TRUE;
	xfc.common.context.gdi = &gdi;
	xfc.common.context.settings = (rdpSettings*)&xfc;
	gdi.gfx = &gfx;
	gfx.GetSurfaceData = mockGetSurface;
	InitializeCriticalSection(&gfx.mux);
	for (size_t i = 0; i < XF_PERF_COUNT; i++)
		atomic_init(&xfc.perf.counts[i], 0);

	/* A newly created window starts with is_mapped = FALSE and rail_state = 0
	 * (WINDOW_HIDE). It must not be mistaken for a hidden window and left blank. */
	{
		resetCounters(&xfc);
		xfAppWindow w = makeAux(&xfc);
		CHECK(!w.is_mapped && !w.everMapped && !w.showStateKnown);
		CHECK(xf_AppWindowResize(&xfc, &w));
		CHECK(w.pixmap != 0 && w.pixmapLazyHeld == FALSE);
		CHECK(createCalls == 1 && freeCalls == 0);
		CHECK(perfCount(&xfc, XF_PERF_PIXMAP_CREATE) == 1);
		CHECK(perfCount(&xfc, XF_PERF_PIXMAP_DEFER) == 0);
		CHECK(perfCount(&xfc, XF_PERF_PIXMAP_RECLAIM) == 0);
		CHECK(w.surfaceStale == TRUE);
	}

	/* A hidden helper with a matching surface can defer a new allocation. */
	{
		resetCounters(&xfc);
		xfAppWindow w = makeAux(&xfc);
		w.surfaceId = 5;
		mockSurface.windowMapped = TRUE;
		mockSurface.windowId = w.windowId;
		w.surfaceStale = TRUE;
		const BOOL redraw = xf_ShowWindow(&xfc, &w, WINDOW_HIDE);
		CHECK(!redraw);
		CHECK(w.pixmap == 0 && w.pixmapLazyHeld && w.surfaceStale);
		CHECK(w.showStateKnown && (w.rail_state == WINDOW_HIDE));
		CHECK(createCalls == 0 && freeCalls == 0);
		CHECK(perfCount(&xfc, XF_PERF_PIXMAP_CREATE) == 0);
		CHECK(perfCount(&xfc, XF_PERF_PIXMAP_DEFER) == 1);
		CHECK(perfCount(&xfc, XF_PERF_PIXMAP_FREE) == 0);
		CHECK(perfCount(&xfc, XF_PERF_PIXMAP_RECLAIM) == 0);
	}

	/* Failed allocation is safe: no pixmap is created/counted, surfaceStale is
	 * kept, and a later ensure retries and succeeds. */
	{
		resetCounters(&xfc);
		xfAppWindow w = makeAux(&xfc);
		w.pixmapLazyHeld = TRUE;
		w.pixmapWidth = w.width;
		w.pixmapHeight = w.height;
		w.surfaceStale = TRUE;
		createFail = TRUE;
		CHECK(!xf_AppWindowEnsurePixmap(&xfc, &w));
		CHECK(w.pixmap == 0 && w.surfaceStale && !w.pixmapLazyHeld);
		CHECK(createCalls == 1 && freeCalls == 0);
		CHECK(perfCount(&xfc, XF_PERF_PIXMAP_CREATE) == 0);
		createFail = FALSE;
		CHECK(xf_AppWindowEnsurePixmap(&xfc, &w));
		CHECK(w.pixmap != 0 && !w.pixmapLazyHeld && w.surfaceStale);
		CHECK(createCalls == 2);
		CHECK(perfCount(&xfc, XF_PERF_PIXMAP_CREATE) == 1);
	}

	/* Reclaiming an existing large hidden helper pixmap frees it and counts both
	 * the real free and the reclaim. */
	{
		resetCounters(&xfc);
		xfAppWindow w = makeAux(&xfc);
		w.pixmap = 123;
		w.surfaceId = 5;
		w.is_mapped = TRUE;
		xf_AppWindowReclaimHiddenPixmap(&xfc, &w);
		CHECK(w.pixmap == 123 && freeCalls == 0);
		w.is_mapped = FALSE;
		memset(&mockSurface, 0, sizeof(mockSurface));
		mockSurface.windowMapped = TRUE;
		mockSurface.windowId = w.windowId;
		xf_AppWindowReclaimHiddenPixmap(&xfc, &w);
		CHECK(w.pixmap == 0 && w.pixmapLazyHeld && w.surfaceStale);
		CHECK(freeCalls == 1 && lastFreed == 123);
		CHECK(perfCount(&xfc, XF_PERF_PIXMAP_FREE) == 1);
		CHECK(perfCount(&xfc, XF_PERF_PIXMAP_RECLAIM) == 1);
		CHECK(perfCount(&xfc, XF_PERF_PIXMAP_DEFER) == 0);
	}

	/* A mapped GFX surface must exist for the same window before reclaiming a
	 * window that has a surface id. A mismatch or busy/unverified source skips. */
	{
		resetCounters(&xfc);
		xfAppWindow w = makeAux(&xfc);
		w.pixmap = 456;
		w.surfaceId = 5;
		memset(&mockSurface, 0, sizeof(mockSurface));
		mockSurface.windowMapped = TRUE;
		mockSurface.windowId = 999;
		xf_AppWindowReclaimHiddenPixmap(&xfc, &w);
		CHECK(w.pixmap == 456 && freeCalls == 0);
		CHECK(perfCount(&xfc, XF_PERF_PIXMAP_RECLAIM) == 0);

		w.surfaceId = UINT32_MAX; /* e.g. DeleteSurface detached the window */
		xf_AppWindowReclaimHiddenPixmap(&xfc, &w);
		CHECK(w.pixmap == 456 && freeCalls == 0);
		w.surfaceId = 5;
		mockSurface.windowId = w.windowId;
		xf_AppWindowReclaimHiddenPixmap(&xfc, &w);
		CHECK(w.pixmap == 0 && freeCalls == 1);
		CHECK(perfCount(&xfc, XF_PERF_PIXMAP_FREE) == 1);
		CHECK(perfCount(&xfc, XF_PERF_PIXMAP_RECLAIM) == 1);
	}

	/* Conservative exclusions: main window, IME-masked, menus/popups, small,
	 * minimized, legacy GDI keep their pixmap. A confirmed shadow helper or a
	 * large owned tool auxiliary is eligible. */
	{
		xfAppWindow base;
		struct
		{
			const char* name;
			xfAppWindow w;
			BOOL expectReclaim;
		} cases[9];
		memset(cases, 0, sizeof(cases));

		base = makeAux(&xfc);
		base.title = (char*)WECOM_TITLE;
		cases[0].name = "main";
		cases[0].w = base;
		cases[0].expectReclaim = FALSE;

		base = makeAux(&xfc);
		base.ime.masked = TRUE;
		cases[1].name = "ime-masked";
		cases[1].w = base;
		cases[1].expectReclaim = FALSE;

		base = makeAux(&xfc);
		base.override_redirect = TRUE;
		cases[2].name = "override-menu";
		cases[2].w = base;
		cases[2].expectReclaim = FALSE;

		base = makeAux(&xfc);
		base.override_redirect = FALSE;
		base.dwStyle = WS_POPUP;
		base.dwExStyle = WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
		cases[3].name = "popup-menu";
		cases[3].w = base;
		cases[3].expectReclaim = FALSE;

		base = makeAux(&xfc);
		base.width = 300;
		base.height = 300;
		cases[4].name = "small";
		cases[4].w = base;
		cases[4].expectReclaim = FALSE;

		base = makeAux(&xfc);
		base.rail_state = WINDOW_SHOW_MINIMIZED;
		cases[5].name = "minimized";
		cases[5].w = base;
		cases[5].expectReclaim = FALSE;

		base = makeAux(&xfc);
		base.ownerWindowId = 0;
		base.dwExStyle = 0;
		cases[6].name = "top-level-main";
		cases[6].w = base;
		cases[6].expectReclaim = FALSE;

		base = makeAux(&xfc);
		base.ownerWindowId = 0;
		base.dwExStyle = 0;
		base.override_redirect = TRUE;
		base.shadowSuppressed = TRUE;
		cases[7].name = "shadow-helper";
		cases[7].w = base;
		cases[7].expectReclaim = TRUE;

		base = makeAux(&xfc);
		base.ownerWindowId = 3;
		base.dwExStyle = WS_EX_TOOLWINDOW;
		cases[8].name = "owned-tool";
		cases[8].w = base;
		cases[8].expectReclaim = TRUE;

		memset(&mockSurface, 0, sizeof(mockSurface));
		mockSurface.windowMapped = TRUE;
		mockSurface.windowId = 2;
		for (size_t i = 0; i < 9; i++)
		{
			resetCounters(&xfc);
			cases[i].w.pixmap = 77;
			cases[i].w.surfaceId = 5;
			xf_AppWindowReclaimHiddenPixmap(&xfc, &cases[i].w);
			if (cases[i].expectReclaim)
			{
				if (!(cases[i].w.pixmap == 0 && freeCalls == 1 &&
				      perfCount(&xfc, XF_PERF_PIXMAP_RECLAIM) == 1))
				{
					fprintf(stderr, "expected reclaim for case %s\n", cases[i].name);
					abort();
				}
			}
			else
			{
				if (!(cases[i].w.pixmap == 77 && freeCalls == 0 &&
				      perfCount(&xfc, XF_PERF_PIXMAP_RECLAIM) == 0))
				{
					fprintf(stderr, "unexpected reclaim for case %s\n", cases[i].name);
					abort();
				}
			}
		}

		resetCounters(&xfc);
		xfAppWindow legacy = makeAux(&xfc);
		legacy.pixmap = 88;
		legacy.surfaceId = 5;
		gdi.gfx = NULL;
		xf_AppWindowReclaimHiddenPixmap(&xfc, &legacy);
		gdi.gfx = &gfx;
		CHECK(legacy.pixmap == 88 && freeCalls == 0);
		CHECK(perfCount(&xfc, XF_PERF_PIXMAP_RECLAIM) == 0);
	}

	/* Resizing a known hidden candidate stays without a pixmap; becoming mapped
	 * (everMapped + is_mapped + show state) allocates again. */
	{
		resetCounters(&xfc);
		xfAppWindow w = makeAux(&xfc);
		w.pixmap = 100;
		w.showStateKnown = TRUE;
		w.rail_state = WINDOW_HIDE;
		w.is_mapped = FALSE;
		w.everMapped = TRUE;
		w.surfaceId = 5;
		memset(&mockSurface, 0, sizeof(mockSurface));
		mockSurface.windowMapped = TRUE;
		mockSurface.windowId = w.windowId;
		w.width = 900;
		w.height = 700;
		CHECK(xf_AppWindowResize(&xfc, &w));
		CHECK(w.pixmap == 0 && w.pixmapLazyHeld && w.surfaceStale);
		CHECK(w.pixmapWidth == 900 && w.pixmapHeight == 700);
		CHECK(freeCalls == 1 && createCalls == 0);
		CHECK(perfCount(&xfc, XF_PERF_PIXMAP_FREE) == 1);
		CHECK(perfCount(&xfc, XF_PERF_PIXMAP_RECLAIM) == 1);
		CHECK(perfCount(&xfc, XF_PERF_PIXMAP_CREATE) == 0);

		w.is_mapped = TRUE;
		w.rail_state = WINDOW_SHOW;
		w.shadowSuppressed = FALSE;
		CHECK(xf_AppWindowResize(&xfc, &w));
		CHECK(w.pixmap != 0 && !w.pixmapLazyHeld && w.surfaceStale);
		CHECK(createCalls == 1);
		CHECK(perfCount(&xfc, XF_PERF_PIXMAP_CREATE) == 1);
	}

	/* Never draw with pixmap 0, for both GFX-shaped and legacy GDI paths. */
	{
		resetCounters(&xfc);
		xfAppWindow w = makeAux(&xfc);
		w.gc = (GC)1;
		w.is_mapped = TRUE;
		w.surfaceId = 5;
		w.surfaceStale = FALSE;
		w.pixmap = 0;
		CHECK(!xf_UpdateWindowArea(&xfc, &w, 0, 0, 10, 10));
		CHECK(drawCalls == 0);

		w.surfaceId = UINT32_MAX;
		w.width = 20;
		w.height = 20;
		w.windowOffsetX = 0;
		w.windowOffsetY = 0;
		gdi.gfx = NULL;
		CHECK(!xf_UpdateWindowArea(&xfc, &w, 0, 0, 10, 10));
		gdi.gfx = &gfx;
		CHECK(drawCalls == 0);
	}

	DeleteCriticalSection(&gfx.mux);
	puts("PASS: lazy pixmap defer/reclaim policy, counters, failure fallback, no pixmap-0 draw");
	return 0;
}
