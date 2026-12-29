#include "kajo_cast_ui.h"
#include <math.h>

struct _KajoCastUi {
    KajoCastUiCallbacks cbs;
    gpointer user_data;
    gboolean detached;

    KajoCastDiscovery *discovery;
    GPtrArray *devices; /* ElementType: KajoCastDevice* */

    GtkWidget *btn;
    GtkWidget *btn_label;
    GtkPopover *popover;

    GtkWidget *badge_lbl;
    GtkWidget *scan_status_lbl;
    GtkWidget *refresh_btn;
    GtkWidget *active_box;
    GtkWidget *active_name_lbl;
    GtkWidget *active_state_lbl;
    GtkWidget *vol_scale;
    GtkWidget *vol_pct_lbl;
    GtkWidget *profile_dropdown;
    GtkWidget *disconnect_btn;
    GtkWidget *devices_listbox;

    gboolean suppress_vol_signal;
    gboolean in_vol_handler;
    gboolean suppress_profile_signal;
    gboolean in_profile_handler;
    gboolean is_active;
};

static void
clear_listbox(GtkListBox *box)
{
    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(GTK_WIDGET(box))) != NULL)
        gtk_list_box_remove(box, child);
}

static void
rebuild_device_rows(KajoCastUi *ui)
{
    if (!ui || ui->detached || !ui->devices_listbox)
        return;

    clear_listbox(GTK_LIST_BOX(ui->devices_listbox));

    guint n = ui->devices ? ui->devices->len : 0;
    g_autofree char *badge = g_strdup_printf("[ %u ]", n);
    gtk_label_set_text(GTK_LABEL(ui->badge_lbl), badge);

    if (n == 0) {
        gtk_label_set_text(GTK_LABEL(ui->scan_status_lbl),
                           kajo_cast_discovery_is_running(ui->discovery)
                               ? "Scanning local network (_googlecast._tcp)…"
                               : "No Cast devices found");
        GtkWidget *empty = gtk_list_box_row_new();
        gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(empty), FALSE);
        gtk_list_box_row_set_selectable(GTK_LIST_BOX_ROW(empty), FALSE);
        GtkWidget *lbl = gtk_label_new("Make sure your Google TV Streamer is on the same LAN.");
        gtk_label_set_wrap(GTK_LABEL(lbl), TRUE);
        gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
        gtk_widget_set_margin_start(lbl, 10);
        gtk_widget_set_margin_end(lbl, 10);
        gtk_widget_set_margin_top(lbl, 10);
        gtk_widget_set_margin_bottom(lbl, 10);
        gtk_widget_add_css_class(lbl, "shell-popover-subtitle");
        gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(empty), lbl);
        gtk_list_box_append(GTK_LIST_BOX(ui->devices_listbox), empty);
        return;
    }

    gtk_label_set_text(GTK_LABEL(ui->scan_status_lbl), "Select a receiver to start casting");

    for (guint i = 0; i < n; i++) {
        const KajoCastDevice *dev = g_ptr_array_index(ui->devices, i);
        GtkWidget *row = gtk_list_box_row_new();
        g_object_set_data(G_OBJECT(row), "device-index", GUINT_TO_POINTER(i));

        GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_widget_set_valign(hbox, GTK_ALIGN_CENTER);
        gtk_widget_set_margin_start(hbox, 10);
        gtk_widget_set_margin_end(hbox, 10);
        gtk_widget_set_margin_top(hbox, 8);
        gtk_widget_set_margin_bottom(hbox, 8);

        GtkWidget *icon = gtk_image_new_from_icon_name(
            dev->has_video ? "video-display-symbolic" : "audio-speakers-symbolic");
        gtk_image_set_pixel_size(GTK_IMAGE(icon), 16);
        gtk_widget_set_valign(icon, GTK_ALIGN_CENTER);

        GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
        gtk_widget_set_hexpand(vbox, TRUE);
        gtk_widget_set_valign(vbox, GTK_ALIGN_CENTER);

        GtkWidget *name_lbl = gtk_label_new(dev->friendly_name ? dev->friendly_name : dev->host);
        gtk_label_set_xalign(GTK_LABEL(name_lbl), 0.0f);
        gtk_label_set_ellipsize(GTK_LABEL(name_lbl), PANGO_ELLIPSIZE_END);
        gtk_widget_set_valign(name_lbl, GTK_ALIGN_CENTER);

        g_autofree char *sub = g_strdup_printf("%s • %s:%u",
            dev->model ? dev->model : "Google Cast",
            dev->host ? dev->host : "?",
            dev->port);
        GtkWidget *sub_lbl = gtk_label_new(sub);
        gtk_label_set_xalign(GTK_LABEL(sub_lbl), 0.0f);
        gtk_label_set_ellipsize(GTK_LABEL(sub_lbl), PANGO_ELLIPSIZE_END);
        gtk_widget_set_valign(sub_lbl, GTK_ALIGN_CENTER);
        gtk_widget_add_css_class(sub_lbl, "shell-popover-subtitle");

        gtk_box_append(GTK_BOX(vbox), name_lbl);
        gtk_box_append(GTK_BOX(vbox), sub_lbl);

        GtkWidget *type_badge = gtk_label_new(dev->has_video ? "[ TV ]" : "[ AUDIO ]");
        gtk_widget_set_valign(type_badge, GTK_ALIGN_CENTER);
        gtk_widget_add_css_class(type_badge, "kajo-badge");

        gtk_box_append(GTK_BOX(hbox), icon);
        gtk_box_append(GTK_BOX(hbox), vbox);
        gtk_box_append(GTK_BOX(hbox), type_badge);
        gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), hbox);
        gtk_list_box_append(GTK_LIST_BOX(ui->devices_listbox), row);
    }
}

