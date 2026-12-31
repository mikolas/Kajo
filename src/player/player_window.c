#include "player_window_private.h"
#include "player_cast.h"

G_DEFINE_FINAL_TYPE(KajoPlayerWindow, kajo_player_window, GTK_TYPE_APPLICATION_WINDOW)

static void update_stream_badge(KajoPlayerWindow *self);
static void update_transport_position_ui(KajoPlayerWindow *self);
static void update_transport_ui(KajoPlayerWindow *self);
static void sync_mpris_state(KajoPlayerWindow *self);
static void sync_header_title(KajoPlayerWindow *self);
static void sync_play_pause_label(KajoPlayerWindow *self, gboolean playing);
static void sync_fullscreen_label(KajoPlayerWindow *self);
static void sync_transport_status_visibility(KajoPlayerWindow *self);
static void sync_queue_drawer_mode(KajoPlayerWindow *self);

/* --- Toast Status Banner Helper --- */

static gboolean
on_toast_timeout(gpointer user_data)
{
    KajoPlayerWindow *self = user_data;
    self->toast_timer_id = 0;
    g_clear_pointer(&self->toast_message, g_free);
    update_transport_ui(self);
    return G_SOURCE_REMOVE;
}

void
player_window_show_status_toast(KajoPlayerWindow *self, const char *msg)
{
    g_return_if_fail(KAJO_IS_PLAYER_WINDOW(self));
    if (self->template_disposed)
        return;

    if (self->toast_timer_id > 0) {
        g_source_remove(self->toast_timer_id);
        self->toast_timer_id = 0;
    }
    char *copy = g_strdup(msg);
    g_free(self->toast_message);
    self->toast_message = copy;
    gtk_label_set_text(GTK_LABEL(self->transport_status_lbl), self->toast_message);
    sync_transport_status_visibility(self);
    self->toast_timer_id = g_timeout_add(2500, on_toast_timeout, self);
}

GCancellable *
player_window_reset_file_dialog_cancellable(KajoPlayerWindow *self)
{
    g_return_val_if_fail(KAJO_IS_PLAYER_WINDOW(self), NULL);

    if (self->file_dialog_cancellable) {
        g_cancellable_cancel(self->file_dialog_cancellable);
        g_clear_object(&self->file_dialog_cancellable);
    }
    self->file_dialog_cancellable = g_cancellable_new();
    return self->file_dialog_cancellable;
}

/* --- Fullscreen & Bottom-Edge Auto-Hide Chrome --- */

static void
update_windowed_margins(KajoPlayerWindow *self)
{
    if (self->is_fullscreen) {
        gtk_widget_set_margin_top(self->body_hbox, 0);
        gtk_widget_set_margin_bottom(self->body_hbox, 0);
        return;
    }

    int hdr_h = 0, deck_h = 0;
    gtk_widget_measure(self->header_handle, GTK_ORIENTATION_VERTICAL, -1, NULL, &hdr_h, NULL, NULL);
    gtk_widget_measure(self->transport_deck, GTK_ORIENTATION_VERTICAL, -1, NULL, &deck_h, NULL, NULL);

    gtk_widget_set_margin_top(self->body_hbox, hdr_h > 0 ? hdr_h : 41);
    gtk_widget_set_margin_bottom(self->body_hbox, deck_h > 0 ? deck_h : 78);
}

static void
set_transport_deck_visible(KajoPlayerWindow *self, gboolean visible)
{
    gboolean was_visible = gtk_widget_get_visible(self->transport_deck);
    if (was_visible == visible)
        return;

    gtk_widget_set_visible(self->transport_deck, visible);
    if (visible)
        update_transport_ui(self);
}

static void
hide_fullscreen_chrome(KajoPlayerWindow *self)
{
    if (!self->is_fullscreen || player_popovers_any_open(self))
        return;

    gtk_widget_set_visible(self->header_handle, FALSE);
    set_transport_deck_visible(self, FALSE);
    gtk_widget_set_cursor_from_name(GTK_WIDGET(self->video_overlay), "none");
}

static gboolean
on_hud_hide_timeout(gpointer user_data)
{
    KajoPlayerWindow *self = user_data;
    self->hud_hide_timer_id = 0;

    if (self->is_fullscreen) {
        hide_fullscreen_chrome(self);
    }
    return G_SOURCE_REMOVE;
}

static void
schedule_hud_hide(KajoPlayerWindow *self, guint delay_ms)
{
    if (self->hud_hide_timer_id > 0) {
        g_source_remove(self->hud_hide_timer_id);
        self->hud_hide_timer_id = 0;
    }
    if (self->is_fullscreen) {
        self->hud_hide_timer_id = g_timeout_add(delay_ms, on_hud_hide_timeout, self);
    }
}

static void
on_pointer_motion(GtkEventControllerMotion *ctrl G_GNUC_UNUSED,
                  double x,
                  double y,
                  gpointer user_data)
{
    KajoPlayerWindow *self = user_data;
    if (!self->is_fullscreen)
        return;

    if (fabs(x - self->last_motion_x) < 1.5 && fabs(y - self->last_motion_y) < 1.5)
        return;

    self->last_motion_x = x;
    self->last_motion_y = y;

    gtk_widget_set_cursor(GTK_WIDGET(self->video_overlay), NULL);

    if (player_popovers_any_open(self)) {
        set_transport_deck_visible(self, TRUE);
        return;
    }

    int win_h = gtk_widget_get_height(GTK_WIDGET(self));
    gboolean in_bottom_zone = (win_h > 0 && y >= (double)(win_h - 115));
    gboolean in_top_zone = (y <= 52.0);

    if (in_bottom_zone) {
        set_transport_deck_visible(self, TRUE);
        gtk_widget_set_visible(self->header_handle, FALSE);
        schedule_hud_hide(self, 2500);
    } else if (in_top_zone) {
        gtk_widget_set_visible(self->header_handle, TRUE);
        set_transport_deck_visible(self, FALSE);
        schedule_hud_hide(self, 2500);
    } else {
        gtk_widget_set_visible(self->header_handle, FALSE);
        set_transport_deck_visible(self, FALSE);
        schedule_hud_hide(self, 1800);
    }
}

static void
set_fullscreen_mode(KajoPlayerWindow *self, gboolean fullscreen)
{
    if (!self || self->template_disposed || self->is_fullscreen == fullscreen)
        return;

    self->is_fullscreen = fullscreen;

    if (self->hud_hide_timer_id > 0) {
        g_source_remove(self->hud_hide_timer_id);
        self->hud_hide_timer_id = 0;
    }

    self->syncing_fullscreen = TRUE;
    if (fullscreen) {
        if (!gtk_window_is_fullscreen(GTK_WINDOW(self)))
            gtk_window_fullscreen(GTK_WINDOW(self));
    } else {
        if (gtk_window_is_fullscreen(GTK_WINDOW(self)))
            gtk_window_unfullscreen(GTK_WINDOW(self));
    }
    self->syncing_fullscreen = FALSE;

    if (self->is_fullscreen) {
        gtk_widget_add_css_class(GTK_WIDGET(self), "player-fullscreen");
        sync_fullscreen_label(self);
        gtk_widget_add_css_class(self->btn_fullscreen, "active");

        update_windowed_margins(self);
        sync_queue_drawer_mode(self);
        hide_fullscreen_chrome(self);
    } else {
        gtk_widget_remove_css_class(GTK_WIDGET(self), "player-fullscreen");
        sync_fullscreen_label(self);
        gtk_widget_remove_css_class(self->btn_fullscreen, "active");

        gtk_widget_set_cursor(GTK_WIDGET(self->video_overlay), NULL);
        gtk_widget_set_visible(self->header_handle, TRUE);
        set_transport_deck_visible(self, TRUE);
        sync_queue_drawer_mode(self);
        update_windowed_margins(self);
    }
}

static void
toggle_fullscreen(KajoPlayerWindow *self)
{
    set_fullscreen_mode(self, !self->is_fullscreen);
}

static void
on_window_fullscreened_notify(GObject *obj, GParamSpec *pspec G_GNUC_UNUSED, gpointer user_data)
{
    KajoPlayerWindow *self = user_data;
    if (self->template_disposed || self->syncing_fullscreen)
        return;

    gboolean compositor_fs = gtk_window_is_fullscreen(GTK_WINDOW(obj));
    set_fullscreen_mode(self, compositor_fs);
}

/* --- libmpv State Updates & Stream Badge --- */

void
player_window_refresh_playback_ui(KajoPlayerWindow *self)
{
    if (!self || self->template_disposed)
        return;
    update_stream_badge(self);
    update_transport_ui(self);
    player_popovers_rebuild_tracks_ui(self);
    player_popovers_update_stats_osd(self);
    sync_mpris_state(self);
}

void
player_window_refresh_position_ui(KajoPlayerWindow *self)
{
    if (!self || self->template_disposed)
        return;
    update_transport_position_ui(self);
    sync_mpris_state(self);
}

