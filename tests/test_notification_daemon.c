#include <gio/gio.h>
#include <gtk/gtk.h>
#include <string.h>

#include "../src/notifications/daemon.c"

/* Lightweight stubs for external shell symbols referenced by daemon.c */
static gint g_focus_app_calls = 0;

GtkWidget *
shell_icons_create_app_icon_widget(const gchar *app_id, gint size)
{
    GtkWidget *img = gtk_image_new_from_icon_name(
        (app_id && *app_id) ? app_id : "preferences-system-notifications-symbolic");
    if (size > 0)
        gtk_image_set_pixel_size(GTK_IMAGE(img), size);
    return img;
}

ShellCompositor *
shell_app_get_compositor(ShellApp *self G_GNUC_UNUSED)
{
    return NULL;
}

gboolean
shell_app_is_session_active(const ShellApp *self G_GNUC_UNUSED)
{
    return TRUE;
}

void
shell_compositor_focus_app(ShellCompositor *compositor G_GNUC_UNUSED,
                           const gchar     *app_name G_GNUC_UNUSED,
                           const gchar     *desktop_entry G_GNUC_UNUSED,
                           const gchar     *app_icon G_GNUC_UNUSED)
{
    g_focus_app_calls++;
}

/* ─── Helpers ─── */

static void
drain_main_context(void)
{
    GMainContext *ctx = g_main_context_default();
    for (int i = 0; i < 64 && g_main_context_iteration(ctx, FALSE); i++) {
        /* drain pending GLib/GTK events */
    }
}

static gboolean
quit_loop_cb(gpointer data)
{
    GMainLoop *loop = data;
    if (loop && g_main_loop_is_running(loop))
        g_main_loop_quit(loop);
    return G_SOURCE_REMOVE;
}

typedef struct {
    GVariant  *result;
    GError    *error;
    gboolean   done;
    GMainLoop *loop;
} SyncOnLoopCall;

static void
on_sync_on_loop_ready(GObject *src, GAsyncResult *res, gpointer user_data)
{
    SyncOnLoopCall *c = user_data;
    c->result = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, &c->error);
    c->done = TRUE;
    if (c->loop && g_main_loop_is_running(c->loop))
        g_main_loop_quit(c->loop);
}

static GVariant *
dbus_call_on_mainloop(GDBusConnection    *conn,
                      const char         *bus_name,
                      const char         *object_path,
                      const char         *interface_name,
                      const char         *method_name,
                      GVariant           *parameters,
                      const GVariantType *reply_type,
                      GError            **error)
{
    SyncOnLoopCall c = { .loop = g_main_loop_new(NULL, FALSE) };
    g_dbus_connection_call(conn, bus_name, object_path, interface_name, method_name,
                           parameters, reply_type, G_DBUS_CALL_FLAGS_NONE, 5000, NULL,
                           on_sync_on_loop_ready, &c);
    guint tid = g_timeout_add(5000, quit_loop_cb, c.loop);
    if (!c.done)
        g_main_loop_run(c.loop);
    g_source_remove(tid);
    g_main_loop_unref(c.loop);
    if (c.error)
        g_propagate_error(error, c.error);
    return c.result;
}

static ShellNotificationToast *
make_test_toast(ShellNotificationDaemon *daemon,
                guint32                  id,
                const gchar             *summary,
                const gchar             *body)
{
    ShellNotificationToast *toast = g_new0(ShellNotificationToast, 1);
    toast->id = id;
    toast->urgency = 1;
    toast->app_name = g_strdup("TestApp");
    toast->desktop_entry = g_strdup("org.example.Test");
    toast->summary = g_strdup(summary);
    toast->body = g_strdup(body);
    toast->app_icon = g_strdup("preferences-system-notifications-symbolic");
    toast->expire_timeout = 5000;
    toast->daemon = daemon;
    g_ptr_array_add(daemon->toasts, toast);
    return toast;
}

static guint
count_box_children(GtkWidget *box)
{
    guint count = 0;
    for (GtkWidget *child = gtk_widget_get_first_child(box);
         child != NULL;
         child = gtk_widget_get_next_sibling(child)) {
        count++;
    }
    return count;
}

/* ─── 1. GTestDBus registration, method calls, signals, and teardown ─── */

typedef struct {
    gboolean   received;
    guint32    id;
    guint32    reason;
    GMainLoop *loop;
} ClosedSignalState;

