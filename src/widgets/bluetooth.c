#include "widget.h"
#include "../common/alive_token.h"
#include <gio/gio.h>
#include <gtk/gtk.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../shell.h"
#include "../config.h"
#include "../icons.h"
#include "../autohide.h"
#include "../dbus_helpers.h"

#define BLUEZ_SERVICE           "org.bluez"
#define BLUEZ_ADAPTER_INTERFACE "org.bluez.Adapter1"
#define BLUEZ_DEVICE_INTERFACE  "org.bluez.Device1"
#define BLUEZ_AGENT_INTERFACE   "org.bluez.Agent1"
#define BLUEZ_AGENT_MGR_IFACE   "org.bluez.AgentManager1"
#define AGENT_PATH              "/org/bluez/desktop_shell_agent"
#define BLUETOOTH_REFRESH_DEBOUNCE_MS 100

extern const ShellWidgetClass bluetooth_widget_class;

typedef struct {
    gchar *dev_path;
    GtkWidget *list_row;
    GtkWidget *row_box;
    GtkWidget *icon;
    GtkWidget *name_lbl;
    GtkWidget *sub_lbl;
    GtkWidget *act_btn;
    gulong act_handler_id;
    gchar *name;
    gboolean paired;
    gboolean connected;
    guint generation;
} BluetoothDeviceRow;

typedef struct {
    const char *path;
    const char *name;
    gboolean paired;
    gboolean connected;
} BluetoothDeviceSnapshot;

typedef struct {
    ShellWidget base;
    ShellCompositor *compositor;
    GtkWidget *button;
    GtkWidget *icon_img;
    GtkWidget *label;
    GtkWidget *popover;

    /* Popover Controls */
    GtkWidget *power_switch;
    GtkWidget *scan_btn;
    GtkWidget *status_label;
    GtkWidget *paired_list_box;
    GtkWidget *discovered_list_box;
    GtkWidget *paired_section_label;
    GtkWidget *discovered_section_label;
    GtkWidget *paired_placeholder;
    GtkWidget *discovered_placeholder;
    GtkWidget *devices_scroll;

    GHashTable *device_rows;
    guint refresh_generation;
    guint row_alloc_count;

    KajoAliveToken *alive;
    GCancellable *cancellable;
    gboolean disabled;
    gboolean panel_active;
    gboolean bus_connecting;
    gboolean om_connecting;
    GDBusObjectManager *object_manager;
    gulong om_added_id;
    gulong om_removed_id;
    gulong om_props_id;
    gulong om_owner_id;
    gboolean om_signals_blocked;
    GDBusProxy *adapter_proxy;
    GDBusConnection *bus;
    guint agent_reg_id;
    guint refresh_timer_id;

    gboolean is_powered;
    gboolean is_discovering;
    gchar *connected_device_name;
    guint connected_count;
} BluetoothWidget;

static const char agent_introspection_xml[] =
    "<node>"
    "  <interface name='org.bluez.Agent1'>"
    "    <method name='Release'/>"
    "    <method name='RequestPinCode'>"
    "      <arg direction='in' type='o' name='device'/>"
    "      <arg direction='out' type='s' name='pincode'/>"
    "    </method>"
    "    <method name='DisplayPinCode'>"
    "      <arg direction='in' type='o' name='device'/>"
    "      <arg direction='in' type='s' name='pincode'/>"
    "    </method>"
    "    <method name='RequestPasskey'>"
    "      <arg direction='in' type='o' name='device'/>"
    "      <arg direction='out' type='u' name='passkey'/>"
    "    </method>"
    "    <method name='DisplayPasskey'>"
    "      <arg direction='in' type='o' name='device'/>"
    "      <arg direction='in' type='u' name='passkey'/>"
    "      <arg direction='in' type='q' name='entered'/>"
    "    </method>"
    "    <method name='RequestConfirmation'>"
    "      <arg direction='in' type='o' name='device'/>"
    "      <arg direction='in' type='u' name='passkey'/>"
    "    </method>"
    "    <method name='RequestAuthorization'>"
    "      <arg direction='in' type='o' name='device'/>"
    "    </method>"
    "    <method name='AuthorizeService'>"
    "      <arg direction='in' type='o' name='device'/>"
    "      <arg direction='in' type='s' name='uuid'/>"
    "    </method>"
    "    <method name='Cancel'/>"
    "  </interface>"
    "</node>";

static void update_bluetooth_ui(BluetoothWidget *bt);
static void refresh_devices_list(BluetoothWidget *bt);
static void refresh_bluetooth_state(BluetoothWidget *bt);
static void register_agent(BluetoothWidget *bt);
static gboolean bluetooth_should_refresh(const BluetoothWidget *bt);

static gboolean
is_mac_address_format(const char *str)
{
    if (!str) return FALSE;
    size_t len = strlen(str);
    if (len != 17) return FALSE;

    for (size_t i = 0; i < len; i++) {
        if ((i + 1) % 3 == 0) {
            if (str[i] != ':' && str[i] != '-') return FALSE;
        } else {
            if (!g_ascii_isxdigit(str[i])) return FALSE;
        }
    }
    return TRUE;
}

/* Agent D-Bus Method Call Handler */
static void
handle_agent_method_call(GDBusConnection *connection,
                        const gchar *sender,
                        const gchar *object_path,
                        const gchar *interface_name,
                        const gchar *method_name,
                        GVariant *parameters,
                        GDBusMethodInvocation *invocation,
                        gpointer user_data)
{
    (void)connection; (void)sender; (void)object_path;
    (void)interface_name; (void)parameters;
    BluetoothWidget *bt = user_data;

    gboolean is_auth_method =
        g_strcmp0(method_name, "RequestConfirmation") == 0 ||
        g_strcmp0(method_name, "RequestAuthorization") == 0 ||
        g_strcmp0(method_name, "AuthorizeService") == 0 ||
        g_strcmp0(method_name, "RequestPinCode") == 0 ||
        g_strcmp0(method_name, "RequestPasskey") == 0;

    if (is_auth_method && (!bt || !shell_app_is_session_active(bt->base.app))) {
        g_dbus_method_invocation_return_dbus_error(
            invocation,
            "org.bluez.Error.Rejected",
            "Bluetooth pairing and authorization rejected while session is locked");
        return;
    }

    if (g_strcmp0(method_name, "RequestConfirmation") == 0 ||
        g_strcmp0(method_name, "RequestAuthorization") == 0 ||
        g_strcmp0(method_name, "AuthorizeService") == 0) {
        g_dbus_method_invocation_return_value(invocation, NULL);
    } else if (g_strcmp0(method_name, "RequestPinCode") == 0) {
        g_dbus_method_invocation_return_value(invocation, g_variant_new("(s)", "0000"));
    } else if (g_strcmp0(method_name, "RequestPasskey") == 0) {
        g_dbus_method_invocation_return_value(invocation, g_variant_new("(u)", 0));
    } else {
        g_dbus_method_invocation_return_value(invocation, NULL);
    }
}

static const GDBusInterfaceVTable agent_vtable = {
    handle_agent_method_call, NULL, NULL, { 0 }
};

static void
on_bluez_agent_call_done(GObject *source, GAsyncResult *res, gpointer user_data)
{
    const char *method = user_data;
    g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, &err);
    (void)reply;
    if (err && !g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        g_debug("bluetooth: AgentManager1.%s failed: %s", method ? method : "?", err->message);
    }
}

