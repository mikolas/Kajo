#include "screensaver.h"
#include "../shell.h"
#include "../config.h"
#include "../common/clock_util.h"
#include "../compositor/compositor.h"

#include <gtk4-layer-shell.h>
#include <math.h>

typedef struct {
    ShellScreensaver *owner;
    GdkMonitor       *monitor;
    gboolean          is_primary;
    GtkWidget        *window;
    GtkWidget        *tile_box;
    GtkWidget        *clock_label;
    GtkWidget        *date_label;
    gboolean          has_initial_motion;
    double            initial_x;
    double            initial_y;
} ScreensaverSurface;

struct _ShellScreensaver {
    ShellApp   *app;
    GPtrArray  *surfaces;            /* Array of ScreensaverSurface* */
    GListModel *monitors;
    gulong      monitors_changed_id;
    guint       tick_timer_id;
    gint64      activated_us;
    guint       drift_step;
    gboolean    is_active;
    gboolean    dpms_off;
};

static void
on_screensaver_window_destroy(GtkWidget *widget, gpointer user_data)
{
    ScreensaverSurface *surf = user_data;
    if (surf && surf->window == widget) {
        surf->window      = NULL;
        surf->tile_box    = NULL;
        surf->clock_label = NULL;
        surf->date_label  = NULL;
    }
}

static void
screensaver_surface_free(gpointer data)
{
    ScreensaverSurface *surf = data;
    if (!surf)
        return;
    if (surf->window) {
        g_signal_handlers_disconnect_by_func(surf->window, on_screensaver_window_destroy, surf);
        gtk_window_destroy(GTK_WINDOW(surf->window));
        surf->window = NULL;
    }
    g_clear_object(&surf->monitor);
    g_free(surf);
}

void
shell_screensaver_set_dpms(gboolean power_on)
{
    if (power_on) {
        niri_send_action("{\"Action\":{\"PowerOnMonitors\":{}}}");
    } else {
        niri_send_action("{\"Action\":{\"PowerOffMonitors\":{}}}");
    }
}

static void
update_screensaver_labels(ShellScreensaver *self, gboolean apply_drift)
{
    if (!self || !self->surfaces)
        return;

    g_autoptr(GDateTime) now = g_date_time_new_now_local();
    if (!now)
        return;

    g_autofree gchar *time_str = g_date_time_format(now, "%H:%M");
    g_autofree gchar *raw_date = g_date_time_format(now, "%A, %B %-d");
    g_autofree gchar *upper_date = raw_date ? g_utf8_strup(raw_date, -1) : g_strdup("");
    g_autofree gchar *sub_str = g_strdup_printf("%s  •  [ KAJO STANDBY ]", upper_date);

    /* Subtle 8-position Lissajous-like drift every 60s for OLED burn-in protection */
    static const int drift_dx[8] = {   0,  96,  64, -80,   0, -96, -64,  80 };
    static const int drift_dy[8] = {   0, -48,  64,  48, -64,  48, -64, -48 };

    int dx = drift_dx[self->drift_step % 8];
    int dy = drift_dy[self->drift_step % 8];

    for (guint i = 0; i < self->surfaces->len; i++) {
        ScreensaverSurface *surf = g_ptr_array_index(self->surfaces, i);
        if (!surf || !surf->window)
            continue;
        if (surf->clock_label && time_str)
            gtk_label_set_text(GTK_LABEL(surf->clock_label), time_str);
        if (surf->date_label && sub_str)
            gtk_label_set_text(GTK_LABEL(surf->date_label), sub_str);

        if (apply_drift && surf->tile_box) {
            gtk_widget_set_margin_start(surf->tile_box, dx > 0 ? dx : 0);
            gtk_widget_set_margin_end(surf->tile_box, dx < 0 ? -dx : 0);
            gtk_widget_set_margin_top(surf->tile_box, dy > 0 ? dy : 0);
            gtk_widget_set_margin_bottom(surf->tile_box, dy < 0 ? -dy : 0);
        }
    }
}

static void
screensaver_stop_timer(ShellScreensaver *self)
{
    if (self && self->tick_timer_id > 0) {
        g_source_remove(self->tick_timer_id);
        self->tick_timer_id = 0;
    }
}

