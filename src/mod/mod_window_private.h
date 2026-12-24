#ifndef KAJO_MOD_WINDOW_PRIVATE_H
#define KAJO_MOD_WINDOW_PRIVATE_H

/* Internal to src/mod/: KajoModWindow instance struct and helpers shared
 * across mod_window.c, mod_inspector.c, mod_playlist_view.c, and
 * mod_library_view.c. Not a public API. */

#include "mod_window.h"
#include "mod_engine.h"
#include "mod_audio.h"
#include "mod_playlist.h"
#include "../config.h"
#include "../compositor/compositor.h"
#include "../common/kajo_chrome.h"
#include <string.h>

G_BEGIN_DECLS

typedef enum {
    KAJO_MOD_VIEW_DECK = 0,
    KAJO_MOD_VIEW_PLAYLIST,
    KAJO_MOD_VIEW_LIBRARY,
    KAJO_MOD_VIEW_SPLIT,
} KajoModViewMode;

typedef struct _KajoModLibraryView KajoModLibraryView;

struct _KajoModWindow {
    GtkApplicationWindow parent_instance;

    GtkWidget *root_vbox;
    KajoResponsiveController *responsive_ctrl;
    KajoColTier col_tier;
    int        sim_col_width;
    int        effective_width;

    /* Backend Audio, Playlist & DSP State */
    KajoModAudio     *audio;
    KajoModPlaylist  *playlist;
    KajoModDspConfig  dsp;
    int               active_pl_index;
    guint64           audio_gen;
    guint             tick_id;
    gboolean          updating_seek;
    gboolean          updating_dsp_ui;
    gboolean          solo_ch[4];
    GCancellable     *scan_cancellable;
    guint             active_scans;
    GCancellable     *activate_cancellable;
    guint64           activate_generation;
    gchar            *last_browse_dir;
    guint             cfg_sub_id;

    /* 1. Frameless Header Bar & Mode Tabs */
    GtkWidget *hdr_bar;
    GtkWidget *lbl_app_title;
    GtkWidget *btn_overflow;
    GtkWidget *overflow_menu_box;
    GtkWidget *btn_float;
    GtkWidget *hdr_engine_badge;
    GtkWidget *btn_tab_deck;
    GtkWidget *btn_tab_playlist;
    GtkWidget *btn_tab_library;
    GtkWidget *btn_tab_split;

    /* 2. Slim Persistent Now-Playing & Transport Strip (~90px) */
    GtkWidget *ctrl_row;
    GtkWidget *np_state_dot;
    GtkWidget *lbl_title;
    GtkWidget *lbl_sub;
    GtkWidget *lbl_t0;
    GtkWidget *lbl_t1;
    GtkWidget *lbl_time_sep;
    GtkWidget *btn_micro_vu;
    GtkWidget *micro_vu;
    GtkWidget *btn_dsp_summary;
    GtkWidget *btn_prev;
    GtkWidget *btn_play;
    GtkWidget *btn_stop;
    GtkWidget *btn_next;
    GtkWidget *btn_sub_prev;
    GtkWidget *lbl_sub_readout;
    GtkWidget *btn_sub_next;
    GtkWidget *btn_loop_mode;
    GtkWidget *seek_scale;
    GtkWidget *btn_mute;
    GtkWidget *mute_icon;
    GtkWidget *vol_scale;
    GtkWidget *lbl_vol_readout;
    gboolean   vol_muted;
    double     saved_vol;
    int        sub_cur;
    int        sub_max;
    gboolean   playing;
    gboolean   stopped;

    /* 3. Full-Height Workspace Body & Persistent Subviews */
    GtkWidget        *workspace_host;
    GtkWidget        *view_deck;
    GtkWidget        *view_single_slot;
    GtkWidget        *view_split_paned;
    GtkWidget        *playlist_pane; /* Strongly referenced for clean reparenting */
    GtkWidget        *library_pane;  /* Strongly referenced for clean reparenting */
    KajoModViewMode   view_mode;
    KajoModViewMode   preferred_non_split;
    gboolean          auto_return_split;
    gboolean          split_pos_initialized;

    /* DECK View: Telemetry, Channels, Scope/FFT, DSP, Inspector */
    GtkWidget *cnt_grid;
    GtkWidget *cnt_cells[6];
    GtkWidget *cnt_sub;
    GtkWidget *cnt_voices;
    GtkWidget *cnt_timing;
    GtkWidget *cnt_clock;
    GtkWidget *cnt_format;
    GtkWidget *cnt_engine;

    GtkWidget *ch_grid;
    GtkWidget *ch_pills[4];
    GtkWidget *ch_names[4];
    GtkWidget *ch_vus[4];
    GtkWidget *ch_btn_m[4];
    GtkWidget *ch_btn_s[4];
    GtkWidget *scope_area;
    GtkWidget *fft_area;

    GtkWidget *dsp_row1;
    GtkWidget *dsp_row1_sub;
    GtkWidget *dsp_row2;
    GtkWidget *dsp_row2_cells[2];
    GtkWidget *grp_filter;
    GtkWidget *grp_led;
    GtkWidget *grp_sid;
    GtkWidget *grp_tempo;
    GtkWidget *scale_sep;
    GtkWidget *lbl_sep_readout;
    GtkWidget *lbl_tempo_readout;
    GtkWidget *scale_tempo;

