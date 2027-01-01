/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * X11 StatusNotifierItem (freedesktop SNI / KDE StatusNotifierWatcher) support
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

#include "xf_sni.h"

#include <gio/gio.h>
#include <winpr/wlog.h>

#define SNI_LOG "com.freerdp.client.x11.sni"
#include <string.h>

#define SNI_IFACE "org.kde.StatusNotifierItem"
#define SNI_PATH "/StatusNotifierItem"
#define PROPS_IFACE "org.freedesktop.DBus.Properties"
#define WATCHER_NAME "org.kde.StatusNotifierWatcher"
#define WATCHER_PATH "/StatusNotifierWatcher"
#define WATCHER_IFACE "org.kde.StatusNotifierWatcher"

#define SNI_CLICK_QUEUE_CAPACITY 64u
#define SNI_MAX_DIMENSION 256u
#define SNI_MAX_PIXELS (256u * 256u)
#define SNI_RETRY_INTERVAL_MS 2000u
#define SNI_TEARDOWN_WAIT_US 300000

static const gchar sni_introspection_xml[] =
    "<node>"
    " <interface name='org.kde.StatusNotifierItem'>"
    "  <method name='ContextMenu'>"
    "   <arg type='i' name='x' direction='in'/>"
    "   <arg type='i' name='y' direction='in'/>"
    "  </method>"
    "  <method name='Activate'>"
    "   <arg type='i' name='x' direction='in'/>"
    "   <arg type='i' name='y' direction='in'/>"
    "  </method>"
    "  <method name='SecondaryActivate'>"
    "   <arg type='i' name='x' direction='in'/>"
    "   <arg type='i' name='y' direction='in'/>"
    "  </method>"
    "  <method name='Scroll'>"
    "   <arg type='i' name='delta' direction='in'/>"
    "   <arg type='s' name='orientation' direction='in'/>"
    "  </method>"
    "  <signal name='NewTitle'/>"
    "  <signal name='NewIcon'/>"
    "  <signal name='NewAttentionIcon'/>"
    "  <signal name='NewOverlayIcon'/>"
    "  <signal name='NewToolTip'/>"
    "  <signal name='NewStatus'>"
    "   <arg type='s' name='status'/>"
    "  </signal>"
    "  <property name='Category' type='s' access='read'/>"
    "  <property name='Id' type='s' access='read'/>"
    "  <property name='Title' type='s' access='read'/>"
    "  <property name='Status' type='s' access='read'/>"
    "  <property name='WindowId' type='i' access='read'/>"
    "  <property name='IconThemePath' type='s' access='read'/>"
    "  <property name='IconName' type='s' access='read'/>"
    "  <property name='IconPixmap' type='a(iiay)' access='read'/>"
    "  <property name='OverlayIconName' type='s' access='read'/>"
    "  <property name='OverlayIconPixmap' type='a(iiay)' access='read'/>"
    "  <property name='AttentionIconName' type='s' access='read'/>"
    "  <property name='AttentionIconPixmap' type='a(iiay)' access='read'/>"
    "  <property name='AttentionMovieName' type='s' access='read'/>"
    "  <property name='ToolTip' type='(sa(iiay)ss)' access='read'/>"
    "  <property name='ItemIsMenu' type='b' access='read'/>"
    " </interface>"
    " <interface name='org.freedesktop.DBus.Properties'>"
    "  <method name='Get'>"
    "   <arg type='s' name='interface' direction='in'/>"
    "   <arg type='s' name='property' direction='in'/>"
    "   <arg type='v' name='value' direction='out'/>"
    "  </method>"
    "  <method name='GetAll'>"
    "   <arg type='s' name='interface' direction='in'/>"
    "   <arg type='a{sv}' name='properties' direction='out'/>"
    "  </method>"
    "  <method name='Set'>"
    "   <arg type='s' name='interface' direction='in'/>"
    "   <arg type='s' name='property' direction='in'/>"
    "   <arg type='v' name='value' direction='in'/>"
    "  </method>"
    " </interface>"
    "</node>";

typedef struct xf_sni_item xfSniItem;

struct xf_sni_item
{
	xfSni* sni;
	UINT64 key;
	gint refs;
	BOOL dead;
	GDBusConnection* conn;
	guint reg_sni;
	guint reg_props;
	BOOL connecting;
	BOOL registering;
	BOOL watcher_registered;
	BOOL visible;
	UINT32 width;
	UINT32 height;
	UINT32* pixels; /* host order 0xAARRGGBB copy */
	guint64 icon_hash;
	GCancellable* cancellable;
};

typedef enum
{
	SNI_CMD_UPDATE,
	SNI_CMD_REMOVE
} xfSniCmdType;

typedef struct
{
	xfSniCmdType type;
	UINT64 key;
	UINT32 width;
	UINT32 height;
	UINT32* pixels;
	BOOL visible;
	guint64 icon_hash;
} xfSniCmd;

typedef struct
{
	GSource source;
	xfSni* sni;
} xfSniCmdSource;

typedef struct
{
	xfSni* sni;
	xfSniItem* item;
	GDBusConnection* conn;
} xfSniDefer;

struct xf_sni
{
	GMutex lock;
	GQueue cmds;
	UINT64 clicks[SNI_CLICK_QUEUE_CAPACITY];
	guint click_head;
	guint click_tail;
	guint click_count;
	HANDLE event;
	GMainContext* ctx;
	GThread* thread;
	GSource* cmd_source;
	gint stop;
	GCancellable* cancellable;

