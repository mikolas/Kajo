#include "../src/widgets/registry.h"
#include "../src/shell.h"
#include "../src/panel.h"
#include "../src/autohide.h"
#include "../src/config.h"
#include "../src/theme.h"
#include "../src/osd/osd.h"
#include "../src/ipc/socket.h"
#include "../src/notifications/daemon.h"
#include "../src/launcher/launcher_surface.h"
#include "../src/lock/idle_manager.h"
#include "../src/posture/posture_manager.h"
#include "../src/osk/osk.h"
#include "../src/common/clock_util.h"
#include <glib.h>
#include <pulse/pulseaudio.h>

extern gboolean privacy_pa_source_is_active_mic(uint32_t monitor_of_sink, pa_source_state_t state);
extern int privacy_widget_get_inotify_fd(const ShellWidget *widget);
extern guint clock_widget_get_timer_id(const ShellWidget *widget);
extern guint cpu_mem_widget_get_timer_id(const ShellWidget *widget);
extern guint custom_script_widget_get_timer_id(const ShellWidget *widget);
extern const gchar *custom_script_widget_get_label_text(const ShellWidget *widget);
extern guint battery_widget_get_timer_id(const ShellWidget *widget);
extern void notifications_widget_test_rebuild_cards(ShellWidget *widget);

typedef struct {
    const char *path;
    const char *name;
    gboolean paired;
    gboolean connected;
} BluetoothDeviceSnapshot;

extern gboolean bluetooth_property_change_is_relevant(const gchar *interface_name,
                                                      GVariant *changed_properties,
                                                      const gchar *const *invalidated_properties);
extern void bluetooth_widget_test_reconcile(ShellWidget *widget,
                                            gboolean is_powered,
                                            gboolean is_discovering,
                                            const BluetoothDeviceSnapshot *devices,
                                            gsize count);
extern guint bluetooth_widget_test_get_row_alloc_count(const ShellWidget *widget);
extern GtkWidget *bluetooth_widget_test_get_device_button(const ShellWidget *widget, const char *dev_path);
extern GtkWidget *bluetooth_widget_test_get_device_row_box(const ShellWidget *widget, const char *dev_path);
extern void bluetooth_widget_test_get_list_counts(const ShellWidget *widget,
                                                  guint *paired_rows,
                                                  guint *discovered_rows,
                                                  guint *connected_count);
extern gboolean bluetooth_widget_test_lists_visible(const ShellWidget *widget);
extern void bluetooth_widget_test_schedule_refresh(ShellWidget *widget);
extern guint bluetooth_widget_test_get_refresh_timer_id(const ShellWidget *widget);
extern guint bluetooth_widget_test_get_device_row_count(const ShellWidget *widget);

void
shell_osk_toggle(ShellOSK *self G_GNUC_UNUSED)
{
}

/* Stubs for shell_app_* entry points referenced by widget callbacks */
const KajoShellCfg *
shell_app_get_config(ShellApp *self)
{
    return self ? self->config : NULL;
}

gboolean
shell_app_is_panel_active(const ShellApp *self)
{
    if (!self)
        return TRUE;
    return self->panel_visible && !self->session_locked && !self->screensaver_active && !self->dpms_off;
}

gboolean
shell_app_is_session_active(const ShellApp *self)
{
    if (!self)
        return TRUE;
    return !self->session_locked && !self->screensaver_active && !self->dpms_off;
}

ShellCompositor *
shell_app_get_compositor(ShellApp *self G_GNUC_UNUSED)
{
    return NULL;
}

ShellOSD *
shell_app_get_osd(ShellApp *self G_GNUC_UNUSED)
{
    return NULL;
}

void
shell_osd_show_volume(ShellOSD *osd G_GNUC_UNUSED, gint percent G_GNUC_UNUSED, gboolean muted G_GNUC_UNUSED)
{
}

gboolean
shell_ipc_send_command(const gchar *command G_GNUC_UNUSED)
{
    return FALSE;
}

ShellPanel *
shell_app_get_panel(ShellApp *self G_GNUC_UNUSED)
{
    return NULL;
}

ShellAutohide *
shell_panel_get_autohide(ShellPanel *panel G_GNUC_UNUSED)
{
    return NULL;
}

void
shell_autohide_lock(ShellAutohide *self G_GNUC_UNUSED)
{
}

void
shell_autohide_unlock(ShellAutohide *self G_GNUC_UNUSED)
{
}

static GPtrArray *g_test_notification_history = NULL;

ShellNotificationDaemon *
shell_app_get_notification_daemon(ShellApp *self)
{
    return self ? self->notifications : NULL;
}

void
shell_app_lock_session(ShellApp *self G_GNUC_UNUSED)
{
}

void
shell_launcher_surface_toggle(ShellLauncherSurface *self G_GNUC_UNUSED)
{
}

void
shell_notification_daemon_clear_history(ShellNotificationDaemon *daemon G_GNUC_UNUSED)
{
}

void
shell_notification_daemon_remove_item(ShellNotificationDaemon *daemon G_GNUC_UNUSED, guint32 id G_GNUC_UNUSED)
{
}

void
shell_notification_daemon_set_dnd(ShellNotificationDaemon *daemon G_GNUC_UNUSED, gboolean dnd G_GNUC_UNUSED)
{
}

gboolean
shell_notification_daemon_get_dnd(ShellNotificationDaemon *daemon G_GNUC_UNUSED)
{
    return FALSE;
}

void
shell_notification_daemon_on_history_changed(ShellNotificationDaemon    *daemon G_GNUC_UNUSED,
                                             NotificationHistoryCallback cb G_GNUC_UNUSED,
                                             gpointer                    user_data G_GNUC_UNUSED)
{
}

void
shell_notification_daemon_remove_callbacks(ShellNotificationDaemon *daemon G_GNUC_UNUSED,
                                           gpointer                 user_data G_GNUC_UNUSED)
{
}

const GPtrArray *
shell_notification_daemon_get_history(ShellNotificationDaemon *daemon)
{
    return daemon ? g_test_notification_history : NULL;
}

void
shell_notification_daemon_emit_action_invoked(ShellNotificationDaemon *daemon G_GNUC_UNUSED,
                                              guint32                  id G_GNUC_UNUSED,
                                              const gchar             *action_key G_GNUC_UNUSED)
{
}

void
shell_notification_daemon_emit_notification_closed(ShellNotificationDaemon *daemon G_GNUC_UNUSED,
                                                   guint32                  id G_GNUC_UNUSED,
                                                   guint32                  reason G_GNUC_UNUSED)
{
}

void
shell_idle_manager_set_inhibited(ShellIdleManager *self G_GNUC_UNUSED, gboolean inhibited G_GNUC_UNUSED)
{
}

gboolean
shell_idle_manager_get_inhibited(ShellIdleManager *self G_GNUC_UNUSED)
{
    return FALSE;
}

void
shell_idle_manager_add_listener(ShellIdleManager           *self G_GNUC_UNUSED,
                                ShellIdleInhibitChangedFunc callback G_GNUC_UNUSED,
                                gpointer                    user_data G_GNUC_UNUSED)
{
}

void
shell_idle_manager_remove_listener(ShellIdleManager           *self G_GNUC_UNUSED,
                                   ShellIdleInhibitChangedFunc callback G_GNUC_UNUSED,
                                   gpointer                    user_data G_GNUC_UNUSED)
{
}

void
shell_brightness_change(ShellApp *self G_GNUC_UNUSED, gint delta_percent G_GNUC_UNUSED)
{
}

void
shell_posture_manager_reload_config(ShellPostureManager *self G_GNUC_UNUSED)
{
}

static void
test_widget_registry_integrity(void)
{
    ShellWidgetRegistry *reg = shell_widget_registry_new();
    g_assert_nonnull(reg);
    g_assert_nonnull(reg->classes);
    g_assert_cmpuint(reg->classes->len, >=, 20);

    /* Rule #7: Every registered ShellWidgetClass MUST define non-NULL .id, .name, and vtable methods */
    for (guint i = 0; i < reg->classes->len; i++) {
        const ShellWidgetClass *cls = g_ptr_array_index(reg->classes, i);
        g_assert_nonnull(cls);
        g_assert_nonnull(cls->id);
        g_assert_cmpstr(cls->id, !=, "");
        g_assert_nonnull(cls->name);
        g_assert_cmpstr(cls->name, !=, "");
        g_assert_nonnull(cls->create);
        g_assert_nonnull(cls->destroy);
        g_assert_nonnull(cls->get_widget);
        g_assert_nonnull(cls->enable);
        g_assert_nonnull(cls->disable);

        /* Verify lookup by id returns the exact class */
        const ShellWidgetClass *found = shell_widget_registry_find(reg, cls->id);
        g_assert_true(found == cls);
    }

    /* Verify key built-in widgets are registered */
    g_assert_nonnull(shell_widget_registry_find(reg, "launcher"));
    g_assert_nonnull(shell_widget_registry_find(reg, "control-center"));
    g_assert_nonnull(shell_widget_registry_find(reg, "idle-inhibitor"));
    g_assert_nonnull(shell_widget_registry_find(reg, "power"));
    g_assert_nonnull(shell_widget_registry_find(reg, "clock"));
    g_assert_nonnull(shell_widget_registry_find(reg, "network"));
    g_assert_nonnull(shell_widget_registry_find(reg, "bluetooth"));
    g_assert_nonnull(shell_widget_registry_find(reg, "volume"));
    g_assert_nonnull(shell_widget_registry_find(reg, "backlight"));
    g_assert_null(shell_widget_registry_find(reg, "nonexistent-widget-id"));

    shell_widget_registry_destroy(reg);
}

