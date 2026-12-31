/*
 * Generic Wayland -> GNOME Mutter D-Bus Bridge (C implementation)
 * Bridges org.gnome.Mutter.{DisplayConfig,RemoteDesktop,ScreenCast}
 * to standard Wayland (wl_output + xdg-output) and XDG Desktop Portal.
 */

#define _GNU_SOURCE
#include <errno.h>
#include <gio/gio.h>
#include <glib-unix.h>
#include <glib.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

#include "keymap.h"
#include "xdg-output-client-protocol.h"

#define PORTAL_BUS "org.freedesktop.portal.Desktop"
#define PORTAL_PATH "/org/freedesktop/portal/desktop"
#define PORTAL_RD_IFACE "org.freedesktop.portal.RemoteDesktop"
#define PORTAL_SC_IFACE "org.freedesktop.portal.ScreenCast"
#define PORTAL_REQ_IFACE "org.freedesktop.portal.Request"
#define KLIPPER_BUS "org.kde.klipper"
#define KLIPPER_PATH "/klipper"
#define KLIPPER_IFACE "org.kde.klipper.klipper"
#define PID_FILE "/tmp/mutter-wayland-bridge.pid"
#define MAX_OUTPUTS 32
#define MAX_WARM_STREAMS 32
#define MAX_ACTIVE_KEYSYMS 32
#define UNICODE_FLUSH_DELAY_MS 18
#define CLIPBOARD_PASTE_SETTLE_US 8000
#define CLIPBOARD_RESTORE_DELAY_MS 400
#define CSU_TIMEOUT_MS 80
#define DEFERRED_MOD_TIMEOUT_MS 40
#define CSU_MAX_HEX 6
#define CSU_MAX_EVENTS 24
#define OUTPUT_CACHE_TTL_US 1000000 /* 1s cache for DisplayConfig bursts */

static void log_msg(const char *fmt, ...) {
    time_t now = time(NULL);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    char tbuf[16];
    strftime(tbuf, sizeof(tbuf), "%H:%M:%S", &tm_now);
    printf("[mutter-bridge %s] ", tbuf);
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    fflush(stdout);
}

/* ---------------- Wayland output query ---------------- */

typedef struct {
    uint32_t global_name;
    struct wl_output *wl_output;
    struct zxdg_output_v1 *xdg_output;
    char name[64];
    char make[64];
    char model[128];
    int32_t x, y;
    int32_t width, height;
    int32_t refresh_mhz;
    int32_t scale_int;
    int32_t transform;
    int32_t logical_x, logical_y;
    int32_t logical_width, logical_height;
    double scale;
    double refresh;
    int has_logical_pos;
    int has_logical_size;
} OutputInfo;

typedef struct {
    OutputInfo items[MAX_OUTPUTS];
    int count;
    struct zxdg_output_manager_v1 *xdg_output_mgr;
} WlQueryState;

static void wl_output_geometry(void *data, struct wl_output *wl_output,
                               int32_t x, int32_t y, int32_t phys_w, int32_t phys_h,
                               int32_t subpixel, const char *make, const char *model,
                               int32_t transform) {
    (void)wl_output; (void)phys_w; (void)phys_h; (void)subpixel;
    OutputInfo *o = data;
    o->x = x;
    o->y = y;
    o->transform = transform;
    if (make) snprintf(o->make, sizeof(o->make), "%s", make);
    if (model) snprintf(o->model, sizeof(o->model), "%s", model);
}

static void wl_output_mode(void *data, struct wl_output *wl_output,
                           uint32_t flags, int32_t width, int32_t height, int32_t refresh) {
    (void)wl_output;
    OutputInfo *o = data;
    if (flags & WL_OUTPUT_MODE_CURRENT) {
        o->width = width;
        o->height = height;
        o->refresh_mhz = refresh;
    }
}

static void wl_output_done(void *data, struct wl_output *wl_output) {
    (void)data; (void)wl_output;
}

static void wl_output_scale(void *data, struct wl_output *wl_output, int32_t factor) {
    (void)wl_output;
    OutputInfo *o = data;
    o->scale_int = factor > 0 ? factor : 1;
}

static void wl_output_name(void *data, struct wl_output *wl_output, const char *name) {
    (void)wl_output;
    OutputInfo *o = data;
    if (name && !o->name[0]) snprintf(o->name, sizeof(o->name), "%s", name);
}

static void wl_output_description(void *data, struct wl_output *wl_output, const char *desc) {
    (void)wl_output; (void)data; (void)desc;
}

static const struct wl_output_listener wl_output_listener = {
    .geometry = wl_output_geometry,
    .mode = wl_output_mode,
    .done = wl_output_done,
    .scale = wl_output_scale,
    .name = wl_output_name,
    .description = wl_output_description,
};

static void xdg_output_logical_position(void *data, struct zxdg_output_v1 *xdg_output,
                                        int32_t x, int32_t y) {
    (void)xdg_output;
    OutputInfo *o = data;
    o->logical_x = x;
    o->logical_y = y;
    o->has_logical_pos = 1;
}

static void xdg_output_logical_size(void *data, struct zxdg_output_v1 *xdg_output,
                                    int32_t width, int32_t height) {
    (void)xdg_output;
    OutputInfo *o = data;
    o->logical_width = width;
    o->logical_height = height;
    o->has_logical_size = 1;
}

static void xdg_output_done(void *data, struct zxdg_output_v1 *xdg_output) {
    (void)data; (void)xdg_output;
}

static void xdg_output_name(void *data, struct zxdg_output_v1 *xdg_output, const char *name) {
    (void)xdg_output;
    OutputInfo *o = data;
    if (name) snprintf(o->name, sizeof(o->name), "%s", name);
}

static void xdg_output_description(void *data, struct zxdg_output_v1 *xdg_output, const char *desc) {
    (void)xdg_output; (void)data; (void)desc;
}

static const struct zxdg_output_v1_listener xdg_output_listener = {
    .logical_position = xdg_output_logical_position,
    .logical_size = xdg_output_logical_size,
    .done = xdg_output_done,
    .name = xdg_output_name,
    .description = xdg_output_description,
};

static void registry_global(void *data, struct wl_registry *registry,
                            uint32_t name, const char *interface, uint32_t version) {
    WlQueryState *qs = data;
    if (strcmp(interface, wl_output_interface.name) == 0 && qs->count < MAX_OUTPUTS) {
        OutputInfo *o = &qs->items[qs->count++];
        memset(o, 0, sizeof(*o));
        o->global_name = name;
        o->scale_int = 1;
        uint32_t v = version < 4 ? version : 4;
        o->wl_output = wl_registry_bind(registry, name, &wl_output_interface, v);
        wl_output_add_listener(o->wl_output, &wl_output_listener, o);
    } else if (strcmp(interface, zxdg_output_manager_v1_interface.name) == 0) {
        uint32_t v = version < 3 ? version : 3;
        qs->xdg_output_mgr = wl_registry_bind(registry, name, &zxdg_output_manager_v1_interface, v);
    }
}

static void registry_global_remove(void *data, struct wl_registry *registry, uint32_t name) {
    (void)data; (void)registry; (void)name;
}

static const struct wl_registry_listener registry_listener = {
    .global = registry_global,
    .global_remove = registry_global_remove,
};

static int query_wayland_outputs(OutputInfo *out, int max_out) {
    struct wl_display *display = wl_display_connect(NULL);
    if (!display) return -1;

    WlQueryState qs;
    memset(&qs, 0, sizeof(qs));

    struct wl_registry *registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry, &registry_listener, &qs);
    wl_display_roundtrip(display);

    if (qs.xdg_output_mgr) {
        for (int i = 0; i < qs.count; i++) {
            qs.items[i].xdg_output = zxdg_output_manager_v1_get_xdg_output(
                qs.xdg_output_mgr, qs.items[i].wl_output);
            zxdg_output_v1_add_listener(qs.items[i].xdg_output, &xdg_output_listener, &qs.items[i]);
        }
    }
    wl_display_roundtrip(display);

    int n = qs.count < max_out ? qs.count : max_out;
    for (int i = 0; i < n; i++) {
        OutputInfo *o = &qs.items[i];
        if (!o->has_logical_pos) {
            o->logical_x = o->x;
            o->logical_y = o->y;
        }
        if (!o->has_logical_size) {
            int s = o->scale_int > 0 ? o->scale_int : 1;
            o->logical_width = o->width / s;
            o->logical_height = o->height / s;
        }
        o->scale = (o->logical_width > 0 && o->width > 0)
                       ? ((double)o->width / (double)o->logical_width)
                       : (double)(o->scale_int > 0 ? o->scale_int : 1);
        o->refresh = o->refresh_mhz > 0 ? (o->refresh_mhz / 1000.0) : 60.0;
        if (!o->name[0]) snprintf(o->name, sizeof(o->name), "WL-%d", i + 1);
        out[i] = *o;
    }

    for (int i = 0; i < qs.count; i++) {
        if (qs.items[i].xdg_output) zxdg_output_v1_destroy(qs.items[i].xdg_output);
        if (qs.items[i].wl_output) wl_output_destroy(qs.items[i].wl_output);
    }
    if (qs.xdg_output_mgr) zxdg_output_manager_v1_destroy(qs.xdg_output_mgr);
    wl_registry_destroy(registry);
    wl_display_disconnect(display);
    return n;
}

/* ---------------- D-Bus Introspection XML ---------------- */

static const char *MUTTER_XML =
"<node>"
"  <interface name=\"org.gnome.Mutter.DisplayConfig\">"
"    <method name=\"GetCurrentState\">"
"      <arg type=\"u\" name=\"serial\" direction=\"out\"/>"
"      <arg type=\"a((ssss)a(siiddada{sv})a{sv})\" name=\"monitors\" direction=\"out\"/>"
"      <arg type=\"a(iiduba(ssss)a{sv})\" name=\"logical_monitors\" direction=\"out\"/>"
"      <arg type=\"a{sv}\" name=\"properties\" direction=\"out\"/>"
"    </method>"
"    <method name=\"ApplyMonitorsConfig\">"
"      <arg type=\"u\" name=\"serial\" direction=\"in\"/>"
"      <arg type=\"u\" name=\"method\" direction=\"in\"/>"
"      <arg type=\"a(iiduba(ssa{sv}))\" name=\"logical_monitors\" direction=\"in\"/>"
"      <arg type=\"a{sv}\" name=\"properties\" direction=\"in\"/>"
"    </method>"
"    <signal name=\"MonitorsChanged\"/>"
"  </interface>"
"  <interface name=\"org.gnome.Mutter.RemoteDesktop\">"
"    <method name=\"CreateSession\">"
"      <arg type=\"o\" name=\"session_path\" direction=\"out\"/>"
"    </method>"
"  </interface>"
"  <interface name=\"org.gnome.Mutter.RemoteDesktop.Session\">"
"    <property name=\"SessionId\" type=\"s\" access=\"read\"/>"
"    <method name=\"Start\"/>"
"    <method name=\"Stop\"/>"
"    <method name=\"NotifyKeyboardKeycode\">"
"      <arg type=\"u\" name=\"keycode\" direction=\"in\"/>"
"      <arg type=\"b\" name=\"state\" direction=\"in\"/>"
"    </method>"
"    <method name=\"NotifyKeyboardKeysym\">"
"      <arg type=\"u\" name=\"keysym\" direction=\"in\"/>"
"      <arg type=\"b\" name=\"state\" direction=\"in\"/>"
"    </method>"
"    <method name=\"NotifyPointerButton\">"
"      <arg type=\"i\" name=\"button\" direction=\"in\"/>"
"      <arg type=\"b\" name=\"state\" direction=\"in\"/>"
"    </method>"
"    <method name=\"NotifyPointerMotionRelative\">"
"      <arg type=\"d\" name=\"dx\" direction=\"in\"/>"
"      <arg type=\"d\" name=\"dy\" direction=\"in\"/>"
"    </method>"
"    <method name=\"NotifyPointerMotionAbsolute\">"
"      <arg type=\"s\" name=\"stream\" direction=\"in\"/>"
"      <arg type=\"d\" name=\"x\" direction=\"in\"/>"
"      <arg type=\"d\" name=\"y\" direction=\"in\"/>"
"    </method>"
"    <method name=\"NotifyPointerAxis\">"
"      <arg type=\"d\" name=\"dx\" direction=\"in\"/>"
"      <arg type=\"d\" name=\"dy\" direction=\"in\"/>"
"      <arg type=\"u\" name=\"flags\" direction=\"in\"/>"
"    </method>"
"    <method name=\"NotifyPointerAxisDiscrete\">"
"      <arg type=\"u\" name=\"axis\" direction=\"in\"/>"
"      <arg type=\"i\" name=\"steps\" direction=\"in\"/>"
"    </method>"
"    <signal name=\"Closed\"/>"
"  </interface>"
"  <interface name=\"org.gnome.Mutter.ScreenCast\">"
"    <method name=\"CreateSession\">"
"      <arg type=\"a{sv}\" name=\"properties\" direction=\"in\"/>"
"      <arg type=\"o\" name=\"session_path\" direction=\"out\"/>"
"    </method>"
"  </interface>"
"  <interface name=\"org.gnome.Mutter.ScreenCast.Session\">"
"    <method name=\"Start\"/>"
"    <method name=\"Stop\"/>"
"    <method name=\"RecordMonitor\">"
"      <arg type=\"s\" name=\"connector\" direction=\"in\"/>"
"      <arg type=\"a{sv}\" name=\"properties\" direction=\"in\"/>"
"      <arg type=\"o\" name=\"stream_path\" direction=\"out\"/>"
"    </method>"
"    <signal name=\"Closed\"/>"
"  </interface>"
"  <interface name=\"org.gnome.Mutter.ScreenCast.Stream\">"
"    <property name=\"Parameters\" type=\"a{sv}\" access=\"read\"/>"
"    <method name=\"Start\"/>"
"    <method name=\"Stop\"/>"
"    <signal name=\"PipeWireStreamAdded\">"
"      <arg type=\"u\" name=\"node_id\" direction=\"out\"/>"
"    </signal>"
"  </interface>"
"</node>";

