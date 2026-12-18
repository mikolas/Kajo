#define _GNU_SOURCE
#include "dbus_helpers.h"
#include <string.h>

void
shell_bluetooth_device_free(ShellBluetoothDevice *dev)
{
    if (!dev) return;
    g_free(dev->name);
    g_free(dev->path);
    g_free(dev->icon);
    g_free(dev->address);
    g_free(dev);
}

void
shell_access_point_free(ShellAccessPoint *ap)
{
    if (!ap) return;
    g_free(ap->ssid);
    g_free(ap->path);
    g_free(ap);
}

static void
on_dbus_fire_and_log_reply(GObject *source, GAsyncResult *res, gpointer user_data)
{
    const char *label = user_data;
    g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, &err);
    (void)reply;
    if (err && !g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        g_debug("dbus_helpers: %s failed: %s", label ? label : "call", err->message);
    }
}

/* ─── BlueZ Helpers (Direct GetManagedObjects — zero GDBusObjectManagerClient) ─── */

static void
on_bluez_set_powered_objects_ready(GObject *source, GAsyncResult *res, gpointer user_data)
{
    gboolean powered = GPOINTER_TO_INT(user_data);
    GDBusConnection *bus = G_DBUS_CONNECTION(source);
    g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_finish(bus, res, &err);
    if (!reply)
        return;

    g_autoptr(GVariant) objects = g_variant_get_child_value(reply, 0);
    GVariantIter iter;
    g_variant_iter_init(&iter, objects);
    const gchar *obj_path = NULL;
    GVariant *ifaces = NULL;
    while (g_variant_iter_next(&iter, "{&o@a{sa{sv}}}", &obj_path, &ifaces)) {
        g_autoptr(GVariant) adapter = g_variant_lookup_value(ifaces, "org.bluez.Adapter1", G_VARIANT_TYPE("a{sv}"));
        if (adapter) {
            g_dbus_connection_call(
                bus, "org.bluez", obj_path,
                "org.freedesktop.DBus.Properties", "Set",
                g_variant_new("(ssv)", "org.bluez.Adapter1", "Powered", g_variant_new_boolean(powered)),
                NULL, G_DBUS_CALL_FLAGS_NONE, 5000, NULL,
                on_dbus_fire_and_log_reply, (gpointer)"BlueZ Adapter1.Powered=Set");
        }
        g_variant_unref(ifaces);
    }
}

static void
on_bluez_set_powered_bus_ready(GObject *source G_GNUC_UNUSED, GAsyncResult *res, gpointer user_data)
{
    g_autoptr(GError) err = NULL;
    g_autoptr(GDBusConnection) bus = g_bus_get_finish(res, &err);
    if (!bus)
        return;

    g_dbus_connection_call(
        bus, "org.bluez", "/",
        "org.freedesktop.DBus.ObjectManager", "GetManagedObjects",
        NULL, G_VARIANT_TYPE("(a{oa{sa{sv}}})"),
        G_DBUS_CALL_FLAGS_NONE, 3000, NULL,
        on_bluez_set_powered_objects_ready, user_data);
}

void
shell_dbus_bluez_set_powered_async(gboolean powered)
{
    g_bus_get(G_BUS_TYPE_SYSTEM, NULL, on_bluez_set_powered_bus_ready, GINT_TO_POINTER(powered ? 1 : 0));
}

static void
on_bluez_get_powered_objects_ready(GObject *source, GAsyncResult *res, gpointer user_data)
{
    g_autoptr(GTask) task = user_data;
    g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, &err);
    if (!reply) {
        if (err)
            g_task_return_error(task, g_steal_pointer(&err));
        else
            g_task_return_boolean(task, FALSE);
        return;
    }

    gboolean powered = FALSE;
    g_autoptr(GVariant) objects = g_variant_get_child_value(reply, 0);
    GVariantIter iter;
    g_variant_iter_init(&iter, objects);
    const gchar *obj_path = NULL;
    GVariant *ifaces = NULL;
    while (g_variant_iter_next(&iter, "{&o@a{sa{sv}}}", &obj_path, &ifaces)) {
        g_autoptr(GVariant) adapter = g_variant_lookup_value(ifaces, "org.bluez.Adapter1", G_VARIANT_TYPE("a{sv}"));
        if (adapter) {
            g_autoptr(GVariant) v_pow = g_variant_lookup_value(adapter, "Powered", G_VARIANT_TYPE_BOOLEAN);
            if (v_pow)
                powered = g_variant_get_boolean(v_pow);
            g_variant_unref(ifaces);
            break;
        }
        g_variant_unref(ifaces);
    }

    g_task_return_boolean(task, powered);
}

static void
on_bluez_get_powered_bus_ready(GObject *source G_GNUC_UNUSED, GAsyncResult *res, gpointer user_data)
{
    g_autoptr(GTask) task = user_data;
    g_autoptr(GError) err = NULL;
    g_autoptr(GDBusConnection) bus = g_bus_get_finish(res, &err);
    if (!bus) {
        if (err)
            g_task_return_error(task, g_steal_pointer(&err));
        else
            g_task_return_boolean(task, FALSE);
        return;
    }

    g_dbus_connection_call(
        bus, "org.bluez", "/",
        "org.freedesktop.DBus.ObjectManager", "GetManagedObjects",
        NULL, G_VARIANT_TYPE("(a{oa{sa{sv}}})"),
        G_DBUS_CALL_FLAGS_NONE, 3000, g_task_get_cancellable(task),
        on_bluez_get_powered_objects_ready, g_steal_pointer(&task));
}

void
shell_dbus_bluez_get_powered_async(GCancellable *cancellable,
                                   GAsyncReadyCallback callback,
                                   gpointer user_data)
{
    GTask *task = g_task_new(NULL, cancellable, callback, user_data);
    g_bus_get(G_BUS_TYPE_SYSTEM, cancellable, on_bluez_get_powered_bus_ready, task);
}