static void
register_agent_with_manager(BluetoothWidget *bt)
{
    if (!bt || !bt->bus || bt->agent_reg_id == 0)
        return;

    g_dbus_connection_call(
        bt->bus, BLUEZ_SERVICE, "/org/bluez", BLUEZ_AGENT_MGR_IFACE,
        "RegisterAgent", g_variant_new("(os)", AGENT_PATH, "KeyboardDisplay"),
        NULL, G_DBUS_CALL_FLAGS_NONE, 5000, bt->cancellable,
        on_bluez_agent_call_done, (gpointer)"RegisterAgent");
    g_dbus_connection_call(
        bt->bus, BLUEZ_SERVICE, "/org/bluez", BLUEZ_AGENT_MGR_IFACE,
        "RequestDefaultAgent", g_variant_new("(o)", AGENT_PATH),
        NULL, G_DBUS_CALL_FLAGS_NONE, 5000, bt->cancellable,
        on_bluez_agent_call_done, (gpointer)"RequestDefaultAgent");
}

static void
register_agent(BluetoothWidget *bt)
{
    if (bt->bus == NULL) return;

    if (bt->agent_reg_id == 0) {
        GError *error = NULL;
        GDBusNodeInfo *node_info = g_dbus_node_info_new_for_xml(agent_introspection_xml, NULL);
        if (!node_info) return;

        bt->agent_reg_id = g_dbus_connection_register_object(
            bt->bus,
            AGENT_PATH,
            node_info->interfaces[0],
            &agent_vtable,
            bt,
            NULL,
            &error);

        g_dbus_node_info_unref(node_info);

        if (error) {
            g_clear_error(&error);
            return;
        }
    }

    register_agent_with_manager(bt);
}

static gboolean
on_power_switch_toggled(GtkSwitch *sw G_GNUC_UNUSED, gboolean state, gpointer user_data G_GNUC_UNUSED)
{
    shell_dbus_bluez_set_powered_async(state);
    return FALSE;
}

static void
on_bt_proxy_call_log_done(GObject *source, GAsyncResult *res, gpointer user_data)
{
    const char *method = user_data;
    g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) reply = g_dbus_proxy_call_finish(G_DBUS_PROXY(source), res, &err);
    (void)reply;
    if (err && !g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        g_debug("bluetooth: Adapter1.%s failed: %s", method ? method : "?", err->message);
    }
}

typedef struct {
    KajoAliveToken *tok;
    gboolean        starting;
} BtDiscoveryCallCtx;

static void
on_bt_discovery_call_done(GObject *source, GAsyncResult *res, gpointer user_data)
{
    BtDiscoveryCallCtx *ctx = user_data;
    g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) reply = g_dbus_proxy_call_finish(G_DBUS_PROXY(source), res, &err);
    (void)reply;

    BluetoothWidget *bt = ctx ? kajo_alive_token_get(ctx->tok) : NULL;
    if (err) {
        if (!g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED))
            g_debug("bluetooth: %s failed: %s", ctx->starting ? "StartDiscovery" : "StopDiscovery", err->message);
        if (bt) {
            if (ctx->starting)
                bt->is_discovering = FALSE;
            if (bluetooth_should_refresh(bt))
                update_bluetooth_ui(bt);
        }
    } else if (bt) {
        bt->is_discovering = ctx->starting;
        if (bluetooth_should_refresh(bt))
            update_bluetooth_ui(bt);
    }

    if (ctx) {
        g_clear_pointer(&ctx->tok, kajo_alive_token_unref);
        g_free(ctx);
    }
}

static void
on_scan_clicked(GtkButton *btn, gpointer user_data)
{
    (void)btn;
    BluetoothWidget *bt = user_data;
    if (bt->adapter_proxy == NULL || bt->alive == NULL) return;

    if (!bt->is_discovering) {
        /* Set Discovery Filter to Active Dual-Mode (BR/EDR + LE) */
        GVariantBuilder b;
        g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
        g_variant_builder_add(&b, "{sv}", "Transport", g_variant_new_string("auto"));
        GVariant *filter = g_variant_builder_end(&b);

        g_dbus_proxy_call(bt->adapter_proxy, "SetDiscoveryFilter",
                          g_variant_new("(@a{sv})", filter),
                          G_DBUS_CALL_FLAGS_NONE, 5000, bt->cancellable,
                          on_bt_proxy_call_log_done, (gpointer)"SetDiscoveryFilter");

        BtDiscoveryCallCtx *ctx = g_new0(BtDiscoveryCallCtx, 1);
        ctx->tok = kajo_alive_token_ref(bt->alive);
        ctx->starting = TRUE;
        g_dbus_proxy_call(bt->adapter_proxy, "StartDiscovery", NULL,
                          G_DBUS_CALL_FLAGS_NONE, 5000, bt->cancellable,
                          on_bt_discovery_call_done, ctx);
    } else {
        BtDiscoveryCallCtx *ctx = g_new0(BtDiscoveryCallCtx, 1);
        ctx->tok = kajo_alive_token_ref(bt->alive);
        ctx->starting = FALSE;
        g_dbus_proxy_call(bt->adapter_proxy, "StopDiscovery", NULL,
                          G_DBUS_CALL_FLAGS_NONE, 5000, bt->cancellable,
                          on_bt_discovery_call_done, ctx);
    }
}

static void
on_bluez_device_action_done(GObject *source, GAsyncResult *res, gpointer user_data)
{
    const char *method = user_data;
    g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, &err);
    (void)reply;
    if (err && !g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        g_debug("bluetooth: Device1.%s failed: %s", method ? method : "?", err->message);
    }
}

static void
on_connect_clicked(GtkButton *btn, gpointer user_data G_GNUC_UNUSED)
{
    const char *path = g_object_get_data(G_OBJECT(btn), "dev-path");
    BluetoothWidget *bt = g_object_get_data(G_OBJECT(btn), "bt-widget");
    if (path && bt && bt->bus) {
        g_dbus_connection_call(bt->bus, BLUEZ_SERVICE, path,
                               BLUEZ_DEVICE_INTERFACE, "Connect",
                               NULL, NULL, G_DBUS_CALL_FLAGS_NONE, 30000, NULL,
                               on_bluez_device_action_done, (gpointer)"Connect");
    }
}

static void
on_disconnect_clicked(GtkButton *btn, gpointer user_data G_GNUC_UNUSED)
{
    const char *path = g_object_get_data(G_OBJECT(btn), "dev-path");
    BluetoothWidget *bt = g_object_get_data(G_OBJECT(btn), "bt-widget");
    if (path && bt && bt->bus) {
        g_dbus_connection_call(bt->bus, BLUEZ_SERVICE, path,
                               BLUEZ_DEVICE_INTERFACE, "Disconnect",
                               NULL, NULL, G_DBUS_CALL_FLAGS_NONE, 15000, NULL,
                               on_bluez_device_action_done, (gpointer)"Disconnect");
    }
}

static void
on_pair_clicked(GtkButton *btn, gpointer user_data G_GNUC_UNUSED)
{
    const char *path = g_object_get_data(G_OBJECT(btn), "dev-path");
    BluetoothWidget *bt = g_object_get_data(G_OBJECT(btn), "bt-widget");
    if (path && bt && bt->bus) {
        g_dbus_connection_call(bt->bus, BLUEZ_SERVICE, path,
                               BLUEZ_DEVICE_INTERFACE, "Pair",
                               NULL, NULL, G_DBUS_CALL_FLAGS_NONE, 30000, NULL,
                               on_bluez_device_action_done, (gpointer)"Pair");
    }
}

static void
clear_list_box(GtkWidget *list_box)
{
    if (list_box == NULL) return;
    GtkWidget *child = gtk_widget_get_first_child(list_box);
    while (child != NULL) {
        GtkWidget *next = gtk_widget_get_next_sibling(child);
        if (GTK_IS_LIST_BOX_ROW(child)) {
            gtk_list_box_remove(GTK_LIST_BOX(list_box), child);
        }
        child = next;
    }
}