/* ---------------- Bridge Data Structures ---------------- */

typedef struct {
    uint32_t node_id;
    int has_position;
    int32_t pos_x, pos_y;
    int has_size;
    int32_t size_w, size_h;
} WarmStream;

typedef struct {
    int ready;
    char *session_handle;
    WarmStream streams[MAX_WARM_STREAMS];
    int num_streams;
} WarmPortal;

typedef struct SessionState SessionState;

typedef struct {
    char *path;
    char *connector;
    int cursor_mode;
    uint32_t node_id;
    int32_t pos_x, pos_y;
    int32_t size_w, size_h;
    SessionState *session;
} StreamState;

typedef enum {
    KEYSYM_MODE_EVDEV = 0,
    KEYSYM_MODE_PORTAL = 1,
} KeysymMode;

typedef enum {
    UNICODE_MODE_CLIPBOARD = 0,
    UNICODE_MODE_PORTAL = 1,
} UnicodeMode;

typedef enum {
    PASTE_CTRL_V = 0,
    PASTE_CTRL_SHIFT_V = 1,
    PASTE_SHIFT_INSERT = 2,
} PasteShortcut;

typedef enum {
    CSU_IDLE = 0,
    CSU_WAIT_RELEASE = 1,
    CSU_COLLECT_HEX = 2,
} CsuState;

typedef struct {
    uint32_t keycode;
    gboolean pressed;
} RawKeyEvent;

typedef struct {
    uint32_t keysym;
    uint32_t evdev_code;
    int need_shift;
} ActiveKeysym;

struct SessionState {
    char *id;
    char *rd_path;
    char *sc_path;
    char *portal_session;
    GPtrArray *streams; /* StreamState* */
    gboolean started;

    /* Keyboard modifier & keysym-to-evdev tracking */
    gboolean remote_lshift;
    gboolean remote_rshift;
    gboolean remote_lctrl;
    gboolean remote_rctrl;
    gboolean remote_lalt;
    gboolean remote_ralt;
    gboolean remote_lmeta;
    gboolean remote_rmeta;
    gboolean synth_shift_active;
    uint32_t deferred_mods[2];
    int deferred_mod_count;
    guint deferred_mod_timer;
    ActiveKeysym active_keysyms[MAX_ACTIVE_KEYSYMS];
    int num_active_keysyms;

    /* Ctrl+Shift+U <hex> Enter decoder (for uuyc mobile/iPad soft keyboard) */
    CsuState csu_state;
    gboolean csu_u_down;
    uint32_t csu_ctrl_code;
    uint32_t csu_shift_code;
    uint32_t csu_swallow_commit_up;
    char csu_hex[CSU_MAX_HEX + 1];
    int csu_hex_len;
    RawKeyEvent csu_events[CSU_MAX_EVENTS];
    int csu_num_events;
    guint csu_timer;

    /* Buffered Unicode/CJK commit pipeline */
    GString *unicode_buf;
    GArray *unicode_raw_keysyms; /* uint32_t */
    guint unicode_flush_timer;
    char *saved_clipboard;
    char *last_injected_text;
    guint clipboard_restore_timer;
};

typedef enum {
    PI_GENERIC = 0,
    PI_MOTION_REL = 1,
    PI_MOTION_ABS = 2,
} PortalInputKind;

typedef struct {
    PortalInputKind kind;
    const char *method;
    char *ps;
    GVariant *params;
    uint32_t node_id;
    double x, y;
} PortalInputItem;

typedef struct {
    GDBusConnection *conn;
    GDBusNodeInfo *node_info;
    uint32_t serial;
    uint32_t next_id;
    uint32_t token_seq;
    GHashTable *rd_sessions; /* rd_path -> SessionState* */
    GHashTable *rd_by_id;    /* id -> SessionState* */
    GHashTable *sc_sessions; /* sc_path -> SessionState* */
    GHashTable *streams;     /* stream_path -> StreamState* */
    WarmPortal warm_portal;
    GMainLoop *main_loop;
    GQueue *portal_queue;
    gboolean portal_in_flight;
    OutputInfo cached_outputs[MAX_OUTPUTS];
    int cached_output_count;
    gint64 cached_outputs_ts_us;
    gboolean debug_input;
    gboolean csu_enabled;
    gboolean invert_scroll;
    KeysymMode keysym_mode;
    UnicodeMode unicode_mode;
    PasteShortcut paste_shortcut;
} BridgeServer;

static BridgeServer g_srv;

static char *new_token(const char *prefix) {
    return g_strdup_printf("%s_%u_%u", prefix, (unsigned)getpid(), ++g_srv.token_seq);
}

static char *get_token_file_path(void) {
    const char *state_home = g_getenv("XDG_STATE_HOME");
    if (state_home && *state_home)
        return g_build_filename(state_home, "uuyc-wayland-bridge", "restore_token", NULL);
    return g_build_filename(g_get_home_dir(), ".local", "state", "uuyc-wayland-bridge", "restore_token", NULL);
}

static char *load_restore_token(void) {
    char *path = get_token_file_path();
    gchar *contents = NULL;
    gsize len = 0;
    char *ret = NULL;
    if (g_file_get_contents(path, &contents, &len, NULL) && contents) {
        g_strstrip(contents);
        if (*contents) ret = contents;
        else g_free(contents);
    }
    g_free(path);
    return ret;
}

static void save_restore_token(const char *token) {
    if (!token || !*token) return;
    char *path = get_token_file_path();
    char *dir = g_path_get_dirname(path);
    g_mkdir_with_parents(dir, 0700);
    GError *err = NULL;
    if (!g_file_set_contents(path, token, -1, &err)) {
        log_msg("Failed to save restore_token: %s", err ? err->message : "unknown");
        if (err) g_error_free(err);
    }
    g_free(dir);
    g_free(path);
}

/* ---------------- Portal Helpers ---------------- */

/*
 * xdg-desktop-portal dispatches each RemoteDesktop Notify* method in its own
 * worker thread (HANDLE_METHOD_INVOCATIONS_IN_THREAD), so firing concurrent
 * async D-Bus calls can reorder key release ahead of key press and leave a key
 * stuck repeating forever. We serialize all Notify* calls through a single-in-
 * flight async FIFO queue (non-blocking for the main loop & uuyc_server) while
 * coalescing consecutive pointer motion events to keep latency minimal.
 */
static void portal_queue_pump(void);

static void on_portal_queue_done(GObject *source_object, GAsyncResult *res, gpointer user_data) {
    const char *method = user_data;
    GError *err = NULL;
    GVariant *r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source_object), res, &err);
    if (r) {
        g_variant_unref(r);
    } else if (err) {
        log_msg("Portal async %s failed: %s", method ? method : "call", err->message);
        g_error_free(err);
    }
    g_srv.portal_in_flight = FALSE;
    portal_queue_pump();
}

static void portal_queue_pump(void) {
    if (g_srv.portal_in_flight || !g_srv.portal_queue || g_queue_is_empty(g_srv.portal_queue))
        return;

    PortalInputItem *item = g_queue_pop_head(g_srv.portal_queue);
    if (!item) return;

    GVariant *args = NULL;
    gboolean unref_args = FALSE;
    if (item->kind == PI_MOTION_REL) {
        args = g_variant_new("(oa{sv}dd)", item->ps, NULL, item->x, item->y);
    } else if (item->kind == PI_MOTION_ABS) {
        args = g_variant_new("(oa{sv}udd)", item->ps, NULL, item->node_id, item->x, item->y);
    } else {
        args = item->params;
        unref_args = TRUE;
    }

    g_srv.portal_in_flight = TRUE;
    g_dbus_connection_call(
        g_srv.conn,
        PORTAL_BUS,
        PORTAL_PATH,
        PORTAL_RD_IFACE,
        item->method,
        args,
        NULL,
        G_DBUS_CALL_FLAGS_NONE,
        5000,
        NULL,
        on_portal_queue_done,
        (gpointer)item->method);

    if (unref_args && args)
        g_variant_unref(args);
    g_free(item->ps);
    g_free(item);
}

static void portal_enqueue_generic(const char *method, GVariant *params) {
    PortalInputItem *item = g_new0(PortalInputItem, 1);
    item->kind = PI_GENERIC;
    item->method = method;
    item->params = g_variant_ref_sink(params);
    g_queue_push_tail(g_srv.portal_queue, item);
    portal_queue_pump();
}

static void portal_enqueue_motion_rel(const char *ps, double dx, double dy) {
    PortalInputItem *tail = g_queue_peek_tail(g_srv.portal_queue);
    if (tail && tail->kind == PI_MOTION_REL && tail->ps && strcmp(tail->ps, ps) == 0) {
        tail->x += dx;
        tail->y += dy;
        return;
    }
    PortalInputItem *item = g_new0(PortalInputItem, 1);
    item->kind = PI_MOTION_REL;
    item->method = "NotifyPointerMotion";
    item->ps = g_strdup(ps);
    item->x = dx;
    item->y = dy;
    g_queue_push_tail(g_srv.portal_queue, item);
    portal_queue_pump();
}

static void portal_enqueue_motion_abs(const char *ps, uint32_t node_id, double x, double y) {
    PortalInputItem *tail = g_queue_peek_tail(g_srv.portal_queue);
    if (tail && tail->kind == PI_MOTION_ABS && tail->node_id == node_id &&
        tail->ps && strcmp(tail->ps, ps) == 0) {
        tail->x = x;
        tail->y = y;
        return;
    }
    PortalInputItem *item = g_new0(PortalInputItem, 1);
    item->kind = PI_MOTION_ABS;
    item->method = "NotifyPointerMotionAbsolute";
    item->ps = g_strdup(ps);
    item->node_id = node_id;
    item->x = x;
    item->y = y;
    g_queue_push_tail(g_srv.portal_queue, item);
    portal_queue_pump();
}

static GVariant *portal_call_sync(const char *iface, const char *method,
                                  GVariant *params, int timeout_ms, GError **err) {
    return g_dbus_connection_call_sync(
        g_srv.conn,
        PORTAL_BUS,
        PORTAL_PATH,
        iface,
        method,
        params,
        NULL,
        G_DBUS_CALL_FLAGS_NONE,
        timeout_ms,
        NULL,
        err);
}

typedef struct {
    GMainLoop *loop;
    char *req_handle;
    int code;
    GVariant *results;
} PortalReqCtx;

static void on_portal_response(GDBusConnection *connection,
                               const gchar *sender_name,
                               const gchar *object_path,
                               const gchar *interface_name,
                               const gchar *signal_name,
                               GVariant *parameters,
                               gpointer user_data) {
    (void)connection; (void)sender_name; (void)interface_name; (void)signal_name;
    PortalReqCtx *ctx = user_data;
    if (ctx->req_handle && strcmp(object_path, ctx->req_handle) != 0)
        return;

    guint32 code = 1;
    GVariant *res_dict = NULL;
    g_variant_get(parameters, "(u@a{sv})", &code, &res_dict);
    ctx->code = (int)code;
    ctx->results = res_dict; /* already reffed by @a{sv} */
    g_main_loop_quit(ctx->loop);
}

static gboolean on_portal_timeout(gpointer user_data) {
    PortalReqCtx *ctx = user_data;
    g_main_loop_quit(ctx->loop);
    return G_SOURCE_REMOVE;
}

