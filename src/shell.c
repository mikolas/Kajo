#include "shell.h"
#include "config.h"
#include "theme.h"
#include "icons.h"
#include "panel.h"
#include "autohide.h"
#include "widgets/registry.h"
#include "compositor/compositor.h"
#include "osd/osd.h"
#include "notifications/daemon.h"
#include "launcher/launcher_surface.h"
#include "ipc/socket.h"
#include "lock/session_lock.h"
#include "lock/screensaver.h"
#include "lock/idle_manager.h"
#include "posture/posture_manager.h"
#include "osk/osk.h"
#include "hardware/hw_caps.h"
#include "hardware/touch_gestures.h"
#include "portal/portal_settings.h"

static void
shell_app_instantiate_widgets(ShellApp *self, GPtrArray *configs, PanelWidgetPosition position)
{
    if (!configs)
        return;

    for (guint i = 0; i < configs->len; i++) {
        ShellWidgetConfig *wc = g_ptr_array_index(configs, i);
        const ShellWidgetClass *klass = shell_widget_registry_find(self->registry, wc->id);
        if (!klass)
            continue;

        ShellWidget *widget = klass->create(self->compositor);
        if (!widget)
            continue;

        widget->klass = klass;
        widget->app   = self;
        widget->mode  = wc->mode;
        if (g_strcmp0(wc->id, "custom-script") == 0) {
            custom_script_widget_configure(widget, wc);
        }
        klass->enable(widget);
        if (klass->set_active) {
            klass->set_active(widget, shell_app_is_panel_active(self));
        }

        GtkWidget *gtk_widget = klass->get_widget(widget);
        if (gtk_widget)
            shell_panel_add_widget(self->panel, position, gtk_widget);

        g_ptr_array_add(self->active_widgets, widget);
    }
}

static void shell_app_apply_shell_config(ShellApp *self);

static GHashTable *g_pending_shell_apply_ids = NULL;

static void
cancel_pending_shell_apply(ShellApp *self)
{
    if (!self || !g_pending_shell_apply_ids)
        return;
    gpointer val = NULL;
    if (g_hash_table_steal_extended(g_pending_shell_apply_ids, self, NULL, &val)) {
        guint id = GPOINTER_TO_UINT(val);
        if (id > 0)
            g_source_remove(id);
    }
}

static gboolean
on_shell_apply_idle(gpointer user_data)
{
    ShellApp *self = (ShellApp *)user_data;
    if (g_pending_shell_apply_ids && self)
        g_hash_table_remove(g_pending_shell_apply_ids, self);
    if (self)
        shell_app_apply_shell_config(self);
    return G_SOURCE_REMOVE;
}

static void
schedule_shell_apply_idle(ShellApp *self)
{
    if (!self)
        return;
    if (!g_pending_shell_apply_ids)
        g_pending_shell_apply_ids = g_hash_table_new(g_direct_hash, g_direct_equal);
    if (g_hash_table_contains(g_pending_shell_apply_ids, self))
        return;
    guint id = g_idle_add(on_shell_apply_idle, self);
    g_hash_table_insert(g_pending_shell_apply_ids, self, GUINT_TO_POINTER(id));
}

static void
on_shell_store_changed(KajoConfigStore *store G_GNUC_UNUSED,
                       KajoConfigDomain changed_domains,
                       gpointer         user_data)
{
    ShellApp *self = (ShellApp *)user_data;
    if (!self)
        return;
    if (changed_domains & KAJO_CONFIG_DOMAIN_THEME) {
        g_autoptr(KajoThemeCfgRef) tcfg = kajo_config_store_acquire_theme(NULL);
        shell_theme_sync_from_theme_cfg(tcfg);
        if (self->theme)
            shell_theme_reload(self->theme);
        if (self->portal_settings)
            kajo_portal_settings_update_from_theme(self->portal_settings, tcfg);
    }
    if (changed_domains & KAJO_CONFIG_DOMAIN_SHELL) {
        /* Defer panel config reconciliation to idle so widget click handlers
         * (e.g. BacklightWidget) cannot be re-entrantly torn down on the stack. */
        schedule_shell_apply_idle(self);
    }
}