static void
bluetooth_device_row_free(gpointer data)
{
    BluetoothDeviceRow *row = data;
    if (row == NULL) return;
    g_free(row->dev_path);
    g_free(row->name);
    g_free(row);
}

static void
update_discovered_placeholder(BluetoothWidget *bt)
{
    if (bt == NULL || bt->discovered_placeholder == NULL)
        return;
    const gchar *ph_text = bt->is_discovering ? "Searching for devices..." : "Click 'RE-SCAN' to search";
    if (g_strcmp0(gtk_label_get_text(GTK_LABEL(bt->discovered_placeholder)), ph_text) != 0) {
        gtk_label_set_text(GTK_LABEL(bt->discovered_placeholder), ph_text);
    }
}

static void
bluetooth_device_row_apply_state(BluetoothWidget *bt,
                                 BluetoothDeviceRow *row,
                                 const char *dev_name,
                                 gboolean dev_paired,
                                 gboolean dev_connected,
                                 gboolean is_new)
{
    gboolean name_changed = is_new || g_strcmp0(row->name, dev_name) != 0;
    gboolean paired_changed = !is_new && (row->paired != dev_paired);
    gboolean state_changed = is_new || paired_changed || (row->connected != dev_connected);

    if (name_changed) {
        gchar *dup = g_strdup(dev_name);
        g_free(row->name);
        row->name = dup;
        gtk_label_set_text(GTK_LABEL(row->name_lbl), dev_name);
        gtk_widget_set_tooltip_text(row->name_lbl, dev_name);
    }

    if (paired_changed) {
        GtkWidget *old_box = row->paired ? bt->paired_list_box : bt->discovered_list_box;
        GtkWidget *new_box = dev_paired ? bt->paired_list_box : bt->discovered_list_box;
        if (old_box != new_box && row->list_row != NULL) {
            g_object_ref(row->list_row);
            if (old_box != NULL && gtk_widget_get_parent(row->list_row) == old_box) {
                gtk_list_box_remove(GTK_LIST_BOX(old_box), row->list_row);
            }
            if (new_box != NULL) {
                gtk_list_box_append(GTK_LIST_BOX(new_box), row->list_row);
            }
            g_object_unref(row->list_row);
        }
    }

    if (state_changed) {
        if (dev_paired) {
            gtk_widget_remove_css_class(row->row_box, "shell-device-row");
            gtk_widget_add_css_class(row->row_box, "shell-row-item");
            if (dev_connected) {
                gtk_widget_add_css_class(row->row_box, "connected");
            } else {
                gtk_widget_remove_css_class(row->row_box, "connected");
            }

            gtk_image_set_from_icon_name(
                GTK_IMAGE(row->icon),
                dev_connected ? "tb-bluetooth-symbolic" : "tb-bluetooth-off-symbolic");
            gtk_label_set_text(GTK_LABEL(row->sub_lbl), dev_connected ? "Connected" : "Paired");
            gtk_button_set_label(GTK_BUTTON(row->act_btn), dev_connected ? "Disconnect" : "Connect");
            if (dev_connected) {
                gtk_widget_add_css_class(row->act_btn, "destructive-action");
            } else {
                gtk_widget_remove_css_class(row->act_btn, "destructive-action");
            }
        } else {
            gtk_widget_remove_css_class(row->row_box, "shell-row-item");
            gtk_widget_remove_css_class(row->row_box, "connected");
            gtk_widget_add_css_class(row->row_box, "shell-device-row");

            gtk_image_set_from_icon_name(GTK_IMAGE(row->icon), "tb-bluetooth-off-symbolic");
            gtk_label_set_text(GTK_LABEL(row->sub_lbl), "Discovered");
            gtk_button_set_label(GTK_BUTTON(row->act_btn), "Pair");
            gtk_widget_remove_css_class(row->act_btn, "destructive-action");
        }

        if (row->act_handler_id != 0) {
            g_signal_handler_disconnect(row->act_btn, row->act_handler_id);
            row->act_handler_id = 0;
        }
        GCallback cb = dev_paired
                           ? G_CALLBACK(dev_connected ? on_disconnect_clicked : on_connect_clicked)
                           : G_CALLBACK(on_pair_clicked);
        row->act_handler_id = g_signal_connect(row->act_btn, "clicked", cb, NULL);

        row->paired = dev_paired;
        row->connected = dev_connected;
    }

    if (is_new) {
        GtkWidget *target_box = dev_paired ? bt->paired_list_box : bt->discovered_list_box;
        if (target_box != NULL) {
            gtk_list_box_append(GTK_LIST_BOX(target_box), row->list_row);
        }
    }
}

static BluetoothDeviceRow *
bluetooth_device_row_create(BluetoothWidget *bt,
                            const char *dev_path,
                            const char *dev_name,
                            gboolean dev_paired,
                            gboolean dev_connected)
{
    BluetoothDeviceRow *row = g_new0(BluetoothDeviceRow, 1);
    row->dev_path = g_strdup(dev_path);

    row->list_row = gtk_list_box_row_new();
    row->row_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_valign(row->row_box, GTK_ALIGN_CENTER);

    row->icon = gtk_image_new_from_icon_name("tb-bluetooth-off-symbolic");
    gtk_image_set_pixel_size(GTK_IMAGE(row->icon), 16);
    gtk_widget_set_valign(row->icon, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(row->row_box), row->icon);

    GtkWidget *lbl_vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_valign(lbl_vbox, GTK_ALIGN_CENTER);
    gtk_widget_set_hexpand(lbl_vbox, TRUE);

    row->name_lbl = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(row->name_lbl), 0.0);
    gtk_label_set_ellipsize(GTK_LABEL(row->name_lbl), PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand(row->name_lbl, TRUE);
    gtk_box_append(GTK_BOX(lbl_vbox), row->name_lbl);

    row->sub_lbl = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(row->sub_lbl), 0.0);
    gtk_widget_add_css_class(row->sub_lbl, "shell-popover-subtitle");
    gtk_box_append(GTK_BOX(lbl_vbox), row->sub_lbl);

    gtk_box_append(GTK_BOX(row->row_box), lbl_vbox);

    row->act_btn = gtk_button_new_with_label("");
    gtk_widget_set_valign(row->act_btn, GTK_ALIGN_CENTER);
    g_object_set_data_full(G_OBJECT(row->act_btn), "dev-path", g_strdup(dev_path), g_free);
    g_object_set_data(G_OBJECT(row->act_btn), "bt-widget", bt);
    gtk_box_append(GTK_BOX(row->row_box), row->act_btn);

    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row->list_row), row->row_box);

    bt->row_alloc_count++;
    bluetooth_device_row_apply_state(bt, row, dev_name, dev_paired, dev_connected, TRUE);
    return row;
}

static void
bluetooth_reconcile_device_entry(BluetoothWidget *bt,
                                 const char *dev_path,
                                 const char *dev_name,
                                 gboolean dev_paired,
                                 gboolean dev_connected)
{
    if (!dev_path || !dev_name || is_mac_address_format(dev_name))
        return;

    if (dev_connected) {
        bt->connected_count++;
        if (!bt->connected_device_name) {
            bt->connected_device_name = g_strdup(dev_name);
        }
    }

    if (bt->device_rows == NULL) {
        bt->device_rows = g_hash_table_new_full(g_str_hash, g_str_equal,
                                                NULL, bluetooth_device_row_free);
    }

    BluetoothDeviceRow *row = g_hash_table_lookup(bt->device_rows, dev_path);
    if (row == NULL) {
        row = bluetooth_device_row_create(bt, dev_path, dev_name, dev_paired, dev_connected);
        g_hash_table_insert(bt->device_rows, row->dev_path, row);
    } else {
        bluetooth_device_row_apply_state(bt, row, dev_name, dev_paired, dev_connected, FALSE);
    }
    row->generation = bt->refresh_generation;
}