static int portal_request(const char *iface, const char *method,
                          GVariant *params, int timeout_ms,
                          GVariant **out_results, GError **out_err) {
    PortalReqCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.code = -1;
    ctx.loop = g_main_loop_new(NULL, FALSE);

    guint sub_id = g_dbus_connection_signal_subscribe(
        g_srv.conn,
        PORTAL_BUS,
        PORTAL_REQ_IFACE,
        "Response",
        NULL,
        NULL,
        G_DBUS_SIGNAL_FLAGS_NONE,
        on_portal_response,
        &ctx,
        NULL);

    GError *err = NULL;
    GVariant *ret = portal_call_sync(iface, method, params, timeout_ms, &err);
    if (!ret) {
        g_dbus_connection_signal_unsubscribe(g_srv.conn, sub_id);
        g_main_loop_unref(ctx.loop);
        if (out_err) *out_err = err;
        else if (err) g_error_free(err);
        return -1;
    }

    const gchar *handle = NULL;
    g_variant_get(ret, "(&o)", &handle);
    ctx.req_handle = g_strdup(handle);
    g_variant_unref(ret);

    guint tid = g_timeout_add((guint)timeout_ms, on_portal_timeout, &ctx);
    g_main_loop_run(ctx.loop);
    g_source_remove(tid);

    g_dbus_connection_signal_unsubscribe(g_srv.conn, sub_id);
    g_free(ctx.req_handle);
    g_main_loop_unref(ctx.loop);

    if (out_results) {
        *out_results = ctx.results;
    } else if (ctx.results) {
        g_variant_unref(ctx.results);
    }
    return ctx.code;
}

static void parse_warm_streams(GVariant *res_dict, WarmPortal *wp) {
    wp->num_streams = 0;
    if (!res_dict) return;

    GVariant *streams_v = g_variant_lookup_value(res_dict, "streams", G_VARIANT_TYPE("a(ua{sv})"));
    if (!streams_v) return;

    GVariantIter iter;
    guint32 node_id = 0;
    GVariant *props = NULL;
    g_variant_iter_init(&iter, streams_v);
    while (g_variant_iter_next(&iter, "(u@a{sv})", &node_id, &props)) {
        if (wp->num_streams < MAX_WARM_STREAMS) {
            WarmStream *ws = &wp->streams[wp->num_streams++];
            memset(ws, 0, sizeof(*ws));
            ws->node_id = node_id;

            GVariant *pos_v = g_variant_lookup_value(props, "position", G_VARIANT_TYPE("(ii)"));
            if (pos_v) {
                g_variant_get(pos_v, "(ii)", &ws->pos_x, &ws->pos_y);
                ws->has_position = 1;
                g_variant_unref(pos_v);
            }
            GVariant *sz_v = g_variant_lookup_value(props, "size", G_VARIANT_TYPE("(ii)"));
            if (sz_v) {
                g_variant_get(sz_v, "(ii)", &ws->size_w, &ws->size_h);
                ws->has_size = 1;
                g_variant_unref(sz_v);
            }
        }
        g_variant_unref(props);
    }
    g_variant_unref(streams_v);
}

static gboolean ensure_warm_portal(GError **out_err) {
    if (g_srv.warm_portal.ready) return TRUE;

    GVariant *res = NULL;
    GError *err = NULL;

    /* 1. RemoteDesktop.CreateSession */
    GVariantBuilder b1;
    g_variant_builder_init(&b1, G_VARIANT_TYPE("a{sv}"));
    char *t1 = new_token("rd_cs");
    char *t2 = new_token("rd_sess");
    g_variant_builder_add(&b1, "{sv}", "handle_token", g_variant_new_string(t1));
    g_variant_builder_add(&b1, "{sv}", "session_handle_token", g_variant_new_string(t2));
    g_free(t1);
    g_free(t2);

    int code = portal_request(PORTAL_RD_IFACE, "CreateSession",
                              g_variant_new("(@a{sv})", g_variant_builder_end(&b1)),
                              60000, &res, &err);
    if (code != 0 || !res) {
        if (out_err) *out_err = err ? err : g_error_new(G_IO_ERROR, G_IO_ERROR_FAILED, "Portal CreateSession failed (code=%d)", code);
        else if (err) g_error_free(err);
        if (res) g_variant_unref(res);
        return FALSE;
    }

    const gchar *ps = NULL;
    if (!g_variant_lookup(res, "session_handle", "&s", &ps) || !ps) {
        g_variant_unref(res);
        if (out_err) *out_err = g_error_new(G_IO_ERROR, G_IO_ERROR_FAILED, "Missing session_handle");
        return FALSE;
    }
    char *session_handle = g_strdup(ps);
    g_variant_unref(res);
    res = NULL;

    /* 2. RemoteDesktop.SelectDevices (with RemoteDesktop v2 persist_mode + restore_token) */
    char *saved_tok = load_restore_token();
    GVariantBuilder b2;
    g_variant_builder_init(&b2, G_VARIANT_TYPE("a{sv}"));
    char *t3 = new_token("rd_sd");
    g_variant_builder_add(&b2, "{sv}", "handle_token", g_variant_new_string(t3));
    g_variant_builder_add(&b2, "{sv}", "types", g_variant_new_uint32(3));
    g_variant_builder_add(&b2, "{sv}", "persist_mode", g_variant_new_uint32(2));
    if (saved_tok) {
        log_msg("Using saved restore_token from state file");
        g_variant_builder_add(&b2, "{sv}", "restore_token", g_variant_new_string(saved_tok));
    }
    g_free(t3);

    code = portal_request(PORTAL_RD_IFACE, "SelectDevices",
                          g_variant_new("(o@a{sv})", session_handle, g_variant_builder_end(&b2)),
                          60000, &res, &err);
    if (res) { g_variant_unref(res); res = NULL; }
    if (code != 0) {
        if (err) {
            log_msg("SelectDevices with persist_mode failed (%s), retrying without persist_mode", err->message);
            g_error_free(err);
            err = NULL;
        } else {
            log_msg("SelectDevices with persist_mode failed (code=%d), retrying without persist_mode", code);
        }
        GVariantBuilder b2_fb;
        g_variant_builder_init(&b2_fb, G_VARIANT_TYPE("a{sv}"));
        char *t3_fb = new_token("rd_sd");
        g_variant_builder_add(&b2_fb, "{sv}", "handle_token", g_variant_new_string(t3_fb));
        g_variant_builder_add(&b2_fb, "{sv}", "types", g_variant_new_uint32(3));
        g_free(t3_fb);
        code = portal_request(PORTAL_RD_IFACE, "SelectDevices",
                              g_variant_new("(o@a{sv})", session_handle, g_variant_builder_end(&b2_fb)),
                              60000, &res, &err);
        if (res) { g_variant_unref(res); res = NULL; }
    }
    g_free(saved_tok);
    if (code != 0) {
        g_free(session_handle);
        if (out_err) *out_err = err ? err : g_error_new(G_IO_ERROR, G_IO_ERROR_FAILED, "Portal SelectDevices failed (code=%d)", code);
        else if (err) g_error_free(err);
        return FALSE;
    }

    /* 3. ScreenCast.SelectSources */
    GVariantBuilder b3;
    g_variant_builder_init(&b3, G_VARIANT_TYPE("a{sv}"));
    char *t4 = new_token("sc_ss");
    g_variant_builder_add(&b3, "{sv}", "handle_token", g_variant_new_string(t4));
    g_variant_builder_add(&b3, "{sv}", "types", g_variant_new_uint32(1));
    g_variant_builder_add(&b3, "{sv}", "multiple", g_variant_new_boolean(TRUE));
    g_variant_builder_add(&b3, "{sv}", "cursor_mode", g_variant_new_uint32(2));
    g_free(t4);

    code = portal_request(PORTAL_SC_IFACE, "SelectSources",
                          g_variant_new("(o@a{sv})", session_handle, g_variant_builder_end(&b3)),
                          60000, &res, &err);
    if (res) { g_variant_unref(res); res = NULL; }
    if (code != 0) {
        g_free(session_handle);
        if (out_err) *out_err = err ? err : g_error_new(G_IO_ERROR, G_IO_ERROR_FAILED, "Portal SelectSources failed (code=%d)", code);
        else if (err) g_error_free(err);
        return FALSE;
    }

    /* 4. RemoteDesktop.Start */
    log_msg("Requesting KDE Portal authorization for warm session %s...", session_handle);
    GVariantBuilder b4;
    g_variant_builder_init(&b4, G_VARIANT_TYPE("a{sv}"));
    char *t5 = new_token("start");
    g_variant_builder_add(&b4, "{sv}", "handle_token", g_variant_new_string(t5));
    g_free(t5);

    code = portal_request(PORTAL_RD_IFACE, "Start",
                          g_variant_new("(os@a{sv})", session_handle, "", g_variant_builder_end(&b4)),
                          60000, &res, &err);
    if (code != 0) {
        g_free(session_handle);
        if (res) g_variant_unref(res);
        if (out_err) *out_err = err ? err : g_error_new(G_IO_ERROR, G_IO_ERROR_FAILED, "Portal Start failed (code=%d)", code);
        else if (err) g_error_free(err);
        return FALSE;
    }

    const gchar *new_tok = NULL;
    if (res && g_variant_lookup(res, "restore_token", "&s", &new_tok) && new_tok && *new_tok) {
        save_restore_token(new_tok);
        log_msg("Saved restore_token for unattended restart");
    }

    g_srv.warm_portal.session_handle = session_handle;
    parse_warm_streams(res, &g_srv.warm_portal);
    if (res) g_variant_unref(res);
    g_srv.warm_portal.ready = 1;

    log_msg("Warm portal session ready! (%d streams)", g_srv.warm_portal.num_streams);
    for (int i = 0; i < g_srv.warm_portal.num_streams; i++) {
        WarmStream *ws = &g_srv.warm_portal.streams[i];
        log_msg("  stream[%d]: node_id=%u pos=(%d,%d) size=(%dx%d)",
                i, ws->node_id, ws->pos_x, ws->pos_y, ws->size_w, ws->size_h);
    }
    return TRUE;
}

/* ---------------- D-Bus Export Helper ---------------- */

static guint export_object(const char *path, const char *iface_name,
                           GDBusInterfaceMethodCallFunc method_cb,
                           GDBusInterfaceGetPropertyFunc prop_cb) {
    GDBusInterfaceInfo *iface_info = g_dbus_node_info_lookup_interface(g_srv.node_info, iface_name);
    GDBusInterfaceVTable vtable = {
        .method_call = method_cb,
        .get_property = prop_cb,
        .set_property = NULL,
    };
    GError *err = NULL;
    guint id = g_dbus_connection_register_object(
        g_srv.conn, path, iface_info, &vtable, NULL, NULL, &err);
    if (err) {
        log_msg("Failed to register %s (%s): %s", path, iface_name, err->message);
        g_error_free(err);
    }
    return id;
}

/* ---------------- DisplayConfig ---------------- */

static int query_wayland_outputs_cached(OutputInfo *out, int max_out) {
    gint64 now = g_get_monotonic_time();
    if (g_srv.cached_output_count > 0 &&
        (now - g_srv.cached_outputs_ts_us) < OUTPUT_CACHE_TTL_US) {
        int n = g_srv.cached_output_count < max_out ? g_srv.cached_output_count : max_out;
        memcpy(out, g_srv.cached_outputs, (size_t)n * sizeof(OutputInfo));
        return n;
    }
    int n = query_wayland_outputs(out, max_out);
    if (n > 0) {
        int save = n < MAX_OUTPUTS ? n : MAX_OUTPUTS;
        memcpy(g_srv.cached_outputs, out, (size_t)save * sizeof(OutputInfo));
        g_srv.cached_output_count = save;
        g_srv.cached_outputs_ts_us = now;
    }
    return n;
}

