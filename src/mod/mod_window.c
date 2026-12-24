#include "mod_window_private.h"

G_DEFINE_TYPE(KajoModWindow, kajo_mod_window, GTK_TYPE_APPLICATION_WINDOW)

typedef struct {
    GWeakRef   win_ref;
    GtkWidget *group_box;
    int        group_kind; /* 1 = filter, 2 = led, 3 = sid */
    int        item_idx;
} SegBtnCtx;

static void
seg_btn_ctx_free(gpointer data, GClosure *closure G_GNUC_UNUSED)
{
    SegBtnCtx *ctx = (SegBtnCtx *)data;
    if (!ctx) return;
    g_weak_ref_clear(&ctx->win_ref);
    g_free(ctx);
}

GWeakRef *
mod_window_weak_ref_new(gpointer obj)
{
    GWeakRef *wr = g_new0(GWeakRef, 1);
    g_weak_ref_init(wr, obj);
    return wr;
}

void
mod_window_weak_ref_free(gpointer data)
{
    GWeakRef *wr = (GWeakRef *)data;
    if (!wr) return;
    g_weak_ref_clear(wr);
    g_free(wr);
}

static void
set_seg_box_active_index(GtkWidget *seg_box, int active_idx)
{
    if (!seg_box) return;
    int idx = 0;
    for (GtkWidget *c = gtk_widget_get_first_child(seg_box);
         c != NULL;
         c = gtk_widget_get_next_sibling(c)) {
        if (!GTK_IS_BUTTON(c))
            continue;
        if (idx == active_idx)
            gtk_widget_add_css_class(c, "active");
        else
            gtk_widget_remove_css_class(c, "active");
        idx++;
    }
}

static void
set_dsp_grp_active_index(GtkWidget *dsp_grp, int active_idx)
{
    if (!dsp_grp) return;
    GtkWidget *first = gtk_widget_get_first_child(dsp_grp);
    GtkWidget *seg_box = first ? gtk_widget_get_next_sibling(first) : NULL;
    set_seg_box_active_index(seg_box, active_idx);
}

static const char *
filter_mode_name(KajoModFilterMode m)
{
    switch (m) {
    case KAJO_MOD_FILTER_A500:   return "A500";
    case KAJO_MOD_FILTER_A1200:  return "A1200";
    case KAJO_MOD_FILTER_NEAR:   return "NEAR";
    case KAJO_MOD_FILTER_LINEAR: return "LIN";
    case KAJO_MOD_FILTER_SINC:   return "SINC";
    default:                     return "A500";
    }
}

static const char *
led_mode_name(KajoModLedMode m)
{
    switch (m) {
    case KAJO_MOD_LED_AUTO: return "AUTO";
    case KAJO_MOD_LED_ON:   return "ON";
    case KAJO_MOD_LED_OFF:  return "OFF";
    default:                return "AUTO";
    }
}

static void
update_dsp_summary_button(KajoModWindow *self)
{
    if (!self || !GTK_IS_BUTTON(self->btn_dsp_summary)) return;
    g_autofree gchar *txt = g_strdup_printf(
        "%s · LED %s · %d%%",
        filter_mode_name(self->dsp.filter_mode),
        led_mode_name(self->dsp.led_mode),
        (int)CLAMP(self->dsp.stereo_sep_pct, 0.0, 100.0));
    gtk_button_set_label(GTK_BUTTON(self->btn_dsp_summary), txt);
}

static void
update_loop_button(KajoModWindow *self)
{
    if (!self || !GTK_IS_BUTTON(self->btn_loop_mode)) return;
    const char *lbl = "ADVANCE";
    if (self->dsp.end_action == KAJO_MOD_END_LOOP) {
        lbl = "LOOP";
        gtk_widget_add_css_class(self->btn_loop_mode, "loop-single");
    } else {
        gtk_widget_remove_css_class(self->btn_loop_mode, "loop-single");
        if (self->dsp.end_action == KAJO_MOD_END_NEXT_MOD)
            lbl = "NEXT MOD";
    }
    gtk_button_set_label(GTK_BUTTON(self->btn_loop_mode), lbl);
}

static void
update_transport_state_ui(KajoModWindow *self)
{
    if (!self) return;
    if (self->playing) {
        gtk_button_set_label(GTK_BUTTON(self->btn_play), "⏸");
        gtk_widget_add_css_class(self->btn_play, "play-active");
        gtk_widget_remove_css_class(self->np_state_dot, "paused");
        gtk_widget_add_css_class(self->np_state_dot, "playing");
    } else if (!self->stopped && self->active_pl_index >= 0) {
        gtk_button_set_label(GTK_BUTTON(self->btn_play), "▶");
        gtk_widget_remove_css_class(self->btn_play, "play-active");
        gtk_widget_remove_css_class(self->np_state_dot, "playing");
        gtk_widget_add_css_class(self->np_state_dot, "paused");
    } else {
        gtk_button_set_label(GTK_BUTTON(self->btn_play), "▶");
        gtk_widget_remove_css_class(self->btn_play, "play-active");
        gtk_widget_remove_css_class(self->np_state_dot, "playing");
        gtk_widget_remove_css_class(self->np_state_dot, "paused");
    }
}

static void
apply_shell_config_to_mod(KajoModWindow *self, gboolean sync_controls)
{
    if (!self) return;
    g_autoptr(KajoModCfgRef) cfg = kajo_config_store_acquire_mod(NULL);
    if (!cfg) return;

    kajo_mod_set_runtime_prefs(
        (double)CLAMP(cfg->uade_timeout_sec, 60, 600),
        cfg->hvsc_path,
        cfg->auto_extract_archives);

    self->dsp.filter_mode    = cfg->filter_mode;
    self->dsp.led_mode       = cfg->led_mode;
    self->dsp.sid_model      = cfg->sid_model;
    self->dsp.end_action     = cfg->end_action;
    self->dsp.stereo_sep_pct = (double)CLAMP(cfg->stereo_sep_pct, 0, 100);

    if (sync_controls) {
        set_dsp_grp_active_index(self->grp_filter, (int)self->dsp.filter_mode);
        set_dsp_grp_active_index(self->grp_led, (int)self->dsp.led_mode);
        set_dsp_grp_active_index(self->grp_sid, (int)self->dsp.sid_model);
        if (self->scale_sep)
            gtk_range_set_value(GTK_RANGE(self->scale_sep), self->dsp.stereo_sep_pct);
        update_loop_button(self);
        update_dsp_summary_button(self);
        if (self->audio)
            kajo_mod_audio_apply_dsp(self->audio, &self->dsp);
        mod_library_view_refresh_roots(self);
    }
}

static void
on_mod_config_changed(KajoConfigStore *store G_GNUC_UNUSED,
                      KajoConfigDomain changed_domains G_GNUC_UNUSED,
                      gpointer         user_data)
{
    GWeakRef *wr = (GWeakRef *)user_data;
    g_autoptr(KajoModWindow) self = g_weak_ref_get(wr);
    if (!self) return;
    apply_shell_config_to_mod(self, TRUE);
}

static void
update_subsong_labels(KajoModWindow *self)
{
    g_autofree gchar *cnt = g_strdup_printf("%02d/%02d", self->sub_cur, self->sub_max);
    g_autofree gchar *rd  = g_strdup_printf("SUB %d/%d", self->sub_cur, self->sub_max);
    mod_label_set_text_if_changed(self->cnt_sub, cnt);
    mod_label_set_text_if_changed(self->lbl_sub_readout, rd);
}

void
mod_window_set_status(KajoModWindow *self, const char *text)
{
    if (!self || !self->lbl_status_engine) return;
    mod_label_set_text_if_changed(self->lbl_status_engine, text ? text : "");
}

static void
sync_header_tab_labels(KajoModWindow *self)
{
    if (!self) return;
    gboolean compact = (self->col_tier <= KAJO_COL_M);
    guint count = self->playlist ? self->playlist->items->len : 0;

    if (GTK_IS_BUTTON(self->btn_tab_deck))
        gtk_button_set_label(GTK_BUTTON(self->btn_tab_deck),
                             compact ? "DECK" : "DECK  1");
    if (GTK_IS_BUTTON(self->btn_tab_playlist)) {
        g_autofree gchar *lbl = g_strdup_printf(
            compact ? "PL [%u]" : "PLAYLIST [%u]  2", count);
        gtk_button_set_label(GTK_BUTTON(self->btn_tab_playlist), lbl);
    }
    if (GTK_IS_BUTTON(self->btn_tab_library))
        gtk_button_set_label(GTK_BUTTON(self->btn_tab_library),
                             compact ? "LIB" : "LIBRARY  3");
    if (GTK_IS_BUTTON(self->btn_tab_split))
        gtk_button_set_label(GTK_BUTTON(self->btn_tab_split),
                             compact ? "SPLIT" : "SPLIT  4");
}

void
mod_window_update_tab_counts(KajoModWindow *self)
{
    sync_header_tab_labels(self);
}

void
mod_window_append_row_label(GtkWidget *row, const char *text, const char *css,
                            int width, float xalign, gboolean hexpand)
{
    GtkWidget *l = gtk_label_new(text ? text : "");
    if (css) gtk_widget_add_css_class(l, css);
    gtk_label_set_xalign(GTK_LABEL(l), xalign);
    if (hexpand) {
        gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
        gtk_widget_set_hexpand(l, TRUE);
    }
    if (width > 0) gtk_widget_set_size_request(l, width, -1);
    gtk_widget_set_valign(l, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(row), l);
}

GtkWidget *
mod_window_create_nav_button(const char *label, GCallback cb, gpointer user_data)
{
    GtkWidget *btn = gtk_button_new_with_label(label);
    gtk_widget_add_css_class(btn, "flat");
    gtk_widget_add_css_class(btn, "kajo-tool-btn");
    gtk_widget_add_css_class(btn, "compact");
    gtk_widget_set_valign(btn, GTK_ALIGN_CENTER);
    if (cb) g_signal_connect(btn, "clicked", cb, user_data);
    return btn;
}

GtkWidget *
mod_window_create_badge_label(const char *text, const char *extra_css)
{
    GtkWidget *l = gtk_label_new(text);
    gtk_widget_add_css_class(l, "kajo-badge");
    gtk_widget_add_css_class(l, "shell-popover-badge");
    if (extra_css) gtk_widget_add_css_class(l, extra_css);
    gtk_widget_set_valign(l, GTK_ALIGN_CENTER);
    return l;
}

static GtkWidget *
create_scale_widget(double min_v, double max_v, double init_v, const char *css,
                    int min_w, GCallback cb, gpointer user_data)
{
    GtkWidget *s = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, min_v, max_v, 1.0);
    gtk_scale_set_draw_value(GTK_SCALE(s), FALSE);
    gtk_range_set_value(GTK_RANGE(s), init_v);
    if (css) gtk_widget_add_css_class(s, css);
    if (min_w > 0) gtk_widget_set_size_request(s, min_w, -1);
    gtk_widget_set_valign(s, GTK_ALIGN_CENTER);
    if (cb) g_signal_connect(s, "value-changed", cb, user_data);
    return s;
}

static gboolean on_ui_tick(gpointer user_data);
static void     sync_ui_from_snapshot(KajoModWindow *self);

static void
sync_vis_mapping(KajoModWindow *self)
{
    if (!self || !self->audio) return;
    gboolean deck_visible = gtk_widget_get_mapped(GTK_WIDGET(self)) &&
                            self->view_mode == KAJO_MOD_VIEW_DECK;
    kajo_mod_audio_set_vis_mapped(self->audio, deck_visible);
}

static void
sync_ui_tick_state(KajoModWindow *self)
{
    if (!self) return;
    gboolean should_run = self->playing && gtk_widget_get_mapped(GTK_WIDGET(self));
    if (should_run && self->tick_id == 0) {
        self->tick_id = g_timeout_add(50, on_ui_tick, self);
    } else if (!should_run && self->tick_id != 0) {
        g_source_remove(self->tick_id);
        self->tick_id = 0;
    }
}

/* =========================================================================
 * Workspace Mode Switching & Responsive Width Logic (980px / 760px / 640px)
 * ========================================================================= */

static void
detach_pane_from_parent(GtkWidget *pane)
{
    if (!pane) return;
    GtkWidget *parent = gtk_widget_get_parent(pane);
    if (!parent) return;

    if (GTK_IS_BOX(parent)) {
        gtk_box_remove(GTK_BOX(parent), pane);
    } else if (GTK_IS_PANED(parent)) {
        if (gtk_paned_get_start_child(GTK_PANED(parent)) == pane)
            gtk_paned_set_start_child(GTK_PANED(parent), NULL);
        else if (gtk_paned_get_end_child(GTK_PANED(parent)) == pane)
            gtk_paned_set_end_child(GTK_PANED(parent), NULL);
    }
}

static void
sync_mode_tab_styles(KajoModWindow *self)
{
    GtkWidget *tabs[4] = {
        self->btn_tab_deck,
        self->btn_tab_playlist,
        self->btn_tab_library,
        self->btn_tab_split,
    };
    for (int i = 0; i < 4; i++) {
        if (!tabs[i]) continue;
        if ((int)self->view_mode == i)
            gtk_widget_add_css_class(tabs[i], "active");
        else
            gtk_widget_remove_css_class(tabs[i], "active");
    }
}

static void
apply_view_mode_internal(KajoModWindow *self, KajoModViewMode mode, gboolean user_action)
{
    if (!self || !self->workspace_host) return;
    int eff_w = self->effective_width > 0 ? self->effective_width : 1070;

    if (mode == KAJO_MOD_VIEW_SPLIT && eff_w < 600) {
        if (user_action)
            mod_window_set_status(self, "Vertical Split requires >= 600px column width");
        mode = self->preferred_non_split;
    }

    if (user_action) {
        self->auto_return_split = FALSE;
        if (mode == KAJO_MOD_VIEW_PLAYLIST || mode == KAJO_MOD_VIEW_LIBRARY)
            self->preferred_non_split = mode;
    }

    self->view_mode = mode;
    sync_mode_tab_styles(self);

    detach_pane_from_parent(self->library_pane);
    detach_pane_from_parent(self->playlist_pane);

    switch (mode) {
    case KAJO_MOD_VIEW_DECK:
        gtk_stack_set_visible_child(GTK_STACK(self->workspace_host), self->view_deck);
        mod_inspector_apply_deck_reflow(self, eff_w);
        break;
    case KAJO_MOD_VIEW_PLAYLIST:
        gtk_box_append(GTK_BOX(self->view_single_slot), self->playlist_pane);
        gtk_stack_set_visible_child(GTK_STACK(self->workspace_host), self->view_single_slot);
        break;
    case KAJO_MOD_VIEW_LIBRARY:
        gtk_box_append(GTK_BOX(self->view_single_slot), self->library_pane);
        gtk_stack_set_visible_child(GTK_STACK(self->workspace_host), self->view_single_slot);
        break;
    case KAJO_MOD_VIEW_SPLIT:
        gtk_paned_set_start_child(GTK_PANED(self->view_split_paned), self->library_pane);
        gtk_paned_set_end_child(GTK_PANED(self->view_split_paned), self->playlist_pane);
        {
            int alloc_h = gtk_widget_get_height(self->workspace_host);
            if (!self->split_pos_initialized || alloc_h > 200) {
                int h = (alloc_h > 200) ? alloc_h : 572;
                if (!self->split_pos_initialized) {
                    gtk_paned_set_position(GTK_PANED(self->view_split_paned), (int)(h * 0.58));
                    if (alloc_h > 200)
                        self->split_pos_initialized = TRUE;
                }
            }
        }
        gtk_stack_set_visible_child(GTK_STACK(self->workspace_host), self->view_split_paned);
        break;
    }

    sync_vis_mapping(self);
}

