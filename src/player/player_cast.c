#include "player_cast.h"

struct _KajoPlayerCast {
    KajoPlayerWindow *win;
    gboolean detached;

    KajoCastSession *session;
    KajoCastUi *ui;
    KajoCastStageCard *stage;

    gboolean handoff_active;
    gboolean was_playing_before_disconnect;
    GPtrArray *ext_sub_files; /* char* */
};

static KajoCastSource *
build_source_for_current_track(KajoPlayerCast *pc)
{
    const KajoMediaTrack *track = kajo_player_queue_get_current(pc->win->queue);
    if (!track || !track->file)
        return NULL;

    KajoCastSource *src = kajo_cast_source_new_local_file(
        track->file, track->display_name, NULL);
    for (guint i = 0; i < pc->ext_sub_files->len; i++)
        kajo_cast_source_add_ext_sub(src, g_ptr_array_index(pc->ext_sub_files, i));
    return src;
}

static void
apply_local_stage_visibility(KajoPlayerCast *pc, gboolean casting)
{
    KajoPlayerWindow *win = pc->win;
    if (!win || win->template_disposed)
        return;

    const KajoMediaTrack *track = kajo_player_queue_get_current(win->queue);
    gtk_widget_set_visible(pc->stage->root, casting);
    if (casting) {
        gtk_widget_set_visible(GTK_WIDGET(win->video_gl_area), FALSE);
        gtk_widget_set_visible(win->empty_state_box, FALSE);
        gtk_widget_set_visible(win->audio_state_box, FALSE);
    } else {
        gtk_widget_set_visible(GTK_WIDGET(win->video_gl_area), TRUE);
        gtk_widget_set_visible(win->empty_state_box, track == NULL);
        gtk_widget_set_visible(win->audio_state_box, track != NULL && track->is_audio_only);
    }
}

static void
finish_cast_to_local(KajoPlayerCast *pc, gboolean stop_remote)
{
    if (pc->detached)
        return;

    gint64 resume_pos = kajo_cast_session_get_position_usec(pc->session);
    const KajoCastState *st = kajo_cast_session_get_state(pc->session);
    gboolean should_play = (st && st->player_state == KAJO_CAST_PLAYER_PLAYING);

    if (kajo_cast_session_is_active(pc->session))
        kajo_cast_session_disconnect(pc->session, stop_remote);

    if (pc->handoff_active) {
        pc->handoff_active = FALSE;
        apply_local_stage_visibility(pc, FALSE);

        const KajoMediaTrack *track = kajo_player_queue_get_current(pc->win->queue);
        if (track && track->file) {
            if (resume_pos > 0)
                kajo_player_mpv_seek_absolute_usec(pc->win->mpv, resume_pos);
            kajo_player_mpv_set_playing(pc->win->mpv, should_play || pc->was_playing_before_disconnect);
        }
        player_window_show_status_toast(pc->win, "RESUMED LOCAL PLAYBACK");
    }

    pc->win->last_tracks_hash = 0;
    player_window_refresh_playback_ui(pc->win);
}

static void
on_stop_stage_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    finish_cast_to_local(user_data, TRUE);
}

static void
on_ui_device_selected(const KajoCastDevice *device, gpointer user_data)
{
    KajoPlayerCast *pc = user_data;
    if (pc->detached || !device)
        return;

    KajoPlayerWindow *win = pc->win;
    gint64 start_pos = kajo_player_mpv_get_position_usec(win->mpv);
    pc->was_playing_before_disconnect = kajo_player_mpv_get_playing(win->mpv);

    /* Pause local playback before handing off to the Google TV Streamer. */
    kajo_player_mpv_set_playing(win->mpv, FALSE);
    pc->handoff_active = TRUE;

    kajo_cast_session_connect(pc->session, device);
    kajo_cast_session_set_volume(pc->session, win->volume);
    if (win->muted)
        kajo_cast_session_set_muted(pc->session, TRUE);

    KajoCastSource *src = build_source_for_current_track(pc);
    if (src) {
        kajo_cast_session_load(pc->session, src, start_pos);
        kajo_cast_source_free(src);
    }

    apply_local_stage_visibility(pc, TRUE);
    kajo_cast_stage_card_update(pc->stage, kajo_cast_session_get_state(pc->session),
                                win->queue ? (kajo_player_queue_get_current(win->queue)
                                              ? kajo_player_queue_get_current(win->queue)->display_name
                                              : NULL) : NULL);
    win->last_tracks_hash = 0;
    player_window_refresh_playback_ui(win);
}