static void
on_css_parse_error(GtkCssProvider *provider G_GNUC_UNUSED,
                   GtkCssSection  *section,
                   const GError   *error,
                   gpointer        user_data)
{
    guint *err_count = user_data;
    (*err_count)++;
    g_printerr("CSS parse error at line %u: %s\n",
               section ? (guint)gtk_css_section_get_start_location(section)->lines + 1 : 0,
               error ? error->message : "unknown");
}

static gboolean
widget_tree_has_css_class(GtkWidget *root, const char *css_class)
{
    if (!root)
        return FALSE;
    if (gtk_widget_has_css_class(root, css_class))
        return TRUE;
    for (GtkWidget *c = gtk_widget_get_first_child(root);
         c != NULL;
         c = gtk_widget_get_next_sibling(c)) {
        if (widget_tree_has_css_class(c, css_class))
            return TRUE;
    }
    return FALSE;
}

static void
test_style_css_and_widget_ui_contract(void)
{
    if (!gtk_init_check()) {
        g_test_skip("No display available for GTK4 widget/CSS contract check");
        return;
    }

    /* 1. Master data/defaults/style.css MUST parse with zero GTK4 CSS errors */
    g_autofree gchar *css_path = g_build_filename(G_STRINGIFY(KAJO_SOURCE_DIR),
                                                  "data", "defaults", "style.css", NULL);
    if (!g_file_test(css_path, G_FILE_TEST_EXISTS)) {
        g_free(css_path);
        css_path = g_strdup("../data/defaults/style.css");
    }
    if (g_file_test(css_path, G_FILE_TEST_EXISTS)) {
        GtkCssProvider *provider = gtk_css_provider_new();
        guint parse_errors = 0;
        g_signal_connect(provider, "parsing-error", G_CALLBACK(on_css_parse_error), &parse_errors);
        gtk_css_provider_load_from_path(provider, css_path);
        g_assert_cmpuint(parse_errors, ==, 0);
        g_object_unref(provider);
    }

    /* 2. shell_widget_apply_mode_visibility() MUST never hide the sole child */
    GtkWidget *only_label = g_object_ref_sink(gtk_label_new("23:35"));
    shell_widget_apply_mode_visibility(WIDGET_MODE_ICON, NULL, only_label);
    g_assert_true(gtk_widget_get_visible(only_label));
    g_object_unref(only_label);

    GtkWidget *only_icon = g_object_ref_sink(gtk_image_new());
    shell_widget_apply_mode_visibility(WIDGET_MODE_LABEL, only_icon, NULL);
    g_assert_true(gtk_widget_get_visible(only_icon));
    g_object_unref(only_icon);

    /* 3. Verify 3-zone popover architecture & GTK_ALIGN_CENTER bar boxes on pure-GTK widgets */
    static const char *const checked_ids[] = {
        "clock", "window", "keyboard-layout", "idle-inhibitor", "dnd", "notifications"
    };
    ShellWidgetRegistry *reg = shell_widget_registry_new();
    for (guint i = 0; i < G_N_ELEMENTS(checked_ids); i++) {
        const ShellWidgetClass *cls = shell_widget_registry_find(reg, checked_ids[i]);
        g_assert_nonnull(cls);

        ShellWidget *w = cls->create(NULL);
        g_assert_nonnull(w);
        w->klass = cls;

        GtkWidget *btn = cls->get_widget(w);
        g_assert_nonnull(btn);
        g_object_ref_sink(btn);
        g_assert_true(gtk_widget_has_css_class(btn, "shell-widget"));
        g_assert_true(GTK_IS_MENU_BUTTON(btn));

        GtkPopover *pop = gtk_menu_button_get_popover(GTK_MENU_BUTTON(btn));
        g_assert_nonnull(pop);
        g_assert_true(gtk_widget_has_css_class(GTK_WIDGET(pop), "shell-popover"));
        g_assert_true(widget_tree_has_css_class(GTK_WIDGET(pop), "shell-popover-header"));
        g_assert_true(widget_tree_has_css_class(GTK_WIDGET(pop), "shell-popover-body"));
        g_assert_true(widget_tree_has_css_class(GTK_WIDGET(pop), "shell-popover-footer"));
        g_assert_true(widget_tree_has_css_class(GTK_WIDGET(pop), "popover-compact") ||
                      widget_tree_has_css_class(GTK_WIDGET(pop), "popover-medium") ||
                      widget_tree_has_css_class(GTK_WIDGET(pop), "popover-expanded"));

        for (int m = WIDGET_MODE_ICON; m <= WIDGET_MODE_FULL; m++) {
            w->mode = (ShellWidgetMode)m;
            cls->enable(w);
            cls->disable(w);
        }

        cls->destroy(w);
        g_object_unref(btn);
    }
    shell_widget_registry_destroy(reg);
}

static void
test_theme_token_generation_contract(void)
{
    KajoThemeCfg cfg = {
        .accent_color           = "#0078d4",
        .ui_font_family         = "Fira Code",
        .glass_tint             = "#121212",
        .panel_opacity          = 0.58,
        .glass_opacity          = 0.62,
        .glass_control_contrast = 1.0,
        .widget_chip_opacity    = 0.12,
        .accent_glass_tint      = 0.20,
        .surface_base           = "#141414",
        .surface_contrast       = 1.0,
        .border_opacity         = 1.0,
        .secondary_fg_contrast  = 1.0,
    };

    /* 1. Exact default surface, border & foreground tokens at contrast = 1.0 */
    g_autofree gchar *css = shell_theme_build_token_css(&cfg, "#0078d4", "#1084d8");
    g_assert_nonnull(css);
    g_assert_nonnull(strstr(css, "@define-color metro-panel-chip rgba(255, 255, 255, 0.120);"));
    g_assert_nonnull(strstr(css, "@define-color metro-surface-0 #101010;"));
    g_assert_nonnull(strstr(css, "@define-color metro-surface-1 #121212;"));
    g_assert_nonnull(strstr(css, "@define-color metro-surface-bg #141414;"));
    g_assert_nonnull(strstr(css, "@define-color metro-surface-2 #161616;"));
    g_assert_nonnull(strstr(css, "@define-color metro-surface-3 #181818;"));
    g_assert_nonnull(strstr(css, "@define-color metro-surface-4 #1a1a1a;"));
    g_assert_nonnull(strstr(css, "@define-color metro-surface-hover #222222;"));
    g_assert_nonnull(strstr(css, "@define-color metro-border-subtle #242424;"));
    g_assert_nonnull(strstr(css, "@define-color metro-border #2b2b2b;"));
    g_assert_nonnull(strstr(css, "@define-color metro-border-strong #333333;"));
    g_assert_nonnull(strstr(css, "@define-color metro-fg-secondary #a0a0a0;"));
    g_assert_nonnull(strstr(css, "@define-color metro-fg-muted #999999;"));
    g_assert_nonnull(strstr(css, "@define-color metro-fg-dim #888888;"));
    /* Must never emit the high-specificity #panel-container rule that clobbers :hover/:checked */
    g_assert_null(strstr(css, "#panel-container"));

    /* 2. Border hex responds to border_opacity and surface_contrast */
    gchar bdr_full[8] = {0}, bdr_zero[8] = {0}, bdr_hi[8] = {0};
    shell_theme_compute_border_hex(&cfg, bdr_full);
    g_assert_cmpstr(bdr_full, ==, "#2b2b2b");

    cfg.border_opacity = 0.0;
    shell_theme_compute_border_hex(&cfg, bdr_zero);
    g_assert_cmpstr(bdr_zero, ==, "#141414");

    cfg.border_opacity = 1.0;
    cfg.surface_contrast = 2.0;
    shell_theme_compute_border_hex(&cfg, bdr_hi);
    g_assert_cmpstr(bdr_hi, !=, "#2b2b2b");

    /* 3. Glass tint hex blends accent_glass_tint */
    gchar tint_blended[8] = {0}, tint_pure[8] = {0};
    shell_theme_compute_glass_tint_hex(&cfg, "#0078d4", tint_blended);
    g_assert_cmpstr(tint_blended, !=, "#121212");

    cfg.accent_glass_tint = 0.0;
    shell_theme_compute_glass_tint_hex(&cfg, "#0078d4", tint_pure);
    g_assert_cmpstr(tint_pure, ==, "#121212");

    /* 4. Generated token CSS parses with zero GTK4 CSS errors */
    if (gtk_init_check()) {
        GtkCssProvider *provider = gtk_css_provider_new();
        guint parse_errors = 0;
        g_signal_connect(provider, "parsing-error", G_CALLBACK(on_css_parse_error), &parse_errors);
        gtk_css_provider_load_from_string(provider, css);
        g_assert_cmpuint(parse_errors, ==, 0);
        g_object_unref(provider);
    }
}

typedef struct {
    ShellWidget base;
    GPtrArray  *events;
    const char *tag;
    gboolean   *gtk_alive;
} MockTeardownWidget;

static void
mock_widget_disable(ShellWidget *w)
{
    MockTeardownWidget *mw = (MockTeardownWidget *)w;
    g_assert_true(*mw->gtk_alive);
    g_ptr_array_add(mw->events, g_strdup_printf("disable:%s", mw->tag));
}

static void
mock_widget_destroy(ShellWidget *w)
{
    MockTeardownWidget *mw = (MockTeardownWidget *)w;
    g_assert_true(*mw->gtk_alive);
    g_ptr_array_add(mw->events, g_strdup_printf("destroy:%s", mw->tag));
    g_free(mw);
}

typedef struct {
    GPtrArray  *events;
    const char *tag;
    gboolean   *gtk_alive;
} MockHeldGtkRef;