void
mod_window_set_view_mode(KajoModWindow *self, KajoModViewMode mode)
{
    apply_view_mode_internal(self, mode, TRUE);
}

static void
on_mod_responsive_tier(KajoColTier tier, int width, gpointer user_data)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(user_data);
    if (!self) return;

    int eff_w = (self->sim_col_width >= 460) ? self->sim_col_width : width;
    if (eff_w <= 0)
        eff_w = 1070;

    self->col_tier = tier;
    self->effective_width = eff_w;

    gboolean is_s = (tier == KAJO_COL_S);
    gboolean is_m_or_s = (tier <= KAJO_COL_M);
    gboolean can_split = (eff_w >= 600);

    if (self->hdr_bar)
        gtk_box_set_spacing(GTK_BOX(self->hdr_bar), is_m_or_s ? 4 : 8);
    if (self->ctrl_row)
        gtk_box_set_spacing(GTK_BOX(self->ctrl_row), is_s ? 4 : 8);

    sync_header_tab_labels(self);

    if (self->hdr_engine_badge)
        gtk_widget_set_visible(self->hdr_engine_badge, !is_s);
    if (self->btn_overflow)
        gtk_widget_set_visible(self->btn_overflow, is_s);
    if (self->btn_dsp_summary)
        gtk_widget_set_visible(self->btn_dsp_summary, !is_s);
    if (self->lbl_vol_readout)
        gtk_widget_set_visible(self->lbl_vol_readout, !is_s);
    if (self->lbl_status_hint)
        gtk_widget_set_visible(self->lbl_status_hint, !is_m_or_s);

    mod_library_view_apply_tier(self, tier, eff_w);
    mod_playlist_view_set_show_sub(self, !is_s);

    if (self->btn_tab_split)
        gtk_widget_set_visible(self->btn_tab_split, can_split);

    if (!can_split && self->view_mode == KAJO_MOD_VIEW_SPLIT) {
        self->auto_return_split = TRUE;
        apply_view_mode_internal(self, self->preferred_non_split, FALSE);
    } else if (can_split && self->auto_return_split && self->view_mode != KAJO_MOD_VIEW_DECK) {
        self->auto_return_split = FALSE;
        apply_view_mode_internal(self, KAJO_MOD_VIEW_SPLIT, FALSE);
    }

    mod_inspector_apply_deck_reflow(self, eff_w);
}

static void
on_tab_clicked(GtkButton *btn, gpointer user_data)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(user_data);
    KajoModViewMode m = (KajoModViewMode)GPOINTER_TO_INT(
        g_object_get_data(G_OBJECT(btn), "view-mode"));
    mod_window_set_view_mode(self, m);
}

static void
on_jump_to_deck_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    mod_window_set_view_mode(KAJO_MOD_WINDOW(user_data), KAJO_MOD_VIEW_DECK);
}

/* =========================================================================
 * UI Idle Reset & Live Metadata Application
 * ========================================================================= */

void
mod_window_reset_ui_to_idle(KajoModWindow *self)
{
    if (!self) return;
    mod_label_set_text_if_changed(self->hdr_engine_badge, "IDLE");
    mod_label_set_text_if_changed(self->lbl_title, "No module loaded");
    mod_label_set_text_if_changed(self->lbl_sub,
                                  "Double-click or press ▶ on any track in Library or Playlist");

    self->sub_cur = 0;
    self->sub_max = 0;
    update_subsong_labels(self);

    mod_label_set_text_if_changed(self->cnt_voices, "-- CH");
    mod_label_set_text_if_changed(self->cnt_timing, "-- Hz");
    mod_label_set_text_if_changed(self->cnt_clock, "IDLE");
    mod_label_set_text_if_changed(self->cnt_format, "--");
    mod_label_set_text_if_changed(self->cnt_engine, "IDLE");
    mod_label_set_text_if_changed(self->lbl_t0, "00:00");
    mod_label_set_text_if_changed(self->lbl_t1, "/ 00:00");

    self->updating_seek = TRUE;
    gtk_range_set_range(GTK_RANGE(self->seek_scale), 0.0, 1.0);
    gtk_range_set_value(GTK_RANGE(self->seek_scale), 0.0);
    self->updating_seek = FALSE;

    self->playing = FALSE;
    self->stopped = TRUE;
    update_transport_state_ui(self);
    sync_ui_tick_state(self);

    double zeros[4] = { 0.0, 0.0, 0.0, 0.0 };
    kajo_mod_micro_vu_set_levels(self->micro_vu, zeros);
    for (int i = 0; i < 4; i++) {
        g_autofree gchar *cname = g_strdup_printf("CH%d", i + 1);
        mod_label_set_text_if_changed(self->ch_names[i], cname);
        gtk_level_bar_set_value(GTK_LEVEL_BAR(self->ch_vus[i]), 0.0);
    }

    kajo_mod_scope_clear(self->scope_area);
    kajo_mod_fft_clear(self->fft_area);

    mod_label_set_text_if_changed(self->lbl_sample_hdr_left, "SAMPLES / INSTRUMENTS / REGISTERS");
    mod_label_set_text_if_changed(self->lbl_sample_hdr_right, "IDLE");
    mod_label_set_text_if_changed(self->lbl_stil_hdr_right, "NONE");
    mod_inspector_populate_rows(self, NULL, 0);
    if (self->stil_buffer)
        gtk_text_buffer_set_text(self->stil_buffer, "", -1);

    mod_window_set_status(self, "Ready — priority: UADE -> reSIDfp -> libgme -> OpenMPT -> libxmp");
    mod_label_set_text_if_changed(self->bdg_mode, "IDLE");
    gtk_widget_remove_css_class(self->bdg_mode, "success");
    gtk_widget_remove_css_class(self->bdg_mode, "warning");

    mod_playlist_view_sync_playing_row(self);
    mod_window_update_tab_counts(self);
}

static void
apply_metadata_to_ui(KajoModWindow *self, const KajoModMetadata *m)
{
    if (!self || !m) return;
    mod_label_set_text_if_changed(self->hdr_engine_badge, m->hdr_badge ? m->hdr_badge : "KAJO MOD");
    mod_label_set_text_if_changed(self->lbl_title, m->title ? m->title : "UNTITLED");
    mod_label_set_text_if_changed(self->lbl_sub, m->subtitle ? m->subtitle : "");

    self->sub_cur = MAX(1, m->subsong_cur);
    self->sub_max = MAX(1, m->subsong_max);
    update_subsong_labels(self);

    int dur = (int)MAX(1.0, m->duration_sec);
    g_autofree gchar *t_dur = g_strdup_printf("/ %02d:%02d", dur / 60, dur % 60);
    mod_label_set_text_if_changed(self->cnt_voices, m->cnt_voices ? m->cnt_voices : "04 CH");
    mod_label_set_text_if_changed(self->cnt_timing, m->cnt_timing ? m->cnt_timing : "50Hz");
    mod_label_set_text_if_changed(self->cnt_clock,  m->cnt_clock  ? m->cnt_clock  : "DMA");
    mod_label_set_text_if_changed(self->cnt_format, m->bdg_format ? m->bdg_format : "MOD");
    mod_label_set_text_if_changed(self->cnt_engine, m->bdg_engine ? m->bdg_engine : "ENGINE");
    mod_label_set_text_if_changed(self->lbl_t0, "00:00");
    mod_label_set_text_if_changed(self->lbl_t1, t_dur);

    self->updating_seek = TRUE;
    gtk_range_set_range(GTK_RANGE(self->seek_scale), 0.0, MAX(1.0, m->duration_sec));
    gtk_range_set_value(GTK_RANGE(self->seek_scale), 0.0);
    self->updating_seek = FALSE;

    gtk_widget_set_sensitive(self->grp_filter, m->filter_enabled);
    gtk_widget_set_sensitive(self->grp_led, m->led_enabled);
    gtk_widget_set_sensitive(self->grp_sid, m->sid_enabled);
    gtk_widget_set_sensitive(self->grp_tempo, m->tempo_enabled);

    for (int i = 0; i < 4; i++) {
        mod_label_set_text_if_changed(self->ch_names[i], m->ch_names[i] ? m->ch_names[i] : "CH");
    }

    mod_label_set_text_if_changed(self->lbl_sample_hdr_left,
                                  m->sample_hdr_left ? m->sample_hdr_left : "SAMPLES / INSTRUMENTS");
    mod_label_set_text_if_changed(self->lbl_sample_hdr_right,
                                  m->sample_hdr_right ? m->sample_hdr_right : "PCM");
    mod_label_set_text_if_changed(self->lbl_stil_hdr_right,
                                  m->stil_hdr_right ? m->stil_hdr_right : "INFO");

    if (m->samples && m->samples->len > 0) {
        mod_inspector_populate_rows(self,
                                    (const KajoModSampleRow *)m->samples->data,
                                    (int)m->samples->len);
    } else {
        mod_inspector_populate_rows(self, NULL, 0);
    }
    gtk_text_buffer_set_text(self->stil_buffer, m->stil_text ? m->stil_text : "", -1);
    mod_window_set_status(self, m->status_engine ? m->status_engine : "LIVE ENGINE");

    mod_label_set_text_if_changed(self->bdg_mode, "LIVE DSP");
    gtk_widget_remove_css_class(self->bdg_mode, "warning");
    gtk_widget_add_css_class(self->bdg_mode, "success");
    update_dsp_summary_button(self);
}

/* =========================================================================
 * DSP Controls & Transport Callbacks
 * ========================================================================= */

static void
on_seg_button_clicked(GtkButton *btn, gpointer user_data)
{
    SegBtnCtx *ctx = (SegBtnCtx *)user_data;
    if (!ctx) return;

    set_seg_box_active_index(ctx->group_box, ctx->item_idx);

    g_autoptr(KajoModWindow) self = g_weak_ref_get(&ctx->win_ref);
    if (!self) return;

    if (ctx->group_kind == 1) {
        if (ctx->item_idx == 0)      self->dsp.filter_mode = KAJO_MOD_FILTER_A500;
        else if (ctx->item_idx == 1) self->dsp.filter_mode = KAJO_MOD_FILTER_A1200;
        else if (ctx->item_idx == 2) self->dsp.filter_mode = KAJO_MOD_FILTER_NEAR;
        else if (ctx->item_idx == 3) self->dsp.filter_mode = KAJO_MOD_FILTER_LINEAR;
        else                         self->dsp.filter_mode = KAJO_MOD_FILTER_SINC;
    } else if (ctx->group_kind == 2) {
        if (ctx->item_idx == 0)      self->dsp.led_mode = KAJO_MOD_LED_AUTO;
        else if (ctx->item_idx == 1) self->dsp.led_mode = KAJO_MOD_LED_ON;
        else                         self->dsp.led_mode = KAJO_MOD_LED_OFF;
    } else if (ctx->group_kind == 3) {
        if (ctx->item_idx == 0)      self->dsp.sid_model = KAJO_MOD_SID_AUTO;
        else if (ctx->item_idx == 1) self->dsp.sid_model = KAJO_MOD_SID_6581;
        else                         self->dsp.sid_model = KAJO_MOD_SID_8580;
    }
    update_dsp_summary_button(self);
    kajo_mod_audio_apply_dsp(self->audio, &self->dsp);
}

static GtkWidget *
build_segmented_group(KajoModWindow     *self,
                      int                group_kind,
                      const char *const *labels,
                      int                count,
                      int                active_idx)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(box, "kajo-seg-group");
    gtk_widget_set_valign(box, GTK_ALIGN_CENTER);

    for (int i = 0; i < count; i++) {
        GtkWidget *b = gtk_button_new_with_label(labels[i]);
        gtk_widget_add_css_class(b, "flat");
        gtk_widget_add_css_class(b, "kajo-seg-btn");
        gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
        if (i == active_idx)
            gtk_widget_add_css_class(b, "active");

        SegBtnCtx *ctx = g_new0(SegBtnCtx, 1);
        g_weak_ref_init(&ctx->win_ref, self);
        ctx->group_box  = box;
        ctx->group_kind = group_kind;
        ctx->item_idx   = i;
        g_signal_connect_data(b, "clicked", G_CALLBACK(on_seg_button_clicked),
                              ctx, seg_btn_ctx_free, 0);
        gtk_box_append(GTK_BOX(box), b);
    }
    return box;
}

static void
on_loop_mode_clicked(GtkButton *b G_GNUC_UNUSED, gpointer d)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(d);
    if (self->dsp.end_action == KAJO_MOD_END_NEXT_SUB)
        self->dsp.end_action = KAJO_MOD_END_LOOP;
    else if (self->dsp.end_action == KAJO_MOD_END_LOOP)
        self->dsp.end_action = KAJO_MOD_END_NEXT_MOD;
    else
        self->dsp.end_action = KAJO_MOD_END_NEXT_SUB;

    update_loop_button(self);
    kajo_mod_audio_apply_dsp(self->audio, &self->dsp);
}

static void
on_audio_subsong_done(guint64                generation,
                      gboolean               ok,
                      const KajoModMetadata *meta,
                      gpointer               user_data)
{
    GWeakRef *wr = (GWeakRef *)user_data;
    g_autoptr(KajoModWindow) self = g_weak_ref_get(wr);
    if (!self || generation != self->audio_gen) return;

    if (ok && meta) {
        apply_metadata_to_ui(self, meta);
        self->playing = TRUE;
        self->stopped = FALSE;
        update_transport_state_ui(self);
        sync_ui_tick_state(self);
        mod_playlist_view_sync_playing_row(self);
    }
}

static void
switch_subsong(KajoModWindow *self, int target_sub)
{
    if (target_sub < 1 || target_sub > self->sub_max) return;
    self->sub_cur = target_sub;
    update_subsong_labels(self);

    if (kajo_mod_audio_is_active(self->audio)) {
        self->audio_gen = kajo_mod_audio_set_subsong_async(
            self->audio,
            self->sub_cur,
            on_audio_subsong_done,
            mod_window_weak_ref_new(self),
            mod_window_weak_ref_free);
    }
}