static void
cancel_pending_cast_seek(KajoPlayerWindow *self)
{
    if (self->cast_seek_timer_id > 0) {
        g_source_remove(self->cast_seek_timer_id);
        self->cast_seek_timer_id = 0;
    }
}

static void
set_seek_scale_range_if_changed(KajoPlayerWindow *self, double dur_sec)
{
    if (fabs(dur_sec - self->last_seek_range_sec) > 0.01) {
        self->last_seek_range_sec = dur_sec;
        gtk_range_set_range(GTK_RANGE(self->seek_scale), 0.0, dur_sec);
    }
}

static gboolean
on_cast_seek_debounce(gpointer user_data)
{
    KajoPlayerWindow *self = user_data;
    self->cast_seek_timer_id = 0;
    if (!self->template_disposed && player_cast_is_active(self->cast))
        player_cast_seek_absolute_usec(self->cast, self->pending_cast_seek_usec);
    return G_SOURCE_REMOVE;
}

static void
update_stream_badge(KajoPlayerWindow *self)
{
    const KajoMediaTrack *track = kajo_player_queue_get_current(self->queue);
    if (!track) {
        gtk_label_set_text(GTK_LABEL(self->stream_badge), "[ IDLE ]");
        return;
    }

    if (player_cast_is_active(self->cast)) {
        const KajoCastState *cst = player_cast_get_state(self->cast);
        const char *mode_lbl = cst ? kajo_cast_delivery_mode_label(cst->delivery_mode) : "CAST";
        g_autofree char *badge = g_strdup_printf("[ CAST • %s ]", mode_lbl);
        gtk_label_set_text(GTK_LABEL(self->stream_badge), badge);
        return;
    }

    g_autofree char *size_str = kajo_player_format_size(track->size);
    const KajoMpvState *st = kajo_player_mpv_get_state(self->mpv);

    int w = st ? st->video_width : 0;
    int h = st ? st->video_height : 0;
    const char *vcodec = (st && st->video_codec && st->video_codec[0]) ? st->video_codec : NULL;
    const char *hwdec = (st && st->hwdec_current && st->hwdec_current[0]) ? st->hwdec_current : NULL;
    const char *acodec = (st && st->audio_codec && st->audio_codec[0]) ? st->audio_codec : NULL;
    const char *mime = track->content_type ? track->content_type : "media/stream";

    if (w > 0 && h > 0) {
        g_autofree char *codec_tag = NULL;
        if (vcodec && hwdec) {
            g_autofree char *v_up = g_ascii_strup(vcodec, -1);
            codec_tag = g_strdup_printf("%s•%s", v_up, hwdec);
        } else if (vcodec) {
            codec_tag = g_ascii_strup(vcodec, -1);
        } else {
            codec_tag = g_strdup(mime);
        }
        g_autofree char *badge = g_strdup_printf("[ %s | %d×%d | %s ]", codec_tag, w, h, size_str);
        gtk_label_set_text(GTK_LABEL(self->stream_badge), badge);
    } else if (acodec) {
        g_autofree char *a_up = g_ascii_strup(acodec, -1);
        g_autofree char *badge = g_strdup_printf("[ %s | %s ]", a_up, size_str);
        gtk_label_set_text(GTK_LABEL(self->stream_badge), badge);
    } else {
        g_autofree char *badge = g_strdup_printf("[ %s | %s ]", mime, size_str);
        gtk_label_set_text(GTK_LABEL(self->stream_badge), badge);
    }
}

static void
update_transport_position_ui(KajoPlayerWindow *self)
{
    if (!gtk_widget_get_visible(self->transport_deck))
        return;

    gint64 pos_us = 0;
    gint64 dur_us = 0;
    if (player_cast_is_active(self->cast)) {
        const KajoCastState *cst = player_cast_get_state(self->cast);
        if (!cst)
            return;
        pos_us = cst->position_usec;
        dur_us = cst->duration_usec;
    } else {
        const KajoMpvState *st = kajo_player_mpv_get_state(self->mpv);
        if (!st || !st->has_media)
            return;
        pos_us = st->position_usec;
        dur_us = st->duration_usec;
    }

    gint64 pos_sec_i = MAX(0, pos_us) / G_USEC_PER_SEC;
    if (pos_sec_i != self->last_elapsed_sec) {
        self->last_elapsed_sec = pos_sec_i;
        g_autofree char *pos_str = kajo_player_format_time(pos_us);
        gtk_label_set_text(GTK_LABEL(self->time_elapsed_lbl), pos_str);
    }

    if (dur_us > 0 && !self->in_seek_handler && self->cast_seek_timer_id == 0) {
        double dur_sec = (double)dur_us / 1000000.0;
        double pos_sec = (double)pos_us / 1000000.0;
        self->suppress_seek_signal = TRUE;
        set_seek_scale_range_if_changed(self, dur_sec);
        gtk_range_set_value(GTK_RANGE(self->seek_scale), CLAMP(pos_sec, 0.0, dur_sec));
        self->suppress_seek_signal = FALSE;
    }
}

static void
update_transport_ui(KajoPlayerWindow *self)
{
    if (!gtk_widget_get_visible(self->transport_deck))
        return;

    if (player_cast_is_active(self->cast)) {
        const KajoCastState *cst = player_cast_get_state(self->cast);
        gboolean playing = cst && cst->player_state == KAJO_CAST_PLAYER_PLAYING;
        gint64 pos_us = cst ? cst->position_usec : 0;
        gint64 dur_us = cst ? cst->duration_usec : 0;

        sync_play_pause_label(self, playing);
        self->last_elapsed_sec = MAX(0, pos_us) / G_USEC_PER_SEC;
        g_autofree char *pos_str = kajo_player_format_time(pos_us);
        g_autofree char *dur_str = kajo_player_format_time(dur_us);
        gtk_label_set_text(GTK_LABEL(self->time_elapsed_lbl), pos_str);
        gtk_label_set_text(GTK_LABEL(self->time_total_lbl), dur_str);

        if (!self->in_seek_handler && self->cast_seek_timer_id == 0) {
            self->suppress_seek_signal = TRUE;
            if (dur_us > 0) {
                double dur_sec = (double)dur_us / 1000000.0;
                double pos_sec = (double)pos_us / 1000000.0;
                set_seek_scale_range_if_changed(self, dur_sec);
                gtk_range_set_value(GTK_RANGE(self->seek_scale), CLAMP(pos_sec, 0.0, dur_sec));
            } else {
                set_seek_scale_range_if_changed(self, 100.0);
                gtk_range_set_value(GTK_RANGE(self->seek_scale), 0.0);
            }
            self->suppress_seek_signal = FALSE;
        }

        if (!self->in_vol_handler) {
            self->suppress_vol_signal = TRUE;
            gtk_range_set_value(GTK_RANGE(self->volume_scale), self->volume * 100.0);
            g_autofree char *pct = g_strdup_printf("%d%%", (int)round(self->volume * 100.0));
            gtk_label_set_text(GTK_LABEL(self->volume_pct_lbl), pct);
            self->suppress_vol_signal = FALSE;
        }

        if (self->toast_message) {
            gtk_label_set_text(GTK_LABEL(self->transport_status_lbl), self->toast_message);
        } else {
            const char *dev = (cst && cst->device_name) ? cst->device_name : "TV";
            const char *ps = playing ? "PLAYING"
                : (cst && cst->player_state == KAJO_CAST_PLAYER_BUFFERING ? "BUFFERING"
                   : (cst && cst->player_state == KAJO_CAST_PLAYER_LOADING ? "LOADING" : "PAUSED"));
            g_autofree char *status = g_strdup_printf("CAST %s  •  %s", ps, dev);
            gtk_label_set_text(GTK_LABEL(self->transport_status_lbl), status);
        }
        sync_transport_status_visibility(self);
        return;
    }

    const KajoMpvState *st = kajo_player_mpv_get_state(self->mpv);
    if (!st || !st->has_media) {
        self->last_elapsed_sec = -1;
        sync_play_pause_label(self, FALSE);
        gtk_label_set_text(GTK_LABEL(self->time_elapsed_lbl), "00:00");
        gtk_label_set_text(GTK_LABEL(self->time_total_lbl), "00:00");
        gtk_label_set_text(GTK_LABEL(self->transport_status_lbl),
                           self->toast_message ? self->toast_message : "READY");
        sync_transport_status_visibility(self);
        self->suppress_seek_signal = TRUE;
        gtk_range_set_range(GTK_RANGE(self->seek_scale), 0.0, 100.0);
        gtk_range_set_value(GTK_RANGE(self->seek_scale), 0.0);
        self->suppress_seek_signal = FALSE;
        return;
    }

    sync_play_pause_label(self, st->playing);

    self->last_elapsed_sec = MAX(0, st->position_usec) / G_USEC_PER_SEC;
    g_autofree char *pos_str = kajo_player_format_time(st->position_usec);
    g_autofree char *dur_str = kajo_player_format_time(st->duration_usec);

    gtk_label_set_text(GTK_LABEL(self->time_elapsed_lbl), pos_str);
    gtk_label_set_text(GTK_LABEL(self->time_total_lbl), dur_str);

    if (!self->in_seek_handler && self->cast_seek_timer_id == 0) {
        self->suppress_seek_signal = TRUE;
        if (st->duration_usec > 0) {
            double dur_sec = (double)st->duration_usec / 1000000.0;
            double pos_sec = (double)st->position_usec / 1000000.0;
            set_seek_scale_range_if_changed(self, dur_sec);
            gtk_range_set_value(GTK_RANGE(self->seek_scale), CLAMP(pos_sec, 0.0, dur_sec));
        } else {
            set_seek_scale_range_if_changed(self, 100.0);
            gtk_range_set_value(GTK_RANGE(self->seek_scale), 0.0);
        }
        self->suppress_seek_signal = FALSE;
    }

    if (self->toast_message) {
        gtk_label_set_text(GTK_LABEL(self->transport_status_lbl), self->toast_message);
    } else if (st->error_message) {
        g_autofree char *msg = g_strdup_printf("⚠ %s", st->error_message);
        gtk_label_set_text(GTK_LABEL(self->transport_status_lbl), msg);
    } else {
        const char *state_str = st->playing ? "PLAYING" : "PAUSED";
        if (st->chapters && st->chapters->len > 0 &&
            st->current_chapter >= 0 && (guint)st->current_chapter < st->chapters->len) {
            const KajoMpvChapter *ch = g_ptr_array_index(st->chapters, st->current_chapter);
            g_autofree char *status = g_strdup_printf("%s  •  CH %d/%u: %s",
                state_str, st->current_chapter + 1, st->chapters->len, ch->title);
            gtk_label_set_text(GTK_LABEL(self->transport_status_lbl), status);
        } else {
            int idx = kajo_player_queue_get_current_index(self->queue);
            guint total = kajo_player_queue_get_length(self->queue);
            if (total > 1 && idx >= 0) {
                g_autofree char *status = g_strdup_printf("%s  •  TRACK %d / %u", state_str, idx + 1, total);
                gtk_label_set_text(GTK_LABEL(self->transport_status_lbl), status);
            } else {
                gtk_label_set_text(GTK_LABEL(self->transport_status_lbl), state_str);
            }
        }
    }
    sync_transport_status_visibility(self);
}