static void handle_display_config(GDBusConnection *conn, const gchar *sender,
                                  const gchar *path, const gchar *iface,
                                  const gchar *method, GVariant *params,
                                  GDBusMethodInvocation *invocation, gpointer user_data) {
    (void)conn; (void)path; (void)iface; (void)params; (void)user_data;

    if (strcmp(method, "GetCurrentState") == 0) {
        OutputInfo outputs[MAX_OUTPUTS];
        int n = query_wayland_outputs_cached(outputs, MAX_OUTPUTS);
        if (n < 0) {
            g_dbus_method_invocation_return_dbus_error(
                invocation, "org.freedesktop.DBus.Error.Failed", "Failed to query Wayland outputs");
            return;
        }

        if (g_srv.warm_portal.ready && g_srv.warm_portal.num_streams == 1 &&
            g_srv.warm_portal.streams[0].has_size && n > 0) {
            int pw_w = g_srv.warm_portal.streams[0].size_w;
            int pw_h = g_srv.warm_portal.streams[0].size_h;
            int primary_idx = 0;
            for (int i = 0; i < n; i++) {
                if (outputs[i].logical_x == 0 && outputs[i].logical_y == 0) {
                    primary_idx = i;
                    break;
                }
            }
            if (pw_w != outputs[primary_idx].width || pw_h != outputs[primary_idx].height) {
                OutputInfo single = outputs[primary_idx];
                single.width = pw_w;
                single.height = pw_h;
                single.logical_x = 0;
                single.logical_y = 0;
                single.logical_width = pw_w;
                single.logical_height = pw_h;
                single.scale = 1.0;
                single.transform = 0;
                outputs[0] = single;
                n = 1;
            }
        }

        GVariantBuilder mon_b, lm_b, props_b;
        g_variant_builder_init(&mon_b, G_VARIANT_TYPE("a((ssss)a(siiddada{sv})a{sv})"));
        g_variant_builder_init(&lm_b, G_VARIANT_TYPE("a(iiduba(ssss)a{sv})"));
        g_variant_builder_init(&props_b, G_VARIANT_TYPE("a{sv}"));

        gboolean has_primary = FALSE;
        int primary_pos = -1;
        for (int i = 0; i < n; i++) {
            if (outputs[i].logical_x == 0 && outputs[i].logical_y == 0) {
                primary_pos = i;
                break;
            }
        }
        if (primary_pos < 0 && n > 0) primary_pos = 0;

        for (int i = 0; i < n; i++) {
            OutputInfo *o = &outputs[i];
            const char *make = o->make[0] ? o->make : "Unknown";
            const char *model = o->model[0] ? o->model : o->name;
            char serial_str[16];
            snprintf(serial_str, sizeof(serial_str), "0x%04x", i + 1);

            double scale = o->scale > 0.0 ? o->scale : 1.0;
            double refresh = o->refresh > 0.0 ? o->refresh : 60.0;
            char mode_id[64];
            snprintf(mode_id, sizeof(mode_id), "%dx%d@%.3f", o->width, o->height, refresh);

            GVariantBuilder scales_b, mprops_b, modes_b, monprops_b;
            g_variant_builder_init(&scales_b, G_VARIANT_TYPE("ad"));
            g_variant_builder_add(&scales_b, "d", 1.0);
            if (fabs(scale - 1.0) > 1e-4)
                g_variant_builder_add(&scales_b, "d", scale);

            g_variant_builder_init(&mprops_b, G_VARIANT_TYPE("a{sv}"));
            g_variant_builder_add(&mprops_b, "{sv}", "is-current", g_variant_new_boolean(TRUE));
            g_variant_builder_add(&mprops_b, "{sv}", "is-preferred", g_variant_new_boolean(TRUE));

            g_variant_builder_init(&modes_b, G_VARIANT_TYPE("a(siiddada{sv})"));
            g_variant_builder_add(&modes_b, "(siidd@ad@a{sv})",
                                  mode_id, o->width, o->height, refresh, 1.0,
                                  g_variant_builder_end(&scales_b),
                                  g_variant_builder_end(&mprops_b));

            g_variant_builder_init(&monprops_b, G_VARIANT_TYPE("a{sv}"));
            g_variant_builder_add(&monprops_b, "{sv}", "is-builtin",
                                  g_variant_new_boolean(strncmp(o->name, "eDP", 3) == 0));
            g_variant_builder_add(&monprops_b, "{sv}", "display-name", g_variant_new_string(model));
            g_variant_builder_add(&monprops_b, "{sv}", "is-underscanning", g_variant_new_boolean(FALSE));

            g_variant_builder_add(&mon_b, "((ssss)@a(siiddada{sv})@a{sv})",
                                  o->name, make, model, serial_str,
                                  g_variant_builder_end(&modes_b),
                                  g_variant_builder_end(&monprops_b));

            gboolean is_primary = (i == primary_pos && !has_primary);
            if (is_primary) has_primary = TRUE;

            GVariantBuilder lm_mons_b, lm_props_b;
            g_variant_builder_init(&lm_mons_b, G_VARIANT_TYPE("a(ssss)"));
            g_variant_builder_add(&lm_mons_b, "(ssss)", o->name, make, model, serial_str);
            g_variant_builder_init(&lm_props_b, G_VARIANT_TYPE("a{sv}"));

            g_variant_builder_add(&lm_b, "(iidub@a(ssss)@a{sv})",
                                  o->logical_x, o->logical_y, scale, (guint32)o->transform,
                                  is_primary,
                                  g_variant_builder_end(&lm_mons_b),
                                  g_variant_builder_end(&lm_props_b));
        }

        g_variant_builder_add(&props_b, "{sv}", "layout-mode", g_variant_new_uint32(1));
        g_variant_builder_add(&props_b, "{sv}", "supports-changing-layout-mode", g_variant_new_boolean(TRUE));
        g_variant_builder_add(&props_b, "{sv}", "global-scale-required", g_variant_new_boolean(FALSE));

        log_msg("DisplayConfig.GetCurrentState(sender=%s) -> %d monitors", sender ? sender : "?", n);
        g_dbus_method_invocation_return_value(
            invocation,
            g_variant_new("(u@a((ssss)a(siiddada{sv})a{sv})@a(iiduba(ssss)a{sv})@a{sv})",
                          g_srv.serial,
                          g_variant_builder_end(&mon_b),
                          g_variant_builder_end(&lm_b),
                          g_variant_builder_end(&props_b)));
    } else if (strcmp(method, "ApplyMonitorsConfig") == 0) {
        g_dbus_method_invocation_return_value(invocation, NULL);
    } else {
        g_dbus_method_invocation_return_dbus_error(
            invocation, "org.freedesktop.DBus.Error.UnknownMethod", method);
    }
}

/* ---------------- Stream Matching & Session Start/Stop ---------------- */

static int match_warm_stream(const StreamState *st, const WarmPortal *wp, const int *used) {
    for (int j = 0; j < wp->num_streams; j++) {
        if (used && used[j]) continue;
        const WarmStream *ws = &wp->streams[j];
        if (ws->has_position && ws->pos_x == st->pos_x && ws->pos_y == st->pos_y) {
            if (!ws->has_size || (ws->size_w == st->size_w && ws->size_h == st->size_h))
                return j;
        }
    }
    for (int j = 0; j < wp->num_streams; j++) {
        if (used && used[j]) continue;
        return j;
    }
    return -1;
}

static void emit_warm_stream(StreamState *st, const WarmStream *ws) {
    st->node_id = ws->node_id;
    if (ws->has_position) {
        st->pos_x = ws->pos_x;
        st->pos_y = ws->pos_y;
    }
    if (ws->has_size) {
        st->size_w = ws->size_w;
        st->size_h = ws->size_h;
    }
    log_msg("Emitting PipeWireStreamAdded(%u) on %s (connector=%s)",
            ws->node_id, st->path, st->connector);
    g_dbus_connection_emit_signal(
        g_srv.conn,
        NULL,
        st->path,
        "org.gnome.Mutter.ScreenCast.Stream",
        "PipeWireStreamAdded",
        g_variant_new("(u)", ws->node_id),
        NULL);
}

static gboolean emit_session_warm_idle(gpointer user_data) {
    SessionState *state = user_data;
    int used[MAX_WARM_STREAMS] = {0};
    for (guint i = 0; i < state->streams->len; i++) {
        StreamState *st = g_ptr_array_index(state->streams, i);
        int idx = match_warm_stream(st, &g_srv.warm_portal, used);
        if (idx >= 0) {
            used[idx] = 1;
            emit_warm_stream(st, &g_srv.warm_portal.streams[idx]);
        }
    }
    return G_SOURCE_REMOVE;
}

typedef struct {
    StreamState *st;
    WarmStream ws;
} EmitOneCtx;

static gboolean emit_one_warm_idle(gpointer user_data) {
    EmitOneCtx *ctx = user_data;
    emit_warm_stream(ctx->st, &ctx->ws);
    g_free(ctx);
    return G_SOURCE_REMOVE;
}

static void reset_keyboard_state(SessionState *state);

static void stop_session(SessionState *state) {
    reset_keyboard_state(state);
    gboolean is_warm = g_srv.warm_portal.ready &&
                       state->portal_session &&
                       strcmp(state->portal_session, g_srv.warm_portal.session_handle) == 0;
    if (state->portal_session && !is_warm) {
        GVariant *r = g_dbus_connection_call_sync(
            g_srv.conn, PORTAL_BUS, state->portal_session,
            "org.freedesktop.portal.Session", "Close",
            NULL, NULL, G_DBUS_CALL_FLAGS_NONE, 5000, NULL, NULL);
        if (r) g_variant_unref(r);
    }
    if (state->rd_path) {
        g_dbus_connection_emit_signal(
            g_srv.conn, NULL, state->rd_path,
            "org.gnome.Mutter.RemoteDesktop.Session", "Closed", NULL, NULL);
    }
    if (state->sc_path) {
        g_dbus_connection_emit_signal(
            g_srv.conn, NULL, state->sc_path,
            "org.gnome.Mutter.ScreenCast.Session", "Closed", NULL, NULL);
    }
}

static void start_session(SessionState *state, GDBusMethodInvocation *invocation) {
    if (state->started) {
        g_dbus_method_invocation_return_value(invocation, NULL);
        return;
    }

    if (g_srv.warm_portal.ready &&
        state->portal_session &&
        strcmp(state->portal_session, g_srv.warm_portal.session_handle) == 0) {
        log_msg("Using warm portal streams (%d streams)", g_srv.warm_portal.num_streams);
        state->started = TRUE;
        g_dbus_method_invocation_return_value(invocation, NULL);
        g_idle_add(emit_session_warm_idle, state);
        return;
    }

    /* Non-warm standalone ScreenCast fallback */
    uint32_t cm = 2;
    if (state->streams->len > 0) {
        StreamState *first = g_ptr_array_index(state->streams, 0);
        if (first->cursor_mode == 0) cm = 1;
        else if (first->cursor_mode == 2) cm = 4;
    }

    GVariantBuilder sc_b;
    g_variant_builder_init(&sc_b, G_VARIANT_TYPE("a{sv}"));
    char *t_ss = new_token("sc_ss");
    g_variant_builder_add(&sc_b, "{sv}", "handle_token", g_variant_new_string(t_ss));
    g_variant_builder_add(&sc_b, "{sv}", "types", g_variant_new_uint32(1));
    g_variant_builder_add(&sc_b, "{sv}", "multiple", g_variant_new_boolean(state->streams->len > 1));
    g_variant_builder_add(&sc_b, "{sv}", "cursor_mode", g_variant_new_uint32(cm));
    g_free(t_ss);

    GVariant *res = NULL;
    int code = portal_request(
        PORTAL_SC_IFACE, "SelectSources",
        g_variant_new("(o@a{sv})", state->portal_session, g_variant_builder_end(&sc_b)),
        60000, &res, NULL);
    if (res) { g_variant_unref(res); res = NULL; }
    if (code != 0) {
        g_dbus_method_invocation_return_dbus_error(
            invocation, "org.freedesktop.DBus.Error.Failed", "SelectSources failed");
        return;
    }

    const char *start_iface = state->rd_path ? PORTAL_RD_IFACE : PORTAL_SC_IFACE;
    GVariantBuilder st_b;
    g_variant_builder_init(&st_b, G_VARIANT_TYPE("a{sv}"));
    char *t_st = new_token("start");
    g_variant_builder_add(&st_b, "{sv}", "handle_token", g_variant_new_string(t_st));
    g_free(t_st);

    code = portal_request(
        start_iface, "Start",
        g_variant_new("(os@a{sv})", state->portal_session, "", g_variant_builder_end(&st_b)),
        60000, &res, NULL);
    if (code != 0) {
        if (res) g_variant_unref(res);
        g_dbus_method_invocation_return_dbus_error(
            invocation, "org.freedesktop.DBus.Error.Cancelled", "Portal Start failed/cancelled");
        return;
    }

    WarmPortal tmp;
    memset(&tmp, 0, sizeof(tmp));
    parse_warm_streams(res, &tmp);
    if (res) g_variant_unref(res);

    state->started = TRUE;
    g_dbus_method_invocation_return_value(invocation, NULL);

    for (guint i = 0; i < state->streams->len && (int)i < tmp.num_streams; i++) {
        StreamState *st = g_ptr_array_index(state->streams, i);
        emit_warm_stream(st, &tmp.streams[i]);
    }
}

/* ---------------- Keyboard Mapping & Unicode Input ---------------- */

