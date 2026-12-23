#include "mod_window_private.h"

static GtkListBoxRow *
find_row_from_widget(GtkWidget *w)
{
    GtkWidget *anc = w ? gtk_widget_get_ancestor(w, GTK_TYPE_LIST_BOX_ROW) : NULL;
    return anc ? GTK_LIST_BOX_ROW(anc) : NULL;
}

static void
on_pl_row_activated(GtkListBox    *box G_GNUC_UNUSED,
                    GtkListBoxRow *row,
                    gpointer       user_data)
{
    if (!row) return;
    KajoModWindow *self = KAJO_MOD_WINDOW(user_data);
    int idx = gtk_list_box_row_get_index(row);
    if (idx >= 0)
        mod_window_activate_playlist_index(self, idx);
}

static void
on_pl_row_play_clicked(GtkButton *btn, gpointer user_data)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(user_data);
    GtkListBoxRow *row = find_row_from_widget(GTK_WIDGET(btn));
    if (!row) return;
    int idx = gtk_list_box_row_get_index(row);
    if (idx >= 0)
        mod_window_activate_playlist_index(self, idx);
}

static void
on_pl_row_del_clicked(GtkButton *btn, gpointer user_data)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(user_data);
    GtkListBoxRow *row = find_row_from_widget(GTK_WIDGET(btn));
    if (!row) return;
    int idx = gtk_list_box_row_get_index(row);
    if (idx >= 0)
        mod_window_remove_playlist_index(self, idx);
}

static void
on_filter_changed(GtkSearchEntry *entry G_GNUC_UNUSED, gpointer user_data)
{
    mod_playlist_view_rebuild(KAJO_MOD_WINDOW(user_data));
}

static void
on_add_clicked(GtkButton *b G_GNUC_UNUSED, gpointer d)
{
    mod_window_request_add_files(KAJO_MOD_WINDOW(d));
}

static void
on_dir_clicked(GtkButton *b G_GNUC_UNUSED, gpointer d)
{
    mod_window_request_add_dir(KAJO_MOD_WINDOW(d));
}

static void
on_rem_clicked(GtkButton *b G_GNUC_UNUSED, gpointer d)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(d);
    if (!self->pl_listbox) return;
    GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(self->pl_listbox));
    if (!row) return;
    int idx = gtk_list_box_row_get_index(row);
    if (idx >= 0)
        mod_window_remove_playlist_index(self, idx);
}

static void
on_clr_clicked(GtkButton *b G_GNUC_UNUSED, gpointer d)
{
    mod_window_clear_playlist(KAJO_MOD_WINDOW(d));
}

static void
on_shuffle_clicked(GtkButton *b G_GNUC_UNUSED, gpointer d)
{
    mod_window_shuffle_playlist(KAJO_MOD_WINDOW(d));
}

static void
update_playlist_header_title(KajoModWindow *self)
{
    guint count = self->playlist ? self->playlist->items->len : 0;
    g_autofree gchar *hdr = g_strdup_printf("QUEUE (%u)", count);
    mod_label_set_text_if_changed(self->lbl_pl_title, hdr);
    mod_window_update_tab_counts(self);
}

static GtkWidget *
create_mini_act_btn(const char *label, const char *tooltip, gboolean danger,
                    GCallback cb, gpointer user_data)
{
    GtkWidget *btn = gtk_button_new_with_label(label);
    gtk_widget_add_css_class(btn, "mod-mini-act");
    if (danger)
        gtk_widget_add_css_class(btn, "danger");
    gtk_widget_set_valign(btn, GTK_ALIGN_CENTER);
    if (tooltip)
        gtk_widget_set_tooltip_text(btn, tooltip);
    if (cb)
        g_signal_connect(btn, "clicked", cb, user_data);
    return btn;
}