static void
mock_held_gtk_unref(gpointer data)
{
    MockHeldGtkRef *ref = data;
    *ref->gtk_alive = FALSE;
    g_ptr_array_add(ref->events, g_strdup_printf("gtk-unref:%s", ref->tag));
    g_free(ref);
}

static void
test_teardown_order_contract(void)
{
    static const ShellWidgetClass mock_cls = {
        .id      = "mock-teardown",
        .name    = "Mock Teardown",
        .disable = mock_widget_disable,
        .destroy = mock_widget_destroy,
    };

    GPtrArray *events = g_ptr_array_new_with_free_func(g_free);
    gboolean gtk_alive_a = TRUE;
    gboolean gtk_alive_b = TRUE;

    MockTeardownWidget *wa = g_new0(MockTeardownWidget, 1);
    wa->base.klass = &mock_cls;
    wa->events     = events;
    wa->tag        = "a";
    wa->gtk_alive  = &gtk_alive_a;

    MockTeardownWidget *wb = g_new0(MockTeardownWidget, 1);
    wb->base.klass = &mock_cls;
    wb->events     = events;
    wb->tag        = "b";
    wb->gtk_alive  = &gtk_alive_b;

    GPtrArray *old_widgets = g_ptr_array_new();
    g_ptr_array_add(old_widgets, wa);
    g_ptr_array_add(old_widgets, wb);

    GPtrArray *held_gtk = g_ptr_array_new_with_free_func(mock_held_gtk_unref);
    MockHeldGtkRef *ra = g_new0(MockHeldGtkRef, 1);
    ra->events = events; ra->tag = "a"; ra->gtk_alive = &gtk_alive_a;
    MockHeldGtkRef *rb = g_new0(MockHeldGtkRef, 1);
    rb->events = events; rb->tag = "b"; rb->gtk_alive = &gtk_alive_b;
    g_ptr_array_add(held_gtk, ra);
    g_ptr_array_add(held_gtk, rb);

    shell_widgets_teardown(old_widgets, held_gtk);
    g_ptr_array_free(old_widgets, TRUE);

    g_assert_false(gtk_alive_a);
    g_assert_false(gtk_alive_b);
    g_assert_cmpuint(events->len, ==, 6);
    g_assert_cmpstr(g_ptr_array_index(events, 0), ==, "disable:a");
    g_assert_cmpstr(g_ptr_array_index(events, 1), ==, "destroy:a");
    g_assert_cmpstr(g_ptr_array_index(events, 2), ==, "disable:b");
    g_assert_cmpstr(g_ptr_array_index(events, 3), ==, "destroy:b");
    g_assert_cmpstr(g_ptr_array_index(events, 4), ==, "gtk-unref:a");
    g_assert_cmpstr(g_ptr_array_index(events, 5), ==, "gtk-unref:b");

    g_ptr_array_unref(events);
}

static GtkEventController *
find_controller_by_type(GtkWidget *widget, GType ctrl_type)
{
    if (!widget)
        return NULL;

    GListModel *controllers = gtk_widget_observe_controllers(widget);
    if (!controllers)
        return NULL;

    GtkEventController *found = NULL;
    guint n = g_list_model_get_n_items(controllers);
    for (guint i = 0; i < n; i++) {
        GtkEventController *ctrl = g_list_model_get_item(controllers, i);
        if (ctrl) {
            if (!found && G_TYPE_CHECK_INSTANCE_TYPE(ctrl, ctrl_type)) {
                found = ctrl; /* transfer ref */
            } else {
                g_object_unref(ctrl);
            }
        }
    }
    g_object_unref(controllers);
    return found;
}

static void
collect_widgets_by_css_class(GtkWidget *root, const char *css_class, GPtrArray *out)
{
    if (!root || !css_class || !out)
        return;

    if (gtk_widget_has_css_class(root, css_class))
        g_ptr_array_add(out, g_object_ref(root));

    for (GtkWidget *child = gtk_widget_get_first_child(root);
         child != NULL;
         child = gtk_widget_get_next_sibling(child)) {
        collect_widgets_by_css_class(child, css_class, out);
    }
}

static GtkWidget *
find_first_widget_by_css_class(GtkWidget *root, const char *css_class)
{
    if (!root || !css_class)
        return NULL;

    if (gtk_widget_has_css_class(root, css_class))
        return root;

    for (GtkWidget *child = gtk_widget_get_first_child(root);
         child != NULL;
         child = gtk_widget_get_next_sibling(child)) {
        GtkWidget *found = find_first_widget_by_css_class(child, css_class);
        if (found)
            return found;
    }
    return NULL;
}

