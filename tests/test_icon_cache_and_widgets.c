#include <gtk/gtk.h>
#include <glib/gstdio.h>
#include <string.h>

#include "../src/icons.h"
#include "../src/widgets/widget.h"
#include "../src/compositor/compositor.h"
#include "../src/notifications/daemon.h"
#include "../src/launcher/launcher_surface.h"
#include "../src/shell.h"

/* External widget classes & internal inspection helpers */
extern const ShellWidgetClass window_widget_class;
extern const ShellWidgetClass notifications_widget_class;
extern const ShellWidgetClass workspaces_widget_class;

extern guint  shell_icons_cache_size(void);
extern void   shell_icons_get_stats(guint *desktop_lookups, guint *hicolor_probes);
extern void   shell_icons_reset_stats(void);
extern gchar *workspaces_format_window_tooltip(ShellCompositor *compositor, guint64 window_id);

/* ─── Mock Compositor ─── */

struct _ShellCompositor {
    GArray *workspaces;
    GArray *windows;

    CompositorWorkspacesCallback     ws_cb;
    gpointer                         ws_ud;
    CompositorWindowFocusCallback    focus_cb;
    gpointer                         focus_ud;
    CompositorWindowsChangedCallback wins_cb;
    gpointer                         wins_ud;
};

static void
clear_workspace(gpointer data)
{
    CompositorWorkspace *w = data;
    g_free(w->name);
    g_free(w->output);
}

static void
clear_window(gpointer data)
{
    CompositorWindow *w = data;
    g_free(w->title);
    g_free(w->app_id);
}

static ShellCompositor *
mock_compositor_new(void)
{
    ShellCompositor *c = g_new0(ShellCompositor, 1);
    c->workspaces = g_array_new(FALSE, TRUE, sizeof(CompositorWorkspace));
    g_array_set_clear_func(c->workspaces, clear_workspace);
    c->windows = g_array_new(FALSE, TRUE, sizeof(CompositorWindow));
    g_array_set_clear_func(c->windows, clear_window);
    return c;
}

static void
mock_compositor_free(ShellCompositor *c)
{
    if (!c) return;
    g_array_free(c->workspaces, TRUE);
    g_array_free(c->windows, TRUE);
    g_free(c);
}

const GArray *
shell_compositor_get_workspaces(ShellCompositor *c)
{
    return c ? c->workspaces : NULL;
}

const GArray *
shell_compositor_get_windows(ShellCompositor *c)
{
    return c ? c->windows : NULL;
}

const CompositorWindow *
shell_compositor_get_focused_window(ShellCompositor *c)
{
    if (!c || !c->windows) return NULL;
    for (guint i = 0; i < c->windows->len; i++) {
        const CompositorWindow *w = &g_array_index(c->windows, CompositorWindow, i);
        if (w->is_focused)
            return w;
    }
    return NULL;
}

GArray *
shell_compositor_get_windows_for_workspace(ShellCompositor *c, guint64 workspace_id)
{
    GArray *res = g_array_new(FALSE, TRUE, sizeof(CompositorWindow));
    g_array_set_clear_func(res, clear_window);
    if (!c || !c->windows)
        return res;
    for (guint i = 0; i < c->windows->len; i++) {
        const CompositorWindow *src = &g_array_index(c->windows, CompositorWindow, i);
        if (src->workspace_id == workspace_id) {
            CompositorWindow copy = {
                .id = src->id,
                .title = g_strdup(src->title),
                .app_id = g_strdup(src->app_id),
                .workspace_id = src->workspace_id,
                .is_focused = src->is_focused,
            };
            g_array_append_val(res, copy);
        }
    }
    return res;
}

void
shell_compositor_on_workspaces_changed(ShellCompositor *c, CompositorWorkspacesCallback cb, gpointer ud)
{
    if (!c) return;
    c->ws_cb = cb;
    c->ws_ud = ud;
}

void
shell_compositor_on_window_focus_changed(ShellCompositor *c, CompositorWindowFocusCallback cb, gpointer ud)
{
    if (!c) return;
    c->focus_cb = cb;
    c->focus_ud = ud;
}