static void
append_playlist_row_at(KajoModWindow *self, guint i, const char *q_low)
{
    KajoModPlaylistItem *it = g_ptr_array_index(self->playlist->items, i);
    gboolean is_playing = ((int)i == self->active_pl_index && !self->stopped);

    GtkWidget *rbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_valign(rbox, GTK_ALIGN_CENTER);

    g_autofree gchar *num_str = is_playing ? g_strdup("▶") : g_strdup_printf("%02u", i + 1);
    mod_window_append_row_label(rbox, num_str, "mod-pl-idx", 24, 0.0f, FALSE);
    mod_window_append_row_label(rbox, it->display_title ? it->display_title : "Track",
                                "mod-pl-text", -1, 0.0f, TRUE);

    GtkWidget *l_b = gtk_label_new(it->badge ? it->badge : "MOD");
    gtk_widget_add_css_class(l_b, "shell-popover-badge");
    if (it->badge_css && it->badge_css[0] != '\0')
        gtk_widget_add_css_class(l_b, it->badge_css);
    gtk_widget_set_valign(l_b, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(rbox), l_b);

    GtkWidget *l_sub = gtk_label_new(it->sub_text ? it->sub_text : "1 SUB");
    gtk_widget_add_css_class(l_sub, "mod-pl-meta");
    gtk_label_set_xalign(GTK_LABEL(l_sub), 0.0f);
    gtk_widget_set_size_request(l_sub, 40, -1);
    gtk_widget_set_valign(l_sub, GTK_ALIGN_CENTER);
    gtk_widget_set_visible(l_sub, self->pl_show_sub);
    gtk_box_append(GTK_BOX(rbox), l_sub);

    mod_window_append_row_label(rbox, it->dur_text ? it->dur_text : "--:--",
                                "mod-pl-meta", 40, 1.0f, FALSE);

    GtkWidget *acts = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 3);
    gtk_widget_set_valign(acts, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(acts), create_mini_act_btn("▶", "Play Now", FALSE,
                                                      G_CALLBACK(on_pl_row_play_clicked), self));
    gtk_box_append(GTK_BOX(acts), create_mini_act_btn("×", "Remove from Queue", TRUE,
                                                      G_CALLBACK(on_pl_row_del_clicked), self));
    gtk_box_append(GTK_BOX(rbox), acts);

    GtkWidget *row = gtk_list_box_row_new();
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), rbox);
    g_object_set_data(G_OBJECT(row), "sub-lbl", l_sub);
    if (is_playing)
        gtk_widget_add_css_class(row, "playing");

    g_autofree gchar *t_low = g_ascii_strdown(it->display_title ? it->display_title : "", -1);
    g_autofree gchar *b_low = g_ascii_strdown(it->badge ? it->badge : "", -1);
    gboolean match = (!q_low[0] || strstr(t_low, q_low) != NULL || strstr(b_low, q_low) != NULL);
    gtk_widget_set_visible(row, match);

    gtk_list_box_append(GTK_LIST_BOX(self->pl_listbox), row);
}

void
mod_playlist_view_append_from(KajoModWindow *self, guint start_index)
{
    if (!self || !self->playlist || !self->pl_listbox) return;
    update_playlist_header_title(self);

    const char *q = self->entry_filter ? gtk_editable_get_text(GTK_EDITABLE(self->entry_filter)) : "";
    g_autofree gchar *q_low = g_ascii_strdown(q ? q : "", -1);

    guint count = self->playlist->items->len;
    for (guint i = start_index; i < count; i++) {
        append_playlist_row_at(self, i, q_low);
    }
}

void
mod_playlist_view_rebuild(KajoModWindow *self)
{
    if (!self || !self->pl_listbox) return;
    GtkWidget *child = NULL;
    while ((child = gtk_widget_get_first_child(self->pl_listbox)) != NULL) {
        gtk_list_box_remove(GTK_LIST_BOX(self->pl_listbox), child);
    }
    mod_playlist_view_append_from(self, 0);
}

void
mod_playlist_view_sync_playing_row(KajoModWindow *self)
{
    if (!self || !self->pl_listbox) return;
    int idx = 0;
    for (GtkWidget *child = gtk_widget_get_first_child(self->pl_listbox);
         child != NULL;
         child = gtk_widget_get_next_sibling(child), idx++) {
        if (!GTK_IS_LIST_BOX_ROW(child))
            continue;
        gboolean is_playing = (idx == self->active_pl_index && !self->stopped);
        if (is_playing)
            gtk_widget_add_css_class(child, "playing");
        else
            gtk_widget_remove_css_class(child, "playing");

        GtkWidget *rbox = gtk_list_box_row_get_child(GTK_LIST_BOX_ROW(child));
        GtkWidget *idx_lbl = rbox ? gtk_widget_get_first_child(rbox) : NULL;
        if (GTK_IS_LABEL(idx_lbl)) {
            g_autofree gchar *num_str = is_playing ? g_strdup("▶") : g_strdup_printf("%02d", idx + 1);
            mod_label_set_text_if_changed(idx_lbl, num_str);
        }
    }
}

