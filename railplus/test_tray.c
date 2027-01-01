/* Exercise real X11 notification callbacks without a display or a network connection. */
#include <stdio.h>
#include <freerdp/config.h>
#include <freerdp/update.h>
#include <winpr/synch.h>
#include "xfreerdp.h"

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "Failed: %s\n", #expr); return 1; } } while (0)

static UINT sent;
static UINT receive(RailClientContext* rail, const RAIL_NOTIFY_EVENT_ORDER* order)
{
	(void)rail;
	if (order->windowId != 111 || order->notifyIconId != 777 || sent > 1 ||
	    order->message != (sent ? WM_LBUTTONUP : WM_LBUTTONDOWN))
		abort();
	sent++;
	return 0;
}

int main(void)
{
	rdpWindowUpdate window = { 0 };
	rdpUpdate update = { .window = &window };
	RailClientContext rail = { .ClientNotifyEvent = receive };
	xfContext xfc = { 0 };
	rdpContext* ctx = &xfc.common.context;
	xfc.log = WLog_Get("railplus.test");
	xfc.mutex = CreateMutex(NULL, FALSE, NULL);
	ctx->settings = freerdp_settings_new(0);
	ctx->update = &update;
	CHECK(xfc.mutex && ctx->settings && xf_rail_init(&xfc, &rail));
	xf_tray_init(&xfc);
	HANDLE event = xf_tray_event(&xfc);
	CHECK(event);
	BYTE pixels[16] = { 0 };
	BYTE mask[4] = { 0 };
	for (size_t i = 0; i < sizeof(pixels); i += 4)
	{
		pixels[i] = 0x33;
		pixels[i+1] = 0x22;
		pixels[i+2] = 0x11;
		pixels[i+3] = 0xff;
	}
	WINDOW_ORDER_INFO info = { .windowId = 111, .notifyIconId = 777,
	                          .fieldFlags = WINDOW_ORDER_STATE_NEW | WINDOW_ORDER_ICON };
	NOTIFY_ICON_STATE_ORDER state = { .icon = { .bpp = 32, .width = 2, .height = 2,
	    .bitsColor = pixels, .cbBitsColor = sizeof(pixels), .bitsMask = mask, .cbBitsMask = sizeof(mask) } };
	CHECK(window.NotifyIconCreate(ctx, &info, &state));
	CHECK(WaitForSingleObject(event, 8000) == WAIT_OBJECT_0);
	xf_tray_dispatch(&xfc);
	CHECK(sent == 2);
	info.fieldFlags = WINDOW_ORDER_CACHED_ICON;
	CHECK(window.NotifyIconUpdate(ctx, &info, &state));
	/* Same icon number on a different owner: resolve solely from the cache. */
	WINDOW_ORDER_INFO second = info;
	second.windowId++;
	second.fieldFlags |= WINDOW_ORDER_STATE_NEW;
	CHECK(window.NotifyIconCreate(ctx, &second, &state));
	info.fieldFlags = WINDOW_ORDER_FIELD_NOTIFY_STATE;
	state.state = 1;
	CHECK(window.NotifyIconUpdate(ctx, &info, &state));
	CHECK(getchar() == 'd');
	CHECK(window.NotifyIconDelete(ctx, &info));
	CHECK(getchar() == 'q');
	xf_tray_free(&xfc);
	xf_tray_free(&xfc);
	CHECK(xf_rail_uninit(&xfc, &rail));
	freerdp_settings_free(ctx->settings);
	CloseHandle(xfc.mutex);
	return 0;
}