	/* owned by the worker thread */
	GPtrArray* items;
	GDBusNodeInfo* node;
	GDBusInterfaceInfo* iface_sni;
	GDBusInterfaceInfo* iface_props;
	gchar* bus_address;
	GDBusConnection* mgr_conn;
	BOOL mgr_connecting;
	guint watch_id;
	BOOL watcher_present;
	guint retry_id;
	gint pending;
};

static void sni_schedule_retry(xfSni* sni);
static void sni_ensure_manager(xfSni* sni);
static void item_ensure_connection(xfSni* sni, xfSniItem* item);
static void item_register_with_watcher(xfSni* sni, xfSniItem* item);
static void item_dispose(xfSni* sni, xfSniItem* item);
static void item_conn_failed(xfSni* sni);

static void sni_op_done(xfSni* sni)
{
	if (sni->pending > 0)
		sni->pending--;
}

static void item_ref(xfSniItem* item)
{
	item->refs++;
}

static void item_unref(xfSniItem* item)
{
	if (!item)
		return;
	item->refs--;
	if (item->refs > 0)
		return;
	g_free(item->pixels);
	if (item->cancellable)
		g_object_unref(item->cancellable);
	g_free(item);
}

/* --- main thread -> worker command queue ---------------------------------- */

static void sni_push_click(xfSni* sni, UINT64 key)
{
	g_mutex_lock(&sni->lock);
	if (sni->click_count == SNI_CLICK_QUEUE_CAPACITY)
	{
		/* bounded queue: drop the oldest pending click */
		sni->click_head = (sni->click_head + 1) % SNI_CLICK_QUEUE_CAPACITY;
		sni->click_count--;
	}
	sni->clicks[sni->click_tail] = key;
	sni->click_tail = (sni->click_tail + 1) % SNI_CLICK_QUEUE_CAPACITY;
	sni->click_count++;
	SetEvent(sni->event);
	g_mutex_unlock(&sni->lock);
}

static gboolean cmd_source_prepare(GSource* source, gint* timeout)
{
	xfSniCmdSource* cs = (xfSniCmdSource*)source;
	xfSni* sni = cs->sni;
	*timeout = -1;
	if (g_atomic_int_get(&sni->stop))
		return TRUE;
	g_mutex_lock(&sni->lock);
	const BOOL has = !g_queue_is_empty(&sni->cmds);
	g_mutex_unlock(&sni->lock);
	return has ? TRUE : FALSE;
}

static gboolean cmd_source_check(GSource* source)
{
	gint timeout = -1;
	return cmd_source_prepare(source, &timeout);
}

static void sni_process_cmds(xfSni* sni);

static gboolean cmd_source_dispatch(GSource* source, GSourceFunc callback, gpointer user_data)
{
	xfSniCmdSource* cs = (xfSniCmdSource*)source;
	(void)callback;
	(void)user_data;
	sni_process_cmds(cs->sni);
	return TRUE;
}

static GSourceFuncs cmd_source_funcs = { cmd_source_prepare, cmd_source_check, cmd_source_dispatch,
	                                     NULL, NULL, NULL };

static void sni_enqueue(xfSni* sni, xfSniCmd* cmd)
{
	g_mutex_lock(&sni->lock);
	/* Keys are generation-specific. Only the most recent snapshot matters. */
	for (GList* link = sni->cmds.tail; link; link = link->prev)
	{
		xfSniCmd* pending = link->data;
		if (pending->key == cmd->key)
		{
			g_queue_delete_link(&sni->cmds, link);
			g_free(pending->pixels);
			g_free(pending);
			break;
		}
	}
	g_queue_push_tail(&sni->cmds, cmd);
	g_mutex_unlock(&sni->lock);
	g_main_context_wakeup(sni->ctx);
}

/* --- D-Bus property serialization ----------------------------------------- */

static guint64 sni_icon_hash(UINT32 width, UINT32 height, const UINT32* pixels)
{
	if (!pixels || width == 0 || height == 0)
		return 0;
	guint64 h = 1469598103934665603ull;
	const gsize npix = (gsize)width * (gsize)height;
	for (gsize i = 0; i < npix; i++)
	{
		h ^= (guint64)pixels[i];
		h *= 1099511628211ull;
	}
	h ^= ((guint64)width << 32) | (guint64)height;
	h *= 1099511628211ull;
	return h == 0 ? 1 : h;
}

/**
 * IconPixmap is a(iiay): width, height and ARGB32 pixels in network byte order.
 * Host pixels are 0xAARRGGBB, so the wire byte sequence per pixel is A,R,G,B.
 */
static GVariant* item_pixmap_variant(const xfSniItem* item)
{
	GVariantBuilder b;
	g_variant_builder_init(&b, G_VARIANT_TYPE("a(iiay)"));
	if (item->pixels && item->width > 0 && item->height > 0)
	{
		const gsize npix = (gsize)item->width * (gsize)item->height;
		guint8* be = g_try_malloc_n(npix, 4);
		if (be)
		{
			for (gsize i = 0; i < npix; i++)
			{
				const UINT32 p = item->pixels[i];
				guint8* d = be + (i * 4);
				d[0] = (guint8)((p >> 24) & 0xFFu); /* A */
				d[1] = (guint8)((p >> 16) & 0xFFu); /* R */
				d[2] = (guint8)((p >> 8) & 0xFFu);  /* G */
				d[3] = (guint8)(p & 0xFFu);         /* B */
			}
			GVariant* data = g_variant_new_fixed_array(G_VARIANT_TYPE_BYTE, be, npix * 4, 1);
			g_free(be);
			g_variant_builder_add(&b, "(ii@ay)", (gint)item->width, (gint)item->height, data);
		}
	}
	return g_variant_builder_end(&b);
}

