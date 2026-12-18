#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <gtk/gtk.h>
#include <gio/gio.h>

#define main kajo_greeter_app_main
#include "../src/greeter/main.c"
#undef main

/* Lightweight stubs for external symbols referenced by src/greeter/main.c */
const KajoThemeCfg *
kajo_config_store_acquire_theme(KajoConfigStore *store G_GNUC_UNUSED)
{
    return NULL;
}

void
kajo_theme_cfg_unref(const KajoThemeCfg *cfg G_GNUC_UNUSED)
{
}

void
shell_icons_init(void)
{
}

void
shell_icons_cleanup(void)
{
}

ShellTheme *
shell_theme_new(const char *css_path G_GNUC_UNUSED)
{
    return NULL;
}

void
shell_theme_apply(ShellTheme *theme G_GNUC_UNUSED, GdkDisplay *display G_GNUC_UNUSED)
{
}

void
shell_theme_destroy(ShellTheme *theme G_GNUC_UNUSED)
{
}

void
shell_pam_authenticate_user_async(const gchar        *username G_GNUC_UNUSED,
                                  const gchar        *password G_GNUC_UNUSED,
                                  GCancellable       *cancellable G_GNUC_UNUSED,
                                  GAsyncReadyCallback callback G_GNUC_UNUSED,
                                  gpointer            user_data G_GNUC_UNUSED)
{
}

gboolean
shell_pam_authenticate_finish(GAsyncResult *result G_GNUC_UNUSED,
                              GError      **error G_GNUC_UNUSED)
{
    return FALSE;
}

void
greetd_authenticate_and_start_async(const gchar        *socket_path G_GNUC_UNUSED,
                                    const gchar        *username G_GNUC_UNUSED,
                                    const gchar        *password G_GNUC_UNUSED,
                                    const gchar *const *cmd G_GNUC_UNUSED,
                                    const gchar *const *env G_GNUC_UNUSED,
                                    GCancellable       *cancellable G_GNUC_UNUSED,
                                    GAsyncReadyCallback callback G_GNUC_UNUSED,
                                    gpointer            user_data G_GNUC_UNUSED)
{
}

gboolean
greetd_authenticate_and_start_finish(GAsyncResult *result G_GNUC_UNUSED,
                                     GError      **error G_GNUC_UNUSED)
{
    return FALSE;
}

static void
drain_main_context(void)
{
    for (int i = 0; i < 32 && g_main_context_iteration(NULL, FALSE); i++) {
        /* drain pending GTK/GLib events */
    }
}

static void
init_test_greeter_app(GreeterApp *app, gboolean use_layer_shell)
{
    memset(app, 0, sizeof(*app));
    app->gtk_app = gtk_application_new("org.kajo.greeter.test", G_APPLICATION_NON_UNIQUE);
    g_assert_nonnull(app->gtk_app);
    GError *reg_err = NULL;
    g_assert_true(g_application_register(G_APPLICATION(app->gtk_app), NULL, &reg_err));
    g_assert_no_error(reg_err);

    app->use_layer_shell = use_layer_shell;
    app->surfaces = g_ptr_array_new_with_free_func(greeter_surface_free);

    app->users = g_ptr_array_new_with_free_func(greeter_user_free);
    GreeterUser *u = g_new0(GreeterUser, 1);
    u->username  = g_strdup("alice");
    u->real_name = g_strdup("Alice Example");
    u->home_dir  = g_strdup("/home/alice");
    u->uid       = 1000;
    g_ptr_array_add(app->users, u);

    app->sessions = g_ptr_array_new_with_free_func(greeter_session_free);
    GreeterSession *s = g_new0(GreeterSession, 1);
    s->id   = g_strdup("kajo");
    s->name = g_strdup("Kajo Desktop");
    s->exec = g_strdup("kajo-session");
    s->type = g_strdup("wayland");
    g_ptr_array_add(app->sessions, s);
}

static void
cleanup_test_greeter_app(GreeterApp *app)
{
    g_clear_pointer(&app->surfaces, g_ptr_array_unref);
    g_clear_object(&app->gtk_app);
    g_clear_pointer(&app->users, g_ptr_array_unref);
    g_clear_pointer(&app->sessions, g_ptr_array_unref);
    drain_main_context();
}

static void
test_shake_timer_window_destroy(void)
{
    GreeterApp app;
    init_test_greeter_app(&app, FALSE);

    build_greeter_surface(&app, NULL, TRUE);
    g_assert_cmpuint(app.surfaces->len, ==, 1);

    GreeterSurface *surf = g_ptr_array_index(app.surfaces, 0);
    g_assert_nonnull(surf);
    g_assert_nonnull(surf->window);
    g_assert_nonnull(surf->card);
    g_assert_null(surf->monitor);
    g_assert_cmpuint(surf->shake_timer_id, ==, 0);

    /* Start shake timer, then restart it to verify clean replacement */
    trigger_error_shake(surf);
    guint first_id = surf->shake_timer_id;
    g_assert_cmpuint(first_id, !=, 0);

    trigger_error_shake(surf);
    g_assert_cmpuint(surf->shake_timer_id, !=, 0);

    /* External window destroy must remove shake_timer_id and zero it */
    gtk_window_destroy(GTK_WINDOW(surf->window));
    drain_main_context();

    g_assert_null(surf->window);
    g_assert_null(surf->card);
    g_assert_cmpuint(surf->shake_timer_id, ==, 0);

    /* If on_shake_tick runs when surf->card is NULL, it must zero shake_timer_id */
    surf->shake_timer_id = 424242;
    g_assert_cmpint(on_shake_tick(surf), ==, G_SOURCE_REMOVE);
    g_assert_cmpuint(surf->shake_timer_id, ==, 0);

    /* Freeing surfaces must not call g_source_remove on a stale timer ID */
    cleanup_test_greeter_app(&app);
}