static void
sync_mpris_state(KajoPlayerWindow *self)
{
    if (!self->mpris)
        return;

    gboolean has_media = FALSE;
    gboolean playing = FALSE;
    gint64 pos_us = 0;
    gint64 dur_us = 0;

    if (player_cast_is_active(self->cast)) {
        const KajoCastState *cst = player_cast_get_state(self->cast);
        const KajoMediaTrack *track = kajo_player_queue_get_current(self->queue);
        has_media = (track != NULL && cst != NULL);
        playing = has_media && (cst->player_state == KAJO_CAST_PLAYER_PLAYING);
        pos_us = has_media ? cst->position_usec : 0;
        dur_us = has_media ? cst->duration_usec : 0;
    } else {
        const KajoMpvState *st = kajo_player_mpv_get_state(self->mpv);
        has_media = st && st->has_media;
        playing = has_media && st->playing;
        pos_us = has_media ? st->position_usec : 0;
        dur_us = has_media ? st->duration_usec : 0;
    }

    if (has_media && dur_us != self->last_mpris_duration_usec) {
        self->last_mpris_duration_usec = dur_us;
        const KajoMediaTrack *track = kajo_player_queue_get_current(self->queue);
        kajo_player_mpris_update_track(self->mpris, track, dur_us);
    }

    kajo_player_mpris_update_state(self->mpris, has_media, playing, pos_us, dur_us, self->volume);
}

static void
on_mpv_state_changed(const KajoMpvState *state, KajoMpvDirtyFlags dirty, gpointer user_data)
{
    KajoPlayerWindow *self = user_data;
    if (self->template_disposed || player_cast_is_active(self->cast))
        return;

    if (dirty & KAJO_MPV_DIRTY_PLAYBACK) {
        if (state && state->eof_reached && !self->last_eof_reached && !self->loop_enabled) {
            self->last_eof_reached = TRUE;
            guint total = kajo_player_queue_get_length(self->queue);
            int idx = kajo_player_queue_get_current_index(self->queue);
            if (total > 1 && idx + 1 < (int)total) {
                kajo_player_queue_next(self->queue);
                return;
            }
        } else if (state && !state->eof_reached) {
            self->last_eof_reached = FALSE;
        }
    }

    if (dirty & KAJO_MPV_DIRTY_STREAM_META)
        update_stream_badge(self);

    if (dirty & (KAJO_MPV_DIRTY_PLAYBACK | KAJO_MPV_DIRTY_CHAPTERS))
        update_transport_ui(self);
    else if (dirty & KAJO_MPV_DIRTY_POSITION)
        update_transport_position_ui(self);

    if (dirty & KAJO_MPV_DIRTY_TELEMETRY)
        player_popovers_update_stats_osd(self);

    if (dirty & (KAJO_MPV_DIRTY_TRACKS | KAJO_MPV_DIRTY_CONTROLS))
        player_popovers_rebuild_tracks_ui(self);

    if (dirty & KAJO_MPV_DIRTY_CHAPTERS)
        player_popovers_rebuild_chapters_ui(self);

    if (dirty & (KAJO_MPV_DIRTY_PLAYBACK | KAJO_MPV_DIRTY_POSITION))
        sync_mpris_state(self);
}

/* --- Track Selection Callback from KajoPlayerQueue --- */

static void
on_queue_track_selected(const KajoMediaTrack *track,
                        int index G_GNUC_UNUSED,
                        int total,
                        gpointer user_data)
{
    KajoPlayerWindow *self = user_data;

    cancel_pending_cast_seek(self);
    self->last_eof_reached = FALSE;
    self->last_mpris_duration_usec = -1;
    self->last_tracks_hash = 0;
    self->last_chapters_count = 0;
    self->last_chapter_idx = -1;
    self->last_elapsed_sec = -1;

    if (!track || !track->file) {
        kajo_player_mpv_stop(self->mpv);
        player_cast_on_track_selected(self->cast, NULL);
        sync_header_title(self);
        gtk_window_set_title(GTK_WINDOW(self), "KAJO PLAYER");
        gtk_widget_set_visible(self->empty_state_box, !player_cast_is_active(self->cast));
        gtk_widget_set_visible(self->audio_state_box, FALSE);
        update_stream_badge(self);
        update_transport_ui(self);
        player_popovers_update_stats_osd(self);
        kajo_player_mpris_update_track(self->mpris, NULL, 0);
        sync_mpris_state(self);
        return;
    }

    g_autofree char *hdr_title = g_strdup_printf("KAJO PLAYER // %s", track->display_name);
    sync_header_title(self);
    gtk_window_set_title(GTK_WINDOW(self), hdr_title);

    gtk_widget_set_sensitive(self->btn_prev, total > 1);
    gtk_widget_set_sensitive(self->btn_next, total > 1);

    gtk_widget_set_visible(self->empty_state_box, FALSE);

    if (track->is_audio_only) {
        gtk_label_set_text(GTK_LABEL(self->audio_title_label), track->display_name);
        g_autofree char *size_str = kajo_player_format_size(track->size);
        g_autofree char *meta = g_strdup_printf("[ %s  •  %s ]",
            track->content_type ? track->content_type : "audio/stream", size_str);
        gtk_label_set_text(GTK_LABEL(self->audio_meta_label), meta);
        gtk_widget_set_visible(self->audio_state_box, TRUE);
    } else {
        gtk_widget_set_visible(self->audio_state_box, FALSE);
    }

    if (player_cast_is_active(self->cast)) {
        kajo_player_mpv_load_file(self->mpv, track->file);
        kajo_player_mpv_set_playing(self->mpv, FALSE);
        player_cast_on_track_selected(self->cast, track);
    } else {
        kajo_player_mpv_set_loop(self->mpv, self->loop_enabled);
        kajo_player_mpv_set_volume(self->mpv, self->volume);
        kajo_player_mpv_set_muted(self->mpv, self->muted);
        kajo_player_mpv_load_file(self->mpv, track->file);
        player_cast_on_track_selected(self->cast, track);
    }

    update_stream_badge(self);
    update_transport_ui(self);
    player_popovers_update_stats_osd(self);
    kajo_player_mpris_update_track(self->mpris, track, 0);
    sync_mpris_state(self);
}

/* --- Transport Controls & Actions --- */

static void
toggle_play_pause(KajoPlayerWindow *self)
{
    if (player_cast_is_active(self->cast)) {
        player_cast_toggle_play_pause(self->cast);
        return;
    }
    gboolean playing = kajo_player_mpv_get_playing(self->mpv);
    kajo_player_mpv_set_playing(self->mpv, !playing);
}

