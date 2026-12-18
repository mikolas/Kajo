#include <gtk/gtk.h>
#include <gio/gio.h>

#include "../src/lock/screensaver.c"

/* Lightweight stubs for external symbols referenced by screensaver.c */
static gint g_dpms_on_calls  = 0;
static gint g_dpms_off_calls = 0;

const KajoShellCfg *
shell_app_get_config(ShellApp *self)
{
    return self ? self->config : NULL;
}

gboolean
shell_app_is_dpms_off(const ShellApp *self)
{
    (void)self;
    return FALSE;
}

void
shell_app_set_screensaver_active(ShellApp *self, gboolean active)
{
    (void)self;
    (void)active;
}

void
shell_app_set_dpms_off(ShellApp *self, gboolean dpms_off)
{
    (void)self;
    (void)dpms_off;
}

void
niri_send_action(const char *action_json)
{
    if (action_json && strstr(action_json, "PowerOnMonitors"))
        g_dpms_on_calls++;
    else if (action_json && strstr(action_json, "PowerOffMonitors"))
        g_dpms_off_calls++;
}

static void
drain_main_context(void)
{
    for (int i = 0; i < 32 && g_main_context_iteration(NULL, FALSE); i++) {
        /* drain pending GTK/GLib events */
    }
}

static void
test_external_window_destroy(void)
{
    ShellScreensaver *ss = shell_screensaver_new(NULL);
    g_assert_nonnull(ss);

    shell_screensaver_start(ss);
    g_assert_true(shell_screensaver_is_active(ss));
    g_assert_cmpuint(ss->surfaces->len, >=, 1);

    ScreensaverSurface *surf = g_ptr_array_index(ss->surfaces, 0);
    g_assert_nonnull(surf);
    g_assert_nonnull(surf->window);
    g_assert_nonnull(surf->tile_box);
    g_assert_nonnull(surf->clock_label);
    g_assert_nonnull(surf->date_label);

    /* Simulate compositor zwlr_layer_surface_v1.closed destroying the GtkWindow */
    gtk_window_destroy(GTK_WINDOW(surf->window));
    drain_main_context();

    g_assert_null(surf->window);
    g_assert_null(surf->tile_box);
    g_assert_null(surf->clock_label);
    g_assert_null(surf->date_label);

    /* Tick, label drift, and motion callbacks must skip destroyed surfaces safely */
    g_assert_cmpint(on_screensaver_tick(ss), ==, G_SOURCE_REMOVE);
    g_assert_cmpuint(ss->tick_timer_id, !=, 0);
    update_screensaver_labels(ss, TRUE);
    on_screensaver_motion(NULL, 100.0, 100.0, surf);
    g_assert_true(shell_screensaver_is_active(ss));

    /* Stop and destroy must not double-destroy surf->window */
    shell_screensaver_stop(ss, TRUE);
    g_assert_false(shell_screensaver_is_active(ss));
    g_assert_cmpuint(ss->surfaces->len, ==, 0);
    g_assert_null(ss->monitors);
    g_assert_cmpuint(ss->monitors_changed_id, ==, 0);

    shell_screensaver_destroy(ss);
    drain_main_context();
}