static GVariant* item_empty_pixmap_variant(void)
{
	GVariantBuilder b;
	g_variant_builder_init(&b, G_VARIANT_TYPE("a(iiay)"));
	return g_variant_builder_end(&b);
}

static GVariant* item_prop_variant(xfSniItem* item, const gchar* name)
{
	if (g_strcmp0(name, "Category") == 0)
		return g_variant_new_string("ApplicationStatus");
	if ((item->key & XF_SNI_LOCAL_BIT) && (g_strcmp0(name, "Id") == 0))
		return g_variant_new_string("railplus-wecom-restore");
	if (g_strcmp0(name, "Id") == 0)
		return g_variant_new_take_string(g_strdup_printf("railplus-%" G_GUINT64_FORMAT,
		                                                 (guint64)item->key));
	if (g_strcmp0(name, "Title") == 0)
		return g_variant_new_string((item->key & XF_SNI_LOCAL_BIT) ? "企业微信（本地恢复）" : "RemoteApp");
	if (g_strcmp0(name, "Status") == 0)
		return g_variant_new_string(item->visible ? "Active" : "Passive");
	if (g_strcmp0(name, "WindowId") == 0)
		return g_variant_new_int32(0);
	if (g_strcmp0(name, "IconThemePath") == 0)
		return g_variant_new_string("");
	if (g_strcmp0(name, "IconName") == 0)
		return g_variant_new_string("");
	if (g_strcmp0(name, "IconPixmap") == 0)
		return item_pixmap_variant(item);
	if (g_strcmp0(name, "OverlayIconName") == 0)
		return g_variant_new_string("");
	if (g_strcmp0(name, "OverlayIconPixmap") == 0)
		return item_empty_pixmap_variant();
	if (g_strcmp0(name, "AttentionIconName") == 0)
		return g_variant_new_string("");
	if (g_strcmp0(name, "AttentionIconPixmap") == 0)
		return item_empty_pixmap_variant();
	if (g_strcmp0(name, "AttentionMovieName") == 0)
		return g_variant_new_string("");
	if (g_strcmp0(name, "ToolTip") == 0)
		return g_variant_new("(s@a(iiay)ss)", "", item_empty_pixmap_variant(),
		                     (item->key & XF_SNI_LOCAL_BIT) ? "企业微信（本地恢复）" : "", "");
	if (g_strcmp0(name, "ItemIsMenu") == 0)
		return g_variant_new_boolean(FALSE);
	return NULL;
}

static const gchar* const sni_property_names[] = {
	"Category",           "Id",
	"Title",              "Status",
	"WindowId",           "IconThemePath",
	"IconName",           "IconPixmap",
	"OverlayIconName",    "OverlayIconPixmap",
	"AttentionIconName",  "AttentionIconPixmap",
	"AttentionMovieName", "ToolTip",
	"ItemIsMenu"
};

static void item_emit(xfSniItem* item, const gchar* signal, GVariant* params)
{
	if (!item->conn)
	{
		if (params && g_variant_is_floating(params))
			g_variant_unref(g_variant_ref_sink(params));
		return;
	}
	g_dbus_connection_emit_signal(item->conn, NULL, SNI_PATH, SNI_IFACE, signal, params, NULL);
}

static void item_emit_status(xfSniItem* item)
{
	item_emit(item, "NewStatus", g_variant_new("(s)", item->visible ? "Active" : "Passive"));
}

/* --- D-Bus method handlers ------------------------------------------------ */

static void sni_method_call(GDBusConnection* conn, const gchar* sender, const gchar* object_path,
                            const gchar* interface_name, const gchar* method_name,
                            GVariant* parameters, GDBusMethodInvocation* invocation,
                            gpointer user_data)
{
	xfSniItem* item = user_data;
	(void)conn;
	(void)sender;
	(void)object_path;
	(void)interface_name;
	(void)parameters;
	if (!item || item->dead)
	{
		g_dbus_method_invocation_return_error_literal(invocation, G_DBUS_ERROR, G_DBUS_ERROR_FAILED,
		                                              "Item is no longer available");
		return;
	}
	if (g_strcmp0(method_name, "Activate") == 0)
	{
		g_dbus_method_invocation_return_value(invocation, NULL);
		sni_push_click(item->sni, item->key);
		return;
	}
	if (g_strcmp0(method_name, "SecondaryActivate") == 0 ||
	    g_strcmp0(method_name, "ContextMenu") == 0 || g_strcmp0(method_name, "Scroll") == 0)
	{
		g_dbus_method_invocation_return_value(invocation, NULL);
		return;
	}
	g_dbus_method_invocation_return_error_literal(invocation, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_METHOD,
	                                              "Unknown method");
}