static void
seek_relative_seconds(KajoPlayerWindow *self, double delta_sec)
{
    if (player_cast_is_active(self->cast))
        player_cast_seek_relative_sec(self->cast, delta_sec);
    else
        kajo_player_mpv_seek_relative_sec(self->mpv, delta_sec);

    if (self->is_fullscreen) {
        set_transport_deck_visible(self, TRUE);
        schedule_hud_hide(self, 1500);
    }
}

static void
sync_mute_icon(KajoPlayerWindow *self)
{
    if (!self || !self->btn_mute_icon)
        return;
    gboolean silent = (self->muted || self->volume <= 0.001);
    gtk_image_set_from_icon_name(
        GTK_IMAGE(self->btn_mute_icon),
        silent ? "audio-volume-muted-symbolic" : "audio-volume-high-symbolic");
}

static void
set_volume_level(KajoPlayerWindow *self, double vol)
{
    self->volume = CLAMP(vol, 0.0, 1.0);
    if (player_cast_is_active(self->cast))
        player_cast_set_volume(self->cast, self->volume);
    else
        kajo_player_mpv_set_volume(self->mpv, self->volume);

    self->suppress_vol_signal = TRUE;
    gtk_range_set_value(GTK_RANGE(self->volume_scale), self->volume * 100.0);
    self->suppress_vol_signal = FALSE;

    g_autofree char *pct = g_strdup_printf("%d%%", (int)round(self->volume * 100.0));
    gtk_label_set_text(GTK_LABEL(self->volume_pct_lbl), pct);
    sync_mute_icon(self);

    sync_mpris_state(self);
}

static void
toggle_mute(KajoPlayerWindow *self)
{
    self->muted = !self->muted;
    if (player_cast_is_active(self->cast))
        player_cast_set_muted(self->cast, self->muted);
    else
        kajo_player_mpv_set_muted(self->mpv, self->muted);

    sync_mute_icon(self);
    if (self->muted)
        gtk_widget_add_css_class(self->btn_mute, "active");
    else
        gtk_widget_remove_css_class(self->btn_mute, "active");
}

static void
toggle_loop(KajoPlayerWindow *self)
{
    self->loop_enabled = !self->loop_enabled;
    kajo_player_mpv_set_loop(self->mpv, self->loop_enabled);

    if (self->loop_enabled)
        gtk_widget_add_css_class(self->btn_loop, "active");
    else
        gtk_widget_remove_css_class(self->btn_loop, "active");
}

static void
toggle_queue_drawer(KajoPlayerWindow *self)
{
    self->queue_visible = !self->queue_visible;
    self->queue_auto_collapsed = FALSE;
    if (self->queue_visible)
        gtk_widget_add_css_class(self->btn_queue, "active");
    else
        gtk_widget_remove_css_class(self->btn_queue, "active");
    sync_queue_drawer_mode(self);
}

static void
take_frame_screenshot(KajoPlayerWindow *self)
{
    g_autofree char *saved_path = NULL;
    if (kajo_player_mpv_take_screenshot(self->mpv, &saved_path) && saved_path) {
        g_autofree char *base = g_path_get_basename(saved_path);
        g_autofree char *msg = g_strdup_printf("SAVED: %s", base);
        player_window_show_status_toast(self, msg);
    }
}

/* --- File Open Dialog --- */

static void
on_file_dialog_opened(GObject *source_object, GAsyncResult *res, gpointer user_data)
{
    GtkFileDialog *dialog = GTK_FILE_DIALOG(source_object);
    GWeakRef *ref = user_data;
    g_autoptr(GError) err = NULL;
    g_autoptr(GFile) file = gtk_file_dialog_open_finish(dialog, res, &err);
    g_autoptr(KajoPlayerWindow) self = g_weak_ref_get(ref);
    g_weak_ref_clear(ref);
    g_free(ref);

    if (!self || (err && g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) ||
        self->template_disposed || !file)
        return;

    kajo_player_window_open_file(self, file);
}

static void
open_file_chooser(KajoPlayerWindow *self)
{
    if (self->template_disposed)
        return;

    GCancellable *cancellable = player_window_reset_file_dialog_cancellable(self);

    g_autoptr(GtkFileDialog) dialog = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dialog, "Open Media File — Kajo Player");

    g_autoptr(GtkFileFilter) filter = gtk_file_filter_new();
    gtk_file_filter_set_name(filter, "Media Files (Video & Audio)");
    gtk_file_filter_add_mime_type(filter, "video/*");
    gtk_file_filter_add_mime_type(filter, "audio/*");

    g_autoptr(GListStore) filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
    g_list_store_append(filters, filter);
    gtk_file_dialog_set_filters(dialog, G_LIST_MODEL(filters));

    GWeakRef *ref = g_new0(GWeakRef, 1);
    g_weak_ref_init(ref, self);
    gtk_file_dialog_open(dialog, GTK_WINDOW(self), cancellable, on_file_dialog_opened, ref);
}

/* --- Button & Scale Signal Handlers --- */

static void
on_btn_open_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    open_file_chooser(KAJO_PLAYER_WINDOW(user_data));
}

static void
on_btn_queue_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    toggle_queue_drawer(KAJO_PLAYER_WINDOW(user_data));
}

static void
on_btn_float_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data G_GNUC_UNUSED)
{
    niri_toggle_window_floating();
}

static void
on_btn_close_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    gtk_window_close(GTK_WINDOW(user_data));
}

static void
on_btn_play_pause_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    toggle_play_pause(KAJO_PLAYER_WINDOW(user_data));
}

static void
on_btn_seek_back_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    seek_relative_seconds(KAJO_PLAYER_WINDOW(user_data), -10.0);
}

static void
on_btn_seek_fwd_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    seek_relative_seconds(KAJO_PLAYER_WINDOW(user_data), 10.0);
}

static void
on_btn_prev_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoPlayerWindow *self = user_data;
    kajo_player_queue_prev(self->queue);
}

static void
on_btn_next_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoPlayerWindow *self = user_data;
    kajo_player_queue_next(self->queue);
}

static void
on_btn_loop_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    toggle_loop(KAJO_PLAYER_WINDOW(user_data));
}

static void
on_btn_screenshot_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    take_frame_screenshot(KAJO_PLAYER_WINDOW(user_data));
}

static void
on_btn_mute_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    toggle_mute(KAJO_PLAYER_WINDOW(user_data));
}

static void
on_btn_fullscreen_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    toggle_fullscreen(KAJO_PLAYER_WINDOW(user_data));
}

static void
on_seek_scale_value_changed(GtkRange *range, gpointer user_data)
{
    KajoPlayerWindow *self = user_data;
    if (self->suppress_seek_signal || self->in_seek_handler)
        return;

    self->in_seek_handler = TRUE;
    double sec = gtk_range_get_value(range);
    gint64 target_us = (gint64)(sec * 1000000.0);
    if (player_cast_is_active(self->cast)) {
        self->pending_cast_seek_usec = target_us;
        cancel_pending_cast_seek(self);
        self->cast_seek_timer_id = g_timeout_add(120, on_cast_seek_debounce, self);
    } else {
        kajo_player_mpv_seek_absolute_usec(self->mpv, target_us);
    }

    self->last_elapsed_sec = MAX(0, target_us) / G_USEC_PER_SEC;
    g_autofree char *pos_str = kajo_player_format_time(target_us);
    gtk_label_set_text(GTK_LABEL(self->time_elapsed_lbl), pos_str);

    if (self->is_fullscreen)
        schedule_hud_hide(self, 2500);
    self->in_seek_handler = FALSE;
}

static void
on_volume_scale_value_changed(GtkRange *range, gpointer user_data)
{
    KajoPlayerWindow *self = user_data;
    if (self->suppress_vol_signal || self->in_vol_handler)
        return;

    self->in_vol_handler = TRUE;
    double pct = gtk_range_get_value(range);
    set_volume_level(self, pct / 100.0);

    if (self->is_fullscreen)
        schedule_hud_hide(self, 2500);
    self->in_vol_handler = FALSE;
}

static void
on_video_canvas_clicked(GtkGestureClick *gesture G_GNUC_UNUSED,
                        int n_press,
                        double x G_GNUC_UNUSED,
                        double y G_GNUC_UNUSED,
                        gpointer user_data)
{
    KajoPlayerWindow *self = user_data;
    if (n_press == 2) {
        toggle_fullscreen(self);
    }
}

/* --- Drag-and-Drop Media & External Subtitle Support --- */