void
shell_compositor_on_windows_changed(ShellCompositor *c, CompositorWindowsChangedCallback cb, gpointer ud)
{
    if (!c) return;
    c->wins_cb = cb;
    c->wins_ud = ud;
}

void
shell_compositor_remove_callbacks(ShellCompositor *c, gpointer ud)
{
    if (!c) return;
    if (c->ws_ud == ud) { c->ws_cb = NULL; c->ws_ud = NULL; }
    if (c->focus_ud == ud) { c->focus_cb = NULL; c->focus_ud = NULL; }
    if (c->wins_ud == ud) { c->wins_cb = NULL; c->wins_ud = NULL; }
}

void shell_compositor_focus_window(ShellCompositor *c G_GNUC_UNUSED, guint64 id G_GNUC_UNUSED) {}
void shell_compositor_close_window(ShellCompositor *c G_GNUC_UNUSED, guint64 id G_GNUC_UNUSED) {}
void shell_compositor_switch_workspace(ShellCompositor *c G_GNUC_UNUSED, guint64 id G_GNUC_UNUSED) {}
void shell_compositor_focus_app(ShellCompositor *c G_GNUC_UNUSED,
                                const gchar *a G_GNUC_UNUSED,
                                const gchar *d G_GNUC_UNUSED,
                                const gchar *i G_GNUC_UNUSED) {}

/* ─── Mock Notification Daemon & ShellApp ─── */

struct _ShellNotificationDaemon {
    GPtrArray                   *history;
    NotificationHistoryCallback  cb;
    gpointer                     ud;
};

static void
free_notif_item(gpointer data)
{
    ShellNotificationItem *it = data;
    if (!it) return;
    g_free(it->app_name);
    g_free(it->desktop_entry);
    g_free(it->summary);
    g_free(it->body);
    g_free(it->app_icon);
    g_free(it->timestamp);
    g_free(it);
}

static ShellNotificationDaemon *
mock_daemon_new(void)
{
    ShellNotificationDaemon *d = g_new0(ShellNotificationDaemon, 1);
    d->history = g_ptr_array_new_with_free_func(free_notif_item);
    return d;
}

static void
mock_daemon_free(ShellNotificationDaemon *d)
{
    if (!d) return;
    g_ptr_array_unref(d->history);
    g_free(d);
}

static void
mock_daemon_add(ShellNotificationDaemon *d, guint32 id, guint8 urgency, const gchar *summary)
{
    ShellNotificationItem *it = g_new0(ShellNotificationItem, 1);
    it->id = id;
    it->urgency = urgency;
    it->app_name = g_strdup("TestApp");
    it->summary = g_strdup(summary);
    it->body = g_strdup("Notification body");
    it->app_icon = g_strdup("preferences-system-notifications-symbolic");
    it->timestamp = g_strdup("12:00");
    g_ptr_array_add(d->history, it);
    if (d->cb)
        d->cb(d, d->ud);
}

const GPtrArray *
shell_notification_daemon_get_history(ShellNotificationDaemon *d)
{
    return d ? d->history : NULL;
}

void
shell_notification_daemon_on_history_changed(ShellNotificationDaemon *d,
                                             NotificationHistoryCallback cb,
                                             gpointer ud)
{
    if (!d) return;
    d->cb = cb;
    d->ud = ud;
}

void
shell_notification_daemon_remove_callbacks(ShellNotificationDaemon *d, gpointer ud)
{
    if (d && d->ud == ud) {
        d->cb = NULL;
        d->ud = NULL;
    }
}

void shell_notification_daemon_clear_history(ShellNotificationDaemon *d G_GNUC_UNUSED) {}
void shell_notification_daemon_remove_item(ShellNotificationDaemon *d G_GNUC_UNUSED, guint32 id G_GNUC_UNUSED) {}
void shell_notification_daemon_emit_action_invoked(ShellNotificationDaemon *d G_GNUC_UNUSED, guint32 id G_GNUC_UNUSED, const gchar *k G_GNUC_UNUSED) {}
void shell_notification_daemon_emit_notification_closed(ShellNotificationDaemon *d G_GNUC_UNUSED, guint32 id G_GNUC_UNUSED, guint32 r G_GNUC_UNUSED) {}