static void
test_monitor_hotplug_insert_index_zero(void)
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

    if (!mon0 || !mon1) {
        g_test_skip("Two monitors unavailable for index-0 insertion test");
        return;
    }

    GreeterApp app;
    init_test_greeter_app(&app, TRUE);

    g_autoptr(GListStore) store = g_list_store_new(GDK_TYPE_MONITOR);
    g_list_store_append(store, mon0);

    gulong handler_id = g_signal_connect(
        store, "items-changed", G_CALLBACK(on_monitors_changed), &app);

    /* Initial primary surface on mon0 */
    build_greeter_surface(&app, mon0, TRUE);
    g_assert_cmpuint(app.surfaces->len, ==, 1);
    GreeterSurface *s0 = greeter_find_surface_for_monitor(&app, mon0);
    g_assert_nonnull(s0);
    g_assert_true(s0->is_primary);
    g_assert_true(s0->monitor == mon0);

    /* Insert mon1 at index 0 -> store becomes [mon1, mon0].
       Existing primary surface for mon0 must remain untouched; mon1 gets a secondary surface. */
    g_list_store_insert(store, 0, mon1);
    drain_main_context();

    g_assert_cmpuint(app.surfaces->len, ==, 2);
    g_assert_true(greeter_find_surface_for_monitor(&app, mon0) == s0);
    g_assert_true(s0->is_primary);
    GreeterSurface *s1 = greeter_find_surface_for_monitor(&app, mon1);
    g_assert_nonnull(s1);
    g_assert_false(s1->is_primary);
    g_assert_true(s1->monitor == mon1);

    /* Remove mon1 at index 0 -> must destroy mon1's surface, NOT mon0's primary surface */
    g_list_store_remove(store, 0);
    drain_main_context();

    g_assert_cmpuint(app.surfaces->len, ==, 1);
    g_assert_null(greeter_find_surface_for_monitor(&app, mon1));
    g_assert_true(greeter_find_surface_for_monitor(&app, mon0) == s0);
    g_assert_nonnull(s0->window);
    g_assert_true(s0->is_primary);

    /* Insert mon1 at index 0 again, then disconnect primary mon0 ->
       surfaces rebuild so remaining mon1 becomes primary with a login card */
    g_list_store_insert(store, 0, mon1);
    drain_main_context();
    g_assert_cmpuint(app.surfaces->len, ==, 2);

    g_list_store_remove(store, 1);
    drain_main_context();

    g_assert_cmpuint(app.surfaces->len, ==, 1);
    g_assert_null(greeter_find_surface_for_monitor(&app, mon0));
    GreeterSurface *promoted = greeter_find_surface_for_monitor(&app, mon1);
    g_assert_nonnull(promoted);
    g_assert_nonnull(promoted->window);
    g_assert_nonnull(promoted->card);
    g_assert_true(promoted->is_primary);

    /* Disconnect the last remaining monitor -> surfaces empties cleanly */
    g_list_store_remove(store, 0);
    drain_main_context();
    g_assert_cmpuint(app.surfaces->len, ==, 0);

    /* Reconnect mon0 -> fresh primary surface created */
    g_list_store_append(store, mon0);
    drain_main_context();
    g_assert_cmpuint(app.surfaces->len, ==, 1);
    GreeterSurface *reconnected = greeter_find_surface_for_monitor(&app, mon0);
    g_assert_nonnull(reconnected);
    g_assert_nonnull(reconnected->window);
    g_assert_nonnull(reconnected->card);
    g_assert_true(reconnected->is_primary);

    /* Verify auth_in_progress sensitivity survives primary monitor hotplug rebuild
     * and clock timer stops when zero monitors remain. */
    greeter_schedule_clock_timer(&app);
    g_assert_cmpuint(app.clock_timer_id, !=, 0);
    set_greeter_auth_state(&app, TRUE, "Verifying credentials...", FALSE, FALSE);
    g_assert_false(gtk_widget_get_sensitive(reconnected->password_entry));

    g_list_store_append(store, mon1);
    drain_main_context();
    g_list_store_remove(store, 0); /* remove primary mon0 during active auth */
    drain_main_context();
    GreeterSurface *auth_promoted = greeter_find_surface_for_monitor(&app, mon1);
    g_assert_nonnull(auth_promoted);
    g_assert_true(auth_promoted->is_primary);
    g_assert_false(gtk_widget_get_sensitive(auth_promoted->password_entry));
    g_assert_false(gtk_widget_get_sensitive(auth_promoted->submit_btn));

    g_list_store_remove(store, 0); /* zero monitors -> clock timer must pause */
    drain_main_context();
    g_assert_cmpuint(app.clock_timer_id, ==, 0);

    g_signal_handler_disconnect(store, handler_id);
    cleanup_test_greeter_app(&app);
}

int
main(int argc, char *argv[])
{
    g_setenv("GTK_A11Y", "none", FALSE);
    g_setenv("GSK_RENDERER", "cairo", FALSE);
    g_setenv("GIO_USE_VFS", "local", FALSE);

    g_test_init(&argc, &argv, NULL);

    if (!gtk_init_check()) {
        g_test_skip("GTK4 display unavailable; skipping greeter lifecycle tests");
        return 0;
    }

    g_test_add_func("/greeter/shake-timer-window-destroy", test_shake_timer_window_destroy);
    g_test_add_func("/greeter/monitor-hotplug-insert-index-zero", test_monitor_hotplug_insert_index_zero);

    return g_test_run();
}
