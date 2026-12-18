#include "idle_manager.h"
#include "screensaver.h"
#include "session_lock.h"
#include "../shell.h"
#include "../config.h"

#include <gtk/gtk.h>
#include <gdk/wayland/gdkwayland.h>
#include <gio/gio.h>
#include <gio/gunixfdlist.h>
#include <wayland-client.h>
#include <unistd.h>
#include <string.h>

#include "ext-idle-notify-v1-client-protocol.h"

typedef struct {
    ShellIdleInhibitChangedFunc callback;
    gpointer                    user_data;
} InhibitListenerEntry;

struct _ShellIdleManager {
    ShellApp                        *app;
    struct wl_display               *wl_display;
    struct wl_registry              *wl_registry;
    struct wl_seat                  *wl_seat;
    struct ext_idle_notifier_v1     *idle_notifier;
    uint32_t                         idle_notifier_name;
    gboolean                         has_idle_notifier_name;

    struct ext_idle_notification_v1 *screensaver_notif;
    struct ext_idle_notification_v1 *dpms_notif;
    struct ext_idle_notification_v1 *lock_notif;

    gboolean                         is_inhibited;
    int                              logind_inhibit_fd;
    gboolean                         inhibit_in_flight;
    GDBusConnection                 *system_bus;
    GCancellable                    *cancellable;
    guint                            login1_watch_id;
    GPtrArray                       *listeners;
};

/* --- Wayland Idle Notification Callbacks --- */

static void
on_screensaver_idled(void                            *data,
                     struct ext_idle_notification_v1 *notification G_GNUC_UNUSED)
{
    ShellIdleManager *self = data;
    if (!self || self->is_inhibited || !self->app)
        return;

    /* Do not start screensaver overlay if session is already locked */
    if (self->app->session_lock && shell_session_lock_is_locked(self->app->session_lock))
        return;

    if (self->app->screensaver) {
        shell_screensaver_start(self->app->screensaver);
    }
}

static void
on_screensaver_resumed(void                            *data,
                       struct ext_idle_notification_v1 *notification G_GNUC_UNUSED)
{
    ShellIdleManager *self = data;
    if (!self || !self->app)
        return;

    if (self->app->screensaver && shell_screensaver_is_active(self->app->screensaver)) {
        shell_screensaver_stop(self->app->screensaver, TRUE);
    } else {
        shell_screensaver_set_dpms(TRUE);
        shell_app_set_dpms_off(self->app, FALSE);
    }
}

static const struct ext_idle_notification_v1_listener screensaver_notif_listener = {
    .idled   = on_screensaver_idled,
    .resumed = on_screensaver_resumed,
};

static void
on_dpms_idled(void                            *data,
              struct ext_idle_notification_v1 *notification G_GNUC_UNUSED)
{
    ShellIdleManager *self = data;
    if (!self || self->is_inhibited)
        return;

    shell_screensaver_set_dpms(FALSE);
    if (self->app) {
        shell_app_set_dpms_off(self->app, TRUE);
    }
}

static void
on_dpms_resumed(void                            *data,
                struct ext_idle_notification_v1 *notification G_GNUC_UNUSED)
{
    ShellIdleManager *self = data;
    shell_screensaver_set_dpms(TRUE);
    if (self && self->app) {
        shell_app_set_dpms_off(self->app, FALSE);
    }
}

static const struct ext_idle_notification_v1_listener dpms_notif_listener = {
    .idled   = on_dpms_idled,
    .resumed = on_dpms_resumed,
};

static void
on_lock_idled(void                            *data,
              struct ext_idle_notification_v1 *notification G_GNUC_UNUSED)
{
    ShellIdleManager *self = data;
    if (!self || self->is_inhibited || !self->app)
        return;

    if (self->app->session_lock) {
        shell_session_lock_activate(self->app->session_lock);
    }
}

static void
on_lock_resumed(void                            *data,
                struct ext_idle_notification_v1 *notification G_GNUC_UNUSED)
{
    ShellIdleManager *self = data;
    shell_screensaver_set_dpms(TRUE);
    if (self && self->app) {
        shell_app_set_dpms_off(self->app, FALSE);
    }
}

static const struct ext_idle_notification_v1_listener lock_notif_listener = {
    .idled   = on_lock_idled,
    .resumed = on_lock_resumed,
};

/* --- Notification Lifecycle --- */