static gboolean
on_drop_file(GtkDropTarget *target G_GNUC_UNUSED,
             const GValue *value,
             double x G_GNUC_UNUSED,
             double y G_GNUC_UNUSED,
             gpointer user_data)
{
    KajoPlayerWindow *self = user_data;
    if (G_VALUE_HOLDS(value, G_TYPE_FILE)) {
        GFile *file = g_value_get_object(value);
        if (file) {
            g_autofree char *path = g_file_get_path(file);
            if (path && (g_str_has_suffix(path, ".srt") ||
                         g_str_has_suffix(path, ".ass") ||
                         g_str_has_suffix(path, ".ssa") ||
                         g_str_has_suffix(path, ".vtt"))) {
                kajo_player_mpv_add_subtitle_file(self->mpv, path);
                player_cast_add_subtitle_file(self->cast, path);
                g_autofree char *base = g_path_get_basename(path);
                g_autofree char *msg = g_strdup_printf("SUBTITLE LOADED: %s", base);
                player_window_show_status_toast(self, msg);
            } else {
                kajo_player_window_open_file(self, file);
            }
            return TRUE;
        }
    }
    return FALSE;
}

/* --- MPRIS D-Bus Command Callback --- */

static void
on_mpris_command(KajoMprisCommand cmd, gint64 arg_usec G_GNUC_UNUSED, gpointer user_data)
{
    KajoPlayerWindow *self = user_data;
    switch (cmd) {
    case KAJO_MPRIS_CMD_PLAY:
        if (player_cast_is_active(self->cast))
            player_cast_set_playing(self->cast, TRUE);
        else
            kajo_player_mpv_set_playing(self->mpv, TRUE);
        break;
    case KAJO_MPRIS_CMD_PAUSE:
        if (player_cast_is_active(self->cast))
            player_cast_set_playing(self->cast, FALSE);
        else
            kajo_player_mpv_set_playing(self->mpv, FALSE);
        break;
    case KAJO_MPRIS_CMD_PLAY_PAUSE:
        toggle_play_pause(self);
        break;
    case KAJO_MPRIS_CMD_STOP:
        if (player_cast_is_active(self->cast)) {
            player_cast_set_playing(self->cast, FALSE);
            player_cast_seek_absolute_usec(self->cast, 0);
        } else {
            kajo_player_mpv_set_playing(self->mpv, FALSE);
            kajo_player_mpv_seek_absolute_usec(self->mpv, 0);
        }
        break;
    case KAJO_MPRIS_CMD_NEXT:
        kajo_player_queue_next(self->queue);
        break;
    case KAJO_MPRIS_CMD_PREV:
        kajo_player_queue_prev(self->queue);
        break;
    case KAJO_MPRIS_CMD_RAISE:
        gtk_window_present(GTK_WINDOW(self));
        break;
    case KAJO_MPRIS_CMD_QUIT:
        gtk_window_close(GTK_WINDOW(self));
        break;
    }
}

/* --- Queue Filter, Overflow Menu & Shortcuts Dialog --- */

static void
on_queue_search_changed(GtkSearchEntry *entry, gpointer user_data)
{
    KajoPlayerWindow *self = KAJO_PLAYER_WINDOW(user_data);
    kajo_player_queue_set_filter(self->queue, gtk_editable_get_text(GTK_EDITABLE(entry)));
}

static void
focus_queue_filter(KajoPlayerWindow *self)
{
    if (!self || self->template_disposed)
        return;
    if (!self->queue_visible) {
        self->queue_visible = TRUE;
        self->queue_auto_collapsed = FALSE;
        gtk_widget_add_css_class(self->btn_queue, "active");
        sync_queue_drawer_mode(self);
    }
    if (self->queue_search_entry)
        gtk_widget_grab_focus(self->queue_search_entry);
}

static const KajoShortcutEntry k_player_shortcuts[] = {
    { "WINDOW & QUEUE", "Ctrl+O", "Open Media File" },
    { "WINDOW & QUEUE", "Ctrl+B / Ctrl+P", "Toggle Queue & Chapters drawer" },
    { "WINDOW & QUEUE", "Ctrl+F", "Focus Queue search filter" },
    { "WINDOW & QUEUE", "Ctrl+I / I", "Toggle technical stream telemetry OSD" },
    { "WINDOW & QUEUE", "Ctrl+,", "Open Kajo Settings" },
    { "WINDOW & QUEUE", "Ctrl+W / Ctrl+Q / Q", "Close Player window" },
    { "WINDOW & QUEUE", "F1", "Show Keyboard Shortcuts" },
    { "PLAYBACK", "Space / K", "Play / Pause" },
    { "PLAYBACK", "Left / Right (Shift)", "Seek ±5s (±30s with Shift)" },
    { "PLAYBACK", "Up / Down / M", "Volume ±5% / Toggle Mute" },
    { "PLAYBACK", "L / Shift+L", "Toggle Loop / Cycle A–B loop points" },
    { "PLAYBACK", "PageUp / P / PageDown / N", "Previous / Next track in queue" },
    { "SPEED & FRAME", "[ / ] / BackSpace", "Speed -0.1× / +0.1× / Reset 1.0×" },
    { "SPEED & FRAME", ", / .", "Step -1 / +1 video frame" },
    { "TRACKS & VIEW", "J / V / Z / X", "Cycle / Toggle Subtitles & Adjust Delay ±100ms" },
    { "TRACKS & VIEW", "A / #", "Cycle Audio stream" },
    { "TRACKS & VIEW", "S", "Save video frame screenshot" },
    { "TRACKS & VIEW", "C", "Cast to Google TV / Cast receiver" },
    { "TRACKS & VIEW", "F / F11 / Double-Click", "Toggle Fullscreen (Esc to exit)" },
};

static void on_overflow_cast_clicked(GtkButton *b G_GNUC_UNUSED, gpointer d) { player_cast_open_popover(KAJO_PLAYER_WINDOW(d)->cast); }
static void on_overflow_load_sub_clicked(GtkButton *b G_GNUC_UNUSED, gpointer d) { player_popovers_open_subtitle_chooser(KAJO_PLAYER_WINDOW(d)); }
static void on_overflow_filter_queue_clicked(GtkButton *b G_GNUC_UNUSED, gpointer d) { focus_queue_filter(KAJO_PLAYER_WINDOW(d)); }
static void on_overflow_stats_clicked(GtkButton *b G_GNUC_UNUSED, gpointer d) { player_popovers_toggle_stats_osd(KAJO_PLAYER_WINDOW(d)); }
static void on_settings_clicked(GtkButton *b G_GNUC_UNUSED, gpointer d G_GNUC_UNUSED) { kajo_chrome_open_settings(NULL); }

static void
on_shortcuts_clicked(GtkButton *b G_GNUC_UNUSED, gpointer d)
{
    KajoPlayerWindow *self = KAJO_PLAYER_WINDOW(d);
    kajo_chrome_show_shortcuts_dialog(GTK_WINDOW(self), "KAJO PLAYER",
                                      k_player_shortcuts, G_N_ELEMENTS(k_player_shortcuts));
}