static void
test_reload_widget_removal_teardown(void)
{
    if (!gtk_init_check() || !gdk_display_get_default()) {
        g_test_skip("No display available for GTK4 reload widget teardown test");
        return;
    }

    /*
     * Regression test for shell_app_apply_shell_config():
     * Attach every built-in panel widget to a GtkBox (sinking their floating
     * refs just like shell_panel_add_widget), populate notification cards
     * (including an empty-body item), hold temporary refs while detaching,
     * reattach a kept widget ("clock"), and tear down all removed widgets via
     * shell_widgets_teardown(). While held_gtk_widgets keeps the removed GTK4
     * subtrees alive, verify that scroll controllers on volume, backlight, and
     * workspaces, plus notification card gestures and dismiss buttons, retain
     * zero handlers bound to freed widget structs and do not UAF on emission.
     */
    ShellWidgetRegistry *reg = shell_widget_registry_new();
    GtkWidget *panel_box = g_object_ref_sink(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0));

    /* Provide a mock notification history so notifications builds live cards */
    ShellNotificationItem item_with_body = {
        .id = 1,
        .urgency = 1,
        .app_name = (gchar *)"TestApp",
        .desktop_entry = (gchar *)"test.desktop",
        .summary = (gchar *)"Alert with body",
        .body = (gchar *)"Notification details",
        .app_icon = (gchar *)"preferences-system-notifications-symbolic",
        .timestamp = (gchar *)"12:00",
    };
    ShellNotificationItem item_empty_body = {
        .id = 2,
        .urgency = 2,
        .app_name = (gchar *)"EmptyBodyApp",
        .desktop_entry = (gchar *)"empty.desktop",
        .summary = (gchar *)"Empty body alert",
        .body = (gchar *)"",
        .app_icon = (gchar *)"preferences-system-notifications-symbolic",
        .timestamp = (gchar *)"12:01",
    };
    GPtrArray *history = g_ptr_array_new();
    g_ptr_array_add(history, &item_with_body);
    g_ptr_array_add(history, &item_empty_body);
    g_test_notification_history = history;

    ShellApp notif_app = {0};
    notif_app.panel_visible = TRUE;
    notif_app.notifications = (ShellNotificationDaemon *)(gpointer)0x1;

    GPtrArray *active = g_ptr_array_new();
    ShellWidget *kept = NULL;
    GtkWidget *kept_gtk = NULL;
    gpointer vol_ptr = NULL;
    GtkWidget *vol_gtk = NULL;
    gpointer bl_ptr = NULL;
    GtkWidget *bl_gtk = NULL;
    gpointer ws_ptr = NULL;
    GtkWidget *ws_gtk = NULL;
    gpointer nw_ptr = NULL;
    GtkWidget *nw_gtk = NULL;
    guint removed_checked = 0;

    for (guint i = 0; i < reg->classes->len; i++) {
        const ShellWidgetClass *cls = g_ptr_array_index(reg->classes, i);
        g_assert_nonnull(cls);
        ShellWidget *w = cls->create(NULL);
        g_assert_nonnull(w);
        w->klass = cls;
        w->mode  = WIDGET_MODE_FULL;
        if (g_strcmp0(cls->id, "notifications") == 0) {
            w->app = &notif_app;
        }
        cls->enable(w);
        GtkWidget *gw = cls->get_widget(w);
        g_assert_nonnull(gw);
        gtk_box_append(GTK_BOX(panel_box), gw);
        g_ptr_array_add(active, w);

        if (g_strcmp0(cls->id, "clock") == 0) {
            kept = w;
            kept_gtk = gw;
        } else {
            removed_checked++;
            if (g_strcmp0(cls->id, "volume") == 0) {
                vol_ptr = w;
                vol_gtk = gw;
            } else if (g_strcmp0(cls->id, "backlight") == 0) {
                bl_ptr = w;
                bl_gtk = gw;
            } else if (g_strcmp0(cls->id, "workspaces") == 0) {
                ws_ptr = w;
                ws_gtk = gw;
            } else if (g_strcmp0(cls->id, "notifications") == 0) {
                nw_ptr = w;
                nw_gtk = gw;
            }
        }
    }
    g_assert_nonnull(kept);
    g_assert_nonnull(kept_gtk);
    g_assert_nonnull(vol_ptr);
    g_assert_nonnull(bl_ptr);
    g_assert_nonnull(ws_ptr);
    g_assert_nonnull(nw_ptr);
    g_assert_cmpuint(removed_checked, >=, 20);

    /* Populate notification cards directly (works identically on headless Xvfb and Wayland) */
    GtkPopover *nw_popover = gtk_menu_button_get_popover(GTK_MENU_BUTTON(nw_gtk));
    g_assert_nonnull(nw_popover);
    notifications_widget_test_rebuild_cards((ShellWidget *)nw_ptr);

    GPtrArray *notif_cards = g_ptr_array_new_with_free_func(g_object_unref);
    collect_widgets_by_css_class(GTK_WIDGET(nw_popover), "shell-notification-card", notif_cards);
    g_assert_cmpuint(notif_cards->len, ==, 2);

    /* Verify empty-body card did not attach a row-subtitle label while non-empty card did */
    GtkWidget *card0 = g_ptr_array_index(notif_cards, 0);
    GtkWidget *card1 = g_ptr_array_index(notif_cards, 1);
    g_assert_nonnull(find_first_widget_by_css_class(card0, "row-subtitle"));
    g_assert_null(find_first_widget_by_css_class(card1, "row-subtitle"));

    GtkWidget *nw_list_vbox = gtk_widget_get_parent(card0);
    g_assert_nonnull(nw_list_vbox);
    g_object_ref(nw_list_vbox);

    /* Capture refs to scroll controllers, card gestures, and dismiss buttons before teardown */
    GtkEventController *vol_scroll = find_controller_by_type(vol_gtk, GTK_TYPE_EVENT_CONTROLLER_SCROLL);
    GtkEventController *bl_scroll  = find_controller_by_type(bl_gtk,  GTK_TYPE_EVENT_CONTROLLER_SCROLL);
    GtkEventController *ws_scroll  = find_controller_by_type(ws_gtk,  GTK_TYPE_EVENT_CONTROLLER_SCROLL);
    g_assert_nonnull(vol_scroll);
    g_assert_nonnull(bl_scroll);
    g_assert_nonnull(ws_scroll);
    g_assert_cmpuint(g_signal_handler_find(vol_scroll, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, vol_ptr), !=, 0);
    g_assert_cmpuint(g_signal_handler_find(bl_scroll,  G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, bl_ptr),  !=, 0);
    g_assert_cmpuint(g_signal_handler_find(ws_scroll,  G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, ws_ptr),  !=, 0);

    GPtrArray *card_gestures = g_ptr_array_new_with_free_func(g_object_unref);
    GPtrArray *card_dismiss_btns = g_ptr_array_new_with_free_func(g_object_unref);
    for (guint i = 0; i < notif_cards->len; i++) {
        GtkWidget *card = g_ptr_array_index(notif_cards, i);
        GtkEventController *gesture = find_controller_by_type(card, GTK_TYPE_GESTURE_CLICK);
        g_assert_nonnull(gesture);
        g_assert_cmpuint(g_signal_handler_find(gesture, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, nw_ptr), !=, 0);
        g_ptr_array_add(card_gestures, gesture);

        GtkWidget *dismiss_btn = find_first_widget_by_css_class(card, "popover-dismiss-btn");
        g_assert_nonnull(dismiss_btn);
        g_assert_cmpuint(g_signal_handler_find(dismiss_btn, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, nw_ptr), !=, 0);
        g_ptr_array_add(card_dismiss_btns, g_object_ref(dismiss_btn));
    }

    /* Detach all widgets from panel_box while holding temporary refs */
    GPtrArray *held_gtk_widgets = g_ptr_array_new_with_free_func(g_object_unref);
    for (guint i = 0; i < active->len; i++) {
        ShellWidget *w = g_ptr_array_index(active, i);
        GtkWidget *gw = w->klass->get_widget(w);
        if (gw) {
            g_ptr_array_add(held_gtk_widgets, g_object_ref(gw));
            GtkWidget *parent = gtk_widget_get_parent(gw);
            if (parent && GTK_IS_BOX(parent)) {
                gtk_box_remove(GTK_BOX(parent), gw);
            }
        }
    }

    /* Reconcile: keep clock, leave all other built-in widgets in old_widgets */
    GPtrArray *old_widgets = active;
    GPtrArray *new_active = g_ptr_array_new();
    g_assert_true(g_ptr_array_remove(old_widgets, kept));
    gtk_box_append(GTK_BOX(panel_box), kept_gtk);
    g_ptr_array_add(new_active, kept);

    /*
     * Run disable() + destroy() on all removed widgets while held_gtk_widgets
     * still keeps every removed GTK4 subtree alive.
     */
    shell_widgets_teardown(old_widgets, NULL);
    g_ptr_array_free(old_widgets, TRUE);

    /*
     * During the held_gtk_widgets window (widget structs already freed):
     * 1. Scroll controllers must be disconnected and detached from host widgets.
     */
    g_assert_cmpuint(g_signal_handler_find(vol_scroll, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, vol_ptr), ==, 0);
    g_assert_cmpuint(g_signal_handler_find(bl_scroll,  G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, bl_ptr),  ==, 0);
    g_assert_cmpuint(g_signal_handler_find(ws_scroll,  G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, ws_ptr),  ==, 0);
    g_assert_null(gtk_event_controller_get_widget(vol_scroll));
    g_assert_null(gtk_event_controller_get_widget(bl_scroll));
    g_assert_null(gtk_event_controller_get_widget(ws_scroll));

    gboolean handled = FALSE;
    g_signal_emit_by_name(vol_scroll, "scroll", 0.0, 1.0, &handled);
    g_signal_emit_by_name(bl_scroll,  "scroll", 0.0, 1.0, &handled);
    g_signal_emit_by_name(ws_scroll,  "scroll", 0.0, 1.0, &handled);

    /*
     * 2. Notification list_vbox must be cleared and held card gestures / dismiss
     *    buttons must have zero handlers bound to the freed NotificationsWidget.
     */
    g_assert_null(gtk_widget_get_first_child(nw_list_vbox));
    for (guint i = 0; i < notif_cards->len; i++) {
        GtkWidget *card = g_ptr_array_index(notif_cards, i);
        GtkEventController *gesture = g_ptr_array_index(card_gestures, i);
        GtkWidget *dismiss_btn = g_ptr_array_index(card_dismiss_btns, i);

        g_assert_cmpuint(g_signal_handler_find(card,        G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, nw_ptr), ==, 0);
        g_assert_cmpuint(g_signal_handler_find(gesture,     G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, nw_ptr), ==, 0);
        g_assert_cmpuint(g_signal_handler_find(dismiss_btn, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, nw_ptr), ==, 0);

        g_signal_emit_by_name(gesture, "pressed", 1, 1.0, 1.0);
        g_signal_emit_by_name(dismiss_btn, "clicked");
    }

    /* Now release held GTK4 subtrees and test refs */
    shell_widgets_teardown(NULL, held_gtk_widgets);
    g_ptr_array_unref(card_dismiss_btns);
    g_ptr_array_unref(card_gestures);
    g_ptr_array_unref(notif_cards);
    g_object_unref(nw_list_vbox);
    g_object_unref(vol_scroll);
    g_object_unref(bl_scroll);
    g_object_unref(ws_scroll);

    g_test_notification_history = NULL;
    g_ptr_array_free(history, TRUE);

    /* Kept widget must still be alive and parented in panel_box */
    g_assert_true(GTK_IS_WIDGET(kept_gtk));
    g_assert_true(gtk_widget_get_parent(kept_gtk) == panel_box);

    /* Shutdown teardown: disable + destroy remaining active widgets before panel_box unref */
    shell_widgets_teardown(new_active, NULL);
    g_ptr_array_free(new_active, TRUE);
    g_object_unref(panel_box);

    /* Drain any pending async cancellations on the default main context */
    while (g_main_context_iteration(NULL, FALSE)) {
    }

    shell_widget_registry_destroy(reg);
}

static guint
count_open_fds(void)
{
    GDir *dir = g_dir_open("/proc/self/fd", 0, NULL);
    if (!dir)
        return 0;
    guint count = 0;
    while (g_dir_read_name(dir) != NULL)
        count++;
    g_dir_close(dir);
    return count;
}

static void
test_privacy_source_state_filtering(void)
{
    /* Real physical/virtual mic source running -> active */
    g_assert_true(privacy_pa_source_is_active_mic(PA_INVALID_INDEX, PA_SOURCE_RUNNING));

    /* Non-running mic sources -> inactive */
    g_assert_false(privacy_pa_source_is_active_mic(PA_INVALID_INDEX, PA_SOURCE_IDLE));
    g_assert_false(privacy_pa_source_is_active_mic(PA_INVALID_INDEX, PA_SOURCE_SUSPENDED));
    g_assert_false(privacy_pa_source_is_active_mic(PA_INVALID_INDEX, PA_SOURCE_INIT));
    g_assert_false(privacy_pa_source_is_active_mic(PA_INVALID_INDEX, PA_SOURCE_INVALID_STATE));

    /* Monitor sources (e.g. @DEFAULT_MONITOR@ for FFT visualizer) must be ignored even when running */
    g_assert_false(privacy_pa_source_is_active_mic(0, PA_SOURCE_RUNNING));
    g_assert_false(privacy_pa_source_is_active_mic(42, PA_SOURCE_RUNNING));
    g_assert_false(privacy_pa_source_is_active_mic(0, PA_SOURCE_IDLE));
}

static void
test_privacy_rapid_lifecycle_and_gtask_cancellation(void)
{
    if (!gtk_init_check() || !gdk_display_get_default()) {
        g_test_skip("No display available for GTK4 privacy lifecycle test");
        return;
    }

    ShellWidgetRegistry *reg = shell_widget_registry_new();
    const ShellWidgetClass *cls = shell_widget_registry_find(reg, "privacy");
    g_assert_nonnull(cls);

    /* 1. Rapid enable/disable cycles on the same widget instance */
    ShellWidget *w = cls->create(NULL);
    g_assert_nonnull(w);
    w->klass = cls;
    w->mode = WIDGET_MODE_FULL;
    GtkWidget *btn = cls->get_widget(w);
    g_assert_nonnull(btn);
    g_object_ref_sink(btn);

    for (int i = 0; i < 15; i++) {
        cls->enable(w);
        /* Idempotent second enable must not duplicate monitors or crash */
        cls->enable(w);
        if (i % 3 == 0) {
            while (g_main_context_iteration(NULL, FALSE)) {
            }
        }
        cls->disable(w);
        g_assert_cmpint(privacy_widget_get_inotify_fd(w), ==, -1);
    }

    cls->destroy(w);
    g_object_unref(btn);

    /* 2. Immediate destroy while initial camera GTask is in flight (with and without prior disable) */
    for (int i = 0; i < 10; i++) {
        ShellWidget *w2 = cls->create(NULL);
        g_assert_nonnull(w2);
        w2->klass = cls;
        w2->mode = WIDGET_MODE_FULL;
        GtkWidget *btn2 = cls->get_widget(w2);
        g_assert_nonnull(btn2);
        g_object_ref_sink(btn2);

        cls->enable(w2);
        if (i % 2 == 0)
            cls->disable(w2);
        cls->destroy(w2);
        g_object_unref(btn2);
    }

    /* Let worker threads finish and deliver cancelled callbacks after widget free */
    g_usleep(50000);
    while (g_main_context_iteration(NULL, FALSE)) {
    }

    shell_widget_registry_destroy(reg);
}