static void portal_notify_keycode(const char *ps, uint32_t keycode, gboolean pressed) {
    portal_enqueue_generic(
        "NotifyKeyboardKeycode",
        g_variant_new("(oa{sv}iu)", ps, NULL, (gint32)keycode, pressed ? 1u : 0u));
}

static void portal_notify_keysym(const char *ps, uint32_t keysym, gboolean pressed) {
    portal_enqueue_generic(
        "NotifyKeyboardKeysym",
        g_variant_new("(oa{sv}iu)", ps, NULL, (gint32)keysym, pressed ? 1u : 0u));
}

static void update_remote_modifier(SessionState *state, uint32_t evdev_code, gboolean pressed) {
    switch (evdev_code) {
        case KEY_LEFTSHIFT:  state->remote_lshift = pressed; break;
        case KEY_RIGHTSHIFT: state->remote_rshift = pressed; break;
        case KEY_LEFTCTRL:   state->remote_lctrl  = pressed; break;
        case KEY_RIGHTCTRL:  state->remote_rctrl  = pressed; break;
        case KEY_LEFTALT:    state->remote_lalt   = pressed; break;
        case KEY_RIGHTALT:   state->remote_ralt   = pressed; break;
        case KEY_LEFTMETA:   state->remote_lmeta  = pressed; break;
        case KEY_RIGHTMETA:  state->remote_rmeta  = pressed; break;
        default: break;
    }
}

static gboolean remote_shift_held(const SessionState *state) {
    return state->remote_lshift || state->remote_rshift;
}

static gboolean remote_ctrl_held(const SessionState *state) {
    return state->remote_lctrl || state->remote_rctrl;
}

static gboolean remote_alt_meta_held(const SessionState *state) {
    return state->remote_lalt || state->remote_ralt ||
           state->remote_lmeta || state->remote_rmeta;
}

static void flush_deferred_mods(SessionState *state) {
    if (state->deferred_mod_timer) {
        g_source_remove(state->deferred_mod_timer);
        state->deferred_mod_timer = 0;
    }
    if (state->deferred_mod_count <= 0) return;
    int n = state->deferred_mod_count;
    uint32_t mods[2];
    for (int i = 0; i < n; i++) mods[i] = state->deferred_mods[i];
    state->deferred_mod_count = 0;
    if (state->portal_session) {
        for (int i = 0; i < n; i++) {
            portal_notify_keycode(state->portal_session, mods[i], TRUE);
        }
    }
}

static gboolean on_deferred_mod_timeout(gpointer user_data) {
    SessionState *state = user_data;
    state->deferred_mod_timer = 0;
    flush_deferred_mods(state);
    return G_SOURCE_REMOVE;
}

static void push_deferred_mod(SessionState *state, uint32_t keycode) {
    if (state->deferred_mod_count < 2) {
        state->deferred_mods[state->deferred_mod_count++] = keycode;
    }
    if (state->deferred_mod_timer) {
        g_source_remove(state->deferred_mod_timer);
    }
    state->deferred_mod_timer = g_timeout_add(
        DEFERRED_MOD_TIMEOUT_MS, on_deferred_mod_timeout, state);
}

static gboolean drop_deferred_mod(SessionState *state, uint32_t keycode) {
    for (int i = 0; i < state->deferred_mod_count; i++) {
        if (state->deferred_mods[i] == keycode) {
            if (i == 0 && state->deferred_mod_count == 2) {
                state->deferred_mods[0] = state->deferred_mods[1];
            }
            state->deferred_mod_count--;
            if (state->deferred_mod_count == 0 && state->deferred_mod_timer) {
                g_source_remove(state->deferred_mod_timer);
                state->deferred_mod_timer = 0;
            }
            return TRUE;
        }
    }
    return FALSE;
}

static void release_synth_shift(SessionState *state) {
    if (!state->synth_shift_active) return;
    if (state->portal_session && !remote_shift_held(state)) {
        portal_notify_keycode(state->portal_session, KEY_LEFTSHIFT, FALSE);
    }
    state->synth_shift_active = FALSE;
}

static void record_active_keysym(SessionState *state, uint32_t keysym,
                                 uint32_t evdev_code, int need_shift) {
    for (int i = 0; i < state->num_active_keysyms; i++) {
        if (state->active_keysyms[i].keysym == keysym) {
            state->active_keysyms[i].evdev_code = evdev_code;
            state->active_keysyms[i].need_shift = need_shift;
            return;
        }
    }
    if (state->num_active_keysyms >= MAX_ACTIVE_KEYSYMS) {
        memmove(&state->active_keysyms[0], &state->active_keysyms[1],
                (MAX_ACTIVE_KEYSYMS - 1) * sizeof(ActiveKeysym));
        state->num_active_keysyms = MAX_ACTIVE_KEYSYMS - 1;
    }
    ActiveKeysym *ak = &state->active_keysyms[state->num_active_keysyms++];
    ak->keysym = keysym;
    ak->evdev_code = evdev_code;
    ak->need_shift = need_shift;
}

static gboolean remove_active_keysym(SessionState *state, uint32_t keysym, uint32_t *out_evdev) {
    for (int i = 0; i < state->num_active_keysyms; i++) {
        if (state->active_keysyms[i].keysym == keysym) {
            if (out_evdev) *out_evdev = state->active_keysyms[i].evdev_code;
            if (i + 1 < state->num_active_keysyms) {
                memmove(&state->active_keysyms[i], &state->active_keysyms[i + 1],
                        (size_t)(state->num_active_keysyms - i - 1) * sizeof(ActiveKeysym));
            }
            state->num_active_keysyms--;
            return TRUE;
        }
    }
    return FALSE;
}

static gboolean has_active_shifted_keysym(const SessionState *state) {
    for (int i = 0; i < state->num_active_keysyms; i++) {
        if (state->active_keysyms[i].need_shift)
            return TRUE;
    }
    return FALSE;
}

static char *klipper_get_clipboard(void) {
    GError *err = NULL;
    GVariant *ret = g_dbus_connection_call_sync(
        g_srv.conn,
        KLIPPER_BUS,
        KLIPPER_PATH,
        KLIPPER_IFACE,
        "getClipboardContents",
        NULL,
        G_VARIANT_TYPE("(s)"),
        G_DBUS_CALL_FLAGS_NONE,
        1000,
        NULL,
        &err);
    if (!ret) {
        if (err) g_error_free(err);
        return NULL;
    }
    const gchar *s = NULL;
    g_variant_get(ret, "(&s)", &s);
    char *copy = s ? g_strdup(s) : NULL;
    g_variant_unref(ret);
    return copy;
}

static gboolean klipper_set_clipboard(const char *text) {
    GError *err = NULL;
    GVariant *ret = g_dbus_connection_call_sync(
        g_srv.conn,
        KLIPPER_BUS,
        KLIPPER_PATH,
        KLIPPER_IFACE,
        "setClipboardContents",
        g_variant_new("(s)", text),
        NULL,
        G_DBUS_CALL_FLAGS_NONE,
        1000,
        NULL,
        &err);
    if (!ret) {
        if (g_srv.debug_input && err)
            log_msg("Klipper setClipboardContents failed: %s", err->message);
        if (err) g_error_free(err);
        return FALSE;
    }
    g_variant_unref(ret);
    return TRUE;
}

static gboolean wl_copy_set_clipboard(const char *text) {
    gchar *argv[] = { "wl-copy", "--type", "text/plain;charset=utf-8", NULL };
    gint stdin_fd = -1;
    GError *err = NULL;
    if (!g_spawn_async_with_pipes(
            NULL, argv, NULL,
            G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
            NULL, NULL, NULL, &stdin_fd, NULL, NULL, &err)) {
        if (g_srv.debug_input && err)
            log_msg("wl-copy fallback unavailable: %s", err->message);
        if (err) g_error_free(err);
        return FALSE;
    }
    size_t len = strlen(text);
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(stdin_fd, text + off, len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            break;
        }
        off += (size_t)w;
    }
    close(stdin_fd);
    return (off == len);
}

static gboolean on_clipboard_restore_timeout(gpointer user_data) {
    SessionState *state = user_data;
    state->clipboard_restore_timer = 0;
    if (state->saved_clipboard && state->last_injected_text) {
        char *cur = klipper_get_clipboard();
        if (cur && strcmp(cur, state->last_injected_text) == 0) {
            klipper_set_clipboard(state->saved_clipboard);
            if (g_srv.debug_input)
                log_msg("Restored previous clipboard contents");
        }
        g_free(cur);
    }
    g_clear_pointer(&state->saved_clipboard, g_free);
    g_clear_pointer(&state->last_injected_text, g_free);
    return G_SOURCE_REMOVE;
}

static void send_paste_shortcut(SessionState *state) {
    const char *ps = state->portal_session;
    if (!ps) return;

    flush_deferred_mods(state);
    release_synth_shift(state);

    gboolean had_ctrl = state->remote_lctrl || state->remote_rctrl;
    gboolean had_shift = remote_shift_held(state);

    switch (g_srv.paste_shortcut) {
        case PASTE_CTRL_SHIFT_V:
            if (!had_ctrl)  portal_notify_keycode(ps, KEY_LEFTCTRL, TRUE);
            if (!had_shift) portal_notify_keycode(ps, KEY_LEFTSHIFT, TRUE);
            portal_notify_keycode(ps, KEY_V, TRUE);
            portal_notify_keycode(ps, KEY_V, FALSE);
            if (!had_shift) portal_notify_keycode(ps, KEY_LEFTSHIFT, FALSE);
            if (!had_ctrl)  portal_notify_keycode(ps, KEY_LEFTCTRL, FALSE);
            break;
        case PASTE_SHIFT_INSERT:
            if (!had_shift) portal_notify_keycode(ps, KEY_LEFTSHIFT, TRUE);
            portal_notify_keycode(ps, KEY_INSERT, TRUE);
            portal_notify_keycode(ps, KEY_INSERT, FALSE);
            if (!had_shift) portal_notify_keycode(ps, KEY_LEFTSHIFT, FALSE);
            break;
        case PASTE_CTRL_V:
        default:
            if (had_shift) {
                if (state->remote_lshift) portal_notify_keycode(ps, KEY_LEFTSHIFT, FALSE);
                if (state->remote_rshift) portal_notify_keycode(ps, KEY_RIGHTSHIFT, FALSE);
            }
            if (!had_ctrl) portal_notify_keycode(ps, KEY_LEFTCTRL, TRUE);
            portal_notify_keycode(ps, KEY_V, TRUE);
            portal_notify_keycode(ps, KEY_V, FALSE);
            if (!had_ctrl) portal_notify_keycode(ps, KEY_LEFTCTRL, FALSE);
            if (had_shift) {
                if (state->remote_lshift) portal_notify_keycode(ps, KEY_LEFTSHIFT, TRUE);
                if (state->remote_rshift) portal_notify_keycode(ps, KEY_RIGHTSHIFT, TRUE);
            }
            break;
    }
}

static void flush_unicode_buffer(SessionState *state) {
    if (state->unicode_flush_timer) {
        g_source_remove(state->unicode_flush_timer);
        state->unicode_flush_timer = 0;
    }
    if (!state->unicode_buf || state->unicode_buf->len == 0)
        return;

    char *text = g_strdup(state->unicode_buf->str);
    g_string_truncate(state->unicode_buf, 0);

    guint n_raw = state->unicode_raw_keysyms ? state->unicode_raw_keysyms->len : 0;
    uint32_t *raw_copy = NULL;
    if (n_raw > 0) {
        raw_copy = g_memdup2(state->unicode_raw_keysyms->data, n_raw * sizeof(uint32_t));
        g_array_set_size(state->unicode_raw_keysyms, 0);
    }

    if (g_srv.debug_input)
        log_msg("Unicode commit (%zu bytes, %u keysyms): \"%s\"", strlen(text), n_raw, text);

    gboolean used_klipper = FALSE;
    if (!state->saved_clipboard) {
        char *prev = klipper_get_clipboard();
        if (prev && *prev) {
            state->saved_clipboard = prev;
        } else {
            g_free(prev);
        }
    }

    gboolean clip_ok = klipper_set_clipboard(text);
    if (clip_ok) {
        used_klipper = TRUE;
    } else {
        g_clear_pointer(&state->saved_clipboard, g_free);
        clip_ok = wl_copy_set_clipboard(text);
    }

    if (clip_ok) {
        /* Allow compositor to observe the selection update before pasting */
        g_usleep(CLIPBOARD_PASTE_SETTLE_US);
        send_paste_shortcut(state);

        if (used_klipper && state->saved_clipboard) {
            if (state->clipboard_restore_timer) {
                g_source_remove(state->clipboard_restore_timer);
                state->clipboard_restore_timer = 0;
            }
            g_free(state->last_injected_text);
            state->last_injected_text = g_strdup(text);
            state->clipboard_restore_timer = g_timeout_add(
                CLIPBOARD_RESTORE_DELAY_MS, on_clipboard_restore_timeout, state);
        }
    } else if (state->portal_session && raw_copy) {
        log_msg("Clipboard unavailable for Unicode commit; falling back to portal keysym");
        for (guint i = 0; i < n_raw; i++) {
            portal_notify_keysym(state->portal_session, raw_copy[i], TRUE);
            portal_notify_keysym(state->portal_session, raw_copy[i], FALSE);
        }
    }

    g_free(raw_copy);
    g_free(text);
}