static void
bluetooth_prune_stale_device_rows(BluetoothWidget *bt)
{
    if (bt->device_rows == NULL)
        return;

    GHashTableIter iter;
    gpointer key = NULL;
    gpointer value = NULL;
    g_hash_table_iter_init(&iter, bt->device_rows);
    while (g_hash_table_iter_next(&iter, &key, &value)) {
        BluetoothDeviceRow *row = value;
        if (row->generation != bt->refresh_generation) {
            if (row->list_row != NULL) {
                GtkWidget *parent = gtk_widget_get_parent(row->list_row);
                if (parent != NULL && GTK_IS_LIST_BOX(parent)) {
                    gtk_list_box_remove(GTK_LIST_BOX(parent), row->list_row);
                }
            }
            g_hash_table_iter_remove(&iter);
        }
    }
}

static gboolean
bluetooth_begin_devices_reconcile(BluetoothWidget *bt)
{
    g_free(bt->connected_device_name);
    bt->connected_device_name = NULL;
    bt->connected_count = 0;

    if (!bt->is_powered) {
        gtk_widget_set_visible(bt->paired_section_label, FALSE);
        gtk_widget_set_visible(bt->paired_list_box, FALSE);
        gtk_widget_set_visible(bt->discovered_section_label, FALSE);
        gtk_widget_set_visible(bt->discovered_list_box, FALSE);
        return FALSE;
    }

    gtk_widget_set_visible(bt->paired_section_label, TRUE);
    gtk_widget_set_visible(bt->paired_list_box, TRUE);
    gtk_widget_set_visible(bt->discovered_section_label, TRUE);
    gtk_widget_set_visible(bt->discovered_list_box, TRUE);
    bt->refresh_generation++;
    return TRUE;
}

static void
update_connected_devices_summary(BluetoothWidget *bt)
{
    g_free(bt->connected_device_name);
    bt->connected_device_name = NULL;
    bt->connected_count = 0;

    if (!bt->is_powered || !bt->object_manager)
        return;

    GList *objects = g_dbus_object_manager_get_objects(bt->object_manager);
    for (GList *l = objects; l != NULL; l = l->next) {
        GDBusObject *obj = G_DBUS_OBJECT(l->data);
        GDBusInterface *iface = g_dbus_object_get_interface(obj, BLUEZ_DEVICE_INTERFACE);
        if (!iface)
            continue;

        GDBusProxy *dev_proxy = G_DBUS_PROXY(iface);
        GVariant *conn_v = g_dbus_proxy_get_cached_property(dev_proxy, "Connected");
        gboolean connected = conn_v ? g_variant_get_boolean(conn_v) : FALSE;
        if (conn_v)
            g_variant_unref(conn_v);

        if (connected) {
            GVariant *alias_v = g_dbus_proxy_get_cached_property(dev_proxy, "Alias");
            GVariant *name_v = g_dbus_proxy_get_cached_property(dev_proxy, "Name");
            const char *name = alias_v ? g_variant_get_string(alias_v, NULL)
                                       : (name_v ? g_variant_get_string(name_v, NULL) : NULL);
            if (name && !is_mac_address_format(name)) {
                bt->connected_count++;
                if (!bt->connected_device_name) {
                    bt->connected_device_name = g_strdup(name);
                }
            }
            if (alias_v)
                g_variant_unref(alias_v);
            if (name_v)
                g_variant_unref(name_v);
        }
        g_object_unref(iface);
    }
    g_list_free_full(objects, g_object_unref);
}

static void
refresh_devices_list(BluetoothWidget *bt)
{
    if (bt->paired_list_box == NULL) return;

    if (!bluetooth_begin_devices_reconcile(bt))
        return;

    if (bt->object_manager != NULL) {
        GList *objects = g_dbus_object_manager_get_objects(bt->object_manager);
        for (GList *l = objects; l != NULL; l = l->next) {
            GDBusObject *obj = G_DBUS_OBJECT(l->data);
            GDBusInterface *iface = g_dbus_object_get_interface(obj, BLUEZ_DEVICE_INTERFACE);
            if (!iface)
                continue;

            GDBusProxy *dev_proxy = G_DBUS_PROXY(iface);
            const char *dev_path = g_dbus_object_get_object_path(obj);

            GVariant *alias_v = g_dbus_proxy_get_cached_property(dev_proxy, "Alias");
            GVariant *name_v = g_dbus_proxy_get_cached_property(dev_proxy, "Name");
            GVariant *paired_v = g_dbus_proxy_get_cached_property(dev_proxy, "Paired");
            GVariant *conn_v = g_dbus_proxy_get_cached_property(dev_proxy, "Connected");

            const char *dev_name = alias_v ? g_variant_get_string(alias_v, NULL)
                                           : (name_v ? g_variant_get_string(name_v, NULL) : NULL);
            gboolean dev_paired = paired_v ? g_variant_get_boolean(paired_v) : FALSE;
            gboolean dev_connected = conn_v ? g_variant_get_boolean(conn_v) : FALSE;

            bluetooth_reconcile_device_entry(bt, dev_path, dev_name, dev_paired, dev_connected);

            if (alias_v) g_variant_unref(alias_v);
            if (name_v) g_variant_unref(name_v);
            if (paired_v) g_variant_unref(paired_v);
            if (conn_v) g_variant_unref(conn_v);
            g_object_unref(iface);
        }
        g_list_free_full(objects, g_object_unref);
    }

    bluetooth_prune_stale_device_rows(bt);
    update_discovered_placeholder(bt);
}

static gboolean
is_popover_open(BluetoothWidget *bt)
{
    if (bt == NULL || bt->popover == NULL) return FALSE;
    return gtk_widget_get_mapped(bt->popover) || gtk_widget_get_visible(bt->popover);
}

static gboolean
bluetooth_should_refresh(const BluetoothWidget *bt)
{
    if (bt == NULL || bt->disabled)
        return FALSE;
    if (!shell_app_is_session_active(bt->base.app))
        return FALSE;
    return bt->panel_active || is_popover_open((BluetoothWidget *)bt);
}

static void
bluetooth_sync_om_signals(BluetoothWidget *bt)
{
    if (bt == NULL || bt->object_manager == NULL)
        return;

    gboolean should_listen = bluetooth_should_refresh(bt);
    if (should_listen && bt->om_signals_blocked) {
        if (bt->om_added_id != 0)
            g_signal_handler_unblock(bt->object_manager, bt->om_added_id);
        if (bt->om_props_id != 0)
            g_signal_handler_unblock(bt->object_manager, bt->om_props_id);
        bt->om_signals_blocked = FALSE;
    } else if (!should_listen && !bt->om_signals_blocked) {
        if (bt->om_added_id != 0)
            g_signal_handler_block(bt->object_manager, bt->om_added_id);
        /* Never block om_removed_id so adapter removal during lock/suspend is never missed */
        if (bt->om_props_id != 0)
            g_signal_handler_block(bt->object_manager, bt->om_props_id);
        bt->om_signals_blocked = TRUE;
    }
}

static void
bluetooth_clear_popover_rows(BluetoothWidget *bt)
{
    if (bt == NULL)
        return;
    clear_list_box(bt->paired_list_box);
    clear_list_box(bt->discovered_list_box);
    if (bt->device_rows != NULL) {
        g_hash_table_remove_all(bt->device_rows);
    }
}

