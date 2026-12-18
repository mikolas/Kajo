#define _GNU_SOURCE
#include "session_lock.h"
#include "auth_ui_helpers.h"
#include "pam_auth.h"
#include "screensaver.h"
#include "../shell.h"
#include "../config.h"
#include "../common/clock_util.h"
#include "../compositor/compositor.h"
#include "../compositor/kajo_comp_ipc.h"
#include "../launcher/launcher_surface.h"

#include <gtk4-session-lock.h>
#include <gio/gio.h>
#include <gio/gunixfdlist.h>
#include <math.h>
#include <pwd.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    ShellSessionLock *owner;
    GtkWidget        *window;
    GtkWidget        *clock_label;
    GtkWidget        *date_label;
    GtkWidget        *password_entry;
    GtkWidget        *submit_btn;
    GtkWidget        *status_label;
    gboolean          has_initial_motion;
    double            initial_x;
    double            initial_y;
} LockMonitorSurface;

typedef struct {
    ShellSessionLock *owner;
    guint64           lock_gen;
} PamAuthCallCtx;

struct _ShellSessionLock {
    ShellApp               *app;
    GtkSessionLockInstance *lock_instance;
    GPtrArray              *surfaces;         /* Array of LockMonitorSurface* */
    guint                   clock_timer_id;
    gboolean                is_locked;
    gboolean                lock_confirmed;
    gboolean                lock_surface_committed;
    gboolean                dpms_off;
    gint64                  dpms_off_us;
    gboolean                auth_in_progress;
    guint64                 lock_gen;
    GCancellable           *cancellable;        /* PAM auth cancellable (reset per lock/unlock) */
    GCancellable           *logind_cancellable; /* Lifetime cancellable for D-Bus / IPC */

    GDBusConnection        *system_bus;
    gchar                  *session_object_path;
    guint                   sleep_sub_id;
    guint                   lock_sub_id;
    guint                   unlock_sub_id;

    int                     sleep_inhibit_fd;
    gboolean                sleep_inhibit_in_flight;
    gboolean                pending_sleep_release;
    guint                   sleep_release_timeout_id;
};

static void acquire_sleep_inhibitor_async(ShellSessionLock *self);
static void release_sleep_inhibitor(ShellSessionLock *self);
static void maybe_release_sleep_inhibitor(ShellSessionLock *self);
static void check_compositor_lock_state_async(ShellSessionLock *self);

static gboolean
should_hold_sleep_inhibitor(ShellSessionLock *self)
{
    if (!self)
        return FALSE;
    const KajoShellCfg *cfg = self->app ? shell_app_get_config(self->app) : NULL;
    return !cfg || cfg->lock_on_suspend;
}

static gboolean
is_valid_exact_session_path(const gchar *path)
{
    return path &&
           g_str_has_prefix(path, "/org/freedesktop/login1/session/") &&
           g_strcmp0(path, "/org/freedesktop/login1/session/auto") != 0;
}

static void
reset_pam_auth_state(ShellSessionLock *self)
{
    if (!self)
        return;
    self->lock_gen++;
    self->auth_in_progress = FALSE;
    if (self->cancellable) {
        g_cancellable_cancel(self->cancellable);
        g_object_unref(self->cancellable);
    }
    self->cancellable = g_cancellable_new();
}

static void
prune_dead_surfaces(ShellSessionLock *self)
{
    if (!self || !self->surfaces)
        return;
    for (guint i = self->surfaces->len; i > 0; i--) {
        LockMonitorSurface *surf = g_ptr_array_index(self->surfaces, i - 1);
        if (!surf || !surf->window)
            g_ptr_array_remove_index(self->surfaces, i - 1);
    }
}

static void
on_lock_window_destroy(GtkWidget *widget, gpointer user_data)
{
    LockMonitorSurface *surf = user_data;
    if (!surf || surf->window != widget)
        return;

    ShellSessionLock *owner = surf->owner;
    surf->window = NULL;
    surf->clock_label = NULL;
    surf->date_label = NULL;
    surf->password_entry = NULL;
    surf->submit_btn = NULL;
    surf->status_label = NULL;

    if (owner && owner->surfaces) {
        g_ptr_array_remove(owner->surfaces, surf);
    }
}

static void
lock_monitor_surface_free(gpointer data)
{
    LockMonitorSurface *surf = data;
    if (!surf)
        return;
    if (surf->window) {
        g_signal_handlers_disconnect_by_func(surf->window, on_lock_window_destroy, surf);
        gtk_window_destroy(GTK_WINDOW(surf->window));
        surf->window = NULL;
    }
    g_free(surf);
}

static void
on_set_locked_hint_done(GObject      *source,
                        GAsyncResult *res,
                        gpointer      user_data G_GNUC_UNUSED)
{
    g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, &err);
    (void)reply;
    if (err && !g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        g_warning("session-lock: login1.Session.SetLockedHint failed: %s", err->message);
    }
}

static void
set_logind_locked_hint(ShellSessionLock *self, gboolean locked)
{
    if (!self || !self->system_bus || !is_valid_exact_session_path(self->session_object_path))
        return;

    g_dbus_connection_call(
        self->system_bus,
        "org.freedesktop.login1",
        self->session_object_path,
        "org.freedesktop.login1.Session",
        "SetLockedHint",
        g_variant_new("(b)", locked),
        NULL,
        G_DBUS_CALL_FLAGS_NONE,
        5000,
        self->logind_cancellable,
        on_set_locked_hint_done,
        NULL);
}