static void props_method_call(GDBusConnection* conn, const gchar* sender, const gchar* object_path,
                              const gchar* interface_name, const gchar* method_name,
                              GVariant* parameters, GDBusMethodInvocation* invocation,
                              gpointer user_data)
{
	xfSniItem* item = user_data;
	(void)conn;
	(void)sender;
	(void)object_path;
	(void)interface_name;
	if (!item || item->dead)
	{
		g_dbus_method_invocation_return_error_literal(invocation, G_DBUS_ERROR, G_DBUS_ERROR_FAILED,
		                                              "Item is no longer available");
		return;
	}
	if (g_strcmp0(method_name, "Get") == 0)
	{
		const gchar* iface = NULL;
		const gchar* prop = NULL;
		g_variant_get(parameters, "(&s&s)", &iface, &prop);
		if (g_strcmp0(iface, SNI_IFACE) != 0)
		{
			g_dbus_method_invocation_return_error_literal(invocation, G_DBUS_ERROR,
			                                              G_DBUS_ERROR_UNKNOWN_INTERFACE,
			                                              "Unknown interface");
			return;
		}
		GVariant* value = item_prop_variant(item, prop);
		if (!value)
		{
			g_dbus_method_invocation_return_error_literal(invocation, G_DBUS_ERROR,
			                                              G_DBUS_ERROR_UNKNOWN_PROPERTY,
			                                              "Unknown property");
			return;
		}
		g_dbus_method_invocation_return_value(invocation, g_variant_new("(v)", value));
		return;
	}
	if (g_strcmp0(method_name, "GetAll") == 0)
	{
		const gchar* iface = NULL;
		g_variant_get(parameters, "(&s)", &iface);
		GVariantBuilder b;
		g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
		if (iface == NULL || iface[0] == '\0' || g_strcmp0(iface, SNI_IFACE) == 0)
		{
			for (gsize i = 0; i < G_N_ELEMENTS(sni_property_names); i++)
			{
				GVariant* value = item_prop_variant(item, sni_property_names[i]);
				if (value)
					g_variant_builder_add(&b, "{sv}", sni_property_names[i], value);
			}
		}
		g_dbus_method_invocation_return_value(invocation, g_variant_new("(a{sv})", &b));
		return;
	}
	if (g_strcmp0(method_name, "Set") == 0)
	{
		g_dbus_method_invocation_return_error_literal(invocation, G_DBUS_ERROR,
		                                              G_DBUS_ERROR_PROPERTY_READ_ONLY,
		                                              "Properties are read-only");
		return;
	}
	g_dbus_method_invocation_return_error_literal(invocation, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_METHOD,
	                                              "Unknown method");
}

static const GDBusInterfaceVTable sni_vtable = { sni_method_call, NULL, NULL, { 0 } };
static const GDBusInterfaceVTable props_vtable = { props_method_call, NULL, NULL, { 0 } };

/* --- connection lifetime -------------------------------------------------- */

static void conn_close_done(GObject* src, GAsyncResult* res, gpointer user_data)
{
	xfSni* sni = user_data;
	GError* err = NULL;
	if (!g_dbus_connection_close_finish(G_DBUS_CONNECTION(src), res, &err))
		g_clear_error(&err);
	sni_op_done(sni);
}

/* An activation may immediately destroy its own window. Drain outstanding
 * replies before closing that item's bus name, without blocking the worker. */
static void item_flushed(GObject* src, GAsyncResult* res, gpointer user_data)
{
	GDBusConnection* conn = G_DBUS_CONNECTION(src);
	GError* err = NULL;
	if (!g_dbus_connection_flush_finish(conn, res, &err))
		g_clear_error(&err);
	g_dbus_connection_close(conn, NULL, conn_close_done, user_data);
}

static void item_detach_conn(xfSni* sni, xfSniItem* item, gboolean do_close)
{
	GDBusConnection* conn = item->conn;
	item->watcher_registered = FALSE;
	item->registering = FALSE;
	if (!conn)
		return;
	item->conn = NULL;
	if (item->reg_sni)
	{
		g_dbus_connection_unregister_object(conn, item->reg_sni);
		item->reg_sni = 0;
	}
	if (item->reg_props)
	{
		g_dbus_connection_unregister_object(conn, item->reg_props);
		item->reg_props = 0;
	}
	g_signal_handlers_disconnect_by_data(conn, item);
	if (do_close)
	{
		sni->pending++;
		g_dbus_connection_flush(conn, NULL, item_flushed, sni);
	}
	g_object_unref(conn);
}

static void item_dispose(xfSni* sni, xfSniItem* item)
{
	if (!item || item->dead)
		return;
	item->dead = TRUE;
	if (item->cancellable)
		g_cancellable_cancel(item->cancellable);
	item_detach_conn(sni, item, TRUE);
	g_ptr_array_remove(sni->items, item);
	item_unref(item);
}

static gboolean item_closed_idle(gpointer data)
{
	xfSniDefer* d = data;
	xfSni* sni = d->sni;
	xfSniItem* item = d->item;
	if (item && !item->dead && item->conn == d->conn)
		item_detach_conn(sni, item, FALSE);
	if (item)
		item_unref(item);
	if (!g_atomic_int_get(&sni->stop))
		sni_schedule_retry(sni);
	g_free(d);
	return G_SOURCE_REMOVE;
}

static void item_closed_cb(GDBusConnection* conn, gboolean remote_peer_vanished, GError* error,
                           gpointer user_data)
{
	xfSniItem* item = user_data;
	xfSni* sni = item->sni;
	(void)remote_peer_vanished;
	(void)error;
	if (g_atomic_int_get(&sni->stop))
		return;
	xfSniDefer* d = g_new0(xfSniDefer, 1);
	d->sni = sni;
	d->item = item;
	d->conn = conn;
	item_ref(item);
	GSource* src = g_idle_source_new();
	g_source_set_callback(src, item_closed_idle, d, NULL);
	g_source_attach(src, sni->ctx);
	g_source_unref(src);
}