void
mod_playlist_view_set_show_sub(KajoModWindow *self, gboolean show_sub)
{
    if (!self) return;
    self->pl_show_sub = show_sub ? TRUE : FALSE;
    if (self->pl_col_sub_hdr)
        gtk_widget_set_visible(self->pl_col_sub_hdr, self->pl_show_sub);
    if (!self->pl_listbox) return;
    for (GtkWidget *child = gtk_widget_get_first_child(self->pl_listbox);
         child != NULL;
         child = gtk_widget_get_next_sibling(child)) {
        GtkWidget *sub_lbl = g_object_get_data(G_OBJECT(child), "sub-lbl");
        if (GTK_IS_WIDGET(sub_lbl))
            gtk_widget_set_visible(sub_lbl, self->pl_show_sub);
    }
}

GtkWidget *
mod_playlist_view_build(KajoModWindow *self)
{
    self->pl_show_sub = TRUE;
    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(vbox, "mod-workspace-pane");
    gtk_widget_set_hexpand(vbox, TRUE);
    gtk_widget_set_vexpand(vbox, TRUE);

    GtkWidget *tb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_widget_add_css_class(tb, "mod-pane-toolbar");
    self->lbl_pl_title = gtk_label_new("QUEUE (0)");
    gtk_widget_add_css_class(self->lbl_pl_title, "mod-pane-title");
    gtk_label_set_xalign(GTK_LABEL(self->lbl_pl_title), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(self->lbl_pl_title), PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand(self->lbl_pl_title, TRUE);
    gtk_widget_set_valign(self->lbl_pl_title, GTK_ALIGN_CENTER);

    self->entry_filter = gtk_search_entry_new();
    gtk_widget_add_css_class(self->entry_filter, "kajo-search-entry");
    gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(self->entry_filter), "Filter queue (Ctrl+F)...");
    gtk_editable_set_width_chars(GTK_EDITABLE(self->entry_filter), 8);
    gtk_editable_set_max_width_chars(GTK_EDITABLE(self->entry_filter), 16);
    gtk_widget_set_valign(self->entry_filter, GTK_ALIGN_CENTER);
    g_signal_connect(self->entry_filter, "search-changed", G_CALLBACK(on_filter_changed), self);

    gtk_box_append(GTK_BOX(tb), self->lbl_pl_title);
    gtk_box_append(GTK_BOX(tb), mod_window_create_nav_button("+ ADD", G_CALLBACK(on_add_clicked), self));
    gtk_box_append(GTK_BOX(tb), mod_window_create_nav_button("+ DIR", G_CALLBACK(on_dir_clicked), self));
    gtk_box_append(GTK_BOX(tb), mod_window_create_nav_button("− REM", G_CALLBACK(on_rem_clicked), self));
    gtk_box_append(GTK_BOX(tb), mod_window_create_nav_button("CLR",   G_CALLBACK(on_clr_clicked), self));
    gtk_box_append(GTK_BOX(tb), mod_window_create_nav_button("⇄",     G_CALLBACK(on_shuffle_clicked), self));
    gtk_box_append(GTK_BOX(tb), self->entry_filter);

    GtkWidget *col_hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_add_css_class(col_hdr, "mod-list-header");
    mod_window_append_row_label(col_hdr, "#", NULL, 24, 0.0f, FALSE);
    mod_window_append_row_label(col_hdr, "TRACK / ARCHIVE", NULL, -1, 0.0f, TRUE);
    mod_window_append_row_label(col_hdr, "ENGINE", NULL, 64, 0.5f, FALSE);
    self->pl_col_sub_hdr = gtk_label_new("SUB");
    gtk_label_set_xalign(GTK_LABEL(self->pl_col_sub_hdr), 0.0f);
    gtk_widget_set_size_request(self->pl_col_sub_hdr, 40, -1);
    gtk_widget_set_valign(self->pl_col_sub_hdr, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(col_hdr), self->pl_col_sub_hdr);
    mod_window_append_row_label(col_hdr, "TIME", NULL, 40, 1.0f, FALSE);
    mod_window_append_row_label(col_hdr, "ACT", NULL, 46, 1.0f, FALSE);

    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(scroll, TRUE);
    gtk_widget_set_hexpand(scroll, TRUE);

    self->pl_listbox = gtk_list_box_new();
    gtk_widget_add_css_class(self->pl_listbox, "mod-pl-listbox");
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(self->pl_listbox), GTK_SELECTION_SINGLE);
    gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(self->pl_listbox), FALSE);
    g_signal_connect(self->pl_listbox, "row-activated", G_CALLBACK(on_pl_row_activated), self);

    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), self->pl_listbox);
    gtk_box_append(GTK_BOX(vbox), tb);
    gtk_box_append(GTK_BOX(vbox), col_hdr);
    gtk_box_append(GTK_BOX(vbox), scroll);

    return vbox;
}
