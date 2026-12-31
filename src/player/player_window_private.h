#ifndef KAJO_PLAYER_WINDOW_PRIVATE_H
#define KAJO_PLAYER_WINDOW_PRIVATE_H

/* Internal to src/player/: KajoPlayerWindow instance struct and helpers
 * shared between player_window.c and player_popovers.c. Not a public API. */

#include "player_window.h"
#include "player_mpv.h"
#include "player_queue.h"
#include "player_mpris.h"
#include "../common/kajo_chrome.h"
#include "../compositor/compositor.h"
#include <math.h>
#include <string.h>

G_BEGIN_DECLS

typedef struct _KajoPlayerCast KajoPlayerCast;

struct _KajoPlayerWindow {
    GtkApplicationWindow parent_instance;

    /* Blueprint Template Children */
    GtkOverlay *root_overlay;
    GtkWidget *body_hbox;
    GtkWidget *header_handle;
    GtkWidget *header_bar;
    GtkWidget *title_label;
    GtkWidget *stream_badge;
    GtkWidget *btn_stats;
    GtkWidget *btn_stats_lbl;
    GtkWidget *btn_open;
    GtkWidget *btn_open_lbl;
    GtkWidget *btn_queue;
    GtkWidget *btn_queue_lbl;
    GtkWidget *btn_overflow;
    GtkWidget *overflow_menu_box;
    GtkWidget *btn_float;
    GtkWidget *btn_close;

    GtkOverlay *video_overlay;
    GtkGLArea *video_gl_area;
    GtkWidget *empty_state_box;
    GtkWidget *btn_empty_open;
    GtkWidget *audio_state_box;
    GtkWidget *audio_title_label;
    GtkWidget *audio_meta_label;

    GtkWidget *stats_osd_box;
    GtkWidget *stats_osd_label;

    GtkWidget *queue_vbox;
    GtkWidget *chapters_card;
    GtkWidget *chapters_count_badge;
    GtkListBox *chapters_listbox;
    GtkWidget *queue_count_badge;
    GtkWidget *queue_search_entry;
    GtkListBox *queue_listbox;

    GtkWidget *transport_deck;
    GtkWidget *time_elapsed_lbl;
    GtkWidget *seek_scale;
    GtkWidget *time_total_lbl;

    GtkWidget *transport_controls_box;
    GtkWidget *transport_primary_row;
    GtkWidget *transport_secondary_row;

    GtkWidget *btn_prev;
    GtkWidget *btn_seek_back;
    GtkWidget *btn_play_pause;
    GtkWidget *btn_play_pause_icon;
    GtkWidget *btn_play_pause_lbl;
    GtkWidget *btn_seek_fwd;
    GtkWidget *btn_next;
    GtkWidget *btn_loop;
    GtkWidget *btn_loop_lbl;
    GtkWidget *transport_status_lbl;

    /* Speed & Frame Step Popover */
    GtkWidget *btn_speed;
    GtkPopover *speed_popover;
    GtkWidget *speed_badge_lbl;
    GtkWidget *btn_spd_05;
    GtkWidget *btn_spd_075;
    GtkWidget *btn_spd_10;
    GtkWidget *btn_spd_125;
    GtkWidget *btn_spd_15;
    GtkWidget *btn_spd_20;
    GtkWidget *btn_frame_prev;
    GtkWidget *btn_frame_next;
    GtkWidget *btn_ab_loop;

    /* Subtitle Track, External .SRT/.ASS & Sync Popover */
    GtkWidget *btn_subs;
    GtkWidget *btn_subs_lbl;
    GtkPopover *subs_popover;
    GtkWidget *subs_badge_lbl;
    GtkListBox *subs_listbox;
    GtkWidget *btn_load_sub;
    GtkWidget *btn_sub_delay_dec;
    GtkWidget *sub_delay_lbl;
    GtkWidget *btn_sub_delay_inc;
    GtkWidget *btn_sub_delay_reset;
    GtkWidget *btn_sub_scale_dec;
    GtkWidget *sub_scale_lbl;
    GtkWidget *btn_sub_scale_inc;

    /* Audio Streams Popover */
    GtkWidget *btn_audio;
    GtkWidget *btn_audio_lbl;
    GtkPopover *audio_popover;
    GtkWidget *audio_badge_lbl;
    GtkListBox *audio_listbox;
    GtkWidget *btn_audio_delay_dec;
    GtkWidget *audio_delay_lbl;
    GtkWidget *btn_audio_delay_inc;
    GtkWidget *btn_audio_delay_reset;

    GtkWidget *btn_screenshot;
    GtkWidget *btn_mute;
    GtkWidget *btn_mute_icon;
    GtkWidget *volume_scale;
    GtkWidget *volume_pct_lbl;
    GtkWidget *btn_fullscreen;
    GtkWidget *btn_fullscreen_icon;
    GtkWidget *btn_fullscreen_lbl;

    /* Playback Engine & Controllers */
    KajoPlayerMpv *mpv;
    KajoPlayerQueue *queue;
    KajoPlayerMpris *mpris;
    KajoPlayerCast *cast;

    double volume;
    gboolean muted;
    gboolean loop_enabled;
    gboolean queue_visible;
    gboolean queue_auto_collapsed;
    gboolean template_disposed;
    gboolean stats_visible;
    gboolean is_fullscreen;
    gboolean syncing_fullscreen;
    KajoResponsiveController *resp;
    KajoColTier col_tier;
    gboolean last_eof_reached;
    gint64 last_mpris_duration_usec;

    guint last_tracks_hash;
    guint last_chapters_count;
    int last_chapter_idx;
    gint64 last_elapsed_sec;

    gboolean controls_ui_initialized;
    int last_sub_delay_ms;
    int last_sub_scale_pct;
    int last_audio_delay_ms;
    double last_speed;

    char *toast_message;
    guint toast_timer_id;

    gboolean suppress_seek_signal;
    gboolean suppress_vol_signal;
    gboolean in_seek_handler;
    gboolean in_vol_handler;
    double last_seek_range_sec;
    guint cast_seek_timer_id;
    gint64 pending_cast_seek_usec;
    gboolean suppress_track_select;
    gboolean suppress_chapter_select;

    guint hud_hide_timer_id;
    double last_motion_x;
    double last_motion_y;

    GCancellable *file_dialog_cancellable;
};

/* Shared helpers defined in player_window.c */
void          player_window_show_status_toast(KajoPlayerWindow *self, const char *msg);
void          player_window_refresh_playback_ui(KajoPlayerWindow *self);
void          player_window_refresh_position_ui(KajoPlayerWindow *self);
GCancellable *player_window_reset_file_dialog_cancellable(KajoPlayerWindow *self);

/* Popovers, chapters & stats HUD (defined in player_popovers.c) */
gboolean player_popovers_any_open(KajoPlayerWindow *self);
void     player_popovers_rebuild_tracks_ui(KajoPlayerWindow *self);
void     player_popovers_rebuild_chapters_ui(KajoPlayerWindow *self);
void     player_popovers_update_stats_osd(KajoPlayerWindow *self);
void     player_popovers_toggle_stats_osd(KajoPlayerWindow *self);
void     player_popovers_open_subtitle_chooser(KajoPlayerWindow *self);
void     player_popovers_connect_signals(KajoPlayerWindow *self);

G_END_DECLS

#endif /* KAJO_PLAYER_WINDOW_PRIVATE_H */