static void
update_lock_clocks(ShellSessionLock *self)
{
    if (!self || !self->surfaces)
        return;

    g_autoptr(GDateTime) now = g_date_time_new_now_local();
    if (!now)
        return;

    g_autofree gchar *time_str = g_date_time_format(now, "%H : %M");
    g_autofree gchar *raw_date = g_date_time_format(now, "%A, %B %-d");
    g_autofree gchar *date_str = raw_date ? g_utf8_strup(raw_date, -1) : g_strdup("");

    for (guint i = 0; i < self->surfaces->len; i++) {
        LockMonitorSurface *surf = g_ptr_array_index(self->surfaces, i);
        if (!surf || !surf->window)
            continue;
        if (surf->clock_label && time_str)
            gtk_label_set_text(GTK_LABEL(surf->clock_label), time_str);
        if (surf->date_label && date_str)
            gtk_label_set_text(GTK_LABEL(surf->date_label), date_str);
    }
}

static void
lock_stop_clock_timer(ShellSessionLock *self)
{
    if (self && self->clock_timer_id > 0) {
        g_source_remove(self->clock_timer_id);
        self->clock_timer_id = 0;
    }
}

static gboolean on_lock_clock_tick(gpointer user_data);

static void
lock_schedule_clock_timer(ShellSessionLock *self)
{
    if (!self)
        return;

    lock_stop_clock_timer(self);
    if (!self->is_locked || self->dpms_off)
        return;

    self->clock_timer_id = g_timeout_add(kajo_ms_until_next_minute(), on_lock_clock_tick, self);
}

static gboolean
on_lock_clock_tick(gpointer user_data)
{
    ShellSessionLock *self = user_data;
    if (!self)
        return G_SOURCE_REMOVE;

    self->clock_timer_id = 0;
    if (!self->is_locked || self->dpms_off)
        return G_SOURCE_REMOVE;

    update_lock_clocks(self);
    lock_schedule_clock_timer(self);
    return G_SOURCE_REMOVE;
}

void
shell_session_lock_set_dpms_off(ShellSessionLock *self, gboolean dpms_off)
{
    if (!self)
        return;

    dpms_off = !!dpms_off;
    if (dpms_off && !self->dpms_off)
        self->dpms_off_us = g_get_monotonic_time();
    self->dpms_off = dpms_off;

    if (!self->is_locked) {
        lock_stop_clock_timer(self);
        return;
    }

    if (dpms_off) {
        lock_stop_clock_timer(self);
    } else {
        update_lock_clocks(self);
        lock_schedule_clock_timer(self);
    }
}

static void
apply_surface_auth_state(LockMonitorSurface *surf,
                         gboolean            busy,
                         const gchar        *status_msg,
                         gboolean            is_error,
                         gboolean            clear_entries)
{
    if (!surf || !surf->window)
        return;

    if (surf->password_entry) {
        kajo_auth_reset_password_entry(surf->password_entry, clear_entries);
        gtk_widget_set_sensitive(surf->password_entry, !busy);
    }

    if (surf->submit_btn) {
        gtk_widget_set_sensitive(surf->submit_btn, !busy);
        gtk_button_set_label(GTK_BUTTON(surf->submit_btn), busy ? "⋯" : "→");
    }

    if (surf->status_label) {
        gtk_label_set_text(GTK_LABEL(surf->status_label),
                           status_msg ? status_msg : "Press Enter to unlock  •  Esc to clear");
        if (is_error) {
            gtk_widget_add_css_class(surf->status_label, "error");
            gtk_widget_remove_css_class(surf->status_label, "verifying");
        } else if (busy) {
            gtk_widget_add_css_class(surf->status_label, "verifying");
            gtk_widget_remove_css_class(surf->status_label, "error");
        } else {
            gtk_widget_remove_css_class(surf->status_label, "error");
            gtk_widget_remove_css_class(surf->status_label, "verifying");
        }
    }
}

static void
set_surfaces_auth_state(ShellSessionLock *self,
                        gboolean          busy,
                        const gchar      *status_msg,
                        gboolean          is_error,
                        gboolean          clear_entries)
{
    if (!self || !self->surfaces)
        return;

    for (guint i = 0; i < self->surfaces->len; i++) {
        LockMonitorSurface *surf = g_ptr_array_index(self->surfaces, i);
        apply_surface_auth_state(surf, busy, status_msg, is_error, clear_entries);
    }
}

static void
on_pam_auth_complete(GObject      *source_object G_GNUC_UNUSED,
                     GAsyncResult *res,
                     gpointer      user_data)
{
    g_autofree PamAuthCallCtx *ctx = user_data;
    g_autoptr(GError) error = NULL;
    gboolean ok = shell_pam_authenticate_finish(res, &error);

    if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        return;

    ShellSessionLock *self = ctx ? ctx->owner : NULL;
    if (!self || !self->is_locked || ctx->lock_gen != self->lock_gen)
        return;

    self->auth_in_progress = FALSE;

    if (ok) {
        set_surfaces_auth_state(self, FALSE, "Unlocked", FALSE, TRUE);
        shell_session_lock_unlock(self);
    } else {
        const gchar *err_msg = (error && error->message)
            ? error->message
            : "⚠ Authentication failed — try again";
        g_autofree gchar *formatted = g_str_has_prefix(err_msg, "⚠")
            ? g_strdup(err_msg)
            : g_strdup_printf("⚠ %s", err_msg);

        set_surfaces_auth_state(self, FALSE, formatted, TRUE, TRUE);

        /* Re-focus password entry on the first live surface */
        prune_dead_surfaces(self);
        if (self->surfaces) {
            for (guint i = 0; i < self->surfaces->len; i++) {
                LockMonitorSurface *live = g_ptr_array_index(self->surfaces, i);
                if (live && live->window && live->password_entry) {
                    gtk_widget_grab_focus(live->password_entry);
                    break;
                }
            }
        }
    }
}