static void item_register_done_cb(GObject* src, GAsyncResult* res, gpointer user_data)
{
	xfSniItem* item = user_data;
	xfSni* sni = item->sni;
	GError* err = NULL;
	GVariant* ret = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, &err);
	item->registering = FALSE;
	sni_op_done(sni);
	if (ret)
	{
		item->watcher_registered = TRUE;
		WLog_INFO(SNI_LOG, "tray: Watcher registered item=%" G_GUINT64_FORMAT,
		          (guint64)item->key);
		g_variant_unref(ret);
	}
	else
	{
		item->watcher_registered = FALSE;
		const gboolean cancelled = g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED);
		if (!cancelled)
		{
			WLog_WARN(SNI_LOG, "tray: Watcher registration failed item=%" G_GUINT64_FORMAT
			          " code=%d", (guint64)item->key, err ? err->code : -1);
			item_conn_failed(sni);
		}
		g_clear_error(&err);
	}
	item_unref(item);
}

static void item_register_with_watcher(xfSni* sni, xfSniItem* item)
{
	if (!sni->watcher_present || item->dead || !item->conn || item->registering ||
	    item->watcher_registered || g_atomic_int_get(&sni->stop))
		return;
	const gchar* unique = g_dbus_connection_get_unique_name(item->conn);
	if (!unique)
		return;
	item->registering = TRUE;
	sni->pending++;
	item_ref(item);
	g_dbus_connection_call(item->conn, WATCHER_NAME, WATCHER_PATH, WATCHER_IFACE,
	                       "RegisterStatusNotifierItem", g_variant_new("(s)", unique), NULL,
	                       G_DBUS_CALL_FLAGS_NONE, -1, item->cancellable, item_register_done_cb,
	                       item);
}

static void item_conn_failed(xfSni* sni)
{
	if (!g_atomic_int_get(&sni->stop))
		sni_schedule_retry(sni);
}

static GDBusInterfaceInfo* sni_find_iface(GDBusNodeInfo* node, const gchar* name)
{
	if (!node)
		return NULL;
	for (gsize i = 0; node->interfaces && node->interfaces[i]; i++)
	{
		if (g_strcmp0(node->interfaces[i]->name, name) == 0)
			return node->interfaces[i];
	}
	return NULL;
}

static gboolean item_attach_conn(xfSni* sni, xfSniItem* item, GDBusConnection* conn)
{
	for (gsize i = 0; i < sni->items->len; i++)
	{
		xfSniItem* other = g_ptr_array_index(sni->items, i);
		if (other != item && other->conn == conn)
			return FALSE;
	}
	item->conn = conn;
	g_object_ref(conn);
	g_signal_connect(conn, "closed", G_CALLBACK(item_closed_cb), item);
	GError* err = NULL;
	item->reg_sni = g_dbus_connection_register_object(conn, SNI_PATH, sni->iface_sni, &sni_vtable,
	                                                  item, NULL, &err);
	if (item->reg_sni == 0)
	{
		g_clear_error(&err);
		item_detach_conn(sni, item, FALSE);
		return FALSE;
	}
	item->reg_props = g_dbus_connection_register_object(
	    conn, SNI_PATH, sni->iface_props, &props_vtable, item, NULL, &err);
	if (item->reg_props == 0)
	{
		g_clear_error(&err);
		item_detach_conn(sni, item, FALSE);
		return FALSE;
	}
	return TRUE;
}

static void item_conn_ready_cb(GObject* src, GAsyncResult* res, gpointer user_data)
{
	xfSniItem* item = user_data;
	xfSni* sni = item->sni;
	GError* err = NULL;
	GDBusConnection* conn =
	    g_dbus_connection_new_for_address_finish(res, &err);
	item->connecting = FALSE;
	sni_op_done(sni);
	if (!conn)
	{
		const gboolean cancelled = g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED);
		g_clear_error(&err);
		if (!cancelled && !item->dead)
			item_conn_failed(sni);
		item_unref(item);
		return;
	}
	if (item->dead || g_atomic_int_get(&sni->stop) || !sni->iface_sni || !sni->iface_props)
	{
		g_dbus_connection_close(conn, NULL, NULL, NULL);
		g_object_unref(conn);
		item_unref(item);
		return;
	}
	g_dbus_connection_set_exit_on_close(conn, FALSE);
	if (!item_attach_conn(sni, item, conn))
	{
		sni->pending++;
		g_dbus_connection_close(conn, NULL, conn_close_done, sni);
		g_object_unref(conn);
		item_conn_failed(sni);
		item_unref(item);
		return;
	}
	g_object_unref(conn); /* item holds its own reference */
	if (item->cancellable && !g_cancellable_is_cancelled(item->cancellable))
	{
		if (sni->watcher_present)
			item_register_with_watcher(sni, item);
	}
	item_unref(item);
}

static void item_ensure_connection(xfSni* sni, xfSniItem* item)
{
	if (!item || item->dead || item->conn || item->connecting || !sni->bus_address ||
	    g_atomic_int_get(&sni->stop))
		return;
	item->connecting = TRUE;
	sni->pending++;
	item_ref(item);
	const GDBusConnectionFlags flags = G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
	                                   G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION;
	g_dbus_connection_new_for_address(sni->bus_address, flags, NULL, item->cancellable,
	                                  item_conn_ready_cb, item);
}