static gboolean
bluetooth_property_name_is_relevant(const gchar *interface_name, const gchar *prop_name)
{
    if (interface_name == NULL || prop_name == NULL)
        return FALSE;

    if (g_strcmp0(interface_name, BLUEZ_ADAPTER_INTERFACE) == 0) {
        return g_strcmp0(prop_name, "Powered") == 0 ||
               g_strcmp0(prop_name, "Discovering") == 0;
    }

    if (g_strcmp0(interface_name, BLUEZ_DEVICE_INTERFACE) == 0) {
        return g_strcmp0(prop_name, "Alias") == 0 ||
               g_strcmp0(prop_name, "Name") == 0 ||
               g_strcmp0(prop_name, "Paired") == 0 ||
               g_strcmp0(prop_name, "Connected") == 0;
    }

    return FALSE;
}

gboolean
bluetooth_property_change_is_relevant(const gchar *interface_name,
                                      GVariant *changed_properties,
                                      const gchar *const *invalidated_properties)
{
    if (interface_name == NULL)
        return FALSE;

    if (g_strcmp0(interface_name, BLUEZ_ADAPTER_INTERFACE) != 0 &&
        g_strcmp0(interface_name, BLUEZ_DEVICE_INTERFACE) != 0) {
        return FALSE;
    }

    if (changed_properties != NULL &&
        g_variant_is_of_type(changed_properties, G_VARIANT_TYPE_VARDICT)) {
        GVariantIter iter;
        const gchar *key = NULL;
        GVariant *val = NULL;
        g_variant_iter_init(&iter, changed_properties);
        while (g_variant_iter_next(&iter, "{&sv}", &key, &val)) {
            gboolean match = bluetooth_property_name_is_relevant(interface_name, key);
            if (val != NULL)
                g_variant_unref(val);
            if (match)
                return TRUE;
        }
    }

    if (invalidated_properties != NULL) {
        for (const gchar *const *p = invalidated_properties; *p != NULL; p++) {
            if (bluetooth_property_name_is_relevant(interface_name, *p))
                return TRUE;
        }
    }

    return FALSE;
}

static gboolean
bluez_object_is_relevant(GDBusObject *object)
{
    if (object == NULL)
        return FALSE;

    GDBusInterface *iface = g_dbus_object_get_interface(object, BLUEZ_DEVICE_INTERFACE);
    if (iface != NULL) {
        g_object_unref(iface);
        return TRUE;
    }

    iface = g_dbus_object_get_interface(object, BLUEZ_ADAPTER_INTERFACE);
    if (iface != NULL) {
        g_object_unref(iface);
        return TRUE;
    }

    return FALSE;
}

static gboolean
on_bluetooth_refresh_timeout(gpointer user_data)
{
    BluetoothWidget *bt = user_data;
    bt->refresh_timer_id = 0;
    if (!bluetooth_should_refresh(bt))
        return G_SOURCE_REMOVE;
    refresh_bluetooth_state(bt);
    return G_SOURCE_REMOVE;
}

static void
schedule_bluetooth_refresh(BluetoothWidget *bt)
{
    if (bt == NULL || bt->refresh_timer_id != 0)
        return;
    if (!bluetooth_should_refresh(bt))
        return;
    bt->refresh_timer_id = g_timeout_add(BLUETOOTH_REFRESH_DEBOUNCE_MS,
                                         on_bluetooth_refresh_timeout, bt);
}

static void
on_object_added(GDBusObjectManager *manager, GDBusObject *object, gpointer user_data)
{
    (void)manager;
    BluetoothWidget *bt = user_data;
    if (!bluez_object_is_relevant(object))
        return;
    schedule_bluetooth_refresh(bt);
}

static void
on_object_removed(GDBusObjectManager *manager, GDBusObject *object, gpointer user_data)
{
    (void)manager;
    BluetoothWidget *bt = user_data;
    gboolean adapter_removed = FALSE;

    if (bt->adapter_proxy != NULL && object != NULL) {
        const gchar *removed_path = g_dbus_object_get_object_path(object);
        const gchar *adapter_path = g_dbus_proxy_get_object_path(bt->adapter_proxy);
        if (g_strcmp0(removed_path, adapter_path) == 0) {
            g_clear_object(&bt->adapter_proxy);
            adapter_removed = TRUE;
        }
    }

    if (!adapter_removed && !bluez_object_is_relevant(object))
        return;

    schedule_bluetooth_refresh(bt);
}

static void
on_interface_proxy_properties_changed(GDBusObjectManager *manager,
                                       GDBusObjectProxy *object_proxy,
                                       GDBusProxy *interface_proxy,
                                       GVariant *changed_properties,
                                       const gchar *const *invalidated_properties,
                                       gpointer user_data)
{
    (void)manager;
    (void)object_proxy;
    BluetoothWidget *bt = user_data;
    const gchar *interface_name = interface_proxy ? g_dbus_proxy_get_interface_name(interface_proxy) : NULL;
    if (!bluetooth_property_change_is_relevant(interface_name, changed_properties, invalidated_properties))
        return;
    schedule_bluetooth_refresh(bt);
}

static void
on_popover_visibility_changed(GObject *gobject, GParamSpec *pspec, gpointer user_data)
{
    (void)pspec;
    GtkPopover *popover = GTK_POPOVER(gobject);
    BluetoothWidget *bt = user_data;

    if (gtk_widget_get_mapped(GTK_WIDGET(popover)) || gtk_widget_get_visible(GTK_WIDGET(popover))) {
        /* Popover opened: ensure signals are active and refresh state and devices list once */
        bluetooth_sync_om_signals(bt);
        refresh_bluetooth_state(bt);
    } else {
        /* Popover closed: stop active discovery if running and release popover rows */
        if (bt->is_discovering && bt->adapter_proxy != NULL) {
            g_dbus_proxy_call(bt->adapter_proxy, "StopDiscovery", NULL,
                              G_DBUS_CALL_FLAGS_NONE, 5000, NULL,
                              on_bt_proxy_call_log_done, (gpointer)"StopDiscovery");
            bt->is_discovering = FALSE;
        }
        bluetooth_clear_popover_rows(bt);
        bluetooth_sync_om_signals(bt);
        if (!bluetooth_should_refresh(bt) && bt->refresh_timer_id != 0) {
            g_source_remove(bt->refresh_timer_id);
            bt->refresh_timer_id = 0;
        }
        if (bluetooth_should_refresh(bt)) {
            update_bluetooth_ui(bt);
        }
    }
}

static void
on_bt_om_name_owner_changed(GObject    *object,
                            GParamSpec *pspec G_GNUC_UNUSED,
                            gpointer    user_data)
{
    BluetoothWidget *bt = user_data;
    if (!bt || bt->disabled)
        return;

    g_clear_object(&bt->adapter_proxy);
    g_autofree gchar *owner =
        g_dbus_object_manager_client_get_name_owner(G_DBUS_OBJECT_MANAGER_CLIENT(object));
    if (!owner) {
        bt->is_powered = FALSE;
        bt->is_discovering = FALSE;
        if (bluetooth_should_refresh(bt))
            update_bluetooth_ui(bt);
        return;
    }

    register_agent(bt);
    if (bluetooth_should_refresh(bt))
        refresh_bluetooth_state(bt);
}