ShellApp *
shell_app_new(GtkApplication *app)
{
    ShellApp *self = g_new0(ShellApp, 1);

    self->gtk_app        = app;
    self->panel          = NULL;
    self->registry       = NULL;
    self->compositor     = NULL;
    self->osd            = NULL;
    self->notifications  = NULL;
    self->active_widgets = NULL;

    self->panel_visible      = TRUE;
    self->session_locked     = FALSE;
    self->screensaver_active = FALSE;
    self->dpms_off           = FALSE;
    self->last_panel_active  = TRUE;

    /* Load configuration snapshots */
    self->config = kajo_config_store_acquire_shell(NULL);
    g_autoptr(KajoThemeCfgRef) tcfg = kajo_config_store_acquire_theme(NULL);
    const gchar *css_path = (tcfg && tcfg->css_path && *tcfg->css_path) ? tcfg->css_path : NULL;

    /* Load theme */
    self->theme = shell_theme_new(css_path);

    /* Claim org.freedesktop.impl.portal.desktop.kajo before panel/GTK init */
    self->portal_settings = kajo_portal_settings_new(tcfg);

    self->config_sub_id = kajo_config_store_subscribe(
        NULL,
        (KajoConfigDomain)(KAJO_CONFIG_DOMAIN_SHELL | KAJO_CONFIG_DOMAIN_THEME),
        on_shell_store_changed,
        self,
        NULL);

    return self;
}

void
shell_app_activate(ShellApp *self)
{
    if (!self)
        return;

    /* Apply theme to default display */
    GdkDisplay *display = gdk_display_get_default();
    if (display)
        shell_theme_apply(self->theme, display);

    /* Initialize icon system (add bundled symbolic icons to search path) */
    shell_icons_init();

    /* Create panel */
    self->panel = shell_panel_new(self);

    /* Create OSD and Notification Daemon */
    self->osd           = shell_osd_new();
    shell_osd_set_app(self->osd, self);
    self->notifications = shell_notification_daemon_new();
    shell_notification_daemon_set_app(self->notifications, self);
    shell_notification_daemon_set_toast_timeout(self->notifications, self->config->toast_timeout_ms);
    shell_notification_daemon_set_max_history(self->notifications, self->config->max_notification_history);
    shell_notification_daemon_set_click_action(
        self->notifications,
        shell_toast_click_action_to_string(self->config->toast_click_action));
    shell_notification_daemon_set_dnd(self->notifications, self->config->dnd_enabled);

    /* Create widget registry and compositor */
    self->registry       = shell_widget_registry_new();
    self->compositor     = shell_compositor_new();
    self->active_widgets = g_ptr_array_new();

    /* Create Launcher Surface, Session Lock, Screen Saver, Idle Manager, Posture Manager & IPC Socket Listener */
    self->launcher        = shell_launcher_surface_new(self->compositor);
    self->session_lock    = shell_session_lock_new(self);
    self->screensaver     = shell_screensaver_new(self);
    self->idle_manager    = shell_idle_manager_new(self);
    self->posture_manager = shell_posture_manager_new(self);
    self->osk             = shell_osk_new(self);
    self->touch_gestures  = shell_touch_gestures_new(self);
    self->ipc             = shell_ipc_socket_new(self);
    if (!self->portal_settings) {
        g_autoptr(KajoThemeCfgRef) tcfg = kajo_config_store_acquire_theme(NULL);
        self->portal_settings = kajo_portal_settings_new(tcfg);
    }

    /* Instantiate widgets from config layout */
    shell_app_instantiate_widgets(self, self->config->layout_left, PANEL_WIDGET_LEFT);
    shell_app_instantiate_widgets(self, self->config->layout_center, PANEL_WIDGET_CENTER);
    shell_app_instantiate_widgets(self, self->config->layout_right, PANEL_WIDGET_RIGHT);

    /* Set the panel window as application window */
    gtk_application_add_window(self->gtk_app, shell_panel_get_window(self->panel));

    /* Show the panel */
    shell_panel_show(self->panel);
}