/* --- watcher handling ----------------------------------------------------- */

static void watcher_appeared_cb(GDBusConnection* conn, const gchar* name, const gchar* name_owner,
                                gpointer user_data)
{
	xfSni* sni = user_data;
	(void)conn;
	(void)name;
	(void)name_owner;
	sni->watcher_present = TRUE;
	WLog_INFO(SNI_LOG, "tray: StatusNotifierWatcher available");
	for (guint i = 0; i < sni->items->len; i++)
	{
		xfSniItem* item = g_ptr_array_index(sni->items, i);
		if (item->dead)
			continue;
		if (!item->conn)
			item_ensure_connection(sni, item);
		else
			item_register_with_watcher(sni, item);
	}
}

static void watcher_vanished_cb(GDBusConnection* conn, const gchar* name, gpointer user_data)
{
	xfSni* sni = user_data;
	(void)conn;
	(void)name;
	sni->watcher_present = FALSE;
	for (guint i = 0; i < sni->items->len; i++)
	{
		xfSniItem* item = g_ptr_array_index(sni->items, i);
		item->watcher_registered = FALSE;
	}
}

static gboolean mgr_closed_idle(gpointer data)
{
	xfSniDefer* d = data;
	xfSni* sni = d->sni;
	if (sni->watch_id)
	{
		g_bus_unwatch_name(sni->watch_id);
		sni->watch_id = 0;
	}
	sni->watcher_present = FALSE;
	for (guint i = 0; i < sni->items->len; i++)
	{
		xfSniItem* item = g_ptr_array_index(sni->items, i);
		item->watcher_registered = FALSE;
	}
	g_signal_handlers_disconnect_by_data(d->conn, sni);
	g_dbus_connection_close(d->conn, NULL, NULL, NULL);
	g_object_unref(d->conn);
	if (!g_atomic_int_get(&sni->stop))
		sni_schedule_retry(sni);
	g_free(d);
	return G_SOURCE_REMOVE;
}

static void mgr_closed_cb(GDBusConnection* conn, gboolean remote_peer_vanished, GError* error,
                          gpointer user_data)
{
	xfSni* sni = user_data;
	(void)remote_peer_vanished;
	(void)error;
	if (g_atomic_int_get(&sni->stop))
		return;
	if (sni->mgr_conn != conn)
		return;
	sni->mgr_conn = NULL;
	xfSniDefer* d = g_new0(xfSniDefer, 1);
	d->sni = sni;
	d->conn = conn;
	GSource* src = g_idle_source_new();
	g_source_set_callback(src, mgr_closed_idle, d, NULL);
	g_source_attach(src, sni->ctx);
	g_source_unref(src);
}

static void mgr_conn_ready_cb(GObject* src, GAsyncResult* res, gpointer user_data)
{
	xfSni* sni = user_data;
	GError* err = NULL;
	GDBusConnection* conn =
	    g_dbus_connection_new_for_address_finish(res, &err);
	sni->mgr_connecting = FALSE;
	sni_op_done(sni);
	if (!conn)
	{
		const gboolean cancelled = g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED);
		g_clear_error(&err);
		if (!cancelled && !g_atomic_int_get(&sni->stop))
			sni_schedule_retry(sni);
		return;
	}
	if (g_atomic_int_get(&sni->stop))
	{
		g_dbus_connection_close(conn, NULL, NULL, NULL);
		g_object_unref(conn);
		return;
	}
	g_dbus_connection_set_exit_on_close(conn, FALSE);
	sni->mgr_conn = conn;
	g_signal_connect(conn, "closed", G_CALLBACK(mgr_closed_cb), sni);
	sni->watch_id = g_bus_watch_name_on_connection(
	    conn, WATCHER_NAME, G_BUS_NAME_WATCHER_FLAGS_NONE, watcher_appeared_cb,
	    watcher_vanished_cb, sni, NULL);
	for (guint i = 0; i < sni->items->len; i++)
		item_ensure_connection(sni, g_ptr_array_index(sni->items, i));
}

static void sni_ensure_manager(xfSni* sni)
{
	if (sni->mgr_conn || sni->mgr_connecting || g_atomic_int_get(&sni->stop))
		return;
	if (!sni->bus_address)
	{
		GError* err = NULL;
		gchar* addr = g_dbus_address_get_for_bus_sync(G_BUS_TYPE_SESSION, sni->cancellable, &err);
		if (!addr)
		{
			const gboolean cancelled = g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED);
			g_clear_error(&err);
			if (!cancelled)
				sni_schedule_retry(sni);
			return;
		}
		sni->bus_address = addr;
	}
	sni->mgr_connecting = TRUE;
	sni->pending++;
	const GDBusConnectionFlags flags = G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
	                                   G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION;
	g_dbus_connection_new_for_address(sni->bus_address, flags, NULL, sni->cancellable,
	                                  mgr_conn_ready_cb, sni);
}

static gboolean sni_retry_cb(gpointer data)
{
	xfSni* sni = data;
	sni->retry_id = 0;
	if (g_atomic_int_get(&sni->stop))
		return G_SOURCE_REMOVE;
	sni_ensure_manager(sni);
	for (guint i = 0; i < sni->items->len; i++)
	{
		xfSniItem* item = g_ptr_array_index(sni->items, i);
		if (item->dead)
			continue;
		item_ensure_connection(sni, item);
		if (sni->watcher_present && item->conn && !item->watcher_registered)
			item_register_with_watcher(sni, item);
	}
	return G_SOURCE_REMOVE;
}

