#include "widget.h"
#include "../common/alive_token.h"
#include <gio/gio.h>
#include <gtk/gtk.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SNW_BUS_NAME "org.kde.StatusNotifierWatcher"
#define SNW_OBJECT_PATH "/StatusNotifierWatcher"
#define SNW_INTERFACE "org.kde.StatusNotifierWatcher"
#define SNI_INTERFACE "org.kde.StatusNotifierItem"

extern const ShellWidgetClass tray_widget_class;

typedef struct _TrayWidget TrayWidget;

typedef struct {
    TrayWidget *tray;
    KajoAliveToken *alive;
    gchar *service;
    gchar *object_path;
    GDBusProxy *proxy;
    GCancellable *cancellable;
    GtkWidget *button;
    GtkWidget *icon_img;
    gchar *icon_name;
    gchar *title;
    gchar *menu_path;
    gpointer signal_pair;
    gulong signal_id;
    guint name_watcher_id;
} TrayItem;

struct _TrayWidget {
    ShellWidget base;
    ShellCompositor *compositor;
    GtkWidget *box;
    GPtrArray *items; /* Array of TrayItem* */

    GDBusConnection *bus;
    guint watcher_owner_id;
    guint watcher_reg_id;
};

typedef struct {
    TrayWidget *tray;
    TrayItem   *item;
} TrayPair;

static void refresh_tray_item(TrayWidget *tray, TrayItem *item);
static void fetch_tray_item_props_async(TrayItem *item);
static void remove_tray_item(TrayWidget *tray, const gchar *service, const gchar *object_path);
static void on_tray_item_vanished(GDBusConnection *connection, const gchar *name, gpointer user_data);
static void on_sni_signal(GDBusProxy *proxy, gchar *sender_name, gchar *signal_name, GVariant *parameters, gpointer user_data);

/* ─── D-Bus StatusNotifierWatcher Implementation ─── */

static const gchar watcher_introspection_xml[] =
    "<node>"
    "  <interface name='org.kde.StatusNotifierWatcher'>"
    "    <method name='RegisterStatusNotifierItem'>"
    "      <arg type='s' name='service' direction='in'/>"
    "    </method>"
    "    <method name='UnregisterStatusNotifierItem'>"
    "      <arg type='s' name='service' direction='in'/>"
    "    </method>"
    "    <method name='RegisterStatusNotifierHost'>"
    "      <arg type='s' name='service' direction='in'/>"
    "    </method>"
    "    <property type='as' name='RegisteredStatusNotifierItems' access='read'/>"
    "    <property type='b' name='IsStatusNotifierHostRegistered' access='read'/>"
    "    <property type='i' name='ProtocolVersion' access='read'/>"
    "    <signal name='StatusNotifierItemRegistered'>"
    "      <arg type='s' name='service'/>"
    "    </signal>"
    "    <signal name='StatusNotifierItemUnregistered'>"
    "      <arg type='s' name='service'/>"
    "    </signal>"
    "    <signal name='StatusNotifierHostRegistered'/>"
    "  </interface>"
    "</node>";

static void
emit_watcher_item_signal(TrayWidget *tray, const gchar *signal_name,
                         const gchar *service, const gchar *object_path)
{
    if (!tray || !tray->bus || !signal_name || !service)
        return;
    g_autofree gchar *item_id = (object_path && object_path[0] == '/')
        ? g_strconcat(service, object_path, NULL)
        : g_strdup(service);
    g_dbus_connection_emit_signal(
        tray->bus, NULL, SNW_OBJECT_PATH, SNW_INTERFACE,
        signal_name, g_variant_new("(s)", item_id), NULL);
}

static void
parse_sni_service_and_path(const gchar *input, const gchar *sender,
                           gchar **out_service, gchar **out_path)
{
    if (input[0] == '/') {
        *out_service = g_strdup((sender && *sender) ? sender : input);
        *out_path = g_strdup(input);
    } else if (strstr(input, "/") != NULL) {
        gchar **parts = g_strsplit(input, "/", 2);
        *out_service = g_strdup(parts[0]);
        *out_path = g_strconcat("/", parts[1], NULL);
        g_strfreev(parts);
    } else {
        *out_service = g_strdup(input);
        *out_path = g_strdup("/StatusNotifierItem");
    }
}

