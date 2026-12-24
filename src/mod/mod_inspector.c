#include "mod_window_private.h"

void
mod_inspector_populate_rows(KajoModWindow          *self,
                            const KajoModSampleRow *rows,
                            int                     n_rows)
{
    if (!self || !self->box_sample_rows) return;
    GtkWidget *child = NULL;
    while ((child = gtk_widget_get_first_child(self->box_sample_rows)) != NULL) {
        gtk_box_remove(GTK_BOX(self->box_sample_rows), child);
    }

    for (int i = 0; i < n_rows; i++) {
        GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_widget_add_css_class(row, "mod-sample-row");
        gtk_widget_set_valign(row, GTK_ALIGN_CENTER);
        mod_window_append_row_label(row, rows[i].idx_hex,    NULL, 28, 0.0f, FALSE);
        mod_window_append_row_label(row, rows[i].ascii_name, NULL, -1, 0.0f, TRUE);
        mod_window_append_row_label(row, rows[i].length,     NULL, 56, 1.0f, FALSE);
        mod_window_append_row_label(row, rows[i].loop,       NULL, 78, 1.0f, FALSE);
        mod_window_append_row_label(row, rows[i].vol,        NULL, 64, 1.0f, FALSE);
        gtk_box_append(GTK_BOX(self->box_sample_rows), row);
    }
}

void
mod_inspector_update_live_rows(KajoModWindow *self, const KajoModTelemetry *tel)
{
    if (!self || !self->box_sample_rows || !tel || !tel->has_live_rows || tel->n_live_rows <= 0)
        return;
    GtkWidget *row = gtk_widget_get_first_child(self->box_sample_rows);
    for (int i = 0; i < tel->n_live_rows && row != NULL; i++) {
        const KajoModSampleRow *r = &tel->live_rows[i];
        const char *vals[5] = { r->idx_hex, r->ascii_name, r->length, r->loop, r->vol };
        GtkWidget *cell = gtk_widget_get_first_child(row);
        for (int c = 0; c < 5 && cell != NULL; c++) {
            mod_label_set_text_if_changed(cell, vals[c]);
            cell = gtk_widget_get_next_sibling(cell);
        }
        row = gtk_widget_get_next_sibling(row);
    }
}

static void
reflow_grid_items(GtkWidget *grid, GtkWidget **items, int count, int cols)
{
    if (!grid || !items[0]) return;
    for (int i = 0; i < count; i++) {
        g_object_ref(items[i]);
        gtk_grid_remove(GTK_GRID(grid), items[i]);
    }
    for (int i = 0; i < count; i++) {
        gtk_grid_attach(GTK_GRID(grid), items[i], i % cols, i / cols, 1, 1);
        g_object_unref(items[i]);
    }
}

static void
reparent_box_child(GtkWidget *child, GtkWidget *target_box)
{
    if (!child || !target_box) return;
    GtkWidget *parent = gtk_widget_get_parent(child);
    if (parent == target_box) return;
    g_object_ref(child);
    if (parent && GTK_IS_BOX(parent))
        gtk_box_remove(GTK_BOX(parent), child);
    gtk_box_append(GTK_BOX(target_box), child);
    g_object_unref(child);
}

void
mod_inspector_apply_deck_reflow(KajoModWindow *self, int width)
{
    if (!self || !self->col_samples || !self->col_stil) return;

    int effective_w = (self->sim_col_width >= 460) ? self->sim_col_width : width;
    gboolean narrow = (effective_w > 0 && effective_w < 760);
    self->is_narrow_column = narrow;

    if (self->dsp_row1 && self->dsp_row1_sub) {
        reparent_box_child(self->grp_led, narrow ? self->dsp_row1_sub : self->dsp_row1);
        reparent_box_child(self->grp_sid, narrow ? self->dsp_row1_sub : self->dsp_row1);
        gtk_widget_set_visible(self->dsp_row1_sub, narrow);
    }
    if (self->dsp_row2 && self->dsp_row2_cells[0])
        reflow_grid_items(self->dsp_row2, self->dsp_row2_cells, 2, narrow ? 1 : 2);

    reflow_grid_items(self->cnt_grid, self->cnt_cells, 6, narrow ? 3 : 6);
    reflow_grid_items(self->ch_grid, self->ch_pills, 4, narrow ? 2 : 4);

    gtk_widget_set_visible(self->bdg_col_mode, !narrow);
    gtk_widget_set_visible(self->box_narrow_tabs, narrow);
    gtk_widget_set_visible(self->col_samples, !narrow || !self->narrow_show_stil);
    gtk_widget_set_visible(self->col_stil, !narrow || self->narrow_show_stil);
    if (!narrow)
        gtk_widget_add_css_class(self->col_samples, "mod-inspector-left");
    else
        gtk_widget_remove_css_class(self->col_samples, "mod-inspector-left");
}

static void
on_narrow_tab_samples_clicked(GtkButton *b G_GNUC_UNUSED, gpointer d)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(d);
    self->narrow_show_stil = FALSE;
    gtk_widget_add_css_class(self->btn_tab_samples, "active");
    gtk_widget_remove_css_class(self->btn_tab_stil, "active");
    mod_inspector_apply_deck_reflow(self, self->effective_width);
}

static void
on_narrow_tab_stil_clicked(GtkButton *b G_GNUC_UNUSED, gpointer d)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(d);
    self->narrow_show_stil = TRUE;
    gtk_widget_remove_css_class(self->btn_tab_samples, "active");
    gtk_widget_add_css_class(self->btn_tab_stil, "active");
    mod_inspector_apply_deck_reflow(self, self->effective_width);
}

