#ifndef SHELL_APP_H
#define SHELL_APP_H

#include <gtk/gtk.h>
#include "config.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct _ShellTheme           ShellTheme;
typedef struct _ShellPanel           ShellPanel;
typedef struct _ShellWidgetRegistry  ShellWidgetRegistry;
typedef struct _ShellCompositor      ShellCompositor;
typedef struct _ShellOSD             ShellOSD;
typedef struct _ShellNotificationDaemon ShellNotificationDaemon;
typedef struct _ShellLauncherSurface ShellLauncherSurface;
typedef struct _ShellIPCSocket       ShellIPCSocket;
typedef struct _ShellSessionLock     ShellSessionLock;
typedef struct _ShellScreensaver     ShellScreensaver;
typedef struct _ShellIdleManager     ShellIdleManager;
typedef struct _ShellPostureManager  ShellPostureManager;
typedef struct _ShellOSK             ShellOSK;
typedef struct _ShellTouchGestures   ShellTouchGestures;
typedef struct _KajoPortalSettings   KajoPortalSettings;

typedef struct _ShellApp ShellApp;

struct _ShellApp {
    GtkApplication          *gtk_app;
    const KajoShellCfg      *config;
    guint                    config_sub_id;
    ShellTheme              *theme;
    ShellPanel              *panel;
    ShellWidgetRegistry     *registry;
    ShellCompositor         *compositor;
    ShellOSD                *osd;
    ShellNotificationDaemon *notifications;
    ShellLauncherSurface    *launcher;
    ShellIPCSocket          *ipc;
    ShellSessionLock        *session_lock;
    ShellScreensaver        *screensaver;
    ShellIdleManager        *idle_manager;
    ShellPostureManager     *posture_manager;
    ShellOSK                *osk;
    ShellTouchGestures      *touch_gestures;
    KajoPortalSettings      *portal_settings;
    GPtrArray               *active_widgets;

    /* Unified visibility and idle lifecycle flags */
    gboolean                 panel_visible;
    gboolean                 session_locked;
    gboolean                 screensaver_active;
    gboolean                 dpms_off;
    gboolean                 last_panel_active;
};

ShellApp           *shell_app_new(GtkApplication *app);
void                shell_app_activate(ShellApp *self);
void                shell_app_present_panel(ShellApp *self);
void                shell_app_destroy(ShellApp *self);
void                shell_app_reload_config(ShellApp *self);
void                shell_app_reload_theme(ShellApp *self);
void                shell_app_lock_session(ShellApp *self);
void                shell_app_start_screensaver(ShellApp *self);
const KajoShellCfg *shell_app_get_config(ShellApp *self);
ShellNotificationDaemon *shell_app_get_notification_daemon(ShellApp *self);
ShellPanel  *shell_app_get_panel(ShellApp *self);
ShellCompositor *shell_app_get_compositor(ShellApp *self);
ShellOSD    *shell_app_get_osd(ShellApp *self);
void         shell_brightness_change(ShellApp *self, gint delta_percent);
void         shell_volume_change(ShellApp *self, gint delta_percent);
void         shell_volume_toggle_mute(ShellApp *self);

/* Unified visibility and idle lifecycle coordinator */
gboolean     shell_app_is_panel_active(const ShellApp *self);
gboolean     shell_app_is_session_active(const ShellApp *self);
gboolean     shell_app_is_dpms_off(const ShellApp *self);
void         shell_app_set_panel_visible(ShellApp *self, gboolean visible);
void         shell_app_set_session_locked(ShellApp *self, gboolean locked);
void         shell_app_set_screensaver_active(ShellApp *self, gboolean active);
void         shell_app_set_dpms_off(ShellApp *self, gboolean dpms_off);
void         shell_app_notify_system_wake(ShellApp *self);

#ifdef __cplusplus
}
#endif

#endif /* SHELL_APP_H */