gboolean
shell_dbus_bluez_get_powered_finish(GAsyncResult *res, GError **error)
{
    g_return_val_if_fail(G_IS_TASK(res), FALSE);
    return g_task_propagate_boolean(G_TASK(res), error);
}

/* ─── BlueZ Device Action Async ─── */

typedef struct {
    GTask *task;
    gchar *dev_path;
    gchar *action;
} BluezDeviceActionCtx;

static void
bluez_device_action_ctx_free(BluezDeviceActionCtx *ctx)
{
    if (!ctx) return;
    g_clear_object(&ctx->task);
    g_free(ctx->dev_path);
    g_free(ctx->action);
    g_free(ctx);
}

static void
on_bluez_device_call_done(GObject *source, GAsyncResult *res, gpointer user_data)
{
    BluezDeviceActionCtx *ctx = user_data;
    g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, &err);
    (void)reply;

    if (err) {
        g_task_return_error(ctx->task, g_steal_pointer(&err));
    } else if (!g_task_return_error_if_cancelled(ctx->task)) {
        g_task_return_boolean(ctx->task, TRUE);
    }
    bluez_device_action_ctx_free(ctx);
}

static void
on_bluez_device_adapter_prop_ready(GObject *source, GAsyncResult *res, gpointer user_data)
{
    BluezDeviceActionCtx *ctx = user_data;
    GDBusConnection *bus = G_DBUS_CONNECTION(source);
    g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_finish(bus, res, &err);
    if (err) {
        g_task_return_error(ctx->task, g_steal_pointer(&err));
        bluez_device_action_ctx_free(ctx);
        return;
    }
    if (g_task_return_error_if_cancelled(ctx->task)) {
        bluez_device_action_ctx_free(ctx);
        return;
    }

    g_autofree gchar *adapter_path = NULL;
    if (reply) {
        g_autoptr(GVariant) inner = NULL;
        g_variant_get(reply, "(v)", &inner);
        if (inner && g_variant_is_of_type(inner, G_VARIANT_TYPE_OBJECT_PATH))
            adapter_path = g_variant_dup_string(inner, NULL);
    }

    if (adapter_path) {
        g_dbus_connection_call(
            bus, "org.bluez", adapter_path,
            "org.bluez.Adapter1", "RemoveDevice",
            g_variant_new("(o)", ctx->dev_path),
            NULL, G_DBUS_CALL_FLAGS_NONE, 15000, g_task_get_cancellable(ctx->task),
            on_bluez_device_call_done, ctx);
        return;
    }

    g_task_return_new_error(ctx->task, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
                            "BlueZ device adapter path unavailable");
    bluez_device_action_ctx_free(ctx);
}

static void
on_bluez_device_action_bus_ready(GObject *source G_GNUC_UNUSED, GAsyncResult *res, gpointer user_data)
{
    BluezDeviceActionCtx *ctx = user_data;
    g_autoptr(GError) err = NULL;
    g_autoptr(GDBusConnection) bus = g_bus_get_finish(res, &err);
    if (!bus) {
        if (err)
            g_task_return_error(ctx->task, g_steal_pointer(&err));
        else
            g_task_return_new_error(ctx->task, G_IO_ERROR, G_IO_ERROR_FAILED,
                                    "Failed to connect to system D-Bus");
        bluez_device_action_ctx_free(ctx);
        return;
    }
    if (g_task_return_error_if_cancelled(ctx->task)) {
        bluez_device_action_ctx_free(ctx);
        return;
    }

    GCancellable *cancel = g_task_get_cancellable(ctx->task);
    if (g_strcmp0(ctx->action, "RemoveDevice") == 0) {
        const char *dev_sub = strstr(ctx->dev_path, "/dev_");
        if (dev_sub && dev_sub > ctx->dev_path) {
            g_autofree gchar *adapter_path = g_strndup(ctx->dev_path, (gsize)(dev_sub - ctx->dev_path));
            g_dbus_connection_call(
                bus, "org.bluez", adapter_path,
                "org.bluez.Adapter1", "RemoveDevice",
                g_variant_new("(o)", ctx->dev_path),
                NULL, G_DBUS_CALL_FLAGS_NONE, 15000, cancel,
                on_bluez_device_call_done, ctx);
            return;
        }

        g_dbus_connection_call(
            bus, "org.bluez", ctx->dev_path,
            "org.freedesktop.DBus.Properties", "Get",
            g_variant_new("(ss)", "org.bluez.Device1", "Adapter"),
            G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, 5000,
            cancel, on_bluez_device_adapter_prop_ready, ctx);
        return;
    }

    g_dbus_connection_call(
        bus, "org.bluez", ctx->dev_path,
        "org.bluez.Device1", ctx->action,
        NULL, NULL, G_DBUS_CALL_FLAGS_NONE, 15000, cancel,
        on_bluez_device_call_done, ctx);
}

void
shell_dbus_bluez_device_action_async(const char *dev_path,
                                     const char *action,
                                     GCancellable *cancellable,
                                     GAsyncReadyCallback callback,
                                     gpointer user_data)
{
    GTask *task = g_task_new(NULL, cancellable, callback, user_data);
    if (!dev_path || !action) {
        g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                                "Invalid BlueZ device path or action");
        g_object_unref(task);
        return;
    }
    if (g_task_return_error_if_cancelled(task)) {
        g_object_unref(task);
        return;
    }

    BluezDeviceActionCtx *ctx = g_new0(BluezDeviceActionCtx, 1);
    ctx->task = task;
    ctx->dev_path = g_strdup(dev_path);
    ctx->action = g_strdup(action);

    g_bus_get(G_BUS_TYPE_SYSTEM, cancellable, on_bluez_device_action_bus_ready, ctx);
}