static gboolean on_unicode_flush_timeout(gpointer user_data) {
    SessionState *state = user_data;
    if (state->csu_state != CSU_IDLE || state->deferred_mod_count > 0) {
        /* A Ctrl+Shift+U character is mid-sequence; wait briefly so it joins this batch */
        state->unicode_flush_timer = g_timeout_add(
            UNICODE_FLUSH_DELAY_MS, on_unicode_flush_timeout, state);
        return G_SOURCE_REMOVE;
    }
    state->unicode_flush_timer = 0;
    flush_unicode_buffer(state);
    return G_SOURCE_REMOVE;
}

static void csu_reset(SessionState *state) {
    if (state->csu_timer) {
        g_source_remove(state->csu_timer);
        state->csu_timer = 0;
    }
    state->csu_state = CSU_IDLE;
    state->csu_u_down = FALSE;
    state->csu_ctrl_code = 0;
    state->csu_shift_code = 0;
    state->csu_hex_len = 0;
    state->csu_hex[0] = '\0';
    state->csu_num_events = 0;
}

static void csu_abort_and_replay(SessionState *state) {
    if (state->csu_state == CSU_IDLE) return;

    gboolean u_down = state->csu_u_down;
    uint32_t ctrl_code = state->csu_ctrl_code;
    uint32_t shift_code = state->csu_shift_code;
    RawKeyEvent events[CSU_MAX_EVENTS];
    int n_events = state->csu_num_events;
    if (n_events > 0) {
        memcpy(events, state->csu_events, (size_t)n_events * sizeof(RawKeyEvent));
    }

    if (g_srv.debug_input)
        log_msg("Ctrl+Shift+U sequence aborted/replayed (hex='%s', buffered=%d)",
                state->csu_hex, n_events);

    csu_reset(state);
    flush_unicode_buffer(state);
    flush_deferred_mods(state);

    const char *ps = state->portal_session;
    if (!ps) return;

    gboolean ctrl_held = remote_ctrl_held(state);
    gboolean shift_held = remote_shift_held(state);

    if (!ctrl_held && ctrl_code)   portal_notify_keycode(ps, ctrl_code, TRUE);
    if (!shift_held && shift_code) portal_notify_keycode(ps, shift_code, TRUE);
    portal_notify_keycode(ps, KEY_U, TRUE);
    if (!u_down)                   portal_notify_keycode(ps, KEY_U, FALSE);
    if (!shift_held && shift_code) portal_notify_keycode(ps, shift_code, FALSE);
    if (!ctrl_held && ctrl_code)   portal_notify_keycode(ps, ctrl_code, FALSE);

    for (int i = 0; i < n_events; i++) {
        portal_notify_keycode(ps, events[i].keycode, events[i].pressed);
    }
}

static gboolean on_csu_timeout(gpointer user_data) {
    SessionState *state = user_data;
    state->csu_timer = 0;
    csu_abort_and_replay(state);
    return G_SOURCE_REMOVE;
}

static void csu_arm_timer(SessionState *state) {
    if (state->csu_timer) {
        g_source_remove(state->csu_timer);
    }
    state->csu_timer = g_timeout_add(CSU_TIMEOUT_MS, on_csu_timeout, state);
}

static void handle_keyboard_keysym(SessionState *state, uint32_t keysym, gboolean pressed);

static void reset_keyboard_state(SessionState *state) {
    if (!state) return;
    csu_reset(state);
    state->csu_swallow_commit_up = 0;
    if (state->deferred_mod_timer) {
        g_source_remove(state->deferred_mod_timer);
        state->deferred_mod_timer = 0;
    }
    if (state->unicode_flush_timer) {
        g_source_remove(state->unicode_flush_timer);
        state->unicode_flush_timer = 0;
    }
    if (state->clipboard_restore_timer) {
        g_source_remove(state->clipboard_restore_timer);
        state->clipboard_restore_timer = 0;
    }
    if (state->unicode_buf)
        g_string_truncate(state->unicode_buf, 0);
    if (state->unicode_raw_keysyms)
        g_array_set_size(state->unicode_raw_keysyms, 0);
    g_clear_pointer(&state->saved_clipboard, g_free);
    g_clear_pointer(&state->last_injected_text, g_free);

    if (state->portal_session) {
        for (int i = 0; i < state->num_active_keysyms; i++) {
            portal_notify_keycode(state->portal_session,
                                  state->active_keysyms[i].evdev_code, FALSE);
        }
        /* Release any remote modifiers that were already sent down to portal */
        const struct { gboolean held; uint32_t code; } mods[] = {
            { state->remote_lshift, KEY_LEFTSHIFT },
            { state->remote_rshift, KEY_RIGHTSHIFT },
            { state->remote_lctrl,  KEY_LEFTCTRL },
            { state->remote_rctrl,  KEY_RIGHTCTRL },
            { state->remote_lalt,   KEY_LEFTALT },
            { state->remote_ralt,   KEY_RIGHTALT },
            { state->remote_lmeta,  KEY_LEFTMETA },
            { state->remote_rmeta,  KEY_RIGHTMETA },
        };
        for (size_t i = 0; i < sizeof(mods) / sizeof(mods[0]); i++) {
            if (mods[i].held && !drop_deferred_mod(state, mods[i].code)) {
                portal_notify_keycode(state->portal_session, mods[i].code, FALSE);
            }
        }
    }
    state->deferred_mod_count = 0;
    state->num_active_keysyms = 0;
    release_synth_shift(state);
    state->remote_lshift = FALSE;
    state->remote_rshift = FALSE;
    state->remote_lctrl  = FALSE;
    state->remote_rctrl  = FALSE;
    state->remote_lalt   = FALSE;
    state->remote_ralt   = FALSE;
    state->remote_lmeta  = FALSE;
    state->remote_rmeta  = FALSE;
}

static void handle_keyboard_keycode(SessionState *state, uint32_t keycode, gboolean pressed) {
    const char *ps = state->portal_session;
    if (keycode == 0) {
        if (g_srv.debug_input)
            log_msg("NotifyKeyboardKeycode(0, %d) ignored", pressed ? 1 : 0);
        return;
    }

    if (g_srv.debug_input)
        log_msg("NotifyKeyboardKeycode(keycode=%u, pressed=%d) [csu=%d]",
                keycode, pressed ? 1 : 0, (int)state->csu_state);

    if (state->csu_swallow_commit_up) {
        uint32_t swallow = state->csu_swallow_commit_up;
        state->csu_swallow_commit_up = 0;
        if (!pressed && keycode == swallow)
            return;
    }

    if (g_srv.csu_enabled) {
        if (state->csu_state == CSU_WAIT_RELEASE) {
            if (keycode == KEY_U && !pressed) {
                state->csu_u_down = FALSE;
                if (!state->csu_u_down && !remote_ctrl_held(state) && !remote_shift_held(state))
                    state->csu_state = CSU_COLLECT_HEX;
                csu_arm_timer(state);
                return;
            }
            if ((keycode == KEY_LEFTSHIFT || keycode == KEY_RIGHTSHIFT ||
                 keycode == KEY_LEFTCTRL || keycode == KEY_RIGHTCTRL) && !pressed) {
                update_remote_modifier(state, keycode, FALSE);
                if (!drop_deferred_mod(state, keycode)) {
                    portal_notify_keycode(ps, keycode, FALSE);
                }
                if (!state->csu_u_down && !remote_ctrl_held(state) && !remote_shift_held(state))
                    state->csu_state = CSU_COLLECT_HEX;
                csu_arm_timer(state);
                return;
            }
            csu_abort_and_replay(state);
        } else if (state->csu_state == CSU_COLLECT_HEX) {
            char hx = evdev_to_hex_char(keycode);
            if (hx != 0) {
                if (pressed) {
                    if (state->csu_hex_len < CSU_MAX_HEX &&
                        state->csu_num_events < CSU_MAX_EVENTS) {
                        state->csu_hex[state->csu_hex_len++] = hx;
                        state->csu_hex[state->csu_hex_len] = '\0';
                        state->csu_events[state->csu_num_events++] = (RawKeyEvent){ keycode, TRUE };
                        csu_arm_timer(state);
                        return;
                    }
                    csu_abort_and_replay(state);
                } else {
                    if (state->csu_num_events < CSU_MAX_EVENTS) {
                        state->csu_events[state->csu_num_events++] = (RawKeyEvent){ keycode, FALSE };
                    }
                    csu_arm_timer(state);
                    return;
                }
            } else if ((keycode == KEY_ENTER || keycode == KEY_KPENTER || keycode == KEY_SPACE) &&
                       pressed && state->csu_hex_len >= 1) {
                unsigned long cp = strtoul(state->csu_hex, NULL, 16);
                if (cp > 0 && cp <= 0x10fffful && !(cp >= 0xd800ul && cp <= 0xdffful)) {
                    if (g_srv.debug_input)
                        log_msg("Decoded Ctrl+Shift+U hex '%s' -> U+%04lX", state->csu_hex, cp);
                    csu_reset(state);
                    state->csu_swallow_commit_up = keycode;
                    uint32_t sym = 0x01000000u | (uint32_t)cp;
                    handle_keyboard_keysym(state, sym, TRUE);
                    handle_keyboard_keysym(state, sym, FALSE);
                    return;
                }
                csu_abort_and_replay(state);
            } else {
                csu_abort_and_replay(state);
            }
        } else {
            /* CSU_IDLE: check for Ctrl+Shift+U start or Ctrl/Shift defer */
            if (pressed && keycode == KEY_U &&
                remote_ctrl_held(state) && remote_shift_held(state) &&
                !remote_alt_meta_held(state)) {
                if (state->deferred_mod_timer) {
                    g_source_remove(state->deferred_mod_timer);
                    state->deferred_mod_timer = 0;
                }
                state->csu_state = CSU_WAIT_RELEASE;
                state->csu_u_down = TRUE;
                state->csu_ctrl_code = state->remote_lctrl ? KEY_LEFTCTRL : KEY_RIGHTCTRL;
                state->csu_shift_code = state->remote_lshift ? KEY_LEFTSHIFT : KEY_RIGHTSHIFT;
                state->csu_hex_len = 0;
                state->csu_hex[0] = '\0';
                state->csu_num_events = 0;
                csu_arm_timer(state);
                return;
            }
            if (pressed && !remote_alt_meta_held(state) && state->deferred_mod_count < 2) {
                if ((keycode == KEY_LEFTCTRL || keycode == KEY_RIGHTCTRL) &&
                    !remote_ctrl_held(state)) {
                    update_remote_modifier(state, keycode, TRUE);
                    push_deferred_mod(state, keycode);
                    return;
                }
                if ((keycode == KEY_LEFTSHIFT || keycode == KEY_RIGHTSHIFT) &&
                    remote_ctrl_held(state) && !remote_shift_held(state)) {
                    update_remote_modifier(state, keycode, TRUE);
                    push_deferred_mod(state, keycode);
                    return;
                }
            }
        }
    }

    flush_deferred_mods(state);
    if (!g_srv.csu_enabled || !evdev_is_modifier(keycode)) {
        flush_unicode_buffer(state);
    }

    if (evdev_is_modifier(keycode)) {
        update_remote_modifier(state, keycode, pressed);
        if ((keycode == KEY_LEFTSHIFT || keycode == KEY_RIGHTSHIFT) && !pressed) {
            state->synth_shift_active = FALSE;
        }
    } else if (pressed && state->synth_shift_active) {
        /* Clear any leftover synthesized shift before injecting a raw keycode */
        release_synth_shift(state);
    }

    portal_notify_keycode(ps, keycode, pressed);
}