static void
test_monitor_hotplug(void)
{
    GdkDisplay *display = gdk_display_get_default();
    g_assert_nonnull(display);

    g_autoptr(GdkMonitor) mon0 = NULL;
    g_autoptr(GdkMonitor) mon1 = NULL;

    if (gtk_layer_is_supported()) {
        GListModel *real_monitors = gdk_display_get_monitors(display);
        guint n_real = real_monitors ? g_list_model_get_n_items(real_monitors) : 0;
        if (n_real >= 1)
            mon0 = g_list_model_get_item(real_monitors, 0);
        if (n_real >= 2)
            mon1 = g_list_model_get_item(real_monitors, 1);
    } else {
        mon0 = g_object_new(GDK_TYPE_MONITOR, NULL);
        mon1 = g_object_new(GDK_TYPE_MONITOR, NULL);
    }

    if (!mon0) {
        g_test_skip("No monitor available for hotplug test");
        return;
    }

    g_autoptr(GListStore) store = g_list_store_new(GDK_TYPE_MONITOR);
    g_list_store_append(store, mon0);
    if (mon1)
        g_list_store_append(store, mon1);

    ShellScreensaver *ss = shell_screensaver_new(NULL);
    g_assert_nonnull(ss);

    ss->is_active    = TRUE;
    ss->activated_us = g_get_monotonic_time();
    ss->monitors     = g_object_ref(G_LIST_MODEL(store));
    ss->monitors_changed_id = g_signal_connect(
        store, "items-changed",
        G_CALLBACK(on_screensaver_monitors_changed), ss);

    /* Populate initial surfaces from store via reconciliation */
    on_screensaver_monitors_changed(G_LIST_MODEL(store), 0, 0,
                                    g_list_model_get_n_items(G_LIST_MODEL(store)), ss);

    if (mon1) {
        g_assert_cmpuint(ss->surfaces->len, ==, 2);
        ScreensaverSurface *s0 = find_surface_for_monitor(ss, mon0);
        ScreensaverSurface *s1 = find_surface_for_monitor(ss, mon1);
        g_assert_nonnull(s0);
        g_assert_nonnull(s1);
        g_assert_true(s0->is_primary);
        g_assert_false(s1->is_primary);

        /* Order 1: external destroy arrives BEFORE items-changed removes primary mon0 */
        gtk_window_destroy(GTK_WINDOW(s0->window));
        drain_main_context();
        g_assert_null(s0->window);
        g_assert_cmpint(on_screensaver_tick(ss), ==, G_SOURCE_REMOVE);
        g_assert_cmpuint(ss->tick_timer_id, !=, 0);

        /* Now items-changed removes mon0 -> mon1 becomes monitor 0 and is promoted */
        g_list_store_remove(store, 0);
        drain_main_context();

        g_assert_cmpuint(ss->surfaces->len, ==, 1);
        s1 = find_surface_for_monitor(ss, mon1);
        g_assert_nonnull(s1);
        g_assert_nonnull(s1->window);
        g_assert_true(s1->is_primary);

        /* Re-add mon0 as secondary monitor */
        g_list_store_append(store, mon0);
        drain_main_context();
        g_assert_cmpuint(ss->surfaces->len, ==, 2);
        s0 = find_surface_for_monitor(ss, mon0);
        s1 = find_surface_for_monitor(ss, mon1);
        g_assert_nonnull(s0);
        g_assert_nonnull(s1);
        g_assert_false(s0->is_primary);
        g_assert_true(s1->is_primary);

        /* Order 2: items-changed removes live secondary mon0 BEFORE external destroy */
        g_list_store_remove(store, 1);
        drain_main_context();
        g_assert_cmpuint(ss->surfaces->len, ==, 1);
        g_assert_null(find_surface_for_monitor(ss, mon0));
        g_assert_nonnull(find_surface_for_monitor(ss, mon1));
    } else {
        g_assert_cmpuint(ss->surfaces->len, ==, 1);
        ScreensaverSurface *s0 = find_surface_for_monitor(ss, mon0);
        g_assert_nonnull(s0);
        g_assert_true(s0->is_primary);
    }

    /* Disconnect the last remaining monitor -> zero monitors remaining */
    g_list_store_remove(store, 0);
    drain_main_context();
    g_assert_true(shell_screensaver_is_active(ss));
    g_assert_cmpuint(ss->surfaces->len, ==, 0);
    g_assert_cmpuint(ss->tick_timer_id, ==, 0);
    g_assert_cmpint(on_screensaver_tick(ss), ==, G_SOURCE_REMOVE);
    g_assert_cmpuint(ss->tick_timer_id, ==, 0);

    /* Reconnect a monitor -> fresh primary surface created */
    g_list_store_append(store, mon0);
    drain_main_context();
    g_assert_cmpuint(ss->surfaces->len, ==, 1);
    ScreensaverSurface *reconnected = find_surface_for_monitor(ss, mon0);
    g_assert_nonnull(reconnected);
    g_assert_nonnull(reconnected->window);
    g_assert_true(reconnected->is_primary);

    /* Stop disconnects items-changed so later monitor changes do not touch ss */
    shell_screensaver_stop(ss, TRUE);
    g_assert_null(ss->monitors);
    g_assert_cmpuint(ss->monitors_changed_id, ==, 0);
    g_assert_cmpuint(ss->surfaces->len, ==, 0);

    shell_screensaver_destroy(ss);

    /* Mutating store after destroy must not trigger stale callbacks */
    g_list_store_remove(store, 0);
    g_list_store_append(store, mon0);
    drain_main_context();
}