void
shell_app_present_panel(ShellApp *self)
{
    if (!self || !self->panel)
        return;

    ShellAutohide *ah = shell_panel_get_autohide(self->panel);
    if (ah && ah->enabled)
        shell_autohide_touch_reveal(ah, 2000);
    else
        shell_panel_show(self->panel);
}

void
shell_app_lock_session(ShellApp *self)
{
    if (!self || !self->session_lock)
        return;

    shell_session_lock_activate(self->session_lock);
}

void
shell_app_start_screensaver(ShellApp *self)
{
    if (!self || !self->screensaver)
        return;

    shell_screensaver_start(self->screensaver);
}

void
shell_app_destroy(ShellApp *self)
{
    if (!self)
        return;

    cancel_pending_shell_apply(self);

    if (self->touch_gestures) {
        shell_touch_gestures_destroy(self->touch_gestures);
        self->touch_gestures = NULL;
    }

    if (self->osk) {
        shell_osk_destroy(self->osk);
        self->osk = NULL;
    }

    if (self->posture_manager) {
        shell_posture_manager_destroy(self->posture_manager);
        self->posture_manager = NULL;
    }

    if (self->idle_manager) {
        shell_idle_manager_destroy(self->idle_manager);
        self->idle_manager = NULL;
    }

    if (self->screensaver) {
        shell_screensaver_destroy(self->screensaver);
        self->screensaver = NULL;
    }

    if (self->session_lock) {
        shell_session_lock_destroy(self->session_lock);
        self->session_lock = NULL;
    }

    /* Disable and destroy all active widgets while panel still owns their GTK trees */
    if (self->active_widgets) {
        GPtrArray *widgets = g_steal_pointer(&self->active_widgets);
        shell_widgets_teardown(widgets, NULL);
        g_ptr_array_free(widgets, TRUE);
    }

    if (self->portal_settings) {
        kajo_portal_settings_destroy(self->portal_settings);
        self->portal_settings = NULL;
    }

    if (self->ipc) {
        shell_ipc_socket_destroy(self->ipc);
        self->ipc = NULL;
    }

    /* Destroy Launcher, Notifications & OSD before compositor */
    if (self->launcher) {
        shell_launcher_surface_destroy(self->launcher);
        self->launcher = NULL;
    }
    if (self->notifications) {
        shell_notification_daemon_destroy(self->notifications);
        self->notifications = NULL;
    }
    if (self->osd) {
        shell_osd_destroy(self->osd);
        self->osd = NULL;
    }

    /* Destroy compositor */
    if (self->compositor) {
        shell_compositor_destroy(self->compositor);
        self->compositor = NULL;
    }

    /* Destroy registry */
    if (self->registry) {
        shell_widget_registry_destroy(self->registry);
        self->registry = NULL;
    }

    if (self->config_sub_id != 0) {
        kajo_config_store_unsubscribe(NULL, self->config_sub_id);
        self->config_sub_id = 0;
    }

    shell_panel_destroy(self->panel);
    self->panel = NULL;

    shell_theme_destroy(self->theme);
    self->theme = NULL;

    kajo_shell_cfg_unref(self->config);
    self->config = NULL;

    g_free(self);
}

const KajoShellCfg *
shell_app_get_config(ShellApp *self)
{
    return self ? self->config : NULL;
}

ShellNotificationDaemon *
shell_app_get_notification_daemon(ShellApp *self)
{
    return self ? self->notifications : NULL;
}

ShellPanel *
shell_app_get_panel(ShellApp *self)
{
    return self ? self->panel : NULL;
}