static void
on_devices_changed(const GPtrArray *devices, gpointer user_data)
{
    KajoCastUi *ui = user_data;
    if (!ui || ui->detached)
        return;

    g_ptr_array_set_size(ui->devices, 0);
    if (devices) {
        for (guint i = 0; i < devices->len; i++)
            g_ptr_array_add(ui->devices, kajo_cast_device_copy(g_ptr_array_index(devices, i)));
    }
    rebuild_device_rows(ui);
}

static void
on_popover_map(GtkWidget *w G_GNUC_UNUSED, gpointer user_data)
{
    KajoCastUi *ui = user_data;
    if (!ui || ui->detached)
        return;
    kajo_cast_discovery_start(ui->discovery);
    rebuild_device_rows(ui);
}

static void
on_popover_unmap(GtkWidget *w G_GNUC_UNUSED, gpointer user_data)
{
    KajoCastUi *ui = user_data;
    if (!ui || ui->detached)
        return;
    kajo_cast_discovery_stop(ui->discovery);
}

static void
on_refresh_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoCastUi *ui = user_data;
    if (!ui || ui->detached)
        return;
    kajo_cast_discovery_stop(ui->discovery);
    kajo_cast_discovery_start(ui->discovery);
    rebuild_device_rows(ui);
}

static void
on_device_row_activated(GtkListBox *box G_GNUC_UNUSED, GtkListBoxRow *row, gpointer user_data)
{
    KajoCastUi *ui = user_data;
    if (!ui || ui->detached || !row)
        return;
    guint idx = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(row), "device-index"));
    if (idx >= ui->devices->len)
        return;

    const KajoCastDevice *dev = g_ptr_array_index(ui->devices, idx);
    if (ui->popover)
        gtk_popover_popdown(ui->popover);
    if (ui->cbs.on_device_selected)
        ui->cbs.on_device_selected(dev, ui->user_data);
}

static void
on_disconnect_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoCastUi *ui = user_data;
    if (!ui || ui->detached)
        return;
    if (ui->popover)
        gtk_popover_popdown(ui->popover);
    if (ui->cbs.on_disconnect)
        ui->cbs.on_disconnect(ui->user_data);
}