static void
clear_idle_notifications(ShellIdleManager *self)
{
    if (!self)
        return;

    if (self->screensaver_notif) {
        ext_idle_notification_v1_destroy(self->screensaver_notif);
        self->screensaver_notif = NULL;
    }
    if (self->dpms_notif) {
        ext_idle_notification_v1_destroy(self->dpms_notif);
        self->dpms_notif = NULL;
    }
    if (self->lock_notif) {
        ext_idle_notification_v1_destroy(self->lock_notif);
        self->lock_notif = NULL;
    }
}

static uint32_t
idle_seconds_to_ms(gint sec)
{
    if (sec <= 0)
        return 0;
    guint64 ms = (guint64)sec * 1000ULL;
    return (ms > (guint64)UINT32_MAX) ? UINT32_MAX : (uint32_t)ms;
}

static void
setup_idle_notifications(ShellIdleManager *self)
{
    if (!self)
        return;

    clear_idle_notifications(self);

    if (self->is_inhibited || !self->idle_notifier || !self->wl_seat || !self->app)
        return;

    const KajoShellCfg *cfg = shell_app_get_config(self->app);
    if (!cfg)
        return;

    ShellScreensaverMode mode = cfg->screensaver_mode;
    gint ss_sec   = cfg->screensaver_timeout_sec;
    gint dpms_sec = cfg->dpms_timeout_sec;
    gint lock_sec = cfg->lock_timeout_sec;

    if (mode != SCREENSAVER_MODE_DISABLED && ss_sec > 0) {
        self->screensaver_notif = ext_idle_notifier_v1_get_idle_notification(
            self->idle_notifier, idle_seconds_to_ms(ss_sec), self->wl_seat);
        if (self->screensaver_notif) {
            ext_idle_notification_v1_add_listener(
                self->screensaver_notif, &screensaver_notif_listener, self);
        }
    }

    if (dpms_sec > 0) {
        self->dpms_notif = ext_idle_notifier_v1_get_idle_notification(
            self->idle_notifier, idle_seconds_to_ms(dpms_sec), self->wl_seat);
        if (self->dpms_notif) {
            ext_idle_notification_v1_add_listener(
                self->dpms_notif, &dpms_notif_listener, self);
        }
    }

    if (lock_sec > 0) {
        self->lock_notif = ext_idle_notifier_v1_get_idle_notification(
            self->idle_notifier, idle_seconds_to_ms(lock_sec), self->wl_seat);
        if (self->lock_notif) {
            ext_idle_notification_v1_add_listener(
                self->lock_notif, &lock_notif_listener, self);
        }
    }

    if (self->wl_display) {
        wl_display_flush(self->wl_display);
    }
}

/* --- Wayland Registry Listener --- */

static void
on_registry_global(void               *data,
                   struct wl_registry *registry,
                   uint32_t            name,
                   const char         *interface,
                   uint32_t            version)
{
    ShellIdleManager *self = data;
    if (!self || !interface)
        return;

    if (strcmp(interface, ext_idle_notifier_v1_interface.name) == 0) {
        if (self->idle_notifier) {
            clear_idle_notifications(self);
            ext_idle_notifier_v1_destroy(self->idle_notifier);
            self->idle_notifier = NULL;
        }
        uint32_t bind_ver = version < 2 ? version : 2;
        self->idle_notifier = wl_registry_bind(
            registry, name, &ext_idle_notifier_v1_interface, bind_ver);
        self->idle_notifier_name = name;
        self->has_idle_notifier_name = (self->idle_notifier != NULL);
        setup_idle_notifications(self);
    }
}

static void
on_registry_global_remove(void               *data,
                          struct wl_registry *registry G_GNUC_UNUSED,
                          uint32_t            name)
{
    ShellIdleManager *self = data;
    if (!self || !self->has_idle_notifier_name || name != self->idle_notifier_name)
        return;

    clear_idle_notifications(self);
    if (self->idle_notifier) {
        ext_idle_notifier_v1_destroy(self->idle_notifier);
        self->idle_notifier = NULL;
    }
    self->has_idle_notifier_name = FALSE;
    self->idle_notifier_name = 0;
}

static const struct wl_registry_listener registry_listener = {
    .global        = on_registry_global,
    .global_remove = on_registry_global_remove,
};

/* --- systemd-logind Idle Inhibitor FD --- */