gboolean
shell_dbus_bluez_device_action_finish(GAsyncResult *res, GError **error)
{
    g_return_val_if_fail(G_IS_TASK(res), FALSE);
    return g_task_propagate_boolean(G_TASK(res), error);
}

/* ─── NetworkManager WirelessEnabled Async Helpers ─── */

static void
on_nm_set_wireless_bus_ready(GObject *source G_GNUC_UNUSED, GAsyncResult *res, gpointer user_data)
{
    gboolean enabled = GPOINTER_TO_INT(user_data);
    g_autoptr(GError) err = NULL;
    g_autoptr(GDBusConnection) bus = g_bus_get_finish(res, &err);
    if (!bus)
        return;

    g_dbus_connection_call(
        bus, "org.freedesktop.NetworkManager", "/org/freedesktop/NetworkManager",
        "org.freedesktop.DBus.Properties", "Set",
        g_variant_new("(ssv)", "org.freedesktop.NetworkManager",
                      "WirelessEnabled", g_variant_new_boolean(enabled)),
        NULL, G_DBUS_CALL_FLAGS_NONE, 5000, NULL,
        on_dbus_fire_and_log_reply, (gpointer)"NM WirelessEnabled=Set");
}

void
shell_dbus_nm_set_wireless_enabled_async(gboolean enabled)
{
    g_bus_get(G_BUS_TYPE_SYSTEM, NULL, on_nm_set_wireless_bus_ready, GINT_TO_POINTER(enabled ? 1 : 0));
}

static void
on_nm_get_wireless_prop_ready(GObject *source, GAsyncResult *res, gpointer user_data)
{
    g_autoptr(GTask) task = user_data;
    g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, &err);
    if (!reply) {
        if (err)
            g_task_return_error(task, g_steal_pointer(&err));
        else
            g_task_return_boolean(task, FALSE);
        return;
    }

    gboolean enabled = FALSE;
    g_autoptr(GVariant) inner = NULL;
    g_variant_get(reply, "(v)", &inner);
    if (inner && g_variant_is_of_type(inner, G_VARIANT_TYPE_BOOLEAN))
        enabled = g_variant_get_boolean(inner);
    g_task_return_boolean(task, enabled);
}

static void
on_nm_get_wireless_bus_ready(GObject *source G_GNUC_UNUSED, GAsyncResult *res, gpointer user_data)
{
    g_autoptr(GTask) task = user_data;
    g_autoptr(GError) err = NULL;
    g_autoptr(GDBusConnection) bus = g_bus_get_finish(res, &err);
    if (!bus) {
        if (err)
            g_task_return_error(task, g_steal_pointer(&err));
        else
            g_task_return_boolean(task, FALSE);
        return;
    }

    g_dbus_connection_call(
        bus, "org.freedesktop.NetworkManager", "/org/freedesktop/NetworkManager",
        "org.freedesktop.DBus.Properties", "Get",
        g_variant_new("(ss)", "org.freedesktop.NetworkManager", "WirelessEnabled"),
        G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, 3000, g_task_get_cancellable(task),
        on_nm_get_wireless_prop_ready, g_steal_pointer(&task));
}

void
shell_dbus_nm_get_wireless_enabled_async(GCancellable *cancellable,
                                         GAsyncReadyCallback callback,
                                         gpointer user_data)
{
    GTask *task = g_task_new(NULL, cancellable, callback, user_data);
    g_bus_get(G_BUS_TYPE_SYSTEM, cancellable, on_nm_get_wireless_bus_ready, task);
}

gboolean
shell_dbus_nm_get_wireless_enabled_finish(GAsyncResult *res, GError **error)
{
    g_return_val_if_fail(G_IS_TASK(res), FALSE);
    return g_task_propagate_boolean(G_TASK(res), error);
}

/* ─── NetworkManager Saved Connection Lookup (Async) ─── */

typedef struct {
    GTask *task;
    gchar *ssid;
    gchar *found_path;
    guint pending;
    gboolean completed;
} NmFindSavedCtx;

static void
nm_find_saved_ctx_free(NmFindSavedCtx *ctx)
{
    if (!ctx) return;
    g_clear_object(&ctx->task);
    g_free(ctx->ssid);
    g_free(ctx->found_path);
    g_free(ctx);
}

typedef struct {
    NmFindSavedCtx *parent;
    gchar *conn_path;
} NmFindSavedItemCtx;

static void
nm_find_saved_maybe_finish(NmFindSavedCtx *ctx)
{
    if (ctx->pending == 0) {
        if (!ctx->completed) {
            ctx->completed = TRUE;
            g_task_return_pointer(ctx->task, g_steal_pointer(&ctx->found_path), g_free);
        }
        nm_find_saved_ctx_free(ctx);
    }
}

static void
on_nm_conn_settings_ready(GObject *source, GAsyncResult *res, gpointer user_data)
{
    NmFindSavedItemCtx *item = user_data;
    NmFindSavedCtx *ctx = item->parent;
    g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) settings = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, &err);

    if (settings && !ctx->found_path) {
        g_autoptr(GVariant) dict = g_variant_get_child_value(settings, 0);
        g_autoptr(GVariant) wifi = g_variant_lookup_value(dict, "802-11-wireless", G_VARIANT_TYPE("a{sv}"));
        if (wifi) {
            g_autoptr(GVariant) ssid_var = g_variant_lookup_value(wifi, "ssid", G_VARIANT_TYPE("ay"));
            if (ssid_var) {
                gsize n = 0;
                const guint8 *bytes = g_variant_get_fixed_array(ssid_var, &n, sizeof(guint8));
                gsize want_len = strlen(ctx->ssid);
                if (n == want_len && memcmp(bytes, ctx->ssid, n) == 0)
                    ctx->found_path = g_strdup(item->conn_path);
            }
        }
    }

    g_free(item->conn_path);
    g_free(item);
    ctx->pending--;
    nm_find_saved_maybe_finish(ctx);
}