ShellCompositor *
shell_app_get_compositor(ShellApp *self)
{
    return self ? self->compositor : NULL;
}

ShellOSD *
shell_app_get_osd(ShellApp *self)
{
    return self ? self->osd : NULL;
}

gboolean
shell_app_is_session_active(const ShellApp *self)
{
    if (!self)
        return TRUE;
    return !self->session_locked && !self->screensaver_active && !self->dpms_off;
}

gboolean
shell_app_is_panel_active(const ShellApp *self)
{
    if (!self)
        return TRUE;
    return self->panel_visible && shell_app_is_session_active(self);
}

gboolean
shell_app_is_dpms_off(const ShellApp *self)
{
    return self ? self->dpms_off : FALSE;
}

static void
shell_app_sync_lifecycle(ShellApp *self, gboolean force_widget_refresh)
{
    if (!self)
        return;

    gboolean session_active = shell_app_is_session_active(self);
    gboolean panel_active   = shell_app_is_panel_active(self);

    if (self->session_lock) {
        shell_session_lock_set_dpms_off(self->session_lock, self->dpms_off);
    }

    if (self->screensaver) {
        shell_screensaver_set_dpms_off(self->screensaver, self->dpms_off);
    }

    if (self->posture_manager) {
        shell_posture_manager_set_active(self->posture_manager, session_active);
    }

    if (panel_active != self->last_panel_active || force_widget_refresh) {
        self->last_panel_active = panel_active;
        if (self->active_widgets) {
            for (guint i = 0; i < self->active_widgets->len; i++) {
                ShellWidget *w = g_ptr_array_index(self->active_widgets, i);
                if (w && w->klass && w->klass->set_active) {
                    w->klass->set_active(w, panel_active);
                }
            }
        }
    }
}

void
shell_app_set_panel_visible(ShellApp *self, gboolean visible)
{
    if (!self)
        return;
    visible = !!visible;
    if (self->panel_visible == visible)
        return;
    self->panel_visible = visible;
    shell_app_sync_lifecycle(self, FALSE);
}

void
shell_app_set_session_locked(ShellApp *self, gboolean locked)
{
    if (!self)
        return;
    locked = !!locked;
    if (self->session_locked == locked)
        return;
    self->session_locked = locked;
    shell_app_sync_lifecycle(self, FALSE);
}

void
shell_app_set_screensaver_active(ShellApp *self, gboolean active)
{
    if (!self)
        return;
    active = !!active;
    if (self->screensaver_active == active)
        return;
    self->screensaver_active = active;
    shell_app_sync_lifecycle(self, FALSE);
}

void
shell_app_set_dpms_off(ShellApp *self, gboolean dpms_off)
{
    if (!self)
        return;
    dpms_off = !!dpms_off;
    if (self->dpms_off == dpms_off)
        return;
    self->dpms_off = dpms_off;
    shell_app_sync_lifecycle(self, FALSE);
}

void
shell_app_notify_system_wake(ShellApp *self)
{
    if (!self)
        return;
    self->dpms_off = FALSE;
    shell_app_sync_lifecycle(self, TRUE);
}

void
shell_brightness_change(ShellApp *self, gint delta_percent)
{
    if (!self) return;

    const ShellHwCaps *caps = shell_hw_caps_get(FALSE);
    gint cur_pct = shell_hw_caps_get_display_brightness_pct(caps);
    if (cur_pct < 0)
        return;

    gint step_pct = ABS(delta_percent);
    if (step_pct < 1)
        step_pct = 5;

    gint new_pct = (delta_percent > 0) ? (cur_pct + step_pct) : (cur_pct - step_pct);
    new_pct = CLAMP(new_pct, 1, 100);

    if (shell_hw_caps_set_display_brightness_pct(caps, new_pct) && self->osd) {
        shell_osd_show_brightness(self->osd, new_pct);
    }
}