static void
on_notification_closed_signal(GDBusConnection *conn G_GNUC_UNUSED,
                              const char      *sender G_GNUC_UNUSED,
                              const char      *object_path G_GNUC_UNUSED,
                              const char      *interface_name G_GNUC_UNUSED,
                              const char      *signal_name G_GNUC_UNUSED,
                              GVariant        *parameters,
                              gpointer         user_data)
{
    ClosedSignalState *st = user_data;
    g_variant_get(parameters, "(uu)", &st->id, &st->reason);
    st->received = TRUE;
    if (st->loop && g_main_loop_is_running(st->loop))
        g_main_loop_quit(st->loop);
}

static void
test_dbus_registration_and_teardown(void)
{
    g_autoptr(GTestDBus) bus = g_test_dbus_new(G_TEST_DBUS_NONE);
    g_test_dbus_up(bus);

    g_autoptr(GError) err = NULL;
    const char *addr = g_test_dbus_get_bus_address(bus);
    g_assert_nonnull(addr);

    g_autoptr(GDBusConnection) server_conn = g_dbus_connection_new_for_address_sync(
        addr,
        G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT | G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION,
        NULL, NULL, &err);
    g_assert_no_error(err);
    g_assert_nonnull(server_conn);

    g_autoptr(GDBusConnection) client_conn = g_dbus_connection_new_for_address_sync(
        addr,
        G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT | G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION,
        NULL, NULL, &err);
    g_assert_no_error(err);
    g_assert_nonnull(client_conn);

    ShellNotificationDaemon *daemon = shell_notification_daemon_new_for_connection(server_conn);
    g_assert_nonnull(daemon);
    g_assert_true(daemon->bus == server_conn);
    g_assert_cmpuint(daemon->reg_id, !=, 0);

    /* Duplicate bus-acquired callback must not re-register or leak reg_id */
    guint orig_reg_id = daemon->reg_id;
    on_notifications_bus_acquired(server_conn, NOTIFICATIONS_BUS_NAME, daemon);
    g_assert_cmpuint(daemon->reg_id, ==, orig_reg_id);

    const char *server_name = g_dbus_connection_get_unique_name(server_conn);
    g_assert_nonnull(server_name);

    /* GetServerInformation */
    g_autoptr(GVariant) info = dbus_call_on_mainloop(
        client_conn, server_name,
        NOTIFICATIONS_OBJECT_PATH, NOTIFICATIONS_INTERFACE,
        "GetServerInformation", NULL, G_VARIANT_TYPE("(ssss)"), &err);
    g_assert_no_error(err);
    g_assert_nonnull(info);

    const char *name = NULL, *vendor = NULL, *ver = NULL, *spec = NULL;
    g_variant_get(info, "(&s&s&s&s)", &name, &vendor, &ver, &spec);
    g_assert_cmpstr(name, ==, "kajo");
    g_assert_cmpstr(vendor, ==, "mikolas");
    g_assert_cmpstr(spec, ==, "1.2");

    /* GetCapabilities */
    g_autoptr(GVariant) caps = dbus_call_on_mainloop(
        client_conn, server_name,
        NOTIFICATIONS_OBJECT_PATH, NOTIFICATIONS_INTERFACE,
        "GetCapabilities", NULL, G_VARIANT_TYPE("(as)"), &err);
    g_assert_no_error(err);
    g_assert_nonnull(caps);

    /* Enable DND so Notify runs cleanly headless without creating a GTK window */
    shell_notification_daemon_set_dnd(daemon, TRUE);

    GVariantBuilder actions_b;
    g_variant_builder_init(&actions_b, G_VARIANT_TYPE("as"));
    GVariantBuilder hints_b;
    g_variant_builder_init(&hints_b, G_VARIANT_TYPE("a{sv}"));

    g_autoptr(GVariant) notify_res = dbus_call_on_mainloop(
        client_conn, server_name,
        NOTIFICATIONS_OBJECT_PATH, NOTIFICATIONS_INTERFACE,
        "Notify",
        g_variant_new("(susss@as@a{sv}i)",
                      "TestApp", (guint32)0, "", "Summary Only", "",
                      g_variant_builder_end(&actions_b),
                      g_variant_builder_end(&hints_b),
                      (gint32)3000),
        G_VARIANT_TYPE("(u)"),
        &err);
    g_assert_no_error(err);
    g_assert_nonnull(notify_res);

    guint32 notif_id = 0;
    g_variant_get(notify_res, "(u)", &notif_id);
    g_assert_cmpuint(notif_id, >, 0);

    const GPtrArray *hist = shell_notification_daemon_get_history(daemon);
    g_assert_nonnull(hist);
    g_assert_cmpuint(hist->len, ==, 1);
    const ShellNotificationItem *item = g_ptr_array_index(hist, 0);
    g_assert_cmpstr(item->summary, ==, "Summary Only");
    g_assert_cmpstr(item->body, ==, "");

    /* CloseNotification emits NotificationClosed signal */
    ClosedSignalState sig = { .loop = g_main_loop_new(NULL, FALSE) };
    guint sub_id = g_dbus_connection_signal_subscribe(
        client_conn, server_name,
        NOTIFICATIONS_INTERFACE, "NotificationClosed", NOTIFICATIONS_OBJECT_PATH,
        NULL, G_DBUS_SIGNAL_FLAGS_NONE,
        on_notification_closed_signal, &sig, NULL);

    g_autoptr(GVariant) close_res = dbus_call_on_mainloop(
        client_conn, server_name,
        NOTIFICATIONS_OBJECT_PATH, NOTIFICATIONS_INTERFACE,
        "CloseNotification",
        g_variant_new("(u)", notif_id),
        NULL, &err);
    g_assert_no_error(err);
    g_assert_nonnull(close_res);

    if (!sig.received) {
        guint tid = g_timeout_add(3000, quit_loop_cb, sig.loop);
        g_main_loop_run(sig.loop);
        g_source_remove(tid);
    }
    g_dbus_connection_signal_unsubscribe(client_conn, sub_id);
    g_main_loop_unref(sig.loop);

    g_assert_true(sig.received);
    g_assert_cmpuint(sig.id, ==, notif_id);
    g_assert_cmpuint(sig.reason, ==, 3);

    /* Destroy unregisters the object before releasing the connection ref */
    shell_notification_daemon_destroy(daemon);
    drain_main_context();

    g_autoptr(GVariant) after_destroy = dbus_call_on_mainloop(
        client_conn, server_name,
        NOTIFICATIONS_OBJECT_PATH, NOTIFICATIONS_INTERFACE,
        "GetServerInformation", NULL, G_VARIANT_TYPE("(ssss)"), &err);
    g_assert_null(after_destroy);
    g_assert_nonnull(err);
    g_clear_error(&err);

    g_test_dbus_down(bus);
}