static void
on_bt_om_ready(GObject *source G_GNUC_UNUSED, GAsyncResult *res, gpointer user_data)
{
    g_autoptr(KajoAliveToken) tok = user_data;
    g_autoptr(GError) err = NULL;
    g_autoptr(GDBusObjectManager) om = g_dbus_object_manager_client_new_finish(res, &err);

    BluetoothWidget *bt = kajo_alive_token_get(tok);
    if (!bt)
        return;
    bt->om_connecting = FALSE;

    if (!om || g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        bt->is_powered = FALSE;
        if (bluetooth_should_refresh(bt)) {
            update_bluetooth_ui(bt);
        }
        return;
    }

    bt->object_manager = g_steal_pointer(&om);
    bt->om_added_id = g_signal_connect(bt->object_manager, "object-added",
                                       G_CALLBACK(on_object_added), bt);
    bt->om_removed_id = g_signal_connect(bt->object_manager, "object-removed",
                                         G_CALLBACK(on_object_removed), bt);
    bt->om_props_id = g_signal_connect(bt->object_manager, "interface-proxy-properties-changed",
                                       G_CALLBACK(on_interface_proxy_properties_changed), bt);
    bt->om_owner_id = g_signal_connect(bt->object_manager, "notify::name-owner",
                                       G_CALLBACK(on_bt_om_name_owner_changed), bt);
    bt->om_signals_blocked = FALSE;
    bluetooth_sync_om_signals(bt);
    if (bluetooth_should_refresh(bt)) {
        refresh_bluetooth_state(bt);
    }
}

static void
on_bt_bus_ready(GObject *source G_GNUC_UNUSED, GAsyncResult *res, gpointer user_data)
{
    g_autoptr(KajoAliveToken) tok = user_data;
    g_autoptr(GError) err = NULL;
    g_autoptr(GDBusConnection) bus = g_bus_get_finish(res, &err);

    BluetoothWidget *bt = kajo_alive_token_get(tok);
    if (!bt)
        return;
    bt->bus_connecting = FALSE;

    if (!bus || g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        bt->is_powered = FALSE;
        if (bluetooth_should_refresh(bt)) {
            update_bluetooth_ui(bt);
        }
        return;
    }

    bt->bus = g_steal_pointer(&bus);
    register_agent(bt);
    refresh_bluetooth_state(bt);
}

static void
refresh_bluetooth_state(BluetoothWidget *bt)
{
    if (bt->refresh_timer_id != 0) {
        g_source_remove(bt->refresh_timer_id);
        bt->refresh_timer_id = 0;
    }

    if (bt->bus == NULL) {
        if (!bt->bus_connecting && bt->alive) {
            bt->bus_connecting = TRUE;
            g_bus_get(G_BUS_TYPE_SYSTEM, bt->cancellable, on_bt_bus_ready,
                      kajo_alive_token_ref(bt->alive));
        }
        return;
    }

    if (bt->object_manager == NULL) {
        if (!bt->om_connecting && bt->alive) {
            bt->om_connecting = TRUE;
            g_dbus_object_manager_client_new(
                bt->bus, G_DBUS_OBJECT_MANAGER_CLIENT_FLAGS_NONE,
                BLUEZ_SERVICE, "/", NULL, NULL, NULL,
                bt->cancellable, on_bt_om_ready, kajo_alive_token_ref(bt->alive));
        }
        return;
    }

    /* Validate cached adapter_proxy against live object_manager so a replaced
     * post-suspend/resume hci0 adapter never stays stale. */
    if (bt->adapter_proxy != NULL) {
        const gchar *cached_path = g_dbus_proxy_get_object_path(bt->adapter_proxy);
        GDBusInterface *live_iface = cached_path
            ? g_dbus_object_manager_get_interface(bt->object_manager, cached_path, BLUEZ_ADAPTER_INTERFACE)
            : NULL;
        if (live_iface == NULL || G_DBUS_PROXY(live_iface) != bt->adapter_proxy) {
            g_clear_object(&bt->adapter_proxy);
            if (live_iface)
                bt->adapter_proxy = G_DBUS_PROXY(live_iface);
        } else {
            g_object_unref(live_iface);
        }
    }

    if (bt->adapter_proxy == NULL) {
        GList *objects = g_dbus_object_manager_get_objects(bt->object_manager);
        for (GList *l = objects; l != NULL; l = l->next) {
            GDBusObject *obj = G_DBUS_OBJECT(l->data);
            GDBusInterface *iface = g_dbus_object_get_interface(obj, BLUEZ_ADAPTER_INTERFACE);
            if (iface) {
                bt->adapter_proxy = G_DBUS_PROXY(iface);
                break;
            }
        }
        g_list_free_full(objects, g_object_unref);

        if (!bt->adapter_proxy) {
            bt->is_powered = FALSE;
            bt->is_discovering = FALSE;
            if (is_popover_open(bt)) {
                refresh_devices_list(bt);
            } else {
                update_connected_devices_summary(bt);
            }
            update_bluetooth_ui(bt);
            return;
        }
    }

    GVariant *powered_var = g_dbus_proxy_get_cached_property(bt->adapter_proxy, "Powered");
    if (powered_var != NULL) {
        bt->is_powered = g_variant_get_boolean(powered_var);
        g_variant_unref(powered_var);
    } else {
        bt->is_powered = FALSE;
    }

    GVariant *disc_var = g_dbus_proxy_get_cached_property(bt->adapter_proxy, "Discovering");
    if (disc_var != NULL) {
        bt->is_discovering = g_variant_get_boolean(disc_var);
        g_variant_unref(disc_var);
    }

    if (is_popover_open(bt)) {
        refresh_devices_list(bt);
    } else {
        update_connected_devices_summary(bt);
    }
    update_bluetooth_ui(bt);
}

static void
update_bluetooth_ui(BluetoothWidget *bt)
{
    const gchar *icon_name;
    gchar label_text[128];

    if (!bt->is_powered) {
        icon_name = "tb-bluetooth-off-symbolic";
        snprintf(label_text, sizeof(label_text), "Off");
    } else if (bt->connected_count > 0 && bt->connected_device_name != NULL) {
        icon_name = "tb-bluetooth-symbolic";
        snprintf(label_text, sizeof(label_text), "%s", bt->connected_device_name);
    } else {
        icon_name = "tb-bluetooth-symbolic";
        snprintf(label_text, sizeof(label_text), "On");
    }

    gtk_image_set_from_icon_name(GTK_IMAGE(bt->icon_img), icon_name);
    gtk_label_set_text(GTK_LABEL(bt->label), label_text);
    shell_widget_apply_mode_visibility(bt->base.mode, bt->icon_img, bt->label);

    /* Update Popover Controls (Popout-Gated) */
    if (!is_popover_open(bt))
        return;

    if (bt->power_switch != NULL) {
        g_signal_handlers_block_by_func(bt->power_switch, on_power_switch_toggled, bt);
        gtk_switch_set_active(GTK_SWITCH(bt->power_switch), bt->is_powered);
        g_signal_handlers_unblock_by_func(bt->power_switch, on_power_switch_toggled, bt);
    }

    if (bt->status_label != NULL) {
        if (!bt->is_powered) {
            gtk_label_set_text(GTK_LABEL(bt->status_label), "[ OFF ]");
            gtk_widget_add_css_class(bt->status_label, "urgent");
        } else if (bt->is_discovering) {
            gtk_label_set_text(GTK_LABEL(bt->status_label), "[ SCANNING... ]");
            gtk_widget_remove_css_class(bt->status_label, "urgent");
        } else {
            gchar *b = (bt->connected_count > 0) ? g_strdup_printf("[ %u CONNECTED ]", bt->connected_count) : g_strdup("[ READY ]");
            gtk_label_set_text(GTK_LABEL(bt->status_label), b);
            gtk_widget_remove_css_class(bt->status_label, "urgent");
            g_free(b);
        }
    }

    if (bt->scan_btn != NULL) {
        gtk_button_set_label(GTK_BUTTON(bt->scan_btn), bt->is_discovering ? "STOP SCAN" : "RE-SCAN");
    }

    update_discovered_placeholder(bt);
}

static void
on_launch_bluetooth_settings_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    BluetoothWidget *bt = user_data;
    shell_spawn_settings("bluetooth", bt ? bt->popover : NULL);
}

/* ─── Declarative GtkPopover Template Subclass ─── */

