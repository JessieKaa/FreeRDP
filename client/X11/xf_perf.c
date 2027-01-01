/* SPDX-License-Identifier: Apache-2.0 */
#include <freerdp/config.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include "xfreerdp.h"
#include "xf_perf.h"

static BOOL enabled(const char* name)
{
	const char* mode = getenv(name);
	return mode && strcmp(mode, "1") == 0;
}

void xf_perf_init(xfContext* xfc)
{
	xfc->perf.enabled = enabled("RAILPLUS_PERF");
	xfc->perf.batchSync = enabled("RAILPLUS_BATCH_SYNC");
	xfc->perf.lazyPixmap = enabled("RAILPLUS_LAZY_PIXMAP");
	xfc->perf.mergeDirty = enabled("RAILPLUS_MERGE_DIRTY");
	for (size_t i = 0; i < XF_PERF_COUNT; i++)
		atomic_init(&xfc->perf.counts[i], 0);
}

/* Called by the connection thread, including after automatic reconnection. */
void xf_perf_begin(xfContext* xfc, UINT64 now)
{
	if (!xfc->perf.enabled)
		return;
	for (size_t i = 0; i < XF_PERF_COUNT; i++)
		atomic_exchange_explicit(&xfc->perf.counts[i], 0, memory_order_relaxed);
	xfc->perf.startMs = now;
}

/* Only SYNC and FRAME use maxima. Cross-thread samples are approximate at interval boundaries. */
void xf_perf_duration(xfPerf* perf, xfPerfMetric metric, UINT64 ns)
{
	const BOOL sync = metric == XF_PERF_SYNC;
	const xfPerfMetric peak = sync ? XF_PERF_SYNC_MAX_NS : XF_PERF_FRAME_MAX_NS;
	xf_perf_add(perf, metric, 1);
	xf_perf_add(perf, sync ? XF_PERF_SYNC_NS : XF_PERF_FRAME_NS, ns);
	if (ns >= (sync ? 1000000ULL : 16000000ULL))
		xf_perf_add(perf, sync ? XF_PERF_SYNC_SLOW : XF_PERF_FRAME_SLOW, 1);
	UINT64 prev = atomic_load_explicit(&perf->counts[peak], memory_order_relaxed);
	while (prev < ns && !atomic_compare_exchange_weak_explicit(&perf->counts[peak], &prev, ns,
	                                                          memory_order_relaxed, memory_order_relaxed))
	{
	}
}

void xf_perf_blit(xfPerf* perf, xfPerfMetric kind, UINT32 width, UINT32 height,
                  UINT32 windowWidth, UINT32 windowHeight, BOOL mapped)
{
	const BOOL put = kind == XF_PERF_PUT;
	const UINT64 area = (UINT64)width * height;
	const UINT64 window = (UINT64)windowWidth * windowHeight;
	xf_perf_add(perf, kind, 1);
	xf_perf_add(perf, put ? XF_PERF_PUT_PIXELS : XF_PERF_COPY_PIXELS, area);
	if (!mapped)
		xf_perf_add(perf, put ? XF_PERF_HIDDEN_PUT_PIXELS : XF_PERF_HIDDEN_COPY_PIXELS, area);
	/* Per-call threshold, not a frame rate. Avoid multiplication overflow. */
	if (window && area >= window - window / 4)
		xf_perf_add(perf, put ? XF_PERF_PUT_LARGE : XF_PERF_COPY_LARGE, 1);
}

typedef struct
{
	xfPerfSample* sample;
	int bpp;
	int pad;
} WindowStats;

static BOOL collect_window(const void* key, void* value, void* arg)
{
	(void)key;
	const xfAppWindow* w = value;
	const WindowStats* stats = arg;
	xfPerfSample* s = stats->sample;
	if (!w)
		return TRUE;
	if (w->is_mapped)
		s->mapped++;
	else
		s->hidden++;
	if (!w->pixmap)
		return TRUE;
	s->pixmaps++;
	/* Estimate backing storage from the negotiated X pixmap format. No X requests. */
	if (stats->bpp > 0 && stats->pad > 0)
	{
		const UINT64 pad = (UINT64)stats->pad;
		const UINT64 bits = (UINT64)w->pixmapWidth * (UINT64)stats->bpp;
		const UINT64 stride = ((bits + pad - 1) / pad) * pad / 8;
		const UINT64 bytes = stride * w->pixmapHeight;
		s->bytes += bytes;
		if (!w->is_mapped)
			s->hiddenBytes += bytes;
	}
	return TRUE;
}