static void
on_sub_prev_clicked(GtkButton *b G_GNUC_UNUSED, gpointer d)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(d);
    if (self->sub_cur > 1) switch_subsong(self, self->sub_cur - 1);
}

static void
on_sub_next_clicked(GtkButton *b G_GNUC_UNUSED, gpointer d)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(d);
    if (self->sub_cur < self->sub_max) switch_subsong(self, self->sub_cur + 1);
}

static void
on_prev_track_clicked(GtkButton *b G_GNUC_UNUSED, gpointer d)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(d);
    if (self->sub_cur > 1)
        switch_subsong(self, self->sub_cur - 1);
    else if (self->active_pl_index > 0)
        mod_window_activate_playlist_index(self, self->active_pl_index - 1);
}

static void
on_next_track_clicked(GtkButton *b G_GNUC_UNUSED, gpointer d)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(d);
    if (self->sub_cur < self->sub_max)
        switch_subsong(self, self->sub_cur + 1);
    else if (self->playlist && self->active_pl_index + 1 < (int)self->playlist->items->len)
        mod_window_activate_playlist_index(self, self->active_pl_index + 1);
}

static void
on_play_toggle_clicked(GtkButton *b G_GNUC_UNUSED, gpointer d)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(d);
    if (!kajo_mod_audio_is_active(self->audio)) {
        if (self->playlist && self->playlist->items->len > 0) {
            int idx = (self->active_pl_index >= 0) ? self->active_pl_index : 0;
            mod_window_activate_playlist_index(self, idx);
        }
        return;
    }
    self->playing = !self->playing;
    self->stopped = FALSE;
    kajo_mod_audio_set_paused(self->audio, !self->playing);
    update_transport_state_ui(self);
    sync_ui_tick_state(self);
    mod_playlist_view_sync_playing_row(self);
}

static void
on_stop_clicked(GtkButton *b G_GNUC_UNUSED, gpointer d)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(d);
    self->playing = FALSE;
    self->stopped = TRUE;
    kajo_mod_audio_stop(self->audio);
    sync_ui_tick_state(self);
    update_transport_state_ui(self);
    self->updating_seek = TRUE;
    gtk_range_set_value(GTK_RANGE(self->seek_scale), 0.0);
    self->updating_seek = FALSE;
    mod_label_set_text_if_changed(self->lbl_t0, "00:00");
    double zeros[4] = { 0.0, 0.0, 0.0, 0.0 };
    kajo_mod_micro_vu_set_levels(self->micro_vu, zeros);
    for (int i = 0; i < 4; i++) {
        gtk_level_bar_set_value(GTK_LEVEL_BAR(self->ch_vus[i]), 0.0);
    }
    kajo_mod_scope_clear(self->scope_area);
    kajo_mod_fft_clear(self->fft_area);
    mod_playlist_view_sync_playing_row(self);
}

static void
on_seek_value_changed(GtkRange *range, gpointer d)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(d);
    if (self->updating_seek) return;
    kajo_mod_audio_seek(self->audio, gtk_range_get_value(range));
    if (!self->playing)
        sync_ui_from_snapshot(self);
}

static void
apply_volume_ui(KajoModWindow *self, double v)
{
    if (!self) return;
    if (self->vol_muted) {
        mod_label_set_text_if_changed(self->lbl_vol_readout, "MUTE");
        if (GTK_IS_IMAGE(self->mute_icon))
            gtk_image_set_from_icon_name(GTK_IMAGE(self->mute_icon), "audio-volume-muted-symbolic");
        gtk_widget_add_css_class(self->btn_mute, "muted");
        kajo_mod_audio_set_volume(self->audio, 0.0);
    } else {
        g_autofree gchar *s = g_strdup_printf("%d%%", (int)v);
        mod_label_set_text_if_changed(self->lbl_vol_readout, s);
        if (GTK_IS_IMAGE(self->mute_icon))
            gtk_image_set_from_icon_name(GTK_IMAGE(self->mute_icon), "audio-volume-high-symbolic");
        gtk_widget_remove_css_class(self->btn_mute, "muted");
        kajo_mod_audio_set_volume(self->audio, v / 100.0);
    }
}

static void
on_vol_changed(GtkRange *range, gpointer d)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(d);
    double v = gtk_range_get_value(range);
    if (v > 0.0 && self->vol_muted)
        self->vol_muted = FALSE;
    apply_volume_ui(self, v);
}

static void
on_vol_mute_clicked(GtkButton *b G_GNUC_UNUSED, gpointer d)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(d);
    self->vol_muted = !self->vol_muted;
    double v = gtk_range_get_value(GTK_RANGE(self->vol_scale));
    apply_volume_ui(self, v);
}

static void
on_sep_changed(GtkRange *range, gpointer d)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(d);
    int v = (int)gtk_range_get_value(range);
    g_autofree gchar *s = g_strdup_printf("%d%%", v);
    mod_label_set_text_if_changed(self->lbl_sep_readout, s);
    self->dsp.stereo_sep_pct = (double)v;
    update_dsp_summary_button(self);
    kajo_mod_audio_apply_dsp(self->audio, &self->dsp);
}

static void
on_tempo_changed(GtkRange *range, gpointer d)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(d);
    int v = (int)gtk_range_get_value(range);
    g_autofree gchar *s = g_strdup_printf("%.2fx", (double)v / 100.0);
    mod_label_set_text_if_changed(self->lbl_tempo_readout, s);
    self->dsp.tempo_pct = (double)v;
    kajo_mod_audio_apply_dsp(self->audio, &self->dsp);
}

static void
on_tempo_reset_clicked(GtkButton *b G_GNUC_UNUSED, gpointer d)
{
    gtk_range_set_value(GTK_RANGE(KAJO_MOD_WINDOW(d)->scale_tempo), 100.0);
}

static void
sync_channel_mute_state(KajoModWindow *self)
{
    gboolean any_solo = FALSE;
    for (int i = 0; i < 4; i++) {
        if (self->solo_ch[i]) any_solo = TRUE;
    }

    for (int i = 0; i < 4; i++) {
        gboolean btn_muted = gtk_widget_has_css_class(self->ch_btn_m[i], "mute-on");
        gboolean eff_muted = any_solo ? !self->solo_ch[i] : btn_muted;
        self->dsp.ch_muted[i] = eff_muted;
        if (eff_muted)
            gtk_widget_add_css_class(self->ch_pills[i], "muted");
        else
            gtk_widget_remove_css_class(self->ch_pills[i], "muted");
        if (self->solo_ch[i])
            gtk_widget_add_css_class(self->ch_pills[i], "soloed");
        else
            gtk_widget_remove_css_class(self->ch_pills[i], "soloed");
    }
    kajo_mod_audio_apply_dsp(self->audio, &self->dsp);
}

static void
on_mute_clicked(GtkButton *btn, gpointer user_data)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(user_data);
    if (gtk_widget_has_css_class(GTK_WIDGET(btn), "mute-on"))
        gtk_widget_remove_css_class(GTK_WIDGET(btn), "mute-on");
    else
        gtk_widget_add_css_class(GTK_WIDGET(btn), "mute-on");
    sync_channel_mute_state(self);
}

static void
on_solo_clicked(GtkButton *btn, gpointer user_data)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(user_data);
    for (int i = 0; i < 4; i++) {
        if (self->ch_btn_s[i] == GTK_WIDGET(btn)) {
            self->solo_ch[i] = !self->solo_ch[i];
            if (self->solo_ch[i])
                gtk_widget_add_css_class(GTK_WIDGET(btn), "solo-on");
            else
                gtk_widget_remove_css_class(GTK_WIDGET(btn), "solo-on");
        }
    }
    sync_channel_mute_state(self);
}

static void
on_window_map(GtkWidget *w, gpointer d G_GNUC_UNUSED)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(w);
    sync_vis_mapping(self);
    sync_ui_from_snapshot(self);
    sync_ui_tick_state(self);
}

static void
on_window_unmap(GtkWidget *w, gpointer d G_GNUC_UNUSED)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(w);
    sync_vis_mapping(self);
    sync_ui_tick_state(self);
}

static void
on_audio_song_ended(gpointer user_data)
{
    GWeakRef *wr = (GWeakRef *)user_data;
    g_autoptr(KajoModWindow) self = g_weak_ref_get(wr);
    if (!self) return;

    if (self->dsp.end_action == KAJO_MOD_END_NEXT_SUB && self->sub_cur < self->sub_max) {
        switch_subsong(self, self->sub_cur + 1);
    } else if (self->playlist && self->active_pl_index + 1 < (int)self->playlist->items->len) {
        mod_window_activate_playlist_index(self, self->active_pl_index + 1);
    } else {
        self->playing = FALSE;
        self->stopped = TRUE;
        update_transport_state_ui(self);
        sync_ui_tick_state(self);
        mod_playlist_view_sync_playing_row(self);
    }
}

static void
sync_ui_from_snapshot(KajoModWindow *self)
{
    KajoModAudioSnapshot snap;
    if (!kajo_mod_audio_get_snapshot(self->audio, &snap))
        return;

    int cur_s = (int)MAX(0.0, snap.pos_sec);
    int dur_s = (int)MAX(1.0, snap.duration_sec);
    char s_t0[16];
    char s_t1[16];
    g_snprintf(s_t0, sizeof(s_t0), "%02d:%02d", cur_s / 60, cur_s % 60);
    g_snprintf(s_t1, sizeof(s_t1), "/ %02d:%02d", dur_s / 60, dur_s % 60);

    mod_label_set_text_if_changed(self->lbl_t0, s_t0);
    mod_label_set_text_if_changed(self->lbl_t1, s_t1);

    self->updating_seek = TRUE;
    gtk_range_set_value(GTK_RANGE(self->seek_scale), CLAMP(snap.pos_sec, 0.0, snap.duration_sec));
    self->updating_seek = FALSE;

    kajo_mod_micro_vu_set_levels(self->micro_vu, snap.telemetry.ch_vu);

    if (self->view_mode == KAJO_MOD_VIEW_DECK) {
        for (int i = 0; i < 4; i++) {
            gtk_level_bar_set_value(GTK_LEVEL_BAR(self->ch_vus[i]),
                                    CLAMP(snap.telemetry.ch_vu[i], 0.0, 1.0));
        }

        if (snap.telemetry.cnt_timing[0])
            mod_label_set_text_if_changed(self->cnt_timing, snap.telemetry.cnt_timing);
        if (snap.telemetry.cnt_clock[0])
            mod_label_set_text_if_changed(self->cnt_clock, snap.telemetry.cnt_clock);
        mod_inspector_update_live_rows(self, &snap.telemetry);

        if (snap.playing) {
            kajo_mod_scope_set_pcm(self->scope_area, snap.scope_l, snap.scope_r, KAJO_MOD_SCOPE_SAMPLES);
            kajo_mod_fft_set_bands(self->fft_area, snap.fft_bands, snap.fft_peaks);
        }
    }
}

static gboolean
on_ui_tick(gpointer user_data)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(user_data);
    sync_ui_from_snapshot(self);
    return G_SOURCE_CONTINUE;
}

static void
on_audio_open_done(guint64                generation,
                   const KajoModMetadata *meta,
                   const GError          *error,
                   gpointer               user_data)
{
    GWeakRef *wr = (GWeakRef *)user_data;
    g_autoptr(KajoModWindow) self = g_weak_ref_get(wr);
    if (!self || generation != self->audio_gen) return;

    if (error || !meta) {
        mod_window_set_status(self, error ? error->message : "Failed to open module");
        return;
    }

    if (self->playlist && self->active_pl_index >= 0 &&
        self->active_pl_index < (int)self->playlist->items->len) {
        KajoModPlaylistItem *it = g_ptr_array_index(self->playlist->items, self->active_pl_index);
        if (!meta->file_path || g_strcmp0(it->file_path, meta->file_path) == 0) {
            kajo_mod_playlist_item_update_from_meta(it, meta);
            mod_playlist_view_rebuild(self);
            GtkListBoxRow *row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(self->pl_listbox),
                                                               self->active_pl_index);
            if (row && gtk_list_box_get_selected_row(GTK_LIST_BOX(self->pl_listbox)) != row) {
                gtk_list_box_select_row(GTK_LIST_BOX(self->pl_listbox), row);
            }
        }
    }

    apply_metadata_to_ui(self, meta);
    self->playing = TRUE;
    self->stopped = FALSE;
    update_transport_state_ui(self);
    sync_ui_tick_state(self);
    mod_playlist_view_sync_playing_row(self);
}

void
mod_window_cancel_pending_scans(KajoModWindow *self)
{
    if (!self) return;
    if (self->scan_cancellable) {
        g_cancellable_cancel(self->scan_cancellable);
        g_clear_object(&self->scan_cancellable);
    }
    self->scan_cancellable = g_cancellable_new();
}

void
mod_window_cancel_pending_activation(KajoModWindow *self)
{
    if (!self) return;
    self->activate_generation++;
    if (self->activate_cancellable) {
        g_cancellable_cancel(self->activate_cancellable);
        g_clear_object(&self->activate_cancellable);
    }
}

static void
finish_activate_with_engine(KajoModWindow       *self,
                            KajoModPlaylistItem *it,
                            int                  idx,
                            KajoModEngine       *eng)
{
    if (it) {
        kajo_mod_playlist_item_update_from_meta(it, &eng->meta);
        mod_playlist_view_rebuild(self);
    }
    apply_metadata_to_ui(self, &eng->meta);
    self->playing = TRUE;
    self->stopped = FALSE;
    update_transport_state_ui(self);
    self->audio_gen = kajo_mod_audio_set_engine(self->audio, eng, TRUE);
    sync_ui_tick_state(self);
    mod_playlist_view_sync_playing_row(self);

    if (idx >= 0) {
        GtkListBoxRow *row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(self->pl_listbox), idx);
        if (row && gtk_list_box_get_selected_row(GTK_LIST_BOX(self->pl_listbox)) != row) {
            gtk_list_box_select_row(GTK_LIST_BOX(self->pl_listbox), row);
        }
    }
}

typedef struct {
    GWeakRef         win_ref;
    gchar           *archive_path;
    gchar           *archive_member;
    KajoModNfo      *nfo;
    KajoModDspConfig dsp;
    guint64          generation;
    int              playlist_idx;
} ActivateArchiveCtx;

static void
activate_archive_ctx_free(gpointer data)
{
    ActivateArchiveCtx *ctx = (ActivateArchiveCtx *)data;
    if (!ctx) return;
    g_weak_ref_clear(&ctx->win_ref);
    g_free(ctx->archive_path);
    g_free(ctx->archive_member);
    if (ctx->nfo)
        kajo_mod_nfo_unref(ctx->nfo);
    g_free(ctx);
}

