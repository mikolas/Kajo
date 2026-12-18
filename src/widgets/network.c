#include "widget.h"
#include "../common/alive_token.h"
#include "../dbus_helpers.h"
#include <gio/gio.h>
#include <gtk/gtk.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NM_DBUS_SERVICE           "org.freedesktop.NetworkManager"
#define NM_DBUS_PATH              "/org/freedesktop/NetworkManager"
#define NM_DBUS_INTERFACE         "org.freedesktop.NetworkManager"
#define NM_DEVICE_INTERFACE       "org.freedesktop.NetworkManager.Device"
#define NM_WIRELESS_INTERFACE     "org.freedesktop.NetworkManager.Device.Wireless"
#define NM_AP_INTERFACE           "org.freedesktop.NetworkManager.AccessPoint"
#define NM_ACTIVE_CONN_INTERFACE  "org.freedesktop.NetworkManager.Connection.Active"
#define NM_IP4_CONFIG_INTERFACE   "org.freedesktop.NetworkManager.IP4Config"

extern const ShellWidgetClass network_widget_class;

typedef struct {
    ShellWidget base;
    ShellCompositor *compositor;
    GtkWidget *button;
    GtkWidget *icon_img;
    GtkWidget *label;
    GtkWidget *popover;

    /* Popover UI elements */
    GtkWidget *status_badge;
    GtkWidget *wifi_switch;
    GtkWidget *active_conn_box;
    GtkWidget *active_ssid_label;
    GtkWidget *active_ip_label;
    GtkWidget *net_speed_label;
    GtkWidget *active_signal_bar;
    GtkWidget *ap_list_box;
    GtkWidget *settings_btn;

    /* Network Throughput State */
    guint64 prev_rx_bytes;
    guint64 prev_tx_bytes;
    gint64 prev_time;

    /* D-Bus proxies */
    KajoAliveToken *alive;
    GCancellable *cancellable;
    GDBusProxy *nm_proxy;
    GDBusProxy *conn_proxy;
    gchar *active_conn_path;
    guint conn_gen;
    guint ip4_gen;
    guint timer_id;

    gboolean wifi_enabled;
    gboolean is_connected;
    gchar *primary_ssid;
    gchar *primary_ip;
    guint8 signal_strength;
    gboolean is_ethernet;
} NetworkWidget;

static void update_network_ui(NetworkWidget *net);
static void refresh_network_state(NetworkWidget *net);

/* ─── D-Bus Helper Functions ─── */

static gboolean
on_wifi_switch_toggled(GtkSwitch *sw G_GNUC_UNUSED, gboolean state, gpointer user_data G_GNUC_UNUSED)
{
    shell_dbus_nm_set_wireless_enabled_async(state);
    return FALSE;
}

typedef struct {
    KajoAliveToken *tok;
    guint gen;
} NetAsyncGenCtx;

static void
net_async_gen_ctx_free(NetAsyncGenCtx *ctx)
{
    if (!ctx) return;
    g_clear_pointer(&ctx->tok, kajo_alive_token_unref);
    g_free(ctx);
}

static void
on_nm_properties_changed(GDBusProxy *proxy G_GNUC_UNUSED,
                         GVariant   *changed_properties G_GNUC_UNUSED,
                         GStrv       invalidated_properties G_GNUC_UNUSED,
                         gpointer    user_data)
{
    NetworkWidget *net = user_data;
    if (net)
        refresh_network_state(net);
}

static void
on_ip4_address_ready(GObject *source, GAsyncResult *res, gpointer user_data)
{
    NetAsyncGenCtx *ctx = user_data;
    g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, &err);

    NetworkWidget *net = kajo_alive_token_get(ctx->tok);
    if (!net || g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED) || ctx->gen != net->ip4_gen) {
        net_async_gen_ctx_free(ctx);
        return;
    }

    if (reply) {
        g_autoptr(GVariant) addrs_var = NULL;
        g_variant_get(reply, "(v)", &addrs_var);
        if (addrs_var && g_variant_n_children(addrs_var) > 0) {
            g_autoptr(GVariant) child = g_variant_get_child_value(addrs_var, 0);
            g_autoptr(GVariant) address_val = g_variant_lookup_value(child, "address", G_VARIANT_TYPE_STRING);
            if (address_val) {
                g_free(net->primary_ip);
                net->primary_ip = g_variant_dup_string(address_val, NULL);
                update_network_ui(net);
            }
        }
    }
    net_async_gen_ctx_free(ctx);
}