static void
on_vol_value_changed(GtkRange *range, gpointer user_data)
{
    KajoCastUi *ui = user_data;
    if (!ui || ui->detached || ui->suppress_vol_signal || ui->in_vol_handler)
        return;
    ui->in_vol_handler = TRUE;
    double pct = gtk_range_get_value(range);
    g_autofree char *lbl = g_strdup_printf("%d%%", (int)round(pct));
    gtk_label_set_text(GTK_LABEL(ui->vol_pct_lbl), lbl);
    if (ui->cbs.on_volume_changed)
        ui->cbs.on_volume_changed(pct / 100.0, ui->user_data);
    ui->in_vol_handler = FALSE;
}

static void
on_profile_selected_changed(GObject *obj, GParamSpec *pspec G_GNUC_UNUSED, gpointer user_data)
{
    KajoCastUi *ui = user_data;
    if (!ui || ui->detached || ui->suppress_profile_signal || ui->in_profile_handler)
        return;
    ui->in_profile_handler = TRUE;
    guint sel = gtk_drop_down_get_selected(GTK_DROP_DOWN(obj));
    if (sel <= KAJO_CAST_OVERRIDE_FORCE_DIRECT && ui->cbs.on_profile_changed)
        ui->cbs.on_profile_changed((KajoCastProfileOverride)sel, ui->user_data);
    ui->in_profile_handler = FALSE;
}