static void
on_tray_item_clicked(GtkButton *btn, gpointer user_data)
{
    TrayItem *item = user_data;
    if (item && item->proxy) {
        g_dbus_proxy_call(item->proxy, "Activate",
                          g_variant_new("(ii)", 0, 0),
                          G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
    }
}

static void
on_sni_proxy_ready(GObject *source G_GNUC_UNUSED,
                   GAsyncResult *res,
                   gpointer user_data)
{
    g_autoptr(KajoAliveToken) tok = user_data;
    g_autoptr(GError) error = NULL;
    g_autoptr(GDBusProxy) proxy = g_dbus_proxy_new_for_bus_finish(res, &error);
    TrayItem *item = kajo_alive_token_get(tok);
    if (!item || g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        return;

    if (!proxy) {
        remove_tray_item(item->tray, item->service, item->object_path);
        return;
    }

    g_dbus_proxy_set_default_timeout(proxy, 1000);
    item->proxy = g_steal_pointer(&proxy);
    item->signal_id = g_signal_connect(item->proxy, "g-signal", G_CALLBACK(on_sni_signal), item->signal_pair);
    refresh_tray_item(item->tray, item);
}

static void
add_tray_item(TrayWidget *tray, const gchar *service, const gchar *sender)
{
    if (!service || !*service)
        return;

    gchar *parsed_service = NULL;
    gchar *parsed_path = NULL;
    parse_sni_service_and_path(service, sender, &parsed_service, &parsed_path);

    /* Check if already added by (service, object_path) */
    for (guint i = 0; i < tray->items->len; i++) {
        TrayItem *it = g_ptr_array_index(tray->items, i);
        if (g_strcmp0(it->service, parsed_service) == 0 &&
            g_strcmp0(it->object_path, parsed_path) == 0) {
            g_free(parsed_service);
            g_free(parsed_path);
            return;
        }
    }

    TrayItem *item = g_new0(TrayItem, 1);
    item->tray = tray;
    item->alive = kajo_alive_token_new(item);
    item->service = parsed_service;
    item->object_path = parsed_path;

    /* Build UI Button */
    item->button = gtk_button_new();
    gtk_button_set_has_frame(GTK_BUTTON(item->button), FALSE);
    gtk_widget_set_valign(item->button, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(item->button, "tray-item-button");

    gint icon_sz = MIN(18, shell_widget_get_icon_size((ShellWidget *)tray));
    item->icon_img = gtk_image_new_from_icon_name("application-x-executable-symbolic");
    gtk_image_set_pixel_size(GTK_IMAGE(item->icon_img), icon_sz);
    gtk_widget_set_valign(item->icon_img, GTK_ALIGN_CENTER);
    gtk_button_set_child(GTK_BUTTON(item->button), item->icon_img);

    g_signal_connect(item->button, "clicked", G_CALLBACK(on_tray_item_clicked), item);

    gtk_box_append(GTK_BOX(tray->box), item->button);
    g_ptr_array_add(tray->items, item);
    gtk_widget_set_visible(tray->box, TRUE);
    emit_watcher_item_signal(tray, "StatusNotifierItemRegistered", item->service, item->object_path);

    TrayPair *pair = g_new0(TrayPair, 1);
    pair->tray = tray;
    pair->item = item;
    item->signal_pair = pair;
    item->cancellable = g_cancellable_new();

    if (tray->bus && item->service) {
        item->name_watcher_id = g_bus_watch_name_on_connection(
            tray->bus, item->service, G_BUS_NAME_WATCHER_FLAGS_NONE,
            NULL, on_tray_item_vanished, pair, g_free);
    }

    g_dbus_proxy_new_for_bus(
        G_BUS_TYPE_SESSION, G_DBUS_PROXY_FLAGS_NONE, NULL,
        item->service, item->object_path, SNI_INTERFACE,
        item->cancellable, on_sni_proxy_ready, kajo_alive_token_ref(item->alive));
}

static void
on_tray_item_vanished(GDBusConnection *connection G_GNUC_UNUSED,
                      const gchar *name G_GNUC_UNUSED,
                      gpointer user_data)
{
    TrayPair *pair = user_data;
    if (pair && pair->tray && pair->item) {
        remove_tray_item(pair->tray, pair->item->service, pair->item->object_path);
    }
}

static void
remove_tray_item(TrayWidget *tray, const gchar *service, const gchar *object_path)
{
    if (!tray || !service)
        return;

    for (guint i = tray->items->len; i > 0; i--) {
        TrayItem *it = g_ptr_array_index(tray->items, i - 1);
        gboolean match = (g_strcmp0(it->service, service) == 0) &&
                         (object_path == NULL || g_strcmp0(it->object_path, object_path) == 0);
        if (!match)
            continue;

        g_autofree gchar *sig_service = g_strdup(it->service);
        g_autofree gchar *sig_path = g_strdup(it->object_path);

        kajo_alive_token_invalidate(it->alive);
        g_clear_pointer(&it->alive, kajo_alive_token_unref);
        if (it->cancellable) {
            g_cancellable_cancel(it->cancellable);
            g_clear_object(&it->cancellable);
        }
        if (it->button) {
            g_signal_handlers_disconnect_by_data(it->button, it);
            gtk_box_remove(GTK_BOX(tray->box), it->button);
        }
        if (it->signal_id > 0 && it->proxy) {
            g_signal_handler_disconnect(it->proxy, it->signal_id);
            it->signal_id = 0;
        }
        if (it->name_watcher_id > 0) {
            g_bus_unwatch_name(it->name_watcher_id);
            it->name_watcher_id = 0;
            it->signal_pair = NULL;
        } else {
            g_free(it->signal_pair);
            it->signal_pair = NULL;
        }
        if (it->proxy) {
            g_object_unref(it->proxy);
            it->proxy = NULL;
        }
        g_free(it->service);
        g_free(it->object_path);
        g_free(it->icon_name);
        g_free(it->title);
        g_free(it->menu_path);
        g_free(it);
        g_ptr_array_remove_index(tray->items, i - 1);
        gtk_widget_set_visible(tray->box, tray->items->len > 0);
        emit_watcher_item_signal(tray, "StatusNotifierItemUnregistered", sig_service, sig_path);
        if (object_path != NULL)
            break;
    }
}

static gboolean
decode_and_set_pixmap(GtkWidget *icon_img, GVariant *pixmap_var)
{
    if (!pixmap_var || !g_variant_is_of_type(pixmap_var, G_VARIANT_TYPE("a(iiay)")))
        return FALSE;

    GVariantIter iter;
    g_variant_iter_init(&iter, pixmap_var);

    gint best_w = 0, best_h = 0;
    GVariant *best_bytes_var = NULL;

    gint w, h;
    GVariant *bytes_var;
    while (g_variant_iter_next(&iter, "(ii@ay)", &w, &h, &bytes_var)) {
        if (w > 0 && h > 0 && w <= 256 && h <= 256 && w > best_w) {
            if (best_bytes_var) g_variant_unref(best_bytes_var);
            best_w = w;
            best_h = h;
            best_bytes_var = bytes_var;
        } else {
            g_variant_unref(bytes_var);
        }
    }

    if (!best_bytes_var || best_w <= 0 || best_h <= 0)
        return FALSE;

    gsize data_len = 0;
    const guchar *raw_data = (const guchar *)g_variant_get_fixed_array(best_bytes_var, &data_len, sizeof(guchar));
    if (!raw_data || data_len < (gsize)(best_w * best_h * 4)) {
        g_variant_unref(best_bytes_var);
        return FALSE;
    }

    guchar *rgba = g_malloc((gsize)best_w * (gsize)best_h * 4);
    for (int i = 0; i < best_w * best_h; i++) {
        guint32 be_px = 0;
        memcpy(&be_px, raw_data + (gsize)i * 4, sizeof(be_px));
        guint32 pixel = GUINT32_FROM_BE(be_px);
        rgba[i * 4 + 0] = (pixel >> 16) & 0xFF; /* R */
        rgba[i * 4 + 1] = (pixel >> 8) & 0xFF;  /* G */
        rgba[i * 4 + 2] = (pixel & 0xFF);         /* B */
        rgba[i * 4 + 3] = (pixel >> 24) & 0xFF; /* A */
    }

    g_variant_unref(best_bytes_var);

    GBytes *gbytes = g_bytes_new_take(rgba, best_w * best_h * 4);
    GdkTexture *texture = gdk_memory_texture_new(best_w, best_h, GDK_MEMORY_R8G8B8A8, gbytes, best_w * 4);
    gtk_image_set_from_paintable(GTK_IMAGE(icon_img), GDK_PAINTABLE(texture));
    g_bytes_unref(gbytes);
    g_object_unref(texture);

    return TRUE;
}

static void
ensure_icon_theme_search_path(GtkIconTheme *icon_theme, const gchar *theme_path)
{
    if (!icon_theme || !theme_path || !*theme_path || !g_file_test(theme_path, G_FILE_TEST_IS_DIR))
        return;

    g_auto(GStrv) existing = gtk_icon_theme_get_search_path(icon_theme);
    if (existing) {
        for (gsize i = 0; existing[i] != NULL; i++) {
            if (g_strcmp0(existing[i], theme_path) == 0)
                return;
        }
    }
    gtk_icon_theme_add_search_path(icon_theme, theme_path);
}

static GVariant *
lookup_tray_prop(TrayItem *item, GVariant *props_dict, const gchar *name)
{
    if (props_dict)
        return g_variant_lookup_value(props_dict, name, NULL);
    if (item && item->proxy)
        return g_dbus_proxy_get_cached_property(item->proxy, name);
    return NULL;
}

static void
apply_tray_item_props(TrayItem *item, GVariant *props_dict)
{
    if (!item || !item->icon_img || !item->button)
        return;

    /* Tooltip Title */
    GVariant *title_var = lookup_tray_prop(item, props_dict, "Title");
    if (title_var != NULL) {
        if (g_variant_is_of_type(title_var, G_VARIANT_TYPE_STRING)) {
            g_free(item->title);
            item->title = g_variant_dup_string(title_var, NULL);
            gtk_widget_set_tooltip_text(item->button, item->title);
        }
        g_variant_unref(title_var);
    }

    GdkDisplay *display = gdk_display_get_default();
    GtkIconTheme *icon_theme = display ? gtk_icon_theme_get_for_display(display) : NULL;

    /* Check IconThemePath (deduplicated to avoid GtkIconTheme::changed cache thrashing) */
    GVariant *theme_path_var = lookup_tray_prop(item, props_dict, "IconThemePath");
    if (theme_path_var != NULL) {
        if (g_variant_is_of_type(theme_path_var, G_VARIANT_TYPE_STRING)) {
            const gchar *theme_path = g_variant_get_string(theme_path_var, NULL);
            ensure_icon_theme_search_path(icon_theme, theme_path);
        }
        g_variant_unref(theme_path_var);
    }

    gboolean icon_resolved = FALSE;

    /* Tier 1 & 2: IconName (verify icon exists in theme so missing names fall through to IconPixmap) */
    GVariant *icon_var = lookup_tray_prop(item, props_dict, "IconName");
    if (icon_var != NULL) {
        if (g_variant_is_of_type(icon_var, G_VARIANT_TYPE_STRING)) {
            const gchar *icon_str = g_variant_get_string(icon_var, NULL);
            if (icon_str && *icon_str) {
                g_free(item->icon_name);
                item->icon_name = g_strdup(icon_str);

                if (icon_str[0] == '/' && g_file_test(icon_str, G_FILE_TEST_EXISTS)) {
                    GFile *file = g_file_new_for_path(icon_str);
                    GIcon *gicon = g_file_icon_new(file);
                    gtk_image_set_from_gicon(GTK_IMAGE(item->icon_img), gicon);
                    g_object_unref(gicon);
                    g_object_unref(file);
                    icon_resolved = TRUE;
                } else if (icon_theme && gtk_icon_theme_has_icon(icon_theme, item->icon_name)) {
                    gtk_image_set_from_icon_name(GTK_IMAGE(item->icon_img), item->icon_name);
                    icon_resolved = TRUE;
                }
            }
        }
        g_variant_unref(icon_var);
    }

    /* Tier 3: IconPixmap ARGB32 bitmap decoding */
    if (!icon_resolved) {
        GVariant *pixmap_var = lookup_tray_prop(item, props_dict, "IconPixmap");
        if (pixmap_var != NULL) {
            icon_resolved = decode_and_set_pixmap(item->icon_img, pixmap_var);
            g_variant_unref(pixmap_var);
        }
    }

    /* Tier 4: Fallback Service / App-ID Icon Lookup */
    if (!icon_resolved && item->service) {
        gchar *lower_service = g_ascii_strdown(item->service, -1);
        if (strstr(lower_service, "discord")) {
            gtk_image_set_from_icon_name(GTK_IMAGE(item->icon_img), "discord");
        } else if (strstr(lower_service, "steam")) {
            gtk_image_set_from_icon_name(GTK_IMAGE(item->icon_img), "steam");
        } else if (strstr(lower_service, "slack")) {
            gtk_image_set_from_icon_name(GTK_IMAGE(item->icon_img), "slack");
        } else if (strstr(lower_service, "telegram")) {
            gtk_image_set_from_icon_name(GTK_IMAGE(item->icon_img), "telegram");
        } else if (strstr(lower_service, "obsidian")) {
            gtk_image_set_from_icon_name(GTK_IMAGE(item->icon_img), "obsidian");
        } else if (strstr(lower_service, "dropbox")) {
            gtk_image_set_from_icon_name(GTK_IMAGE(item->icon_img), "dropbox");
        } else {
            gtk_image_set_from_icon_name(GTK_IMAGE(item->icon_img), "application-x-executable-symbolic");
        }
        g_free(lower_service);
    }
}

static void
on_sni_get_all_props_ready(GObject      *source,
                           GAsyncResult *res,
                           gpointer      user_data)
{
    g_autoptr(KajoAliveToken) tok = user_data;
    g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, &err);

    TrayItem *item = kajo_alive_token_get(tok);
    if (!item || g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        return;

    if (reply) {
        g_autoptr(GVariant) dict = g_variant_get_child_value(reply, 0);
        apply_tray_item_props(item, dict);
    }
}

static void
fetch_tray_item_props_async(TrayItem *item)
{
    if (!item || !item->proxy || !item->alive)
        return;

    GDBusConnection *conn = g_dbus_proxy_get_connection(item->proxy);
    if (!conn)
        return;

    g_dbus_connection_call(
        conn,
        item->service,
        item->object_path,
        "org.freedesktop.DBus.Properties",
        "GetAll",
        g_variant_new("(s)", SNI_INTERFACE),
        G_VARIANT_TYPE("(a{sv})"),
        G_DBUS_CALL_FLAGS_NONE,
        2000,
        item->cancellable,
        on_sni_get_all_props_ready,
        kajo_alive_token_ref(item->alive));
}

static void
refresh_tray_item(TrayWidget *tray G_GNUC_UNUSED, TrayItem *item)
{
    if (!item || !item->proxy)
        return;
    apply_tray_item_props(item, NULL);
}

static void
on_sni_signal(GDBusProxy *proxy G_GNUC_UNUSED,
              gchar *sender_name G_GNUC_UNUSED,
              gchar *signal_name,
              GVariant *parameters G_GNUC_UNUSED,
              gpointer user_data)
{
    TrayPair *pair = user_data;
    if (pair && pair->tray && pair->item) {
        if (g_strcmp0(signal_name, "NewIcon") == 0 ||
            g_strcmp0(signal_name, "NewAttentionIcon") == 0 ||
            g_strcmp0(signal_name, "NewStatus") == 0 ||
            g_strcmp0(signal_name, "NewTitle") == 0 ||
            g_strcmp0(signal_name, "NewToolTip") == 0) {
            fetch_tray_item_props_async(pair->item);
        }
    }
}

static void
handle_watcher_method_call(GDBusConnection *connection G_GNUC_UNUSED,
                           const gchar *sender,
                           const gchar *object_path G_GNUC_UNUSED,
                           const gchar *interface_name G_GNUC_UNUSED,
                           const gchar *method_name,
                           GVariant *parameters,
                           GDBusMethodInvocation *invocation,
                           gpointer user_data)
{
    TrayWidget *tray = user_data;

    if (g_strcmp0(method_name, "RegisterStatusNotifierItem") == 0) {
        const gchar *service = NULL;
        g_variant_get(parameters, "(&s)", &service);
        add_tray_item(tray, service, sender);
        g_dbus_method_invocation_return_value(invocation, NULL);
    } else if (g_strcmp0(method_name, "RegisterStatusNotifierHost") == 0) {
        g_dbus_method_invocation_return_value(invocation, NULL);
    } else if (g_strcmp0(method_name, "UnregisterStatusNotifierItem") == 0) {
        const gchar *service = NULL;
        g_variant_get(parameters, "(&s)", &service);
        if (service && *service) {
            g_autofree gchar *parsed_service = NULL;
            g_autofree gchar *parsed_path = NULL;
            parse_sni_service_and_path(service, sender, &parsed_service, &parsed_path);
            remove_tray_item(tray, parsed_service, parsed_path);
        }
        g_dbus_method_invocation_return_value(invocation, NULL);
    }
}

static GVariant *
handle_watcher_get_property(GDBusConnection *connection G_GNUC_UNUSED,
                            const gchar *sender G_GNUC_UNUSED,
                            const gchar *object_path G_GNUC_UNUSED,
                            const gchar *interface_name G_GNUC_UNUSED,
                            const gchar *property_name,
                            GError **error G_GNUC_UNUSED,
                            gpointer user_data)
{
    TrayWidget *tray = user_data;

    if (g_strcmp0(property_name, "RegisteredStatusNotifierItems") == 0) {
        GVariantBuilder builder;
        g_variant_builder_init(&builder, G_VARIANT_TYPE("as"));
        for (guint i = 0; i < tray->items->len; i++) {
            TrayItem *it = g_ptr_array_index(tray->items, i);
            g_autofree gchar *full = (it->object_path && it->object_path[0] == '/')
                ? g_strconcat(it->service, it->object_path, NULL)
                : g_strdup(it->service);
            g_variant_builder_add(&builder, "s", full);
        }
        return g_variant_builder_end(&builder);
    } else if (g_strcmp0(property_name, "IsStatusNotifierHostRegistered") == 0) {
        return g_variant_new_boolean(TRUE);
    } else if (g_strcmp0(property_name, "ProtocolVersion") == 0) {
        return g_variant_new_int32(0);
    }
    return NULL;
}

static const GDBusInterfaceVTable watcher_vtable = {
    .method_call = handle_watcher_method_call,
    .get_property = handle_watcher_get_property,
    .set_property = NULL,
};

static void
on_bus_acquired(GDBusConnection *connection, const gchar *name, gpointer user_data)
{
    TrayWidget *tray = user_data;
    if (tray->bus != connection) {
        if (tray->bus) g_object_unref(tray->bus);
        tray->bus = g_object_ref(connection);
    }

    GDBusNodeInfo *node_info = g_dbus_node_info_new_for_xml(watcher_introspection_xml, NULL);
    if (node_info && node_info->interfaces) {
        tray->watcher_reg_id = g_dbus_connection_register_object(
            connection, SNW_OBJECT_PATH, node_info->interfaces[0],
            &watcher_vtable, tray, NULL, NULL);
    }
    if (node_info) g_dbus_node_info_unref(node_info);
}

/* ─── ShellWidget Interface ─── */

static ShellWidget *
tray_widget_create(ShellCompositor *compositor)
{
    TrayWidget *tray = g_new0(TrayWidget, 1);
    tray->base.klass = &tray_widget_class;
    tray->compositor = compositor;
    tray->items = g_ptr_array_new();

    tray->box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_widget_set_valign(tray->box, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(tray->box, "shell-widget");
    gtk_widget_add_css_class(tray->box, "shell-widget-tray");
    gtk_widget_set_visible(tray->box, FALSE);

    /* Register D-Bus StatusNotifierWatcher service */
    tray->watcher_owner_id = g_bus_own_name(
        G_BUS_TYPE_SESSION, SNW_BUS_NAME,
        G_BUS_NAME_OWNER_FLAGS_NONE,
        on_bus_acquired, NULL, NULL, tray, NULL);

    return (ShellWidget *)tray;
}

static void
tray_widget_destroy(ShellWidget *widget)
{
    TrayWidget *tray = (TrayWidget *)widget;
    if (tray == NULL)
        return;

    if (tray->watcher_owner_id != 0) {
        g_bus_unown_name(tray->watcher_owner_id);
        tray->watcher_owner_id = 0;
    }

    if (tray->watcher_reg_id > 0 && tray->bus) {
        g_dbus_connection_unregister_object(tray->bus, tray->watcher_reg_id);
        tray->watcher_reg_id = 0;
    }

    if (tray->bus) {
        g_object_unref(tray->bus);
        tray->bus = NULL;
    }

    if (tray->items) {
        for (guint i = 0; i < tray->items->len; i++) {
            TrayItem *it = g_ptr_array_index(tray->items, i);
            kajo_alive_token_invalidate(it->alive);
            g_clear_pointer(&it->alive, kajo_alive_token_unref);
            if (it->cancellable) {
                g_cancellable_cancel(it->cancellable);
                g_clear_object(&it->cancellable);
            }
            if (it->button) {
                g_signal_handlers_disconnect_by_data(it->button, it);
            }
            if (it->signal_id > 0 && it->proxy) {
                g_signal_handler_disconnect(it->proxy, it->signal_id);
                it->signal_id = 0;
            }
            if (it->name_watcher_id > 0) {
                g_bus_unwatch_name(it->name_watcher_id);
                it->name_watcher_id = 0;
                it->signal_pair = NULL;
            } else {
                g_free(it->signal_pair);
                it->signal_pair = NULL;
            }
            if (it->proxy) g_object_unref(it->proxy);
            g_free(it->service);
            g_free(it->object_path);
            g_free(it->icon_name);
            g_free(it->title);
            g_free(it->menu_path);
            g_free(it);
        }
        g_ptr_array_free(tray->items, TRUE);
    }

    g_free(tray);
}

static GtkWidget *
tray_widget_get_widget(ShellWidget *widget)
{
    TrayWidget *tray = (TrayWidget *)widget;
    return tray->box;
}

static void
tray_widget_enable(ShellWidget *widget)
{
    (void)widget;
}

static void
tray_widget_disable(ShellWidget *widget)
{
    (void)widget;
}

static void
tray_widget_on_config_changed(ShellWidget *widget)
{
    TrayWidget *tray = (TrayWidget *)widget;
    if (!tray || !tray->items)
        return;
    gint icon_sz = MIN(18, shell_widget_get_icon_size(widget));
    for (guint i = 0; i < tray->items->len; i++) {
        TrayItem *it = g_ptr_array_index(tray->items, i);
        if (it && it->icon_img)
            gtk_image_set_pixel_size(GTK_IMAGE(it->icon_img), icon_sz);
    }
}

const ShellWidgetClass tray_widget_class = {
    .id = "tray",
    .name = "System Tray (StatusNotifier)",
    .create = tray_widget_create,
    .destroy = tray_widget_destroy,
    .get_widget = tray_widget_get_widget,
    .enable = tray_widget_enable,
    .disable = tray_widget_disable,
    .on_config_changed = tray_widget_on_config_changed,
};