static void
activate_archive_task_thread(GTask        *task,
                             gpointer      source_object G_GNUC_UNUSED,
                             gpointer      task_data,
                             GCancellable *cancellable)
{
    ActivateArchiveCtx *ctx = (ActivateArchiveCtx *)task_data;
    GError *err = NULL;

    KajoModArchiveCacheEntry *pin = kajo_mod_archive_cache_acquire(
        ctx->archive_path, cancellable, &err);
    if (!pin) {
        g_task_return_error(task, err);
        return;
    }

    if (g_cancellable_set_error_if_cancelled(cancellable, &err)) {
        kajo_mod_archive_cache_release(pin);
        g_task_return_error(task, err);
        return;
    }

    g_autofree gchar *member_path = kajo_mod_archive_cache_entry_resolve(pin, ctx->archive_member);
    if (!member_path) {
        kajo_mod_archive_cache_release(pin);
        g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
                                "Archive member not found after extraction: %s",
                                ctx->archive_member ? ctx->archive_member : "(null)");
        return;
    }

    const gchar *nfo_name = ctx->nfo ? ctx->nfo->name : NULL;
    const gchar *nfo_text = ctx->nfo ? ctx->nfo->text : NULL;
    KajoModEngine *eng = kajo_mod_engine_open(member_path, 0, &ctx->dsp,
                                              nfo_name, nfo_text, &err);
    if (!eng) {
        kajo_mod_archive_cache_release(pin);
        g_task_return_error(task, err);
        return;
    }

    kajo_mod_engine_attach_archive_pin(eng, pin);
    g_task_return_pointer(task, eng, (GDestroyNotify)kajo_mod_engine_free);
}

static void
on_activate_archive_done(GObject      *source_object G_GNUC_UNUSED,
                         GAsyncResult *res,
                         gpointer      user_data G_GNUC_UNUSED)
{
    GTask *task = G_TASK(res);
    ActivateArchiveCtx *ctx = (ActivateArchiveCtx *)g_task_get_task_data(task);
    g_autoptr(GError) err = NULL;
    KajoModEngine *eng = g_task_propagate_pointer(task, &err);

    if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        g_clear_pointer(&eng, kajo_mod_engine_free);
        return;
    }

    g_autoptr(KajoModWindow) self = ctx ? g_weak_ref_get(&ctx->win_ref) : NULL;
    if (!self || ctx->generation != self->activate_generation) {
        g_clear_pointer(&eng, kajo_mod_engine_free);
        return;
    }

    if (!eng) {
        mod_window_set_status(self, err ? err->message : "Failed to extract or open archive module");
        return;
    }

    KajoModPlaylistItem *matched = NULL;
    int matched_idx = -1;
    if (self->playlist && self->playlist->items) {
        if (ctx->playlist_idx >= 0 && ctx->playlist_idx < (int)self->playlist->items->len) {
            KajoModPlaylistItem *cand = g_ptr_array_index(self->playlist->items, (guint)ctx->playlist_idx);
            if (g_strcmp0(cand->archive_path, ctx->archive_path) == 0 &&
                g_strcmp0(cand->archive_member, ctx->archive_member) == 0) {
                matched = cand;
                matched_idx = ctx->playlist_idx;
            }
        }
        if (!matched) {
            for (guint i = 0; i < self->playlist->items->len; i++) {
                KajoModPlaylistItem *cand = g_ptr_array_index(self->playlist->items, i);
                if (g_strcmp0(cand->archive_path, ctx->archive_path) == 0 &&
                    g_strcmp0(cand->archive_member, ctx->archive_member) == 0) {
                    matched = cand;
                    matched_idx = (int)i;
                    break;
                }
            }
        }
    }

    if (matched_idx >= 0) {
        self->active_pl_index = matched_idx;
    }
    finish_activate_with_engine(self, matched, matched_idx, eng);
}

void
mod_window_activate_playlist_index(KajoModWindow *self, int idx)
{
    if (!self->playlist || idx < 0 || idx >= (int)self->playlist->items->len) return;
    mod_window_cancel_pending_activation(self);
    self->active_pl_index = idx;
    self->stopped = FALSE;

    KajoModPlaylistItem *it = g_ptr_array_index(self->playlist->items, idx);

    GtkListBoxRow *row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(self->pl_listbox), idx);
    if (row && gtk_list_box_get_selected_row(GTK_LIST_BOX(self->pl_listbox)) != row) {
        gtk_list_box_select_row(GTK_LIST_BOX(self->pl_listbox), row);
    }
    mod_playlist_view_sync_playing_row(self);

    if (kajo_mod_playlist_item_is_archive(it)) {
        self->audio_gen = 0;
        self->activate_cancellable = g_cancellable_new();
        mod_window_set_status(self, "Extracting archive...");

        ActivateArchiveCtx *ctx = g_new0(ActivateArchiveCtx, 1);
        g_weak_ref_init(&ctx->win_ref, self);
        ctx->archive_path   = g_strdup(it->archive_path);
        ctx->archive_member = g_strdup(it->archive_member);
        ctx->nfo            = kajo_mod_nfo_ref(it->nfo);
        ctx->dsp            = self->dsp;
        ctx->generation     = self->activate_generation;
        ctx->playlist_idx   = idx;

        g_autoptr(GTask) task = g_task_new(NULL, self->activate_cancellable,
                                           on_activate_archive_done, NULL);
        g_task_set_task_data(task, ctx, activate_archive_ctx_free);
        g_task_run_in_thread(task, activate_archive_task_thread);
        return;
    }

    self->audio_gen = kajo_mod_audio_open_async(
        self->audio,
        it->file_path,
        0,
        &self->dsp,
        kajo_mod_playlist_item_get_nfo_name(it),
        kajo_mod_playlist_item_get_nfo_text(it),
        TRUE,
        on_audio_open_done,
        mod_window_weak_ref_new(self),
        mod_window_weak_ref_free);
}

/* =========================================================================
 * Playlist Mutation & File Dialog Helpers
 * ========================================================================= */

void
mod_window_remove_playlist_index(KajoModWindow *self, int idx)
{
    if (!self || !self->playlist || idx < 0 || idx >= (int)self->playlist->items->len)
        return;

    if (idx == self->active_pl_index) {
        mod_window_cancel_pending_activation(self);
        self->audio_gen = kajo_mod_audio_set_engine(self->audio, NULL, FALSE);
        self->active_pl_index = -1;
        self->playing = FALSE;
        self->stopped = TRUE;
    } else if (idx < self->active_pl_index) {
        self->active_pl_index--;
    }

    kajo_mod_playlist_remove_at(self->playlist, (guint)idx);
    if (self->playlist->items->len == 0) {
        self->audio_gen = kajo_mod_audio_set_engine(self->audio, NULL, FALSE);
        self->active_pl_index = -1;
        mod_window_reset_ui_to_idle(self);
    } else if (self->active_pl_index < 0) {
        mod_window_reset_ui_to_idle(self);
    }
    mod_playlist_view_rebuild(self);
}

void
mod_window_clear_playlist(KajoModWindow *self)
{
    if (!self) return;
    mod_window_cancel_pending_scans(self);
    mod_window_cancel_pending_activation(self);
    self->audio_gen = kajo_mod_audio_set_engine(self->audio, NULL, FALSE);
    kajo_mod_playlist_clear(self->playlist);
    self->active_pl_index = -1;
    mod_window_reset_ui_to_idle(self);
    mod_playlist_view_rebuild(self);
}

void
mod_window_shuffle_playlist(KajoModWindow *self)
{
    if (!self || !self->playlist || self->playlist->items->len <= 1) return;
    kajo_mod_playlist_shuffle(self->playlist, &self->active_pl_index);
    mod_playlist_view_rebuild(self);
    mod_window_set_status(self, "Playlist shuffled");
}

static void
on_add_files_finish(GObject *source, GAsyncResult *res, gpointer user_data)
{
    GWeakRef *wr = (GWeakRef *)user_data;
    g_autoptr(GError) err = NULL;
    g_autoptr(GListModel) files = gtk_file_dialog_open_multiple_finish(GTK_FILE_DIALOG(source), res, &err);
    g_autoptr(KajoModWindow) self = g_weak_ref_get(wr);
    mod_window_weak_ref_free(wr);
    if (!self || !files || err) return;

    guint n = g_list_model_get_n_items(files);
    g_autoptr(GPtrArray) paths = g_ptr_array_new_with_free_func(g_free);
    for (guint i = 0; i < n; i++) {
        g_autoptr(GFile) f = g_list_model_get_item(files, i);
        gchar *p = g_file_get_path(f);
        if (p) g_ptr_array_add(paths, p);
    }
    if (paths->len > 0) {
        mod_window_remember_browse_dir(self, (const char *)g_ptr_array_index(paths, 0));
        kajo_mod_window_open_paths_mode(self, (const char * const *)paths->pdata, (int)paths->len,
                                        KAJO_MOD_OPEN_ENQUEUE);
    }
}

void
mod_window_request_add_files(KajoModWindow *self)
{
    if (!self) return;
    g_autoptr(GtkFileDialog) dlg = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dlg, "Add Modules or Archives (.lha, .zip, .sid, .mod, ...)");
    if (self->last_browse_dir && g_file_test(self->last_browse_dir, G_FILE_TEST_IS_DIR)) {
        g_autoptr(GFile) init_dir = g_file_new_for_path(self->last_browse_dir);
        gtk_file_dialog_set_initial_folder(dlg, init_dir);
    }
    gtk_file_dialog_open_multiple(dlg, GTK_WINDOW(self), NULL, on_add_files_finish,
                                  mod_window_weak_ref_new(self));
}

static void
on_add_dir_finish(GObject *source, GAsyncResult *res, gpointer user_data)
{
    GWeakRef *wr = (GWeakRef *)user_data;
    g_autoptr(GError) err = NULL;
    g_autoptr(GFile) folder = gtk_file_dialog_select_folder_finish(GTK_FILE_DIALOG(source), res, &err);
    g_autoptr(KajoModWindow) self = g_weak_ref_get(wr);
    mod_window_weak_ref_free(wr);
    if (!self || !folder || err) return;

    g_autofree gchar *p = g_file_get_path(folder);
    if (p) {
        mod_window_remember_browse_dir(self, p);
        const char *paths[1] = { p };
        kajo_mod_window_open_paths_mode(self, paths, 1, KAJO_MOD_OPEN_ENQUEUE);
    }
}

void
mod_window_request_add_dir(KajoModWindow *self)
{
    if (!self) return;
    g_autoptr(GtkFileDialog) dlg = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dlg, "Add Folder of Modules / HVSC / Archives");
    if (self->last_browse_dir && g_file_test(self->last_browse_dir, G_FILE_TEST_IS_DIR)) {
        g_autoptr(GFile) init_dir = g_file_new_for_path(self->last_browse_dir);
        gtk_file_dialog_set_initial_folder(dlg, init_dir);
    }
    gtk_file_dialog_select_folder(dlg, GTK_WINDOW(self), NULL, on_add_dir_finish,
                                  mod_window_weak_ref_new(self));
}

void
mod_window_open_library_file(KajoModWindow     *self,
                             const gchar       *file_path,
                             KajoModEngineKind  kind,
                             KajoModOpenMode    mode)
{
    if (!self || !self->playlist || !file_path || *file_path == '\0')
        return;

    int existing = kajo_mod_playlist_find_file(self->playlist, file_path);
    if (mode == KAJO_MOD_OPEN_APPEND_PLAY && existing >= 0) {
        mod_window_activate_playlist_index(self, existing);
        return;
    }

    if (mode == KAJO_MOD_OPEN_ENQUEUE && existing >= 0) {
        g_autofree gchar *base = g_path_get_basename(file_path);
        g_autofree gchar *msg = g_strdup_printf("Already in queue: %s", base);
        mod_window_set_status(self, msg);
        return;
    }

    if (mode == KAJO_MOD_OPEN_REPLACE) {
        mod_window_clear_playlist(self);
    }

    KajoModPlaylistItem *it = kajo_mod_playlist_item_new_file(file_path, kind, NULL);
    if (!it) return;

    guint start_idx = self->playlist->items->len;
    kajo_mod_playlist_append_item(self->playlist, it);
    mod_playlist_view_append_from(self, start_idx);

    if (mode != KAJO_MOD_OPEN_ENQUEUE || (!self->playing && self->active_pl_index < 0)) {
        mod_window_activate_playlist_index(self, (int)start_idx);
    } else {
        g_autofree gchar *base = g_path_get_basename(file_path);
        g_autofree gchar *msg = g_strdup_printf("Enqueued: %s", base);
        mod_window_set_status(self, msg);
    }
}

void
mod_window_open_archive_member(KajoModWindow     *self,
                               const gchar       *archive_path,
                               const gchar       *archive_member,
                               KajoModEngineKind  kind,
                               KajoModNfo        *nfo,
                               KajoModOpenMode    mode)
{
    if (!self || !self->playlist || !archive_path || !archive_member)
        return;

    int existing = kajo_mod_playlist_find_archive_member(self->playlist, archive_path, archive_member);
    if (mode == KAJO_MOD_OPEN_APPEND_PLAY && existing >= 0) {
        mod_window_activate_playlist_index(self, existing);
        return;
    }

    if (mode == KAJO_MOD_OPEN_ENQUEUE && existing >= 0) {
        g_autofree gchar *base = g_path_get_basename(archive_member);
        g_autofree gchar *msg = g_strdup_printf("Already in queue: %s", base);
        mod_window_set_status(self, msg);
        return;
    }

    if (mode == KAJO_MOD_OPEN_REPLACE) {
        mod_window_clear_playlist(self);
    }

    KajoModPlaylistItem *it = kajo_mod_playlist_item_new_archive_member(
        archive_path, archive_member, kind, nfo);
    if (!it) return;

    guint start_idx = self->playlist->items->len;
    kajo_mod_playlist_append_item(self->playlist, it);
    mod_playlist_view_append_from(self, start_idx);

    if (mode != KAJO_MOD_OPEN_ENQUEUE || (!self->playing && self->active_pl_index < 0)) {
        mod_window_activate_playlist_index(self, (int)start_idx);
    } else {
        g_autofree gchar *base = g_path_get_basename(archive_member);
        g_autofree gchar *msg = g_strdup_printf("Enqueued archive track: %s", base);
        mod_window_set_status(self, msg);
    }
}

/* =========================================================================
 * Asynchronous Folder & Archive Ingestion
 * ========================================================================= */

#define MOD_SCAN_BATCH_SIZE     24u
#define MOD_SCAN_FLUSH_DELAY_US 40000 /* 40 ms */

typedef struct {
    gatomicrefcount ref_count;
    gboolean        autoplay_new;
    gboolean        activated_first; /* Main-thread only */
} ScanOpenState;

static ScanOpenState *
scan_open_state_new(gboolean autoplay_new)
{
    ScanOpenState *st = g_new0(ScanOpenState, 1);
    g_atomic_ref_count_init(&st->ref_count);
    st->autoplay_new = autoplay_new;
    return st;
}