static gboolean on_screensaver_tick(gpointer user_data);

static void
screensaver_schedule_timer(ShellScreensaver *self)
{
    if (!self)
        return;

    screensaver_stop_timer(self);
    if (!self->is_active || self->dpms_off || !self->surfaces || self->surfaces->len == 0)
        return;

    self->tick_timer_id = g_timeout_add(kajo_ms_until_next_minute(), on_screensaver_tick, self);
}

static gboolean
on_screensaver_tick(gpointer user_data)
{
    ShellScreensaver *self = user_data;
    if (!self)
        return G_SOURCE_REMOVE;

    if (self->tick_timer_id > 0) {
        GSource *cur = g_main_current_source();
        if (!cur || g_source_get_id(cur) != self->tick_timer_id)
            g_source_remove(self->tick_timer_id);
        self->tick_timer_id = 0;
    }
    if (!self->is_active || self->dpms_off)
        return G_SOURCE_REMOVE;

    self->drift_step++;
    update_screensaver_labels(self, TRUE);
    screensaver_schedule_timer(self);
    return G_SOURCE_REMOVE;
}

void
shell_screensaver_set_dpms_off(ShellScreensaver *self, gboolean dpms_off)
{
    if (!self)
        return;

    dpms_off = !!dpms_off;
    self->dpms_off = dpms_off;

    if (!self->is_active || !self->surfaces || self->surfaces->len == 0) {
        screensaver_stop_timer(self);
        return;
    }

    if (dpms_off) {
        screensaver_stop_timer(self);
    } else {
        update_screensaver_labels(self, FALSE);
        screensaver_schedule_timer(self);
    }
}

static gboolean
on_screensaver_key_pressed(GtkEventControllerKey *controller G_GNUC_UNUSED,
                           guint                  keyval G_GNUC_UNUSED,
                           guint                  keycode G_GNUC_UNUSED,
                           GdkModifierType        state G_GNUC_UNUSED,
                           gpointer               user_data)
{
    ShellScreensaver *self = user_data;
    if (!self || !self->is_active)
        return FALSE;

    if (g_get_monotonic_time() - self->activated_us < 250000)
        return TRUE;

    shell_screensaver_stop(self, TRUE);
    return TRUE;
}

static void
on_screensaver_clicked(GtkGestureClick *gesture G_GNUC_UNUSED,
                       gint             n_press G_GNUC_UNUSED,
                       double           x G_GNUC_UNUSED,
                       double           y G_GNUC_UNUSED,
                       gpointer         user_data)
{
    ShellScreensaver *self = user_data;
    if (!self || !self->is_active)
        return;

    shell_screensaver_stop(self, TRUE);
}

static void
on_screensaver_motion(GtkEventControllerMotion *controller G_GNUC_UNUSED,
                      double                    x,
                      double                    y,
                      gpointer                  user_data)
{
    ScreensaverSurface *surf = user_data;
    if (!surf || !surf->window || !surf->owner || !surf->owner->is_active)
        return;

    /* Ignore synthetic pointer-enter motion immediately upon surface map */
    if (g_get_monotonic_time() - surf->owner->activated_us < 400000) {
        surf->has_initial_motion = TRUE;
        surf->initial_x = x;
        surf->initial_y = y;
        return;
    }

    if (!surf->has_initial_motion) {
        surf->has_initial_motion = TRUE;
        surf->initial_x = x;
        surf->initial_y = y;
        return;
    }

    if (fabs(x - surf->initial_x) > 6.0 || fabs(y - surf->initial_y) > 6.0) {
        shell_screensaver_stop(surf->owner, TRUE);
    }
}