static void
test_dbus_name_lost_and_early_destroy(void)
{
    /* Destroy immediately after shell_notification_daemon_new() before bus acquisition */
    ShellNotificationDaemon *early = shell_notification_daemon_new();
    g_assert_nonnull(early);
    g_assert_null(early->bus);
    g_assert_cmpuint(early->reg_id, ==, 0);
    shell_notification_daemon_destroy(early);
    drain_main_context();

    /* Name-lost unregisters object and releases GDBusConnection reference */
    g_autoptr(GTestDBus) bus = g_test_dbus_new(G_TEST_DBUS_NONE);
    g_test_dbus_up(bus);

    g_autoptr(GError) err = NULL;
    const char *addr = g_test_dbus_get_bus_address(bus);
    g_autoptr(GDBusConnection) server_conn = g_dbus_connection_new_for_address_sync(
        addr,
        G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT | G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION,
        NULL, NULL, &err);
    g_assert_no_error(err);

    g_autoptr(GDBusConnection) client_conn = g_dbus_connection_new_for_address_sync(
        addr,
        G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT | G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION,
        NULL, NULL, &err);
    g_assert_no_error(err);

    ShellNotificationDaemon *daemon = shell_notification_daemon_new_for_connection(server_conn);
    g_assert_nonnull(daemon);
    g_assert_nonnull(daemon->bus);
    g_assert_cmpuint(daemon->reg_id, !=, 0);

    on_notifications_name_lost(server_conn, NOTIFICATIONS_BUS_NAME, daemon);
    g_assert_null(daemon->bus);
    g_assert_cmpuint(daemon->reg_id, ==, 0);

    const char *server_name = g_dbus_connection_get_unique_name(server_conn);
    g_autoptr(GVariant) after_lost = dbus_call_on_mainloop(
        client_conn, server_name,
        NOTIFICATIONS_OBJECT_PATH, NOTIFICATIONS_INTERFACE,
        "GetServerInformation", NULL, G_VARIANT_TYPE("(ssss)"), &err);
    g_assert_null(after_lost);
    g_assert_nonnull(err);
    g_clear_error(&err);

    /* Emitting signals after name-lost is a safe no-op */
    shell_notification_daemon_emit_notification_closed(daemon, 1, 2);
    shell_notification_daemon_emit_action_invoked(daemon, 1, "default");

    shell_notification_daemon_destroy(daemon);
    g_test_dbus_down(bus);
}

