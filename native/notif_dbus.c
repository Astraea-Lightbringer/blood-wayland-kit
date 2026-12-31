// Minimal non-blocking `org.freedesktop.Notifications` D-Bus daemon shim.
// Claims the bus name with DBUS_NAME_FLAG_DO_NOT_QUEUE so it yields cleanly if
// another notification daemon (e.g. dunst, mako, quickshell) is already running.

#define _POSIX_C_SOURCE 200809L

#include <dbus/dbus.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BS_NOTIF_QCAP 16u
#define BS_NOTIF_APP_MAX 128u
#define BS_NOTIF_SUM_MAX 256u
#define BS_NOTIF_BODY_MAX 512u

typedef struct {
    uint32_t id;
    int32_t timeout_ms;
    char app[BS_NOTIF_APP_MAX];
    char summary[BS_NOTIF_SUM_MAX];
    char body[BS_NOTIF_BODY_MAX];
} BsNotifEntry;

typedef struct {
    DBusConnection *conn;
    uint32_t next_id;
    uint32_t head;
    uint32_t tail;
    uint32_t count;
    BsNotifEntry queue[BS_NOTIF_QCAP];
} BsNotifCtx;

static void copy_cstr_clean(char *dst, size_t cap, const char *src) {
    if (cap == 0u) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t j = 0u;
    for (size_t i = 0u; src[i] != '\0' && j + 1u < cap; i++) {
        unsigned char c = (unsigned char)src[i];
        // Replace control separator / CR / LF with space so single-line toast stays clean.
        if (c == 0x1Fu || c == '\n' || c == '\r' || c == '\t') {
            dst[j++] = ' ';
        } else {
            dst[j++] = (char)c;
        }
    }
    dst[j] = '\0';
}

static void enqueue_notif(BsNotifCtx *ctx, uint32_t id, const char *app, const char *summary, const char *body, int32_t timeout_ms) {
    if (ctx->count == BS_NOTIF_QCAP) {
        // Drop oldest when ring is full so newest alerts always arrive.
        ctx->head = (ctx->head + 1u) % BS_NOTIF_QCAP;
        ctx->count--;
    }
    BsNotifEntry *e = &ctx->queue[ctx->tail];
    e->id = id;
    if (timeout_ms <= 0) {
        e->timeout_ms = 4500;
    } else if (timeout_ms < 1500) {
        e->timeout_ms = 1500;
    } else if (timeout_ms > 15000) {
        e->timeout_ms = 15000;
    } else {
        e->timeout_ms = timeout_ms;
    }
    copy_cstr_clean(e->app, sizeof(e->app), (app && app[0]) ? app : "Notification");
    copy_cstr_clean(e->summary, sizeof(e->summary), summary ? summary : "");
    copy_cstr_clean(e->body, sizeof(e->body), body ? body : "");
    ctx->tail = (ctx->tail + 1u) % BS_NOTIF_QCAP;
    ctx->count++;
}

static void handle_get_server_info(DBusConnection *conn, DBusMessage *msg) {
    DBusMessage *reply = dbus_message_new_method_return(msg);
    if (!reply) return;
    const char *name = "blood-wayland-kit";
    const char *vendor = "blood-wayland-kit";
    const char *version = "0.1";
    const char *spec = "1.2";
    dbus_message_append_args(
        reply,
        DBUS_TYPE_STRING, &name,
        DBUS_TYPE_STRING, &vendor,
        DBUS_TYPE_STRING, &version,
        DBUS_TYPE_STRING, &spec,
        DBUS_TYPE_INVALID
    );
    dbus_connection_send(conn, reply, NULL);
    dbus_message_unref(reply);
}

static void handle_get_capabilities(DBusConnection *conn, DBusMessage *msg) {
    DBusMessage *reply = dbus_message_new_method_return(msg);
    if (!reply) return;
    DBusMessageIter iter, arr;
    dbus_message_iter_init_append(reply, &iter);
    if (dbus_message_iter_open_container(&iter, DBUS_TYPE_ARRAY, DBUS_TYPE_STRING_AS_STRING, &arr)) {
        const char *c1 = "body";
        const char *c2 = "persistence";
        dbus_message_iter_append_basic(&arr, DBUS_TYPE_STRING, &c1);
        dbus_message_iter_append_basic(&arr, DBUS_TYPE_STRING, &c2);
        dbus_message_iter_close_container(&iter, &arr);
    }
    dbus_connection_send(conn, reply, NULL);
    dbus_message_unref(reply);
}