void
shell_volume_change(ShellApp *self, gint delta_percent)
{
    if (!self || !self->active_widgets) return;
    for (guint i = 0; i < self->active_widgets->len; i++) {
        ShellWidget *w = g_ptr_array_index(self->active_widgets, i);
        if (w && w->klass && g_strcmp0(w->klass->id, "volume") == 0) {
            volume_widget_change_volume(w, delta_percent);
            break;
        }
    }
}

void
shell_volume_toggle_mute(ShellApp *self)
{
    if (!self || !self->active_widgets) return;
    for (guint i = 0; i < self->active_widgets->len; i++) {
        ShellWidget *w = g_ptr_array_index(self->active_widgets, i);
        if (w && w->klass && g_strcmp0(w->klass->id, "volume") == 0) {
            volume_widget_toggle_mute(w);
            break;
        }
    }
}

static gboolean
widget_layout_section_ids_equal(GPtrArray *a, GPtrArray *b)
{
    guint len_a = a ? a->len : 0;
    guint len_b = b ? b->len : 0;
    if (len_a != len_b)
        return FALSE;
    for (guint i = 0; i < len_a; i++) {
        ShellWidgetConfig *wa = g_ptr_array_index(a, i);
        ShellWidgetConfig *wb = g_ptr_array_index(b, i);
        if (g_strcmp0(wa ? wa->id : NULL, wb ? wb->id : NULL) != 0)
            return FALSE;
    }
    return TRUE;
}

static gboolean
shell_cfg_layouts_equal(const KajoShellCfg *a, const KajoShellCfg *b)
{
    if (!a || !b)
        return FALSE;
    return widget_layout_section_ids_equal(a->layout_left, b->layout_left) &&
           widget_layout_section_ids_equal(a->layout_center, b->layout_center) &&
           widget_layout_section_ids_equal(a->layout_right, b->layout_right);
}

static void
update_reused_widget_mode_visibility(ShellWidget *w)
{
    if (!w || !w->klass) return;

    gint icon_size = shell_widget_get_icon_size(w);

    if (g_strcmp0(w->klass->id, "notifications") == 0 ||
        g_strcmp0(w->klass->id, "workspaces") == 0 ||
        g_strcmp0(w->klass->id, "tray") == 0) {
        if (w->klass->on_config_changed)
            w->klass->on_config_changed(w);
        return;
    }

    GtkWidget *root = w->klass->get_widget(w);
    if (!root) return;

    GtkWidget *content = NULL;
    if (GTK_IS_MENU_BUTTON(root)) {
        content = gtk_menu_button_get_child(GTK_MENU_BUTTON(root));
    } else if (GTK_IS_BUTTON(root)) {
        content = gtk_button_get_child(GTK_BUTTON(root));
    } else if (GTK_IS_BOX(root)) {
        content = root;
    }

    if (!content) {
        if (w->klass->on_config_changed)
            w->klass->on_config_changed(w);
        return;
    }

    if (GTK_IS_LABEL(content)) {
        shell_widget_apply_mode_visibility(w->mode, NULL, content);
    } else if (GTK_IS_IMAGE(content)) {
        gtk_image_set_pixel_size(GTK_IMAGE(content), icon_size);
        shell_widget_apply_mode_visibility(w->mode, content, NULL);
    } else if (GTK_IS_BOX(content)) {
        GtkWidget *icon_img = NULL;
        GtkWidget *label = NULL;
        for (GtkWidget *child = gtk_widget_get_first_child(content);
             child != NULL;
             child = gtk_widget_get_next_sibling(child)) {
            if (GTK_IS_IMAGE(child)) {
                gtk_image_set_pixel_size(GTK_IMAGE(child), icon_size);
                if (!icon_img) icon_img = child;
            } else if (!label && GTK_IS_LABEL(child)) {
                label = child;
            }
        }
        shell_widget_apply_mode_visibility(w->mode, icon_img, label);
    }

    if (w->klass->on_config_changed)
        w->klass->on_config_changed(w);
}