typedef struct _ShellBluetoothPopover {
    GtkPopover parent_instance;

    GtkWidget *status_label;
    GtkWidget *power_switch;
    GtkWidget *devices_scroll;
    GtkWidget *paired_section_label;
    GtkWidget *paired_list_box;
    GtkWidget *discovered_section_label;
    GtkWidget *discovered_list_box;
    GtkWidget *scan_btn;
    GtkWidget *settings_btn;
    gboolean   template_disposed;
} ShellBluetoothPopover;

typedef struct _ShellBluetoothPopoverClass {
    GtkPopoverClass parent_class;
} ShellBluetoothPopoverClass;

G_DEFINE_TYPE(ShellBluetoothPopover, shell_bluetooth_popover, GTK_TYPE_POPOVER)

static void
shell_bluetooth_popover_dispose(GObject *object)
{
    ShellBluetoothPopover *self = (ShellBluetoothPopover *)object;
    if (!self->template_disposed) {
        self->template_disposed = TRUE;
        gtk_widget_dispose_template(GTK_WIDGET(self), shell_bluetooth_popover_get_type());
    }
    G_OBJECT_CLASS(shell_bluetooth_popover_parent_class)->dispose(object);
}

static void
shell_bluetooth_popover_init(ShellBluetoothPopover *self)
{
    gtk_widget_init_template(GTK_WIDGET(self));
}

static void
shell_bluetooth_popover_class_init(ShellBluetoothPopoverClass *klass)
{
    GObjectClass *object_class = G_OBJECT_CLASS(klass);
    GtkWidgetClass *widget_class = GTK_WIDGET_CLASS(klass);

    object_class->dispose = shell_bluetooth_popover_dispose;

    gtk_widget_class_set_template_from_resource(
        widget_class, "/org/kajo/shell/ui/bluetooth_popover.ui");

    gtk_widget_class_bind_template_child(widget_class, ShellBluetoothPopover, status_label);
    gtk_widget_class_bind_template_child(widget_class, ShellBluetoothPopover, power_switch);
    gtk_widget_class_bind_template_child(widget_class, ShellBluetoothPopover, devices_scroll);
    gtk_widget_class_bind_template_child(widget_class, ShellBluetoothPopover, paired_section_label);
    gtk_widget_class_bind_template_child(widget_class, ShellBluetoothPopover, paired_list_box);
    gtk_widget_class_bind_template_child(widget_class, ShellBluetoothPopover, discovered_section_label);
    gtk_widget_class_bind_template_child(widget_class, ShellBluetoothPopover, discovered_list_box);
    gtk_widget_class_bind_template_child(widget_class, ShellBluetoothPopover, scan_btn);
    gtk_widget_class_bind_template_child(widget_class, ShellBluetoothPopover, settings_btn);
}

static GtkWidget *
build_bluetooth_popover(BluetoothWidget *bt)
{
    ShellBluetoothPopover *popover = g_object_new(shell_bluetooth_popover_get_type(), NULL);
    g_signal_connect(popover, "notify::visible", G_CALLBACK(on_popover_visibility_changed), bt);

    bt->status_label = popover->status_label;
    bt->power_switch = popover->power_switch;
    bt->devices_scroll = popover->devices_scroll;
    bt->paired_section_label = popover->paired_section_label;
    bt->paired_list_box = popover->paired_list_box;
    bt->discovered_section_label = popover->discovered_section_label;
    bt->discovered_list_box = popover->discovered_list_box;
    bt->scan_btn = popover->scan_btn;

    bt->paired_placeholder = gtk_label_new("No paired devices");
    gtk_widget_add_css_class(bt->paired_placeholder, "shell-device-placeholder");
    gtk_label_set_xalign(GTK_LABEL(bt->paired_placeholder), 0.0);
    gtk_list_box_set_placeholder(GTK_LIST_BOX(bt->paired_list_box), bt->paired_placeholder);

    bt->discovered_placeholder = gtk_label_new("Click 'RE-SCAN' to search");
    gtk_widget_add_css_class(bt->discovered_placeholder, "shell-device-placeholder");
    gtk_label_set_xalign(GTK_LABEL(bt->discovered_placeholder), 0.0);
    gtk_list_box_set_placeholder(GTK_LIST_BOX(bt->discovered_list_box), bt->discovered_placeholder);

    g_signal_connect(bt->power_switch, "state-set",
                     G_CALLBACK(on_power_switch_toggled), bt);

    g_signal_connect(bt->scan_btn, "clicked",
                     G_CALLBACK(on_scan_clicked), bt);

    g_signal_connect(popover->settings_btn, "clicked",
                     G_CALLBACK(on_launch_bluetooth_settings_clicked), bt);

    return GTK_WIDGET(popover);
}

static ShellWidget *
bluetooth_widget_create(ShellCompositor *compositor)
{
    BluetoothWidget *bt = g_new0(BluetoothWidget, 1);
    bt->base.klass = &bluetooth_widget_class;
    bt->compositor = compositor;
    bt->panel_active = TRUE;
    bt->is_powered = TRUE;

    /* Build Panel Button */
    bt->button = gtk_menu_button_new();
    gtk_menu_button_set_has_frame(GTK_MENU_BUTTON(bt->button), FALSE);
    gtk_widget_add_css_class(bt->button, "shell-widget");
    gtk_widget_add_css_class(bt->button, "shell-widget-bluetooth");

    bt->icon_img = gtk_image_new_from_icon_name("tb-bluetooth-symbolic");
    gtk_image_set_pixel_size(GTK_IMAGE(bt->icon_img), shell_widget_get_icon_size((ShellWidget *)bt));
    bt->label = gtk_label_new("Bluetooth");
    GtkWidget *hbox = shell_widget_pack_bar_box(bt->icon_img, bt->label);
    gtk_menu_button_set_child(GTK_MENU_BUTTON(bt->button), hbox);

    /* Build Popover */
    bt->popover = build_bluetooth_popover(bt);
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(bt->button), bt->popover);

    bt->alive = kajo_alive_token_new(bt);
    bt->cancellable = g_cancellable_new();

    return (ShellWidget *)bt;
}

static void
bluetooth_widget_destroy(ShellWidget *widget)
{
    BluetoothWidget *bt = (BluetoothWidget *)widget;
    if (bt == NULL) return;

    kajo_alive_token_invalidate(bt->alive);
    g_clear_pointer(&bt->alive, kajo_alive_token_unref);
    if (bt->cancellable) {
        g_cancellable_cancel(bt->cancellable);
        g_clear_object(&bt->cancellable);
    }

    if (bt->refresh_timer_id != 0) {
        g_source_remove(bt->refresh_timer_id);
        bt->refresh_timer_id = 0;
    }

    if (bt->popover) {
        g_signal_handlers_disconnect_by_data(bt->popover, bt);
        ShellBluetoothPopover *pop = (ShellBluetoothPopover *)bt->popover;
        if (pop->settings_btn)
            g_signal_handlers_disconnect_by_data(pop->settings_btn, bt);
    }
    if (bt->power_switch)
        g_signal_handlers_disconnect_by_data(bt->power_switch, bt);
    if (bt->scan_btn)
        g_signal_handlers_disconnect_by_data(bt->scan_btn, bt);
    clear_list_box(bt->paired_list_box);
    clear_list_box(bt->discovered_list_box);
    g_clear_pointer(&bt->device_rows, g_hash_table_unref);

    if (bt->is_discovering && bt->adapter_proxy != NULL) {
        g_dbus_proxy_call(bt->adapter_proxy, "StopDiscovery", NULL,
                          G_DBUS_CALL_FLAGS_NONE, 3000, NULL,
                          on_bt_proxy_call_log_done, (gpointer)"StopDiscovery");
        bt->is_discovering = FALSE;
    }

    if (bt->agent_reg_id > 0 && bt->bus != NULL) {
        g_dbus_connection_call(
            bt->bus, BLUEZ_SERVICE, "/org/bluez", BLUEZ_AGENT_MGR_IFACE,
            "UnregisterAgent", g_variant_new("(o)", AGENT_PATH),
            NULL, G_DBUS_CALL_FLAGS_NONE, 3000, NULL,
            on_bluez_agent_call_done, (gpointer)"UnregisterAgent");
        g_dbus_connection_unregister_object(bt->bus, bt->agent_reg_id);
        bt->agent_reg_id = 0;
    }
    if (bt->object_manager != NULL) {
        g_signal_handlers_disconnect_by_data(bt->object_manager, bt);
        bt->om_added_id = 0;
        bt->om_removed_id = 0;
        bt->om_props_id = 0;
        bt->om_owner_id = 0;
        bt->om_signals_blocked = FALSE;
        g_object_unref(bt->object_manager);
        bt->object_manager = NULL;
    }
    if (bt->adapter_proxy != NULL) {
        g_object_unref(bt->adapter_proxy);
    }
    if (bt->bus != NULL) {
        g_object_unref(bt->bus);
    }

    g_free(bt->connected_device_name);
    g_free(bt);
}