static ScreensaverSurface *
create_surface_for_monitor(ShellScreensaver *self,
                           GdkMonitor       *monitor,
                           gboolean          is_primary)
{
    ScreensaverSurface *surf = g_new0(ScreensaverSurface, 1);
    surf->owner = self;
    surf->monitor = monitor ? g_object_ref(monitor) : NULL;
    surf->is_primary = is_primary;

    GtkWidget *win = gtk_window_new();
    surf->window = win;
    gtk_window_set_title(GTK_WINDOW(win), "Kajo Screen Saver");
    gtk_window_set_decorated(GTK_WINDOW(win), FALSE);
    gtk_widget_add_css_class(win, "shell-screensaver-window");
    g_signal_connect(win, "destroy", G_CALLBACK(on_screensaver_window_destroy), surf);

    if (gtk_layer_is_supported()) {
        gtk_layer_init_for_window(GTK_WINDOW(win));
        gtk_layer_set_layer(GTK_WINDOW(win), GTK_LAYER_SHELL_LAYER_OVERLAY);
        gtk_layer_set_namespace(GTK_WINDOW(win), "kajo-screensaver");
        gtk_layer_set_exclusive_zone(GTK_WINDOW(win), -1);
        if (monitor)
            gtk_layer_set_monitor(GTK_WINDOW(win), monitor);

        gtk_layer_set_anchor(GTK_WINDOW(win), GTK_LAYER_SHELL_EDGE_TOP, TRUE);
        gtk_layer_set_anchor(GTK_WINDOW(win), GTK_LAYER_SHELL_EDGE_BOTTOM, TRUE);
        gtk_layer_set_anchor(GTK_WINDOW(win), GTK_LAYER_SHELL_EDGE_LEFT, TRUE);
        gtk_layer_set_anchor(GTK_WINDOW(win), GTK_LAYER_SHELL_EDGE_RIGHT, TRUE);

        gtk_layer_set_keyboard_mode(
            GTK_WINDOW(win),
            is_primary ? GTK_LAYER_SHELL_KEYBOARD_MODE_EXCLUSIVE
                       : GTK_LAYER_SHELL_KEYBOARD_MODE_ON_DEMAND);
    }

    GtkWidget *root_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_hexpand(root_box, TRUE);
    gtk_widget_set_vexpand(root_box, TRUE);

    /* Center floating clock tile */
    GtkWidget *center_wrap = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_hexpand(center_wrap, TRUE);
    gtk_widget_set_vexpand(center_wrap, TRUE);
    gtk_widget_set_halign(center_wrap, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(center_wrap, GTK_ALIGN_CENTER);

    surf->tile_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_add_css_class(surf->tile_box, "screensaver-floating-tile");

    surf->clock_label = gtk_label_new("00:00");
    gtk_widget_add_css_class(surf->clock_label, "screensaver-clock-label");
    gtk_label_set_xalign(GTK_LABEL(surf->clock_label), 0.0f);

    surf->date_label = gtk_label_new("[ KAJO STANDBY ]");
    gtk_widget_add_css_class(surf->date_label, "screensaver-date-label");
    gtk_label_set_xalign(GTK_LABEL(surf->date_label), 0.0f);

    gtk_box_append(GTK_BOX(surf->tile_box), surf->clock_label);
    gtk_box_append(GTK_BOX(surf->tile_box), surf->date_label);
    gtk_box_append(GTK_BOX(center_wrap), surf->tile_box);
    gtk_box_append(GTK_BOX(root_box), center_wrap);

    /* Subtle bottom resume hint */
    GtkWidget *hint_lbl = gtk_label_new("Move mouse or press any key to resume");
    gtk_widget_add_css_class(hint_lbl, "screensaver-hint-label");
    gtk_widget_set_halign(hint_lbl, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_bottom(hint_lbl, 36);
    gtk_box_append(GTK_BOX(root_box), hint_lbl);

    gtk_window_set_child(GTK_WINDOW(win), root_box);

    /* Input wake controllers */
    GtkEventController *key_ctrl = gtk_event_controller_key_new();
    g_signal_connect(key_ctrl, "key-pressed", G_CALLBACK(on_screensaver_key_pressed), self);
    gtk_widget_add_controller(win, key_ctrl);

    GtkGesture *click_ctrl = gtk_gesture_click_new();
    g_signal_connect(click_ctrl, "pressed", G_CALLBACK(on_screensaver_clicked), self);
    gtk_widget_add_controller(win, GTK_EVENT_CONTROLLER(click_ctrl));

    GtkEventController *motion_ctrl = gtk_event_controller_motion_new();
    g_signal_connect(motion_ctrl, "motion", G_CALLBACK(on_screensaver_motion), surf);
    gtk_widget_add_controller(win, motion_ctrl);

    return surf;
}

static gboolean
monitors_list_contains(GListModel *monitors, GdkMonitor *target)
{
    if (!monitors || !target)
        return FALSE;

    guint n_monitors = g_list_model_get_n_items(monitors);
    for (guint i = 0; i < n_monitors; i++) {
        GdkMonitor *mon = g_list_model_get_item(monitors, i);
        gboolean match = (mon == target);
        if (mon)
            g_object_unref(mon);
        if (match)
            return TRUE;
    }
    return FALSE;
}

static ScreensaverSurface *
find_surface_for_monitor(ShellScreensaver *self, GdkMonitor *monitor)
{
    if (!self || !self->surfaces || !monitor)
        return NULL;

    for (guint i = 0; i < self->surfaces->len; i++) {
        ScreensaverSurface *surf = g_ptr_array_index(self->surfaces, i);
        if (surf && surf->window && surf->monitor == monitor)
            return surf;
    }
    return NULL;
}

static void
on_screensaver_monitors_changed(GListModel *monitors,
                                guint       position G_GNUC_UNUSED,
                                guint       removed G_GNUC_UNUSED,
                                guint       added G_GNUC_UNUSED,
                                gpointer    user_data)
{
    ShellScreensaver *self = user_data;
    if (!self || !self->is_active || !self->surfaces)
        return;

    /* Remove surfaces whose window was already destroyed or whose monitor disconnected */
    for (guint i = self->surfaces->len; i > 0; i--) {
        ScreensaverSurface *surf = g_ptr_array_index(self->surfaces, i - 1);
        if (!surf || !surf->window || !monitors_list_contains(monitors, surf->monitor)) {
            g_ptr_array_remove_index(self->surfaces, i - 1);
        }
    }

    guint n_monitors = monitors ? g_list_model_get_n_items(monitors) : 0;
    if (n_monitors == 0) {
        screensaver_stop_timer(self);
        return;
    }

    gboolean has_primary = FALSE;
    for (guint i = 0; i < self->surfaces->len; i++) {
        ScreensaverSurface *surf = g_ptr_array_index(self->surfaces, i);
        if (surf && surf->window && surf->is_primary) {
            has_primary = TRUE;
            break;
        }
    }

    /* Promote monitor 0 to exclusive keyboard mode if the primary monitor left */
    if (!has_primary) {
        GdkMonitor *first_mon = g_list_model_get_item(monitors, 0);
        if (first_mon) {
            ScreensaverSurface *first_surf = find_surface_for_monitor(self, first_mon);
            if (first_surf && first_surf->window) {
                first_surf->is_primary = TRUE;
                if (gtk_layer_is_supported()) {
                    gtk_layer_set_keyboard_mode(GTK_WINDOW(first_surf->window),
                                                GTK_LAYER_SHELL_KEYBOARD_MODE_EXCLUSIVE);
                }
                has_primary = TRUE;
            }
            g_object_unref(first_mon);
        }
    }

    /* Create surfaces for any newly connected monitors */
    guint prev_len = self->surfaces->len;
    for (guint i = 0; i < n_monitors; i++) {
        GdkMonitor *mon = g_list_model_get_item(monitors, i);
        if (!mon)
            continue;
        if (!find_surface_for_monitor(self, mon)) {
            gboolean make_primary = (!has_primary && i == 0);
            ScreensaverSurface *surf = create_surface_for_monitor(self, mon, make_primary);
            g_ptr_array_add(self->surfaces, surf);
            if (make_primary)
                has_primary = TRUE;
        }
        g_object_unref(mon);
    }

    if (self->surfaces->len > prev_len) {
        update_screensaver_labels(self, TRUE);
        for (guint i = prev_len; i < self->surfaces->len; i++) {
            ScreensaverSurface *surf = g_ptr_array_index(self->surfaces, i);
            if (surf && surf->window)
                gtk_window_present(GTK_WINDOW(surf->window));
        }
        if (self->tick_timer_id == 0)
            screensaver_schedule_timer(self);
    }
}

ShellScreensaver *
shell_screensaver_new(ShellApp *app)
{
    ShellScreensaver *self = g_new0(ShellScreensaver, 1);
    self->app = app;
    self->surfaces = g_ptr_array_new_with_free_func(screensaver_surface_free);
    self->tick_timer_id = 0;
    self->is_active = FALSE;
    return self;
}

void
shell_screensaver_start(ShellScreensaver *self)
{
    if (!self || self->is_active)
        return;

    const KajoShellCfg *cfg = self->app ? shell_app_get_config(self->app) : NULL;
    ShellScreensaverMode mode = cfg ? cfg->screensaver_mode : SCREENSAVER_MODE_OVERLAY;

    if (mode == SCREENSAVER_MODE_DISABLED)
        return;

    if (mode == SCREENSAVER_MODE_DPMS) {
        self->is_active = TRUE;
        self->dpms_off = TRUE;
        shell_screensaver_set_dpms(FALSE);
        if (self->app) {
            shell_app_set_screensaver_active(self->app, TRUE);
            shell_app_set_dpms_off(self->app, TRUE);
        }
        return;
    }

    GdkDisplay *display = gdk_display_get_default();
    if (!display)
        return;

    GListModel *monitors = gdk_display_get_monitors(display);
    guint n_monitors = monitors ? g_list_model_get_n_items(monitors) : 0;

    self->is_active = TRUE;
    self->dpms_off = self->app ? shell_app_is_dpms_off(self->app) : FALSE;
    self->activated_us = g_get_monotonic_time();
    self->drift_step = 0;

    if (monitors) {
        self->monitors = g_object_ref(monitors);
        self->monitors_changed_id = g_signal_connect(
            monitors, "items-changed",
            G_CALLBACK(on_screensaver_monitors_changed), self);
    }

    if (n_monitors == 0) {
        ScreensaverSurface *surf = create_surface_for_monitor(self, NULL, TRUE);
        g_ptr_array_add(self->surfaces, surf);
    } else {
        for (guint i = 0; i < n_monitors; i++) {
            GdkMonitor *mon = g_list_model_get_item(monitors, i);
            ScreensaverSurface *surf = create_surface_for_monitor(self, mon, i == 0);
            g_ptr_array_add(self->surfaces, surf);
            if (mon)
                g_object_unref(mon);
        }
    }

    update_screensaver_labels(self, TRUE);

    for (guint i = 0; i < self->surfaces->len; i++) {
        ScreensaverSurface *surf = g_ptr_array_index(self->surfaces, i);
        if (surf && surf->window)
            gtk_window_present(GTK_WINDOW(surf->window));
    }

    screensaver_schedule_timer(self);

    if (self->app) {
        shell_app_set_screensaver_active(self->app, TRUE);
    }
}

void
shell_screensaver_stop(ShellScreensaver *self, gboolean wake_dpms)
{
    if (!self || !self->is_active)
        return;

    self->is_active = FALSE;
    if (wake_dpms)
        self->dpms_off = FALSE;

    if (self->monitors) {
        g_clear_signal_handler(&self->monitors_changed_id, self->monitors);
        g_clear_object(&self->monitors);
    }

    screensaver_stop_timer(self);

    if (self->surfaces && self->surfaces->len > 0) {
        g_ptr_array_remove_range(self->surfaces, 0, self->surfaces->len);
    }

    if (wake_dpms)
        shell_screensaver_set_dpms(TRUE);

    if (self->app) {
        if (wake_dpms)
            shell_app_set_dpms_off(self->app, FALSE);
        shell_app_set_screensaver_active(self->app, FALSE);
    }
}

gboolean
shell_screensaver_is_active(ShellScreensaver *self)
{
    return self ? self->is_active : FALSE;
}

void
shell_screensaver_destroy(ShellScreensaver *self)
{
    if (!self)
        return;

    self->app = NULL;
    shell_screensaver_stop(self, FALSE);
    if (self->monitors) {
        g_clear_signal_handler(&self->monitors_changed_id, self->monitors);
        g_clear_object(&self->monitors);
    }
    if (self->surfaces) {
        g_ptr_array_free(self->surfaces, TRUE);
        self->surfaces = NULL;
    }
    g_free(self);
}