static void acquire_logind_inhibitor(ShellIdleManager *self);
static void release_logind_inhibitor(ShellIdleManager *self);

static void
on_logind_inhibit_done(GObject      *source,
                       GAsyncResult *res,
                       gpointer      user_data)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(GUnixFDList) fd_list = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_with_unix_fd_list_finish(
        G_DBUS_CONNECTION(source), &fd_list, res, &error);

    int fd = -1;
    if (reply && fd_list) {
        gint32 fd_index = -1;
        g_variant_get(reply, "(h)", &fd_index);
        if (fd_index >= 0)
            fd = g_unix_fd_list_get(fd_list, fd_index, NULL);
    }

    if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        if (fd >= 0)
            close(fd);
        return;
    }

    ShellIdleManager *self = user_data;
    if (!self) {
        if (fd >= 0)
            close(fd);
        return;
    }

    self->inhibit_in_flight = FALSE;
    if (error) {
        g_warning("idle-manager: login1.Inhibit(idle) failed: %s", error->message);
        if (fd >= 0)
            close(fd);
        return;
    }

    if (fd < 0)
        return;

    /* Close immediately if Keep Awake was turned off while the call was in flight */
    if (!self->is_inhibited || self->logind_inhibit_fd >= 0) {
        close(fd);
        return;
    }

    self->logind_inhibit_fd = fd;
}

static void
call_logind_inhibit_async(ShellIdleManager *self)
{
    if (!self || !self->system_bus || !self->is_inhibited ||
        self->logind_inhibit_fd >= 0 || self->inhibit_in_flight) {
        return;
    }

    self->inhibit_in_flight = TRUE;
    g_dbus_connection_call_with_unix_fd_list(
        self->system_bus,
        "org.freedesktop.login1",
        "/org/freedesktop/login1",
        "org.freedesktop.login1.Manager",
        "Inhibit",
        g_variant_new("(ssss)",
                      "idle",
                      "kajo",
                      "Keep Awake enabled by user",
                      "block"),
        G_VARIANT_TYPE("(h)"),
        G_DBUS_CALL_FLAGS_NONE,
        5000,
        NULL,
        self->cancellable,
        on_logind_inhibit_done,
        self);
}

static void
on_login1_name_appeared(GDBusConnection *connection G_GNUC_UNUSED,
                        const gchar     *name G_GNUC_UNUSED,
                        const gchar     *name_owner G_GNUC_UNUSED,
                        gpointer         user_data)
{
    ShellIdleManager *self = user_data;
    if (!self || !self->is_inhibited)
        return;
    release_logind_inhibitor(self);
    call_logind_inhibit_async(self);
}

static void
on_login1_name_vanished(GDBusConnection *connection G_GNUC_UNUSED,
                        const gchar     *name G_GNUC_UNUSED,
                        gpointer         user_data)
{
    ShellIdleManager *self = user_data;
    if (!self)
        return;
    release_logind_inhibitor(self);
}

static void
on_idle_system_bus_ready(GObject      *source G_GNUC_UNUSED,
                         GAsyncResult *res,
                         gpointer      user_data)
{
    g_autoptr(GError) error = NULL;
    GDBusConnection *bus = g_bus_get_finish(res, &error);
    if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        if (bus)
            g_object_unref(bus);
        return;
    }

    ShellIdleManager *self = user_data;
    if (!self || !bus) {
        if (bus)
            g_object_unref(bus);
        if (self)
            self->inhibit_in_flight = FALSE;
        return;
    }

    self->inhibit_in_flight = FALSE;
    self->system_bus = bus;
    if (self->login1_watch_id == 0) {
        self->login1_watch_id = g_bus_watch_name_on_connection(
            self->system_bus,
            "org.freedesktop.login1",
            G_BUS_NAME_WATCHER_FLAGS_NONE,
            on_login1_name_appeared,
            on_login1_name_vanished,
            self,
            NULL);
    }

    if (self->is_inhibited) {
        call_logind_inhibit_async(self);
    }
}

static void
acquire_logind_inhibitor(ShellIdleManager *self)
{
    if (!self || self->logind_inhibit_fd >= 0 || self->inhibit_in_flight)
        return;

    if (!self->system_bus) {
        self->inhibit_in_flight = TRUE;
        g_bus_get(G_BUS_TYPE_SYSTEM, self->cancellable, on_idle_system_bus_ready, self);
        return;
    }

    call_logind_inhibit_async(self);
}