static void
on_nm_list_connections_ready(GObject *source, GAsyncResult *res, gpointer user_data)
{
    NmFindSavedCtx *ctx = user_data;
    GDBusConnection *bus = G_DBUS_CONNECTION(source);
    g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_finish(bus, res, &err);
    if (!reply) {
        ctx->completed = TRUE;
        if (err)
            g_task_return_error(ctx->task, g_steal_pointer(&err));
        else
            g_task_return_pointer(ctx->task, NULL, NULL);
        nm_find_saved_ctx_free(ctx);
        return;
    }

    g_autoptr(GVariant) arr = g_variant_get_child_value(reply, 0);
    GVariantIter iter;
    g_variant_iter_init(&iter, arr);
    const gchar *conn_path = NULL;
    GCancellable *cancel = g_task_get_cancellable(ctx->task);

    ctx->pending = 1; /* guard against synchronous completion inside loop */
    while (g_variant_iter_loop(&iter, "&o", &conn_path)) {
        NmFindSavedItemCtx *item = g_new0(NmFindSavedItemCtx, 1);
        item->parent = ctx;
        item->conn_path = g_strdup(conn_path);
        ctx->pending++;
        g_dbus_connection_call(
            bus, "org.freedesktop.NetworkManager", conn_path,
            "org.freedesktop.NetworkManager.Settings.Connection", "GetSettings", NULL,
            G_VARIANT_TYPE("(a{sa{sv}})"), G_DBUS_CALL_FLAGS_NONE, 3000,
            cancel, on_nm_conn_settings_ready, item);
    }
    ctx->pending--;
    nm_find_saved_maybe_finish(ctx);
}

static void
nm_find_saved_connection_path_async(GDBusConnection *bus,
                                    const char *ssid,
                                    GCancellable *cancellable,
                                    GAsyncReadyCallback callback,
                                    gpointer user_data)
{
    GTask *task = g_task_new(NULL, cancellable, callback, user_data);
    if (!bus || !ssid || !ssid[0]) {
        g_task_return_pointer(task, NULL, NULL);
        g_object_unref(task);
        return;
    }

    NmFindSavedCtx *ctx = g_new0(NmFindSavedCtx, 1);
    ctx->task = task;
    ctx->ssid = g_strdup(ssid);

    g_dbus_connection_call(
        bus, "org.freedesktop.NetworkManager", "/org/freedesktop/NetworkManager/Settings",
        "org.freedesktop.NetworkManager.Settings", "ListConnections", NULL,
        G_VARIANT_TYPE("(ao)"), G_DBUS_CALL_FLAGS_NONE, 3000,
        cancellable, on_nm_list_connections_ready, ctx);
}

static gchar *
nm_find_saved_connection_path_finish(GAsyncResult *res, GError **error)
{
    return g_task_propagate_pointer(G_TASK(res), error);
}

static void
on_has_saved_conn_lookup_done(GObject *source G_GNUC_UNUSED, GAsyncResult *res, gpointer user_data)
{
    g_autoptr(GTask) task = user_data;
    g_autoptr(GError) err = NULL;
    g_autofree gchar *path = nm_find_saved_connection_path_finish(res, &err);
    if (err) {
        g_task_return_error(task, g_steal_pointer(&err));
        return;
    }
    g_task_return_boolean(task, path != NULL);
}

typedef struct {
    GTask *task;
    gchar *ssid;
} NmHasSavedBusCtx;

static void
on_has_saved_conn_bus_ready(GObject *source G_GNUC_UNUSED, GAsyncResult *res, gpointer user_data)
{
    NmHasSavedBusCtx *ctx = user_data;
    g_autoptr(GError) err = NULL;
    g_autoptr(GDBusConnection) bus = g_bus_get_finish(res, &err);
    if (!bus) {
        if (err)
            g_task_return_error(ctx->task, g_steal_pointer(&err));
        else
            g_task_return_boolean(ctx->task, FALSE);
        g_object_unref(ctx->task);
        g_free(ctx->ssid);
        g_free(ctx);
        return;
    }

    GCancellable *cancel = g_task_get_cancellable(ctx->task);
    nm_find_saved_connection_path_async(bus, ctx->ssid, cancel,
                                        on_has_saved_conn_lookup_done, ctx->task);
    g_free(ctx->ssid);
    g_free(ctx);
}

void
shell_dbus_nm_has_saved_connection_async(const char *ssid,
                                         GCancellable *cancellable,
                                         GAsyncReadyCallback callback,
                                         gpointer user_data)
{
    GTask *task = g_task_new(NULL, cancellable, callback, user_data);
    if (!ssid || !ssid[0]) {
        g_task_return_boolean(task, FALSE);
        g_object_unref(task);
        return;
    }

    NmHasSavedBusCtx *ctx = g_new0(NmHasSavedBusCtx, 1);
    ctx->task = task;
    ctx->ssid = g_strdup(ssid);
    g_bus_get(G_BUS_TYPE_SYSTEM, cancellable, on_has_saved_conn_bus_ready, ctx);
}

gboolean
shell_dbus_nm_has_saved_connection_finish(GAsyncResult *res, GError **error)
{
    g_return_val_if_fail(G_IS_TASK(res), FALSE);
    return g_task_propagate_boolean(G_TASK(res), error);
}

/* ─── NetworkManager AP Connect (Pure Async) ─── */

/* NM_802_11_AP_SEC_KEY_MGMT_* bits from NetworkManager's 802.11 AP security flags */
#define NM_AP_KEY_MGMT_PSK    0x100u
#define NM_AP_KEY_MGMT_8021X  0x200u
#define NM_AP_KEY_MGMT_SAE    0x400u

