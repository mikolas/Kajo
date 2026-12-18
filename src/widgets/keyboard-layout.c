#include <gtk/gtk.h>
#include "widget.h"
#include "../compositor/compositor.h"

#define MAX_LAYOUTS 16

typedef struct {
    ShellWidget      base;
    GtkWidget       *button;
    GtkWidget       *popover;
    GtkWidget       *panel_label;
    GtkWidget       *icon_img;
    GtkWidget       *badge_label;
    GtkWidget       *layouts_box;
    GtkWidget       *settings_btn;
    GtkWidget       *radio_buttons[MAX_LAYOUTS];
    gint             num_radios;
    ShellCompositor *compositor;
    gboolean         updating;
} KeyboardLayoutWidget;

static void keyboard_layout_rebuild_radios(KeyboardLayoutWidget *kl);

static void on_kl_settings_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KeyboardLayoutWidget *kl = user_data;
    shell_spawn_settings("panel", kl ? kl->popover : NULL);
}

static void keyboard_layout_update_panel(KeyboardLayoutWidget *kl)
{
    if (!kl->compositor) {
        gtk_label_set_text(GTK_LABEL(kl->panel_label), "??");
        if (kl->badge_label)
            gtk_label_set_text(GTK_LABEL(kl->badge_label), "[ -- ]");
        return;
    }

    const CompositorKeyboardLayouts *layouts = shell_compositor_get_keyboard_layouts(kl->compositor);
    if (!layouts || !layouts->names ||
        layouts->current_idx >= g_strv_length(layouts->names) ||
        !layouts->names[layouts->current_idx]) {
        gtk_label_set_text(GTK_LABEL(kl->panel_label), "??");
        if (kl->badge_label)
            gtk_label_set_text(GTK_LABEL(kl->badge_label), "[ -- ]");
        return;
    }

    const gchar *name = layouts->names[layouts->current_idx];

    /* Derive short name: first 2 chars uppercase */
    gchar short_name[3] = {0};
    if (name[0] != '\0') {
        short_name[0] = (gchar)g_ascii_toupper(name[0]);
        if (name[1] != '\0')
            short_name[1] = (gchar)g_ascii_toupper(name[1]);
    }

    gtk_label_set_text(GTK_LABEL(kl->panel_label), short_name);
    if (kl->badge_label) {
        g_autofree gchar *badge = g_strdup_printf("[ %s ]", short_name[0] ? short_name : "--");
        gtk_label_set_text(GTK_LABEL(kl->badge_label), badge);
        gtk_widget_add_css_class(kl->badge_label, "active");
    }
    shell_widget_apply_mode_visibility(kl->base.mode, kl->icon_img, kl->panel_label);

    /* Update radio selection */
    if (kl->num_radios > 0 && layouts->current_idx < kl->num_radios) {
        kl->updating = TRUE;
        gtk_check_button_set_active(
            GTK_CHECK_BUTTON(kl->radio_buttons[layouts->current_idx]), TRUE);
        kl->updating = FALSE;
    }
}

static void on_radio_toggled(GtkCheckButton *btn, gpointer user_data)
{
    KeyboardLayoutWidget *kl = user_data;
    if (kl->updating)
        return;
    if (!gtk_check_button_get_active(btn))
        return;

    /* Find which index this radio is */
    for (gint i = 0; i < kl->num_radios; i++) {
        if (kl->radio_buttons[i] == (GtkWidget *)btn) {
            shell_compositor_switch_keyboard_layout_idx(kl->compositor, (guint8)i);
            break;
        }
    }
}

static void keyboard_layout_rebuild_radios(KeyboardLayoutWidget *kl)
{
    kl->updating = TRUE;
    for (gint i = 0; i < kl->num_radios; i++) {
        if (kl->radio_buttons[i])
            g_signal_handlers_disconnect_by_data(kl->radio_buttons[i], kl);
    }

    /* Remove existing children */
    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(kl->layouts_box)) != NULL)
        gtk_box_remove(GTK_BOX(kl->layouts_box), child);

    kl->num_radios = 0;
    memset(kl->radio_buttons, 0, sizeof(kl->radio_buttons));
    kl->updating = FALSE;

    if (!kl->compositor)
        return;

    const CompositorKeyboardLayouts *layouts = shell_compositor_get_keyboard_layouts(kl->compositor);
    if (!layouts || !layouts->names || !layouts->names[0]) {
        GtkWidget *empty = gtk_label_new("No keyboard layouts reported");
        gtk_widget_add_css_class(empty, "empty-state-label");
        gtk_box_append(GTK_BOX(kl->layouts_box), empty);
        return;
    }

    GtkWidget *first_radio = NULL;
    for (gint i = 0; layouts->names[i] != NULL && i < MAX_LAYOUTS; i++) {
        GtkWidget *radio = gtk_check_button_new_with_label(layouts->names[i]);
        if (first_radio)
            gtk_check_button_set_group(GTK_CHECK_BUTTON(radio), GTK_CHECK_BUTTON(first_radio));
        else
            first_radio = radio;

        g_signal_connect(radio, "toggled", G_CALLBACK(on_radio_toggled), kl);
        gtk_box_append(GTK_BOX(kl->layouts_box), radio);
        kl->radio_buttons[i] = radio;
        kl->num_radios++;
    }

    /* Select current */
    if (layouts->current_idx < kl->num_radios) {
        kl->updating = TRUE;
        gtk_check_button_set_active(
            GTK_CHECK_BUTTON(kl->radio_buttons[layouts->current_idx]), TRUE);
        kl->updating = FALSE;
    }
}