static void
on_ui_disconnect(gpointer user_data)
{
    finish_cast_to_local(user_data, TRUE);
}

static void
on_ui_volume_changed(double vol, gpointer user_data)
{
    KajoPlayerCast *pc = user_data;
    if (pc->detached)
        return;
    pc->win->volume = CLAMP(vol, 0.0, 1.0);
    kajo_cast_session_set_volume(pc->session, pc->win->volume);
    player_window_refresh_playback_ui(pc->win);
}

static void
on_ui_profile_changed(KajoCastProfileOverride override, gpointer user_data)
{
    KajoPlayerCast *pc = user_data;
    if (pc->detached)
        return;
    kajo_cast_session_set_profile_override(pc->session, override);
    g_autofree char *msg = g_strdup_printf("CAST PROFILE: %s",
                                           kajo_cast_profile_override_label(override));
    player_window_show_status_toast(pc->win, msg);
}

static void
on_cast_state_changed(const KajoCastState *state,
                      KajoCastDirtyFlags dirty,
                      gpointer user_data)
{
    KajoPlayerCast *pc = user_data;
    if (pc->detached || pc->win->template_disposed)
        return;

    kajo_cast_ui_update_state(pc->ui, state);

    const KajoMediaTrack *track = kajo_player_queue_get_current(pc->win->queue);
    kajo_cast_stage_card_update(pc->stage, state, track ? track->display_name : NULL);

    if ((dirty & KAJO_CAST_DIRTY_CONNECTION) &&
        (state->conn_state == KAJO_CAST_CONN_IDLE ||
         state->conn_state == KAJO_CAST_CONN_ERROR)) {
        if (pc->handoff_active) {
            pc->handoff_active = FALSE;
            apply_local_stage_visibility(pc, FALSE);
            if (state->error_message) {
                g_autofree char *msg = g_strdup_printf("CAST ERROR: %s", state->error_message);
                player_window_show_status_toast(pc->win, msg);
            }
        }
    }

    if ((dirty & KAJO_CAST_DIRTY_ERROR) && state->error_message) {
        g_autofree char *msg = g_strdup_printf("CAST: %s", state->error_message);
        player_window_show_status_toast(pc->win, msg);
    }

    if ((dirty & KAJO_CAST_DIRTY_NOTICE) && state->status_notice) {
        player_window_show_status_toast(pc->win, state->status_notice);
    }

    if (dirty & KAJO_CAST_DIRTY_EOF) {
        if (pc->win->loop_enabled) {
            kajo_cast_session_seek_usec(pc->session, 0);
            kajo_cast_session_set_playing(pc->session, TRUE);
        } else {
            guint total = kajo_player_queue_get_length(pc->win->queue);
            int idx = kajo_player_queue_get_current_index(pc->win->queue);
            if (total > 1 && idx + 1 < (int)total) {
                kajo_player_queue_next(pc->win->queue);
                return;
            }
        }
    }

    if (dirty & KAJO_CAST_DIRTY_TRACKS)
        pc->win->last_tracks_hash = 0;

    if (dirty & KAJO_CAST_DIRTY_VOLUME) {
        pc->win->volume = state->volume;
        pc->win->muted = state->muted;
    }

    if (dirty == KAJO_CAST_DIRTY_POSITION)
        player_window_refresh_position_ui(pc->win);
    else
        player_window_refresh_playback_ui(pc->win);
}

KajoPlayerCast *
player_cast_new(KajoPlayerWindow *win)
{
    KajoPlayerCast *pc = g_new0(KajoPlayerCast, 1);
    pc->win = win;
    pc->ext_sub_files = g_ptr_array_new_with_free_func(g_free);

    pc->session = kajo_cast_session_new(on_cast_state_changed, pc);
    kajo_cast_av_attach(pc->session);

    KajoCastUiCallbacks cbs = {
        .on_device_selected = on_ui_device_selected,
        .on_disconnect = on_ui_disconnect,
        .on_volume_changed = on_ui_volume_changed,
        .on_profile_changed = on_ui_profile_changed,
    };
    pc->ui = kajo_cast_ui_new(&cbs, pc);
    pc->stage = kajo_cast_stage_card_new(G_CALLBACK(on_stop_stage_clicked), pc);
    return pc;
}

void
player_cast_detach(KajoPlayerCast *pc)
{
    if (!pc || pc->detached)
        return;
    pc->detached = TRUE;
    kajo_cast_session_detach(pc->session);
    kajo_cast_ui_detach(pc->ui);
}