static void handle_keyboard_keysym(SessionState *state, uint32_t keysym, gboolean pressed) {
    const char *ps = state->portal_session;
    if (keysym == 0) {
        if (g_srv.debug_input)
            log_msg("NotifyKeyboardKeysym(0, %d) ignored", pressed ? 1 : 0);
        return;
    }

    csu_abort_and_replay(state);
    flush_deferred_mods(state);

    if (g_srv.keysym_mode == KEYSYM_MODE_PORTAL) {
        if (g_srv.debug_input)
            log_msg("NotifyKeyboardKeysym(keysym=0x%x, pressed=%d) -> portal passthrough",
                    keysym, pressed ? 1 : 0);
        portal_notify_keysym(ps, keysym, pressed);
        return;
    }

    KeysymEvdevMap km;
    if (keysym_to_evdev(keysym, &km)) {
        flush_unicode_buffer(state);

        if (g_srv.debug_input)
            log_msg("NotifyKeyboardKeysym(0x%x, %d) -> evdev=%u shift=%d",
                    keysym, pressed ? 1 : 0, km.evdev_code, km.need_shift);

        if (evdev_is_modifier(km.evdev_code)) {
            update_remote_modifier(state, km.evdev_code, pressed);
            if ((km.evdev_code == KEY_LEFTSHIFT || km.evdev_code == KEY_RIGHTSHIFT) && !pressed) {
                state->synth_shift_active = FALSE;
            }
            portal_notify_keycode(ps, km.evdev_code, pressed);
            return;
        }

        if (pressed) {
            if (km.need_shift) {
                if (!remote_shift_held(state) && !state->synth_shift_active) {
                    portal_notify_keycode(ps, KEY_LEFTSHIFT, TRUE);
                    state->synth_shift_active = TRUE;
                }
            } else if (state->synth_shift_active) {
                release_synth_shift(state);
            }
            portal_notify_keycode(ps, km.evdev_code, TRUE);
            record_active_keysym(state, keysym, km.evdev_code, km.need_shift);
        } else {
            uint32_t evdev_code = km.evdev_code;
            remove_active_keysym(state, keysym, &evdev_code);
            portal_notify_keycode(ps, evdev_code, FALSE);
            if (state->synth_shift_active && !has_active_shifted_keysym(state)) {
                release_synth_shift(state);
            }
        }
        return;
    }

    uint32_t cp = keysym_to_unicode(keysym);
    if (cp >= 0x80u && g_srv.unicode_mode == UNICODE_MODE_CLIPBOARD) {
        if (!pressed) {
            if (g_srv.debug_input)
                log_msg("NotifyKeyboardKeysym(0x%x, 0) -> unicode release ignored", keysym);
            return;
        }
        char utf8[8];
        int n = g_unichar_to_utf8((gunichar)cp, utf8);
        if (n > 0) {
            if (!state->unicode_buf)
                state->unicode_buf = g_string_new(NULL);
            if (!state->unicode_raw_keysyms)
                state->unicode_raw_keysyms = g_array_new(FALSE, FALSE, sizeof(uint32_t));
            g_string_append_len(state->unicode_buf, utf8, n);
            g_array_append_val(state->unicode_raw_keysyms, keysym);

            if (g_srv.debug_input)
                log_msg("NotifyKeyboardKeysym(0x%x, 1) -> buffered U+%04X (buf_len=%zu)",
                        keysym, cp, state->unicode_buf->len);

            if (state->unicode_buf->len >= 512) {
                flush_unicode_buffer(state);
            } else {
                if (state->unicode_flush_timer)
                    g_source_remove(state->unicode_flush_timer);
                state->unicode_flush_timer = g_timeout_add(
                    UNICODE_FLUSH_DELAY_MS, on_unicode_flush_timeout, state);
            }
            return;
        }
    }

    flush_unicode_buffer(state);
    if (g_srv.debug_input)
        log_msg("NotifyKeyboardKeysym(0x%x, %d) -> portal fallback",
                keysym, pressed ? 1 : 0);
    portal_notify_keysym(ps, keysym, pressed);
}

/* ---------------- RemoteDesktop ---------------- */

static GVariant *handle_rd_session_prop(GDBusConnection *conn, const gchar *sender,
                                        const gchar *path, const gchar *iface,
                                        const gchar *prop_name, GError **err, gpointer user_data) {
    (void)conn; (void)sender; (void)iface; (void)err; (void)user_data;
    SessionState *state = g_hash_table_lookup(g_srv.rd_sessions, path);
    if (state && strcmp(prop_name, "SessionId") == 0)
        return g_variant_new_string(state->id);
    return NULL;
}

static void handle_rd_session(GDBusConnection *conn, const gchar *sender,
                              const gchar *path, const gchar *iface,
                              const gchar *method, GVariant *params,
                              GDBusMethodInvocation *invocation, gpointer user_data) {
    (void)conn; (void)sender; (void)iface; (void)user_data;
    SessionState *state = g_hash_table_lookup(g_srv.rd_sessions, path);
    if (!state) {
        g_dbus_method_invocation_return_dbus_error(
            invocation, "org.freedesktop.DBus.Error.Failed", "Unknown session");
        return;
    }

    const char *ps = state->portal_session;

    if (strcmp(method, "Start") == 0) {
        start_session(state, invocation);
    } else if (strcmp(method, "Stop") == 0) {
        log_msg("RemoteDesktop.Session.Stop %s", path);
        stop_session(state);
        g_dbus_method_invocation_return_value(invocation, NULL);
    } else if (strcmp(method, "NotifyKeyboardKeycode") == 0) {
        guint32 keycode = 0;
        gboolean pressed = FALSE;
        g_variant_get(params, "(ub)", &keycode, &pressed);
        handle_keyboard_keycode(state, keycode, pressed);
        g_dbus_method_invocation_return_value(invocation, NULL);
    } else if (strcmp(method, "NotifyKeyboardKeysym") == 0) {
        guint32 keysym = 0;
        gboolean pressed = FALSE;
        g_variant_get(params, "(ub)", &keysym, &pressed);
        handle_keyboard_keysym(state, keysym, pressed);
        g_dbus_method_invocation_return_value(invocation, NULL);
    } else if (strcmp(method, "NotifyPointerButton") == 0) {
        gint32 button = 0;
        gboolean pressed = FALSE;
        g_variant_get(params, "(ib)", &button, &pressed);
        csu_abort_and_replay(state);
        flush_deferred_mods(state);
        if (pressed) flush_unicode_buffer(state);
        if (g_srv.debug_input)
            log_msg("NotifyPointerButton(button=%d, pressed=%d)", button, pressed ? 1 : 0);
        portal_enqueue_generic(
            "NotifyPointerButton",
            g_variant_new("(oa{sv}iu)", ps, NULL, button, pressed ? 1u : 0u));
        g_dbus_method_invocation_return_value(invocation, NULL);
    } else if (strcmp(method, "NotifyPointerMotionRelative") == 0) {
        gdouble dx = 0.0, dy = 0.0;
        g_variant_get(params, "(dd)", &dx, &dy);
        portal_enqueue_motion_rel(ps, dx, dy);
        g_dbus_method_invocation_return_value(invocation, NULL);
    } else if (strcmp(method, "NotifyPointerMotionAbsolute") == 0) {
        const gchar *stream_path = NULL;
        gdouble x = 0.0, y = 0.0;
        g_variant_get(params, "(&sdd)", &stream_path, &x, &y);
        StreamState *st = g_hash_table_lookup(g_srv.streams, stream_path);
        guint32 pw_node = st ? st->node_id : 0;
        portal_enqueue_motion_abs(ps, pw_node, x, y);
        g_dbus_method_invocation_return_value(invocation, NULL);
    } else if (strcmp(method, "NotifyPointerAxis") == 0) {
        gdouble dx = 0.0, dy = 0.0;
        guint32 flags = 0;
        g_variant_get(params, "(ddu)", &dx, &dy, &flags);
        flush_deferred_mods(state);
        if (g_srv.invert_scroll) {
            dx = -dx;
            dy = -dy;
        }
        if (g_srv.debug_input)
            log_msg("NotifyPointerAxis(dx=%.2f, dy=%.2f, flags=%u, invert=%d)",
                    dx, dy, flags, g_srv.invert_scroll ? 1 : 0);
        GVariantBuilder opts_b;
        g_variant_builder_init(&opts_b, G_VARIANT_TYPE("a{sv}"));
        if (flags & 1u) {
            g_variant_builder_add(&opts_b, "{sv}", "finish", g_variant_new_boolean(TRUE));
        }
        portal_enqueue_generic(
            "NotifyPointerAxis",
            g_variant_new("(o@a{sv}dd)", ps, g_variant_builder_end(&opts_b), dx, dy));
        g_dbus_method_invocation_return_value(invocation, NULL);
    } else if (strcmp(method, "NotifyPointerAxisDiscrete") == 0) {
        guint32 axis = 0;
        gint32 steps = 0;
        g_variant_get(params, "(ui)", &axis, &steps);
        flush_deferred_mods(state);
        if (g_srv.invert_scroll) {
            steps = -steps;
        }
        if (g_srv.debug_input)
            log_msg("NotifyPointerAxisDiscrete(axis=%u, steps=%d, invert=%d)",
                    axis, steps, g_srv.invert_scroll ? 1 : 0);
        portal_enqueue_generic(
            "NotifyPointerAxisDiscrete",
            g_variant_new("(oa{sv}ui)", ps, NULL, axis, steps));
        g_dbus_method_invocation_return_value(invocation, NULL);
    } else {
        if (g_srv.debug_input)
            log_msg("RemoteDesktop.Session unknown method: %s", method);
        g_dbus_method_invocation_return_dbus_error(
            invocation, "org.freedesktop.DBus.Error.UnknownMethod", method);
    }
}

static void handle_remote_desktop(GDBusConnection *conn, const gchar *sender,
                                  const gchar *path, const gchar *iface,
                                  const gchar *method, GVariant *params,
                                  GDBusMethodInvocation *invocation, gpointer user_data) {
    (void)conn; (void)sender; (void)path; (void)iface; (void)params; (void)user_data;

    if (strcmp(method, "CreateSession") != 0) {
        g_dbus_method_invocation_return_dbus_error(
            invocation, "org.freedesktop.DBus.Error.UnknownMethod", method);
        return;
    }

    GError *err = NULL;
    if (!ensure_warm_portal(&err)) {
        log_msg("ensure_warm_portal failed: %s", err ? err->message : "unknown");
        g_dbus_method_invocation_return_dbus_error(
            invocation, "org.freedesktop.DBus.Error.Failed",
            err ? err->message : "ensure_warm_portal failed");
        if (err) g_error_free(err);
        return;
    }

    uint32_t id_num = g_srv.next_id++;
    char *sid = g_strdup_printf("uuyc_session_%u", id_num);
    char *rd_path = g_strdup_printf("/org/gnome/Mutter/RemoteDesktop/Session/u%u", id_num);

    SessionState *state = g_new0(SessionState, 1);
    state->id = sid;
    state->rd_path = rd_path;
    state->portal_session = g_strdup(g_srv.warm_portal.session_handle);
    state->streams = g_ptr_array_new();

    g_hash_table_insert(g_srv.rd_sessions, state->rd_path, state);
    g_hash_table_insert(g_srv.rd_by_id, state->id, state);

    log_msg("RemoteDesktop.CreateSession -> %s (warm portal=%s)", rd_path, state->portal_session);
    export_object(rd_path, "org.gnome.Mutter.RemoteDesktop.Session",
                  handle_rd_session, handle_rd_session_prop);
    g_dbus_method_invocation_return_value(invocation, g_variant_new("(o)", rd_path));
}

/* ---------------- ScreenCast & Stream ---------------- */

static GVariant *handle_stream_prop(GDBusConnection *conn, const gchar *sender,
                                    const gchar *path, const gchar *iface,
                                    const gchar *prop_name, GError **err, gpointer user_data) {
    (void)conn; (void)sender; (void)iface; (void)err; (void)user_data;
    StreamState *st = g_hash_table_lookup(g_srv.streams, path);
    if (st && strcmp(prop_name, "Parameters") == 0) {
        GVariantBuilder b;
        g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
        g_variant_builder_add(&b, "{sv}", "position", g_variant_new("(ii)", st->pos_x, st->pos_y));
        g_variant_builder_add(&b, "{sv}", "size", g_variant_new("(ii)", st->size_w, st->size_h));
        return g_variant_builder_end(&b);
    }
    return NULL;
}

static void handle_stream(GDBusConnection *conn, const gchar *sender,
                          const gchar *path, const gchar *iface,
                          const gchar *method, GVariant *params,
                          GDBusMethodInvocation *invocation, gpointer user_data) {
    (void)conn; (void)sender; (void)iface; (void)params; (void)user_data;
    StreamState *st = g_hash_table_lookup(g_srv.streams, path);

    if (strcmp(method, "Start") == 0) {
        g_dbus_method_invocation_return_value(invocation, NULL);
        if (st && st->node_id == 0 && g_srv.warm_portal.ready &&
            st->session && st->session->portal_session &&
            strcmp(st->session->portal_session, g_srv.warm_portal.session_handle) == 0) {
            int idx = match_warm_stream(st, &g_srv.warm_portal, NULL);
            if (idx >= 0) {
                EmitOneCtx *ctx = g_new0(EmitOneCtx, 1);
                ctx->st = st;
                ctx->ws = g_srv.warm_portal.streams[idx];
                g_idle_add(emit_one_warm_idle, ctx);
            }
        }
    } else if (strcmp(method, "Stop") == 0) {
        g_dbus_method_invocation_return_value(invocation, NULL);
    } else {
        g_dbus_method_invocation_return_dbus_error(
            invocation, "org.freedesktop.DBus.Error.UnknownMethod", method);
    }
}