KajoCastUi *
kajo_cast_ui_new(const KajoCastUiCallbacks *cbs, gpointer user_data)
{
    KajoCastUi *ui = g_new0(KajoCastUi, 1);
    if (cbs)
        ui->cbs = *cbs;
    ui->user_data = user_data;
    ui->devices = g_ptr_array_new_with_free_func((GDestroyNotify)kajo_cast_device_free);
    ui->discovery = kajo_cast_discovery_new(on_devices_changed, ui);

    /* Header MenuButton */
    ui->btn = gtk_menu_button_new();
    gtk_widget_set_valign(ui->btn, GTK_ALIGN_CENTER);
    gtk_widget_set_focus_on_click(ui->btn, FALSE);
    gtk_widget_set_tooltip_text(ui->btn, "Cast to Google TV / Cast Receiver (C)");
    gtk_widget_add_css_class(ui->btn, "kajo-tool-btn");
    gtk_widget_add_css_class(ui->btn, "cast-header-btn");

    GtkWidget *btn_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
    gtk_widget_set_halign(btn_box, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(btn_box, GTK_ALIGN_CENTER);

    GtkWidget *btn_icon = gtk_image_new_from_icon_name("video-display-symbolic");
    gtk_image_set_pixel_size(GTK_IMAGE(btn_icon), 14);
    gtk_widget_set_valign(btn_icon, GTK_ALIGN_CENTER);

    ui->btn_label = gtk_label_new("CAST");
    gtk_widget_set_valign(ui->btn_label, GTK_ALIGN_CENTER);

    gtk_box_append(GTK_BOX(btn_box), btn_icon);
    gtk_box_append(GTK_BOX(btn_box), ui->btn_label);
    gtk_menu_button_set_child(GTK_MENU_BUTTON(ui->btn), btn_box);

    /* Device Picker Popover */
    GtkWidget *pop = gtk_popover_new();
    ui->popover = GTK_POPOVER(pop);
    gtk_popover_set_has_arrow(ui->popover, FALSE);
    gtk_widget_add_css_class(pop, "cast-popover");

    GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_size_request(card, 320, -1);
    gtk_widget_add_css_class(card, "shell-popover-card");

    /* Header */
    GtkWidget *hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_valign(hdr, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(hdr, "shell-popover-header");

    GtkWidget *title = gtk_label_new("CAST RECEIVERS");
    gtk_label_set_xalign(GTK_LABEL(title), 0.0f);
    gtk_widget_set_valign(title, GTK_ALIGN_CENTER);
    gtk_widget_set_hexpand(title, TRUE);
    gtk_widget_add_css_class(title, "heading");

    ui->badge_lbl = gtk_label_new("[ 0 ]");
    gtk_widget_set_valign(ui->badge_lbl, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(ui->badge_lbl, "kajo-badge");

    ui->refresh_btn = gtk_button_new_from_icon_name("view-refresh-symbolic");
    gtk_widget_set_valign(ui->refresh_btn, GTK_ALIGN_CENTER);
    gtk_widget_set_focus_on_click(ui->refresh_btn, FALSE);
    gtk_widget_set_tooltip_text(ui->refresh_btn, "Rescan LAN for Cast receivers");
    gtk_widget_add_css_class(ui->refresh_btn, "kajo-tool-btn");

    gtk_box_append(GTK_BOX(hdr), title);
    gtk_box_append(GTK_BOX(hdr), ui->badge_lbl);
    gtk_box_append(GTK_BOX(hdr), ui->refresh_btn);
    gtk_box_append(GTK_BOX(card), hdr);

    /* Active Session Box (hidden until connected) */
    ui->active_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_visible(ui->active_box, FALSE);
    gtk_widget_add_css_class(ui->active_box, "cast-active-box");

    GtkWidget *act_hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_valign(act_hdr, GTK_ALIGN_CENTER);
    GtkWidget *act_info = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_hexpand(act_info, TRUE);
    gtk_widget_set_valign(act_info, GTK_ALIGN_CENTER);

    ui->active_name_lbl = gtk_label_new("CONNECTED");
    gtk_label_set_xalign(GTK_LABEL(ui->active_name_lbl), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(ui->active_name_lbl), PANGO_ELLIPSIZE_END);
    gtk_widget_add_css_class(ui->active_name_lbl, "cast-active-title");

    ui->active_state_lbl = gtk_label_new("READY");
    gtk_label_set_xalign(GTK_LABEL(ui->active_state_lbl), 0.0f);
    gtk_widget_add_css_class(ui->active_state_lbl, "shell-popover-subtitle");

    gtk_box_append(GTK_BOX(act_info), ui->active_name_lbl);
    gtk_box_append(GTK_BOX(act_info), ui->active_state_lbl);

    ui->disconnect_btn = gtk_button_new_with_label("DISCONNECT");
    gtk_widget_set_valign(ui->disconnect_btn, GTK_ALIGN_CENTER);
    gtk_widget_set_focus_on_click(ui->disconnect_btn, FALSE);
    gtk_widget_add_css_class(ui->disconnect_btn, "kajo-tool-btn");
    gtk_widget_add_css_class(ui->disconnect_btn, "cast-disconnect-btn");

    gtk_box_append(GTK_BOX(act_hdr), act_info);
    gtk_box_append(GTK_BOX(act_hdr), ui->disconnect_btn);
    gtk_box_append(GTK_BOX(ui->active_box), act_hdr);

    GtkWidget *vol_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_valign(vol_row, GTK_ALIGN_CENTER);
    GtkWidget *vol_lbl = gtk_label_new("VOL");
    gtk_widget_set_valign(vol_lbl, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(vol_lbl, "kajo-badge");

    ui->vol_scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0.0, 100.0, 1.0);
    gtk_scale_set_draw_value(GTK_SCALE(ui->vol_scale), FALSE);
    gtk_widget_set_hexpand(ui->vol_scale, TRUE);
    gtk_widget_set_valign(ui->vol_scale, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(ui->vol_scale, "player-volume-scale");

    ui->vol_pct_lbl = gtk_label_new("100%");
    gtk_widget_set_valign(ui->vol_pct_lbl, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(ui->vol_pct_lbl, "kajo-badge");

    gtk_box_append(GTK_BOX(vol_row), vol_lbl);
    gtk_box_append(GTK_BOX(vol_row), ui->vol_scale);
    gtk_box_append(GTK_BOX(vol_row), ui->vol_pct_lbl);
    gtk_box_append(GTK_BOX(ui->active_box), vol_row);

    GtkWidget *prof_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_valign(prof_row, GTK_ALIGN_CENTER);
    GtkWidget *prof_lbl = gtk_label_new("PROFILE");
    gtk_widget_set_valign(prof_lbl, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(prof_lbl, "kajo-badge");

    const char *const profile_items[] = {
        "AUTO", "MAX QUALITY", "H.264 COMPAT", "FORCE DIRECT", NULL
    };
    ui->profile_dropdown = gtk_drop_down_new_from_strings(profile_items);
    gtk_widget_set_hexpand(ui->profile_dropdown, TRUE);
    gtk_widget_set_valign(ui->profile_dropdown, GTK_ALIGN_CENTER);
    gtk_widget_set_focus_on_click(ui->profile_dropdown, FALSE);
    gtk_widget_add_css_class(ui->profile_dropdown, "cast-profile-dropdown");

    gtk_box_append(GTK_BOX(prof_row), prof_lbl);
    gtk_box_append(GTK_BOX(prof_row), ui->profile_dropdown);
    gtk_box_append(GTK_BOX(ui->active_box), prof_row);

    gtk_box_append(GTK_BOX(card), ui->active_box);

    /* Status line */
    ui->scan_status_lbl = gtk_label_new("Scanning local network…");
    gtk_label_set_xalign(GTK_LABEL(ui->scan_status_lbl), 0.0f);
    gtk_widget_set_margin_start(ui->scan_status_lbl, 10);
    gtk_widget_set_margin_end(ui->scan_status_lbl, 10);
    gtk_widget_set_margin_top(ui->scan_status_lbl, 6);
    gtk_widget_set_margin_bottom(ui->scan_status_lbl, 4);
    gtk_widget_add_css_class(ui->scan_status_lbl, "shell-popover-subtitle");
    gtk_box_append(GTK_BOX(card), ui->scan_status_lbl);

    /* Device list */
    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll), 260);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), TRUE);

    ui->devices_listbox = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(ui->devices_listbox), GTK_SELECTION_NONE);
    gtk_widget_add_css_class(ui->devices_listbox, "navigation-sidebar");
    gtk_widget_add_css_class(ui->devices_listbox, "cast-device-list");
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), ui->devices_listbox);
    gtk_box_append(GTK_BOX(card), scroll);

    gtk_popover_set_child(ui->popover, card);
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(ui->btn), GTK_WIDGET(ui->popover));

    g_signal_connect(pop, "map", G_CALLBACK(on_popover_map), ui);
    g_signal_connect(pop, "unmap", G_CALLBACK(on_popover_unmap), ui);
    g_signal_connect(ui->refresh_btn, "clicked", G_CALLBACK(on_refresh_clicked), ui);
    g_signal_connect(ui->devices_listbox, "row-activated", G_CALLBACK(on_device_row_activated), ui);
    g_signal_connect(ui->disconnect_btn, "clicked", G_CALLBACK(on_disconnect_clicked), ui);
    g_signal_connect(ui->vol_scale, "value-changed", G_CALLBACK(on_vol_value_changed), ui);
    g_signal_connect(ui->profile_dropdown, "notify::selected",
                     G_CALLBACK(on_profile_selected_changed), ui);

    rebuild_device_rows(ui);
    return ui;
}