static void
submit_password_from_surface(LockMonitorSurface *surf)
{
    if (!surf || !surf->owner || !surf->password_entry)
        return;

    ShellSessionLock *self = surf->owner;
    if (self->auth_in_progress || !self->is_locked)
        return;

    const gchar *pw = gtk_editable_get_text(GTK_EDITABLE(surf->password_entry));
    if (!pw || pw[0] == '\0') {
        set_surfaces_auth_state(self, FALSE, "⚠ Please enter your password", TRUE, FALSE);
        gtk_widget_grab_focus(surf->password_entry);
        return;
    }

    self->auth_in_progress = TRUE;
    gsize pw_len = strlen(pw);
    gchar *pw_copy = g_strdup(pw);
    set_surfaces_auth_state(self, TRUE, "⟳ Verifying credentials...", FALSE, TRUE);

    PamAuthCallCtx *ctx = g_new0(PamAuthCallCtx, 1);
    ctx->owner = self;
    ctx->lock_gen = self->lock_gen;

    shell_pam_authenticate_async(pw_copy, self->cancellable, on_pam_auth_complete, ctx);
    explicit_bzero(pw_copy, pw_len);
    g_free(pw_copy);
}

static void
on_password_entry_activate(GtkWidget *entry G_GNUC_UNUSED, gpointer user_data)
{
    LockMonitorSurface *surf = user_data;
    submit_password_from_surface(surf);
}

static void
on_submit_btn_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    LockMonitorSurface *surf = user_data;
    submit_password_from_surface(surf);
}

static void
focus_password_entry_preserve_cursor(LockMonitorSurface *surf)
{
    if (!surf)
        return;
    kajo_auth_focus_password_entry(surf->window, surf->password_entry);
}

static void
wake_dpms_from_lock_input(ShellSessionLock *self, gboolean debounce)
{
    if (!self)
        return;

    gboolean is_off = self->dpms_off || (self->app && shell_app_is_dpms_off(self->app));
    if (!is_off)
        return;

    if (debounce && (g_get_monotonic_time() - self->dpms_off_us) < 250000)
        return;

    shell_screensaver_set_dpms(TRUE);
    self->dpms_off = FALSE;
    if (self->app) {
        shell_app_set_dpms_off(self->app, FALSE);
    } else {
        update_lock_clocks(self);
        lock_schedule_clock_timer(self);
    }
}

static gboolean
on_lock_key_pressed(GtkEventControllerKey *controller G_GNUC_UNUSED,
                    guint                  keyval,
                    guint                  keycode G_GNUC_UNUSED,
                    GdkModifierType        state G_GNUC_UNUSED,
                    gpointer               user_data)
{
    LockMonitorSurface *surf = user_data;
    if (!surf || !surf->owner)
        return FALSE;

    wake_dpms_from_lock_input(surf->owner, FALSE);

    if (keyval == GDK_KEY_Escape) {
        if (surf->password_entry && !surf->owner->auth_in_progress) {
            set_surfaces_auth_state(surf->owner, FALSE, NULL, FALSE, TRUE);
            focus_password_entry_preserve_cursor(surf);
        }
        return TRUE;
    }

    focus_password_entry_preserve_cursor(surf);
    return FALSE;
}

static void
on_lock_pointer_pressed(GtkGestureClick *gesture G_GNUC_UNUSED,
                        gint             n_press G_GNUC_UNUSED,
                        double           x G_GNUC_UNUSED,
                        double           y G_GNUC_UNUSED,
                        gpointer         user_data)
{
    LockMonitorSurface *surf = user_data;
    if (!surf || !surf->owner)
        return;
    wake_dpms_from_lock_input(surf->owner, TRUE);
}

static void
on_lock_pointer_motion(GtkEventControllerMotion *controller G_GNUC_UNUSED,
                       double                    x,
                       double                    y,
                       gpointer                  user_data)
{
    LockMonitorSurface *surf = user_data;
    if (!surf || !surf->owner)
        return;

    gboolean is_off = surf->owner->dpms_off ||
                      (surf->owner->app && shell_app_is_dpms_off(surf->owner->app));
    if (!is_off) {
        surf->has_initial_motion = FALSE;
        return;
    }

    if ((g_get_monotonic_time() - surf->owner->dpms_off_us) < 250000) {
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
        surf->has_initial_motion = FALSE;
        wake_dpms_from_lock_input(surf->owner, TRUE);
    }
}

static void
on_screen_off_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    ShellSessionLock *self = user_data;
    if (self) {
        self->dpms_off_us = g_get_monotonic_time();
        self->dpms_off = TRUE;
    }
    shell_screensaver_set_dpms(FALSE);
    if (self && self->app) {
        shell_app_set_dpms_off(self->app, TRUE);
    }
}

static void
on_lock_suspend_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    ShellSessionLock *self = user_data;
    if (!self || !self->system_bus)
        return;

    kajo_auth_call_logind_power(self->system_bus, "Suspend");
}

static void
on_lock_window_mapped(GtkWidget *widget G_GNUC_UNUSED, gpointer user_data)
{
    LockMonitorSurface *surf = user_data;
    if (!surf || !surf->owner)
        return;

    if (surf->password_entry && !surf->owner->auth_in_progress) {
        gtk_widget_grab_focus(surf->password_entry);
    }

    surf->owner->lock_surface_committed = TRUE;
    GdkDisplay *display = gdk_display_get_default();
    if (display)
        gdk_display_flush(display);
    maybe_release_sleep_inhibitor(surf->owner);
}