static ScanOpenState *
scan_open_state_ref(ScanOpenState *st)
{
    if (st) g_atomic_ref_count_inc(&st->ref_count);
    return st;
}

static void
scan_open_state_unref(ScanOpenState *st)
{
    if (st && g_atomic_ref_count_dec(&st->ref_count)) {
        g_free(st);
    }
}

typedef struct {
    GWeakRef       win_ref;
    GCancellable  *cancellable;
    ScanOpenState *open_state;
    GPtrArray     *items;
} ScanBatchIdleCtx;

static void
scan_batch_idle_ctx_free(gpointer data)
{
    ScanBatchIdleCtx *ctx = (ScanBatchIdleCtx *)data;
    if (!ctx) return;
    g_weak_ref_clear(&ctx->win_ref);
    g_clear_object(&ctx->cancellable);
    scan_open_state_unref(ctx->open_state);
    if (ctx->items)
        g_ptr_array_unref(ctx->items);
    g_free(ctx);
}

static gboolean
on_scan_batch_idle(gpointer user_data)
{
    ScanBatchIdleCtx *ctx = (ScanBatchIdleCtx *)user_data;
    if (!ctx || g_cancellable_is_cancelled(ctx->cancellable))
        return G_SOURCE_REMOVE;

    g_autoptr(KajoModWindow) self = g_weak_ref_get(&ctx->win_ref);
    if (!self || !self->playlist)
        return G_SOURCE_REMOVE;

    guint start_idx = self->playlist->items->len;
    guint added = kajo_mod_playlist_append_items(self->playlist, ctx->items);
    if (added > 0) {
        mod_playlist_view_append_from(self, start_idx);
        if (!ctx->open_state->activated_first &&
            (ctx->open_state->autoplay_new || (!self->playing && self->active_pl_index < 0))) {
            ctx->open_state->activated_first = TRUE;
            mod_window_activate_playlist_index(self, (int)start_idx);
        }
    }
    return G_SOURCE_REMOVE;
}

typedef struct {
    GWeakRef       win_ref;
    GPtrArray     *paths;
    ScanOpenState *open_state;
} ScanTaskData;

static void
scan_task_data_free(gpointer data)
{
    ScanTaskData *td = (ScanTaskData *)data;
    if (!td) return;
    g_weak_ref_clear(&td->win_ref);
    if (td->paths)
        g_ptr_array_unref(td->paths);
    scan_open_state_unref(td->open_state);
    g_free(td);
}

typedef struct {
    ScanTaskData *td;
    GCancellable *cancellable;
    GPtrArray    *batch;
    gint64        last_flush_us;
} ScanWorkerAccum;

static void
flush_scan_worker_batch(ScanWorkerAccum *acc)
{
    if (!acc || !acc->batch || acc->batch->len == 0)
        return;

    g_autoptr(KajoModWindow) win = g_weak_ref_get(&acc->td->win_ref);
    if (!win || g_cancellable_is_cancelled(acc->cancellable)) {
        g_ptr_array_set_size(acc->batch, 0);
        return;
    }

    ScanBatchIdleCtx *ictx = g_new0(ScanBatchIdleCtx, 1);
    g_weak_ref_init(&ictx->win_ref, win);
    ictx->cancellable = acc->cancellable ? g_object_ref(acc->cancellable) : NULL;
    ictx->open_state  = scan_open_state_ref(acc->td->open_state);
    ictx->items       = acc->batch;

    acc->batch = g_ptr_array_new_with_free_func((GDestroyNotify)kajo_mod_playlist_item_free);
    acc->last_flush_us = g_get_monotonic_time();

    g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, on_scan_batch_idle, ictx, scan_batch_idle_ctx_free);
}

static void
on_worker_item_discovered(KajoModPlaylistItem *item, gpointer user_data)
{
    ScanWorkerAccum *acc = (ScanWorkerAccum *)user_data;
    if (g_cancellable_is_cancelled(acc->cancellable)) {
        kajo_mod_playlist_item_free(item);
        return;
    }
    g_ptr_array_add(acc->batch, item);

    gint64 now_us = g_get_monotonic_time();
    if (acc->batch->len >= MOD_SCAN_BATCH_SIZE ||
        (now_us - acc->last_flush_us) >= MOD_SCAN_FLUSH_DELAY_US) {
        flush_scan_worker_batch(acc);
    }
}

static void
scan_paths_task_thread(GTask        *task,
                       gpointer      source_object G_GNUC_UNUSED,
                       gpointer      task_data,
                       GCancellable *cancellable)
{
    ScanTaskData *td = (ScanTaskData *)task_data;
    ScanWorkerAccum acc = {
        .td            = td,
        .cancellable   = cancellable,
        .batch         = g_ptr_array_new_with_free_func((GDestroyNotify)kajo_mod_playlist_item_free),
        .last_flush_us = g_get_monotonic_time(),
    };

    for (guint i = 0; i < td->paths->len; i++) {
        if (g_cancellable_is_cancelled(cancellable))
            break;
        const gchar *p = g_ptr_array_index(td->paths, i);
        if (!p || !*p) continue;
        kajo_mod_playlist_scan_path_cb(p, cancellable, on_worker_item_discovered, &acc, NULL);
    }

    flush_scan_worker_batch(&acc);
    g_ptr_array_unref(acc.batch);

    if (g_cancellable_is_cancelled(cancellable)) {
        g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_CANCELLED, "Scan cancelled");
    } else {
        g_task_return_boolean(task, TRUE);
    }
}

static void
on_scan_paths_done(GObject      *source_object G_GNUC_UNUSED,
                   GAsyncResult *res,
                   gpointer      user_data G_GNUC_UNUSED)
{
    GTask *task = G_TASK(res);
    ScanTaskData *td = (ScanTaskData *)g_task_get_task_data(task);
    g_autoptr(GError) err = NULL;
    g_task_propagate_boolean(task, &err);

    if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        return;

    g_autoptr(KajoModWindow) self = td ? g_weak_ref_get(&td->win_ref) : NULL;
    if (!self) return;

    if (self->active_scans > 0)
        self->active_scans--;

    if (self->active_scans == 0 && !td->open_state->activated_first &&
        !self->playing && self->active_pl_index < 0 &&
        self->playlist && self->playlist->items->len > 0) {
        mod_window_activate_playlist_index(self, 0);
    }
}

void
mod_window_remember_browse_dir(KajoModWindow *self, const char *path)
{
    if (!self || !path || *path == '\0')
        return;

    gchar *dir = NULL;
    if (g_file_test(path, G_FILE_TEST_IS_DIR)) {
        dir = g_strdup(path);
    } else {
        g_autofree gchar *parent = g_path_get_dirname(path);
        if (parent && g_strcmp0(parent, ".") != 0 && g_file_test(parent, G_FILE_TEST_IS_DIR))
            dir = g_steal_pointer(&parent);
    }
    if (!dir)
        return;

    g_free(self->last_browse_dir);
    self->last_browse_dir = dir;
}

void
kajo_mod_window_open_paths_mode(KajoModWindow      *self,
                                const char * const *paths,
                                int                 n_paths,
                                KajoModOpenMode     mode)
{
    g_return_if_fail(KAJO_IS_MOD_WINDOW(self));
    if (!paths || n_paths <= 0) return;

    GPtrArray *archives = g_ptr_array_new_with_free_func(g_free);
    GPtrArray *copied = g_ptr_array_new_with_free_func(g_free);
    for (int i = 0; i < n_paths; i++) {
        const char *p = paths[i];
        if (!p || !*p) continue;
        if (g_str_has_prefix(p, "archive://") && strchr(p + 10, '#') != NULL)
            g_ptr_array_add(archives, g_strdup(p));
        else
            g_ptr_array_add(copied, g_strdup(p));
    }
    if (archives->len == 0 && copied->len == 0) {
        g_ptr_array_unref(archives);
        g_ptr_array_unref(copied);
        return;
    }

    if (copied->len > 0) {
        mod_window_remember_browse_dir(self, (const char *)g_ptr_array_index(copied, 0));
    } else if (archives->len > 0) {
        const char *u = (const char *)g_ptr_array_index(archives, 0);
        const char *hash = strchr(u + 10, '#');
        g_autofree gchar *arch = g_strndup(u + 10, (gsize)(hash - (u + 10)));
        mod_window_remember_browse_dir(self, arch);
    }

    if (mode == KAJO_MOD_OPEN_REPLACE) {
        mod_window_cancel_pending_scans(self);
        self->active_scans = 0;
        mod_window_cancel_pending_activation(self);
        self->audio_gen = kajo_mod_audio_set_engine(self->audio, NULL, FALSE);
        self->playing = FALSE;
        self->stopped = TRUE;
        self->active_pl_index = -1;
        kajo_mod_playlist_clear(self->playlist);
        mod_playlist_view_rebuild(self);
        mod_window_reset_ui_to_idle(self);
    }

    gboolean opened_any = FALSE;
    for (guint i = 0; i < archives->len; i++) {
        const char *u = (const char *)g_ptr_array_index(archives, i);
        const char *hash = strchr(u + 10, '#');
        g_autofree gchar *arch = g_strndup(u + 10, (gsize)(hash - (u + 10)));
        const char *mem = hash + 1;
        KajoModEngineKind kind = kajo_mod_probe_filename(mem, NULL);
        if (kind == KAJO_MOD_ENGINE_NONE) kind = kajo_mod_probe_filename(arch, NULL);
        KajoModOpenMode eff_mode = (!opened_any && mode != KAJO_MOD_OPEN_ENQUEUE)
            ? KAJO_MOD_OPEN_APPEND_PLAY : KAJO_MOD_OPEN_ENQUEUE;
        mod_window_open_archive_member(self, arch, mem, kind, NULL, eff_mode);
        opened_any = TRUE;
    }
    g_ptr_array_unref(archives);

    if (copied->len == 0) {
        g_ptr_array_unref(copied);
        return;
    }

    if (!self->scan_cancellable)
        self->scan_cancellable = g_cancellable_new();

    self->active_scans++;
    if (!self->playing && self->active_pl_index < 0) {
        mod_window_set_status(self, "Scanning modules & archives...");
    }

    ScanTaskData *td = g_new0(ScanTaskData, 1);
    g_weak_ref_init(&td->win_ref, self);
    td->paths      = copied;
    td->open_state = scan_open_state_new(!opened_any && mode != KAJO_MOD_OPEN_ENQUEUE);

    g_autoptr(GTask) task = g_task_new(NULL, self->scan_cancellable, on_scan_paths_done, NULL);
    g_task_set_task_data(task, td, scan_task_data_free);
    g_task_run_in_thread(task, scan_paths_task_thread);
}

void
kajo_mod_window_open_paths(KajoModWindow *self, const char * const *paths, int n_paths)
{
    kajo_mod_window_open_paths_mode(self, paths, n_paths, KAJO_MOD_OPEN_APPEND_PLAY);
}

void
kajo_mod_window_set_simulated_column_width(KajoModWindow *self, int col_width)
{
    g_return_if_fail(KAJO_IS_MOD_WINDOW(self));
    self->sim_col_width = col_width;
    if (col_width >= 460 && gtk_window_get_child(GTK_WINDOW(self)) == self->root_vbox) {
        g_object_ref(self->root_vbox);
        gtk_window_set_child(GTK_WINDOW(self), NULL);

        GtkWidget *hpaned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
        gtk_paned_set_resize_start_child(GTK_PANED(hpaned), FALSE);
        gtk_paned_set_shrink_start_child(GTK_PANED(hpaned), TRUE);
        gtk_paned_set_position(GTK_PANED(hpaned), col_width);
        gtk_paned_set_start_child(GTK_PANED(hpaned), self->root_vbox);
        gtk_paned_set_end_child(GTK_PANED(hpaned), gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0));
        gtk_window_set_child(GTK_WINDOW(self), hpaned);
        g_object_unref(self->root_vbox);

        self->split_pos_initialized = FALSE;
        if (self->responsive_ctrl)
            kajo_responsive_set_simulated_width(self->responsive_ctrl, col_width);
    } else if (col_width >= 460 && self->responsive_ctrl) {
        kajo_responsive_set_simulated_width(self->responsive_ctrl, col_width);
    }
}

void
kajo_mod_window_set_view_name(KajoModWindow *self, const char *view_name)
{
    g_return_if_fail(KAJO_IS_MOD_WINDOW(self));
    if (!view_name || *view_name == '\0') return;
    if (g_ascii_strcasecmp(view_name, "deck") == 0)
        mod_window_set_view_mode(self, KAJO_MOD_VIEW_DECK);
    else if (g_ascii_strcasecmp(view_name, "playlist") == 0)
        mod_window_set_view_mode(self, KAJO_MOD_VIEW_PLAYLIST);
    else if (g_ascii_strcasecmp(view_name, "library") == 0)
        mod_window_set_view_mode(self, KAJO_MOD_VIEW_LIBRARY);
    else if (g_ascii_strcasecmp(view_name, "split") == 0)
        mod_window_set_view_mode(self, KAJO_MOD_VIEW_SPLIT);
}

/* =========================================================================
 * UI Construction (Header, Slim Persistent Strip, DECK, Workspace Host)
 * ========================================================================= */

static GtkWidget *
create_mode_tab_button(KajoModWindow *self, const char *label, KajoModViewMode mode)
{
    GtkWidget *b = gtk_button_new_with_label(label);
    gtk_widget_add_css_class(b, "kajo-mode-tab");
    gtk_widget_set_valign(b, GTK_ALIGN_FILL);
    g_object_set_data(G_OBJECT(b), "view-mode", GINT_TO_POINTER((int)mode));
    g_signal_connect(b, "clicked", G_CALLBACK(on_tab_clicked), self);
    return b;
}

static void
toggle_explorer_tree_smart(KajoModWindow *self)
{
    if (!self) return;
    if (self->view_mode != KAJO_MOD_VIEW_LIBRARY && self->view_mode != KAJO_MOD_VIEW_SPLIT) {
        KajoModViewMode target = (self->effective_width >= 600)
            ? KAJO_MOD_VIEW_SPLIT
            : KAJO_MOD_VIEW_LIBRARY;
        mod_window_set_view_mode(self, target);
        return;
    }
    mod_library_view_toggle_tree(self);
}

static void
on_overflow_add_files(GtkButton *b G_GNUC_UNUSED, gpointer user_data)
{
    mod_window_request_add_files(KAJO_MOD_WINDOW(user_data));
}

static void
on_overflow_add_dir(GtkButton *b G_GNUC_UNUSED, gpointer user_data)
{
    mod_window_request_add_dir(KAJO_MOD_WINDOW(user_data));
}

static void
on_overflow_toggle_tree(GtkButton *b G_GNUC_UNUSED, gpointer user_data)
{
    toggle_explorer_tree_smart(KAJO_MOD_WINDOW(user_data));
}

static void
on_overflow_settings(GtkButton *b G_GNUC_UNUSED, gpointer user_data G_GNUC_UNUSED)
{
    kajo_chrome_open_settings("mod");
}