BOOL xf_perf_sample(xfContext* xfc, UINT64 now, xfPerfSample* s)
{
	xfPerf* perf = &xfc->perf;
	if (!perf->enabled || now < perf->startMs || now - perf->startMs < XF_PERF_INTERVAL_MS)
		return FALSE;
	memset(s, 0, sizeof(*s));
	s->elapsedMs = now - perf->startMs;
	perf->startMs = now;
	/* Follow the normal X11 -> RAIL window lock order. Log after unlocking. */
	if (xfc->railWindows)
	{
		WindowStats stats = { s, perf->pixmapBpp, xfc->scanline_pad };
		xf_AppWindowsLock(xfc, FALSE);
		if (xfc->railWindows && !HashTable_Foreach(xfc->railWindows, collect_window, &stats))
			s->mapped = s->hidden = s->pixmaps = s->bytes = s->hiddenBytes = 0;
		xf_AppWindowsUnlock(xfc, FALSE);
	}
	for (size_t i = 0; i < XF_PERF_COUNT; i++)
		s->counts[i] = atomic_exchange_explicit(&perf->counts[i], 0, memory_order_relaxed);
	return TRUE;
}

DWORD xf_perf_poll(xfContext* xfc, DWORD timeout)
{
	if (!xfc->perf.enabled)
		return timeout;
	const UINT64 now = GetTickCount64();
	xfPerfSample s;
	if (xf_perf_sample(xfc, now, &s))
	{
		const UINT64* c = s.counts;
		WLog_Print(xfc->log, WLOG_INFO,
		           "RAILPLUS_PERF ms=%" PRIu64 " mapped=%" PRIu64 " hidden=%" PRIu64
		           " pixmaps=%" PRIu64 " est_bytes=%" PRIu64 " hidden_bytes=%" PRIu64
		           " alloc=%" PRIu64 " free=%" PRIu64 " skip_hidden=%" PRIu64
		           " create=%" PRIu64 " update=%" PRIu64 " delete=%" PRIu64
		           " events=%" PRIu64 " flush=%" PRIu64 " sync=%" PRIu64 " property=%" PRIu64
		           " put=%" PRIu64 " put_px=%" PRIu64 " put_large=%" PRIu64
		           " copy=%" PRIu64 " copy_px=%" PRIu64 " copy_large=%" PRIu64
		           " hidden_put_px=%" PRIu64 " hidden_copy_px=%" PRIu64
		           " icons=%" PRIu64 " dedup=%" PRIu64 " icon_write=%" PRIu64
		           " ime=%" PRIu64 " ime_us=%" PRIu64 " shadow=%" PRIu64 " shadow_us=%" PRIu64
		           " batch=%d lazy=%d merge=%d defer_sync=%" PRIu64 " sync_us=%" PRIu64
		           " sync_max_us=%" PRIu64 " sync_slow=%" PRIu64 " frames=%" PRIu64
		           " frame_us=%" PRIu64 " frame_max_us=%" PRIu64 " frame_slow=%" PRIu64
		           " pixmap_defer=%" PRIu64 " pixmap_reclaim=%" PRIu64
		           " dirty_in=%" PRIu64 " dirty_out=%" PRIu64,
		           s.elapsedMs, s.mapped, s.hidden, s.pixmaps, s.bytes, s.hiddenBytes,
		           c[XF_PERF_PIXMAP_CREATE], c[XF_PERF_PIXMAP_FREE], c[XF_PERF_SKIP_HIDDEN],
		           c[XF_PERF_RAIL_CREATE], c[XF_PERF_RAIL_UPDATE], c[XF_PERF_RAIL_DELETE],
		           c[XF_PERF_XEVENT], c[XF_PERF_FLUSH], c[XF_PERF_SYNC], c[XF_PERF_PROPERTY],
		           c[XF_PERF_PUT], c[XF_PERF_PUT_PIXELS], c[XF_PERF_PUT_LARGE],
		           c[XF_PERF_COPY], c[XF_PERF_COPY_PIXELS], c[XF_PERF_COPY_LARGE],
		           c[XF_PERF_HIDDEN_PUT_PIXELS], c[XF_PERF_HIDDEN_COPY_PIXELS],
		           c[XF_PERF_ICON_UPDATE], c[XF_PERF_ICON_DEDUP], c[XF_PERF_ICON_WRITE],
		           c[XF_PERF_IME], c[XF_PERF_IME_NS] / 1000, c[XF_PERF_SHADOW], c[XF_PERF_SHADOW_NS] / 1000,
		           xfc->perf.batchSync, xfc->perf.lazyPixmap, xfc->perf.mergeDirty,
		           c[XF_PERF_SYNC_DEFER], c[XF_PERF_SYNC_NS] / 1000, c[XF_PERF_SYNC_MAX_NS] / 1000,
		           c[XF_PERF_SYNC_SLOW], c[XF_PERF_FRAME], c[XF_PERF_FRAME_NS] / 1000,
		           c[XF_PERF_FRAME_MAX_NS] / 1000, c[XF_PERF_FRAME_SLOW], c[XF_PERF_PIXMAP_DEFER],
		           c[XF_PERF_PIXMAP_RECLAIM], c[XF_PERF_DIRTY_IN], c[XF_PERF_DIRTY_OUT]);
	}
	const UINT64 elapsed = now >= xfc->perf.startMs ? now - xfc->perf.startMs : 0;
	const DWORD remaining = (DWORD)(XF_PERF_INTERVAL_MS - elapsed);
	return timeout < remaining ? timeout : remaining;
}