void
player_cast_free(KajoPlayerCast *pc)
{
    if (!pc)
        return;
    player_cast_detach(pc);
    g_clear_pointer(&pc->session, kajo_cast_session_free);
    g_clear_pointer(&pc->ui, kajo_cast_ui_free);
    g_clear_pointer(&pc->stage, kajo_cast_stage_card_free);
    g_clear_pointer(&pc->ext_sub_files, g_ptr_array_unref);
    g_free(pc);
}

GtkWidget *player_cast_get_button(KajoPlayerCast *pc)       { return pc ? kajo_cast_ui_get_button(pc->ui) : NULL; }
GtkWidget *player_cast_get_button_label(KajoPlayerCast *pc) { return pc ? kajo_cast_ui_get_button_label(pc->ui) : NULL; }
GtkWidget *player_cast_get_stage_widget(KajoPlayerCast *pc) { return pc && pc->stage ? pc->stage->root : NULL; }
gboolean   player_cast_is_popover_open(KajoPlayerCast *pc)  { return pc && kajo_cast_ui_is_popover_open(pc->ui); }
void       player_cast_open_popover(KajoPlayerCast *pc)     { if (pc) kajo_cast_ui_open_popover(pc->ui); }

gboolean
player_cast_is_active(const KajoPlayerCast *pc)
{
    return pc && kajo_cast_session_is_active(pc->session);
}

const KajoCastState *
player_cast_get_state(const KajoPlayerCast *pc)
{
    return pc ? kajo_cast_session_get_state(pc->session) : NULL;
}

void
player_cast_on_track_selected(KajoPlayerCast *pc, const KajoMediaTrack *track)
{
    if (!pc || pc->detached)
        return;

    g_ptr_array_set_size(pc->ext_sub_files, 0);

    if (!player_cast_is_active(pc))
        return;

    if (!track || !track->file) {
        kajo_cast_session_stop_media(pc->session);
        return;
    }

    KajoCastSource *src = kajo_cast_source_new_local_file(
        track->file, track->display_name, NULL);
    kajo_cast_session_load(pc->session, src, 0);
    kajo_cast_source_free(src);
    apply_local_stage_visibility(pc, TRUE);
}

void
player_cast_set_playing(KajoPlayerCast *pc, gboolean playing)
{
    if (pc && !pc->detached)
        kajo_cast_session_set_playing(pc->session, playing);
}

void
player_cast_toggle_play_pause(KajoPlayerCast *pc)
{
    if (!pc || pc->detached)
        return;
    const KajoCastState *st = kajo_cast_session_get_state(pc->session);
    gboolean playing = st && st->player_state == KAJO_CAST_PLAYER_PLAYING;
    kajo_cast_session_set_playing(pc->session, !playing);
}

void
player_cast_seek_absolute_usec(KajoPlayerCast *pc, gint64 target_usec)
{
    if (pc && !pc->detached)
        kajo_cast_session_seek_usec(pc->session, target_usec);
}

void
player_cast_seek_relative_sec(KajoPlayerCast *pc, double delta_sec)
{
    if (!pc || pc->detached)
        return;
    gint64 cur = kajo_cast_session_get_position_usec(pc->session);
    gint64 tgt = cur + (gint64)(delta_sec * 1000000.0);
    kajo_cast_session_seek_usec(pc->session, MAX(0, tgt));
}

void
player_cast_set_volume(KajoPlayerCast *pc, double volume_0_to_1)
{
    if (pc && !pc->detached)
        kajo_cast_session_set_volume(pc->session, volume_0_to_1);
}

void
player_cast_set_muted(KajoPlayerCast *pc, gboolean muted)
{
    if (pc && !pc->detached)
        kajo_cast_session_set_muted(pc->session, muted);
}

void
player_cast_set_sid(KajoPlayerCast *pc, int sid)
{
    if (pc && !pc->detached)
        kajo_cast_session_set_sub_track(pc->session, sid);
}

void
player_cast_set_aid(KajoPlayerCast *pc, int aid)
{
    if (pc && !pc->detached)
        kajo_cast_session_set_audio_track(pc->session, aid);
}

gboolean
player_cast_add_subtitle_file(KajoPlayerCast *pc, const char *path)
{
    if (!pc || pc->detached || !path || !*path)
        return FALSE;
    g_ptr_array_add(pc->ext_sub_files, g_strdup(path));
    if (player_cast_is_active(pc))
        return kajo_cast_session_add_external_sub(pc->session, path);
    return TRUE;
}