void
kajo_cast_ui_detach(KajoCastUi *ui)
{
    if (!ui || ui->detached)
        return;
    ui->detached = TRUE;
    kajo_cast_discovery_stop(ui->discovery);
    if (ui->btn && GTK_IS_MENU_BUTTON(ui->btn))
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(ui->btn), NULL);
    ui->popover = NULL;
}

void
kajo_cast_ui_free(KajoCastUi *ui)
{
    if (!ui)
        return;
    kajo_cast_ui_detach(ui);
    g_clear_pointer(&ui->discovery, kajo_cast_discovery_free);
    g_clear_pointer(&ui->devices, g_ptr_array_unref);
    g_free(ui);
}

GtkWidget  *kajo_cast_ui_get_button(KajoCastUi *ui)       { return ui ? ui->btn : NULL; }
GtkWidget  *kajo_cast_ui_get_button_label(KajoCastUi *ui) { return ui ? ui->btn_label : NULL; }
GtkPopover *kajo_cast_ui_get_popover(KajoCastUi *ui)      { return ui ? ui->popover : NULL; }

gboolean
kajo_cast_ui_is_popover_open(KajoCastUi *ui)
{
    return ui && !ui->detached && ui->popover && gtk_widget_get_visible(GTK_WIDGET(ui->popover));
}