static ShellNotificationDaemon *g_mock_daemon = NULL;
static KajoShellCfg             g_mock_shell_cfg = { .icon_size = 24 };

const KajoShellCfg *
shell_app_get_config(ShellApp *self G_GNUC_UNUSED)
{
    return &g_mock_shell_cfg;
}

ShellNotificationDaemon *
shell_app_get_notification_daemon(ShellApp *self G_GNUC_UNUSED)
{
    return g_mock_daemon;
}

ShellCompositor *
shell_app_get_compositor(ShellApp *self G_GNUC_UNUSED)
{
    return NULL;
}

/* ─── Helpers ─── */

static void
drain_main_context(void)
{
    for (int i = 0; i < 32 && g_main_context_iteration(NULL, FALSE); i++) {
    }
}

static GtkWidget *
find_first_widget_by_css(GtkWidget *root, const gchar *css_class)
{
    if (!root) return NULL;
    if (gtk_widget_has_css_class(root, css_class))
        return root;
    for (GtkWidget *c = gtk_widget_get_first_child(root);
         c != NULL;
         c = gtk_widget_get_next_sibling(c)) {
        GtkWidget *found = find_first_widget_by_css(c, css_class);
        if (found)
            return found;
    }
    return NULL;
}

static guint
count_widgets_by_css(GtkWidget *root, const gchar *css_class)
{
    if (!root) return 0;
    guint n = gtk_widget_has_css_class(root, css_class) ? 1 : 0;
    for (GtkWidget *c = gtk_widget_get_first_child(root);
         c != NULL;
         c = gtk_widget_get_next_sibling(c)) {
        n += count_widgets_by_css(c, css_class);
    }
    return n;
}

static GtkWidget *
find_first_label(GtkWidget *root)
{
    if (!root) return NULL;
    if (GTK_IS_LABEL(root))
        return root;
    for (GtkWidget *c = gtk_widget_get_first_child(root);
         c != NULL;
         c = gtk_widget_get_next_sibling(c)) {
        GtkWidget *found = find_first_label(c);
        if (found)
            return found;
    }
    return NULL;
}

static GtkWidget *
find_first_listbox(GtkWidget *root)
{
    if (!root) return NULL;
    if (GTK_IS_LIST_BOX(root))
        return root;
    for (GtkWidget *c = gtk_widget_get_first_child(root);
         c != NULL;
         c = gtk_widget_get_next_sibling(c)) {
        GtkWidget *found = find_first_listbox(c);
        if (found)
            return found;
    }
    return NULL;
}

static GtkWidget *
find_first_search_entry(GtkWidget *root)
{
    if (!root) return NULL;
    if (GTK_IS_SEARCH_ENTRY(root))
        return root;
    for (GtkWidget *c = gtk_widget_get_first_child(root);
         c != NULL;
         c = gtk_widget_get_next_sibling(c)) {
        GtkWidget *found = find_first_search_entry(c);
        if (found)
            return found;
    }
    return NULL;
}

static void
write_dummy_file(const gchar *path, const gchar *content)
{
    g_autofree gchar *dir = g_path_get_dirname(path);
    g_assert_cmpint(g_mkdir_with_parents(dir, 0755), ==, 0);
    g_assert_true(g_file_set_contents(path, content, -1, NULL));
}

static void
rm_rf(const gchar *path)
{
    if (!path || !g_file_test(path, G_FILE_TEST_EXISTS))
        return;
    if (g_file_test(path, G_FILE_TEST_IS_DIR)) {
        GDir *dir = g_dir_open(path, 0, NULL);
        if (dir) {
            const gchar *name;
            while ((name = g_dir_read_name(dir)) != NULL) {
                g_autofree gchar *child = g_build_filename(path, name, NULL);
                rm_rf(child);
            }
            g_dir_close(dir);
        }
        g_rmdir(path);
    } else {
        g_unlink(path);
    }
}

/* Shared isolated XDG_DATA_HOME initialized before GLib caches g_get_user_data_dir() */
static gchar *g_test_xdg_data = NULL;

/* ─── Tests ─── */