static void
test_privacy_inotify_watch_teardown(void)
{
    if (!gtk_init_check() || !gdk_display_get_default()) {
        g_test_skip("No display available for GTK4 privacy inotify teardown test");
        return;
    }

    ShellWidgetRegistry *reg = shell_widget_registry_new();
    const ShellWidgetClass *cls = shell_widget_registry_find(reg, "privacy");
    g_assert_nonnull(cls);

    /* Warm up once so any one-time GLib/GIO thread-pool or PA FDs are already open */
    ShellWidget *warm = cls->create(NULL);
    warm->klass = cls;
    GtkWidget *warm_btn = cls->get_widget(warm);
    g_object_ref_sink(warm_btn);
    cls->enable(warm);
    cls->disable(warm);
    cls->destroy(warm);
    g_object_unref(warm_btn);
    g_usleep(20000);
    while (g_main_context_iteration(NULL, FALSE)) {
    }

    guint baseline_fds = count_open_fds();

    for (int i = 0; i < 10; i++) {
        ShellWidget *w = cls->create(NULL);
        g_assert_nonnull(w);
        w->klass = cls;
        GtkWidget *btn = cls->get_widget(w);
        g_object_ref_sink(btn);

        g_assert_cmpint(privacy_widget_get_inotify_fd(w), ==, -1);

        cls->enable(w);
        int ifd = privacy_widget_get_inotify_fd(w);
        g_assert_cmpint(ifd, >=, 0);

        cls->disable(w);
        g_assert_cmpint(privacy_widget_get_inotify_fd(w), ==, -1);

        cls->destroy(w);
        g_object_unref(btn);
    }

    g_usleep(30000);
    while (g_main_context_iteration(NULL, FALSE)) {
    }

    guint after_fds = count_open_fds();
    g_assert_cmpuint(after_fds, <=, baseline_fds + 1);

    shell_widget_registry_destroy(reg);
}

static GVariant *
make_single_prop_vardict(const char *key, GVariant *value)
{
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&b, "{sv}", key, value);
    return g_variant_ref_sink(g_variant_builder_end(&b));
}

static void
test_bluetooth_property_change_filtering(void)
{
    /* 1. Ignored high-frequency BLE properties on org.bluez.Device1 */
    static const char *const ignored_device_props[] = {
        "RSSI", "TxPower", "ManufacturerData", "ServiceData", "UUIDs", "Modalias"
    };
    for (guint i = 0; i < G_N_ELEMENTS(ignored_device_props); i++) {
        g_autoptr(GVariant) changed = make_single_prop_vardict(
            ignored_device_props[i], g_variant_new_int16(-55));
        g_assert_false(bluetooth_property_change_is_relevant(
            "org.bluez.Device1", changed, NULL));
    }

    /* 2. Relevant properties on org.bluez.Device1 */
    static const char *const relevant_device_props[] = {
        "Alias", "Name", "Paired", "Connected"
    };
    for (guint i = 0; i < G_N_ELEMENTS(relevant_device_props); i++) {
        g_autoptr(GVariant) changed = make_single_prop_vardict(
            relevant_device_props[i], g_variant_new_boolean(TRUE));
        g_assert_true(bluetooth_property_change_is_relevant(
            "org.bluez.Device1", changed, NULL));
    }

    /* Mixed dict with ignored + relevant property -> relevant */
    {
        GVariantBuilder b;
        g_variant_builder_init(&b, G_VARIANT_TYPE_VARDICT);
        g_variant_builder_add(&b, "{sv}", "RSSI", g_variant_new_int16(-62));
        g_variant_builder_add(&b, "{sv}", "Connected", g_variant_new_boolean(TRUE));
        g_autoptr(GVariant) mixed = g_variant_ref_sink(g_variant_builder_end(&b));
        g_assert_true(bluetooth_property_change_is_relevant(
            "org.bluez.Device1", mixed, NULL));
    }

    /* 3. Relevant and ignored properties on org.bluez.Adapter1 */
    {
        g_autoptr(GVariant) powered = make_single_prop_vardict(
            "Powered", g_variant_new_boolean(TRUE));
        g_autoptr(GVariant) discovering = make_single_prop_vardict(
            "Discovering", g_variant_new_boolean(TRUE));
        g_autoptr(GVariant) discoverable = make_single_prop_vardict(
            "Discoverable", g_variant_new_boolean(FALSE));
        g_autoptr(GVariant) alias = make_single_prop_vardict(
            "Alias", g_variant_new_string("hci0"));

        g_assert_true(bluetooth_property_change_is_relevant(
            "org.bluez.Adapter1", powered, NULL));
        g_assert_true(bluetooth_property_change_is_relevant(
            "org.bluez.Adapter1", discovering, NULL));
        g_assert_false(bluetooth_property_change_is_relevant(
            "org.bluez.Adapter1", discoverable, NULL));
        g_assert_false(bluetooth_property_change_is_relevant(
            "org.bluez.Adapter1", alias, NULL));
    }

    /* 4. Invalidated properties */
    {
        const gchar *inv_connected[] = { "RSSI", "Connected", NULL };
        const gchar *inv_rssi[] = { "RSSI", "TxPower", NULL };
        const gchar *inv_powered[] = { "Powered", NULL };

        g_assert_true(bluetooth_property_change_is_relevant(
            "org.bluez.Device1", NULL, inv_connected));
        g_assert_false(bluetooth_property_change_is_relevant(
            "org.bluez.Device1", NULL, inv_rssi));
        g_assert_true(bluetooth_property_change_is_relevant(
            "org.bluez.Adapter1", NULL, inv_powered));
        g_assert_false(bluetooth_property_change_is_relevant(
            "org.bluez.Adapter1", NULL, inv_connected));
    }

    /* 5. Unrelated BlueZ interfaces and NULL interface */
    {
        g_autoptr(GVariant) connected = make_single_prop_vardict(
            "Connected", g_variant_new_boolean(TRUE));
        g_autoptr(GVariant) powered = make_single_prop_vardict(
            "Powered", g_variant_new_boolean(TRUE));
        const gchar *inv_connected[] = { "Connected", NULL };

        g_assert_false(bluetooth_property_change_is_relevant(
            "org.bluez.MediaControl1", connected, inv_connected));
        g_assert_false(bluetooth_property_change_is_relevant(
            "org.bluez.GattCharacteristic1", connected, NULL));
        g_assert_false(bluetooth_property_change_is_relevant(
            "org.bluez.Battery1", powered, NULL));
        g_assert_false(bluetooth_property_change_is_relevant(
            NULL, connected, inv_connected));
    }
}