static void
on_lock_monitor(GtkSessionLockInstance *instance,
                GdkMonitor             *monitor,
                gpointer                user_data)
{
    ShellSessionLock *self = user_data;
    if (!self || !monitor)
        return;

    prune_dead_surfaces(self);

    LockMonitorSurface *surf = g_new0(LockMonitorSurface, 1);
    surf->owner = self;

    GtkWidget *win = gtk_window_new();
    surf->window = win;
    gtk_window_set_title(GTK_WINDOW(win), "Kajo Session Lock");
    gtk_widget_add_css_class(win, "shell-lock-window");
    g_signal_connect(win, "destroy", G_CALLBACK(on_lock_window_destroy), surf);
    g_signal_connect(win, "map", G_CALLBACK(on_lock_window_mapped), surf);

    GtkWidget *root_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_hexpand(root_box, TRUE);
    gtk_widget_set_vexpand(root_box, TRUE);

    /* Center Column */
    GtkWidget *center_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 18);
    gtk_widget_set_hexpand(center_box, TRUE);
    gtk_widget_set_vexpand(center_box, TRUE);
    gtk_widget_set_halign(center_box, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(center_box, GTK_ALIGN_CENTER);

    /* Hero Clock & Date */
    gtk_box_append(GTK_BOX(center_box),
                   kajo_auth_build_hero_clock(12, &surf->clock_label, &surf->date_label));

    /* Metro Lock Card */
    GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
    gtk_widget_add_css_class(card, "lock-card");
    gtk_widget_set_size_request(card, 380, -1);
    gtk_widget_set_halign(card, GTK_ALIGN_CENTER);

    /* User Avatar Badge */
    gtk_box_append(GTK_BOX(card), kajo_auth_build_avatar_badge());

    /* Username & Status Badge */
    const gchar *username = g_get_user_name();
    struct passwd *pw = getpwuid(getuid());
    if (pw && pw->pw_name && pw->pw_name[0] != '\0')
        username = pw->pw_name;

    GtkWidget *user_lbl = gtk_label_new(username ? username : "user");
    gtk_widget_add_css_class(user_lbl, "lock-username-label");
    gtk_widget_set_halign(user_lbl, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(card), user_lbl);

    GtkWidget *badge_lbl = gtk_label_new("[ SESSION LOCKED ]");
    gtk_widget_add_css_class(badge_lbl, "lock-badge-label");
    gtk_widget_set_halign(badge_lbl, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(card), badge_lbl);

    /* Password Entry + Submit Row */
    GtkWidget *input_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_margin_top(input_row, 6);

    surf->password_entry = gtk_password_entry_new();
    gtk_password_entry_set_show_peek_icon(GTK_PASSWORD_ENTRY(surf->password_entry), TRUE);
    g_object_set(surf->password_entry, "placeholder-text", "Enter password...", NULL);
    gtk_widget_add_css_class(surf->password_entry, "lock-password-entry");
    gtk_widget_set_hexpand(surf->password_entry, TRUE);
    g_signal_connect(surf->password_entry, "activate", G_CALLBACK(on_password_entry_activate), surf);

    surf->submit_btn = gtk_button_new_with_label("→");
    gtk_widget_add_css_class(surf->submit_btn, "lock-submit-btn");
    gtk_widget_set_focus_on_click(surf->submit_btn, FALSE);
    g_signal_connect(surf->submit_btn, "clicked", G_CALLBACK(on_submit_btn_clicked), surf);

    gtk_box_append(GTK_BOX(input_row), surf->password_entry);
    gtk_box_append(GTK_BOX(input_row), surf->submit_btn);
    gtk_box_append(GTK_BOX(card), input_row);

    /* Status / Error Label */
    surf->status_label = gtk_label_new("Press Enter to unlock  •  Esc to clear");
    gtk_widget_add_css_class(surf->status_label, "lock-status-label");
    gtk_widget_set_halign(surf->status_label, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(card), surf->status_label);

    gtk_box_append(GTK_BOX(center_box), card);
    gtk_box_append(GTK_BOX(root_box), center_box);

    /* Bottom Footer Actions */
    GtkWidget *footer_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_add_css_class(footer_bar, "lock-footer-bar");
    gtk_widget_set_halign(footer_bar, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_bottom(footer_bar, 32);

    GtkWidget *btn_screen_off = gtk_button_new_with_label("[ 🌙 SCREEN OFF ]");
    gtk_widget_add_css_class(btn_screen_off, "lock-action-btn");
    gtk_widget_set_focus_on_click(btn_screen_off, FALSE);
    g_signal_connect(btn_screen_off, "clicked", G_CALLBACK(on_screen_off_clicked), self);

    GtkWidget *btn_suspend = gtk_button_new_with_label("[ ⏻ SUSPEND ]");
    gtk_widget_add_css_class(btn_suspend, "lock-action-btn");
    gtk_widget_set_focus_on_click(btn_suspend, FALSE);
    g_signal_connect(btn_suspend, "clicked", G_CALLBACK(on_lock_suspend_clicked), self);

    gtk_box_append(GTK_BOX(footer_bar), btn_screen_off);
    gtk_box_append(GTK_BOX(footer_bar), btn_suspend);
    gtk_box_append(GTK_BOX(root_box), footer_bar);

    gtk_window_set_child(GTK_WINDOW(win), root_box);

    GtkEventController *key_ctrl = gtk_event_controller_key_new();
    g_signal_connect(key_ctrl, "key-pressed", G_CALLBACK(on_lock_key_pressed), surf);
    gtk_widget_add_controller(win, key_ctrl);

    GtkGesture *click_ctrl = gtk_gesture_click_new();
    gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(click_ctrl), GTK_PHASE_CAPTURE);
    g_signal_connect(click_ctrl, "pressed", G_CALLBACK(on_lock_pointer_pressed), surf);
    gtk_widget_add_controller(win, GTK_EVENT_CONTROLLER(click_ctrl));

    GtkEventController *motion_ctrl = gtk_event_controller_motion_new();
    g_signal_connect(motion_ctrl, "motion", G_CALLBACK(on_lock_pointer_motion), surf);
    gtk_widget_add_controller(win, motion_ctrl);

    g_ptr_array_add(self->surfaces, surf);
    update_lock_clocks(self);

    /* Sync busy state onto hotplugged monitor surfaces during active auth */
    if (self->auth_in_progress) {
        apply_surface_auth_state(surf, TRUE, "⟳ Verifying credentials...", FALSE, TRUE);
    }

    /* Must be called with an unrealized GtkWindow; gtk4-session-lock presents it */
    gtk_session_lock_instance_assign_window_to_monitor(instance, GTK_WINDOW(win), monitor);
}