static ShellApSecurity
nm_ap_security_from_flags(guint32 flags, guint32 wpa_flags, guint32 rsn_flags)
{
    guint32 any = wpa_flags | rsn_flags;
    if (any & NM_AP_KEY_MGMT_8021X)
        return SHELL_AP_SEC_UNSUPPORTED;
    if (any & NM_AP_KEY_MGMT_PSK)
        return SHELL_AP_SEC_PSK;
    if (any & NM_AP_KEY_MGMT_SAE)
        return SHELL_AP_SEC_SAE;
    if (flags & 0x1u) /* privacy bit with no WPA/RSN: WEP */
        return SHELL_AP_SEC_UNSUPPORTED;
    return SHELL_AP_SEC_OPEN;
}

typedef struct {
    GDBusConnection *bus;
    GCancellable *cancellable;
    gchar *ap_path;
    gchar *ssid;
    ShellApSecurity security;
    gchar *passphrase;
    gsize passphrase_len;
    gchar *wifi_dev_path;
    guint dev_pending;
    ShellNmConnectDone done;
    gpointer user_data;
} NmConnectCtx;

static void
nm_connect_ctx_scrub_passphrase(NmConnectCtx *ctx)
{
    if (!ctx || !ctx->passphrase)
        return;
    explicit_bzero(ctx->passphrase, ctx->passphrase_len);
    g_clear_pointer(&ctx->passphrase, g_free);
    ctx->passphrase_len = 0;
}

static void
nm_connect_ctx_free(NmConnectCtx *ctx)
{
    if (!ctx) return;
    g_clear_object(&ctx->bus);
    g_clear_object(&ctx->cancellable);
    g_free(ctx->ap_path);
    g_free(ctx->ssid);
    nm_connect_ctx_scrub_passphrase(ctx);
    g_free(ctx->wifi_dev_path);
    g_free(ctx);
}

static void
on_nm_activate_done(GObject *source, GAsyncResult *res, gpointer user_data)
{
    NmConnectCtx *ctx = user_data;
    g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) ret = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, &err);
    (void)ret;
    if (ctx->done)
        ctx->done(err ? err->message : NULL, ctx->user_data);
    nm_connect_ctx_free(ctx);
}

static void
on_nm_connect_saved_ready(GObject *source G_GNUC_UNUSED, GAsyncResult *res, gpointer user_data)
{
    NmConnectCtx *ctx = user_data;
    g_autoptr(GError) err = NULL;
    g_autofree gchar *saved = nm_find_saved_connection_path_finish(res, &err);

    if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED) ||
        g_cancellable_is_cancelled(ctx->cancellable)) {
        if (ctx->done)
            ctx->done("Cancelled", ctx->user_data);
        nm_connect_ctx_free(ctx);
        return;
    }

    if (saved) {
        nm_connect_ctx_scrub_passphrase(ctx);
        g_dbus_connection_call(
            ctx->bus, "org.freedesktop.NetworkManager", "/org/freedesktop/NetworkManager",
            "org.freedesktop.NetworkManager", "ActivateConnection",
            g_variant_new("(ooo)", saved, ctx->wifi_dev_path, ctx->ap_path), G_VARIANT_TYPE("(o)"),
            G_DBUS_CALL_FLAGS_NONE, 30000, ctx->cancellable, on_nm_activate_done, ctx);
        return;
    }

    if (ctx->security == SHELL_AP_SEC_UNSUPPORTED) {
        if (ctx->done)
            ctx->done("This network type (WEP / 802.1X) needs a profile created in NetworkManager", ctx->user_data);
        nm_connect_ctx_free(ctx);
        return;
    }
    if ((ctx->security == SHELL_AP_SEC_PSK || ctx->security == SHELL_AP_SEC_SAE) &&
        (!ctx->passphrase || ctx->passphrase_len < 8)) {
        if (ctx->done)
            ctx->done("Passphrase must be at least 8 characters", ctx->user_data);
        nm_connect_ctx_free(ctx);
        return;
    }

    /* New profile: { connection, 802-11-wireless[, 802-11-wireless-security] } */
    GVariantBuilder settings;
    g_variant_builder_init(&settings, G_VARIANT_TYPE("a{sa{sv}}"));

    GVariantBuilder conn_sec;
    g_variant_builder_init(&conn_sec, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&conn_sec, "{sv}", "type", g_variant_new_string("802-11-wireless"));
    g_variant_builder_add(&conn_sec, "{sv}", "id", g_variant_new_string(ctx->ssid));
    g_variant_builder_add(&settings, "{sa{sv}}", "connection", &conn_sec);

    GVariantBuilder wifi_sec;
    g_variant_builder_init(&wifi_sec, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&wifi_sec, "{sv}", "ssid",
                          g_variant_new_fixed_array(G_VARIANT_TYPE_BYTE, ctx->ssid, strlen(ctx->ssid), 1));
    g_variant_builder_add(&settings, "{sa{sv}}", "802-11-wireless", &wifi_sec);

    if (ctx->security == SHELL_AP_SEC_PSK || ctx->security == SHELL_AP_SEC_SAE) {
        GVariantBuilder sec;
        g_variant_builder_init(&sec, G_VARIANT_TYPE("a{sv}"));
        g_variant_builder_add(&sec, "{sv}", "key-mgmt",
                              g_variant_new_string(ctx->security == SHELL_AP_SEC_SAE ? "sae" : "wpa-psk"));
        g_variant_builder_add(&sec, "{sv}", "psk", g_variant_new_string(ctx->passphrase));
        g_variant_builder_add(&settings, "{sa{sv}}", "802-11-wireless-security", &sec);
    }

    /* Scrub plaintext passphrase from heap immediately after serializing into the D-Bus call */
    GVariant *call_params = g_variant_new("(a{sa{sv}}oo)", &settings, ctx->wifi_dev_path, ctx->ap_path);
    nm_connect_ctx_scrub_passphrase(ctx);

    g_dbus_connection_call(
        ctx->bus, "org.freedesktop.NetworkManager", "/org/freedesktop/NetworkManager",
        "org.freedesktop.NetworkManager", "AddAndActivateConnection",
        call_params, G_VARIANT_TYPE("(oo)"),
        G_DBUS_CALL_FLAGS_NONE, 30000, ctx->cancellable, on_nm_activate_done, ctx);
}