static void
test_icon_cache_invalidation_and_fallback_miss(void)
{
    g_assert_nonnull(g_test_xdg_data);

    g_autofree gchar *desktop_path = g_build_filename(
        g_test_xdg_data, "applications", "testapp.desktop", NULL);
    write_dummy_file(desktop_path,
        "[Desktop Entry]\n"
        "Type=Application\n"
        "Name=Test App\n"
        "Exec=testapp\n"
        "Icon=testapp-icon\n");

    g_autofree gchar *icon_path = g_build_filename(
        g_test_xdg_data, "icons", "hicolor", "256x256", "apps", "testapp-icon.png", NULL);
    write_dummy_file(icon_path, "PNG");

    shell_icons_init();
    shell_icons_reset_stats();

    /* 1. First lookup parses .desktop and probes hicolor */
    const gchar *r1 = shell_icons_resolve_app_id("TestApp");
    g_assert_cmpstr(r1, ==, icon_path);
    guint d_lookups = 0, h_probes = 0;
    shell_icons_get_stats(&d_lookups, &h_probes);
    g_assert_cmpuint(d_lookups, >=, 1);
    g_assert_cmpuint(h_probes, >=, 1);
    g_assert_cmpuint(shell_icons_cache_size(), ==, 1);

    /* 2. Repeated calls hit cache with zero disk lookups */
    shell_icons_reset_stats();
    const gchar *r2 = shell_icons_resolve_app_id("testapp");
    const gchar *r3 = shell_icons_resolve_app_id("TestApp");
    g_assert_cmpstr(r2, ==, icon_path);
    g_assert_cmpstr(r3, ==, icon_path);
    shell_icons_get_stats(&d_lookups, &h_probes);
    g_assert_cmpuint(d_lookups, ==, 0);
    g_assert_cmpuint(h_probes, ==, 0);

    /* 3. GtkIconTheme::changed clears the cache */
    GdkDisplay *display = gdk_display_get_default();
    if (display) {
        GtkIconTheme *theme = gtk_icon_theme_get_for_display(display);
        g_signal_emit_by_name(theme, "changed");
        g_assert_cmpuint(shell_icons_cache_size(), ==, 0);

        shell_icons_reset_stats();
        const gchar *r4 = shell_icons_resolve_app_id("TestApp");
        g_assert_cmpstr(r4, ==, icon_path);
        shell_icons_get_stats(&d_lookups, &h_probes);
        g_assert_cmpuint(d_lookups, >=, 1);
    }

    /* 4. Fallback misses are NOT cached permanently: newly installed hicolor icon resolves immediately */
    guint size_before_miss = shell_icons_cache_size();
    const gchar *miss = shell_icons_resolve_app_id("brandnew-webapp");
    g_assert_cmpstr(miss, ==, "application-x-executable-symbolic");
    g_assert_cmpuint(shell_icons_cache_size(), ==, size_before_miss);

    g_autofree gchar *new_webapp_icon = g_build_filename(
        g_test_xdg_data, "icons", "hicolor", "256x256", "apps", "brandnew-webapp.png", NULL);
    write_dummy_file(new_webapp_icon, "PNG");

    const gchar *hit = shell_icons_resolve_app_id("brandnew-webapp");
    g_assert_cmpstr(hit, ==, new_webapp_icon);

    /* 5. Direct icon-name helper never calls try_desktop_file_icon() */
    shell_icons_reset_stats();
    const gchar *direct1 = shell_icons_resolve_icon_name("brandnew-webapp");
    g_assert_cmpstr(direct1, ==, new_webapp_icon);
    shell_icons_get_stats(&d_lookups, &h_probes);
    g_assert_cmpuint(d_lookups, ==, 0);
    g_assert_cmpuint(h_probes, >=, 1);

    shell_icons_reset_stats();
    const gchar *direct2 = shell_icons_resolve_icon_name("brandnew-webapp");
    g_assert_cmpstr(direct2, ==, new_webapp_icon);
    shell_icons_get_stats(&d_lookups, &h_probes);
    g_assert_cmpuint(d_lookups, ==, 0);
    g_assert_cmpuint(h_probes, ==, 0);

    shell_icons_cleanup();
    g_assert_cmpuint(shell_icons_cache_size(), ==, 0);
}