static void
on_session_locked(GtkSessionLockInstance *instance G_GNUC_UNUSED,
                  gpointer                user_data)
{
    ShellSessionLock *self = user_data;
    if (!self)
        return;

    self->is_locked = TRUE;
    self->lock_confirmed = TRUE;
    self->dpms_off = self->app ? shell_app_is_dpms_off(self->app) : FALSE;
    set_logind_locked_hint(self, TRUE);
    update_lock_clocks(self);
    lock_schedule_clock_timer(self);

    if (self->app) {
        shell_app_set_session_locked(self->app, TRUE);
    }

    maybe_release_sleep_inhibitor(self);
}

static void
on_session_lock_failed(GtkSessionLockInstance *instance G_GNUC_UNUSED,
                       gpointer                user_data)
{
    ShellSessionLock *self = user_data;
    if (!self)
        return;

    g_warning("session-lock: failed to acquire ext-session-lock-v1 lock");
    self->is_locked = FALSE;
    self->lock_confirmed = FALSE;
    self->lock_surface_committed = FALSE;
    reset_pam_auth_state(self);
    lock_stop_clock_timer(self);
    release_sleep_inhibitor(self);

    if (self->surfaces && self->surfaces->len > 0) {
        g_ptr_array_remove_range(self->surfaces, 0, self->surfaces->len);
    }

    if (self->app) {
        shell_app_set_session_locked(self->app, FALSE);
    }
}

static void
on_session_unlocked(GtkSessionLockInstance *instance G_GNUC_UNUSED,
                    gpointer                user_data)
{
    ShellSessionLock *self = user_data;
    if (!self)
        return;

    self->is_locked = FALSE;
    self->lock_confirmed = FALSE;
    self->lock_surface_committed = FALSE;
    self->dpms_off = FALSE;
    reset_pam_auth_state(self);
    set_logind_locked_hint(self, FALSE);
    shell_screensaver_set_dpms(TRUE);
    lock_stop_clock_timer(self);

    if (self->surfaces && self->surfaces->len > 0) {
        g_ptr_array_remove_range(self->surfaces, 0, self->surfaces->len);
    }

    if (self->app) {
        shell_app_set_dpms_off(self->app, FALSE);
        shell_app_set_session_locked(self->app, FALSE);
    }
}

/* --- systemd-logind sleep delay inhibitor --- */

static gboolean
on_sleep_release_timeout(gpointer user_data)
{
    ShellSessionLock *self = user_data;
    if (!self)
        return G_SOURCE_REMOVE;

    self->sleep_release_timeout_id = 0;
    if (self->pending_sleep_release) {
        g_warning("session-lock: sleep delay inhibitor safety timeout reached; releasing lock");
        release_sleep_inhibitor(self);
    }
    return G_SOURCE_REMOVE;
}

static void
release_sleep_inhibitor(ShellSessionLock *self)
{
    if (!self)
        return;

    if (self->sleep_release_timeout_id > 0) {
        g_source_remove(self->sleep_release_timeout_id);
        self->sleep_release_timeout_id = 0;
    }
    self->pending_sleep_release = FALSE;

    if (self->sleep_inhibit_fd >= 0) {
        close(self->sleep_inhibit_fd);
        self->sleep_inhibit_fd = -1;
    }
}

static void
maybe_release_sleep_inhibitor(ShellSessionLock *self)
{
    if (!self || !self->pending_sleep_release)
        return;

    if (!self->lock_confirmed)
        return;

    /* Release once at least one lock surface has mapped & flushed, or if no
     * monitors exist (e.g. DPMS-off/headless where compositor already committed
     * the lock backdrop before sending locked). */
    gboolean has_live_surfaces = FALSE;
    if (self->surfaces) {
        for (guint i = 0; i < self->surfaces->len; i++) {
            LockMonitorSurface *surf = g_ptr_array_index(self->surfaces, i);
            if (surf && surf->window) {
                has_live_surfaces = TRUE;
                break;
            }
        }
    }

    if (self->lock_surface_committed || !has_live_surfaces) {
        release_sleep_inhibitor(self);
    }
}

static void
on_sleep_inhibit_ready(GObject      *source,
                       GAsyncResult *res,
                       gpointer      user_data)
{
    g_autoptr(GError) err = NULL;
    g_autoptr(GUnixFDList) fd_list = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_with_unix_fd_list_finish(
        G_DBUS_CONNECTION(source), &fd_list, res, &err);

    int fd = -1;
    if (reply && fd_list) {
        gint32 fd_index = -1;
        g_variant_get(reply, "(h)", &fd_index);
        if (fd_index >= 0)
            fd = g_unix_fd_list_get(fd_list, fd_index, NULL);
    }

    if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        if (fd >= 0)
            close(fd);
        return;
    }

    ShellSessionLock *self = user_data;
    if (!self) {
        if (fd >= 0)
            close(fd);
        return;
    }

    self->sleep_inhibit_in_flight = FALSE;
    if (err) {
        g_warning("session-lock: failed to acquire logind sleep delay inhibitor: %s", err->message);
        if (fd >= 0)
            close(fd);
        return;
    }

    if (fd < 0)
        return;

    if (!should_hold_sleep_inhibitor(self) || self->pending_sleep_release || self->sleep_inhibit_fd >= 0) {
        close(fd);
        return;
    }

    self->sleep_inhibit_fd = fd;
}

