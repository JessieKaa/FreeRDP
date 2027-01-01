/* Exercise real X11 notification callbacks without a display or a network connection. */
#include <stdio.h>
#include <freerdp/config.h>
#include <freerdp/update.h>
#include <winpr/synch.h>
#include "xfreerdp.h"
#include "xf_rail_window_icons.h"

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "Failed: %s\n", #expr); return 1; } } while (0)

static UINT sent;
static UINT restored;

static UINT restore(RailClientContext* rail, const RAIL_SYSCOMMAND_ORDER* order)
{
	(void)rail;
	if (order->windowId != 888 || order->command != SC_RESTORE || restored++)
		abort();
	return 0;
}
static UINT receive(RailClientContext* rail, const RAIL_NOTIFY_EVENT_ORDER* order)
{
	(void)rail;
	if (order->windowId != 111 || order->notifyIconId != 777 || sent > 1 ||
	    order->message != (sent ? WM_LBUTTONUP : WM_LBUTTONDOWN))
		abort();
	sent++;
	return 0;
}

static int test_shadow(void)
{
	/* Keep the simulated windows hidden: only the suppression decision is exercised. */
	xfContext xfc = { 0 };
	xfc.railWindows = HashTable_New(TRUE);
	CHECK(xfc.railWindows);
	xfAppWindow mainWindow = { .windowId = 1, .windowStyleKnown = TRUE, .title = "企业微信",
	                           .dwStyle = WS_POPUP, .dwExStyle = WS_EX_LAYERED,
	                           .x = 471, .y = 167, .width = 986, .height = 690 };
	xfAppWindow shadow = { .windowId = 2, .windowStyleKnown = TRUE, .override_redirect = TRUE,
	                       .dwExStyle = WS_EX_NOACTIVATE, .x = 453, .y = 149,
	                       .width = 1022, .height = 726 };
	xfAppWindow candidate = shadow;
	candidate.windowId = 3;
	candidate.width = 580;
	candidate.height = 45;
	CHECK(HashTable_Insert(xfc.railWindows, &mainWindow.windowId, &mainWindow));
	CHECK(HashTable_Insert(xfc.railWindows, &shadow.windowId, &shadow));
	CHECK(HashTable_Insert(xfc.railWindows, &candidate.windowId, &candidate));
	xf_Shadow_Reevaluate(&xfc);
	CHECK(shadow.shadowSuppressed && !candidate.shadowSuppressed && !mainWindow.shadowSuppressed);
	mainWindow.x++;
	xf_Shadow_Reevaluate(&xfc);
	CHECK(!shadow.shadowSuppressed);
	mainWindow.x--;
	xfAppWindow other = mainWindow;
	other.windowId = 4;
	CHECK(HashTable_Insert(xfc.railWindows, &other.windowId, &other));
	xf_Shadow_Reevaluate(&xfc);
	CHECK(!shadow.shadowSuppressed);
	HashTable_Free(xfc.railWindows);
	return 0;
}

int main(void)
{
	CHECK(test_shadow() == 0);
	rdpWindowUpdate window = { 0 };
	rdpUpdate update = { .window = &window };
	RailClientContext rail = { .ClientNotifyEvent = receive, .ClientSystemCommand = restore };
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
	/* A local restore action must survive an unrelated remote delete. */
	xfAppWindow target = { .xfc = &xfc, .windowId = 888, .title = "企业微信",
	                       .rail_state = WINDOW_SHOW_MINIMIZED, .minimized = TRUE };
	HashTable_ValueObject(xfc.railWindows)->fnObjectFree = NULL;
	CHECK(HashTable_Insert(xfc.railWindows, &target.windowId, &target));
	const long large[] = { 2, 2, 0xff445566, 0xff445566, 0xff445566, 0xff445566 };
	const long small[] = { 1, 1, 0xff123456 };
	CHECK(xf_rail_window_icons_update(&target.windowIcons, large, 6, NULL));
	CHECK(xf_rail_window_icons_update(&target.windowIcons, small, 3, NULL));
	xf_tray_update_restore(&xfc, &target);
	CHECK(WaitForSingleObject(event, 8000) == WAIT_OBJECT_0);
	xf_tray_dispatch(&xfc);
	CHECK(restored == 1 && sent == 2);
	CHECK(window.NotifyIconDelete(ctx, &second));
	CHECK(WaitForSingleObject(event, 8000) == WAIT_OBJECT_0);
	CHECK(xf_rail_del_window(&xfc, target.windowId));
	xf_tray_dispatch(&xfc);
	CHECK(restored == 1 && sent == 2);
	xf_rail_window_icons_free(target.windowIcons);
	/* Leave a registered remote item alive until channel teardown. */
	CHECK(window.NotifyIconCreate(ctx, &second, &state));
	CHECK(getchar() == 'q');
	xf_tray_free(&xfc);
	xf_tray_free(&xfc);
	CHECK(xf_rail_uninit(&xfc, &rail));
	freerdp_settings_free(ctx->settings);
	CloseHandle(xfc.mutex);
	return 0;
}