static void
test_icon_cache_bounded_256(void)
{
    shell_icons_init();

    for (guint i = 0; i < 300; i++) {
        g_autofree gchar *name = g_strdup_printf("bounded-icon-%03u", i);
        g_autofree gchar *fname = g_strdup_printf("bounded-icon-%03u.png", i);
        g_autofree gchar *path = g_build_filename(
            g_test_xdg_data, "icons", "hicolor", "256x256", "apps", fname, NULL);
        write_dummy_file(path, "PNG");

        const gchar *res = shell_icons_resolve_icon_name(name);
        g_assert_cmpstr(res, ==, path);
        g_assert_cmpuint(shell_icons_cache_size(), <=, 256);
    }

    g_assert_cmpuint(shell_icons_cache_size(), ==, 256);

    shell_icons_cleanup();
    g_assert_cmpuint(shell_icons_cache_size(), ==, 0);
}

static void
test_window_widget_dedup_app_id(void)
{
    if (!gtk_init_check() || !gdk_display_get_default()) {
        g_test_skip("No display available");
        return;
    }

    shell_icons_init();
    ShellCompositor *comp = mock_compositor_new();

    CompositorWindow w0 = {
        .id = 1,
        .title = g_strdup("Tab 1"),
        .app_id = g_strdup("TestApp"),
        .workspace_id = 1,
        .is_focused = TRUE,
    };
    g_array_append_val(comp->windows, w0);

    ShellWidget *sw = window_widget_class.create(comp);
    sw->klass = &window_widget_class;
    sw->mode = WIDGET_MODE_FULL;
    GtkWidget *btn = g_object_ref_sink(window_widget_class.get_widget(sw));
    window_widget_class.enable(sw);

    GtkWidget *lbl = find_first_label(btn);
    g_assert_nonnull(lbl);
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(lbl)), ==, "Tab 1");

    /* Clear icon cache and reset stats so ANY icon lookup would be detected */
    GtkIconTheme *theme = gtk_icon_theme_get_for_display(gdk_display_get_default());
    g_signal_emit_by_name(theme, "changed");
    g_assert_cmpuint(shell_icons_cache_size(), ==, 0);
    shell_icons_reset_stats();

    /* Title-only update with unchanged app_id */
    CompositorWindow *wptr = &g_array_index(comp->windows, CompositorWindow, 0);
    g_free(wptr->title);
    wptr->title = g_strdup("Tab 2 — Editing");
    comp->wins_cb(comp, comp->wins_ud);
    comp->focus_cb(comp, comp->focus_ud);

    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(lbl)), ==, "Tab 2 — Editing");
    guint d_lookups = 0, h_probes = 0;
    shell_icons_get_stats(&d_lookups, &h_probes);
    g_assert_cmpuint(d_lookups, ==, 0);
    g_assert_cmpuint(h_probes, ==, 0);
    g_assert_cmpuint(shell_icons_cache_size(), ==, 0);

    /* Changing app_id triggers icon lookup */
    g_free(wptr->app_id);
    wptr->app_id = g_strdup("OtherApp");
    g_free(wptr->title);
    wptr->title = g_strdup("Other Window");
    comp->focus_cb(comp, comp->focus_ud);

    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(lbl)), ==, "Other Window");
    shell_icons_get_stats(&d_lookups, &h_probes);
    g_assert_cmpuint(d_lookups, >=, 1);

    shell_widget_teardown(sw);
    g_object_unref(btn);
    mock_compositor_free(comp);
    shell_icons_cleanup();
}