static void
on_overflow_shortcuts(GtkButton *b G_GNUC_UNUSED, gpointer user_data)
{
    mod_window_show_shortcuts_dialog(KAJO_MOD_WINDOW(user_data));
}

static GtkWidget *
build_header_bar(KajoModWindow *self)
{
    GtkWidget *win_handle = gtk_window_handle_new();
    GtkWidget *hdr_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    self->hdr_bar = hdr_bar;
    gtk_widget_add_css_class(hdr_bar, "kajo-header-bar");

    self->lbl_app_title = gtk_label_new("KAJO MOD");
    gtk_widget_add_css_class(self->lbl_app_title, "kajo-header-title");
    gtk_label_set_xalign(GTK_LABEL(self->lbl_app_title), 0.0f);
    gtk_widget_set_valign(self->lbl_app_title, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(hdr_bar), self->lbl_app_title);

    self->hdr_engine_badge = mod_window_create_badge_label("IDLE", "accent");
    gtk_label_set_max_width_chars(GTK_LABEL(self->hdr_engine_badge), 18);
    gtk_box_append(GTK_BOX(hdr_bar), self->hdr_engine_badge);

    GtkWidget *hdr_spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(hdr_spacer, TRUE);
    gtk_box_append(GTK_BOX(hdr_bar), hdr_spacer);

    GtkWidget *tabs_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(tabs_box, "kajo-mode-tabs");
    self->btn_tab_deck     = create_mode_tab_button(self, "DECK  1", KAJO_MOD_VIEW_DECK);
    self->btn_tab_playlist = create_mode_tab_button(self, "PLAYLIST [0]  2", KAJO_MOD_VIEW_PLAYLIST);
    self->btn_tab_library  = create_mode_tab_button(self, "LIBRARY  3", KAJO_MOD_VIEW_LIBRARY);
    self->btn_tab_split    = create_mode_tab_button(self, "SPLIT  4", KAJO_MOD_VIEW_SPLIT);
    gtk_box_append(GTK_BOX(tabs_box), self->btn_tab_deck);
    gtk_box_append(GTK_BOX(tabs_box), self->btn_tab_playlist);
    gtk_box_append(GTK_BOX(tabs_box), self->btn_tab_library);
    gtk_box_append(GTK_BOX(tabs_box), self->btn_tab_split);
    gtk_box_append(GTK_BOX(hdr_bar), tabs_box);

    GtkWidget *ov_box = NULL;
    self->btn_overflow = kajo_chrome_overflow_button_new(&ov_box);
    self->overflow_menu_box = ov_box;
    gtk_widget_set_visible(self->btn_overflow, FALSE);
    GtkPopover *ov_pop = gtk_menu_button_get_popover(GTK_MENU_BUTTON(self->btn_overflow));
    kajo_chrome_overflow_add_item(ov_box, ov_pop, "Add Files...", "Ctrl+O",
                                  G_CALLBACK(on_overflow_add_files), self);
    kajo_chrome_overflow_add_item(ov_box, ov_pop, "Add Folder...", "Ctrl+Shift+O",
                                  G_CALLBACK(on_overflow_add_dir), self);
    kajo_chrome_overflow_add_item(ov_box, ov_pop, "Toggle Explorer Tree", "Ctrl+B",
                                  G_CALLBACK(on_overflow_toggle_tree), self);
    gtk_box_append(GTK_BOX(ov_box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    kajo_chrome_overflow_add_item(ov_box, ov_pop, "Mod Settings...", "Ctrl+,",
                                  G_CALLBACK(on_overflow_settings), self);
    kajo_chrome_overflow_add_item(ov_box, ov_pop, "Keyboard Shortcuts", "F1",
                                  G_CALLBACK(on_overflow_shortcuts), self);
    gtk_box_append(GTK_BOX(hdr_bar), self->btn_overflow);

    self->btn_float = kajo_chrome_float_button_new();
    gtk_box_append(GTK_BOX(hdr_bar), self->btn_float);

    GtkWidget *btn_close = kajo_chrome_close_button_new(GTK_WINDOW(self));
    gtk_box_append(GTK_BOX(hdr_bar), btn_close);

    gtk_window_handle_set_child(GTK_WINDOW_HANDLE(win_handle), hdr_bar);
    return win_handle;
}

static GtkWidget *
build_persistent_transport_strip(KajoModWindow *self)
{
    GtkWidget *strip = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_add_css_class(strip, "mod-transport-strip");
    gtk_widget_set_vexpand(strip, FALSE);

    /* Row 1: State dot + Title/Subtitle + Time + Clickable Micro-VU + Clickable DSP Summary */
    GtkWidget *np_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_valign(np_row, GTK_ALIGN_CENTER);

    GtkWidget *meta_col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
    gtk_widget_set_hexpand(meta_col, TRUE);
    gtk_widget_set_valign(meta_col, GTK_ALIGN_CENTER);

    GtkWidget *title_line = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 7);
    gtk_widget_set_valign(title_line, GTK_ALIGN_CENTER);

    self->np_state_dot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(self->np_state_dot, "mod-np-dot");
    gtk_widget_set_size_request(self->np_state_dot, 8, 8);
    gtk_widget_set_valign(self->np_state_dot, GTK_ALIGN_CENTER);
    gtk_widget_set_vexpand(self->np_state_dot, FALSE);

    self->lbl_title = gtk_label_new("");
    gtk_widget_add_css_class(self->lbl_title, "mod-track-title");
    gtk_label_set_xalign(GTK_LABEL(self->lbl_title), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(self->lbl_title), PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand(self->lbl_title, TRUE);
    gtk_widget_set_valign(self->lbl_title, GTK_ALIGN_CENTER);

    gtk_box_append(GTK_BOX(title_line), self->np_state_dot);
    gtk_box_append(GTK_BOX(title_line), self->lbl_title);

    self->lbl_sub = gtk_label_new("");
    gtk_widget_add_css_class(self->lbl_sub, "mod-track-sub");
    gtk_label_set_xalign(GTK_LABEL(self->lbl_sub), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(self->lbl_sub), PANGO_ELLIPSIZE_END);
    gtk_widget_set_valign(self->lbl_sub, GTK_ALIGN_CENTER);

    gtk_box_append(GTK_BOX(meta_col), title_line);
    gtk_box_append(GTK_BOX(meta_col), self->lbl_sub);

    GtkWidget *np_right = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_valign(np_right, GTK_ALIGN_CENTER);

    GtkWidget *time_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 3);
    gtk_widget_set_valign(time_box, GTK_ALIGN_CENTER);
    self->lbl_t0 = gtk_label_new("00:00");
    gtk_widget_add_css_class(self->lbl_t0, "mod-np-time");
    gtk_widget_set_valign(self->lbl_t0, GTK_ALIGN_CENTER);
    self->lbl_t1 = gtk_label_new("/ 00:00");
    gtk_widget_add_css_class(self->lbl_t1, "mod-np-time-dim");
    gtk_widget_set_valign(self->lbl_t1, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(time_box), self->lbl_t0);
    gtk_box_append(GTK_BOX(time_box), self->lbl_t1);

    self->micro_vu = kajo_mod_micro_vu_new();
    self->btn_micro_vu = gtk_button_new();
    gtk_button_set_child(GTK_BUTTON(self->btn_micro_vu), self->micro_vu);
    gtk_widget_add_css_class(self->btn_micro_vu, "mod-micro-vu-btn");
    gtk_widget_set_tooltip_text(self->btn_micro_vu, "Jump to DECK (Oscilloscope & Channels)");
    gtk_widget_set_valign(self->btn_micro_vu, GTK_ALIGN_CENTER);
    g_signal_connect(self->btn_micro_vu, "clicked", G_CALLBACK(on_jump_to_deck_clicked), self);

    self->btn_dsp_summary = gtk_button_new_with_label("A500 · LED AUTO · 70%");
    gtk_widget_add_css_class(self->btn_dsp_summary, "mod-dsp-summary-btn");
    gtk_widget_set_tooltip_text(self->btn_dsp_summary, "Jump to DECK DSP controls");
    gtk_widget_set_valign(self->btn_dsp_summary, GTK_ALIGN_CENTER);
    g_signal_connect(self->btn_dsp_summary, "clicked", G_CALLBACK(on_jump_to_deck_clicked), self);

    gtk_box_append(GTK_BOX(np_right), time_box);
    gtk_box_append(GTK_BOX(np_right), self->btn_micro_vu);
    gtk_box_append(GTK_BOX(np_right), self->btn_dsp_summary);

    gtk_box_append(GTK_BOX(np_row), meta_col);
    gtk_box_append(GTK_BOX(np_row), np_right);

    /* Row 2: Transport + Subsong Stepper + Loop Cycler + Seek + Mute/Vol */
    GtkWidget *ctrl_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    self->ctrl_row = ctrl_row;
    gtk_widget_set_valign(ctrl_row, GTK_ALIGN_CENTER);

    GtkWidget *t_btns = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    gtk_widget_set_valign(t_btns, GTK_ALIGN_CENTER);
    self->btn_prev = mod_window_create_nav_button("⏮", G_CALLBACK(on_prev_track_clicked), self);
    self->btn_play = mod_window_create_nav_button("▶", G_CALLBACK(on_play_toggle_clicked), self);
    self->btn_stop = mod_window_create_nav_button("⏹", G_CALLBACK(on_stop_clicked), self);
    self->btn_next = mod_window_create_nav_button("⏭", G_CALLBACK(on_next_track_clicked), self);
    gtk_widget_add_css_class(self->btn_prev, "mod-t-btn");
    gtk_widget_add_css_class(self->btn_play, "mod-t-btn");
    gtk_widget_add_css_class(self->btn_stop, "mod-t-btn");
    gtk_widget_add_css_class(self->btn_next, "mod-t-btn");
    gtk_box_append(GTK_BOX(t_btns), self->btn_prev);
    gtk_box_append(GTK_BOX(t_btns), self->btn_play);
    gtk_box_append(GTK_BOX(t_btns), self->btn_stop);
    gtk_box_append(GTK_BOX(t_btns), self->btn_next);

    GtkWidget *sub_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(sub_box, "mod-subsong-box");
    gtk_widget_set_valign(sub_box, GTK_ALIGN_CENTER);
    self->btn_sub_prev = gtk_button_new_with_label("◀");
    self->lbl_sub_readout = gtk_label_new("SUB 0/0");
    gtk_widget_add_css_class(self->lbl_sub_readout, "mod-subsong-readout");
    gtk_widget_set_valign(self->lbl_sub_readout, GTK_ALIGN_CENTER);
    self->btn_sub_next = gtk_button_new_with_label("▶");
    g_signal_connect(self->btn_sub_prev, "clicked", G_CALLBACK(on_sub_prev_clicked), self);
    g_signal_connect(self->btn_sub_next, "clicked", G_CALLBACK(on_sub_next_clicked), self);
    gtk_box_append(GTK_BOX(sub_box), self->btn_sub_prev);
    gtk_box_append(GTK_BOX(sub_box), self->lbl_sub_readout);
    gtk_box_append(GTK_BOX(sub_box), self->btn_sub_next);

    self->btn_loop_mode = gtk_button_new_with_label("ADVANCE");
    gtk_widget_add_css_class(self->btn_loop_mode, "mod-loop-btn");
    gtk_widget_set_tooltip_text(self->btn_loop_mode, "Cycle end-of-song behavior");
    gtk_widget_set_valign(self->btn_loop_mode, GTK_ALIGN_CENTER);
    g_signal_connect(self->btn_loop_mode, "clicked", G_CALLBACK(on_loop_mode_clicked), self);

    self->seek_scale = create_scale_widget(0.0, 1.0, 0.0, "player-seek-scale", 24,
                                           G_CALLBACK(on_seek_value_changed), self);
    gtk_widget_set_hexpand(self->seek_scale, TRUE);

    GtkWidget *vol_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
    gtk_widget_set_valign(vol_box, GTK_ALIGN_CENTER);
    self->btn_mute = gtk_button_new();
    gtk_widget_add_css_class(self->btn_mute, "mod-vol-mute");
    gtk_widget_set_tooltip_text(self->btn_mute, "Mute / Unmute (M)");
    gtk_widget_set_valign(self->btn_mute, GTK_ALIGN_CENTER);
    self->mute_icon = gtk_image_new_from_icon_name("audio-volume-high-symbolic");
    gtk_image_set_pixel_size(GTK_IMAGE(self->mute_icon), 14);
    gtk_widget_set_valign(self->mute_icon, GTK_ALIGN_CENTER);
    gtk_button_set_child(GTK_BUTTON(self->btn_mute), self->mute_icon);
    g_signal_connect(self->btn_mute, "clicked", G_CALLBACK(on_vol_mute_clicked), self);

    self->vol_scale = create_scale_widget(0.0, 100.0, 85.0, "player-volume-scale", 32,
                                          G_CALLBACK(on_vol_changed), self);
    self->lbl_vol_readout = gtk_label_new("85%");
    gtk_widget_add_css_class(self->lbl_vol_readout, "mod-vol-pct");
    gtk_widget_set_size_request(self->lbl_vol_readout, 36, -1);
    gtk_label_set_xalign(GTK_LABEL(self->lbl_vol_readout), 1.0f);
    gtk_widget_set_valign(self->lbl_vol_readout, GTK_ALIGN_CENTER);

    gtk_box_append(GTK_BOX(vol_box), self->btn_mute);
    gtk_box_append(GTK_BOX(vol_box), self->vol_scale);
    gtk_box_append(GTK_BOX(vol_box), self->lbl_vol_readout);

    gtk_box_append(GTK_BOX(ctrl_row), t_btns);
    gtk_box_append(GTK_BOX(ctrl_row), sub_box);
    gtk_box_append(GTK_BOX(ctrl_row), self->btn_loop_mode);
    gtk_box_append(GTK_BOX(ctrl_row), self->seek_scale);
    gtk_box_append(GTK_BOX(ctrl_row), vol_box);

    gtk_box_append(GTK_BOX(strip), np_row);
    gtk_box_append(GTK_BOX(strip), ctrl_row);
    return strip;
}

static GtkWidget *
create_counter_cell(const char *lbl, const char *val, gboolean accent_val,
                    gboolean is_last, GtkWidget **out_val_lbl)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_add_css_class(box, "mod-counter-cell");
    if (is_last) gtk_widget_add_css_class(box, "last");
    gtk_widget_set_hexpand(box, TRUE);

    GtkWidget *l_k = gtk_label_new(lbl);
    gtk_widget_add_css_class(l_k, "mod-counter-lbl");
    gtk_label_set_xalign(GTK_LABEL(l_k), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(l_k), PANGO_ELLIPSIZE_END);

    GtkWidget *l_v = gtk_label_new(val);
    gtk_widget_add_css_class(l_v, "mod-counter-val");
    if (accent_val) gtk_widget_add_css_class(l_v, "accent");
    gtk_label_set_xalign(GTK_LABEL(l_v), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(l_v), PANGO_ELLIPSIZE_END);

    gtk_box_append(GTK_BOX(box), l_k);
    gtk_box_append(GTK_BOX(box), l_v);
    if (out_val_lbl) *out_val_lbl = l_v;
    return box;
}