static void
read_conn_proxy_info(NetworkWidget *net)
{
    if (!net || !net->conn_proxy)
        return;

    GDBusProxy *conn_proxy = net->conn_proxy;
    GVariant *id_var = g_dbus_proxy_get_cached_property(conn_proxy, "Id");
    GVariant *type_var = g_dbus_proxy_get_cached_property(conn_proxy, "Type");

    if (id_var != NULL) {
        g_free(net->primary_ssid);
        net->primary_ssid = g_variant_dup_string(id_var, NULL);
        g_variant_unref(id_var);
    }

    if (type_var != NULL) {
        const gchar *type_str = g_variant_get_string(type_var, NULL);
        net->is_ethernet = (g_strcmp0(type_str, "802-3-ethernet") == 0);
        g_variant_unref(type_var);
    }

    net->is_connected = TRUE;

    gboolean popover_open = net->popover && gtk_widget_get_mapped(net->popover);
    if (popover_open && net->alive) {
        GVariant *ip4_var = g_dbus_proxy_get_cached_property(conn_proxy, "Ip4Config");
        if (ip4_var != NULL) {
            const gchar *ip4_path = g_variant_get_string(ip4_var, NULL);
            GDBusConnection *bus = g_dbus_proxy_get_connection(conn_proxy);
            if (bus && ip4_path && g_strcmp0(ip4_path, "/") != 0) {
                net->ip4_gen++;
                NetAsyncGenCtx *ctx = g_new0(NetAsyncGenCtx, 1);
                ctx->tok = kajo_alive_token_ref(net->alive);
                ctx->gen = net->ip4_gen;
                g_dbus_connection_call(
                    bus, NM_DBUS_SERVICE, ip4_path,
                    "org.freedesktop.DBus.Properties", "Get",
                    g_variant_new("(ss)", NM_IP4_CONFIG_INTERFACE, "AddressData"),
                    G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, 3000,
                    net->cancellable, on_ip4_address_ready, ctx);
            }
            g_variant_unref(ip4_var);
        }
    }
}

static void
on_conn_proxy_ready(GObject *source G_GNUC_UNUSED, GAsyncResult *res, gpointer user_data)
{
    NetAsyncGenCtx *ctx = user_data;
    g_autoptr(GError) err = NULL;
    g_autoptr(GDBusProxy) proxy = g_dbus_proxy_new_for_bus_finish(res, &err);

    NetworkWidget *net = kajo_alive_token_get(ctx->tok);
    if (!net || !proxy || g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED) ||
        ctx->gen != net->conn_gen) {
        net_async_gen_ctx_free(ctx);
        return;
    }

    if (net->conn_proxy) {
        g_signal_handlers_disconnect_by_data(net->conn_proxy, net);
        g_clear_object(&net->conn_proxy);
    }
    net->conn_proxy = g_steal_pointer(&proxy);
    g_signal_connect(net->conn_proxy, "g-properties-changed",
                     G_CALLBACK(on_nm_properties_changed), net);

    read_conn_proxy_info(net);
    update_network_ui(net);
    net_async_gen_ctx_free(ctx);
}