static void sni_schedule_retry(xfSni* sni)
{
	if (sni->retry_id || g_atomic_int_get(&sni->stop))
		return;
	GSource* src = g_timeout_source_new(SNI_RETRY_INTERVAL_MS);
	g_source_set_callback(src, sni_retry_cb, sni, NULL);
	sni->retry_id = g_source_attach(src, sni->ctx);
	g_source_unref(src);
}

/* --- worker command processing -------------------------------------------- */

static xfSniItem* sni_item_find(xfSni* sni, UINT64 key)
{
	for (guint i = 0; i < sni->items->len; i++)
	{
		xfSniItem* item = g_ptr_array_index(sni->items, i);
		if (!item->dead && item->key == key)
			return item;
	}
	return NULL;
}

static xfSniItem* sni_item_new(xfSni* sni, UINT64 key)
{
	xfSniItem* item = g_new0(xfSniItem, 1);
	item->sni = sni;
	item->key = key;
	item->refs = 1;
	item->cancellable = g_cancellable_new();
	g_ptr_array_add(sni->items, item);
	item_ensure_connection(sni, item);
	return item;
}

static void item_apply_update(xfSni* sni, xfSniItem* item, xfSniCmd* cmd)
{
	const BOOL was_visible = item->visible;
	const gboolean icon_changed = (item->icon_hash != cmd->icon_hash) ||
	                              ((item->pixels != NULL) != (cmd->pixels != NULL));
	g_free(item->pixels);
	item->pixels = cmd->pixels;
	cmd->pixels = NULL;
	item->width = cmd->width;
	item->height = cmd->height;
	item->icon_hash = cmd->icon_hash;
	item->visible = cmd->visible ? TRUE : FALSE;
	if (!item->pixels)
	{
		item->width = 0;
		item->height = 0;
	}
	if (item->conn)
	{
		if (item->visible != was_visible)
			item_emit_status(item);
		if (icon_changed)
			item_emit(item, "NewIcon", NULL);
	}
	(void)sni;
}

static void sni_process_cmds(xfSni* sni)
{
	if (g_atomic_int_get(&sni->stop))
		return;
	for (unsigned i = 0; i < 32; i++)
	{
		g_mutex_lock(&sni->lock);
		xfSniCmd* cmd = g_queue_pop_head(&sni->cmds);
		g_mutex_unlock(&sni->lock);
		if (!cmd)
			break;
		if (cmd->type == SNI_CMD_UPDATE)
		{
			xfSniItem* item = sni_item_find(sni, cmd->key);
			if (!item)
				item = sni_item_new(sni, cmd->key);
			if (item)
				item_apply_update(sni, item, cmd);
		}
		else if (cmd->type == SNI_CMD_REMOVE)
		{
			xfSniItem* item = sni_item_find(sni, cmd->key);
			if (item)
				item_dispose(sni, item);
		}
		g_free(cmd->pixels);
		g_free(cmd);
	}
}

static void sni_worker_cleanup(xfSni* sni)
{
	if (sni->retry_id)
	{
		GSource* retry = g_main_context_find_source_by_id(sni->ctx, sni->retry_id);
		if (retry)
			g_source_destroy(retry);
		sni->retry_id = 0;
	}
	if (sni->watch_id)
	{
		g_bus_unwatch_name(sni->watch_id);
		sni->watch_id = 0;
	}
	while (sni->items->len > 0)
		item_dispose(sni, g_ptr_array_index(sni->items, 0));
	if (sni->mgr_conn)
	{
		GDBusConnection* conn = sni->mgr_conn;
		sni->mgr_conn = NULL;
		g_signal_handlers_disconnect_by_data(conn, sni);
		sni->pending++;
		g_dbus_connection_close(conn, NULL, conn_close_done, sni);
		g_object_unref(conn);
	}
	/* let cancel/close callbacks run so pending operations release their refs */
	const gint64 deadline = g_get_monotonic_time() + SNI_TEARDOWN_WAIT_US;
	while (sni->pending > 0 && g_get_monotonic_time() < deadline)
	{
		g_main_context_iteration(sni->ctx, FALSE);
		if (sni->pending > 0)
			g_usleep(1000);
	}
	for (int i = 0; i < 8; i++)
		g_main_context_iteration(sni->ctx, FALSE);
	g_clear_pointer(&sni->bus_address, g_free);
	g_clear_pointer(&sni->node, g_dbus_node_info_unref);
	sni->iface_sni = NULL;
	sni->iface_props = NULL;
}

static gpointer sni_worker(gpointer data)
{
	xfSni* sni = data;
	g_main_context_push_thread_default(sni->ctx);
	sni->node = g_dbus_node_info_new_for_xml(sni_introspection_xml, NULL);
	if (sni->node)
	{
		sni->iface_sni = sni_find_iface(sni->node, SNI_IFACE);
		sni->iface_props = sni_find_iface(sni->node, PROPS_IFACE);
	}
	sni_ensure_manager(sni);
	while (!g_atomic_int_get(&sni->stop))
		g_main_context_iteration(sni->ctx, TRUE);
	g_source_destroy(sni->cmd_source);
	sni_worker_cleanup(sni);
	g_main_context_pop_thread_default(sni->ctx);
	return NULL;
}

/* --- public API ----------------------------------------------------------- */