static void
test_notifications_map_gated_rebuild(void)
{
    if (!gtk_init_check() || !gdk_display_get_default()) {
        g_test_skip("No display available");
        return;
    }

    shell_icons_init();
    g_mock_daemon = mock_daemon_new();
    ShellApp dummy_app = {0};

    ShellWidget *sw = notifications_widget_class.create(NULL);
    sw->klass = &notifications_widget_class;
    sw->mode = WIDGET_MODE_ICON;
    sw->app = &dummy_app;

    GtkWidget *btn = notifications_widget_class.get_widget(sw);
    GtkWidget *host = gtk_window_new();
    gtk_window_set_default_size(GTK_WINDOW(host), 400, 120);
    gtk_window_set_child(GTK_WINDOW(host), btn);
    gtk_window_present(GTK_WINDOW(host));
    for (int i = 0; i < 100 && (!gtk_widget_get_mapped(btn) || gtk_widget_get_width(btn) <= 0); i++) {
        while (g_main_context_iteration(NULL, FALSE)) {
        }
        g_usleep(5000);
    }
    drain_main_context();

    notifications_widget_class.enable(sw);

    GtkPopover *popover = gtk_menu_button_get_popover(GTK_MENU_BUTTON(btn));
    g_assert_nonnull(popover);
    g_assert_false(gtk_widget_get_mapped(GTK_WIDGET(popover)));

    /* Add 2 notifications (1 normal, 1 critical) while popover is unmapped */
    mock_daemon_add(g_mock_daemon, 1, 1, "First");
    mock_daemon_add(g_mock_daemon, 2, 2, "Critical Alert");

    /* Bar badge and urgency state updated immediately */
    GtkWidget *badge = find_first_widget_by_css(btn, "shell-widget-label");
    g_assert_nonnull(badge);
    g_assert_true(gtk_widget_get_visible(badge));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(badge)), ==, "2");

    GtkWidget *status_badge = find_first_widget_by_css(GTK_WIDGET(popover), "shell-popover-badge");
    g_assert_nonnull(status_badge);
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(status_badge)), ==, "[ 2 UNREAD ]");
    g_assert_true(gtk_widget_has_css_class(status_badge, "urgent"));

    /* Zero notification cards built while popover is unmapped */
    g_assert_cmpuint(count_widgets_by_css(GTK_WIDGET(popover), "shell-notification-card"), ==, 0);

    /* Open popover -> map signal flushes deferred card build */
    gtk_popover_popup(popover);
    for (int i = 0; i < 100 && !gtk_widget_get_mapped(GTK_WIDGET(popover)); i++) {
        while (g_main_context_iteration(NULL, FALSE)) {
        }
        g_usleep(5000);
    }
    drain_main_context();

    g_assert_true(gtk_widget_get_mapped(GTK_WIDGET(popover)));
    g_assert_cmpuint(count_widgets_by_css(GTK_WIDGET(popover), "shell-notification-card"), ==, 2);

    /* Notification arriving while popover IS mapped updates cards immediately */
    mock_daemon_add(g_mock_daemon, 3, 1, "Third");
    g_assert_cmpuint(count_widgets_by_css(GTK_WIDGET(popover), "shell-notification-card"), ==, 3);
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(badge)), ==, "3");

    gtk_popover_popdown(popover);
    shell_widget_teardown(sw);
    gtk_window_destroy(GTK_WINDOW(host));
    drain_main_context();

    mock_daemon_free(g_mock_daemon);
    g_mock_daemon = NULL;
    shell_icons_cleanup();
}