static void
fetch_primary_connection_info(NetworkWidget *net, const gchar *active_path)
{
    if (active_path == NULL || g_strcmp0(active_path, "/") == 0) {
        net->conn_gen++;
        net->ip4_gen++;
        if (net->conn_proxy) {
            g_signal_handlers_disconnect_by_data(net->conn_proxy, net);
            g_clear_object(&net->conn_proxy);
        }
        g_clear_pointer(&net->active_conn_path, g_free);
        net->is_connected = FALSE;
        g_free(net->primary_ssid);
        net->primary_ssid = NULL;
        g_free(net->primary_ip);
        net->primary_ip = NULL;
        net->signal_strength = 0;
        net->is_ethernet = FALSE;
        return;
    }

    if (g_strcmp0(net->active_conn_path, active_path) != 0) {
        net->conn_gen++;
        net->ip4_gen++;
        if (net->conn_proxy) {
            g_signal_handlers_disconnect_by_data(net->conn_proxy, net);
            g_clear_object(&net->conn_proxy);
        }
        g_free(net->active_conn_path);
        net->active_conn_path = g_strdup(active_path);
        g_clear_pointer(&net->primary_ip, g_free);

        if (net->alive) {
            NetAsyncGenCtx *ctx = g_new0(NetAsyncGenCtx, 1);
            ctx->tok = kajo_alive_token_ref(net->alive);
            ctx->gen = net->conn_gen;
            g_dbus_proxy_new_for_bus(
                G_BUS_TYPE_SYSTEM, G_DBUS_PROXY_FLAGS_NONE, NULL,
                NM_DBUS_SERVICE, active_path, NM_ACTIVE_CONN_INTERFACE,
                net->cancellable, on_conn_proxy_ready, ctx);
        }
        return;
    }

    if (net->conn_proxy)
        read_conn_proxy_info(net);
}

static void
refresh_network_state(NetworkWidget *net)
{
    if (net->nm_proxy == NULL)
        return;

    GVariant *wireless_var = g_dbus_proxy_get_cached_property(net->nm_proxy, "WirelessEnabled");
    if (wireless_var != NULL) {
        net->wifi_enabled = g_variant_get_boolean(wireless_var);
        g_variant_unref(wireless_var);
    }

    GVariant *primary_var = g_dbus_proxy_get_cached_property(net->nm_proxy, "PrimaryConnection");
    if (primary_var != NULL) {
        const gchar *primary_path = g_variant_get_string(primary_var, NULL);
        fetch_primary_connection_info(net, primary_path);
        g_variant_unref(primary_var);
    } else {
        fetch_primary_connection_info(net, NULL);
    }

    update_network_ui(net);
}