static void
release_logind_inhibitor(ShellIdleManager *self)
{
    if (!self)
        return;

    if (self->logind_inhibit_fd >= 0) {
        close(self->logind_inhibit_fd);
        self->logind_inhibit_fd = -1;
    }
}

/* --- Public API --- */

ShellIdleManager *
shell_idle_manager_new(ShellApp *app)
{
    ShellIdleManager *self = g_new0(ShellIdleManager, 1);
    self->app = app;
    self->is_inhibited = FALSE;
    self->logind_inhibit_fd = -1;
    self->cancellable = g_cancellable_new();
    self->listeners = g_ptr_array_new_with_free_func(g_free);

    GdkDisplay *display = gdk_display_get_default();
    if (display && GDK_IS_WAYLAND_DISPLAY(display)) {
        self->wl_display = gdk_wayland_display_get_wl_display(display);
        GdkSeat *seat = gdk_display_get_default_seat(display);
        if (seat && GDK_IS_WAYLAND_SEAT(seat)) {
            self->wl_seat = gdk_wayland_seat_get_wl_seat(seat);
        }

        if (self->wl_display) {
            self->wl_registry = wl_display_get_registry(self->wl_display);
            if (self->wl_registry) {
                wl_registry_add_listener(self->wl_registry, &registry_listener, self);
                wl_display_roundtrip(self->wl_display);
            }
        }
    }

    return self;
}

void
shell_idle_manager_reload_config(ShellIdleManager *self)
{
    if (!self)
        return;
    setup_idle_notifications(self);
}

void
shell_idle_manager_set_inhibited(ShellIdleManager *self, gboolean inhibited)
{
    if (!self || self->is_inhibited == inhibited)
        return;

    self->is_inhibited = inhibited;

    if (inhibited) {
        acquire_logind_inhibitor(self);
        clear_idle_notifications(self);
    } else {
        release_logind_inhibitor(self);
        setup_idle_notifications(self);
    }

    if (self->listeners) {
        for (guint i = 0; i < self->listeners->len; i++) {
            InhibitListenerEntry *entry = g_ptr_array_index(self->listeners, i);
            if (entry && entry->callback) {
                entry->callback(self->is_inhibited, entry->user_data);
            }
        }
    }
}

gboolean
shell_idle_manager_get_inhibited(ShellIdleManager *self)
{
    return self ? self->is_inhibited : FALSE;
}

void
shell_idle_manager_add_listener(ShellIdleManager           *self,
                                ShellIdleInhibitChangedFunc callback,
                                gpointer                    user_data)
{
    if (!self || !callback || !self->listeners)
        return;

    InhibitListenerEntry *entry = g_new0(InhibitListenerEntry, 1);
    entry->callback = callback;
    entry->user_data = user_data;
    g_ptr_array_add(self->listeners, entry);
}

void
shell_idle_manager_remove_listener(ShellIdleManager           *self,
                                   ShellIdleInhibitChangedFunc callback,
                                   gpointer                    user_data)
{
    if (!self || !self->listeners)
        return;

    for (guint i = 0; i < self->listeners->len; i++) {
        InhibitListenerEntry *entry = g_ptr_array_index(self->listeners, i);
        if (entry && entry->callback == callback && entry->user_data == user_data) {
            g_ptr_array_remove_index(self->listeners, i);
            return;
        }
    }
}

void
shell_idle_manager_destroy(ShellIdleManager *self)
{
    if (!self)
        return;

    if (self->cancellable) {
        g_cancellable_cancel(self->cancellable);
        g_object_unref(self->cancellable);
        self->cancellable = NULL;
    }

    if (self->login1_watch_id > 0) {
        g_bus_unwatch_name(self->login1_watch_id);
        self->login1_watch_id = 0;
    }

    clear_idle_notifications(self);
    release_logind_inhibitor(self);

    if (self->idle_notifier) {
        ext_idle_notifier_v1_destroy(self->idle_notifier);
        self->idle_notifier = NULL;
    }

    if (self->wl_registry) {
        wl_registry_destroy(self->wl_registry);
        self->wl_registry = NULL;
    }

    if (self->system_bus) {
        g_object_unref(self->system_bus);
        self->system_bus = NULL;
    }

    if (self->listeners) {
        g_ptr_array_free(self->listeners, TRUE);
        self->listeners = NULL;
    }

    g_free(self);
}