static void
update_in_place_section_widgets(ShellApp  *self,
                                GPtrArray *configs,
                                guint     *cursor)
{
    if (!configs || !self->active_widgets)
        return;

    for (guint i = 0; i < configs->len && *cursor < self->active_widgets->len; i++) {
        ShellWidgetConfig *wc = g_ptr_array_index(configs, i);
        if (!wc || !wc->id)
            continue;
        const ShellWidgetClass *klass = shell_widget_registry_find(self->registry, wc->id);
        if (!klass)
            continue;

        ShellWidget *w = g_ptr_array_index(self->active_widgets, *cursor);
        (*cursor)++;
        if (!w || !w->klass || g_strcmp0(w->klass->id, wc->id) != 0)
            continue;

        w->mode = wc->mode;
        if (g_strcmp0(wc->id, "custom-script") == 0) {
            custom_script_widget_configure(w, wc);
        }
        update_reused_widget_mode_visibility(w);
        if (w->klass->set_active) {
            w->klass->set_active(w, shell_app_is_panel_active(self));
        }
    }
}

static void
reconcile_section_widgets(ShellApp            *self,
                          GPtrArray           *configs,
                          PanelWidgetPosition  position,
                          GPtrArray           *old_widgets,
                          GPtrArray           *new_active)
{
    if (!configs) return;

    for (guint i = 0; i < configs->len; i++) {
        ShellWidgetConfig *wc = g_ptr_array_index(configs, i);
        if (!wc || !wc->id) continue;

        ShellWidget *reused = NULL;
        for (guint j = 0; j < old_widgets->len; j++) {
            ShellWidget *cand = g_ptr_array_index(old_widgets, j);
            if (cand && cand->klass && g_strcmp0(cand->klass->id, wc->id) == 0) {
                reused = cand;
                g_ptr_array_remove_index(old_widgets, j);
                break;
            }
        }

        if (reused) {
            reused->mode = wc->mode;
            if (g_strcmp0(wc->id, "custom-script") == 0) {
                custom_script_widget_configure(reused, wc);
            }
            update_reused_widget_mode_visibility(reused);
            if (reused->klass && reused->klass->set_active) {
                reused->klass->set_active(reused, shell_app_is_panel_active(self));
            }
            GtkWidget *gtk_widget = reused->klass->get_widget(reused);
            if (gtk_widget) {
                shell_panel_add_widget(self->panel, position, gtk_widget);
            }
            g_ptr_array_add(new_active, reused);
        } else {
            const ShellWidgetClass *klass = shell_widget_registry_find(self->registry, wc->id);
            if (!klass) continue;

            ShellWidget *widget = klass->create(self->compositor);
            if (!widget) continue;

            widget->klass = klass;
            widget->app   = self;
            widget->mode  = wc->mode;
            if (g_strcmp0(wc->id, "custom-script") == 0) {
                custom_script_widget_configure(widget, wc);
            }
            klass->enable(widget);
            if (klass->set_active) {
                klass->set_active(widget, shell_app_is_panel_active(self));
            }

            GtkWidget *gtk_widget = klass->get_widget(widget);
            if (gtk_widget) {
                shell_panel_add_widget(self->panel, position, gtk_widget);
            }
            g_ptr_array_add(new_active, widget);
        }
    }
}