void
kajo_cast_ui_open_popover(KajoCastUi *ui)
{
    if (!ui || ui->detached || !ui->btn)
        return;
    gtk_menu_button_popup(GTK_MENU_BUTTON(ui->btn));
}

static const char *
conn_state_text(KajoCastConnState st)
{
    switch (st) {
    case KAJO_CAST_CONN_IDLE:       return "IDLE";
    case KAJO_CAST_CONN_CONNECTING: return "CONNECTING…";
    case KAJO_CAST_CONN_LAUNCHING:  return "LAUNCHING RECEIVER…";
    case KAJO_CAST_CONN_READY:      return "CONNECTED";
    case KAJO_CAST_CONN_ERROR:      return "ERROR";
    }
    return "IDLE";
}

void
kajo_cast_ui_update_state(KajoCastUi *ui, const KajoCastState *state)
{
    if (!ui || ui->detached || !state)
        return;

    gboolean active = (state->conn_state == KAJO_CAST_CONN_CONNECTING ||
                       state->conn_state == KAJO_CAST_CONN_LAUNCHING ||
                       state->conn_state == KAJO_CAST_CONN_READY);
    ui->is_active = active;

    if (active)
        gtk_widget_add_css_class(ui->btn, "active");
    else
        gtk_widget_remove_css_class(ui->btn, "active");

    gtk_widget_set_visible(ui->active_box, active);
    if (active) {
        gtk_label_set_text(GTK_LABEL(ui->active_name_lbl),
                           state->device_name ? state->device_name : "Cast Receiver");
        g_autofree char *st_text = g_strdup_printf("%s • %s",
            conn_state_text(state->conn_state),
            kajo_cast_profile_tier_label(state->profile_tier));
        gtk_label_set_text(GTK_LABEL(ui->active_state_lbl), st_text);

        if (!ui->in_vol_handler) {
            ui->suppress_vol_signal = TRUE;
            double pct = CLAMP(state->volume * 100.0, 0.0, 100.0);
            gtk_range_set_value(GTK_RANGE(ui->vol_scale), pct);
            g_autofree char *vl = g_strdup_printf("%d%%", (int)round(pct));
            gtk_label_set_text(GTK_LABEL(ui->vol_pct_lbl), vl);
            ui->suppress_vol_signal = FALSE;
        }

        if (!ui->in_profile_handler && ui->profile_dropdown) {
            guint want = (guint)CLAMP(state->profile_override,
                                      KAJO_CAST_OVERRIDE_AUTO,
                                      KAJO_CAST_OVERRIDE_FORCE_DIRECT);
            if (gtk_drop_down_get_selected(GTK_DROP_DOWN(ui->profile_dropdown)) != want) {
                ui->suppress_profile_signal = TRUE;
                gtk_drop_down_set_selected(GTK_DROP_DOWN(ui->profile_dropdown), want);
                ui->suppress_profile_signal = FALSE;
            }
        }
    }
}

/* --- Reusable Stage Overlay Card --- */