static GtkWidget *
create_dsp_seg_group(KajoModWindow *self, const char *title, int kind,
                     const char *const *labels, int count, int active)
{
    GtkWidget *grp = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_widget_add_css_class(grp, "mod-dsp-group");
    gtk_widget_set_valign(grp, GTK_ALIGN_CENTER);
    GtkWidget *lbl = gtk_label_new(title);
    gtk_widget_add_css_class(lbl, "mod-dsp-label");
    gtk_widget_set_valign(lbl, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(grp), lbl);
    gtk_box_append(GTK_BOX(grp), build_segmented_group(self, kind, labels, count, active));
    return grp;
}

static GtkWidget *
build_deck_view(KajoModWindow *self)
{
    GtkWidget *deck = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_add_css_class(deck, "mod-deck-view");
    gtk_widget_set_hexpand(deck, TRUE);
    gtk_widget_set_vexpand(deck, TRUE);

    /* 1. 6-Cell Telemetry Strip */
    GtkWidget *cnt_grid = gtk_grid_new();
    self->cnt_grid = cnt_grid;
    gtk_widget_add_css_class(cnt_grid, "mod-counter-strip");
    gtk_grid_set_column_homogeneous(GTK_GRID(cnt_grid), TRUE);
    gtk_grid_set_column_spacing(GTK_GRID(cnt_grid), 6);
    gtk_grid_set_row_spacing(GTK_GRID(cnt_grid), 4);

    self->cnt_cells[0] = create_counter_cell("SUBSONG", "00/00", TRUE,  FALSE, &self->cnt_sub);
    self->cnt_cells[1] = create_counter_cell("VOICES",  "-- CH", FALSE, FALSE, &self->cnt_voices);
    self->cnt_cells[2] = create_counter_cell("TIMING",  "-- Hz", FALSE, FALSE, &self->cnt_timing);
    self->cnt_cells[3] = create_counter_cell("CLOCK",   "IDLE",  FALSE, FALSE, &self->cnt_clock);
    self->cnt_cells[4] = create_counter_cell("FORMAT",  "--",    FALSE, FALSE, &self->cnt_format);
    self->cnt_cells[5] = create_counter_cell("ENGINE",  "IDLE",  TRUE,  TRUE,  &self->cnt_engine);
    for (int i = 0; i < 6; i++)
        gtk_grid_attach(GTK_GRID(cnt_grid), self->cnt_cells[i], i, 0, 1, 1);

    /* 2. Oscilloscope + 16-Band FFT + 4-Ch Pills */
    GtkWidget *scope_deck = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(scope_deck, "mod-scope-deck");

    GtkWidget *vis_grid = gtk_grid_new();
    gtk_grid_set_column_homogeneous(GTK_GRID(vis_grid), TRUE);
    gtk_grid_set_column_spacing(GTK_GRID(vis_grid), 6);
    gtk_widget_set_margin_start(vis_grid, 6);
    gtk_widget_set_margin_end(vis_grid, 6);
    gtk_widget_set_margin_top(vis_grid, 6);
    gtk_widget_set_margin_bottom(vis_grid, 5);

    self->scope_area = kajo_mod_scope_new();
    self->fft_area   = kajo_mod_fft_new();
    gtk_grid_attach(GTK_GRID(vis_grid), self->scope_area, 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(vis_grid), self->fft_area,   1, 0, 1, 1);

    GtkWidget *ch_grid = gtk_grid_new();
    self->ch_grid = ch_grid;
    gtk_widget_add_css_class(ch_grid, "mod-channel-header");
    gtk_grid_set_column_homogeneous(GTK_GRID(ch_grid), TRUE);
    gtk_grid_set_column_spacing(GTK_GRID(ch_grid), 6);
    gtk_grid_set_row_spacing(GTK_GRID(ch_grid), 4);

    for (int i = 0; i < 4; i++) {
        GtkWidget *pill = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
        gtk_widget_add_css_class(pill, "mod-channel-pill");
        gtk_widget_set_hexpand(pill, TRUE);
        gtk_widget_set_valign(pill, GTK_ALIGN_CENTER);

        self->ch_names[i] = gtk_label_new("CH");
        gtk_widget_add_css_class(self->ch_names[i], "mod-channel-name");
        gtk_label_set_ellipsize(GTK_LABEL(self->ch_names[i]), PANGO_ELLIPSIZE_END);
        gtk_label_set_width_chars(GTK_LABEL(self->ch_names[i]), 3);
        gtk_label_set_max_width_chars(GTK_LABEL(self->ch_names[i]), 8);
        gtk_widget_set_valign(self->ch_names[i], GTK_ALIGN_CENTER);

        self->ch_vus[i] = gtk_level_bar_new_for_interval(0.0, 1.0);
        gtk_level_bar_set_value(GTK_LEVEL_BAR(self->ch_vus[i]), 0.0);
        gtk_widget_set_size_request(self->ch_vus[i], 14, 6);
        gtk_widget_set_hexpand(self->ch_vus[i], TRUE);
        gtk_widget_set_valign(self->ch_vus[i], GTK_ALIGN_CENTER);

        GtkWidget *btn_m = gtk_button_new_with_label("M");
        gtk_widget_add_css_class(btn_m, "mod-ms-btn");
        gtk_widget_set_valign(btn_m, GTK_ALIGN_CENTER);
        g_signal_connect(btn_m, "clicked", G_CALLBACK(on_mute_clicked), self);

        GtkWidget *btn_s = gtk_button_new_with_label("S");
        gtk_widget_add_css_class(btn_s, "mod-ms-btn");
        gtk_widget_set_valign(btn_s, GTK_ALIGN_CENTER);
        g_signal_connect(btn_s, "clicked", G_CALLBACK(on_solo_clicked), self);

        gtk_box_append(GTK_BOX(pill), self->ch_names[i]);
        gtk_box_append(GTK_BOX(pill), self->ch_vus[i]);
        gtk_box_append(GTK_BOX(pill), btn_m);
        gtk_box_append(GTK_BOX(pill), btn_s);
        self->ch_pills[i] = pill;
        self->ch_btn_m[i] = btn_m;
        self->ch_btn_s[i] = btn_s;
        gtk_grid_attach(GTK_GRID(ch_grid), pill, i, 0, 1, 1);
    }

    gtk_box_append(GTK_BOX(scope_deck), vis_grid);
    gtk_box_append(GTK_BOX(scope_deck), ch_grid);

    /* 3. DSP Strip */
    GtkWidget *dsp_strip = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_add_css_class(dsp_strip, "mod-dsp-strip");

    GtkWidget *dsp_row1 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    self->dsp_row1 = dsp_row1;
    static const char *const k_flt_labels[] = { "A500", "A1200", "NEAR", "LIN", "SINC" };
    static const char *const k_led_labels[] = { "AUTO", "ON", "OFF" };
    static const char *const k_sid_labels[] = { "AUTO", "6581", "8580" };
    self->grp_filter = create_dsp_seg_group(self, "FLT", 1, k_flt_labels, 5, (int)self->dsp.filter_mode);
    self->grp_led    = create_dsp_seg_group(self, "LED", 2, k_led_labels, 3, (int)self->dsp.led_mode);
    self->grp_sid    = create_dsp_seg_group(self, "SID", 3, k_sid_labels, 3, (int)self->dsp.sid_model);
    gtk_box_append(GTK_BOX(dsp_row1), self->grp_filter);
    gtk_box_append(GTK_BOX(dsp_row1), self->grp_led);
    gtk_box_append(GTK_BOX(dsp_row1), self->grp_sid);

    self->dsp_row1_sub = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(self->dsp_row1_sub, "mod-dsp-row-1-sub");
    gtk_widget_set_visible(self->dsp_row1_sub, FALSE);

    GtkWidget *dsp_row2 = gtk_grid_new();
    self->dsp_row2 = dsp_row2;
    gtk_widget_add_css_class(dsp_row2, "mod-dsp-row-2");
    gtk_grid_set_column_homogeneous(GTK_GRID(dsp_row2), TRUE);
    gtk_grid_set_column_spacing(GTK_GRID(dsp_row2), 8);
    gtk_grid_set_row_spacing(GTK_GRID(dsp_row2), 4);

    GtkWidget *box_sep = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
    gtk_widget_add_css_class(box_sep, "mod-dsp-group");
    GtkWidget *lbl_sep = gtk_label_new("SEP");
    gtk_widget_add_css_class(lbl_sep, "mod-dsp-label");
    int init_sep = CLAMP((int)self->dsp.stereo_sep_pct, 0, 100);
    self->scale_sep = create_scale_widget(0.0, 100.0, (double)init_sep, "player-volume-scale", 48,
                                          G_CALLBACK(on_sep_changed), self);
    gtk_widget_set_hexpand(self->scale_sep, TRUE);
    g_autofree gchar *init_sep_txt = g_strdup_printf("%d%%", init_sep);
    self->lbl_sep_readout = gtk_label_new(init_sep_txt);
    gtk_widget_add_css_class(self->lbl_sep_readout, "mod-counter-val");
    gtk_widget_add_css_class(self->lbl_sep_readout, "accent");
    gtk_box_append(GTK_BOX(box_sep), lbl_sep);
    gtk_box_append(GTK_BOX(box_sep), self->scale_sep);
    gtk_box_append(GTK_BOX(box_sep), self->lbl_sep_readout);

    self->grp_tempo = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
    gtk_widget_add_css_class(self->grp_tempo, "mod-dsp-group");
    GtkWidget *lbl_tmp = gtk_label_new("TEMPO");
    gtk_widget_add_css_class(lbl_tmp, "mod-dsp-label");
    self->scale_tempo = create_scale_widget(50.0, 200.0, 100.0, "player-volume-scale", 48,
                                            G_CALLBACK(on_tempo_changed), self);
    gtk_widget_set_hexpand(self->scale_tempo, TRUE);
    self->lbl_tempo_readout = gtk_label_new("1.00x");
    gtk_widget_add_css_class(self->lbl_tempo_readout, "mod-counter-val");
    gtk_box_append(GTK_BOX(self->grp_tempo), lbl_tmp);
    gtk_box_append(GTK_BOX(self->grp_tempo), self->scale_tempo);
    gtk_box_append(GTK_BOX(self->grp_tempo), self->lbl_tempo_readout);
    gtk_box_append(GTK_BOX(self->grp_tempo),
                   mod_window_create_nav_button("1:1", G_CALLBACK(on_tempo_reset_clicked), self));

    self->dsp_row2_cells[0] = box_sep;
    self->dsp_row2_cells[1] = self->grp_tempo;
    gtk_grid_attach(GTK_GRID(dsp_row2), box_sep, 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(dsp_row2), self->grp_tempo, 1, 0, 1, 1);

    gtk_box_append(GTK_BOX(dsp_strip), dsp_row1);
    gtk_box_append(GTK_BOX(dsp_strip), self->dsp_row1_sub);
    gtk_box_append(GTK_BOX(dsp_strip), dsp_row2);

    /* 4. Inspector Card (Samples/$D400 + STIL/.NFO) */
    gtk_box_append(GTK_BOX(deck), cnt_grid);
    gtk_box_append(GTK_BOX(deck), scope_deck);
    gtk_box_append(GTK_BOX(deck), dsp_strip);
    gtk_box_append(GTK_BOX(deck), mod_inspector_build_card(self));

    return deck;
}

static const KajoShortcutEntry k_mod_shortcuts[] = {
    { "WINDOW & VIEWS", "Ctrl+Q / Ctrl+W", "Close Window" },
    { "WINDOW & VIEWS", "Ctrl+1..4 / 1..4", "Switch View (Deck / Playlist / Library / Split)" },
    { "WINDOW & VIEWS", "Ctrl+B", "Toggle Explorer Folder Tree" },
    { "WINDOW & VIEWS", "Ctrl+,", "Open Kajo Settings (Mod)" },
    { "WINDOW & VIEWS", "F1", "Show Keyboard Shortcuts" },
    { "PLAYBACK & SUBSONGS", "Space", "Play / Pause Toggle" },
    { "PLAYBACK & SUBSONGS", "[ / ]  or  Ctrl+Left/Right", "Previous / Next Subsong" },
    { "PLAYBACK & SUBSONGS", "M", "Mute / Unmute Output" },
    { "LIBRARY EXPLORER", "Alt+Left / Alt+Right", "Back / Forward Folder History" },
    { "LIBRARY EXPLORER", "Alt+Up / Backspace", "Parent Folder Up" },
    { "LIBRARY EXPLORER", "Ctrl+R / F5", "Reload Current Library Folder" },
    { "QUEUE & FILTERING", "Ctrl+O / Ctrl+Shift+O", "Add Files / Add Folder to Queue" },
    { "QUEUE & FILTERING", "Ctrl+F / Ctrl+Shift+F", "Focus Folder Filter / Search All Roots" },
    { "QUEUE & FILTERING", "Esc", "Clear Filter / Restore Folder / Focus List" },
};

void
mod_window_show_shortcuts_dialog(KajoModWindow *self)
{
    if (!self) return;
    kajo_chrome_show_shortcuts_dialog(
        GTK_WINDOW(self), "KAJO MOD", k_mod_shortcuts, G_N_ELEMENTS(k_mod_shortcuts)
    );
}

static void
focus_active_filter(KajoModWindow *self)
{
    if (!self) return;
    if (self->view_mode == KAJO_MOD_VIEW_PLAYLIST) {
        if (self->entry_filter) {
            gtk_widget_grab_focus(self->entry_filter);
            gtk_editable_select_region(GTK_EDITABLE(self->entry_filter), 0, -1);
        }
        return;
    }
    if (self->view_mode == KAJO_MOD_VIEW_DECK) {
        KajoModViewMode target = (self->effective_width >= 600)
            ? KAJO_MOD_VIEW_SPLIT
            : KAJO_MOD_VIEW_LIBRARY;
        mod_window_set_view_mode(self, target);
    }
    mod_library_view_focus_search(self);
}

static void
focus_all_roots_filter(KajoModWindow *self)
{
    if (!self) return;
    if (self->view_mode == KAJO_MOD_VIEW_DECK || self->view_mode == KAJO_MOD_VIEW_PLAYLIST) {
        KajoModViewMode target = (self->effective_width >= 600)
            ? KAJO_MOD_VIEW_SPLIT
            : KAJO_MOD_VIEW_LIBRARY;
        mod_window_set_view_mode(self, target);
    }
    mod_library_view_focus_all_roots_search(self);
}