static void
populate_overflow_menu(KajoPlayerWindow *self)
{
    if (!self || !self->overflow_menu_box || !self->btn_overflow)
        return;

    GtkPopover *pop = gtk_menu_button_get_popover(GTK_MENU_BUTTON(self->btn_overflow));
    kajo_chrome_overflow_add_item(self->overflow_menu_box, pop, "Open Media File…", "Ctrl+O", G_CALLBACK(on_btn_open_clicked), self);
    kajo_chrome_overflow_add_item(self->overflow_menu_box, pop, "Load External Subtitle…", "", G_CALLBACK(on_overflow_load_sub_clicked), self);
    gtk_box_append(GTK_BOX(self->overflow_menu_box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    kajo_chrome_overflow_add_item(self->overflow_menu_box, pop, "Toggle Queue & Chapters", "Ctrl+B", G_CALLBACK(on_btn_queue_clicked), self);
    kajo_chrome_overflow_add_item(self->overflow_menu_box, pop, "Filter Queue", "Ctrl+F", G_CALLBACK(on_overflow_filter_queue_clicked), self);
    kajo_chrome_overflow_add_item(self->overflow_menu_box, pop, "Toggle Stream Telemetry", "Ctrl+I", G_CALLBACK(on_overflow_stats_clicked), self);
    kajo_chrome_overflow_add_item(self->overflow_menu_box, pop, "Cast to Device…", "C", G_CALLBACK(on_overflow_cast_clicked), self);
    kajo_chrome_overflow_add_item(self->overflow_menu_box, pop, "Save Frame Screenshot", "S", G_CALLBACK(on_btn_screenshot_clicked), self);
    kajo_chrome_overflow_add_item(self->overflow_menu_box, pop, "Toggle Fullscreen", "F", G_CALLBACK(on_btn_fullscreen_clicked), self);
    gtk_box_append(GTK_BOX(self->overflow_menu_box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    kajo_chrome_overflow_add_item(self->overflow_menu_box, pop, "Keyboard Shortcuts", "F1", G_CALLBACK(on_shortcuts_clicked), self);
    kajo_chrome_overflow_add_item(self->overflow_menu_box, pop, "Player Settings", "Ctrl+,", G_CALLBACK(on_settings_clicked), self);
}

/* --- Keyboard Shortcuts --- */

static gboolean
on_window_key_pressed(GtkEventControllerKey *ctrl G_GNUC_UNUSED,
                      guint keyval,
                      guint keycode G_GNUC_UNUSED,
                      GdkModifierType state,
                      gpointer user_data)
{
    KajoPlayerWindow *self = user_data;
    gboolean ctrl_held = (state & GDK_CONTROL_MASK) != 0;
    gboolean alt_held = (state & GDK_ALT_MASK) != 0;
    gboolean shift_held = (state & GDK_SHIFT_MASK) != 0;

    if (keyval == GDK_KEY_F1) {
        on_shortcuts_clicked(NULL, self);
        return TRUE;
    }

    if (ctrl_held) {
        if (keyval == GDK_KEY_o || keyval == GDK_KEY_O) {
            open_file_chooser(self);
            return TRUE;
        }
        if (keyval == GDK_KEY_b || keyval == GDK_KEY_B ||
            keyval == GDK_KEY_p || keyval == GDK_KEY_P) {
            toggle_queue_drawer(self);
            return TRUE;
        }
        if (keyval == GDK_KEY_f || keyval == GDK_KEY_F) {
            focus_queue_filter(self);
            return TRUE;
        }
        if (keyval == GDK_KEY_j || keyval == GDK_KEY_J ||
            keyval == GDK_KEY_i || keyval == GDK_KEY_I) {
            player_popovers_toggle_stats_osd(self);
            return TRUE;
        }
        if (keyval == GDK_KEY_comma) {
            on_settings_clicked(NULL, self);
            return TRUE;
        }
        if (keyval == GDK_KEY_q || keyval == GDK_KEY_Q ||
            keyval == GDK_KEY_w || keyval == GDK_KEY_W) {
            gtk_window_close(GTK_WINDOW(self));
            return TRUE;
        }
    }

    switch (keyval) {
    case GDK_KEY_AudioPlay:
    case GDK_KEY_AudioPause:
        toggle_play_pause(self);
        return TRUE;
    case GDK_KEY_AudioMute:
        toggle_mute(self);
        return TRUE;
    case GDK_KEY_AudioPrev:
        kajo_player_queue_prev(self->queue);
        return TRUE;
    case GDK_KEY_AudioNext:
        kajo_player_queue_next(self->queue);
        return TRUE;
    default:
        break;
    }

    if (keyval == GDK_KEY_Escape) {
        if (self->queue_search_entry) {
            const char *q = gtk_editable_get_text(GTK_EDITABLE(self->queue_search_entry));
            if (q && *q) {
                gtk_editable_set_text(GTK_EDITABLE(self->queue_search_entry), "");
                return TRUE;
            }
            if (gtk_widget_has_focus(self->queue_search_entry)) {
                gtk_window_set_focus(GTK_WINDOW(self), NULL);
                return TRUE;
            }
        }
        if (self->is_fullscreen) {
            set_fullscreen_mode(self, FALSE);
            return TRUE;
        }
        if (self->queue_visible && self->col_tier <= KAJO_COL_M) {
            toggle_queue_drawer(self);
            return TRUE;
        }
        return FALSE;
    }

    if (kajo_chrome_is_text_input_focused(GTK_WINDOW(self)) || ctrl_held || alt_held)
        return FALSE;

    switch (keyval) {
    case GDK_KEY_space:
    case GDK_KEY_k:
    case GDK_KEY_K:
        toggle_play_pause(self);
        return TRUE;

    case GDK_KEY_f:
    case GDK_KEY_F:
    case GDK_KEY_F11:
        toggle_fullscreen(self);
        return TRUE;

    case GDK_KEY_Left:
        seek_relative_seconds(self, shift_held ? -30.0 : -5.0);
        return TRUE;

    case GDK_KEY_Right:
        seek_relative_seconds(self, shift_held ? 30.0 : 5.0);
        return TRUE;

    case GDK_KEY_Up:
        set_volume_level(self, self->volume + 0.05);
        return TRUE;

    case GDK_KEY_Down:
        set_volume_level(self, self->volume - 0.05);
        return TRUE;

    case GDK_KEY_m:
    case GDK_KEY_M:
        toggle_mute(self);
        return TRUE;

    case GDK_KEY_l:
    case GDK_KEY_L:
        if (shift_held) {
            kajo_player_mpv_cycle_ab_loop(self->mpv);
            player_window_show_status_toast(self, "A–B LOOP CYCLED");
        } else {
            toggle_loop(self);
        }
        return TRUE;

    case GDK_KEY_j:
    case GDK_KEY_J:
        kajo_player_mpv_cycle_sub(self->mpv);
        player_window_show_status_toast(self, "SUBTITLE TRACK CYCLED");
        return TRUE;

    case GDK_KEY_v:
    case GDK_KEY_V:
        kajo_player_mpv_toggle_sub_visibility(self->mpv);
        return TRUE;

    case GDK_KEY_z:
    case GDK_KEY_Z:
        kajo_player_mpv_adjust_sub_delay(self->mpv, -0.100);
        return TRUE;

    case GDK_KEY_x:
    case GDK_KEY_X:
        kajo_player_mpv_adjust_sub_delay(self->mpv, 0.100);
        return TRUE;

    case GDK_KEY_numbersign:
    case GDK_KEY_a:
    case GDK_KEY_A:
        kajo_player_mpv_cycle_audio(self->mpv);
        player_window_show_status_toast(self, "AUDIO STREAM CYCLED");
        return TRUE;

    case GDK_KEY_bracketleft:
        kajo_player_mpv_adjust_speed(self->mpv, -0.10);
        return TRUE;

    case GDK_KEY_bracketright:
        kajo_player_mpv_adjust_speed(self->mpv, 0.10);
        return TRUE;

    case GDK_KEY_BackSpace:
        kajo_player_mpv_set_speed(self->mpv, 1.0);
        return TRUE;

    case GDK_KEY_period:
        kajo_player_mpv_frame_step(self->mpv, FALSE);
        return TRUE;

    case GDK_KEY_comma:
        kajo_player_mpv_frame_step(self->mpv, TRUE);
        return TRUE;

    case GDK_KEY_s:
    case GDK_KEY_S:
        take_frame_screenshot(self);
        return TRUE;

    case GDK_KEY_c:
    case GDK_KEY_C:
        player_cast_open_popover(self->cast);
        return TRUE;

    case GDK_KEY_i:
    case GDK_KEY_I:
        player_popovers_toggle_stats_osd(self);
        return TRUE;

    case GDK_KEY_Page_Up:
    case GDK_KEY_p:
    case GDK_KEY_P:
        kajo_player_queue_prev(self->queue);
        return TRUE;

    case GDK_KEY_Page_Down:
    case GDK_KEY_n:
    case GDK_KEY_N:
        kajo_player_queue_next(self->queue);
        return TRUE;

    case GDK_KEY_q:
    case GDK_KEY_Q:
        gtk_window_close(GTK_WINDOW(self));
        return TRUE;

    default:
        break;
    }

    return FALSE;
}

/* --- Responsive 4-Tier Width Adaptation (KAJO_FOOTPRINT_A) --- */

static void
sync_play_pause_label(KajoPlayerWindow *self, gboolean playing)
{
    if (self->btn_play_pause_icon) {
        gtk_image_set_from_icon_name(
            GTK_IMAGE(self->btn_play_pause_icon),
            playing ? "media-playback-pause-symbolic" : "media-playback-start-symbolic");
    }
    if (self->btn_play_pause_lbl) {
        gtk_label_set_text(GTK_LABEL(self->btn_play_pause_lbl), playing ? "PAUSE" : "PLAY");
        gtk_widget_set_visible(self->btn_play_pause_lbl, self->col_tier >= KAJO_COL_L);
    }
}

static void
sync_fullscreen_label(KajoPlayerWindow *self)
{
    if (self->btn_fullscreen_icon) {
        gtk_image_set_from_icon_name(
            GTK_IMAGE(self->btn_fullscreen_icon),
            self->is_fullscreen ? "view-restore-symbolic" : "view-fullscreen-symbolic");
    }
    if (self->btn_fullscreen_lbl) {
        gtk_label_set_text(GTK_LABEL(self->btn_fullscreen_lbl), self->is_fullscreen ? "EXIT" : "FULL");
        gtk_widget_set_visible(self->btn_fullscreen_lbl, self->col_tier >= KAJO_COL_L);
    }
}

static void
sync_header_title(KajoPlayerWindow *self)
{
    gboolean compact_m = (self->col_tier <= KAJO_COL_M);
    gboolean narrow_s  = (self->col_tier == KAJO_COL_S);
    const KajoMediaTrack *track = self->queue ? kajo_player_queue_get_current(self->queue) : NULL;
    if (!track || !track->file) {
        gtk_label_set_text(GTK_LABEL(self->title_label),
                           narrow_s ? "PLAYER" : (compact_m ? "PLAYER" : "KAJO PLAYER"));
    } else if (compact_m) {
        gtk_label_set_text(GTK_LABEL(self->title_label), track->display_name);
    } else {
        g_autofree char *hdr_title = g_strdup_printf("KAJO PLAYER // %s", track->display_name);
        gtk_label_set_text(GTK_LABEL(self->title_label), hdr_title);
    }
}

static void
sync_transport_status_visibility(KajoPlayerWindow *self)
{
    gboolean show_status = (self->col_tier >= KAJO_COL_L) || self->toast_message != NULL;
    gtk_widget_set_visible(self->transport_status_lbl, show_status);
}

static void
sync_queue_drawer_mode(KajoPlayerWindow *self)
{
    if (!self || self->template_disposed)
        return;

    gboolean compact_m = (self->col_tier <= KAJO_COL_M);
    gboolean show = self->queue_visible && !self->is_fullscreen;
    int stage_margin_end = (!compact_m && show) ? 240 : 0;

    if (compact_m) {
        int cur_w = self->resp ? kajo_responsive_get_width(self->resp) : 0;
        int drawer_w = cur_w > 0 ? CLAMP(cur_w - 48, 180, 220) : 200;
        gtk_widget_set_size_request(self->queue_vbox, drawer_w, -1);
        gtk_widget_add_css_class(self->queue_vbox, "player-queue-overlay");
    } else {
        gtk_widget_set_size_request(self->queue_vbox, 240, -1);
        gtk_widget_remove_css_class(self->queue_vbox, "player-queue-overlay");
    }

    gtk_widget_set_margin_end(GTK_WIDGET(self->video_gl_area), stage_margin_end);
    gtk_widget_set_margin_end(self->empty_state_box, stage_margin_end);
    gtk_widget_set_margin_end(self->audio_state_box, stage_margin_end);
    if (self->cast && player_cast_get_stage_widget(self->cast))
        gtk_widget_set_margin_end(player_cast_get_stage_widget(self->cast), stage_margin_end);
    gtk_widget_set_visible(self->queue_vbox, show);
}

static void
on_responsive_tier_changed(KajoColTier tier, int width G_GNUC_UNUSED, gpointer user_data)
{
    KajoPlayerWindow *self = KAJO_PLAYER_WINDOW(user_data);
    if (!self || self->template_disposed)
        return;

    self->col_tier = tier;
    gboolean compact_m = (tier <= KAJO_COL_M);
    gboolean narrow_s  = (tier == KAJO_COL_S);

    if (compact_m) {
        if (self->queue_visible) {
            self->queue_visible = FALSE;
            self->queue_auto_collapsed = TRUE;
            gtk_widget_remove_css_class(self->btn_queue, "active");
        }
    } else if (self->queue_auto_collapsed) {
        self->queue_visible = TRUE;
        self->queue_auto_collapsed = FALSE;
        gtk_widget_add_css_class(self->btn_queue, "active");
    }

    /* Header bar adaptation */
    gtk_box_set_spacing(GTK_BOX(self->header_bar), narrow_s ? 4 : (compact_m ? 6 : 8));
    gtk_widget_set_visible(self->stream_badge, !compact_m);
    gtk_widget_set_visible(self->btn_stats, !narrow_s);
    if (self->btn_stats_lbl)
        gtk_widget_set_visible(self->btn_stats_lbl, !compact_m);
    if (self->btn_open_lbl)
        gtk_widget_set_visible(self->btn_open_lbl, !compact_m);
    if (self->btn_queue_lbl)
        gtk_widget_set_visible(self->btn_queue_lbl, !compact_m);
    if (self->cast && player_cast_get_button_label(self->cast))
        gtk_widget_set_visible(player_cast_get_button_label(self->cast), !compact_m);
    sync_header_title(self);

    /* Transport deck adaptation (1-row at M/L/XL, 2-row at S) */
    gtk_orientable_set_orientation(
        GTK_ORIENTABLE(self->transport_controls_box),
        narrow_s ? GTK_ORIENTATION_VERTICAL : GTK_ORIENTATION_HORIZONTAL);
    gtk_box_set_spacing(GTK_BOX(self->transport_controls_box), narrow_s ? 4 : 6);
    gtk_box_set_spacing(GTK_BOX(self->transport_primary_row), narrow_s ? 4 : 6);
    gtk_box_set_spacing(GTK_BOX(self->transport_secondary_row), narrow_s ? 4 : 6);

    const KajoMpvState *st = self->mpv ? kajo_player_mpv_get_state(self->mpv) : NULL;
    gboolean playing = st && st->has_media && st->playing;
    sync_play_pause_label(self, playing);
    sync_fullscreen_label(self);

    if (self->btn_loop_lbl)
        gtk_widget_set_visible(self->btn_loop_lbl, !compact_m);
    if (self->btn_subs_lbl)
        gtk_widget_set_visible(self->btn_subs_lbl, !compact_m);
    if (self->btn_audio_lbl)
        gtk_widget_set_visible(self->btn_audio_lbl, !compact_m);

    gtk_widget_set_visible(self->btn_screenshot, !narrow_s);
    gtk_widget_set_visible(self->volume_pct_lbl, !compact_m);
    gtk_widget_set_size_request(self->volume_scale, narrow_s ? 52 : (compact_m ? 58 : 80), -1);
    gtk_widget_set_hexpand(self->volume_scale, narrow_s);
    sync_transport_status_visibility(self);

    sync_queue_drawer_mode(self);
    update_windowed_margins(self);
}

/* --- GObject Lifecycle --- */

static void
kajo_player_window_dispose(GObject *object)
{
    KajoPlayerWindow *self = KAJO_PLAYER_WINDOW(object);

    /* Phase 1: detach responsive controller, cancel timers, stop MPRIS, and detach
     * subviews while template widgets are still alive. */
    g_clear_pointer(&self->resp, kajo_responsive_detach);
    cancel_pending_cast_seek(self);
    if (self->hud_hide_timer_id > 0) {
        g_source_remove(self->hud_hide_timer_id);
        self->hud_hide_timer_id = 0;
    }
    if (self->toast_timer_id > 0) {
        g_source_remove(self->toast_timer_id);
        self->toast_timer_id = 0;
    }
    if (self->file_dialog_cancellable) {
        g_cancellable_cancel(self->file_dialog_cancellable);
        g_clear_object(&self->file_dialog_cancellable);
    }

    g_clear_pointer(&self->mpris, kajo_player_mpris_free);
    player_cast_detach(self->cast);
    kajo_player_mpv_detach(self->mpv);
    kajo_player_queue_detach(self->queue);

    /* Phase 2: dispose template widgets and chain up to parent dispose. */
    if (!self->template_disposed) {
        self->template_disposed = TRUE;
        if (self->btn_overflow)
            gtk_menu_button_set_popover(GTK_MENU_BUTTON(self->btn_overflow), NULL);
        if (self->btn_speed)
            gtk_menu_button_set_popover(GTK_MENU_BUTTON(self->btn_speed), NULL);
        if (self->btn_subs)
            gtk_menu_button_set_popover(GTK_MENU_BUTTON(self->btn_subs), NULL);
        if (self->btn_audio)
            gtk_menu_button_set_popover(GTK_MENU_BUTTON(self->btn_audio), NULL);
        gtk_window_set_child(GTK_WINDOW(self), NULL);
        gtk_widget_dispose_template(GTK_WIDGET(self), KAJO_TYPE_PLAYER_WINDOW);
    }

    G_OBJECT_CLASS(kajo_player_window_parent_class)->dispose(object);
}

static void
kajo_player_window_finalize(GObject *object)
{
    KajoPlayerWindow *self = KAJO_PLAYER_WINDOW(object);

    /* Phase 3: free detached plain-C subviews after widget teardown completes. */
    g_clear_pointer(&self->toast_message, g_free);
    g_clear_pointer(&self->cast, player_cast_free);
    g_clear_pointer(&self->mpv, kajo_player_mpv_free);
    g_clear_pointer(&self->mpris, kajo_player_mpris_free);
    g_clear_pointer(&self->queue, kajo_player_queue_free);

    G_OBJECT_CLASS(kajo_player_window_parent_class)->finalize(object);
}

static void
kajo_player_window_class_init(KajoPlayerWindowClass *klass)
{
    GObjectClass *object_class = G_OBJECT_CLASS(klass);
    GtkWidgetClass *widget_class = GTK_WIDGET_CLASS(klass);

    object_class->dispose = kajo_player_window_dispose;
    object_class->finalize = kajo_player_window_finalize;

    gtk_widget_class_set_template_from_resource(
        widget_class, "/org/kajo/shell/ui/player_window.ui");

    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, root_overlay);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, body_hbox);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, header_handle);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, header_bar);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, title_label);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, stream_badge);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_stats);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_stats_lbl);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_open);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_open_lbl);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_queue);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_queue_lbl);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_float);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_close);

    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, video_overlay);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, video_gl_area);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, empty_state_box);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_empty_open);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, audio_state_box);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, audio_title_label);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, audio_meta_label);

    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, stats_osd_box);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, stats_osd_label);

    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, queue_vbox);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, chapters_card);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, chapters_count_badge);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, chapters_listbox);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, queue_count_badge);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, queue_search_entry);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, queue_listbox);

    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, transport_deck);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, time_elapsed_lbl);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, seek_scale);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, time_total_lbl);

    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, transport_controls_box);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, transport_primary_row);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, transport_secondary_row);

    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_prev);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_seek_back);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_play_pause);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_play_pause_icon);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_play_pause_lbl);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_seek_fwd);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_next);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_loop);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_loop_lbl);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, transport_status_lbl);

    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_speed);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, speed_popover);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, speed_badge_lbl);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_spd_05);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_spd_075);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_spd_10);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_spd_125);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_spd_15);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_spd_20);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_frame_prev);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_frame_next);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_ab_loop);

    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_subs);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_subs_lbl);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, subs_popover);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, subs_badge_lbl);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, subs_listbox);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_load_sub);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_sub_delay_dec);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, sub_delay_lbl);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_sub_delay_inc);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_sub_delay_reset);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_sub_scale_dec);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, sub_scale_lbl);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_sub_scale_inc);

    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_audio);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_audio_lbl);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, audio_popover);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, audio_badge_lbl);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, audio_listbox);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_audio_delay_dec);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, audio_delay_lbl);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_audio_delay_inc);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_audio_delay_reset);

    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_screenshot);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_mute);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_mute_icon);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, volume_scale);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, volume_pct_lbl);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_fullscreen);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_fullscreen_icon);
    gtk_widget_class_bind_template_child(widget_class, KajoPlayerWindow, btn_fullscreen_lbl);
}