static void
acquire_sleep_inhibitor_async(ShellSessionLock *self)
{
    if (!self || !self->system_bus ||
        self->sleep_inhibit_fd >= 0 || self->sleep_inhibit_in_flight ||
        !should_hold_sleep_inhibitor(self)) {
        return;
    }

    self->sleep_inhibit_in_flight = TRUE;
    g_dbus_connection_call_with_unix_fd_list(
        self->system_bus,
        "org.freedesktop.login1",
        "/org/freedesktop/login1",
        "org.freedesktop.login1.Manager",
        "Inhibit",
        g_variant_new("(ssss)",
                      "sleep",
                      "kajo",
                      "Lock screen before suspend",
                      "delay"),
        G_VARIANT_TYPE("(h)"),
        G_DBUS_CALL_FLAGS_NONE,
        5000,
        NULL,
        self->logind_cancellable,
        on_sleep_inhibit_ready,
        self);
}

static void
on_logind_prepare_for_sleep(GDBusConnection *connection G_GNUC_UNUSED,
                            const gchar     *sender_name G_GNUC_UNUSED,
                            const gchar     *object_path G_GNUC_UNUSED,
                            const gchar     *interface_name G_GNUC_UNUSED,
                            const gchar     *signal_name G_GNUC_UNUSED,
                            GVariant        *parameters,
                            gpointer         user_data)
{
    ShellSessionLock *self = user_data;
    if (!self || !parameters)
        return;

    gboolean going_to_sleep = FALSE;
    g_variant_get(parameters, "(b)", &going_to_sleep);

    if (going_to_sleep) {
        if (should_hold_sleep_inhibitor(self)) {
            if (self->is_locked && self->lock_confirmed) {
                /* Already locked & confirmed — release delay FD immediately */
                release_sleep_inhibitor(self);
            } else {
                self->pending_sleep_release = TRUE;
                if (self->sleep_release_timeout_id == 0) {
                    self->sleep_release_timeout_id =
                        g_timeout_add_seconds(2, on_sleep_release_timeout, self);
                }
                shell_session_lock_activate(self);
                if (!self->is_locked) {
                    /* Immediate lock start failure — do not block suspend */
                    release_sleep_inhibitor(self);
                } else {
                    maybe_release_sleep_inhibitor(self);
                }
            }
        } else {
            release_sleep_inhibitor(self);
        }
    } else {
        release_sleep_inhibitor(self);
        acquire_sleep_inhibitor_async(self);
        shell_screensaver_set_dpms(TRUE);
        if (self->app) {
            shell_app_notify_system_wake(self->app);
        } else if (self->is_locked) {
            shell_session_lock_set_dpms_off(self, FALSE);
        }
    }
}

static void
on_logind_session_lock_signal(GDBusConnection *connection G_GNUC_UNUSED,
                              const gchar     *sender_name G_GNUC_UNUSED,
                              const gchar     *object_path G_GNUC_UNUSED,
                              const gchar     *interface_name G_GNUC_UNUSED,
                              const gchar     *signal_name,
                              GVariant        *parameters G_GNUC_UNUSED,
                              gpointer         user_data)
{
    ShellSessionLock *self = user_data;
    if (!self || !signal_name)
        return;

    if (g_strcmp0(signal_name, "Lock") == 0) {
        shell_session_lock_activate(self);
    } else if (g_strcmp0(signal_name, "Unlock") == 0) {
        shell_session_lock_unlock(self);
    }
}

/* --- Async logind session resolution --- */

static void
subscribe_session_lock_signals(ShellSessionLock *self, const gchar *obj_path)
{
    if (!self || !self->system_bus)
        return;

    if (!is_valid_exact_session_path(obj_path)) {
        g_warning("session-lock: could not resolve exact login1 session path; "
                  "skipping Session.Lock/Unlock subscription to prevent wildcard bypass");
        return;
    }

    if (self->lock_sub_id > 0) {
        g_dbus_connection_signal_unsubscribe(self->system_bus, self->lock_sub_id);
        self->lock_sub_id = 0;
    }
    if (self->unlock_sub_id > 0) {
        g_dbus_connection_signal_unsubscribe(self->system_bus, self->unlock_sub_id);
        self->unlock_sub_id = 0;
    }

    g_free(self->session_object_path);
    self->session_object_path = g_strdup(obj_path);

    self->lock_sub_id = g_dbus_connection_signal_subscribe(
        self->system_bus,
        "org.freedesktop.login1",
        "org.freedesktop.login1.Session",
        "Lock",
        self->session_object_path,
        NULL,
        G_DBUS_SIGNAL_FLAGS_NONE,
        on_logind_session_lock_signal,
        self,
        NULL);

    self->unlock_sub_id = g_dbus_connection_signal_subscribe(
        self->system_bus,
        "org.freedesktop.login1",
        "org.freedesktop.login1.Session",
        "Unlock",
        self->session_object_path,
        NULL,
        G_DBUS_SIGNAL_FLAGS_NONE,
        on_logind_session_lock_signal,
        self,
        NULL);

    if (self->is_locked) {
        set_logind_locked_hint(self, TRUE);
    }
}