static gboolean
on_key_pressed(GtkEventControllerKey *ctrl G_GNUC_UNUSED,
               guint                  keyval,
               guint                  keycode G_GNUC_UNUSED,
               GdkModifierType        state,
               gpointer               user_data)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(user_data);
    gboolean ctrl_mod  = (state & GDK_CONTROL_MASK) != 0;
    gboolean shift_mod = (state & GDK_SHIFT_MASK) != 0;
    gboolean alt_mod   = (state & GDK_ALT_MASK) != 0;

    if (keyval == GDK_KEY_Escape) {
        if (self->entry_filter) {
            const char *q = gtk_editable_get_text(GTK_EDITABLE(self->entry_filter));
            if (q && q[0] != '\0') {
                gtk_editable_set_text(GTK_EDITABLE(self->entry_filter), "");
                if (self->pl_listbox)
                    gtk_widget_grab_focus(self->pl_listbox);
                return TRUE;
            }
            GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(self));
            if (focus && (focus == self->entry_filter ||
                          gtk_widget_is_ancestor(focus, self->entry_filter))) {
                if (self->pl_listbox)
                    gtk_widget_grab_focus(self->pl_listbox);
                return TRUE;
            }
        }
        if (mod_library_view_handle_escape(self))
            return TRUE;
        return FALSE;
    }

    if (!ctrl_mod && !alt_mod && !shift_mod && keyval == GDK_KEY_F1) {
        mod_window_show_shortcuts_dialog(self);
        return TRUE;
    }

    if (ctrl_mod && !shift_mod && !alt_mod &&
        (keyval == GDK_KEY_q || keyval == GDK_KEY_Q ||
         keyval == GDK_KEY_w || keyval == GDK_KEY_W)) {
        gtk_window_close(GTK_WINDOW(self));
        return TRUE;
    }
    if (ctrl_mod && !shift_mod && !alt_mod && (keyval == GDK_KEY_f || keyval == GDK_KEY_F)) {
        focus_active_filter(self);
        return TRUE;
    }
    if (ctrl_mod && shift_mod && !alt_mod && (keyval == GDK_KEY_f || keyval == GDK_KEY_F)) {
        focus_all_roots_filter(self);
        return TRUE;
    }
    if (ctrl_mod && !shift_mod && !alt_mod && (keyval == GDK_KEY_b || keyval == GDK_KEY_B)) {
        toggle_explorer_tree_smart(self);
        return TRUE;
    }
    if (ctrl_mod && !shift_mod && !alt_mod && (keyval == GDK_KEY_o || keyval == GDK_KEY_O)) {
        mod_window_request_add_files(self);
        return TRUE;
    }
    if (ctrl_mod && shift_mod && !alt_mod && (keyval == GDK_KEY_o || keyval == GDK_KEY_O)) {
        mod_window_request_add_dir(self);
        return TRUE;
    }
    if (ctrl_mod && !shift_mod && !alt_mod && keyval == GDK_KEY_comma) {
        kajo_chrome_open_settings("mod");
        return TRUE;
    }
    if (ctrl_mod && !shift_mod && !alt_mod && keyval == GDK_KEY_1) {
        mod_window_set_view_mode(self, KAJO_MOD_VIEW_DECK);
        return TRUE;
    }
    if (ctrl_mod && !shift_mod && !alt_mod && keyval == GDK_KEY_2) {
        mod_window_set_view_mode(self, KAJO_MOD_VIEW_PLAYLIST);
        return TRUE;
    }
    if (ctrl_mod && !shift_mod && !alt_mod && keyval == GDK_KEY_3) {
        mod_window_set_view_mode(self, KAJO_MOD_VIEW_LIBRARY);
        return TRUE;
    }
    if (ctrl_mod && !shift_mod && !alt_mod && keyval == GDK_KEY_4) {
        mod_window_set_view_mode(self, KAJO_MOD_VIEW_SPLIT);
        return TRUE;
    }
    if ((ctrl_mod && !shift_mod && !alt_mod && (keyval == GDK_KEY_r || keyval == GDK_KEY_R)) ||
        (!ctrl_mod && !alt_mod && keyval == GDK_KEY_F5)) {
        mod_library_view_reload_current(self);
        return TRUE;
    }
    if (alt_mod && !ctrl_mod && keyval == GDK_KEY_Left) {
        return mod_library_view_go_back(self);
    }
    if (alt_mod && !ctrl_mod && keyval == GDK_KEY_Right) {
        return mod_library_view_go_forward(self);
    }
    if (alt_mod && !ctrl_mod && keyval == GDK_KEY_Up) {
        return mod_library_view_go_up(self);
    }
    if (ctrl_mod && !alt_mod && keyval == GDK_KEY_Left) {
        on_sub_prev_clicked(NULL, self);
        return TRUE;
    }
    if (ctrl_mod && !alt_mod && keyval == GDK_KEY_Right) {
        on_sub_next_clicked(NULL, self);
        return TRUE;
    }

    if (kajo_chrome_is_text_input_focused(GTK_WINDOW(self)))
        return FALSE;

    if (!ctrl_mod && !alt_mod) {
        if (keyval == GDK_KEY_1) { mod_window_set_view_mode(self, KAJO_MOD_VIEW_DECK);     return TRUE; }
        if (keyval == GDK_KEY_2) { mod_window_set_view_mode(self, KAJO_MOD_VIEW_PLAYLIST); return TRUE; }
        if (keyval == GDK_KEY_3) { mod_window_set_view_mode(self, KAJO_MOD_VIEW_LIBRARY);  return TRUE; }
        if (keyval == GDK_KEY_4) { mod_window_set_view_mode(self, KAJO_MOD_VIEW_SPLIT);    return TRUE; }
        if (keyval == GDK_KEY_space) { on_play_toggle_clicked(NULL, self); return TRUE; }
        if (keyval == GDK_KEY_bracketleft)  { on_sub_prev_clicked(NULL, self); return TRUE; }
        if (keyval == GDK_KEY_bracketright) { on_sub_next_clicked(NULL, self); return TRUE; }
        if (keyval == GDK_KEY_m || keyval == GDK_KEY_M) { on_vol_mute_clicked(NULL, self); return TRUE; }
        if (keyval == GDK_KEY_BackSpace &&
            (self->view_mode == KAJO_MOD_VIEW_LIBRARY || self->view_mode == KAJO_MOD_VIEW_SPLIT)) {
            return mod_library_view_go_up(self);
        }
    }
    return FALSE;
}

static void
kajo_mod_window_dispose(GObject *object)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(object);
    if (self->responsive_ctrl) {
        kajo_responsive_detach(self->responsive_ctrl);
        self->responsive_ctrl = NULL;
    }
    if (self->scan_cancellable) {
        g_cancellable_cancel(self->scan_cancellable);
        g_clear_object(&self->scan_cancellable);
    }
    if (self->activate_cancellable) {
        g_cancellable_cancel(self->activate_cancellable);
        g_clear_object(&self->activate_cancellable);
    }
    self->activate_generation++;
    if (self->tick_id != 0) {
        g_source_remove(self->tick_id);
        self->tick_id = 0;
    }
    if (self->cfg_sub_id != 0) {
        kajo_config_store_unsubscribe(NULL, self->cfg_sub_id);
        self->cfg_sub_id = 0;
    }

    detach_pane_from_parent(self->playlist_pane);
    g_clear_object(&self->playlist_pane);
    detach_pane_from_parent(self->library_pane);
    g_clear_object(&self->library_pane);
    mod_library_view_dispose(self);

    g_clear_pointer(&self->audio, kajo_mod_audio_free);
    g_clear_pointer(&self->playlist, kajo_mod_playlist_free);
    g_clear_pointer(&self->last_browse_dir, g_free);
    kajo_mod_uade_probe_shutdown();
    G_OBJECT_CLASS(kajo_mod_window_parent_class)->dispose(object);
}

static void
kajo_mod_window_init(KajoModWindow *self)
{
    kajo_mod_archive_cache_sweep_stale();
    kajo_mod_dsp_config_init(&self->dsp);
    apply_shell_config_to_mod(self, FALSE);
    self->audio = kajo_mod_audio_new();
    kajo_mod_audio_set_song_ended_callback(self->audio,
                                           on_audio_song_ended,
                                           mod_window_weak_ref_new(self),
                                           mod_window_weak_ref_free);
    self->playlist            = kajo_mod_playlist_new();
    self->scan_cancellable    = g_cancellable_new();
    self->active_pl_index     = -1;
    self->sub_cur             = 0;
    self->sub_max             = 0;
    self->playing             = FALSE;
    self->stopped             = TRUE;
    self->sim_col_width       = 0;
    self->col_tier            = KAJO_COL_L;
    self->effective_width     = 1070;
    self->view_mode           = KAJO_MOD_VIEW_SPLIT;
    self->preferred_non_split = KAJO_MOD_VIEW_LIBRARY;

    self->cfg_sub_id = kajo_config_store_subscribe(
        NULL, KAJO_CONFIG_DOMAIN_MOD, on_mod_config_changed,
        mod_window_weak_ref_new(self), mod_window_weak_ref_free);

    gtk_window_set_title(GTK_WINDOW(self), "Kajo Mod");
    kajo_chrome_window_init(GTK_WINDOW(self), "shell-mod-window");

    self->root_vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_window_set_child(GTK_WINDOW(self), self->root_vbox);

    /* 1. Header */
    gtk_box_append(GTK_BOX(self->root_vbox), build_header_bar(self));

    /* 2. Slim Persistent Transport Strip */
    gtk_box_append(GTK_BOX(self->root_vbox), build_persistent_transport_strip(self));
    update_loop_button(self);
    update_dsp_summary_button(self);

    /* 3. Workspace Host */
    self->workspace_host = gtk_stack_new();
    gtk_widget_set_hexpand(self->workspace_host, TRUE);
    gtk_widget_set_vexpand(self->workspace_host, TRUE);
    gtk_stack_set_hhomogeneous(GTK_STACK(self->workspace_host), FALSE);
    gtk_stack_set_vhomogeneous(GTK_STACK(self->workspace_host), FALSE);
    gtk_stack_set_transition_type(GTK_STACK(self->workspace_host), GTK_STACK_TRANSITION_TYPE_NONE);

    self->view_deck = build_deck_view(self);

    self->view_single_slot = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_hexpand(self->view_single_slot, TRUE);
    gtk_widget_set_vexpand(self->view_single_slot, TRUE);

    self->view_split_paned = gtk_paned_new(GTK_ORIENTATION_VERTICAL);
    gtk_widget_add_css_class(self->view_split_paned, "mod-split-paned");
    gtk_widget_set_hexpand(self->view_split_paned, TRUE);
    gtk_widget_set_vexpand(self->view_split_paned, TRUE);
    gtk_paned_set_resize_start_child(GTK_PANED(self->view_split_paned), TRUE);
    gtk_paned_set_shrink_start_child(GTK_PANED(self->view_split_paned), TRUE);
    gtk_paned_set_resize_end_child(GTK_PANED(self->view_split_paned), TRUE);
    gtk_paned_set_shrink_end_child(GTK_PANED(self->view_split_paned), TRUE);

    self->playlist_pane = g_object_ref_sink(mod_playlist_view_build(self));
    self->library_pane  = g_object_ref_sink(mod_library_view_build(self));

    gtk_stack_add_named(GTK_STACK(self->workspace_host), self->view_deck,        "deck");
    gtk_stack_add_named(GTK_STACK(self->workspace_host), self->view_single_slot, "single");
    gtk_stack_add_named(GTK_STACK(self->workspace_host), self->view_split_paned, "split");

    gtk_box_append(GTK_BOX(self->root_vbox), self->workspace_host);

    /* 4. Slim Status Bar */
    GtkWidget *status_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_add_css_class(status_bar, "kajo-status-bar");
    gtk_widget_add_css_class(status_bar, "mod-status-bar");
    mod_window_append_row_label(status_bar, "● PW 48kHz/S16 │", "mod-pw-dot", -1, 0.0f, FALSE);

    self->lbl_status_engine = gtk_label_new("");
    gtk_label_set_ellipsize(GTK_LABEL(self->lbl_status_engine), PANGO_ELLIPSIZE_END);
    gtk_label_set_xalign(GTK_LABEL(self->lbl_status_engine), 0.0f);
    gtk_widget_set_hexpand(self->lbl_status_engine, TRUE);
    gtk_widget_set_valign(self->lbl_status_engine, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(status_bar), self->lbl_status_engine);

    self->bdg_mode = mod_window_create_badge_label("IDLE", NULL);
    gtk_box_append(GTK_BOX(status_bar), self->bdg_mode);
    self->lbl_status_hint = gtk_label_new("1-4:VIEW  SPACE:PLAY  [/]:SUB  ALT+←/→:HIST  CTRL+F:FILTER  F1:KEYS");
    gtk_label_set_xalign(GTK_LABEL(self->lbl_status_hint), 1.0f);
    gtk_widget_set_valign(self->lbl_status_hint, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(status_bar), self->lbl_status_hint);
    gtk_box_append(GTK_BOX(self->root_vbox), status_bar);

    GtkEventController *key_ctrl = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(key_ctrl, GTK_PHASE_CAPTURE);
    g_signal_connect(key_ctrl, "key-pressed", G_CALLBACK(on_key_pressed), self);
    gtk_widget_add_controller(GTK_WIDGET(self), key_ctrl);

    g_signal_connect(self, "map",     G_CALLBACK(on_window_map),     NULL);
    g_signal_connect(self, "unmap",   G_CALLBACK(on_window_unmap),   NULL);

    self->responsive_ctrl = kajo_responsive_attach(
        GTK_WINDOW(self), KAJO_FOOTPRINT_A, on_mod_responsive_tier, self
    );
    kajo_responsive_bind_float_button(self->responsive_ctrl, self->btn_float);
    kajo_responsive_bind_title_label(self->responsive_ctrl, self->lbl_app_title, "KAJO MOD", "KAJO MOD", "MOD");

    mod_window_reset_ui_to_idle(self);
    mod_playlist_view_rebuild(self);
    apply_view_mode_internal(self, KAJO_MOD_VIEW_SPLIT, FALSE);
    kajo_responsive_sync(self->responsive_ctrl);
}

static void
kajo_mod_window_class_init(KajoModWindowClass *klass)
{
    GObjectClass *object_class = G_OBJECT_CLASS(klass);
    object_class->dispose = kajo_mod_window_dispose;
}

KajoModWindow *
kajo_mod_window_new(GtkApplication *app, int initial_width, int initial_height)
{
    int w = (initial_width >= 460) ? initial_width : 1070;
    int h = (initial_height >= 460) ? initial_height : 856;

    KajoModWindow *self = g_object_new(KAJO_TYPE_MOD_WINDOW,
                                       "application", app,
                                       "default-width", w,
                                       "default-height", h,
                                       NULL);
    if (self->responsive_ctrl)
        kajo_responsive_sync(self->responsive_ctrl);
    return self;
}