static void handle_notify(BsNotifCtx *ctx, DBusConnection *conn, DBusMessage *msg) {
    DBusMessageIter args;
    const char *app_name = "";
    uint32_t replaces_id = 0u;
    const char *app_icon = "";
    const char *summary = "";
    const char *body = "";
    int32_t expire_timeout = -1;

    if (dbus_message_iter_init(msg, &args)) {
        if (dbus_message_iter_get_arg_type(&args) == DBUS_TYPE_STRING) {
            dbus_message_iter_get_basic(&args, &app_name);
        }
        if (dbus_message_iter_next(&args) && dbus_message_iter_get_arg_type(&args) == DBUS_TYPE_UINT32) {
            dbus_message_iter_get_basic(&args, &replaces_id);
        }
        if (dbus_message_iter_next(&args) && dbus_message_iter_get_arg_type(&args) == DBUS_TYPE_STRING) {
            dbus_message_iter_get_basic(&args, &app_icon);
            (void)app_icon;
        }
        if (dbus_message_iter_next(&args) && dbus_message_iter_get_arg_type(&args) == DBUS_TYPE_STRING) {
            dbus_message_iter_get_basic(&args, &summary);
        }
        if (dbus_message_iter_next(&args) && dbus_message_iter_get_arg_type(&args) == DBUS_TYPE_STRING) {
            dbus_message_iter_get_basic(&args, &body);
        }
        // Skip actions (as) and hints (a{sv})
        if (dbus_message_iter_next(&args) && dbus_message_iter_next(&args) && dbus_message_iter_next(&args)) {
            if (dbus_message_iter_get_arg_type(&args) == DBUS_TYPE_INT32) {
                dbus_message_iter_get_basic(&args, &expire_timeout);
            }
        }
    }

    uint32_t id = replaces_id > 0u ? replaces_id : ctx->next_id++;
    if (ctx->next_id == 0u) ctx->next_id = 1u;
    enqueue_notif(ctx, id, app_name, summary, body, expire_timeout);

    DBusMessage *reply = dbus_message_new_method_return(msg);
    if (!reply) return;
    dbus_message_append_args(reply, DBUS_TYPE_UINT32, &id, DBUS_TYPE_INVALID);
    dbus_connection_send(conn, reply, NULL);
    dbus_message_unref(reply);
}

static void handle_close_notification(DBusConnection *conn, DBusMessage *msg) {
    DBusMessage *reply = dbus_message_new_method_return(msg);
    if (!reply) return;
    dbus_connection_send(conn, reply, NULL);
    dbus_message_unref(reply);
}

static DBusHandlerResult notif_message_handler(DBusConnection *conn, DBusMessage *msg, void *user_data) {
    BsNotifCtx *ctx = (BsNotifCtx *)user_data;
    if (!ctx || !msg) return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;

    if (dbus_message_is_method_call(msg, "org.freedesktop.Notifications", "Notify")) {
        handle_notify(ctx, conn, msg);
        return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (dbus_message_is_method_call(msg, "org.freedesktop.Notifications", "GetCapabilities")) {
        handle_get_capabilities(conn, msg);
        return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (dbus_message_is_method_call(msg, "org.freedesktop.Notifications", "GetServerInformation")) {
        handle_get_server_info(conn, msg);
        return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (dbus_message_is_method_call(msg, "org.freedesktop.Notifications", "CloseNotification")) {
        handle_close_notification(conn, msg);
        return DBUS_HANDLER_RESULT_HANDLED;
    }
    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
}

static const DBusObjectPathVTable g_notif_vtable = {
    .unregister_function = NULL,
    .message_function = notif_message_handler,
};

int64_t bs_notif_open(void) {
    DBusError err;
    dbus_error_init(&err);

    DBusConnection *conn = dbus_bus_get_private(DBUS_BUS_SESSION, &err);
    if (dbus_error_is_set(&err) || !conn) {
        dbus_error_free(&err);
        return 0;
    }
    dbus_connection_set_exit_on_disconnect(conn, FALSE);

    int ret = dbus_bus_request_name(
        conn,
        "org.freedesktop.Notifications",
        DBUS_NAME_FLAG_DO_NOT_QUEUE,
        &err
    );
    if (dbus_error_is_set(&err) || ret != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER) {
        dbus_error_free(&err);
        dbus_connection_close(conn);
        dbus_connection_unref(conn);
        return 0;
    }

    BsNotifCtx *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) {
        dbus_connection_close(conn);
        dbus_connection_unref(conn);
        return 0;
    }
    ctx->conn = conn;
    ctx->next_id = 1u;

    if (!dbus_connection_register_object_path(conn, "/org/freedesktop/Notifications", &g_notif_vtable, ctx)) {
        free(ctx);
        dbus_connection_close(conn);
        dbus_connection_unref(conn);
        return 0;
    }
    dbus_connection_flush(conn);
    return (int64_t)(uintptr_t)ctx;
}

// Pumps D-Bus non-blockingly and pops one queued notification formatted as:
//   app \x1F summary \x1F body \x1F timeout_ms
// Returns bytes written, or 0 if no notification is queued.
uint64_t bs_notif_poll(int64_t handle, uint8_t *out, uint64_t out_cap) {
    if (handle == 0 || !out || out_cap < 16u) return 0u;
    BsNotifCtx *ctx = (BsNotifCtx *)(uintptr_t)handle;
    if (!ctx->conn) return 0u;

    dbus_connection_read_write(ctx->conn, 0);
    while (dbus_connection_dispatch(ctx->conn) == DBUS_DISPATCH_DATA_REMAINS) {
        // drain pending method calls
    }
    dbus_connection_flush(ctx->conn);

    if (ctx->count == 0u) return 0u;
    BsNotifEntry *e = &ctx->queue[ctx->head];
    char line[1024];
    int n = snprintf(line, sizeof(line), "%s\x1F%s\x1F%s\x1F%d", e->app, e->summary, e->body, (int)e->timeout_ms);
    ctx->head = (ctx->head + 1u) % BS_NOTIF_QCAP;
    ctx->count--;
    if (n <= 0) return 0u;
    size_t len = (size_t)n;
    if (len >= sizeof(line)) len = sizeof(line) - 1u;
    if ((uint64_t)len > out_cap) len = (size_t)out_cap;
    memcpy(out, line, len);
    return (uint64_t)len;
}

void bs_notif_close(int64_t handle) {
    if (handle == 0) return;
    BsNotifCtx *ctx = (BsNotifCtx *)(uintptr_t)handle;
    if (ctx->conn) {
        dbus_connection_close(ctx->conn);
        dbus_connection_unref(ctx->conn);
        ctx->conn = NULL;
    }
    free(ctx);
}