static void
on_resolve_user_display_ready(GObject      *source,
                              GAsyncResult *res,
                              gpointer      user_data)
{
    g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, &err);
    if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        return;

    ShellSessionLock *self = user_data;
    if (!self)
        return;

    g_autofree gchar *resolved = NULL;
    if (reply) {
        g_autoptr(GVariant) inner = NULL;
        g_variant_get(reply, "(v)", &inner);
        if (inner && g_variant_is_of_type(inner, G_VARIANT_TYPE("(so)"))) {
            const gchar *sid = NULL;
            const gchar *obj_path = NULL;
            g_variant_get(inner, "(&s&o)", &sid, &obj_path);
            if (is_valid_exact_session_path(obj_path))
                resolved = g_strdup(obj_path);
        }
    }

    subscribe_session_lock_signals(self, resolved);
}

static void
resolve_session_via_user_display(ShellSessionLock *self)
{
    if (!self || !self->system_bus)
        return;

    g_dbus_connection_call(
        self->system_bus,
        "org.freedesktop.login1",
        "/org/freedesktop/login1/user/self",
        "org.freedesktop.DBus.Properties",
        "Get",
        g_variant_new("(ss)", "org.freedesktop.login1.User", "Display"),
        G_VARIANT_TYPE("(v)"),
        G_DBUS_CALL_FLAGS_NONE,
        3000,
        self->logind_cancellable,
        on_resolve_user_display_ready,
        self);
}

static void
on_resolve_session_by_pid_ready(GObject      *source,
                                GAsyncResult *res,
                                gpointer      user_data)
{
    g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, &err);
    if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        return;

    ShellSessionLock *self = user_data;
    if (!self)
        return;

    if (reply) {
        const gchar *obj_path = NULL;
        g_variant_get(reply, "(&o)", &obj_path);
        if (is_valid_exact_session_path(obj_path)) {
            subscribe_session_lock_signals(self, obj_path);
            return;
        }
    }

    resolve_session_via_user_display(self);
}

static void
resolve_session_via_pid(ShellSessionLock *self)
{
    if (!self || !self->system_bus)
        return;

    g_dbus_connection_call(
        self->system_bus,
        "org.freedesktop.login1",
        "/org/freedesktop/login1",
        "org.freedesktop.login1.Manager",
        "GetSessionByPID",
        g_variant_new("(u)", (guint32)getpid()),
        G_VARIANT_TYPE("(o)"),
        G_DBUS_CALL_FLAGS_NONE,
        3000,
        self->logind_cancellable,
        on_resolve_session_by_pid_ready,
        self);
}

static void
on_resolve_session_by_id_ready(GObject      *source,
                               GAsyncResult *res,
                               gpointer      user_data)
{
    g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, &err);
    if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        return;

    ShellSessionLock *self = user_data;
    if (!self)
        return;

    if (reply) {
        const gchar *obj_path = NULL;
        g_variant_get(reply, "(&o)", &obj_path);
        if (is_valid_exact_session_path(obj_path)) {
            subscribe_session_lock_signals(self, obj_path);
            return;
        }
    }

    resolve_session_via_pid(self);
}

static void
resolve_login1_session_async(ShellSessionLock *self)
{
    if (!self || !self->system_bus)
        return;

    const gchar *xdg_sid = g_getenv("XDG_SESSION_ID");
    if (xdg_sid && *xdg_sid) {
        g_dbus_connection_call(
            self->system_bus,
            "org.freedesktop.login1",
            "/org/freedesktop/login1",
            "org.freedesktop.login1.Manager",
            "GetSession",
            g_variant_new("(s)", xdg_sid),
            G_VARIANT_TYPE("(o)"),
            G_DBUS_CALL_FLAGS_NONE,
            3000,
            self->logind_cancellable,
            on_resolve_session_by_id_ready,
            self);
    } else {
        resolve_session_via_pid(self);
    }
}

static void
on_system_bus_ready(GObject      *source G_GNUC_UNUSED,
                    GAsyncResult *res,
                    gpointer      user_data)
{
    g_autoptr(GError) err = NULL;
    GDBusConnection *bus = g_bus_get_finish(res, &err);
    if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        if (bus)
            g_object_unref(bus);
        return;
    }

    ShellSessionLock *self = user_data;
    if (!self || !bus) {
        if (bus)
            g_object_unref(bus);
        return;
    }

    self->system_bus = bus;

    /* Subscribe to PrepareForSleep(b) */
    self->sleep_sub_id = g_dbus_connection_signal_subscribe(
        self->system_bus,
        "org.freedesktop.login1",
        "org.freedesktop.login1.Manager",
        "PrepareForSleep",
        "/org/freedesktop/login1",
        NULL,
        G_DBUS_SIGNAL_FLAGS_NONE,
        on_logind_prepare_for_sleep,
        self,
        NULL);

    resolve_login1_session_async(self);
    acquire_sleep_inhibitor_async(self);
}

static void
setup_logind_integration_async(ShellSessionLock *self)
{
    g_bus_get(G_BUS_TYPE_SYSTEM, self->logind_cancellable, on_system_bus_ready, self);
}

/* --- Compositor lock-state recovery on kajo restart --- */

static void
on_comp_lock_state_ready(GObject      *source G_GNUC_UNUSED,
                         GAsyncResult *res,
                         gpointer      user_data)
{
    g_autoptr(GError) err = NULL;
    gboolean locked = FALSE;
    gboolean ok = kajo_comp_ipc_get_lock_state_finish(res, &locked, &err);
    if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        return;

    ShellSessionLock *self = user_data;
    if (!self || !ok)
        return;

    if (locked && !self->is_locked) {
        g_message("session-lock: kajo-comp reports active fail-secure lock; recovering lock UI");
        shell_session_lock_activate(self);
    }
}