static void
test_bluetooth_row_reconciliation_and_churn(void)
{
    if (!gtk_init_check() || !gdk_display_get_default()) {
        g_test_skip("No display available for GTK4 bluetooth reconciliation test");
        return;
    }

    ShellWidgetRegistry *reg = shell_widget_registry_new();
    const ShellWidgetClass *cls = shell_widget_registry_find(reg, "bluetooth");
    g_assert_nonnull(cls);

    ShellWidget *w = cls->create(NULL);
    g_assert_nonnull(w);
    w->klass = cls;
    w->mode = WIDGET_MODE_FULL;
    GtkWidget *btn = cls->get_widget(w);
    g_assert_nonnull(btn);
    g_object_ref_sink(btn);

    /* Build 20 devices: 10 paired (device 0 connected), 10 discovered */
    char paths[20][64];
    char names[20][64];
    BluetoothDeviceSnapshot devices[20];
    for (int i = 0; i < 20; i++) {
        g_snprintf(paths[i], sizeof(paths[i]), "/org/bluez/hci0/dev_AA_BB_CC_DD_EE_%02X", i);
        g_snprintf(names[i], sizeof(names[i]), "BT Device %02d", i);
        devices[i].path = paths[i];
        devices[i].name = names[i];
        devices[i].paired = (i < 10);
        devices[i].connected = (i == 0);
    }

    bluetooth_widget_test_reconcile(w, TRUE, FALSE, devices, 20);

    guint paired_rows = 0, discovered_rows = 0, connected_count = 0;
    bluetooth_widget_test_get_list_counts(w, &paired_rows, &discovered_rows, &connected_count);
    g_assert_cmpuint(paired_rows, ==, 10);
    g_assert_cmpuint(discovered_rows, ==, 10);
    g_assert_cmpuint(connected_count, ==, 1);
    g_assert_cmpuint(bluetooth_widget_test_get_row_alloc_count(w), ==, 20);

    /* Capture existing GTK widget pointers for device 1 (paired, disconnected) and device 10 (discovered) */
    GtkWidget *dev1_btn = bluetooth_widget_test_get_device_button(w, paths[1]);
    GtkWidget *dev1_box = bluetooth_widget_test_get_device_row_box(w, paths[1]);
    GtkWidget *dev10_btn = bluetooth_widget_test_get_device_button(w, paths[10]);
    GtkWidget *dev10_box = bluetooth_widget_test_get_device_row_box(w, paths[10]);
    g_assert_nonnull(dev1_btn);
    g_assert_nonnull(dev1_box);
    g_assert_nonnull(dev10_btn);
    g_assert_nonnull(dev10_box);
    g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(dev1_btn)), ==, "Connect");
    g_assert_false(gtk_widget_has_css_class(dev1_box, "connected"));
    g_assert_true(gtk_widget_has_css_class(dev1_box, "shell-row-item"));
    g_assert_true(gtk_widget_has_css_class(dev10_box, "shell-device-row"));
    g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(dev10_btn)), ==, "Pair");

    /* Simulate a burst of 100 BLE RSSI signals + 1 Connected signal over 20 devices */
    guint refresh_invocations = 0;
    guint allocs_before_burst = bluetooth_widget_test_get_row_alloc_count(w);
    for (int i = 0; i < 100; i++) {
        g_autoptr(GVariant) rssi = make_single_prop_vardict("RSSI", g_variant_new_int16((gint16)(-40 - (i % 30))));
        if (bluetooth_property_change_is_relevant("org.bluez.Device1", rssi, NULL)) {
            refresh_invocations++;
            bluetooth_widget_test_reconcile(w, TRUE, FALSE, devices, 20);
        }
    }
    {
        g_autoptr(GVariant) conn = make_single_prop_vardict("Connected", g_variant_new_boolean(TRUE));
        if (bluetooth_property_change_is_relevant("org.bluez.Device1", conn, NULL)) {
            refresh_invocations++;
            devices[1].connected = TRUE;
            bluetooth_widget_test_reconcile(w, TRUE, FALSE, devices, 20);
        }
    }
    guint allocs_during_burst = bluetooth_widget_test_get_row_alloc_count(w) - allocs_before_burst;

    /* 100 RSSI signals ignored, 1 Connected refresh, 0 new row allocations (vs 2020 before) */
    g_assert_cmpuint(refresh_invocations, ==, 1);
    g_assert_cmpuint(allocs_during_burst, ==, 0);
    g_assert_true(bluetooth_widget_test_get_device_button(w, paths[1]) == dev1_btn);
    g_assert_true(bluetooth_widget_test_get_device_row_box(w, paths[1]) == dev1_box);
    g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(dev1_btn)), ==, "Disconnect");
    g_assert_true(gtk_widget_has_css_class(dev1_btn, "destructive-action"));
    g_assert_true(gtk_widget_has_css_class(dev1_box, "connected"));
    bluetooth_widget_test_get_list_counts(w, &paired_rows, &discovered_rows, &connected_count);
    g_assert_cmpuint(connected_count, ==, 2);

    /* Paired transition: move device 10 from discovered -> paired in place */
    devices[10].paired = TRUE;
    bluetooth_widget_test_reconcile(w, TRUE, FALSE, devices, 20);
    g_assert_cmpuint(bluetooth_widget_test_get_row_alloc_count(w), ==, 20);
    g_assert_true(bluetooth_widget_test_get_device_button(w, paths[10]) == dev10_btn);
    g_assert_true(gtk_widget_has_css_class(dev10_box, "shell-row-item"));
    g_assert_false(gtk_widget_has_css_class(dev10_box, "shell-device-row"));
    g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(dev10_btn)), ==, "Connect");
    bluetooth_widget_test_get_list_counts(w, &paired_rows, &discovered_rows, &connected_count);
    g_assert_cmpuint(paired_rows, ==, 11);
    g_assert_cmpuint(discovered_rows, ==, 9);

    /* Paired transition back: paired -> discovered in place */
    devices[10].paired = FALSE;
    bluetooth_widget_test_reconcile(w, TRUE, FALSE, devices, 20);
    g_assert_cmpuint(bluetooth_widget_test_get_row_alloc_count(w), ==, 20);
    g_assert_true(bluetooth_widget_test_get_device_button(w, paths[10]) == dev10_btn);
    g_assert_true(gtk_widget_has_css_class(dev10_box, "shell-device-row"));
    g_assert_false(gtk_widget_has_css_class(dev10_box, "shell-row-item"));
    g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(dev10_btn)), ==, "Pair");
    bluetooth_widget_test_get_list_counts(w, &paired_rows, &discovered_rows, &connected_count);
    g_assert_cmpuint(paired_rows, ==, 10);
    g_assert_cmpuint(discovered_rows, ==, 10);

    /* Remove one device -> pruned from list box */
    bluetooth_widget_test_reconcile(w, TRUE, FALSE, devices, 19);
    bluetooth_widget_test_get_list_counts(w, &paired_rows, &discovered_rows, &connected_count);
    g_assert_cmpuint(paired_rows, ==, 10);
    g_assert_cmpuint(discovered_rows, ==, 9);
    g_assert_null(bluetooth_widget_test_get_device_button(w, paths[19]));

    /* Adapter power-off hides both list boxes and resets connected count */
    bluetooth_widget_test_reconcile(w, FALSE, FALSE, devices, 19);
    g_assert_false(bluetooth_widget_test_lists_visible(w));
    bluetooth_widget_test_get_list_counts(w, &paired_rows, &discovered_rows, &connected_count);
    g_assert_cmpuint(connected_count, ==, 0);

    /* Debounce coalescing: multiple schedules keep the same single timer ID */
    bluetooth_widget_test_schedule_refresh(w);
    guint timer_id = bluetooth_widget_test_get_refresh_timer_id(w);
    g_assert_cmpuint(timer_id, !=, 0);
    bluetooth_widget_test_schedule_refresh(w);
    bluetooth_widget_test_schedule_refresh(w);
    g_assert_cmpuint(bluetooth_widget_test_get_refresh_timer_id(w), ==, timer_id);

    /* Destroy while timer is pending must cancel timer cleanly with no UAF */
    cls->destroy(w);
    g_object_unref(btn);

    g_usleep(120000);
    while (g_main_context_iteration(NULL, FALSE)) {
    }

    shell_widget_registry_destroy(reg);
}