static void
update_network_ui(NetworkWidget *net)
{
    /* 1. Update Panel Icon & Label */
    const gchar *icon_name;
    gchar label_text[128];

    if (!net->is_connected) {
        icon_name = "tb-wifi-off-symbolic";
        snprintf(label_text, sizeof(label_text), "Offline");
    } else if (net->is_ethernet) {
        icon_name = "network-wired-symbolic";
        snprintf(label_text, sizeof(label_text), "%s",
                 net->primary_ssid ? net->primary_ssid : "Ethernet");
    } else {
        icon_name = "tb-wifi-symbolic";
        snprintf(label_text, sizeof(label_text), "%s",
                 net->primary_ssid ? net->primary_ssid : "Wi-Fi");
    }

    gtk_image_set_from_icon_name(GTK_IMAGE(net->icon_img), icon_name);
    gtk_label_set_text(GTK_LABEL(net->label), label_text);
    shell_widget_apply_mode_visibility(net->base.mode, net->icon_img, net->label);

    if (net->status_badge != NULL) {
        gtk_widget_remove_css_class(net->status_badge, "active");
        gtk_widget_remove_css_class(net->status_badge, "success");
        if (!net->is_connected) {
            gtk_label_set_text(GTK_LABEL(net->status_badge),
                               net->wifi_enabled ? "[ OFFLINE ]" : "[ DISABLED ]");
        } else if (net->is_ethernet) {
            gtk_label_set_text(GTK_LABEL(net->status_badge), "[ ETHERNET ]");
            gtk_widget_add_css_class(net->status_badge, "success");
        } else {
            gtk_label_set_text(GTK_LABEL(net->status_badge), "[ WI-FI ]");
            gtk_widget_add_css_class(net->status_badge, "active");
        }
    }

    /* 2. Update Popover Controls (Popout-Gated) */
    gboolean popover_open = net->popover && gtk_widget_get_mapped(net->popover);
    if (!popover_open)
        return;

    if (net->wifi_switch != NULL) {
        g_signal_handlers_block_by_func(net->wifi_switch, on_wifi_switch_toggled, net);
        gtk_switch_set_active(GTK_SWITCH(net->wifi_switch), net->wifi_enabled);
        g_signal_handlers_unblock_by_func(net->wifi_switch, on_wifi_switch_toggled, net);
    }

    if (net->active_ssid_label != NULL) {
        gtk_label_set_text(GTK_LABEL(net->active_ssid_label),
                           net->primary_ssid ? net->primary_ssid : "Not Connected");
    }

    if (net->active_ip_label != NULL) {
        gchar ip_buf[64];
        snprintf(ip_buf, sizeof(ip_buf), "IP: %s",
                 net->primary_ip ? net->primary_ip : "--");
        gtk_label_set_text(GTK_LABEL(net->active_ip_label), ip_buf);
    }

    if (net->net_speed_label != NULL) {
        FILE *fp = fopen("/proc/net/dev", "r");
        if (fp) {
            char line[256];
            guint64 total_rx = 0, total_tx = 0;
            if (fgets(line, sizeof(line), fp) && fgets(line, sizeof(line), fp)) {
                while (fgets(line, sizeof(line), fp)) {
                    gchar *colon = strchr(line, ':');
                    if (!colon) continue;
                    *colon = '\0';
                    gchar *iface = g_strstrip(line);
                    if (g_strcmp0(iface, "lo") == 0) continue;

                    guint64 rx = 0, tx = 0, dummy = 0;
                    if (sscanf(colon + 1, "%lu %lu %lu %lu %lu %lu %lu %lu %lu",
                               &rx, &dummy, &dummy, &dummy, &dummy, &dummy, &dummy, &dummy, &tx) >= 9) {
                        total_rx += rx;
                        total_tx += tx;
                    }
                }
            }
            fclose(fp);

            gint64 now = g_get_monotonic_time();
            if (net->prev_time > 0 && net->prev_rx_bytes <= total_rx && net->prev_tx_bytes <= total_tx) {
                double dt = (double)(now - net->prev_time) / 1000000.0;
                if (dt > 0.1) {
                    double rx_speed = (double)(total_rx - net->prev_rx_bytes) / dt;
                    double tx_speed = (double)(total_tx - net->prev_tx_bytes) / dt;

                    gchar *rx_str = rx_speed >= 1024 * 1024 ? g_strdup_printf("%.1f MB/s", rx_speed / (1024.0 * 1024.0)) : g_strdup_printf("%.0f KB/s", rx_speed / 1024.0);
                    gchar *tx_str = tx_speed >= 1024 * 1024 ? g_strdup_printf("%.1f MB/s", tx_speed / (1024.0 * 1024.0)) : g_strdup_printf("%.0f KB/s", tx_speed / 1024.0);

                    gchar *spd_buf = g_strdup_printf("Speed: ⬇ %s   ⬆ %s", rx_str, tx_str);
                    gtk_label_set_text(GTK_LABEL(net->net_speed_label), spd_buf);

                    g_free(rx_str);
                    g_free(tx_str);
                    g_free(spd_buf);
                }
            }

            net->prev_rx_bytes = total_rx;
            net->prev_tx_bytes = total_tx;
            net->prev_time = now;
        }
    }
}

static gboolean
on_timer_tick(gpointer user_data)
{
    NetworkWidget *net = user_data;
    refresh_network_state(net);
    return G_SOURCE_CONTINUE;
}

static void
on_launch_network_settings_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    NetworkWidget *net = user_data;
    shell_spawn_settings("network", net ? net->popover : NULL);
}

/* ─── Declarative GtkPopover Template Subclass ─── */

typedef struct _ShellNetworkPopover {
    GtkPopover parent_instance;

    GtkWidget *wifi_switch;
    GtkWidget *active_ssid_label;
    GtkWidget *active_ip_label;
    GtkWidget *net_speed_label;
    GtkWidget *status_badge;
    GtkWidget *settings_btn;
    gboolean   template_disposed;
} ShellNetworkPopover;

typedef struct _ShellNetworkPopoverClass {
    GtkPopoverClass parent_class;
} ShellNetworkPopoverClass;

G_DEFINE_TYPE(ShellNetworkPopover, shell_network_popover, GTK_TYPE_POPOVER)

static void
shell_network_popover_dispose(GObject *object)
{
    ShellNetworkPopover *self = (ShellNetworkPopover *)object;
    if (!self->template_disposed) {
        self->template_disposed = TRUE;
        gtk_widget_dispose_template(GTK_WIDGET(self), shell_network_popover_get_type());
    }
    G_OBJECT_CLASS(shell_network_popover_parent_class)->dispose(object);
}