xfSni* xf_sni_new(void)
{
	xfSni* sni = g_try_new0(xfSni, 1);
	if (!sni)
		return NULL;
	g_mutex_init(&sni->lock);
	g_queue_init(&sni->cmds);
	sni->event = CreateEvent(NULL, FALSE, FALSE, NULL);
	if (!sni->event)
	{
		g_mutex_clear(&sni->lock);
		g_free(sni);
		return NULL;
	}
	sni->ctx = g_main_context_new();
	sni->cancellable = g_cancellable_new();
	sni->items = g_ptr_array_new();
	if (!sni->ctx || !sni->cancellable || !sni->items)
	{
		if (sni->items)
			g_ptr_array_free(sni->items, TRUE);
		if (sni->cancellable)
			g_object_unref(sni->cancellable);
		if (sni->ctx)
			g_main_context_unref(sni->ctx);
		CloseHandle(sni->event);
		g_mutex_clear(&sni->lock);
		g_free(sni);
		return NULL;
	}
	GSource* cmd_source = g_source_new(&cmd_source_funcs, sizeof(xfSniCmdSource));
	if (!cmd_source)
	{
		g_ptr_array_free(sni->items, TRUE);
		g_object_unref(sni->cancellable);
		g_main_context_unref(sni->ctx);
		CloseHandle(sni->event);
		g_mutex_clear(&sni->lock);
		g_free(sni);
		return NULL;
	}
	((xfSniCmdSource*)cmd_source)->sni = sni;
	g_source_attach(cmd_source, sni->ctx);
	sni->cmd_source = cmd_source;
	GError* err = NULL;
	sni->thread = g_thread_try_new("xf-sni", sni_worker, sni, &err);
	if (!sni->thread)
	{
		g_clear_error(&err);
		g_source_destroy(sni->cmd_source);
		g_source_unref(sni->cmd_source);
		sni->cmd_source = NULL;
		g_ptr_array_free(sni->items, TRUE);
		g_object_unref(sni->cancellable);
		g_main_context_unref(sni->ctx);
		CloseHandle(sni->event);
		g_mutex_clear(&sni->lock);
		g_free(sni);
		return NULL;
	}
	return sni;
}

void xf_sni_free(xfSni* sni)
{
	if (!sni)
		return;
	g_atomic_int_set(&sni->stop, 1);
	if (sni->cancellable)
		g_cancellable_cancel(sni->cancellable);
	g_main_context_wakeup(sni->ctx);
	if (sni->thread)
	{
		g_thread_join(sni->thread);
		sni->thread = NULL;
	}
	g_mutex_lock(&sni->lock);
	while (!g_queue_is_empty(&sni->cmds))
	{
		xfSniCmd* cmd = g_queue_pop_head(&sni->cmds);
		g_free(cmd->pixels);
		g_free(cmd);
	}
	g_mutex_unlock(&sni->lock);
	if (sni->cmd_source)
	{
		g_source_destroy(sni->cmd_source);
		g_source_unref(sni->cmd_source);
		sni->cmd_source = NULL;
	}
	g_ptr_array_free(sni->items, TRUE);
	g_object_unref(sni->cancellable);
	g_main_context_unref(sni->ctx);
	CloseHandle(sni->event);
	g_mutex_clear(&sni->lock);
	g_free(sni);
}

void xf_sni_update(xfSni* sni, UINT64 key, UINT32 width, UINT32 height, const UINT32* argb,
                   BOOL visible)
{
	if (!sni)
		return;
	xfSniCmd* cmd = g_try_new0(xfSniCmd, 1);
	if (!cmd)
		return;
	cmd->type = SNI_CMD_UPDATE;
	cmd->key = key;
	cmd->visible = visible ? TRUE : FALSE;
	if (argb && width > 0 && height > 0 && width <= SNI_MAX_DIMENSION &&
	    height <= SNI_MAX_DIMENSION && (guint64)width * (guint64)height <= SNI_MAX_PIXELS)
	{
		const gsize npix = (gsize)width * (gsize)height;
		UINT32* copy = g_try_malloc_n(npix, sizeof(UINT32));
		if (copy)
		{
			memcpy(copy, argb, npix * sizeof(UINT32));
			cmd->pixels = copy;
			cmd->width = width;
			cmd->height = height;
			cmd->icon_hash = sni_icon_hash(width, height, copy);
		}
	}
	sni_enqueue(sni, cmd);
}

void xf_sni_remove(xfSni* sni, UINT64 key)
{
	if (!sni)
		return;
	xfSniCmd* cmd = g_try_new0(xfSniCmd, 1);
	if (!cmd)
		return;
	cmd->type = SNI_CMD_REMOVE;
	cmd->key = key;
	sni_enqueue(sni, cmd);
}

HANDLE xf_sni_event(xfSni* sni)
{
	return sni ? sni->event : NULL;
}

BOOL xf_sni_pop(xfSni* sni, UINT64* key)
{
	if (!sni || !key)
		return FALSE;
	g_mutex_lock(&sni->lock);
	if (sni->click_count == 0)
	{
		g_mutex_unlock(&sni->lock);
		return FALSE;
	}
	*key = sni->clicks[sni->click_head];
	sni->click_head = (sni->click_head + 1) % SNI_CLICK_QUEUE_CAPACITY;
	sni->click_count--;
	if (sni->click_count == 0)
		ResetEvent(sni->event);
	g_mutex_unlock(&sni->lock);
	return TRUE;
}