typedef struct {
    NmConnectCtx *parent;
    gchar *dev_path;
} NmConnectDevItem;

static void
nm_connect_maybe_proceed_after_devs(NmConnectCtx *ctx)
{
    if (ctx->dev_pending != 0)
        return;

    if (g_cancellable_is_cancelled(ctx->cancellable)) {
        if (ctx->done)
            ctx->done("Cancelled", ctx->user_data);
        nm_connect_ctx_free(ctx);
        return;
    }

    if (!ctx->wifi_dev_path) {
        if (ctx->done)
            ctx->done("No Wi-Fi device available", ctx->user_data);
        nm_connect_ctx_free(ctx);
        return;
    }

    nm_find_saved_connection_path_async(ctx->bus, ctx->ssid, ctx->cancellable,
                                        on_nm_connect_saved_ready, ctx);
}

static void
on_nm_connect_dev_type_ready(GObject *source, GAsyncResult *res, gpointer user_data)
{
    NmConnectDevItem *item = user_data;
    NmConnectCtx *ctx = item->parent;
    g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, &err);

    if (reply && !ctx->wifi_dev_path) {
        g_autoptr(GVariant) inner = NULL;
        g_variant_get(reply, "(v)", &inner);
        if (inner && g_variant_is_of_type(inner, G_VARIANT_TYPE_UINT32) &&
            g_variant_get_uint32(inner) == 2) {
            ctx->wifi_dev_path = g_strdup(item->dev_path);
        }
    }

    g_free(item->dev_path);
    g_free(item);
    ctx->dev_pending--;
    nm_connect_maybe_proceed_after_devs(ctx);
}

static void
on_nm_connect_get_devices_ready(GObject *source, GAsyncResult *res, gpointer user_data)
{
    NmConnectCtx *ctx = user_data;
    GDBusConnection *bus = G_DBUS_CONNECTION(source);
    g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_finish(bus, res, &err);
    if (!reply) {
        if (ctx->done)
            ctx->done(g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)
                          ? "Cancelled"
                          : "No Wi-Fi device available",
                      ctx->user_data);
        nm_connect_ctx_free(ctx);
        return;
    }

    if (g_cancellable_is_cancelled(ctx->cancellable)) {
        if (ctx->done)
            ctx->done("Cancelled", ctx->user_data);
        nm_connect_ctx_free(ctx);
        return;
    }

    g_autoptr(GVariant) arr = g_variant_get_child_value(reply, 0);
    GVariantIter iter;
    g_variant_iter_init(&iter, arr);
    const gchar *dev_path = NULL;

    ctx->dev_pending = 1;
    while (g_variant_iter_loop(&iter, "&o", &dev_path)) {
        NmConnectDevItem *item = g_new0(NmConnectDevItem, 1);
        item->parent = ctx;
        item->dev_path = g_strdup(dev_path);
        ctx->dev_pending++;
        g_dbus_connection_call(
            bus, "org.freedesktop.NetworkManager", dev_path,
            "org.freedesktop.DBus.Properties", "Get",
            g_variant_new("(ss)", "org.freedesktop.NetworkManager.Device", "DeviceType"),
            G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, 3000, ctx->cancellable,
            on_nm_connect_dev_type_ready, item);
    }
    ctx->dev_pending--;
    nm_connect_maybe_proceed_after_devs(ctx);
}

static void
on_nm_connect_bus_ready(GObject *source G_GNUC_UNUSED, GAsyncResult *res, gpointer user_data)
{
    NmConnectCtx *ctx = user_data;
    g_autoptr(GError) err = NULL;
    ctx->bus = g_bus_get_finish(res, &err);
    if (!ctx->bus) {
        if (ctx->done)
            ctx->done(g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)
                          ? "Cancelled"
                          : "No Wi-Fi device available",
                      ctx->user_data);
        nm_connect_ctx_free(ctx);
        return;
    }

    g_dbus_connection_call(
        ctx->bus, "org.freedesktop.NetworkManager", "/org/freedesktop/NetworkManager",
        "org.freedesktop.NetworkManager", "GetDevices", NULL, G_VARIANT_TYPE("(ao)"),
        G_DBUS_CALL_FLAGS_NONE, 3000, ctx->cancellable,
        on_nm_connect_get_devices_ready, ctx);
}

void
shell_dbus_nm_connect_ap_cancellable_async(const char *ap_path,
                                           const char *ssid,
                                           ShellApSecurity security,
                                           const char *passphrase,
                                           GCancellable *cancellable,
                                           ShellNmConnectDone done,
                                           gpointer user_data)
{
    if (!ap_path || !ssid) {
        if (done)
            done("No Wi-Fi device available", user_data);
        return;
    }
    if (cancellable && g_cancellable_is_cancelled(cancellable)) {
        if (done)
            done("Cancelled", user_data);
        return;
    }

    NmConnectCtx *ctx = g_new0(NmConnectCtx, 1);
    ctx->cancellable = cancellable ? g_object_ref(cancellable) : NULL;
    ctx->ap_path = g_strdup(ap_path);
    ctx->ssid = g_strdup(ssid);
    ctx->security = security;
    if (passphrase) {
        ctx->passphrase_len = strlen(passphrase);
        ctx->passphrase = g_strdup(passphrase);
    }
    ctx->done = done;
    ctx->user_data = user_data;

    g_bus_get(G_BUS_TYPE_SYSTEM, cancellable, on_nm_connect_bus_ready, ctx);
}

void
shell_dbus_nm_connect_ap_async(const char *ap_path,
                               const char *ssid,
                               ShellApSecurity security,
                               const char *passphrase,
                               ShellNmConnectDone done,
                               gpointer user_data)
{
    shell_dbus_nm_connect_ap_cancellable_async(
        ap_path, ssid, security, passphrase, NULL, done, user_data);
}

