/* SPDX-License-Identifier: Apache-2.0 */
#include <freerdp/config.h>
#include <stdio.h>
#include <stdlib.h>
#include <winpr/synch.h>
#include "xfreerdp.h"
#include "xf_ime.h"

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "perf check failed: %s\n", #expr); return 1; } } while (0)

static DWORD WINAPI count_events(void* data)
{
	xfContext* xfc = data;
	for (int i = 0; i < 10000; ++i)
		RP_PERF_COUNT(xfc, XEVENT);
	return 0;
}

int main(void)
{
	xfContext xfc = { 0 };
	xfPerfSample s = { 0 };
	xfAppWindow visible = { .windowId = 1, .is_mapped = TRUE, .width = 100, .height = 80,
	                        .pixmap = 1, .pixmapWidth = 100, .pixmapHeight = 80 };
	xfAppWindow hidden = { .windowId = 2, .pixmap = 2, .pixmapWidth = 3, .pixmapHeight = 2 };
	CHECK(unsetenv("RAILPLUS_PERF") == 0);
	CHECK(setenv("RAILPLUS_BATCH_SYNC", "1", 1) == 0);
	CHECK(setenv("RAILPLUS_LAZY_PIXMAP", "0", 1) == 0);
	CHECK(unsetenv("RAILPLUS_MERGE_DIRTY") == 0);
	xf_perf_init(&xfc);
	CHECK(!xfc.perf.enabled && xf_perf_poll(&xfc, INFINITE) == INFINITE);
	CHECK(xfc.perf.batchSync && !xfc.perf.lazyPixmap && !xfc.perf.mergeDirty);
	RP_PERF_COUNT(&xfc, XEVENT);
	CHECK(RP_PERF_START(&xfc) == 0 && !xf_perf_sample(&xfc, 10000, &s));
	CHECK(atomic_load(&xfc.perf.counts[XF_PERF_XEVENT]) == 0);
	CHECK(setenv("RAILPLUS_PERF", "1", 1) == 0);
	xf_perf_init(&xfc);
	CHECK(xfc.perf.enabled);
	xfc.log = WLog_Get("railplus.test");
	xfc.mutex = CreateMutex(NULL, FALSE, NULL);
	xfc.railWindows = HashTable_New(TRUE);
	CHECK(xfc.mutex && xfc.railWindows);
	CHECK(HashTable_Insert(xfc.railWindows, &visible.windowId, &visible));
	CHECK(HashTable_Insert(xfc.railWindows, &hidden.windowId, &hidden));
	xfc.perf.pixmapBpp = 24;
	xfc.scanline_pad = 32;
	xf_perf_begin(&xfc, GetTickCount64());
	CHECK(xf_perf_poll(&xfc, 40) == 40);
	CHECK(xf_perf_poll(&xfc, INFINITE) <= 10000);
	xf_perf_begin(&xfc, 1000);
	RP_PERF_BLIT(&xfc, PUT, 75, 80, &visible);
	RP_PERF_BLIT(&xfc, COPY, 74, 80, &visible);
	RP_PERF_COUNT(&xfc, ICON_DEDUP);
	xf_perf_duration(&xfc.perf, XF_PERF_SYNC, 1000000);
	xf_perf_duration(&xfc.perf, XF_PERF_SYNC, 123);
	xf_perf_duration(&xfc.perf, XF_PERF_FRAME, 15000000);
	xf_perf_duration(&xfc.perf, XF_PERF_FRAME, 17000000);
	CHECK(setenv("RAILPLUS_SHADOW", "wecom", 1) == 0);
	xfc.railplusImeEnabled = xfc.railplusImeExternal = TRUE;
	xf_AppWindowsLock(&xfc, FALSE);
	xf_Shadow_Reevaluate(&xfc);
	xf_ime_reevaluate_locked(&xfc);
	xf_AppWindowsUnlock(&xfc, FALSE);
	HANDLE worker = CreateThread(NULL, 0, count_events, &xfc, 0, NULL);
	CHECK(worker);
	count_events(&xfc);
	CHECK(!xf_perf_sample(&xfc, 10999, &s));
	CHECK(xf_perf_sample(&xfc, 11000, &s));
	CHECK(s.elapsedMs == 10000 && s.mapped == 1 && s.hidden == 1 && s.pixmaps == 2);
	CHECK(s.counts[XF_PERF_SYNC] == 2 && s.counts[XF_PERF_SYNC_NS] == 1000123);
	CHECK(s.counts[XF_PERF_SYNC_SLOW] == 1 && s.counts[XF_PERF_SYNC_MAX_NS] == 1000000);
	CHECK(s.counts[XF_PERF_FRAME] == 2 && s.counts[XF_PERF_FRAME_NS] == 32000000);
	CHECK(s.counts[XF_PERF_FRAME_SLOW] == 1 && s.counts[XF_PERF_FRAME_MAX_NS] == 17000000);
	CHECK(s.bytes == 24024 && s.hiddenBytes == 24);
	CHECK(s.counts[XF_PERF_PUT_PIXELS] == 6000 && s.counts[XF_PERF_COPY_PIXELS] == 5920);
	CHECK(s.counts[XF_PERF_PUT_LARGE] == 1 && s.counts[XF_PERF_COPY_LARGE] == 0);
	CHECK(s.counts[XF_PERF_ICON_DEDUP] == 1 && s.counts[XF_PERF_IME] == 1);
	CHECK(s.counts[XF_PERF_SHADOW] == 1 && s.counts[XF_PERF_HIDDEN_PUT_PIXELS] == 0);
	const UINT64 first = s.counts[XF_PERF_XEVENT];
	RP_PERF_BLIT(&xfc, COPY, 3, 2, &hidden);
	CHECK(WaitForSingleObject(worker, 5000) == WAIT_OBJECT_0);
	CloseHandle(worker);
	CHECK(xf_perf_sample(&xfc, 21000, &s));
	CHECK(!s.counts[XF_PERF_SYNC_MAX_NS] && !s.counts[XF_PERF_FRAME_MAX_NS]);
	CHECK(first + s.counts[XF_PERF_XEVENT] == 20000 && s.counts[XF_PERF_PUT] == 0);
	CHECK(s.counts[XF_PERF_HIDDEN_COPY_PIXELS] == 6 && s.counts[XF_PERF_COPY_PIXELS] == 6);
	RP_PERF_COUNT(&xfc, FLUSH);
	xf_perf_begin(&xfc, 30000);
	CHECK(xf_perf_sample(&xfc, 42000, &s) && s.counts[XF_PERF_FLUSH] == 0 && s.elapsedMs == 12000);
	xf_perf_begin(&xfc, GetTickCount64() - XF_PERF_INTERVAL_MS);
	RP_PERF_COUNT(&xfc, RAIL_UPDATE);
	CHECK(xf_perf_poll(&xfc, INFINITE) == XF_PERF_INTERVAL_MS);
	HashTable_Free(xfc.railWindows);
	CloseHandle(xfc.mutex);
	puts("PASS: perf disabled, deadline, pixmap padding, blits, concurrent collection and reconnect");
	return 0;
}