static GtkWidget *
bluetooth_widget_get_widget(ShellWidget *widget)
{
    BluetoothWidget *bt = (BluetoothWidget *)widget;
    return bt->button;
}

static void
bluetooth_widget_enable(ShellWidget *widget)
{
    BluetoothWidget *bt = (BluetoothWidget *)widget;
    if (bt) {
        bt->disabled = FALSE;
        bt->panel_active = shell_app_is_panel_active(widget->app);
        if (bt->icon_img) {
            gtk_image_set_pixel_size(GTK_IMAGE(bt->icon_img), shell_widget_get_icon_size(widget));
        }
        shell_widget_apply_mode_visibility(widget->mode, bt->icon_img, bt->label);
        bluetooth_sync_om_signals(bt);
        refresh_bluetooth_state(bt);
    }
}

static void
bluetooth_widget_disable(ShellWidget *widget)
{
    BluetoothWidget *bt = (BluetoothWidget *)widget;
    if (bt) {
        bt->disabled = TRUE;
        if (bt->refresh_timer_id != 0) {
            g_source_remove(bt->refresh_timer_id);
            bt->refresh_timer_id = 0;
        }
        bluetooth_sync_om_signals(bt);
    }
}

static void
bluetooth_widget_set_active(ShellWidget *widget, gboolean active)
{
    BluetoothWidget *bt = (BluetoothWidget *)widget;
    if (bt == NULL)
        return;

    bt->panel_active = active ? TRUE : FALSE;

    shell_widget_apply_mode_visibility(widget->mode, bt->icon_img, bt->label);
    bluetooth_sync_om_signals(bt);

    if (!bluetooth_should_refresh(bt)) {
        if (bt->refresh_timer_id != 0) {
            g_source_remove(bt->refresh_timer_id);
            bt->refresh_timer_id = 0;
        }
        return;
    }

    if (bt->panel_active) {
        refresh_bluetooth_state(bt);
    }
}

const ShellWidgetClass bluetooth_widget_class = {
    .id = "bluetooth",
    .name = "Bluetooth",
    .create = bluetooth_widget_create,
    .destroy = bluetooth_widget_destroy,
    .get_widget = bluetooth_widget_get_widget,
    .enable = bluetooth_widget_enable,
    .disable = bluetooth_widget_disable,
    .set_active = bluetooth_widget_set_active,
};

/* ─── Unit Test Helpers ─── */

void
bluetooth_widget_test_reconcile(ShellWidget *widget,
                                gboolean is_powered,
                                gboolean is_discovering,
                                const BluetoothDeviceSnapshot *devices,
                                gsize count)
{
    BluetoothWidget *bt = (BluetoothWidget *)widget;
    if (bt == NULL || bt->paired_list_box == NULL)
        return;

    bt->is_powered = is_powered;
    bt->is_discovering = is_discovering;

    if (bluetooth_begin_devices_reconcile(bt)) {
        for (gsize i = 0; i < count; i++) {
            bluetooth_reconcile_device_entry(bt,
                                             devices[i].path,
                                             devices[i].name,
                                             devices[i].paired,
                                             devices[i].connected);
        }
        bluetooth_prune_stale_device_rows(bt);
        update_discovered_placeholder(bt);
    }
    update_bluetooth_ui(bt);
}

guint
bluetooth_widget_test_get_row_alloc_count(const ShellWidget *widget)
{
    const BluetoothWidget *bt = (const BluetoothWidget *)widget;
    return bt ? bt->row_alloc_count : 0;
}

GtkWidget *
bluetooth_widget_test_get_device_button(const ShellWidget *widget, const char *dev_path)
{
    const BluetoothWidget *bt = (const BluetoothWidget *)widget;
    if (bt == NULL || bt->device_rows == NULL || dev_path == NULL)
        return NULL;
    BluetoothDeviceRow *row = g_hash_table_lookup(bt->device_rows, dev_path);
    return row ? row->act_btn : NULL;
}

GtkWidget *
bluetooth_widget_test_get_device_row_box(const ShellWidget *widget, const char *dev_path)
{
    const BluetoothWidget *bt = (const BluetoothWidget *)widget;
    if (bt == NULL || bt->device_rows == NULL || dev_path == NULL)
        return NULL;
    BluetoothDeviceRow *row = g_hash_table_lookup(bt->device_rows, dev_path);
    return row ? row->row_box : NULL;
}

void
bluetooth_widget_test_get_list_counts(const ShellWidget *widget,
                                      guint *paired_rows,
                                      guint *discovered_rows,
                                      guint *connected_count)
{
    const BluetoothWidget *bt = (const BluetoothWidget *)widget;
    guint paired = 0;
    guint discovered = 0;

    if (bt && bt->paired_list_box) {
        for (GtkWidget *c = gtk_widget_get_first_child(bt->paired_list_box);
             c != NULL; c = gtk_widget_get_next_sibling(c)) {
            if (GTK_IS_LIST_BOX_ROW(c))
                paired++;
        }
    }
    if (bt && bt->discovered_list_box) {
        for (GtkWidget *c = gtk_widget_get_first_child(bt->discovered_list_box);
             c != NULL; c = gtk_widget_get_next_sibling(c)) {
            if (GTK_IS_LIST_BOX_ROW(c))
                discovered++;
        }
    }
    if (paired_rows) *paired_rows = paired;
    if (discovered_rows) *discovered_rows = discovered;
    if (connected_count) *connected_count = bt ? bt->connected_count : 0;
}

gboolean
bluetooth_widget_test_lists_visible(const ShellWidget *widget)
{
    const BluetoothWidget *bt = (const BluetoothWidget *)widget;
    if (bt == NULL || bt->paired_list_box == NULL || bt->discovered_list_box == NULL)
        return FALSE;
    return gtk_widget_get_visible(bt->paired_list_box) ||
           gtk_widget_get_visible(bt->discovered_list_box);
}

void
bluetooth_widget_test_schedule_refresh(ShellWidget *widget)
{
    schedule_bluetooth_refresh((BluetoothWidget *)widget);
}

guint
bluetooth_widget_test_get_refresh_timer_id(const ShellWidget *widget)
{
    const BluetoothWidget *bt = (const BluetoothWidget *)widget;
    return bt ? bt->refresh_timer_id : 0;
}

guint
bluetooth_widget_test_get_device_row_count(const ShellWidget *widget)
{
    const BluetoothWidget *bt = (const BluetoothWidget *)widget;
    return (bt && bt->device_rows) ? g_hash_table_size(bt->device_rows) : 0;
}