/* ─── NetworkManager Access Point Enumeration (Pure Async) ─── */

typedef struct {
    GTask *task;
    GDBusConnection *bus;
    GPtrArray *aps;
    guint pending;
    gboolean completed;
} NmGetApsCtx;

static void
nm_get_aps_ctx_free(NmGetApsCtx *ctx)
{
    if (!ctx) return;
    g_clear_object(&ctx->task);
    g_clear_object(&ctx->bus);
    g_clear_pointer(&ctx->aps, g_ptr_array_unref);
    g_free(ctx);
}

static void
nm_get_aps_maybe_finish(NmGetApsCtx *ctx)
{
    if (ctx->pending != 0)
        return;
    if (!ctx->completed) {
        ctx->completed = TRUE;
        if (!g_task_return_error_if_cancelled(ctx->task)) {
            GPtrArray *result = g_steal_pointer(&ctx->aps);
            g_task_return_pointer(ctx->task, result, (GDestroyNotify)g_ptr_array_unref);
        }
    }
    nm_get_aps_ctx_free(ctx);
}

typedef struct {
    NmGetApsCtx *parent;
    gchar *ap_path;
    gboolean is_active;
} NmApPropCtx;

static void
on_nm_ap_props_ready(GObject *source, GAsyncResult *res, gpointer user_data)
{
    NmApPropCtx *item = user_data;
    NmGetApsCtx *ctx = item->parent;
    g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, &err);

    if (reply) {
        g_autoptr(GVariant) dict = g_variant_get_child_value(reply, 0);
        g_autoptr(GVariant) ssid_var = g_variant_lookup_value(dict, "Ssid", G_VARIANT_TYPE("ay"));
        g_autoptr(GVariant) strength_var = g_variant_lookup_value(dict, "Strength", G_VARIANT_TYPE_BYTE);
        g_autoptr(GVariant) flags_var = g_variant_lookup_value(dict, "Flags", G_VARIANT_TYPE_UINT32);
        g_autoptr(GVariant) wpa_var = g_variant_lookup_value(dict, "WpaFlags", G_VARIANT_TYPE_UINT32);
        g_autoptr(GVariant) rsn_var = g_variant_lookup_value(dict, "RsnFlags", G_VARIANT_TYPE_UINT32);

        if (ssid_var) {
            gsize n_elms = 0;
            const guint8 *bytes = g_variant_get_fixed_array(ssid_var, &n_elms, sizeof(guint8));
            if (n_elms > 0) {
                char *ssid_str = g_strndup((const char *)bytes, n_elms);
                if (ssid_str && ssid_str[0] != '\0') {
                    guint32 ap_flags = flags_var ? g_variant_get_uint32(flags_var) : 0;
                    guint32 wpa_flags = wpa_var ? g_variant_get_uint32(wpa_var) : 0;
                    guint32 rsn_flags = rsn_var ? g_variant_get_uint32(rsn_var) : 0;
                    ShellAccessPoint *ap = g_new0(ShellAccessPoint, 1);
                    ap->ssid = ssid_str;
                    ap->path = g_strdup(item->ap_path);
                    ap->strength = strength_var ? g_variant_get_byte(strength_var) : 0;
                    ap->active = item->is_active;
                    ap->security = nm_ap_security_from_flags(ap_flags, wpa_flags, rsn_flags);
                    g_ptr_array_add(ctx->aps, ap);
                } else {
                    g_free(ssid_str);
                }
            }
        }
    }

    g_free(item->ap_path);
    g_free(item);
    ctx->pending--;
    nm_get_aps_maybe_finish(ctx);
}

typedef struct {
    NmGetApsCtx *parent;
    gchar *dev_path;
    gchar *active_ap_path;
} NmWifiDevCtx;

static void
on_nm_wifi_get_aps_ready(GObject *source, GAsyncResult *res, gpointer user_data)
{
    NmWifiDevCtx *wctx = user_data;
    NmGetApsCtx *ctx = wctx->parent;
    GDBusConnection *bus = G_DBUS_CONNECTION(source);
    g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_finish(bus, res, &err);

    GCancellable *cancel = g_task_get_cancellable(ctx->task);
    if (reply && !g_cancellable_is_cancelled(cancel)) {
        g_autoptr(GVariant) arr = g_variant_get_child_value(reply, 0);
        GVariantIter iter;
        g_variant_iter_init(&iter, arr);
        const gchar *ap_path = NULL;

        while (g_variant_iter_loop(&iter, "&o", &ap_path)) {
            NmApPropCtx *item = g_new0(NmApPropCtx, 1);
            item->parent = ctx;
            item->ap_path = g_strdup(ap_path);
            item->is_active = (wctx->active_ap_path && g_strcmp0(ap_path, wctx->active_ap_path) == 0);
            ctx->pending++;
            g_dbus_connection_call(
                bus, "org.freedesktop.NetworkManager", ap_path,
                "org.freedesktop.DBus.Properties", "GetAll",
                g_variant_new("(s)", "org.freedesktop.NetworkManager.AccessPoint"),
                G_VARIANT_TYPE("(a{sv})"), G_DBUS_CALL_FLAGS_NONE, 3000,
                cancel, on_nm_ap_props_ready, item);
        }
    }

    g_free(wctx->dev_path);
    g_free(wctx->active_ap_path);
    g_free(wctx);
    ctx->pending--;
    nm_get_aps_maybe_finish(ctx);
}