static void handle_sc_session(GDBusConnection *conn, const gchar *sender,
                              const gchar *path, const gchar *iface,
                              const gchar *method, GVariant *params,
                              GDBusMethodInvocation *invocation, gpointer user_data) {
    (void)conn; (void)sender; (void)iface; (void)user_data;
    SessionState *state = g_hash_table_lookup(g_srv.sc_sessions, path);
    if (!state) {
        g_dbus_method_invocation_return_dbus_error(
            invocation, "org.freedesktop.DBus.Error.Failed", "Unknown SC session");
        return;
    }

    if (strcmp(method, "RecordMonitor") == 0) {
        const gchar *connector = NULL;
        GVariant *props = NULL;
        g_variant_get(params, "(&s@a{sv})", &connector, &props);

        guint32 cm = 1;
        if (props) {
            g_variant_lookup(props, "cursor-mode", "u", &cm);
            g_variant_unref(props);
        }

        uint32_t id_num = g_srv.next_id++;
        StreamState *st = g_new0(StreamState, 1);
        st->path = g_strdup_printf("/org/gnome/Mutter/ScreenCast/Stream/u%u", id_num);
        st->connector = g_strdup(connector);
        st->cursor_mode = (int)cm;
        st->pos_x = 0;
        st->pos_y = 0;
        st->size_w = 1920;
        st->size_h = 1080;
        st->session = state;

        OutputInfo outputs[MAX_OUTPUTS];
        int n = query_wayland_outputs(outputs, MAX_OUTPUTS);
        for (int i = 0; i < n; i++) {
            if (strcmp(outputs[i].name, connector) == 0) {
                st->pos_x = outputs[i].logical_x;
                st->pos_y = outputs[i].logical_y;
                st->size_w = outputs[i].width;
                st->size_h = outputs[i].height;
                break;
            }
        }

        g_ptr_array_add(state->streams, st);
        g_hash_table_insert(g_srv.streams, st->path, st);
        export_object(st->path, "org.gnome.Mutter.ScreenCast.Stream",
                      handle_stream, handle_stream_prop);
        log_msg("ScreenCast.Session.RecordMonitor(%s, cursor=%d) -> %s",
                connector, st->cursor_mode, st->path);
        g_dbus_method_invocation_return_value(invocation, g_variant_new("(o)", st->path));
    } else if (strcmp(method, "Start") == 0) {
        start_session(state, invocation);
    } else if (strcmp(method, "Stop") == 0) {
        stop_session(state);
        g_dbus_method_invocation_return_value(invocation, NULL);
    } else {
        g_dbus_method_invocation_return_dbus_error(
            invocation, "org.freedesktop.DBus.Error.UnknownMethod", method);
    }
}

static void handle_screen_cast(GDBusConnection *conn, const gchar *sender,
                               const gchar *path, const gchar *iface,
                               const gchar *method, GVariant *params,
                               GDBusMethodInvocation *invocation, gpointer user_data) {
    (void)conn; (void)sender; (void)path; (void)iface; (void)user_data;

    if (strcmp(method, "CreateSession") != 0) {
        g_dbus_method_invocation_return_dbus_error(
            invocation, "org.freedesktop.DBus.Error.UnknownMethod", method);
        return;
    }

    GVariant *props = NULL;
    g_variant_get(params, "(@a{sv})", &props);
    const gchar *rd_sid = NULL;
    if (props) g_variant_lookup(props, "remote-desktop-session-id", "&s", &rd_sid);

    uint32_t id_num = g_srv.next_id++;
    char *sc_path = g_strdup_printf("/org/gnome/Mutter/ScreenCast/Session/u%u", id_num);

    SessionState *state = rd_sid ? g_hash_table_lookup(g_srv.rd_by_id, rd_sid) : NULL;
    if (!state) {
        GVariantBuilder b;
        g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
        char *t1 = new_token("sc_cs");
        char *t2 = new_token("sc_sess");
        g_variant_builder_add(&b, "{sv}", "handle_token", g_variant_new_string(t1));
        g_variant_builder_add(&b, "{sv}", "session_handle_token", g_variant_new_string(t2));
        g_free(t1);
        g_free(t2);

        GVariant *res = NULL;
        int code = portal_request(PORTAL_SC_IFACE, "CreateSession",
                                  g_variant_new("(@a{sv})", g_variant_builder_end(&b)),
                                  60000, &res, NULL);
        const gchar *ps = NULL;
        if (code != 0 || !res || !g_variant_lookup(res, "session_handle", "&s", &ps) || !ps) {
            if (res) g_variant_unref(res);
            if (props) g_variant_unref(props);
            g_free(sc_path);
            g_dbus_method_invocation_return_dbus_error(
                invocation, "org.freedesktop.DBus.Error.Failed", "Portal ScreenCast CreateSession failed");
            return;
        }
        state = g_new0(SessionState, 1);
        state->id = g_strdup_printf("sc_%u", g_srv.next_id);
        state->portal_session = g_strdup(ps);
        state->streams = g_ptr_array_new();
        g_variant_unref(res);
    }

    state->sc_path = sc_path;
    g_hash_table_insert(g_srv.sc_sessions, state->sc_path, state);
    log_msg("ScreenCast.CreateSession(rd=%s) -> %s", rd_sid ? rd_sid : "none", sc_path);
    if (props) g_variant_unref(props);

    export_object(sc_path, "org.gnome.Mutter.ScreenCast.Session", handle_sc_session, NULL);
    g_dbus_method_invocation_return_value(invocation, g_variant_new("(o)", sc_path));
}

/* ---------------- Main & Lifecycle ---------------- */

static void on_name_acquired(GDBusConnection *conn, const gchar *name, gpointer user_data) {
    (void)conn; (void)user_data;
    log_msg("Owned D-Bus name: %s", name);
}

static void on_name_lost(GDBusConnection *conn, const gchar *name, gpointer user_data) {
    (void)conn; (void)user_data;
    log_msg("Lost D-Bus name: %s", name);
}

static gboolean on_idle_warm_portal(gpointer user_data) {
    (void)user_data;
    GError *err = NULL;
    if (!ensure_warm_portal(&err)) {
        log_msg("Warm portal setup failed: %s", err ? err->message : "unknown");
        if (err) g_error_free(err);
    }
    return G_SOURCE_REMOVE;
}

static gboolean on_signal_quit(gpointer user_data) {
    (void)user_data;
    log_msg("Shutting down.");
    if (g_srv.main_loop) g_main_loop_quit(g_srv.main_loop);
    return G_SOURCE_REMOVE;
}

int main(void) {
    memset(&g_srv, 0, sizeof(g_srv));
    g_srv.serial = 1;
    g_srv.next_id = 1;
    g_srv.rd_sessions = g_hash_table_new(g_str_hash, g_str_equal);
    g_srv.rd_by_id = g_hash_table_new(g_str_hash, g_str_equal);
    g_srv.sc_sessions = g_hash_table_new(g_str_hash, g_str_equal);
    g_srv.streams = g_hash_table_new(g_str_hash, g_str_equal);
    g_srv.portal_queue = g_queue_new();

    const char *env_dbg = g_getenv("UUYC_INPUT_DEBUG");
    g_srv.debug_input = (env_dbg && env_dbg[0] == '1');

    const char *env_csu = g_getenv("UUYC_CTRL_SHIFT_U");
    g_srv.csu_enabled = !(env_csu && env_csu[0] == '0');

    const char *env_inv = g_getenv("UUYC_INVERT_SCROLL");
    g_srv.invert_scroll = !(env_inv && env_inv[0] == '0');

    const char *env_ks = g_getenv("UUYC_KEYSYM_MODE");
    if (env_ks && strcmp(env_ks, "portal") == 0)
        g_srv.keysym_mode = KEYSYM_MODE_PORTAL;
    else
        g_srv.keysym_mode = KEYSYM_MODE_EVDEV;

    const char *env_uni = g_getenv("UUYC_UNICODE_MODE");
    if (env_uni && strcmp(env_uni, "portal") == 0)
        g_srv.unicode_mode = UNICODE_MODE_PORTAL;
    else
        g_srv.unicode_mode = UNICODE_MODE_CLIPBOARD;

    const char *env_paste = g_getenv("UUYC_UNICODE_PASTE");
    if (env_paste && strcmp(env_paste, "ctrl_shift_v") == 0)
        g_srv.paste_shortcut = PASTE_CTRL_SHIFT_V;
    else if (env_paste && strcmp(env_paste, "shift_insert") == 0)
        g_srv.paste_shortcut = PASTE_SHIFT_INSERT;
    else
        g_srv.paste_shortcut = PASTE_CTRL_V;

    log_msg("Keyboard mapping config: csu=%d invert_scroll=%d keysym=%s unicode=%s paste=%s debug=%d",
            g_srv.csu_enabled ? 1 : 0,
            g_srv.invert_scroll ? 1 : 0,
            g_srv.keysym_mode == KEYSYM_MODE_EVDEV ? "evdev" : "portal",
            g_srv.unicode_mode == UNICODE_MODE_CLIPBOARD ? "clipboard" : "portal",
            g_srv.paste_shortcut == PASTE_CTRL_SHIFT_V ? "ctrl_shift_v" :
            (g_srv.paste_shortcut == PASTE_SHIFT_INSERT ? "shift_insert" : "ctrl_v"),
            g_srv.debug_input ? 1 : 0);

    GError *err = NULL;
    g_srv.conn = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &err);
    if (!g_srv.conn) {
        fprintf(stderr, "Failed to connect to session bus: %s\n", err ? err->message : "unknown");
        if (err) g_error_free(err);
        return 1;
    }

    /* Do not interfere with real GNOME Mutter */
    GVariant *owner_ret = g_dbus_connection_call_sync(
        g_srv.conn, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
        "NameHasOwner", g_variant_new("(s)", "org.gnome.Mutter.RemoteDesktop"),
        G_VARIANT_TYPE("(b)"), G_DBUS_CALL_FLAGS_NONE, 2000, NULL, NULL);
    if (owner_ret) {
        gboolean owned = FALSE;
        g_variant_get(owner_ret, "(b)", &owned);
        g_variant_unref(owner_ret);
        if (owned) {
            log_msg("org.gnome.Mutter.RemoteDesktop is already owned (real GNOME?). Exiting.");
            return 0;
        }
    }

    g_srv.node_info = g_dbus_node_info_new_for_xml(MUTTER_XML, &err);
    if (!g_srv.node_info) {
        fprintf(stderr, "Failed to parse D-Bus XML: %s\n", err ? err->message : "unknown");
        return 1;
    }

    export_object("/org/gnome/Mutter/DisplayConfig", "org.gnome.Mutter.DisplayConfig",
                  handle_display_config, NULL);
    export_object("/org/gnome/Mutter/RemoteDesktop", "org.gnome.Mutter.RemoteDesktop",
                  handle_remote_desktop, NULL);
    export_object("/org/gnome/Mutter/ScreenCast", "org.gnome.Mutter.ScreenCast",
                  handle_screen_cast, NULL);

    const char *names[3] = {
        "org.gnome.Mutter.DisplayConfig",
        "org.gnome.Mutter.RemoteDesktop",
        "org.gnome.Mutter.ScreenCast",
    };
    for (int i = 0; i < 3; i++) {
        g_bus_own_name_on_connection(
            g_srv.conn, names[i], G_BUS_NAME_OWNER_FLAGS_NONE,
            on_name_acquired, on_name_lost, NULL, NULL);
    }

    FILE *pf = fopen(PID_FILE, "w");
    if (pf) {
        fprintf(pf, "%d", (int)getpid());
        fclose(pf);
    }

    log_msg("Bridge running (pid=%d). Press Ctrl+C to stop.", (int)getpid());
    g_idle_add(on_idle_warm_portal, NULL);

    g_unix_signal_add(SIGINT, on_signal_quit, NULL);
    g_unix_signal_add(SIGTERM, on_signal_quit, NULL);

    g_srv.main_loop = g_main_loop_new(NULL, FALSE);
    g_main_loop_run(g_srv.main_loop);

    unlink(PID_FILE);
    return 0;
}
