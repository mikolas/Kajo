#include "auth_ui_helpers.h"

gboolean
kajo_auth_password_entry_has_focus(GtkWidget *window,
                                   GtkWidget *password_entry)
{
    if (!window || !password_entry)
        return FALSE;

    if (gtk_widget_get_focus_child(password_entry) != NULL)
        return TRUE;

    GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(window));
    return (focus && (focus == password_entry ||
                      gtk_widget_is_ancestor(focus, password_entry)));
}

void
kajo_auth_focus_password_entry(GtkWidget *window,
                               GtkWidget *password_entry)
{
    if (!password_entry)
        return;

    if (!kajo_auth_password_entry_has_focus(window, password_entry)) {
        gtk_widget_grab_focus(password_entry);
        gtk_editable_set_position(GTK_EDITABLE(password_entry), -1);
    }
}

void
kajo_auth_reset_password_entry(GtkWidget *password_entry,
                               gboolean   clear_text)
{
    if (!password_entry)
        return;

    /* Toggling show-peek-icon off/on forces GtkPasswordEntry's inner GtkText
     * back to masked mode (visibility = FALSE) even if the user clicked the eye icon. */
    gtk_password_entry_set_show_peek_icon(GTK_PASSWORD_ENTRY(password_entry), FALSE);
    gtk_password_entry_set_show_peek_icon(GTK_PASSWORD_ENTRY(password_entry), TRUE);

    if (clear_text)
        gtk_editable_set_text(GTK_EDITABLE(password_entry), "");
}

static void
on_logind_power_reply(GObject *source, GAsyncResult *res, gpointer user_data)
{
    const char *method = user_data;
    g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, &err);
    (void)reply;
    if (err && !g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        g_warning("auth: login1.%s failed: %s", method ? method : "?", err->message);
    }
}

void
kajo_auth_call_logind_power(GDBusConnection *system_bus,
                            const char      *method_name)
{
    if (!system_bus || !method_name)
        return;

    g_dbus_connection_call(
        system_bus,
        "org.freedesktop.login1",
        "/org/freedesktop/login1",
        "org.freedesktop.login1.Manager",
        method_name,
        g_variant_new("(b)", TRUE),
        NULL,
        G_DBUS_CALL_FLAGS_NONE,
        10000,
        NULL,
        on_logind_power_reply,
        (gpointer)method_name);
}

GtkWidget *
kajo_auth_build_hero_clock(int         margin_bottom,
                           GtkWidget **out_clock_label,
                           GtkWidget **out_date_label)
{
    GtkWidget *clock_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_halign(clock_box, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_bottom(clock_box, margin_bottom);

    GtkWidget *clock_label = gtk_label_new("00 : 00");
    gtk_widget_add_css_class(clock_label, "lock-clock-label");
    gtk_widget_set_halign(clock_label, GTK_ALIGN_CENTER);

    GtkWidget *date_label = gtk_label_new("");
    gtk_widget_add_css_class(date_label, "lock-date-label");
    gtk_widget_set_halign(date_label, GTK_ALIGN_CENTER);

    gtk_box_append(GTK_BOX(clock_box), clock_label);
    gtk_box_append(GTK_BOX(clock_box), date_label);

    if (out_clock_label) *out_clock_label = clock_label;
    if (out_date_label)  *out_date_label  = date_label;
    return clock_box;
}

GtkWidget *
kajo_auth_build_avatar_badge(void)
{
    GtkWidget *avatar_wrap = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(avatar_wrap, "lock-avatar-ring");
    gtk_widget_set_halign(avatar_wrap, GTK_ALIGN_CENTER);

    GtkWidget *user_icon = gtk_image_new_from_icon_name("tb-user-symbolic");
    gtk_image_set_pixel_size(GTK_IMAGE(user_icon), 32);
    gtk_widget_set_halign(user_icon, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(user_icon, GTK_ALIGN_CENTER);
    gtk_widget_set_hexpand(user_icon, TRUE);
    gtk_widget_set_vexpand(user_icon, TRUE);
    gtk_box_append(GTK_BOX(avatar_wrap), user_icon);
    return avatar_wrap;
}