KajoCastStageCard *
kajo_cast_stage_card_new(GCallback on_stop_clicked, gpointer user_data)
{
    KajoCastStageCard *card = g_new0(KajoCastStageCard, 1);

    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_halign(root, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(root, GTK_ALIGN_CENTER);
    gtk_widget_set_visible(root, FALSE);
    gtk_widget_add_css_class(root, "shell-popover-card");
    gtk_widget_add_css_class(root, "cast-stage-card");

    GtkWidget *icon = gtk_image_new_from_icon_name("video-display-symbolic");
    gtk_image_set_pixel_size(GTK_IMAGE(icon), 48);
    gtk_widget_set_halign(icon, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(icon, "cast-stage-icon");

    card->device_lbl = gtk_label_new("CASTING TO RECEIVER");
    gtk_widget_set_halign(card->device_lbl, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(card->device_lbl, "heading");

    card->title_lbl = gtk_label_new("No media");
    gtk_label_set_wrap(GTK_LABEL(card->title_lbl), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(card->title_lbl), 44);
    gtk_label_set_justify(GTK_LABEL(card->title_lbl), GTK_JUSTIFY_CENTER);
    gtk_widget_set_halign(card->title_lbl, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(card->title_lbl, "cast-stage-title");

    GtkWidget *badges_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_halign(badges_row, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(badges_row, GTK_ALIGN_CENTER);

    card->mode_badge = gtk_label_new("[ DIRECT PLAY ]");
    gtk_widget_set_valign(card->mode_badge, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(card->mode_badge, "kajo-badge");
    gtk_widget_add_css_class(card->mode_badge, "cast-mode-badge");

    card->status_lbl = gtk_label_new("CONNECTING…");
    gtk_widget_set_valign(card->status_lbl, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(card->status_lbl, "kajo-badge");

    gtk_box_append(GTK_BOX(badges_row), card->mode_badge);
    gtk_box_append(GTK_BOX(badges_row), card->status_lbl);

    card->stop_btn = gtk_button_new_with_label("STOP CASTING & RESUME HERE");
    gtk_widget_set_halign(card->stop_btn, GTK_ALIGN_CENTER);
    gtk_widget_set_focus_on_click(card->stop_btn, FALSE);
    gtk_widget_add_css_class(card->stop_btn, "kajo-btn-primary");
    if (on_stop_clicked)
        g_signal_connect(card->stop_btn, "clicked", on_stop_clicked, user_data);

    gtk_box_append(GTK_BOX(root), icon);
    gtk_box_append(GTK_BOX(root), card->device_lbl);
    gtk_box_append(GTK_BOX(root), card->title_lbl);
    gtk_box_append(GTK_BOX(root), badges_row);
    gtk_box_append(GTK_BOX(root), card->stop_btn);

    card->root = root;
    return card;
}

void
kajo_cast_stage_card_update(KajoCastStageCard *card,
                            const KajoCastState *state,
                            const char *fallback_title)
{
    if (!card || !card->root || !state)
        return;

    g_autofree char *dev_up = g_ascii_strup(
        state->device_name ? state->device_name : "CAST RECEIVER", -1);
    g_autofree char *hdr = g_strdup_printf("CASTING TO: %s", dev_up);
    gtk_label_set_text(GTK_LABEL(card->device_lbl), hdr);

    const char *title = (state->media_title && state->media_title[0])
        ? state->media_title
        : (fallback_title ? fallback_title : "Preparing stream…");
    gtk_label_set_text(GTK_LABEL(card->title_lbl), title);

    g_autofree char *mode_txt = g_strdup_printf("[ %s ]",
        kajo_cast_delivery_mode_label(state->delivery_mode));
    gtk_label_set_text(GTK_LABEL(card->mode_badge), mode_txt);
    gtk_widget_set_tooltip_text(card->mode_badge,
                                (state->delivery_reason && state->delivery_reason[0])
                                    ? state->delivery_reason : NULL);

    const char *st_txt = conn_state_text(state->conn_state);
    if (state->conn_state == KAJO_CAST_CONN_READY) {
        switch (state->player_state) {
        case KAJO_CAST_PLAYER_LOADING:   st_txt = "LOADING…"; break;
        case KAJO_CAST_PLAYER_BUFFERING: st_txt = "BUFFERING…"; break;
        case KAJO_CAST_PLAYER_PLAYING:   st_txt = "PLAYING"; break;
        case KAJO_CAST_PLAYER_PAUSED:    st_txt = "PAUSED"; break;
        case KAJO_CAST_PLAYER_IDLE:      st_txt = "READY"; break;
        }
    } else if (state->error_message) {
        st_txt = state->error_message;
    }
    gtk_label_set_text(GTK_LABEL(card->status_lbl), st_txt);
}

void
kajo_cast_stage_card_free(KajoCastStageCard *card)
{
    g_free(card);
}