static void
kajo_player_window_init(KajoPlayerWindow *self)
{
    gtk_widget_init_template(GTK_WIDGET(self));

    self->volume = 1.0;
    self->muted = FALSE;
    self->loop_enabled = FALSE;
    self->queue_visible = FALSE;
    self->queue_auto_collapsed = FALSE;
    self->stats_visible = FALSE;
    self->col_tier = KAJO_COL_L;
    self->last_mpris_duration_usec = -1;
    self->last_chapter_idx = -1;
    self->last_elapsed_sec = -1;

    self->btn_overflow = kajo_chrome_overflow_button_new(&self->overflow_menu_box);
    gtk_widget_set_tooltip_text(self->btn_overflow, "More Actions & Shortcuts");
    gtk_box_insert_child_after(GTK_BOX(self->header_bar), self->btn_overflow, self->btn_queue);
    populate_overflow_menu(self);

    self->mpv = kajo_player_mpv_new(self->video_gl_area, on_mpv_state_changed, self);

    self->queue = kajo_player_queue_new(
        self->queue_listbox,
        self->queue_count_badge,
        on_queue_track_selected,
        self
    );

    self->mpris = kajo_player_mpris_new(on_mpris_command, self);

    self->cast = player_cast_new(self);
    gtk_box_insert_child_after(GTK_BOX(self->header_bar),
                               player_cast_get_button(self->cast),
                               self->btn_stats);
    gtk_overlay_add_overlay(self->video_overlay,
                            player_cast_get_stage_widget(self->cast));

    /* Configure Scrubber & Volume Scales */
    self->last_seek_range_sec = 100.0;
    gtk_range_set_range(GTK_RANGE(self->seek_scale), 0.0, 100.0);
    gtk_range_set_value(GTK_RANGE(self->seek_scale), 0.0);

    self->suppress_vol_signal = TRUE;
    gtk_range_set_range(GTK_RANGE(self->volume_scale), 0.0, 100.0);
    gtk_range_set_value(GTK_RANGE(self->volume_scale), 100.0);
    self->suppress_vol_signal = FALSE;

    update_windowed_margins(self);
    player_popovers_rebuild_tracks_ui(self);

    /* Connect Header & Transport Buttons */
    g_signal_connect(self->btn_open, "clicked", G_CALLBACK(on_btn_open_clicked), self);
    g_signal_connect(self->btn_empty_open, "clicked", G_CALLBACK(on_btn_open_clicked), self);
    g_signal_connect(self->btn_queue, "clicked", G_CALLBACK(on_btn_queue_clicked), self);
    g_signal_connect(self->btn_float, "clicked", G_CALLBACK(on_btn_float_clicked), self);
    g_signal_connect(self->btn_close, "clicked", G_CALLBACK(on_btn_close_clicked), self);

    g_signal_connect(self->btn_play_pause, "clicked", G_CALLBACK(on_btn_play_pause_clicked), self);
    g_signal_connect(self->btn_seek_back, "clicked", G_CALLBACK(on_btn_seek_back_clicked), self);
    g_signal_connect(self->btn_seek_fwd, "clicked", G_CALLBACK(on_btn_seek_fwd_clicked), self);
    g_signal_connect(self->btn_prev, "clicked", G_CALLBACK(on_btn_prev_clicked), self);
    g_signal_connect(self->btn_next, "clicked", G_CALLBACK(on_btn_next_clicked), self);
    g_signal_connect(self->btn_loop, "clicked", G_CALLBACK(on_btn_loop_clicked), self);
    g_signal_connect(self->btn_screenshot, "clicked", G_CALLBACK(on_btn_screenshot_clicked), self);
    g_signal_connect(self->btn_mute, "clicked", G_CALLBACK(on_btn_mute_clicked), self);
    g_signal_connect(self->btn_fullscreen, "clicked", G_CALLBACK(on_btn_fullscreen_clicked), self);

    player_popovers_connect_signals(self);

    g_signal_connect(self->seek_scale, "value-changed", G_CALLBACK(on_seek_scale_value_changed), self);
    g_signal_connect(self->volume_scale, "value-changed", G_CALLBACK(on_volume_scale_value_changed), self);

    g_signal_connect(self->queue_search_entry, "search-changed", G_CALLBACK(on_queue_search_changed), self);

    g_signal_connect(self, "notify::fullscreened", G_CALLBACK(on_window_fullscreened_notify), self);

    /* Double-Click on Video Overlay for Fullscreen */
    GtkGesture *dbl_click = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(dbl_click), GDK_BUTTON_PRIMARY);
    g_signal_connect(dbl_click, "pressed", G_CALLBACK(on_video_canvas_clicked), self);
    gtk_widget_add_controller(GTK_WIDGET(self->video_overlay), GTK_EVENT_CONTROLLER(dbl_click));

    /* Pointer Motion on Root Overlay for Fullscreen Bottom-Edge Auto-Show / Auto-Hide */
    GtkEventController *motion_ctrl = gtk_event_controller_motion_new();
    g_signal_connect(motion_ctrl, "motion", G_CALLBACK(on_pointer_motion), self);
    gtk_widget_add_controller(GTK_WIDGET(self->root_overlay), motion_ctrl);

    /* Drag-and-Drop File & External Subtitle Support */
    GtkDropTarget *drop_target = gtk_drop_target_new(G_TYPE_FILE, GDK_ACTION_COPY);
    g_signal_connect(drop_target, "drop", G_CALLBACK(on_drop_file), self);
    gtk_widget_add_controller(GTK_WIDGET(self->video_overlay), GTK_EVENT_CONTROLLER(drop_target));

    /* Global Window Key Controller */
    GtkEventController *key_ctrl = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(key_ctrl, GTK_PHASE_CAPTURE);
    g_signal_connect(key_ctrl, "key-pressed", G_CALLBACK(on_window_key_pressed), self);
    gtk_widget_add_controller(GTK_WIDGET(self), key_ctrl);

    self->resp = kajo_responsive_attach(GTK_WINDOW(self), KAJO_FOOTPRINT_A,
                                        on_responsive_tier_changed, self);
    kajo_responsive_bind_float_button(self->resp, self->btn_float);
}

void
kajo_player_window_set_simulated_column_width(KajoPlayerWindow *self, int col_width)
{
    if (!self || self->template_disposed || !self->resp)
        return;
    kajo_responsive_set_simulated_width(self->resp, col_width);
}

KajoPlayerWindow *
kajo_player_window_new(GtkApplication *app)
{
    return g_object_new(KAJO_TYPE_PLAYER_WINDOW, "application", app, NULL);
}

void
kajo_player_window_open_file(KajoPlayerWindow *self, GFile *file)
{
    g_return_if_fail(KAJO_IS_PLAYER_WINDOW(self));
    g_return_if_fail(G_IS_FILE(file));
    if (self->template_disposed)
        return;

    kajo_player_queue_load_file_and_siblings(self->queue, file);
}

void
kajo_player_window_open_files(KajoPlayerWindow *self, GFile **files, int n_files)
{
    g_return_if_fail(KAJO_IS_PLAYER_WINDOW(self));
    if (self->template_disposed || !files || n_files <= 0)
        return;

    if (n_files == 1) {
        kajo_player_queue_load_file_and_siblings(self->queue, files[0]);
    } else {
        kajo_player_queue_set_files(self->queue, files, n_files);
    }
}