static void
test_workspaces_fingerprint_and_tooltip(void)
{
    if (!gtk_init_check() || !gdk_display_get_default()) {
        g_test_skip("No display available");
        return;
    }

    shell_icons_init();
    ShellCompositor *comp = mock_compositor_new();

    CompositorWorkspace ws1 = {
        .id = 100, .idx = 1, .name = g_strdup("main"),
        .is_active = TRUE, .is_focused = TRUE, .is_urgent = FALSE,
    };
    CompositorWorkspace ws2 = {
        .id = 200, .idx = 2, .name = NULL,
        .is_active = FALSE, .is_focused = FALSE, .is_urgent = FALSE,
    };
    g_array_append_val(comp->workspaces, ws1);
    g_array_append_val(comp->workspaces, ws2);

    CompositorWindow w1 = {
        .id = 10, .title = g_strdup("Initial Title"),
        .app_id = g_strdup("TestApp"), .workspace_id = 100, .is_focused = TRUE,
    };
    CompositorWindow w2 = {
        .id = 11, .title = g_strdup("Terminal"),
        .app_id = g_strdup("foot"), .workspace_id = 100, .is_focused = FALSE,
    };
    g_array_append_val(comp->windows, w1);
    g_array_append_val(comp->windows, w2);

    ShellWidget *sw = workspaces_widget_class.create(comp);
    sw->klass = &workspaces_widget_class;
    sw->mode = WIDGET_MODE_FULL;
    GtkWidget *box = g_object_ref_sink(workspaces_widget_class.get_widget(sw));
    workspaces_widget_class.enable(sw);

    GtkWidget *ws_box_before = find_first_widget_by_css(box, "workspace");
    GtkWidget *icon_btn_before = find_first_widget_by_css(box, "workspace-app-icon");
    g_assert_nonnull(ws_box_before);
    g_assert_nonnull(icon_btn_before);
    g_assert_true(gtk_widget_get_has_tooltip(icon_btn_before));
    g_assert_cmpuint(count_widgets_by_css(box, "workspace-app-icon"), ==, 2);

    g_autofree gchar *tt1 = workspaces_format_window_tooltip(comp, 10);
    g_assert_cmpstr(tt1, ==, "TestApp — Initial Title");

    /* Title-only windows_changed MUST NOT destroy/recreate workspace box or icon button */
    CompositorWindow *wptr = &g_array_index(comp->windows, CompositorWindow, 0);
    g_free(wptr->title);
    wptr->title = g_strdup("Updated Title — Coding");
    comp->wins_cb(comp, comp->wins_ud);

    GtkWidget *ws_box_after = find_first_widget_by_css(box, "workspace");
    GtkWidget *icon_btn_after = find_first_widget_by_css(box, "workspace-app-icon");
    g_assert_true(ws_box_after == ws_box_before);
    g_assert_true(icon_btn_after == icon_btn_before);

    /* Dynamic tooltip reflects updated window title */
    g_autofree gchar *tt2 = workspaces_format_window_tooltip(comp, 10);
    g_assert_cmpstr(tt2, ==, "TestApp — Updated Title — Coding");

    /* Structural change (new window) triggers rebuild */
    CompositorWindow w3 = {
        .id = 12, .title = g_strdup("Docs"),
        .app_id = g_strdup("firefox"), .workspace_id = 100, .is_focused = FALSE,
    };
    g_array_append_val(comp->windows, w3);
    comp->wins_cb(comp, comp->wins_ud);
    g_assert_cmpuint(count_widgets_by_css(box, "workspace-app-icon"), ==, 3);

    shell_widget_teardown(sw);
    g_object_unref(box);
    mock_compositor_free(comp);
    shell_icons_cleanup();
}