static void
shell_app_apply_shell_config(ShellApp *self)
{
    if (!self || !self->panel) return;

    const KajoShellCfg *new_config = kajo_config_store_acquire_shell(NULL);
    if (!new_config) return;

    if (new_config == self->config) {
        kajo_shell_cfg_unref(new_config);
        return;
    }

    const KajoShellCfg *old_config = self->config;
    gboolean layouts_same = shell_cfg_layouts_equal(old_config, new_config);
    self->config = new_config;
    kajo_shell_cfg_unref(old_config);

    shell_panel_reload_config(self->panel, self->config);

    if (self->notifications) {
        shell_notification_daemon_set_toast_timeout(self->notifications, self->config->toast_timeout_ms);
        shell_notification_daemon_set_max_history(self->notifications, self->config->max_notification_history);
        shell_notification_daemon_set_click_action(
            self->notifications,
            shell_toast_click_action_to_string(self->config->toast_click_action));
        shell_notification_daemon_set_dnd(self->notifications, self->config->dnd_enabled);
    }

    if (self->session_lock) {
        shell_session_lock_reload_config(self->session_lock);
    }

    if (self->idle_manager) {
        shell_idle_manager_reload_config(self->idle_manager);
    }

    if (self->posture_manager) {
        shell_posture_manager_reload_config(self->posture_manager);
    }

    if (self->osk) {
        shell_osk_apply_config(self->osk);
    }

    if (layouts_same && self->active_widgets) {
        /* Panel widget layout order is unchanged: update modes, icon sizes, and
         * per-widget config in place without detaching GTK subtrees or closing popovers. */
        guint cursor = 0;
        update_in_place_section_widgets(self, self->config->layout_left, &cursor);
        update_in_place_section_widgets(self, self->config->layout_center, &cursor);
        update_in_place_section_widgets(self, self->config->layout_right, &cursor);
        g_message("Reloaded shell configuration in place (%u active panel widgets)",
                  self->active_widgets->len);
        return;
    }

    /* Hold references to all current GTK widget roots while detaching from panel boxes */
    GPtrArray *held_gtk_widgets = g_ptr_array_new_with_free_func(g_object_unref);
    if (self->active_widgets) {
        for (guint i = 0; i < self->active_widgets->len; i++) {
            ShellWidget *w = g_ptr_array_index(self->active_widgets, i);
            GtkWidget *gw = (w && w->klass) ? w->klass->get_widget(w) : NULL;
            if (gw) {
                g_ptr_array_add(held_gtk_widgets, g_object_ref(gw));
                GtkWidget *parent = gtk_widget_get_parent(gw);
                if (parent && GTK_IS_BOX(parent)) {
                    gtk_box_remove(GTK_BOX(parent), gw);
                }
            }
        }
    }

    if (self->panel->widgets) {
        g_ptr_array_set_size(self->panel->widgets, 0);
    }

    GPtrArray *old_widgets = self->active_widgets ? self->active_widgets : g_ptr_array_new();
    GPtrArray *new_active = g_ptr_array_new();

    reconcile_section_widgets(self, self->config->layout_left, PANEL_WIDGET_LEFT, old_widgets, new_active);
    reconcile_section_widgets(self, self->config->layout_center, PANEL_WIDGET_CENTER, old_widgets, new_active);
    reconcile_section_widgets(self, self->config->layout_right, PANEL_WIDGET_RIGHT, old_widgets, new_active);

    self->active_widgets = new_active;

    /* Disable and destroy removed widgets before releasing temporary GTK refs */
    shell_widgets_teardown(old_widgets, held_gtk_widgets);
    g_ptr_array_free(old_widgets, TRUE);

    g_message("Reloaded shell configuration and reconciled %u active panel widgets", new_active->len);
}

void
shell_app_reload_config(ShellApp *self)
{
    if (!self || !self->panel) return;
    cancel_pending_shell_apply(self);
    kajo_config_store_reload(NULL, KAJO_CONFIG_DOMAIN_SHELL);
    cancel_pending_shell_apply(self);
    shell_app_apply_shell_config(self);
}

void
shell_app_reload_theme(ShellApp *self)
{
    if (!self || !self->theme) return;
    kajo_config_store_reload(NULL, KAJO_CONFIG_DOMAIN_THEME);
    g_autoptr(KajoThemeCfgRef) tcfg = kajo_config_store_acquire_theme(NULL);
    shell_theme_sync_from_theme_cfg(tcfg);
    shell_theme_reload(self->theme);
    if (self->portal_settings)
        kajo_portal_settings_update_from_theme(self->portal_settings, tcfg);
}
