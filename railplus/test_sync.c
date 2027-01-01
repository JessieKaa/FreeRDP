/* SPDX-License-Identifier: Apache-2.0 */
/* Exercise the state machine and event dispatch without opening an X display. */
#include <freerdp/config.h>
#include <stdio.h>
#include <stdlib.h>
#include "xfreerdp.h"
#include "xf_event.h"

#define CHECK(expr) \
	do \
	{ \
		if (!(expr)) \
		{ \
			fprintf(stderr, "sync check failed: %s\n", #expr); \
			return 1; \
		} \
	} while (0)

Bool XGetEventData(Display* d, XGenericEventCookie* cookie)
{
	(void)d;
	(void)cookie;
	return False;
}

static unsigned calls;
int XSync(Display* d, Bool discard)
{
	if (d || discard)
		abort();
	++calls;
	return 1;
}

int main(void)
{
	xfSyncBatch batch = { 0 };
	xfContext xfc = { 0 };

	/* helpers never report a pending flush on a fresh batch */
	CHECK(!xf_sync_batch_needs_flush(&batch));
	xf_sync_batch_reset(&batch);
	CHECK(batch.deferred == 0 && !batch.pending);
	CHECK(!xf_sync_batch_needs_flush(&batch));

	/* gating: RemoteApp only, independent of perf.enabled */
	CHECK(!xf_railplus_batch_sync_enabled(&xfc));
	xfc.perf.batchSync = TRUE;
	CHECK(!xf_railplus_batch_sync_enabled(&xfc));
	xfc.remote_app = TRUE;
	CHECK(xf_railplus_batch_sync_enabled(&xfc));
	xfc.perf.batchSync = FALSE;
	CHECK(!xf_railplus_batch_sync_enabled(&xfc));
	xfc.perf.batchSync = TRUE;
	xfc.perf.enabled = FALSE;
	CHECK(xf_railplus_batch_sync_enabled(&xfc));

	/* 31 events may defer, the 32nd must execute a sync and reset the batch */
	for (unsigned i = 0; i < XF_RAILPLUS_SYNC_BATCH_MAX - 1; i++)
	{
		CHECK(xf_sync_batch_defer(&batch));
		CHECK(batch.deferred == i + 1);
		CHECK(xf_sync_batch_needs_flush(&batch));
	}
	CHECK(!xf_sync_batch_defer(&batch));
	CHECK(batch.deferred == 0 && !batch.pending);
	CHECK(!xf_sync_batch_needs_flush(&batch));

	/* the bound restarts after a forced sync */
	for (unsigned i = 0; i < XF_RAILPLUS_SYNC_BATCH_MAX - 1; i++)
		CHECK(xf_sync_batch_defer(&batch));
	CHECK(batch.deferred == XF_RAILPLUS_SYNC_BATCH_MAX - 1);
	CHECK(!xf_sync_batch_defer(&batch));
	CHECK(!xf_sync_batch_needs_flush(&batch));

	/* batch end flush: pending only after a deferred event, reset clears it */
	CHECK(xf_sync_batch_defer(&batch));
	CHECK(xf_sync_batch_needs_flush(&batch));
	xf_sync_batch_flushed(&batch);
	CHECK(batch.deferred == 0 && !batch.pending);
	xf_sync_batch_flushed(&batch);
	CHECK(batch.deferred == 0 && !batch.pending);

	/* an event that does not reach the defer point (early return) leaves state untouched */
	CHECK(xf_sync_batch_defer(&batch));
	CHECK(batch.deferred == 1 && batch.pending);
	CHECK(xf_sync_batch_needs_flush(&batch));

	/* reset after early-exit flush drops the pending sync */
	xf_sync_batch_flushed(&batch);
	CHECK(!xf_sync_batch_needs_flush(&batch));

	freerdp instance = { 0 };
	instance.context = &xfc.common.context;
	xfc.log = WLog_Get("railplus.test");
	xfc.common.context.settings = freerdp_settings_new(0);
	CHECK(xfc.common.context.settings);
	const XEvent event = { .type = NoExpose };
	for (unsigned mode = 0; mode < 2; ++mode)
	{
		calls = 0;
		xfc.perf.batchSync = mode != 0;
		for (unsigned i = 0; i < 1000; ++i)
			CHECK(xf_event_process(&instance, &event));
		CHECK(xf_event_sync_flush(&xfc) == xfc.perf.batchSync);
		CHECK(!xf_event_sync_flush(&xfc));
		CHECK(calls == (mode ? 32u : 1000u));
	}
	freerdp_settings_free(xfc.common.context.settings);
	puts("railplus-test-sync: 1000 synthetic events, 1000 vs 32 XSync calls");
	return 0;
}