static void
check_compositor_lock_state_async(ShellSessionLock *self)
{
    if (!self || !self->lock_instance || self->is_locked || !kajo_comp_ipc_available())
        return;

    kajo_comp_ipc_get_lock_state_async(
        self->logind_cancellable, on_comp_lock_state_ready, self);
}

static void
on_compositor_connected(ShellCompositor *compositor G_GNUC_UNUSED, gpointer user_data)
{
    ShellSessionLock *self = user_data;
    check_compositor_lock_state_async(self);
}

ShellSessionLock *
shell_session_lock_new(ShellApp *app)
{
    ShellSessionLock *self = g_new0(ShellSessionLock, 1);
    self->app = app;
    self->surfaces = g_ptr_array_new_with_free_func(lock_monitor_surface_free);
    self->cancellable = g_cancellable_new();
    self->logind_cancellable = g_cancellable_new();
    self->is_locked = FALSE;
    self->auth_in_progress = FALSE;
    self->sleep_inhibit_fd = -1;

    if (gtk_session_lock_is_supported()) {
        self->lock_instance = gtk_session_lock_instance_new();
        g_signal_connect(self->lock_instance, "monitor", G_CALLBACK(on_lock_monitor), self);
        g_signal_connect(self->lock_instance, "locked", G_CALLBACK(on_session_locked), self);
        g_signal_connect(self->lock_instance, "failed", G_CALLBACK(on_session_lock_failed), self);
        g_signal_connect(self->lock_instance, "unlocked", G_CALLBACK(on_session_unlocked), self);
    } else {
        g_warning("session-lock: compositor does not support ext-session-lock-v1");
    }

    if (app && app->compositor) {
        shell_compositor_on_connected(app->compositor, on_compositor_connected, self);
    }

    setup_logind_integration_async(self);
    check_compositor_lock_state_async(self);
    return self;
}

void
shell_session_lock_reload_config(ShellSessionLock *self)
{
    if (!self)
        return;

    if (should_hold_sleep_inhibitor(self)) {
        if (!self->pending_sleep_release)
            acquire_sleep_inhibitor_async(self);
    } else if (!self->pending_sleep_release) {
        release_sleep_inhibitor(self);
    }
}

void
shell_session_lock_activate(ShellSessionLock *self)
{
    if (!self || !self->lock_instance)
        return;

    if (self->is_locked || gtk_session_lock_instance_is_locked(self->lock_instance))
        return;

    /* Dismiss screen saver overlay and launcher before locking without waking DPMS */
    if (self->app) {
        if (self->app->screensaver && shell_screensaver_is_active(self->app->screensaver)) {
            shell_screensaver_stop(self->app->screensaver, FALSE);
        }
        if (self->app->launcher) {
            shell_launcher_surface_hide(self->app->launcher);
        }
    }

    reset_pam_auth_state(self);
    self->is_locked = TRUE;
    self->lock_confirmed = FALSE;
    self->lock_surface_committed = FALSE;
    gtk_window_set_interactive_debugging(FALSE);

    if (!gtk_session_lock_instance_lock(self->lock_instance)) {
        self->is_locked = FALSE;
        g_warning("session-lock: immediate failure starting session lock");
    }
}

void
shell_session_lock_unlock(ShellSessionLock *self)
{
    if (!self || !self->lock_instance)
        return;

    reset_pam_auth_state(self);

    if (gtk_session_lock_instance_is_locked(self->lock_instance)) {
        gtk_session_lock_instance_unlock(self->lock_instance);
    }
    self->is_locked = FALSE;
    self->lock_confirmed = FALSE;
    self->lock_surface_committed = FALSE;
}

gboolean
shell_session_lock_is_locked(ShellSessionLock *self)
{
    if (!self || !self->lock_instance)
        return FALSE;
    return self->is_locked || gtk_session_lock_instance_is_locked(self->lock_instance);
}

void
shell_session_lock_destroy(ShellSessionLock *self)
{
    if (!self)
        return;

    if (self->app && self->app->compositor) {
        shell_compositor_remove_callbacks(self->app->compositor, self);
    }

    if (self->cancellable) {
        g_cancellable_cancel(self->cancellable);
        g_object_unref(self->cancellable);
        self->cancellable = NULL;
    }

    if (self->logind_cancellable) {
        g_cancellable_cancel(self->logind_cancellable);
        g_object_unref(self->logind_cancellable);
        self->logind_cancellable = NULL;
    }

    release_sleep_inhibitor(self);

    if (self->clock_timer_id > 0) {
        g_source_remove(self->clock_timer_id);
        self->clock_timer_id = 0;
    }

    if (self->system_bus) {
        if (self->sleep_sub_id > 0)
            g_dbus_connection_signal_unsubscribe(self->system_bus, self->sleep_sub_id);
        if (self->lock_sub_id > 0)
            g_dbus_connection_signal_unsubscribe(self->system_bus, self->lock_sub_id);
        if (self->unlock_sub_id > 0)
            g_dbus_connection_signal_unsubscribe(self->system_bus, self->unlock_sub_id);
        g_object_unref(self->system_bus);
        self->system_bus = NULL;
    }

    g_free(self->session_object_path);
    self->session_object_path = NULL;

    if (self->surfaces) {
        g_ptr_array_free(self->surfaces, TRUE);
        self->surfaces = NULL;
    }

    if (self->lock_instance) {
        g_signal_handlers_disconnect_by_data(self->lock_instance, self);
        g_object_unref(self->lock_instance);
        self->lock_instance = NULL;
    }

    g_free(self);
}