static void
test_bluetooth_lifecycle_and_popover_cleanup(void)
{
    if (!gtk_init_check() || !gdk_display_get_default()) {
        g_test_skip("No display available for GTK4 Bluetooth lifecycle test");
        return;
    }

    ShellWidgetRegistry *reg = shell_widget_registry_new();
    const ShellWidgetClass *cls = shell_widget_registry_find(reg, "bluetooth");
    g_assert_nonnull(cls);
    g_assert_nonnull(cls->set_active);

    /* Hidden panel (default autohide.enabled = true): enable() starts inactive */
    ShellApp app = {0};
    app.panel_visible = FALSE;

    ShellWidget *w = cls->create(NULL);
    g_assert_nonnull(w);
    w->klass = cls;
    w->app = &app;
    w->mode = WIDGET_MODE_FULL;

    GtkWidget *btn = g_object_ref_sink(cls->get_widget(w));
    g_assert_nonnull(btn);

    cls->enable(w);
    cls->set_active(w, FALSE);

    /* Inactive + popover closed -> schedule_bluetooth_refresh must not arm a timer */
    bluetooth_widget_test_schedule_refresh(w);
    g_assert_cmpuint(bluetooth_widget_test_get_refresh_timer_id(w), ==, 0);

    /* Panel reveals -> set_active(TRUE) re-enables scheduling */
    app.panel_visible = TRUE;
    cls->set_active(w, TRUE);
    bluetooth_widget_test_schedule_refresh(w);
    guint timer_id = bluetooth_widget_test_get_refresh_timer_id(w);
    g_assert_cmpuint(timer_id, !=, 0);

    /* Panel hides -> set_active(FALSE) cancels pending timer and suppresses re-arming */
    app.panel_visible = FALSE;
    cls->set_active(w, FALSE);
    g_assert_cmpuint(bluetooth_widget_test_get_refresh_timer_id(w), ==, 0);
    bluetooth_widget_test_schedule_refresh(w);
    g_assert_cmpuint(bluetooth_widget_test_get_refresh_timer_id(w), ==, 0);

    /* Wait past debounce window to confirm no stale timer fires */
    g_usleep(120000);
    while (g_main_context_iteration(NULL, FALSE)) {
    }
    g_assert_cmpuint(bluetooth_widget_test_get_refresh_timer_id(w), ==, 0);

    /* Mount button in a realized window to exercise popover open/close cleanup */
    GtkWidget *win = gtk_window_new();
    gtk_window_set_default_size(GTK_WINDOW(win), 400, 120);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_window_set_child(GTK_WINDOW(win), box);
    gtk_box_append(GTK_BOX(box), btn);
    gtk_window_present(GTK_WINDOW(win));
    for (int i = 0; i < 100 && (!gtk_widget_get_mapped(btn) || gtk_widget_get_width(btn) <= 0); i++) {
        while (g_main_context_iteration(NULL, FALSE)) {
        }
        g_usleep(5000);
    }

    GtkPopover *pop = gtk_menu_button_get_popover(GTK_MENU_BUTTON(btn));
    g_assert_nonnull(pop);

    /* Open popover while panel_active is FALSE (session active) */
    gtk_popover_popup(pop);
    for (int i = 0; i < 100 && !gtk_widget_get_visible(GTK_WIDGET(pop)); i++) {
        while (g_main_context_iteration(NULL, FALSE)) {
        }
        g_usleep(5000);
    }
    g_assert_true(gtk_widget_get_visible(GTK_WIDGET(pop)));

    /* While popover is open and session is active, refresh scheduling works */
    bluetooth_widget_test_schedule_refresh(w);
    g_assert_cmpuint(bluetooth_widget_test_get_refresh_timer_id(w), !=, 0);

    /* Session lock suppresses timers even while popover is open */
    app.session_locked = TRUE;
    cls->set_active(w, FALSE);
    g_assert_cmpuint(bluetooth_widget_test_get_refresh_timer_id(w), ==, 0);
    bluetooth_widget_test_schedule_refresh(w);
    g_assert_cmpuint(bluetooth_widget_test_get_refresh_timer_id(w), ==, 0);
    app.session_locked = FALSE;

    /* Populate 6 devices (3 paired, 3 discovered) while popover is open */
    char paths[6][64];
    char names[6][64];
    BluetoothDeviceSnapshot devices[6];
    for (int i = 0; i < 6; i++) {
        g_snprintf(paths[i], sizeof(paths[i]), "/org/bluez/hci0/dev_11_22_33_44_55_%02X", i);
        g_snprintf(names[i], sizeof(names[i]), "Lifecycle Dev %02d", i);
        devices[i].path = paths[i];
        devices[i].name = names[i];
        devices[i].paired = (i < 3);
        devices[i].connected = (i == 0);
    }

    bluetooth_widget_test_reconcile(w, TRUE, TRUE, devices, 6);
    guint paired_rows = 0, discovered_rows = 0, connected_count = 0;
    bluetooth_widget_test_get_list_counts(w, &paired_rows, &discovered_rows, &connected_count);
    g_assert_cmpuint(paired_rows, ==, 3);
    g_assert_cmpuint(discovered_rows, ==, 3);
    g_assert_cmpuint(connected_count, ==, 1);
    g_assert_cmpuint(bluetooth_widget_test_get_device_row_count(w), ==, 6);

    /* Arm a timer before closing popover while panel_active is FALSE */
    bluetooth_widget_test_schedule_refresh(w);
    g_assert_cmpuint(bluetooth_widget_test_get_refresh_timer_id(w), !=, 0);

    /* Close popover -> all rows cleared, device_rows emptied, timer cancelled */
    gtk_popover_popdown(pop);
    for (int i = 0; i < 100 && gtk_widget_get_visible(GTK_WIDGET(pop)); i++) {
        while (g_main_context_iteration(NULL, FALSE)) {
        }
        g_usleep(5000);
    }
    g_assert_false(gtk_widget_get_visible(GTK_WIDGET(pop)));

    bluetooth_widget_test_get_list_counts(w, &paired_rows, &discovered_rows, &connected_count);
    g_assert_cmpuint(paired_rows, ==, 0);
    g_assert_cmpuint(discovered_rows, ==, 0);
    g_assert_cmpuint(bluetooth_widget_test_get_device_row_count(w), ==, 0);
    g_assert_cmpuint(bluetooth_widget_test_get_refresh_timer_id(w), ==, 0);
    bluetooth_widget_test_schedule_refresh(w);
    g_assert_cmpuint(bluetooth_widget_test_get_refresh_timer_id(w), ==, 0);

    /* Reopen popover -> repopulates cleanly and preserves in-place reconciliation */
    gtk_popover_popup(pop);
    for (int i = 0; i < 100 && !gtk_widget_get_visible(GTK_WIDGET(pop)); i++) {
        while (g_main_context_iteration(NULL, FALSE)) {
        }
        g_usleep(5000);
    }
    g_assert_true(gtk_widget_get_visible(GTK_WIDGET(pop)));

    bluetooth_widget_test_reconcile(w, TRUE, FALSE, devices, 6);
    bluetooth_widget_test_get_list_counts(w, &paired_rows, &discovered_rows, &connected_count);
    g_assert_cmpuint(paired_rows, ==, 3);
    g_assert_cmpuint(discovered_rows, ==, 3);
    g_assert_cmpuint(bluetooth_widget_test_get_device_row_count(w), ==, 6);

    GtkWidget *dev1_btn = bluetooth_widget_test_get_device_button(w, paths[1]);
    g_assert_nonnull(dev1_btn);
    guint allocs_before = bluetooth_widget_test_get_row_alloc_count(w);
    devices[1].connected = TRUE;
    bluetooth_widget_test_reconcile(w, TRUE, FALSE, devices, 6);
    g_assert_cmpuint(bluetooth_widget_test_get_row_alloc_count(w), ==, allocs_before);
    g_assert_true(bluetooth_widget_test_get_device_button(w, paths[1]) == dev1_btn);
    g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(dev1_btn)), ==, "Disconnect");

    gtk_popover_popdown(pop);
    while (g_main_context_iteration(NULL, FALSE)) {
    }

    gtk_box_remove(GTK_BOX(box), btn);
    gtk_window_destroy(GTK_WINDOW(win));
    while (g_main_context_iteration(NULL, FALSE)) {
    }

    shell_widget_teardown(w);
    g_object_unref(btn);

    while (g_main_context_iteration(NULL, FALSE)) {
    }

    shell_widget_registry_destroy(reg);
}

static gboolean
ignore_missing_system_bus_fatal(const gchar    *log_domain G_GNUC_UNUSED,
                                GLogLevelFlags  log_level,
                                const gchar    *message,
                                gpointer        user_data G_GNUC_UNUSED)
{
    if ((log_level & G_LOG_LEVEL_WARNING) && message &&
        g_str_has_prefix(message, "battery: failed to connect to ")) {
        return FALSE; /* non-fatal in containers/sandboxes without system D-Bus */
    }
    return TRUE;
}