/* ─── 2. Deferred idle-free lifecycle (headless-safe) ─── */

static void
test_deferred_idle_free_headless(void)
{
    /* Case A: idle callback dispatches before daemon teardown */
    ShellNotificationDaemon *daemon = notification_daemon_alloc();
    g_assert_nonnull(daemon);

    ShellNotificationToast *t1 = make_test_toast(daemon, 1, "Click dismiss", "");
    g_assert_cmpuint(daemon->toasts->len, ==, 1);
    g_assert_cmpuint(daemon->pending_free_toasts->len, ==, 0);

    on_toast_card_released(NULL, 1, 0.0, 0.0, t1);
    g_assert_cmpuint(daemon->toasts->len, ==, 0);
    g_assert_cmpuint(daemon->pending_free_toasts->len, ==, 1);
    g_assert_cmpuint(t1->idle_free_id, !=, 0);

    /* Dispatch idle free */
    drain_main_context();
    g_assert_cmpuint(daemon->pending_free_toasts->len, ==, 0);

    /* Case B: daemon destroyed BEFORE deferred idle callback runs */
    ShellNotificationToast *t2 = make_test_toast(daemon, 2, "Teardown before idle", "body");
    on_toast_card_released(NULL, 1, 0.0, 0.0, t2);
    g_assert_cmpuint(daemon->toasts->len, ==, 0);
    g_assert_cmpuint(daemon->pending_free_toasts->len, ==, 1);
    g_assert_cmpuint(t2->idle_free_id, !=, 0);

    shell_notification_daemon_destroy(daemon);

    /* Drain main context to verify the cancelled idle source does not fire (no UAF) */
    drain_main_context();
}

/* ─── 3. GTK toast widget tests (guarded by gtk_init_check) ─── */

static gboolean
has_gtk_display(void)
{
    if (!g_getenv("DISPLAY") && !g_getenv("WAYLAND_DISPLAY"))
        return FALSE;
    return gtk_init_check() && gdk_display_get_default() != NULL;
}

static void
test_gtk_empty_body_toast_no_leak(void)
{
    if (!has_gtk_display()) {
        g_test_skip("No display available for GTK toast widget test");
        return;
    }

    ShellNotificationDaemon *daemon = notification_daemon_alloc();
    g_assert_nonnull(daemon);

    /* Empty string body -> vbox must have only app_lbl and summary_lbl */
    ShellNotificationToast *t_empty = make_test_toast(daemon, 10, "Empty body", "");
    create_notification_toast_card(daemon, t_empty);
    g_assert_nonnull(t_empty->toast_window);
    GtkWidget *card1 = gtk_window_get_child(GTK_WINDOW(t_empty->toast_window));
    g_assert_nonnull(card1);
    GtkWidget *icon1 = gtk_widget_get_first_child(card1);
    GtkWidget *vbox1 = gtk_widget_get_next_sibling(icon1);
    g_assert_nonnull(vbox1);
    g_assert_cmpuint(count_box_children(vbox1), ==, 2);

    /* NULL body -> vbox must have only app_lbl and summary_lbl */
    ShellNotificationToast *t_null = make_test_toast(daemon, 11, "Null body", NULL);
    create_notification_toast_card(daemon, t_null);
    g_assert_nonnull(t_null->toast_window);
    GtkWidget *card2 = gtk_window_get_child(GTK_WINDOW(t_null->toast_window));
    GtkWidget *vbox2 = gtk_widget_get_next_sibling(gtk_widget_get_first_child(card2));
    g_assert_cmpuint(count_box_children(vbox2), ==, 2);

    /* Non-empty body -> vbox must have app_lbl, summary_lbl, and body_lbl */
    ShellNotificationToast *t_full = make_test_toast(daemon, 12, "With body", "Detailed message");
    create_notification_toast_card(daemon, t_full);
    g_assert_nonnull(t_full->toast_window);
    GtkWidget *card3 = gtk_window_get_child(GTK_WINDOW(t_full->toast_window));
    GtkWidget *vbox3 = gtk_widget_get_next_sibling(gtk_widget_get_first_child(card3));
    g_assert_cmpuint(count_box_children(vbox3), ==, 3);

    shell_notification_daemon_destroy(daemon);
    drain_main_context();
}