static void on_keyboard_layout_changed(ShellCompositor *compositor G_GNUC_UNUSED, gpointer userdata)
{
    KeyboardLayoutWidget *kl = userdata;

    /* Check if layouts list changed (compare count capped to MAX_LAYOUTS and names) */
    const CompositorKeyboardLayouts *layouts = shell_compositor_get_keyboard_layouts(kl->compositor);
    if (layouts && layouts->names) {
        gint count = 0;
        while (layouts->names[count] && count < MAX_LAYOUTS) count++;
        gboolean needs_rebuild = (count != kl->num_radios);
        if (!needs_rebuild) {
            for (gint i = 0; i < count; i++) {
                const gchar *cur = kl->radio_buttons[i]
                    ? gtk_check_button_get_label(GTK_CHECK_BUTTON(kl->radio_buttons[i]))
                    : NULL;
                if (g_strcmp0(cur, layouts->names[i]) != 0) {
                    needs_rebuild = TRUE;
                    break;
                }
            }
        }
        if (needs_rebuild)
            keyboard_layout_rebuild_radios(kl);
    } else if (kl->num_radios > 0) {
        keyboard_layout_rebuild_radios(kl);
    }

    keyboard_layout_update_panel(kl);
}

/* --- Widget interface --- */

static ShellWidget *keyboard_layout_create(ShellCompositor *compositor)
{
    KeyboardLayoutWidget *kl = g_new0(KeyboardLayoutWidget, 1);
    kl->compositor = compositor;

    /* Panel button child hbox */
    kl->icon_img = gtk_image_new_from_icon_name("fl-keyboard-symbolic");
    kl->panel_label = gtk_label_new("??");
    GtkWidget *hbox = shell_widget_pack_bar_box(kl->icon_img, kl->panel_label);

    /* Menu button */
    kl->button = gtk_menu_button_new();
    gtk_menu_button_set_has_frame(GTK_MENU_BUTTON(kl->button), FALSE);
    gtk_menu_button_set_child(GTK_MENU_BUTTON(kl->button), hbox);
    gtk_widget_add_css_class(kl->button, "flat");
    gtk_widget_add_css_class(kl->button, "shell-widget");
    gtk_widget_add_css_class(kl->button, "shell-widget-keyboard-layout");

    /* 3-Zone Popover */
    GtkWidget *footer = NULL;
    kl->popover = GTK_WIDGET(shell_widget_create_popover_shell(
        "popover-compact", "KEYBOARD LAYOUT", "[ -- ]",
        &kl->badge_label, &kl->layouts_box, &footer));

    kl->settings_btn = gtk_button_new_with_label("PANEL & INPUT SETTINGS");
    gtk_widget_set_hexpand(kl->settings_btn, TRUE);
    gtk_widget_set_halign(kl->settings_btn, GTK_ALIGN_END);
    gtk_widget_set_valign(kl->settings_btn, GTK_ALIGN_CENTER);
    g_signal_connect(kl->settings_btn, "clicked", G_CALLBACK(on_kl_settings_clicked), kl);
    gtk_box_append(GTK_BOX(footer), kl->settings_btn);

    gtk_menu_button_set_popover(GTK_MENU_BUTTON(kl->button), kl->popover);

    return (ShellWidget *)kl;
}

static void keyboard_layout_destroy(ShellWidget *widget)
{
    KeyboardLayoutWidget *kl = (KeyboardLayoutWidget *)widget;
    if (kl) {
        kl->updating = TRUE;
        if (kl->settings_btn)
            g_signal_handlers_disconnect_by_data(kl->settings_btn, kl);
        for (gint i = 0; i < kl->num_radios; i++) {
            if (kl->radio_buttons[i])
                g_signal_handlers_disconnect_by_data(kl->radio_buttons[i], kl);
        }
        if (kl->compositor) {
            shell_compositor_remove_callbacks(kl->compositor, kl);
        }
        g_free(kl);
    }
}

static GtkWidget *keyboard_layout_get_widget(ShellWidget *widget)
{
    return ((KeyboardLayoutWidget *)widget)->button;
}

static void keyboard_layout_enable(ShellWidget *widget)
{
    KeyboardLayoutWidget *kl = (KeyboardLayoutWidget *)widget;
    if (kl) {
        if (kl->icon_img)
            gtk_image_set_pixel_size(GTK_IMAGE(kl->icon_img), shell_widget_get_icon_size(widget));
        shell_widget_apply_mode_visibility(widget->mode, kl->icon_img, kl->panel_label);
    }

    if (kl && kl->compositor) {
        shell_compositor_on_keyboard_layout_changed(kl->compositor, on_keyboard_layout_changed, kl);
        keyboard_layout_rebuild_radios(kl);
        keyboard_layout_update_panel(kl);
    }
}

static void keyboard_layout_disable(ShellWidget *widget)
{
    KeyboardLayoutWidget *kl = (KeyboardLayoutWidget *)widget;
    if (kl && kl->compositor) {
        shell_compositor_remove_callbacks(kl->compositor, kl);
    }
}

const ShellWidgetClass keyboard_layout_widget_class = {
    .id         = "keyboard-layout",
    .name       = "Keyboard Layout",
    .create     = keyboard_layout_create,
    .destroy    = keyboard_layout_destroy,
    .get_widget = keyboard_layout_get_widget,
    .enable     = keyboard_layout_enable,
    .disable    = keyboard_layout_disable,
};