    GtkWidget     *bdg_col_mode;
    GtkWidget     *box_narrow_tabs;
    GtkWidget     *btn_tab_samples;
    GtkWidget     *btn_tab_stil;
    GtkWidget     *col_samples;
    GtkWidget     *col_stil;
    GtkWidget     *lbl_sample_hdr_left;
    GtkWidget     *lbl_sample_hdr_right;
    GtkWidget     *lbl_stil_hdr_right;
    GtkWidget     *box_sample_rows;
    GtkTextBuffer *stil_buffer;
    gboolean       is_narrow_column;
    gboolean       narrow_show_stil;

    /* PLAYLIST View Widgets */
    GtkWidget *lbl_pl_title;
    GtkWidget *pl_col_sub_hdr;
    GtkWidget *pl_listbox;
    GtkWidget *entry_filter;
    gboolean   pl_show_sub;

    /* LIBRARY View State */
    KajoModLibraryView *lib_view;

    /* 4. Slim Status Bar (24px) */
    GtkWidget *lbl_status_engine;
    GtkWidget *bdg_mode;
    GtkWidget *lbl_status_hint;
};

/* Shared inline helper */
static inline void
mod_label_set_text_if_changed(GtkWidget *label, const char *text)
{
    if (!GTK_IS_LABEL(label)) return;
    const char *next = text ? text : "";
    const char *cur  = gtk_label_get_text(GTK_LABEL(label));
    if (cur && strcmp(cur, next) == 0) return;
    gtk_label_set_text(GTK_LABEL(label), next);
}

/* Helpers implemented in mod_window.c */
GWeakRef  *mod_window_weak_ref_new(gpointer obj);
void       mod_window_weak_ref_free(gpointer data);
void       mod_window_append_row_label(GtkWidget *row, const char *text, const char *css,
                                       int width, float xalign, gboolean hexpand);
GtkWidget *mod_window_create_nav_button(const char *label, GCallback cb, gpointer user_data);
GtkWidget *mod_window_create_badge_label(const char *text, const char *extra_css);
void       mod_window_reset_ui_to_idle(KajoModWindow *self);
void       mod_window_activate_playlist_index(KajoModWindow *self, int idx);
void       mod_window_cancel_pending_scans(KajoModWindow *self);
void       mod_window_cancel_pending_activation(KajoModWindow *self);
void       mod_window_remember_browse_dir(KajoModWindow *self, const char *path);
void       mod_window_set_view_mode(KajoModWindow *self, KajoModViewMode mode);
void       mod_window_set_status(KajoModWindow *self, const char *text);
void       mod_window_update_tab_counts(KajoModWindow *self);
void       mod_window_show_shortcuts_dialog(KajoModWindow *self);
void       mod_window_request_add_files(KajoModWindow *self);
void       mod_window_request_add_dir(KajoModWindow *self);
void       mod_window_remove_playlist_index(KajoModWindow *self, int idx);
void       mod_window_clear_playlist(KajoModWindow *self);
void       mod_window_shuffle_playlist(KajoModWindow *self);
void       mod_window_open_library_file(KajoModWindow     *self,
                                        const gchar       *file_path,
                                        KajoModEngineKind  kind,
                                        KajoModOpenMode    mode);
void       mod_window_open_archive_member(KajoModWindow     *self,
                                          const gchar       *archive_path,
                                          const gchar       *archive_member,
                                          KajoModEngineKind  kind,
                                          KajoModNfo        *nfo,
                                          KajoModOpenMode    mode);

/* Inspector (mod_inspector.c) */
GtkWidget *mod_inspector_build_card(KajoModWindow *self);
void       mod_inspector_populate_rows(KajoModWindow *self, const KajoModSampleRow *rows, int n_rows);
void       mod_inspector_update_live_rows(KajoModWindow *self, const KajoModTelemetry *tel);
void       mod_inspector_apply_deck_reflow(KajoModWindow *self, int width);

/* Playlist pane (mod_playlist_view.c) */
GtkWidget *mod_playlist_view_build(KajoModWindow *self);
void       mod_playlist_view_rebuild(KajoModWindow *self);
void       mod_playlist_view_append_from(KajoModWindow *self, guint start_index);
void       mod_playlist_view_sync_playing_row(KajoModWindow *self);
void       mod_playlist_view_set_show_sub(KajoModWindow *self, gboolean show_sub);

/* Library pane (mod_library_view.c) */
GtkWidget *mod_library_view_build(KajoModWindow *self);
void       mod_library_view_refresh_roots(KajoModWindow *self);
void       mod_library_view_apply_width(KajoModWindow *self, int eff_w);
void       mod_library_view_apply_tier(KajoModWindow *self, KajoColTier tier, int eff_w);
void       mod_library_view_toggle_tree(KajoModWindow *self);
void       mod_library_view_focus_search(KajoModWindow *self);
void       mod_library_view_focus_all_roots_search(KajoModWindow *self);
gboolean   mod_library_view_handle_escape(KajoModWindow *self);
gboolean   mod_library_view_go_back(KajoModWindow *self);
gboolean   mod_library_view_go_forward(KajoModWindow *self);
gboolean   mod_library_view_go_up(KajoModWindow *self);
void       mod_library_view_reload_current(KajoModWindow *self);
void       mod_library_view_dispose(KajoModWindow *self);

G_END_DECLS

#endif /* KAJO_MOD_WINDOW_PRIVATE_H */