static void
test_gtk_deferred_idle_free_window_teardown(void)
{
    if (!has_gtk_display()) {
        g_test_skip("No display available for GTK toast window teardown test");
        return;
    }

    /* Case A: click dismiss -> idle dispatches -> window destroyed cleanly */
    ShellNotificationDaemon *d1 = notification_daemon_alloc();
    ShellNotificationToast *t1 = make_test_toast(d1, 20, "Click idle", "");
    create_notification_toast_card(d1, t1);
    gpointer win1 = t1->toast_window;
    g_object_add_weak_pointer(G_OBJECT(win1), &win1);

    on_toast_card_released(NULL, 1, 0.0, 0.0, t1);
    g_assert_cmpuint(d1->toasts->len, ==, 0);
    g_assert_cmpuint(d1->pending_free_toasts->len, ==, 1);

    drain_main_context();
    g_assert_cmpuint(d1->pending_free_toasts->len, ==, 0);
    g_assert_null(win1);
    shell_notification_daemon_destroy(d1);

    /* Case B: click + swipe dismiss -> daemon destroyed BEFORE idle dispatches */
    ShellNotificationDaemon *d2 = notification_daemon_alloc();
    ShellNotificationToast *t_click = make_test_toast(d2, 21, "Pending click", "");
    create_notification_toast_card(d2, t_click);
    gpointer win_click = t_click->toast_window;
    g_object_add_weak_pointer(G_OBJECT(win_click), &win_click);

    ShellNotificationToast *t_swipe = make_test_toast(d2, 22, "Pending swipe", "Body");
    create_notification_toast_card(d2, t_swipe);
    gpointer win_swipe = t_swipe->toast_window;
    g_object_add_weak_pointer(G_OBJECT(win_swipe), &win_swipe);

    on_toast_card_released(NULL, 1, 0.0, 0.0, t_click);

    /* Find the GtkGestureSwipe controller attached to t_swipe's card */
    GtkWidget *swipe_card = gtk_window_get_child(GTK_WINDOW(t_swipe->toast_window));
    g_autoptr(GListModel) controllers = gtk_widget_observe_controllers(swipe_card);
    GtkGestureSwipe *swipe_gesture = NULL;
    guint n_ctrl = g_list_model_get_n_items(controllers);
    for (guint i = 0; i < n_ctrl; i++) {
        g_autoptr(GObject) ctrl = g_list_model_get_item(controllers, i);
        if (GTK_IS_GESTURE_SWIPE(ctrl)) {
            swipe_gesture = GTK_GESTURE_SWIPE(ctrl);
            break;
        }
    }
    g_assert_nonnull(swipe_gesture);
    on_toast_card_swiped(swipe_gesture, 320.0, 0.0, t_swipe);

    g_assert_cmpuint(d2->toasts->len, ==, 0);
    g_assert_cmpuint(d2->pending_free_toasts->len, ==, 2);

    /* Destroy daemon BEFORE idle callbacks run */
    shell_notification_daemon_destroy(d2);
    drain_main_context();

    g_assert_null(win_click);
    g_assert_null(win_swipe);
}

int
main(int argc, char *argv[])
{
    g_setenv("GTK_A11Y", "none", FALSE);
    g_setenv("GIO_USE_VFS", "local", TRUE);
    g_setenv("GIO_USE_PORTALS", "0", FALSE);
    g_setenv("GTK_USE_PORTAL", "0", FALSE);
    g_unsetenv("DBUS_SESSION_BUS_ADDRESS");

    g_test_init(&argc, &argv, NULL);

    /* Run GTK tests before GTestDBus tests (g_test_dbus_up unsets DISPLAY). */
    g_test_add_func("/notification-daemon/gtk-empty-body-toast-no-leak",
                    test_gtk_empty_body_toast_no_leak);
    g_test_add_func("/notification-daemon/gtk-deferred-idle-free-window-teardown",
                    test_gtk_deferred_idle_free_window_teardown);
    g_test_add_func("/notification-daemon/deferred-idle-free-headless",
                    test_deferred_idle_free_headless);
    g_test_add_func("/notification-daemon/dbus-registration-and-teardown",
                    test_dbus_registration_and_teardown);
    g_test_add_func("/notification-daemon/dbus-name-lost-and-early-destroy",
                    test_dbus_name_lost_and_early_destroy);
    return g_test_run();
}