GtkWidget *
mod_inspector_build_card(KajoModWindow *self)
{
    GtkWidget *upper_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(upper_card, "mod-pane-card");
    gtk_widget_set_vexpand(upper_card, TRUE);
    gtk_widget_set_hexpand(upper_card, TRUE);

    GtkWidget *up_tb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_add_css_class(up_tb, "mod-pane-toolbar");
    mod_window_append_row_label(up_tb, "MODULE, HARDWARE & ARCHIVE INSPECTOR",
                                "mod-pane-title", -1, 0.0f, TRUE);
    self->bdg_col_mode = mod_window_create_badge_label("2-COL SPLIT (≥760px)", NULL);

    self->box_narrow_tabs = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(self->box_narrow_tabs, "kajo-seg-group");
    gtk_widget_set_valign(self->box_narrow_tabs, GTK_ALIGN_CENTER);

    self->btn_tab_samples = gtk_button_new_with_label("SAMPLES / $D400");
    gtk_widget_add_css_class(self->btn_tab_samples, "flat");
    gtk_widget_add_css_class(self->btn_tab_samples, "kajo-seg-btn");
    gtk_widget_add_css_class(self->btn_tab_samples, "active");
    gtk_widget_set_valign(self->btn_tab_samples, GTK_ALIGN_CENTER);
    g_signal_connect(self->btn_tab_samples, "clicked", G_CALLBACK(on_narrow_tab_samples_clicked), self);

    self->btn_tab_stil = gtk_button_new_with_label("STIL / .NFO");
    gtk_widget_add_css_class(self->btn_tab_stil, "flat");
    gtk_widget_add_css_class(self->btn_tab_stil, "kajo-seg-btn");
    gtk_widget_set_valign(self->btn_tab_stil, GTK_ALIGN_CENTER);
    g_signal_connect(self->btn_tab_stil, "clicked", G_CALLBACK(on_narrow_tab_stil_clicked), self);

    gtk_box_append(GTK_BOX(self->box_narrow_tabs), self->btn_tab_samples);
    gtk_box_append(GTK_BOX(self->box_narrow_tabs), self->btn_tab_stil);
    gtk_widget_set_visible(self->box_narrow_tabs, FALSE);

    gtk_box_append(GTK_BOX(up_tb), self->bdg_col_mode);
    gtk_box_append(GTK_BOX(up_tb), self->box_narrow_tabs);

    GtkWidget *insp_body = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_vexpand(insp_body, TRUE);
    gtk_widget_set_hexpand(insp_body, TRUE);

    self->col_samples = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(self->col_samples, "mod-inspector-left");
    gtk_widget_set_hexpand(self->col_samples, TRUE);
    gtk_widget_set_vexpand(self->col_samples, TRUE);

    GtkWidget *s_hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_add_css_class(s_hdr, "mod-subcol-hdr");
    self->lbl_sample_hdr_left = gtk_label_new("SAMPLES / INSTRUMENTS / REGISTERS");
    gtk_label_set_xalign(GTK_LABEL(self->lbl_sample_hdr_left), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(self->lbl_sample_hdr_left), PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand(self->lbl_sample_hdr_left, TRUE);
    gtk_widget_set_valign(self->lbl_sample_hdr_left, GTK_ALIGN_CENTER);
    self->lbl_sample_hdr_right = gtk_label_new("IDLE");
    gtk_widget_add_css_class(self->lbl_sample_hdr_right, "mod-counter-val");
    gtk_widget_add_css_class(self->lbl_sample_hdr_right, "accent");
    gtk_widget_set_valign(self->lbl_sample_hdr_right, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(s_hdr), self->lbl_sample_hdr_left);
    gtk_box_append(GTK_BOX(s_hdr), self->lbl_sample_hdr_right);

    GtkWidget *s_scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(s_scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(s_scroll, TRUE);
    self->box_sample_rows = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(s_scroll), self->box_sample_rows);
    gtk_box_append(GTK_BOX(self->col_samples), s_hdr);
    gtk_box_append(GTK_BOX(self->col_samples), s_scroll);

    self->col_stil = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_hexpand(self->col_stil, TRUE);
    gtk_widget_set_vexpand(self->col_stil, TRUE);

    GtkWidget *m_hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_add_css_class(m_hdr, "mod-subcol-hdr");
    mod_window_append_row_label(m_hdr, "ARCHIVE .NFO / HVSC STIL / SONG MESSAGE", NULL, -1, 0.0f, TRUE);
    self->lbl_stil_hdr_right = mod_window_create_badge_label("NONE", "warning");
    gtk_box_append(GTK_BOX(m_hdr), self->lbl_stil_hdr_right);

    GtkWidget *m_scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(m_scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(m_scroll, TRUE);

    GtkWidget *stil_tv = gtk_text_view_new();
    gtk_widget_add_css_class(stil_tv, "mod-stil-view");
    gtk_text_view_set_editable(GTK_TEXT_VIEW(stil_tv), FALSE);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(stil_tv), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(stil_tv), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(stil_tv), 8);
    gtk_text_view_set_right_margin(GTK_TEXT_VIEW(stil_tv), 8);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(stil_tv), 6);
    gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(stil_tv), 6);
    self->stil_buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(stil_tv));
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(m_scroll), stil_tv);

    gtk_box_append(GTK_BOX(self->col_stil), m_hdr);
    gtk_box_append(GTK_BOX(self->col_stil), m_scroll);

    gtk_box_append(GTK_BOX(insp_body), self->col_samples);
    gtk_box_append(GTK_BOX(insp_body), self->col_stil);
    gtk_box_append(GTK_BOX(upper_card), up_tb);
    gtk_box_append(GTK_BOX(upper_card), insp_body);
    return upper_card;
}