static void
test_launcher_pre_folded_keywords_and_direct_icons(void)
{
    if (!gtk_init_check() || !gdk_display_get_default()) {
        g_test_skip("No display available");
        return;
    }

    g_autofree gchar *alpha_path = g_build_filename(
        g_test_xdg_data, "applications", "kajo-test-alpha.desktop", NULL);
    write_dummy_file(alpha_path,
        "[Desktop Entry]\n"
        "Type=Application\n"
        "Name=KajoTestAlpha\n"
        "Keywords=UniqueCodeKeyword;Editor;\n"
        "Exec=kajo-test-alpha %U\n"
        "Icon=testapp-icon\n");

    g_autofree gchar *beta_path = g_build_filename(
        g_test_xdg_data, "applications", "kajo-test-beta.desktop", NULL);
    write_dummy_file(beta_path,
        "[Desktop Entry]\n"
        "Type=Application\n"
        "Name=KajoTestBeta\n"
        "Keywords=UniqueWebKeyword;Browser;\n"
        "Exec=kajo-test-beta %F\n"
        "Icon=testapp-icon\n");

    shell_icons_init();
    ShellCompositor *comp = mock_compositor_new();
    ShellLauncherSurface *ls = shell_launcher_surface_new(comp);
    g_assert_nonnull(ls);

    /* Find the launcher's GtkWindow via gtk_window_list_toplevels() */
    GListModel *toplevels = gtk_window_get_toplevels();
    GtkWidget *launcher_win = NULL;
    for (guint i = 0; i < g_list_model_get_n_items(toplevels); i++) {
        GtkWidget *w = g_list_model_get_item(toplevels, i);
        if (find_first_search_entry(w) != NULL && find_first_listbox(w) != NULL) {
            launcher_win = w;
            g_object_unref(w);
            break;
        }
        g_object_unref(w);
    }
    g_assert_nonnull(launcher_win);

    GtkWidget *search_entry = find_first_search_entry(launcher_win);
    GtkWidget *list_box = find_first_listbox(launcher_win);
    g_assert_nonnull(search_entry);
    g_assert_nonnull(list_box);

    /* Clear icon cache and reset stats before typing */
    GtkIconTheme *theme = gtk_icon_theme_get_for_display(gdk_display_get_default());
    g_signal_emit_by_name(theme, "changed");
    shell_icons_reset_stats();

    /* Typing case-insensitive keyword filters pre-folded keywords with ZERO desktop lookups */
    gtk_editable_set_text(GTK_EDITABLE(search_entry), "UNIQUECODEKEYWORD");
    g_signal_emit_by_name(search_entry, "search-changed");
    drain_main_context();

    GtkListBoxRow *row0 = gtk_list_box_get_row_at_index(GTK_LIST_BOX(list_box), 0);
    g_assert_nonnull(row0);
    GtkWidget *row0_lbl = find_first_label(GTK_WIDGET(row0));
    g_assert_nonnull(row0_lbl);
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(row0_lbl)), ==, "KajoTestAlpha");
    g_assert_null(gtk_list_box_get_row_at_index(GTK_LIST_BOX(list_box), 1));

    gtk_editable_set_text(GTK_EDITABLE(search_entry), "uniquewebkeyword");
    g_signal_emit_by_name(search_entry, "search-changed");
    drain_main_context();

    row0 = gtk_list_box_get_row_at_index(GTK_LIST_BOX(list_box), 0);
    g_assert_nonnull(row0);
    row0_lbl = find_first_label(GTK_WIDGET(row0));
    g_assert_nonnull(row0_lbl);
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(row0_lbl)), ==, "KajoTestBeta");

    guint d_lookups = 0, h_probes = 0;
    shell_icons_get_stats(&d_lookups, &h_probes);
    g_assert_cmpuint(d_lookups, ==, 0);

    shell_launcher_surface_destroy(ls);
    drain_main_context();
    mock_compositor_free(comp);
    shell_icons_cleanup();
}

int
main(int argc, char *argv[])
{
    g_setenv("GTK_A11Y", "none", FALSE);
    g_setenv("GSK_RENDERER", "cairo", FALSE);
    g_setenv("GIO_USE_VFS", "local", FALSE);
    g_setenv("GSETTINGS_BACKEND", "memory", FALSE);
    g_setenv("GTK_IM_MODULE", "gtk-im-context-simple", FALSE);

    g_test_xdg_data = g_dir_make_tmp("kajo-icon-widget-test-XXXXXX", NULL);
    g_assert_nonnull(g_test_xdg_data);
    g_setenv("XDG_DATA_HOME", g_test_xdg_data, TRUE);
    g_setenv("XDG_CONFIG_HOME", g_test_xdg_data, TRUE);

    g_test_init(&argc, &argv, NULL);

    g_test_add_func("/icons/cache-hit-theme-invalidation-and-fallback-miss",
                    test_icon_cache_invalidation_and_fallback_miss);
    g_test_add_func("/icons/cache-bounded-256-entries",
                    test_icon_cache_bounded_256);
    g_test_add_func("/widgets/window-dedup-app-id",
                    test_window_widget_dedup_app_id);
    g_test_add_func("/widgets/notifications-map-gated-rebuild",
                    test_notifications_map_gated_rebuild);
    g_test_add_func("/widgets/workspaces-fingerprint-and-tooltip",
                    test_workspaces_fingerprint_and_tooltip);
    g_test_add_func("/launcher/pre-folded-keywords-and-direct-icons",
                    test_launcher_pre_folded_keywords_and_direct_icons);

    int ret = g_test_run();

    rm_rf(g_test_xdg_data);
    g_free(g_test_xdg_data);
    return ret;
}