static void
test_widget_idle_timer_gating(void)
{
    guint ms = kajo_ms_until_next_minute();
    g_assert_cmpuint(ms, >=, 50);
    g_assert_cmpuint(ms, <=, 60050);

    if (!gtk_init_check() || !gdk_display_get_default()) {
        g_test_skip("No display available for GTK4 widget timer gating test");
        return;
    }

    g_test_log_set_fatal_handler(ignore_missing_system_bus_fatal, NULL);

    ShellWidgetRegistry *reg = shell_widget_registry_new();
    const ShellWidgetClass *clock_cls   = shell_widget_registry_find(reg, "clock");
    const ShellWidgetClass *cpumem_cls  = shell_widget_registry_find(reg, "cpu-mem");
    const ShellWidgetClass *script_cls  = shell_widget_registry_find(reg, "custom-script");
    const ShellWidgetClass *battery_cls = shell_widget_registry_find(reg, "battery");
    g_assert_nonnull(clock_cls->set_active);
    g_assert_nonnull(cpumem_cls->set_active);
    g_assert_nonnull(script_cls->set_active);
    g_assert_nonnull(battery_cls->set_active);

    /* Hidden panel (default autohide.enabled = true) -> 0 timers on enable */
    ShellApp app = {0};
    app.panel_visible = FALSE;

    ShellWidget *w_clock   = clock_cls->create(NULL);
    ShellWidget *w_cpumem  = cpumem_cls->create(NULL);
    ShellWidget *w_script  = script_cls->create(NULL);
    ShellWidget *w_battery = battery_cls->create(NULL);

    w_clock->klass   = clock_cls;   w_clock->app   = &app; w_clock->mode   = WIDGET_MODE_LABEL;
    w_cpumem->klass  = cpumem_cls;  w_cpumem->app  = &app; w_cpumem->mode  = WIDGET_MODE_ICON;
    w_script->klass  = script_cls;  w_script->app  = &app; w_script->mode  = WIDGET_MODE_ICON;
    w_battery->klass = battery_cls; w_battery->app = &app; w_battery->mode = WIDGET_MODE_ICON;

    GtkWidget *g_clock   = g_object_ref_sink(clock_cls->get_widget(w_clock));
    GtkWidget *g_cpumem  = g_object_ref_sink(cpumem_cls->get_widget(w_cpumem));
    GtkWidget *g_script  = g_object_ref_sink(script_cls->get_widget(w_script));
    GtkWidget *g_battery = g_object_ref_sink(battery_cls->get_widget(w_battery));

    clock_cls->enable(w_clock);
    cpumem_cls->enable(w_cpumem);
    script_cls->enable(w_script);
    battery_cls->enable(w_battery);

    g_assert_cmpuint(clock_widget_get_timer_id(w_clock), ==, 0);
    g_assert_cmpuint(cpu_mem_widget_get_timer_id(w_cpumem), ==, 0);
    g_assert_cmpuint(custom_script_widget_get_timer_id(w_script), ==, 0);
    g_assert_cmpuint(battery_widget_get_timer_id(w_battery), ==, 0);

    /* Panel reveals in default icon mode: only clock arms its minute timer */
    app.panel_visible = TRUE;
    clock_cls->set_active(w_clock, TRUE);
    cpumem_cls->set_active(w_cpumem, TRUE);
    script_cls->set_active(w_script, TRUE);
    battery_cls->set_active(w_battery, TRUE);

    g_assert_cmpuint(clock_widget_get_timer_id(w_clock), !=, 0);
    g_assert_cmpuint(cpu_mem_widget_get_timer_id(w_cpumem), ==, 0);
    g_assert_cmpuint(custom_script_widget_get_timer_id(w_script), ==, 0);
    g_assert_cmpuint(battery_widget_get_timer_id(w_battery), ==, 0);

    /* Hot-reload cpu-mem and custom-script to FULL mode -> timers start */
    w_cpumem->mode = WIDGET_MODE_FULL;
    cpumem_cls->set_active(w_cpumem, TRUE);
    g_assert_cmpuint(cpu_mem_widget_get_timer_id(w_cpumem), !=, 0);

    w_script->mode = WIDGET_MODE_FULL;
    script_cls->set_active(w_script, TRUE);
    g_assert_cmpuint(custom_script_widget_get_timer_id(w_script), !=, 0);

    /* Clearing custom-script exec_cmd stops its timer even in FULL mode */
    ShellWidgetConfig empty_wc = {0};
    empty_wc.exec_cmd = (gchar *)"";
    custom_script_widget_configure(w_script, &empty_wc);
    g_assert_cmpuint(custom_script_widget_get_timer_id(w_script), ==, 0);

    /* Restoring exec_cmd restarts timer */
    ShellWidgetConfig valid_wc = {0};
    valid_wc.exec_cmd = (gchar *)"echo ok";
    custom_script_widget_configure(w_script, &valid_wc);
    g_assert_cmpuint(custom_script_widget_get_timer_id(w_script), !=, 0);

    /* Panel hides or session locks -> all timers stop */
    app.panel_visible = FALSE;
    clock_cls->set_active(w_clock, FALSE);
    cpumem_cls->set_active(w_cpumem, FALSE);
    script_cls->set_active(w_script, FALSE);
    battery_cls->set_active(w_battery, FALSE);

    g_assert_cmpuint(clock_widget_get_timer_id(w_clock), ==, 0);
    g_assert_cmpuint(cpu_mem_widget_get_timer_id(w_cpumem), ==, 0);
    g_assert_cmpuint(custom_script_widget_get_timer_id(w_script), ==, 0);
    g_assert_cmpuint(battery_widget_get_timer_id(w_battery), ==, 0);

    /* Hot-reload cpu-mem back to ICON mode while active -> timer stays 0 */
    app.panel_visible = TRUE;
    w_cpumem->mode = WIDGET_MODE_ICON;
    cpumem_cls->set_active(w_cpumem, TRUE);
    g_assert_cmpuint(cpu_mem_widget_get_timer_id(w_cpumem), ==, 0);

    /* Opening cpu-mem and battery popovers in ICON mode starts timers immediately,
     * and closing them stops the timers immediately. */
    GtkWidget *win = gtk_window_new();
    gtk_window_set_default_size(GTK_WINDOW(win), 400, 120);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_window_set_child(GTK_WINDOW(win), box);
    gtk_box_append(GTK_BOX(box), g_cpumem);
    gtk_box_append(GTK_BOX(box), g_battery);
    gtk_window_present(GTK_WINDOW(win));
    for (int i = 0; i < 100 && (!gtk_widget_get_mapped(g_cpumem) || gtk_widget_get_width(g_cpumem) <= 0); i++) {
        while (g_main_context_iteration(NULL, FALSE)) {
        }
        g_usleep(5000);
    }

    GtkPopover *cpumem_pop  = gtk_menu_button_get_popover(GTK_MENU_BUTTON(g_cpumem));
    GtkPopover *battery_pop = gtk_menu_button_get_popover(GTK_MENU_BUTTON(g_battery));
    g_assert_nonnull(cpumem_pop);
    g_assert_nonnull(battery_pop);

    gtk_popover_popup(cpumem_pop);
    for (int i = 0; i < 100 && cpu_mem_widget_get_timer_id(w_cpumem) == 0; i++) {
        while (g_main_context_iteration(NULL, FALSE)) {
        }
        g_usleep(5000);
    }
    g_assert_cmpuint(cpu_mem_widget_get_timer_id(w_cpumem), !=, 0);

    gtk_popover_popdown(cpumem_pop);
    for (int i = 0; i < 100 && cpu_mem_widget_get_timer_id(w_cpumem) != 0; i++) {
        while (g_main_context_iteration(NULL, FALSE)) {
        }
        g_usleep(5000);
    }
    g_assert_cmpuint(cpu_mem_widget_get_timer_id(w_cpumem), ==, 0);

    gtk_popover_popup(battery_pop);
    for (int i = 0; i < 100 && battery_widget_get_timer_id(w_battery) == 0; i++) {
        while (g_main_context_iteration(NULL, FALSE)) {
        }
        g_usleep(5000);
    }
    g_assert_cmpuint(battery_widget_get_timer_id(w_battery), !=, 0);

    /* Session lock suppresses even an open popover's timer */
    app.session_locked = TRUE;
    battery_cls->set_active(w_battery, FALSE);
    g_assert_cmpuint(battery_widget_get_timer_id(w_battery), ==, 0);
    app.session_locked = FALSE;

    gtk_popover_popdown(battery_pop);
    while (g_main_context_iteration(NULL, FALSE)) {
    }
    g_assert_cmpuint(battery_widget_get_timer_id(w_battery), ==, 0);

    gtk_box_remove(GTK_BOX(box), g_cpumem);
    gtk_box_remove(GTK_BOX(box), g_battery);
    gtk_window_destroy(GTK_WINDOW(win));
    while (g_main_context_iteration(NULL, FALSE)) {
    }

    /* Clean teardown */
    shell_widget_teardown(w_clock);
    shell_widget_teardown(w_cpumem);
    shell_widget_teardown(w_script);
    shell_widget_teardown(w_battery);
    g_object_unref(g_clock);
    g_object_unref(g_cpumem);
    g_object_unref(g_script);
    g_object_unref(g_battery);

    while (g_main_context_iteration(NULL, FALSE)) {
    }
    g_test_log_set_fatal_handler(NULL, NULL);
    shell_widget_registry_destroy(reg);
}

static void
test_custom_script_async_nonblocking_and_cancel(void)
{
    if (!gtk_init_check() || !gdk_display_get_default()) {
        g_test_skip("No display available for GTK4 custom-script async test");
        return;
    }

    ShellWidgetRegistry *reg = shell_widget_registry_new();
    const ShellWidgetClass *cls = shell_widget_registry_find(reg, "custom-script");
    g_assert_nonnull(cls);

    ShellApp app = {0};
    app.panel_visible = TRUE;

    ShellWidget *w = cls->create(NULL);
    g_assert_nonnull(w);
    w->klass = cls;
    w->app = &app;
    w->mode = WIDGET_MODE_FULL;
    GtkWidget *btn = g_object_ref_sink(cls->get_widget(w));

    /* 1. Fast command updates label asynchronously */
    ShellWidgetConfig wc_fast = {0};
    wc_fast.exec_cmd = (gchar *)"/bin/sh -c 'echo hello-async'";
    wc_fast.interval_sec = 60;
    custom_script_widget_configure(w, &wc_fast);
    cls->enable(w);

    gint64 deadline = g_get_monotonic_time() + 2 * G_TIME_SPAN_SECOND;
    while (g_strcmp0(custom_script_widget_get_label_text(w), "hello-async") != 0 &&
           g_get_monotonic_time() < deadline) {
        g_main_context_iteration(NULL, FALSE);
        g_usleep(5000);
    }
    g_assert_cmpstr(custom_script_widget_get_label_text(w), ==, "hello-async");

    /* 2. Long-running command must NOT block the GTK main thread and cancels cleanly on destroy */
    ShellWidgetConfig wc_slow = {0};
    wc_slow.exec_cmd = (gchar *)"/bin/sleep 5";
    wc_slow.interval_sec = 60;
    gint64 t0 = g_get_monotonic_time();
    custom_script_widget_configure(w, &wc_slow);
    gint64 elapsed_us = g_get_monotonic_time() - t0;
    g_assert_cmpint(elapsed_us, <, 500000);

    /* Teardown while sleep subprocess is in flight: must cancel & terminate cleanly */
    cls->disable(w);
    cls->destroy(w);
    g_object_unref(btn);

    g_usleep(30000);
    while (g_main_context_iteration(NULL, FALSE)) {
    }

    shell_widget_registry_destroy(reg);
}

int
main(int argc, char *argv[])
{
    g_setenv("GTK_A11Y", "none", FALSE);
    g_setenv("GSK_RENDERER", "cairo", FALSE);
    g_setenv("GIO_USE_VFS", "local", FALSE);
    g_setenv("GSETTINGS_BACKEND", "memory", FALSE);
    g_setenv("GTK_IM_MODULE", "gtk-im-context-simple", FALSE);

    g_test_init(&argc, &argv, NULL);

    g_test_add_func("/registry/widget-classes-integrity", test_widget_registry_integrity);
    g_test_add_func("/registry/style-css-and-widget-ui-contract", test_style_css_and_widget_ui_contract);
    g_test_add_func("/registry/theme-token-generation-contract", test_theme_token_generation_contract);
    g_test_add_func("/registry/teardown-order-contract", test_teardown_order_contract);
    g_test_add_func("/registry/reload-widget-removal-teardown", test_reload_widget_removal_teardown);
    g_test_add_func("/registry/privacy-source-state-filtering", test_privacy_source_state_filtering);
    g_test_add_func("/registry/privacy-rapid-lifecycle-and-gtask-cancellation", test_privacy_rapid_lifecycle_and_gtask_cancellation);
    g_test_add_func("/registry/privacy-inotify-watch-teardown", test_privacy_inotify_watch_teardown);
    g_test_add_func("/registry/bluetooth-property-change-filtering", test_bluetooth_property_change_filtering);
    g_test_add_func("/registry/bluetooth-row-reconciliation-and-churn", test_bluetooth_row_reconciliation_and_churn);
    g_test_add_func("/registry/bluetooth-lifecycle-and-popover-cleanup", test_bluetooth_lifecycle_and_popover_cleanup);
    g_test_add_func("/registry/widget-idle-timer-gating", test_widget_idle_timer_gating);
    g_test_add_func("/registry/custom-script-async-nonblocking-and-cancel",
                    test_custom_script_async_nonblocking_and_cancel);

    return g_test_run();
}