static void
on_nm_wifi_active_ap_ready(GObject *source, GAsyncResult *res, gpointer user_data)
{
    NmWifiDevCtx *wctx = user_data;
    NmGetApsCtx *ctx = wctx->parent;
    GDBusConnection *bus = G_DBUS_CONNECTION(source);
    g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_finish(bus, res, &err);

    if (reply) {
        g_autoptr(GVariant) inner = NULL;
        g_variant_get(reply, "(v)", &inner);
        if (inner && g_variant_is_of_type(inner, G_VARIANT_TYPE_OBJECT_PATH))
            wctx->active_ap_path = g_variant_dup_string(inner, NULL);
    }

    GCancellable *cancel = g_task_get_cancellable(ctx->task);
    if (g_cancellable_is_cancelled(cancel)) {
        g_free(wctx->dev_path);
        g_free(wctx->active_ap_path);
        g_free(wctx);
        ctx->pending--;
        nm_get_aps_maybe_finish(ctx);
        return;
    }

    g_dbus_connection_call(
        bus, "org.freedesktop.NetworkManager", wctx->dev_path,
        "org.freedesktop.NetworkManager.Device.Wireless", "GetAccessPoints",
        NULL, G_VARIANT_TYPE("(ao)"), G_DBUS_CALL_FLAGS_NONE, 3000,
        cancel, on_nm_wifi_get_aps_ready, wctx);
}

typedef struct {
    NmGetApsCtx *parent;
    gchar *dev_path;
} NmDevTypeItem;

static void
on_nm_aps_dev_type_ready(GObject *source, GAsyncResult *res, gpointer user_data)
{
    NmDevTypeItem *item = user_data;
    NmGetApsCtx *ctx = item->parent;
    GDBusConnection *bus = G_DBUS_CONNECTION(source);
    g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_finish(bus, res, &err);

    GCancellable *cancel = g_task_get_cancellable(ctx->task);
    if (reply && !g_cancellable_is_cancelled(cancel)) {
        g_autoptr(GVariant) inner = NULL;
        g_variant_get(reply, "(v)", &inner);
        if (inner && g_variant_is_of_type(inner, G_VARIANT_TYPE_UINT32) &&
            g_variant_get_uint32(inner) == 2) {
            NmWifiDevCtx *wctx = g_new0(NmWifiDevCtx, 1);
            wctx->parent = ctx;
            wctx->dev_path = g_strdup(item->dev_path);
            ctx->pending++;
            g_dbus_connection_call(
                bus, "org.freedesktop.NetworkManager", wctx->dev_path,
                "org.freedesktop.DBus.Properties", "Get",
                g_variant_new("(ss)", "org.freedesktop.NetworkManager.Device.Wireless", "ActiveAccessPoint"),
                G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, 3000,
                cancel, on_nm_wifi_active_ap_ready, wctx);
        }
    }

    g_free(item->dev_path);
    g_free(item);
    ctx->pending--;
    nm_get_aps_maybe_finish(ctx);
}

static void
on_nm_aps_get_devices_ready(GObject *source, GAsyncResult *res, gpointer user_data)
{
    NmGetApsCtx *ctx = user_data;
    GDBusConnection *bus = G_DBUS_CONNECTION(source);
    g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_finish(bus, res, &err);
    GCancellable *cancel = g_task_get_cancellable(ctx->task);
    if (!reply || g_cancellable_is_cancelled(cancel)) {
        ctx->pending = 0;
        nm_get_aps_maybe_finish(ctx);
        return;
    }

    g_autoptr(GVariant) arr = g_variant_get_child_value(reply, 0);
    GVariantIter iter;
    g_variant_iter_init(&iter, arr);
    const gchar *dev_path = NULL;

    ctx->pending = 1;
    while (g_variant_iter_loop(&iter, "&o", &dev_path)) {
        NmDevTypeItem *item = g_new0(NmDevTypeItem, 1);
        item->parent = ctx;
        item->dev_path = g_strdup(dev_path);
        ctx->pending++;
        g_dbus_connection_call(
            bus, "org.freedesktop.NetworkManager", dev_path,
            "org.freedesktop.DBus.Properties", "Get",
            g_variant_new("(ss)", "org.freedesktop.NetworkManager.Device", "DeviceType"),
            G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, 3000,
            cancel, on_nm_aps_dev_type_ready, item);
    }
    ctx->pending--;
    nm_get_aps_maybe_finish(ctx);
}

static void
on_nm_aps_bus_ready(GObject *source G_GNUC_UNUSED, GAsyncResult *res, gpointer user_data)
{
    NmGetApsCtx *ctx = user_data;
    g_autoptr(GError) err = NULL;
    ctx->bus = g_bus_get_finish(res, &err);
    if (!ctx->bus) {
        if (err && g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
            ctx->completed = TRUE;
            g_task_return_error(ctx->task, g_steal_pointer(&err));
            nm_get_aps_ctx_free(ctx);
            return;
        }
        ctx->pending = 0;
        nm_get_aps_maybe_finish(ctx);
        return;
    }

    g_dbus_connection_call(
        ctx->bus, "org.freedesktop.NetworkManager", "/org/freedesktop/NetworkManager",
        "org.freedesktop.NetworkManager", "GetDevices",
        NULL, G_VARIANT_TYPE("(ao)"), G_DBUS_CALL_FLAGS_NONE, 3000,
        g_task_get_cancellable(ctx->task), on_nm_aps_get_devices_ready, ctx);
}

void
shell_dbus_nm_get_access_points_async(GCancellable *cancellable,
                                      GAsyncReadyCallback callback,
                                      gpointer user_data)
{
    NmGetApsCtx *ctx = g_new0(NmGetApsCtx, 1);
    ctx->task = g_task_new(NULL, cancellable, callback, user_data);
    ctx->aps = g_ptr_array_new_with_free_func((GDestroyNotify)shell_access_point_free);

    g_bus_get(G_BUS_TYPE_SYSTEM, cancellable, on_nm_aps_bus_ready, ctx);
}

GPtrArray *
shell_dbus_nm_get_access_points_finish(GAsyncResult *res, GError **error)
{
    g_return_val_if_fail(G_IS_TASK(res), NULL);
    return g_task_propagate_pointer(G_TASK(res), error);
}