static void
shell_network_popover_init(ShellNetworkPopover *self)
{
    gtk_widget_init_template(GTK_WIDGET(self));
}

static void
shell_network_popover_class_init(ShellNetworkPopoverClass *klass)
{
    G_OBJECT_CLASS(klass)->dispose = shell_network_popover_dispose;
    GtkWidgetClass *widget_class = GTK_WIDGET_CLASS(klass);

    gtk_widget_class_set_template_from_resource(
        widget_class, "/org/kajo/shell/ui/network_popover.ui");

    gtk_widget_class_bind_template_child(widget_class, ShellNetworkPopover, wifi_switch);
    gtk_widget_class_bind_template_child(widget_class, ShellNetworkPopover, active_ssid_label);
    gtk_widget_class_bind_template_child(widget_class, ShellNetworkPopover, active_ip_label);
    gtk_widget_class_bind_template_child(widget_class, ShellNetworkPopover, net_speed_label);
    gtk_widget_class_bind_template_child(widget_class, ShellNetworkPopover, status_badge);
    gtk_widget_class_bind_template_child(widget_class, ShellNetworkPopover, settings_btn);
}

/* ─── Popover Builder ─── */

static void
on_network_popover_map(GtkWidget *widget G_GNUC_UNUSED, gpointer user_data)
{
    NetworkWidget *net = user_data;
    if (!net)
        return;
    refresh_network_state(net);
    if (net->timer_id == 0) {
        net->timer_id = g_timeout_add_seconds(3, on_timer_tick, net);
    }
}

static void
on_network_popover_unmap(GtkWidget *widget G_GNUC_UNUSED, gpointer user_data)
{
    NetworkWidget *net = user_data;
    if (!net)
        return;
    if (net->timer_id != 0) {
        g_source_remove(net->timer_id);
        net->timer_id = 0;
    }
}

static GtkWidget *
build_network_popover(NetworkWidget *net)
{
    ShellNetworkPopover *popover = g_object_new(shell_network_popover_get_type(), NULL);

    net->status_badge = popover->status_badge;
    net->wifi_switch = popover->wifi_switch;
    net->active_ssid_label = popover->active_ssid_label;
    net->active_ip_label = popover->active_ip_label;
    net->net_speed_label = popover->net_speed_label;
    net->settings_btn = popover->settings_btn;

    g_signal_connect(popover, "map", G_CALLBACK(on_network_popover_map), net);
    g_signal_connect(popover, "unmap", G_CALLBACK(on_network_popover_unmap), net);

    g_signal_connect(popover->wifi_switch, "state-set",
                     G_CALLBACK(on_wifi_switch_toggled), net);

    g_signal_connect(popover->settings_btn, "clicked",
                     G_CALLBACK(on_launch_network_settings_clicked), net);

    return GTK_WIDGET(popover);
}

static void
on_nm_name_owner_changed(GObject *object G_GNUC_UNUSED,
                         GParamSpec *pspec G_GNUC_UNUSED,
                         gpointer user_data)
{
    NetworkWidget *net = user_data;
    if (!net)
        return;
    refresh_network_state(net);
}