static void
test_repeated_start_stop(void)
{
    ShellScreensaver *ss = shell_screensaver_new(NULL);
    g_assert_nonnull(ss);

    for (int cycle = 0; cycle < 3; cycle++) {
        shell_screensaver_start(ss);
        g_assert_true(shell_screensaver_is_active(ss));
        g_assert_cmpuint(ss->surfaces->len, >=, 1);
        g_assert_nonnull(ss->monitors);
        g_assert_cmpuint(ss->monitors_changed_id, !=, 0);
        g_assert_cmpint(on_screensaver_tick(ss), ==, G_SOURCE_REMOVE);
        g_assert_cmpuint(ss->tick_timer_id, !=, 0);

        /* Second start while active must be a no-op */
        gulong saved_handler_id = ss->monitors_changed_id;
        shell_screensaver_start(ss);
        g_assert_cmpuint(ss->monitors_changed_id, ==, saved_handler_id);

        shell_screensaver_stop(ss, TRUE);
        g_assert_false(shell_screensaver_is_active(ss));
        g_assert_cmpuint(ss->surfaces->len, ==, 0);
        g_assert_null(ss->monitors);
        g_assert_cmpuint(ss->monitors_changed_id, ==, 0);
        g_assert_cmpuint(ss->tick_timer_id, ==, 0);
    }

    shell_screensaver_destroy(ss);
    drain_main_context();
}

static void
test_stop_without_dpms_wake(void)
{
    g_dpms_on_calls = 0;
    g_dpms_off_calls = 0;

    ShellScreensaver *ss = shell_screensaver_new(NULL);
    g_assert_nonnull(ss);

    shell_screensaver_start(ss);
    g_assert_true(shell_screensaver_is_active(ss));

    shell_screensaver_set_dpms_off(ss, TRUE);
    g_assert_true(ss->dpms_off);

    /* Idle/suspend lock path stops screensaver with wake_dpms = FALSE:
     * must NOT emit PowerOnMonitors and must preserve dpms_off = TRUE. */
    shell_screensaver_stop(ss, FALSE);
    g_assert_false(shell_screensaver_is_active(ss));
    g_assert_true(ss->dpms_off);
    g_assert_cmpint(g_dpms_on_calls, ==, 0);

    shell_screensaver_destroy(ss);
    drain_main_context();
}

int
main(int argc, char *argv[])
{
    g_setenv("GTK_A11Y", "none", FALSE);
    g_setenv("GSK_RENDERER", "cairo", FALSE);
    g_setenv("GIO_USE_VFS", "local", FALSE);

    g_test_init(&argc, &argv, NULL);

    if (!gtk_init_check()) {
        g_test_skip("GTK4 display unavailable; skipping screensaver lifecycle tests");
        return 0;
    }

    g_test_add_func("/screensaver/external-window-destroy", test_external_window_destroy);
    g_test_add_func("/screensaver/monitor-hotplug", test_monitor_hotplug);
    g_test_add_func("/screensaver/repeated-start-stop", test_repeated_start_stop);
    g_test_add_func("/screensaver/stop-without-dpms-wake", test_stop_without_dpms_wake);

    return g_test_run();
}
