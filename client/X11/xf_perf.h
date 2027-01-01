/* SPDX-License-Identifier: Apache-2.0 */
#ifndef FREERDP_CLIENT_X11_XF_PERF_H
#define FREERDP_CLIENT_X11_XF_PERF_H

#include <stdatomic.h>
#include <winpr/sysinfo.h>
#include "xf_types.h"

#define XF_PERF_INTERVAL_MS 10000ULL

typedef enum
{
	XF_PERF_RAIL_CREATE, XF_PERF_RAIL_UPDATE, XF_PERF_RAIL_DELETE,
	XF_PERF_XEVENT, XF_PERF_FLUSH, XF_PERF_SYNC, XF_PERF_PROPERTY,
	XF_PERF_PIXMAP_CREATE, XF_PERF_PIXMAP_FREE, XF_PERF_SKIP_HIDDEN,
	XF_PERF_PUT, XF_PERF_PUT_PIXELS, XF_PERF_PUT_LARGE,
	XF_PERF_COPY, XF_PERF_COPY_PIXELS, XF_PERF_COPY_LARGE,
	XF_PERF_HIDDEN_PUT_PIXELS, XF_PERF_HIDDEN_COPY_PIXELS,
	XF_PERF_ICON_UPDATE, XF_PERF_ICON_DEDUP, XF_PERF_ICON_WRITE,
	XF_PERF_SHADOW, XF_PERF_SHADOW_NS, XF_PERF_IME, XF_PERF_IME_NS,
	XF_PERF_SYNC_DEFER, XF_PERF_SYNC_NS, XF_PERF_SYNC_MAX_NS, XF_PERF_SYNC_SLOW,
	XF_PERF_FRAME, XF_PERF_FRAME_NS, XF_PERF_FRAME_MAX_NS, XF_PERF_FRAME_SLOW,
	XF_PERF_PIXMAP_DEFER, XF_PERF_PIXMAP_RECLAIM,
	XF_PERF_DIRTY_IN, XF_PERF_DIRTY_OUT,
	XF_PERF_COUNT
} xfPerfMetric;

typedef struct
{
	BOOL enabled;
	/* Experiments stay independent of whether the user wants performance logs. */
	BOOL batchSync;
	BOOL lazyPixmap;
	BOOL mergeDirty;
	int pixmapBpp;
	UINT64 startMs;
	_Atomic(UINT64) counts[XF_PERF_COUNT];
} xfPerf;

typedef struct
{
	UINT64 elapsedMs;
	UINT64 counts[XF_PERF_COUNT];
	UINT64 mapped, hidden, pixmaps, bytes, hiddenBytes;
} xfPerfSample;

void xf_perf_init(xfContext* xfc);
void xf_perf_duration(xfPerf* perf, xfPerfMetric metric, UINT64 ns);
void xf_perf_begin(xfContext* xfc, UINT64 now);
BOOL xf_perf_sample(xfContext* xfc, UINT64 now, xfPerfSample* sample);
DWORD xf_perf_poll(xfContext* xfc, DWORD timeout);
void xf_perf_blit(xfPerf* perf, xfPerfMetric kind, UINT32 width, UINT32 height,
                  UINT32 windowWidth, UINT32 windowHeight, BOOL mapped);

static inline void xf_perf_add(xfPerf* perf, xfPerfMetric metric, UINT64 value)
{
	atomic_fetch_add_explicit(&perf->counts[metric], value, memory_order_relaxed);
}

/* No timer reads, atomics or argument evaluation on disabled hot paths. */
#define RP_PERF_COUNT(ctx, metric) do { \
	if ((ctx)->perf.enabled) xf_perf_add(&(ctx)->perf, XF_PERF_##metric, 1); \
} while (0)
#define RP_PERF_START(ctx) ((ctx)->perf.enabled ? winpr_GetTickCount64NS() : 0ULL)
#define RP_PERF_FINISH(ctx, metric, start) do { \
	if ((ctx)->perf.enabled) { \
		const UINT64 rpStop = winpr_GetTickCount64NS(); \
		xf_perf_duration(&(ctx)->perf, XF_PERF_##metric, rpStop >= (start) ? rpStop - (start) : 0); \
	} \
} while (0)
#define RP_PERF_TIMED_SYNC(ctx) do { \
	const UINT64 rpSyncStart = RP_PERF_START(ctx); \
	LogDynAndXSync((ctx)->log, (ctx)->display, False); \
	RP_PERF_FINISH(ctx, SYNC, rpSyncStart); \
} while (0)
#define RP_PERF_END(ctx, metric, start) do { \
	if ((ctx)->perf.enabled) { \
		const UINT64 rpEnd = winpr_GetTickCount64NS(); \
		xf_perf_add(&(ctx)->perf, XF_PERF_##metric, 1); \
		if (rpEnd >= (start)) xf_perf_add(&(ctx)->perf, XF_PERF_##metric##_NS, rpEnd - (start)); \
	} \
} while (0)
#define RP_PERF_BLIT(ctx, kind, w, h, win) do { \
	if ((ctx)->perf.enabled) xf_perf_blit(&(ctx)->perf, XF_PERF_##kind, (UINT32)(w), (UINT32)(h), \
	                                      (UINT32)(win)->width, (UINT32)(win)->height, (win)->is_mapped); \
} while (0)

#endif