static void
on_nm_proxy_ready(GObject *source G_GNUC_UNUSED, GAsyncResult *res, gpointer user_data)
{
    g_autoptr(KajoAliveToken) tok = user_data;
    g_autoptr(GError) err = NULL;
    g_autoptr(GDBusProxy) proxy = g_dbus_proxy_new_for_bus_finish(res, &err);

    NetworkWidget *net = kajo_alive_token_get(tok);
    if (!net || !proxy || g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        return;

    if (net->nm_proxy) {
        g_signal_handlers_disconnect_by_data(net->nm_proxy, net);
        g_clear_object(&net->nm_proxy);
    }
    net->nm_proxy = g_steal_pointer(&proxy);
    g_signal_connect(net->nm_proxy, "g-properties-changed",
                     G_CALLBACK(on_nm_properties_changed), net);
    g_signal_connect(net->nm_proxy, "notify::g-name-owner",
                     G_CALLBACK(on_nm_name_owner_changed), net);
    refresh_network_state(net);
}

/* ─── ShellWidget Interface ─── */

static ShellWidget *
network_widget_create(ShellCompositor *compositor)
{
    NetworkWidget *net = g_new0(NetworkWidget, 1);
    net->base.klass = &network_widget_class;
    net->compositor = compositor;
    net->wifi_enabled = TRUE;

    /* Build Panel Button */
    net->button = gtk_menu_button_new();
    gtk_menu_button_set_has_frame(GTK_MENU_BUTTON(net->button), FALSE);
    gtk_widget_add_css_class(net->button, "shell-widget");
    gtk_widget_add_css_class(net->button, "shell-widget-network");

    net->icon_img = gtk_image_new_from_icon_name("tb-wifi-symbolic");
    gtk_image_set_pixel_size(GTK_IMAGE(net->icon_img), shell_widget_get_icon_size((ShellWidget *)net));
    net->label = gtk_label_new("Wi-Fi");
    GtkWidget *hbox = shell_widget_pack_bar_box(net->icon_img, net->label);
    gtk_menu_button_set_child(GTK_MENU_BUTTON(net->button), hbox);

    /* Build Popover */
    net->popover = build_network_popover(net);
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(net->button), net->popover);

    /* Init NetworkManager D-Bus Proxy asynchronously */
    net->alive = kajo_alive_token_new(net);
    net->cancellable = g_cancellable_new();
    g_dbus_proxy_new_for_bus(
        G_BUS_TYPE_SYSTEM, G_DBUS_PROXY_FLAGS_NONE, NULL,
        NM_DBUS_SERVICE, NM_DBUS_PATH, NM_DBUS_INTERFACE,
        net->cancellable, on_nm_proxy_ready, kajo_alive_token_ref(net->alive));

    update_network_ui(net);

    return (ShellWidget *)net;
}

static void
network_widget_destroy(ShellWidget *widget)
{
    NetworkWidget *net = (NetworkWidget *)widget;
    if (net == NULL)
        return;

    kajo_alive_token_invalidate(net->alive);
    g_clear_pointer(&net->alive, kajo_alive_token_unref);
    if (net->cancellable) {
        g_cancellable_cancel(net->cancellable);
        g_clear_object(&net->cancellable);
    }

    if (net->timer_id != 0) {
        g_source_remove(net->timer_id);
        net->timer_id = 0;
    }

    if (net->wifi_switch)
        g_signal_handlers_disconnect_by_data(net->wifi_switch, net);
    if (net->settings_btn)
        g_signal_handlers_disconnect_by_data(net->settings_btn, net);
    if (net->popover)
        g_signal_handlers_disconnect_by_data(net->popover, net);

    if (net->conn_proxy != NULL) {
        g_signal_handlers_disconnect_by_data(net->conn_proxy, net);
        g_object_unref(net->conn_proxy);
        net->conn_proxy = NULL;
    }
    if (net->nm_proxy != NULL) {
        g_signal_handlers_disconnect_by_data(net->nm_proxy, net);
        g_object_unref(net->nm_proxy);
        net->nm_proxy = NULL;
    }

    g_free(net->active_conn_path);
    g_free(net->primary_ssid);
    g_free(net->primary_ip);
    g_free(net);
}

static GtkWidget *
network_widget_get_widget(ShellWidget *widget)
{
    NetworkWidget *net = (NetworkWidget *)widget;
    return net->button;
}

static void
network_widget_enable(ShellWidget *widget)
{
    NetworkWidget *net = (NetworkWidget *)widget;
    if (net) {
        if (net->icon_img)
            gtk_image_set_pixel_size(GTK_IMAGE(net->icon_img), shell_widget_get_icon_size(widget));
        shell_widget_apply_mode_visibility(widget->mode, net->icon_img, net->label);
        refresh_network_state(net);
    }
}

static void
network_widget_disable(ShellWidget *widget)
{
    NetworkWidget *net = (NetworkWidget *)widget;
    if (net && net->timer_id > 0) {
        g_source_remove(net->timer_id);
        net->timer_id = 0;
    }
}

const ShellWidgetClass network_widget_class = {
    .id = "network",
    .name = "Network & Wi-Fi",
    .create = network_widget_create,
    .destroy = network_widget_destroy,
    .get_widget = network_widget_get_widget,
    .enable = network_widget_enable,
    .disable = network_widget_disable,
};
