#include "kajo_cast_session.h"
#include "cast_server.h"
#include "castv2_channel.h"
#include <math.h>
#include <string.h>

struct _KajoCastSession {
    KajoCastStateChangedFunc cb;
    gpointer user_data;
    gboolean detached;

    Castv2Channel *channel;
    CastServer *server;
    KajoCastMediaProvider provider;
    gboolean has_provider;
    gboolean test_bind_loopback;

    KajoCastDevice *device;
    char *local_ip;
    char *peer_ip;
    char *app_session_id;
    char *transport_id;
    gint64 media_session_id;

    KajoCastSource *current_source;
    KajoCastSource *pending_source;
    gint64 pending_start_usec;
    gboolean has_pending_load;

    /* Current playback & media metadata */
    KajoCastConnState conn_state;
    KajoCastPlayerState player_state;
    KajoCastDeliveryMode delivery_mode;
    KajoCastProfileOverride profile_override;
    KajoCastProfileCaps active_caps;
    char *content_type;
    char *delivery_reason;
    char *status_notice;
    char *idle_reason;
    char *error_message;

    gboolean source_has_video;
    int reported_video_width;
    int reported_video_height;
    gboolean fallback_attempted;
    gboolean force_transcode_once;
    guint blackscreen_timeout_ms;
    guint blackscreen_timer_id;

    GPtrArray *tracks; /* ElementType: KajoCastTrack* */
    int active_sub_id;
    int active_audio_id;
    int active_audio_stream_idx;

    gint64 base_offset_usec;     /* Non-zero when remux/transcode starts at offset T */
    gint64 reported_pos_usec;    /* Last receiver-reported currentTime */
    gint64 reported_at_mono;     /* g_get_monotonic_time() when reported_pos_usec updated */
    gint64 duration_usec;
    double volume;
    gboolean muted;

    guint pos_timer_id;
    KajoCastState public_state;
};

static void
sync_public_state(KajoCastSession *self)
{
    gint64 pos = kajo_cast_session_get_position_usec(self);
    self->public_state.conn_state = self->conn_state;
    self->public_state.player_state = self->player_state;
    self->public_state.delivery_mode = self->delivery_mode;
    self->public_state.profile_tier = self->active_caps.tier;
    self->public_state.profile_override = self->profile_override;
    self->public_state.device_name = self->device ? self->device->friendly_name : NULL;
    self->public_state.device_host = self->device ? self->device->host : NULL;
    self->public_state.media_title = self->current_source ? self->current_source->title : NULL;
    self->public_state.content_type = self->content_type;
    self->public_state.delivery_reason = self->delivery_reason;
    self->public_state.status_notice = self->status_notice;
    self->public_state.position_usec = pos;
    self->public_state.duration_usec = self->duration_usec;
    self->public_state.volume = self->volume;
    self->public_state.muted = self->muted;
    self->public_state.active_sub_id = self->active_sub_id;
    self->public_state.active_audio_id = self->active_audio_id;
    self->public_state.tracks = self->tracks;
    self->public_state.idle_reason = self->idle_reason;
    self->public_state.error_message = self->error_message;
}

static void
emit_state(KajoCastSession *self, KajoCastDirtyFlags dirty)
{
    if (!self || self->detached || !self->cb || dirty == KAJO_CAST_DIRTY_NONE)
        return;
    sync_public_state(self);
    self->cb(&self->public_state, dirty, self->user_data);
}

static void
set_error(KajoCastSession *self, const char *msg)
{
    char *copy = g_strdup(msg);
    g_free(self->error_message);
    self->error_message = copy;
}

static void
set_notice(KajoCastSession *self, const char *msg)
{
    char *copy = g_strdup(msg);
    g_free(self->status_notice);
    self->status_notice = copy;
}

static void
stop_pos_timer(KajoCastSession *self)
{
    if (self->pos_timer_id > 0) {
        g_source_remove(self->pos_timer_id);
        self->pos_timer_id = 0;
    }
}

static void
stop_blackscreen_timer(KajoCastSession *self)
{
    if (self->blackscreen_timer_id > 0) {
        g_source_remove(self->blackscreen_timer_id);
        self->blackscreen_timer_id = 0;
    }
}

static gboolean
dispatch_load_source(KajoCastSession *self,
                     const KajoCastSource *src,
                     gint64 start_pos_usec,
                     int keep_audio_stream_idx,
                     int keep_sub_track_id,
                     const char *activate_ext_sub_path);

static gboolean
can_auto_fallback(const KajoCastSession *self)
{
    return (self &&
            !self->detached &&
            !self->fallback_attempted &&
            self->source_has_video &&
            self->active_caps.allow_video &&
            self->delivery_mode != KAJO_CAST_DELIVERY_TRANSCODE &&
            self->profile_override != KAJO_CAST_OVERRIDE_FORCE_DIRECT &&
            self->current_source &&
            self->current_source->kind == KAJO_CAST_SOURCE_LOCAL_FILE &&
            self->has_provider &&
            self->conn_state == KAJO_CAST_CONN_READY &&
            self->transport_id != NULL);
}

static gboolean
trigger_compat_fallback(KajoCastSession *self)
{
    if (!can_auto_fallback(self))
        return FALSE;

    stop_blackscreen_timer(self);
    stop_pos_timer(self);

    gint64 resume_pos = kajo_cast_session_get_position_usec(self);
    self->fallback_attempted = TRUE;
    self->force_transcode_once = TRUE;
    self->active_caps = kajo_cast_profile_caps_for_tier(KAJO_CAST_PROFILE_LEGACY_1080P);
    set_notice(self, "AUTO-SWITCHED TO H.264 COMPAT");
    emit_state(self, KAJO_CAST_DIRTY_NOTICE);

    return dispatch_load_source(self, self->current_source, resume_pos,
                                self->active_audio_stream_idx,
                                self->active_sub_id, NULL);
}

static gboolean
on_blackscreen_timeout(gpointer user_data)
{
    KajoCastSession *self = user_data;
    self->blackscreen_timer_id = 0;
    if (self->detached ||
        self->player_state != KAJO_CAST_PLAYER_PLAYING ||
        self->reported_video_width > 0) {
        return G_SOURCE_REMOVE;
    }
    trigger_compat_fallback(self);
    return G_SOURCE_REMOVE;
}

static void
sync_blackscreen_timer(KajoCastSession *self)
{
    gboolean should_arm = (self->player_state == KAJO_CAST_PLAYER_PLAYING &&
                           self->reported_video_width == 0 &&
                           can_auto_fallback(self));
    if (should_arm) {
        if (self->blackscreen_timer_id == 0) {
            guint ms = self->blackscreen_timeout_ms > 0 ? self->blackscreen_timeout_ms : 3000;
            self->blackscreen_timer_id = g_timeout_add(ms, on_blackscreen_timeout, self);
        }
    } else {
        stop_blackscreen_timer(self);
    }
}

static gboolean
on_pos_tick(gpointer user_data)
{
    KajoCastSession *self = user_data;
    if (self->detached || self->player_state != KAJO_CAST_PLAYER_PLAYING) {
        self->pos_timer_id = 0;
        return G_SOURCE_REMOVE;
    }
    emit_state(self, KAJO_CAST_DIRTY_POSITION);
    return G_SOURCE_CONTINUE;
}

static void
sync_pos_timer(KajoCastSession *self)
{
    if (self->player_state == KAJO_CAST_PLAYER_PLAYING) {
        if (self->pos_timer_id == 0)
            self->pos_timer_id = g_timeout_add(250, on_pos_tick, self);
    } else {
        stop_pos_timer(self);
    }
}

static gboolean
ensure_http_server(KajoCastSession *self, GError **err)
{
    if (cast_server_is_running(self->server))
        return TRUE;

    const char *bind_ip = self->test_bind_loopback ? "127.0.0.1" : self->local_ip;
    const char *peer_ip = self->test_bind_loopback ? NULL : self->peer_ip;
    return cast_server_start(self->server, bind_ip, peer_ip, err);
}

static gboolean
is_direct_seekable(const KajoCastSession *self)
{
    return (self->delivery_mode == KAJO_CAST_DELIVERY_DIRECT ||
            self->delivery_mode == KAJO_CAST_DELIVERY_REMOTE);
}

static gboolean
dispatch_load_source(KajoCastSession *self,
                     const KajoCastSource *src,
                     gint64 start_pos_usec,
                     int keep_audio_stream_idx,
                     int keep_sub_track_id,
                     const char *activate_ext_sub_path)
{
    if (!self || !src || self->conn_state != KAJO_CAST_CONN_READY || !self->transport_id)
        return FALSE;

    g_autoptr(GError) err = NULL;
    g_autofree char *media_url = NULL;
    g_autofree char *content_type = NULL;
    gboolean is_live = FALSE;
    double cast_start_sec = 0.0;
    KajoCastDeliveryMode mode = KAJO_CAST_DELIVERY_DIRECT;

    g_ptr_array_set_size(self->tracks, 0);
    self->active_audio_id = 0;
    self->active_audio_stream_idx = keep_audio_stream_idx;
    self->active_sub_id = keep_sub_track_id;
    self->base_offset_usec = 0;
    self->reported_pos_usec = 0;
    self->reported_at_mono = g_get_monotonic_time();
    self->duration_usec = 0;
    self->source_has_video = FALSE;
    self->reported_video_width = 0;
    self->reported_video_height = 0;
    stop_blackscreen_timer(self);
    g_clear_pointer(&self->delivery_reason, g_free);
    g_clear_pointer(&self->idle_reason, g_free);
    g_clear_pointer(&self->error_message, g_free);

    g_autoptr(GPtrArray) sub_tracks = g_ptr_array_new();
    g_autoptr(GPtrArray) sub_urls = g_ptr_array_new_with_free_func(g_free);

    if (src->kind == KAJO_CAST_SOURCE_REMOTE_URL) {
        mode = KAJO_CAST_DELIVERY_REMOTE;
        media_url = g_strdup(src->remote_url);
        content_type = g_strdup(src->content_type ? src->content_type : "video/mp4");
        cast_start_sec = MAX(0.0, (double)start_pos_usec / 1000000.0);
        self->reported_pos_usec = MAX(0, start_pos_usec);
    } else if (src->kind == KAJO_CAST_SOURCE_LIVE_STREAM) {
        if (!ensure_http_server(self, &err)) {
            set_error(self, err ? err->message : "Failed to start local cast HTTP server");
            emit_state(self, KAJO_CAST_DIRTY_ERROR);
            return FALSE;
        }
        mode = KAJO_CAST_DELIVERY_LIVE;
        is_live = TRUE;
        content_type = g_strdup(src->content_type ? src->content_type : "audio/flac");
        media_url = cast_server_set_stream(self->server, src->live_bs, content_type);
    } else if (src->kind == KAJO_CAST_SOURCE_LOCAL_FILE && src->file) {
        if (!ensure_http_server(self, &err)) {
            set_error(self, err ? err->message : "Failed to start local cast HTTP server");
            emit_state(self, KAJO_CAST_DIRTY_ERROR);
            return FALSE;
        }

        g_autofree char *local_path = g_file_get_path(src->file);
        KajoCastMediaInfo *info = NULL;
        if (local_path && self->has_provider && self->provider.probe_file) {
            info = self->provider.probe_file(local_path, src->ext_sub_files,
                                             &self->active_caps, &err,
                                             self->provider.user_data);
            g_clear_error(&err);
        }

        if (info) {
            mode = info->mode;
            self->source_has_video = info->has_video;
            self->delivery_reason = g_strdup(info->reason);
            content_type = g_strdup(src->content_type ? src->content_type : info->content_type);
            self->duration_usec = info->duration_usec;
            for (guint i = 0; i < info->tracks->len; i++) {
                KajoCastTrack *t = kajo_cast_track_copy(g_ptr_array_index(info->tracks, i));
                if (!t->is_sub) {
                    if (keep_audio_stream_idx >= 0 && t->stream_index == keep_audio_stream_idx)
                        self->active_audio_id = t->id;
                    else if (self->active_audio_id == 0 && (t->is_default || i == 0 ||
                             keep_audio_stream_idx < 0)) {
                        if (keep_audio_stream_idx < 0) {
                            self->active_audio_id = t->id;
                            self->active_audio_stream_idx = t->stream_index;
                        }
                    }
                }
                g_ptr_array_add(self->tracks, t);
            }
            kajo_cast_media_info_free(info);
        } else {
            mode = KAJO_CAST_DELIVERY_DIRECT;
            g_autofree char *guessed = NULL;
            g_autoptr(GFileInfo) fi = g_file_query_info(
                src->file, G_FILE_ATTRIBUTE_STANDARD_CONTENT_TYPE, G_FILE_QUERY_INFO_NONE, NULL, NULL);
            if (fi) {
                const char *gio_ct = g_file_info_get_content_type(fi);
                if (gio_ct)
                    guessed = g_content_type_get_mime_type(gio_ct);
            }
            content_type = g_strdup(src->content_type ? src->content_type
                                                      : (guessed ? guessed : "video/mp4"));
        }

        if (self->force_transcode_once) {
            self->force_transcode_once = FALSE;
            if (self->source_has_video && self->active_caps.allow_video) {
                mode = KAJO_CAST_DELIVERY_TRANSCODE;
                g_free(self->delivery_reason);
                self->delivery_reason = g_strdup("Auto-fallback H.264 Compat");
            }
        }

        if (mode == KAJO_CAST_DELIVERY_DIRECT) {
            media_url = cast_server_set_file(self->server, src->file, content_type);
            cast_start_sec = MAX(0.0, (double)start_pos_usec / 1000000.0);
            self->reported_pos_usec = MAX(0, start_pos_usec);
        } else if (local_path && self->has_provider && self->provider.start_stream) {
            gint64 req_start = MAX(0, start_pos_usec);
            KajoCastByteStream *bs = self->provider.start_stream(
                local_path, mode, self->active_audio_stream_idx, req_start,
                &self->active_caps, &err, self->provider.user_data);
            if (!bs) {
                set_error(self, err ? err->message : "Failed to start in-process media remux");
                emit_state(self, KAJO_CAST_DIRTY_ERROR);
                return FALSE;
            }
            g_free(content_type);
            content_type = g_strdup(self->active_caps.allow_video ? "video/mp4" : "audio/mp4");
            media_url = cast_server_set_stream(self->server, bs, content_type);
            kajo_cast_byte_stream_unref(bs);
            self->base_offset_usec = req_start;
            cast_start_sec = 0.0;
        } else {
            mode = KAJO_CAST_DELIVERY_DIRECT;
            media_url = cast_server_set_file(self->server, src->file, content_type);
            cast_start_sec = MAX(0.0, (double)start_pos_usec / 1000000.0);
            self->reported_pos_usec = MAX(0, start_pos_usec);
        }

        /* Extract & register text subtitle tracks as in-memory WebVTT with CORS. */
        if (local_path && self->has_provider && self->provider.extract_sub_vtt) {
            for (guint i = 0; i < self->tracks->len; i++) {
                KajoCastTrack *t = g_ptr_array_index(self->tracks, i);
                if (!t->is_sub)
                    continue;
                if (!t->vtt_bytes) {
                    t->vtt_bytes = self->provider.extract_sub_vtt(
                        local_path, t, NULL, self->provider.user_data);
                }
                if (t->vtt_bytes) {
                    char *url = cast_server_add_subtitle(self->server, t->id, t->vtt_bytes);
                    if (url) {
                        g_ptr_array_add(sub_tracks, t);
                        g_ptr_array_add(sub_urls, url);
                        if (activate_ext_sub_path && t->external &&
                            g_strcmp0(t->source_path, activate_ext_sub_path) == 0) {
                            keep_sub_track_id = t->id;
                            self->active_sub_id = t->id;
                        }
                    }
                }
            }
        }
    } else {
        set_error(self, "Unsupported Cast media source");
        emit_state(self, KAJO_CAST_DIRTY_ERROR);
        return FALSE;
    }

    if (!media_url) {
        set_error(self, "Failed to allocate media URL");
        emit_state(self, KAJO_CAST_DIRTY_ERROR);
        return FALSE;
    }

    g_free(self->content_type);
    self->content_type = g_steal_pointer(&content_type);
    self->delivery_mode = mode;
    self->player_state = KAJO_CAST_PLAYER_LOADING;
    self->media_session_id = 0;

    g_autofree const char **url_vec = NULL;
    if (sub_urls->len > 0) {
        url_vec = g_new0(const char *, sub_urls->len);
        for (guint i = 0; i < sub_urls->len; i++)
            url_vec[i] = g_ptr_array_index(sub_urls, i);
    }

    int req = castv2_channel_load(
        self->channel,
        self->transport_id,
        media_url,
        self->content_type,
        is_live,
        cast_start_sec,
        TRUE,
        src->title,
        src->subtitle,
        sub_tracks,
        url_vec,
        keep_sub_track_id);

    emit_state(self, KAJO_CAST_DIRTY_PLAYBACK | KAJO_CAST_DIRTY_TRACKS | KAJO_CAST_DIRTY_POSITION);
    return req > 0;
}

/* --- Castv2Channel Callbacks --- */

static void
on_ch_connected(const char *local_ip, const char *peer_ip, gpointer user_data)
{
    KajoCastSession *self = user_data;
    g_free(self->local_ip);
    g_free(self->peer_ip);
    self->local_ip = g_strdup(local_ip);
    self->peer_ip = g_strdup(peer_ip);

    self->conn_state = KAJO_CAST_CONN_LAUNCHING;
    castv2_channel_get_status(self->channel);
    castv2_channel_launch(self->channel, KAJO_CAST_DEFAULT_MEDIA_APP_ID);
    emit_state(self, KAJO_CAST_DIRTY_CONNECTION);
}

static void
on_ch_disconnected(const char *err_msg, gpointer user_data)
{
    KajoCastSession *self = user_data;
    stop_pos_timer(self);
    stop_blackscreen_timer(self);
    cast_server_stop(self->server);
    g_clear_pointer(&self->transport_id, g_free);
    g_clear_pointer(&self->app_session_id, g_free);
    self->media_session_id = 0;
    self->player_state = KAJO_CAST_PLAYER_IDLE;
    self->conn_state = err_msg ? KAJO_CAST_CONN_ERROR : KAJO_CAST_CONN_IDLE;
    if (err_msg)
        set_error(self, err_msg);
    emit_state(self, KAJO_CAST_DIRTY_CONNECTION | KAJO_CAST_DIRTY_PLAYBACK |
                     (err_msg ? KAJO_CAST_DIRTY_ERROR : KAJO_CAST_DIRTY_NONE));
}

static void
handle_receiver_status(KajoCastSession *self, JsonObject *obj)
{
    if (!json_object_has_member(obj, "status"))
        return;
    JsonObject *st = json_object_get_object_member(obj, "status");
    if (!st)
        return;

    KajoCastDirtyFlags dirty = KAJO_CAST_DIRTY_NONE;

    if (json_object_has_member(st, "volume")) {
        JsonObject *vol = json_object_get_object_member(st, "volume");
        if (vol) {
            if (json_object_has_member(vol, "level")) {
                double lvl = json_object_get_double_member(vol, "level");
                if (fabs(lvl - self->volume) > 0.001) {
                    self->volume = CLAMP(lvl, 0.0, 1.0);
                    dirty |= KAJO_CAST_DIRTY_VOLUME;
                }
            }
            if (json_object_has_member(vol, "muted")) {
                gboolean m = json_object_get_boolean_member(vol, "muted");
                if (m != self->muted) {
                    self->muted = m;
                    dirty |= KAJO_CAST_DIRTY_VOLUME;
                }
            }
        }
    }

    if (json_object_has_member(st, "applications")) {
        JsonArray *apps = json_object_get_array_member(st, "applications");
        guint n = apps ? json_array_get_length(apps) : 0;
        for (guint i = 0; i < n; i++) {
            JsonObject *app = json_array_get_object_element(apps, i);
            if (!app)
                continue;
            const char *app_id = json_object_get_string_member_with_default(app, "appId", "");
            if (g_strcmp0(app_id, KAJO_CAST_DEFAULT_MEDIA_APP_ID) != 0)
                continue;

            const char *tid = json_object_get_string_member_with_default(app, "transportId", NULL);
            const char *sid = json_object_get_string_member_with_default(app, "sessionId", NULL);
            if (tid && *tid && g_strcmp0(tid, self->transport_id) != 0) {
                g_free(self->transport_id);
                self->transport_id = g_strdup(tid);
                g_free(self->app_session_id);
                self->app_session_id = g_strdup(sid);

                castv2_channel_send_connect(self->channel, self->transport_id);
                self->conn_state = KAJO_CAST_CONN_READY;
                dirty |= KAJO_CAST_DIRTY_CONNECTION;

                if (self->has_pending_load && self->pending_source) {
                    KajoCastSource *src = g_steal_pointer(&self->pending_source);
                    gint64 start_pos = self->pending_start_usec;
                    self->has_pending_load = FALSE;
                    g_clear_pointer(&self->current_source, kajo_cast_source_free);
                    self->current_source = src;
                    dispatch_load_source(self, src, start_pos, -1, 0, NULL);
                    return;
                }
            }
            break;
        }
    }

    if (dirty != KAJO_CAST_DIRTY_NONE)
        emit_state(self, dirty);
}

static void
handle_media_status(KajoCastSession *self, JsonObject *obj)
{
    if (!json_object_has_member(obj, "status"))
        return;
    JsonArray *arr = json_object_get_array_member(obj, "status");
    if (!arr || json_array_get_length(arr) == 0)
        return;

    JsonObject *ms = json_array_get_object_element(arr, 0);
    if (!ms)
        return;

    KajoCastDirtyFlags dirty = KAJO_CAST_DIRTY_NONE;

    if (json_object_has_member(ms, "mediaSessionId"))
        self->media_session_id = json_object_get_int_member(ms, "mediaSessionId");

    if (json_object_has_member(ms, "currentTime")) {
        double ct = json_object_get_double_member(ms, "currentTime");
        self->reported_pos_usec = MAX(0, (gint64)(ct * 1000000.0));
        self->reported_at_mono = g_get_monotonic_time();
        dirty |= KAJO_CAST_DIRTY_POSITION;
    }

    if (json_object_has_member(ms, "media")) {
        JsonObject *media = json_object_get_object_member(ms, "media");
        if (media && json_object_has_member(media, "duration")) {
            double dur = json_object_get_double_member(media, "duration");
            if (dur > 0.0) {
                self->duration_usec = (gint64)(dur * 1000000.0);
                dirty |= KAJO_CAST_DIRTY_PLAYBACK;
            }
        }
    }

    if (json_object_has_member(ms, "videoInfo")) {
        JsonObject *vi = json_object_get_object_member(ms, "videoInfo");
        if (vi) {
            if (json_object_has_member(vi, "width"))
                self->reported_video_width = (int)json_object_get_int_member(vi, "width");
            if (json_object_has_member(vi, "height"))
                self->reported_video_height = (int)json_object_get_int_member(vi, "height");
            if (self->reported_video_width > 0)
                stop_blackscreen_timer(self);
        }
    }

    const char *ps = json_object_get_string_member_with_default(ms, "playerState", "");
    KajoCastPlayerState next = self->player_state;
    if (g_strcmp0(ps, "PLAYING") == 0)
        next = KAJO_CAST_PLAYER_PLAYING;
    else if (g_strcmp0(ps, "PAUSED") == 0)
        next = KAJO_CAST_PLAYER_PAUSED;
    else if (g_strcmp0(ps, "BUFFERING") == 0)
        next = KAJO_CAST_PLAYER_BUFFERING;
    else if (g_strcmp0(ps, "IDLE") == 0)
        next = KAJO_CAST_PLAYER_IDLE;

    if (next != self->player_state) {
        self->player_state = next;
        self->reported_at_mono = g_get_monotonic_time();
        sync_pos_timer(self);
        dirty |= KAJO_CAST_DIRTY_PLAYBACK;
    }

    sync_blackscreen_timer(self);

    if (next == KAJO_CAST_PLAYER_IDLE && json_object_has_member(ms, "idleReason")) {
        const char *reason = json_object_get_string_member(ms, "idleReason");
        char *copy = g_strdup(reason);
        g_free(self->idle_reason);
        self->idle_reason = copy;
        if (g_strcmp0(reason, "FINISHED") == 0)
            dirty |= KAJO_CAST_DIRTY_EOF;
        else if (g_strcmp0(reason, "ERROR") == 0) {
            if (trigger_compat_fallback(self))
                return;
            set_error(self, "Cast receiver reported playback error");
            dirty |= KAJO_CAST_DIRTY_ERROR;
        }
    }

    if (dirty != KAJO_CAST_DIRTY_NONE)
        emit_state(self, dirty);
}

static void
on_ch_message(const char *source_id G_GNUC_UNUSED,
              const char *ns,
              JsonObject *json,
              gpointer user_data)
{
    KajoCastSession *self = user_data;
    const char *type = json_object_get_string_member_with_default(json, "type", "");

    if (g_strcmp0(ns, KAJO_CAST_NS_RECEIVER) == 0) {
        if (g_strcmp0(type, "RECEIVER_STATUS") == 0) {
            handle_receiver_status(self, json);
        } else if (g_strcmp0(type, "LAUNCH_ERROR") == 0) {
            const char *reason = json_object_get_string_member_with_default(json, "reason", "unknown");
            g_autofree char *msg = g_strdup_printf("Cast launch error: %s", reason);
            set_error(self, msg);
            self->conn_state = KAJO_CAST_CONN_ERROR;
            emit_state(self, KAJO_CAST_DIRTY_CONNECTION | KAJO_CAST_DIRTY_ERROR);
        }
    } else if (g_strcmp0(ns, KAJO_CAST_NS_MEDIA) == 0) {
        if (g_strcmp0(type, "MEDIA_STATUS") == 0) {
            handle_media_status(self, json);
        } else if (g_strcmp0(type, "LOAD_FAILED") == 0 ||
                   g_strcmp0(type, "INVALID_REQUEST") == 0 ||
                   g_strcmp0(type, "LOAD_CANCELLED") == 0) {
            if (g_strcmp0(type, "LOAD_FAILED") == 0 && trigger_compat_fallback(self))
                return;
            stop_blackscreen_timer(self);
            g_autofree char *msg = g_strdup_printf("Cast media error: %s", type);
            set_error(self, msg);
            self->player_state = KAJO_CAST_PLAYER_IDLE;
            sync_pos_timer(self);
            emit_state(self, KAJO_CAST_DIRTY_PLAYBACK | KAJO_CAST_DIRTY_ERROR);
        }
    }
}

/* --- Public API --- */

KajoCastSession *
kajo_cast_session_new(KajoCastStateChangedFunc cb, gpointer user_data)
{
    KajoCastSession *self = g_new0(KajoCastSession, 1);
    self->cb = cb;
    self->user_data = user_data;
    self->tracks = g_ptr_array_new_with_free_func((GDestroyNotify)kajo_cast_track_free);
    self->active_audio_stream_idx = -1;
    self->volume = 1.0;
    self->blackscreen_timeout_ms = 3000;
    self->active_caps = kajo_cast_profile_caps_for_tier(KAJO_CAST_PROFILE_SMART_TV_STANDARD);

    Castv2ChannelCallbacks cbs = {
        .on_connected = on_ch_connected,
        .on_disconnected = on_ch_disconnected,
        .on_message = on_ch_message,
    };
    self->channel = castv2_channel_new(&cbs, self);
    self->server = cast_server_new();
    return self;
}

void
kajo_cast_session_detach(KajoCastSession *self)
{
    if (!self)
        return;
    self->detached = TRUE;
    self->cb = NULL;
    self->user_data = NULL;
    stop_pos_timer(self);
    stop_blackscreen_timer(self);
}

void
kajo_cast_session_free(KajoCastSession *self)
{
    if (!self)
        return;
    kajo_cast_session_detach(self);
    kajo_cast_session_disconnect(self, FALSE);
    if (self->has_provider && self->provider.destroy)
        self->provider.destroy(self->provider.user_data);
    g_clear_pointer(&self->channel, castv2_channel_free);
    g_clear_pointer(&self->server, cast_server_free);
    g_clear_pointer(&self->device, kajo_cast_device_free);
    g_clear_pointer(&self->local_ip, g_free);
    g_clear_pointer(&self->peer_ip, g_free);
    g_clear_pointer(&self->app_session_id, g_free);
    g_clear_pointer(&self->transport_id, g_free);
    g_clear_pointer(&self->current_source, kajo_cast_source_free);
    g_clear_pointer(&self->pending_source, kajo_cast_source_free);
    g_clear_pointer(&self->content_type, g_free);
    g_clear_pointer(&self->delivery_reason, g_free);
    g_clear_pointer(&self->status_notice, g_free);
    g_clear_pointer(&self->idle_reason, g_free);
    g_clear_pointer(&self->error_message, g_free);
    g_clear_pointer(&self->tracks, g_ptr_array_unref);
    g_free(self);
}

void
kajo_cast_session_set_media_provider(KajoCastSession *self,
                                     const KajoCastMediaProvider *provider)
{
    if (!self)
        return;
    if (self->has_provider && self->provider.destroy)
        self->provider.destroy(self->provider.user_data);
    if (provider) {
        self->provider = *provider;
        self->has_provider = TRUE;
    } else {
        memset(&self->provider, 0, sizeof(self->provider));
        self->has_provider = FALSE;
    }
}

void
kajo_cast_session_connect(KajoCastSession *self, const KajoCastDevice *device)
{
    g_return_if_fail(self != NULL && device != NULL && device->host != NULL);

    stop_pos_timer(self);
    stop_blackscreen_timer(self);
    cast_server_stop(self->server);
    g_clear_pointer(&self->device, kajo_cast_device_free);
    self->device = kajo_cast_device_copy(device);
    const char *store_id = (device->id && device->id[0]) ? device->id : device->host;
    self->profile_override = kajo_cast_profile_store_get(store_id);
    self->active_caps = kajo_cast_profile_resolve(self->device, self->profile_override);
    self->fallback_attempted = FALSE;
    self->force_transcode_once = FALSE;
    g_clear_pointer(&self->transport_id, g_free);
    g_clear_pointer(&self->app_session_id, g_free);
    g_clear_pointer(&self->status_notice, g_free);
    g_clear_pointer(&self->error_message, g_free);
    self->media_session_id = 0;
    self->player_state = KAJO_CAST_PLAYER_IDLE;
    self->conn_state = KAJO_CAST_CONN_CONNECTING;

    castv2_channel_connect(self->channel, device->host, device->port > 0 ? device->port : 8009);
    emit_state(self, KAJO_CAST_DIRTY_CONNECTION);
}

void
kajo_cast_session_disconnect(KajoCastSession *self, gboolean stop_remote)
{
    if (!self)
        return;

    stop_pos_timer(self);
    stop_blackscreen_timer(self);
    if (stop_remote && castv2_channel_is_connected(self->channel)) {
        if (self->transport_id)
            castv2_channel_media_cmd(self->channel, self->transport_id, "STOP",
                                     self->media_session_id, 0.0, FALSE);
        if (self->app_session_id)
            castv2_channel_stop_app(self->channel, self->app_session_id);
        castv2_channel_close_graceful(self->channel);
    } else {
        castv2_channel_disconnect(self->channel);
    }
    cast_server_stop(self->server);
    g_clear_pointer(&self->transport_id, g_free);
    g_clear_pointer(&self->app_session_id, g_free);
    g_clear_pointer(&self->pending_source, kajo_cast_source_free);
    self->has_pending_load = FALSE;
    self->media_session_id = 0;
    self->player_state = KAJO_CAST_PLAYER_IDLE;
    self->conn_state = KAJO_CAST_CONN_IDLE;
    emit_state(self, KAJO_CAST_DIRTY_CONNECTION | KAJO_CAST_DIRTY_PLAYBACK);
}

gboolean
kajo_cast_session_is_active(const KajoCastSession *self)
{
    return self && (self->conn_state == KAJO_CAST_CONN_CONNECTING ||
                    self->conn_state == KAJO_CAST_CONN_LAUNCHING ||
                    self->conn_state == KAJO_CAST_CONN_READY);
}

gboolean
kajo_cast_session_load(KajoCastSession *self,
                       const KajoCastSource *source,
                       gint64 start_pos_usec)
{
    g_return_val_if_fail(self != NULL && source != NULL, FALSE);

    if (self->conn_state == KAJO_CAST_CONN_READY && self->transport_id) {
        self->fallback_attempted = FALSE;
        self->force_transcode_once = FALSE;
        if (self->device)
            self->active_caps = kajo_cast_profile_resolve(self->device, self->profile_override);
        g_clear_pointer(&self->current_source, kajo_cast_source_free);
        self->current_source = kajo_cast_source_copy(source);
        self->has_pending_load = FALSE;
        g_clear_pointer(&self->pending_source, kajo_cast_source_free);
        return dispatch_load_source(self, self->current_source, start_pos_usec, -1, 0, NULL);
    }

    if (self->conn_state == KAJO_CAST_CONN_CONNECTING ||
        self->conn_state == KAJO_CAST_CONN_LAUNCHING) {
        g_clear_pointer(&self->pending_source, kajo_cast_source_free);
        self->pending_source = kajo_cast_source_copy(source);
        self->pending_start_usec = MAX(0, start_pos_usec);
        self->has_pending_load = TRUE;
        return TRUE;
    }

    return FALSE;
}

void
kajo_cast_session_set_playing(KajoCastSession *self, gboolean playing)
{
    if (!self || !self->transport_id || !castv2_channel_is_connected(self->channel))
        return;
    castv2_channel_media_cmd(self->channel, self->transport_id,
                             playing ? "PLAY" : "PAUSE",
                             self->media_session_id, 0.0, FALSE);
    self->reported_pos_usec = MAX(0, kajo_cast_session_get_position_usec(self) -
                                     self->base_offset_usec);
    self->reported_at_mono = g_get_monotonic_time();
    self->player_state = playing ? KAJO_CAST_PLAYER_PLAYING : KAJO_CAST_PLAYER_PAUSED;
    sync_pos_timer(self);
    emit_state(self, KAJO_CAST_DIRTY_PLAYBACK | KAJO_CAST_DIRTY_POSITION);
}

void
kajo_cast_session_seek_usec(KajoCastSession *self, gint64 target_usec)
{
    if (!self || !self->transport_id || !castv2_channel_is_connected(self->channel))
        return;

    gint64 clamped = MAX(0, target_usec);
    if (self->duration_usec > 0)
        clamped = MIN(clamped, self->duration_usec);

    if (self->delivery_mode == KAJO_CAST_DELIVERY_LIVE)
        return;

    if (is_direct_seekable(self)) {
        castv2_channel_media_cmd(self->channel, self->transport_id, "SEEK",
                                 self->media_session_id,
                                 (double)clamped / 1000000.0, TRUE);
        self->reported_pos_usec = clamped;
        self->reported_at_mono = g_get_monotonic_time();
        emit_state(self, KAJO_CAST_DIRTY_POSITION);
    } else if (self->current_source) {
        /* Piped remux/transcode: restart in-process FFmpeg worker at target offset. */
        dispatch_load_source(self, self->current_source, clamped,
                             self->active_audio_stream_idx, self->active_sub_id, NULL);
    }
}

void
kajo_cast_session_stop_media(KajoCastSession *self)
{
    if (!self)
        return;
    stop_pos_timer(self);
    stop_blackscreen_timer(self);
    cast_server_clear_media(self->server);
    if (self->transport_id && castv2_channel_is_connected(self->channel)) {
        castv2_channel_media_cmd(self->channel, self->transport_id, "STOP",
                                 self->media_session_id, 0.0, FALSE);
    }
    self->media_session_id = 0;
    self->player_state = KAJO_CAST_PLAYER_IDLE;
    emit_state(self, KAJO_CAST_DIRTY_PLAYBACK);
}

void
kajo_cast_session_set_volume(KajoCastSession *self, double volume_0_to_1)
{
    if (!self)
        return;
    self->volume = CLAMP(volume_0_to_1, 0.0, 1.0);
    if (castv2_channel_is_connected(self->channel))
        castv2_channel_set_volume(self->channel, self->volume, TRUE, FALSE, FALSE);
    emit_state(self, KAJO_CAST_DIRTY_VOLUME);
}

void
kajo_cast_session_set_muted(KajoCastSession *self, gboolean muted)
{
    if (!self)
        return;
    self->muted = muted;
    if (castv2_channel_is_connected(self->channel))
        castv2_channel_set_volume(self->channel, 0.0, FALSE, self->muted, TRUE);
    emit_state(self, KAJO_CAST_DIRTY_VOLUME);
}

void
kajo_cast_session_set_sub_track(KajoCastSession *self, int track_id)
{
    if (!self)
        return;
    self->active_sub_id = MAX(0, track_id);
    if (self->transport_id && castv2_channel_is_connected(self->channel)) {
        castv2_channel_edit_tracks(self->channel, self->transport_id,
                                   self->media_session_id, self->active_sub_id);
    }
    emit_state(self, KAJO_CAST_DIRTY_TRACKS);
}

gboolean
kajo_cast_session_add_external_sub(KajoCastSession *self, const char *path)
{
    if (!self || !path || !*path || !self->current_source)
        return FALSE;

    kajo_cast_source_add_ext_sub(self->current_source, path);
    if (self->conn_state == KAJO_CAST_CONN_READY && self->transport_id) {
        gint64 cur = kajo_cast_session_get_position_usec(self);
        dispatch_load_source(self, self->current_source, cur,
                             self->active_audio_stream_idx, 0, path);
    }
    return TRUE;
}

void
kajo_cast_session_set_audio_track(KajoCastSession *self, int track_id)
{
    if (!self || !self->current_source)
        return;

    int target_stream_idx = -1;
    for (guint i = 0; i < self->tracks->len; i++) {
        KajoCastTrack *t = g_ptr_array_index(self->tracks, i);
        if (!t->is_sub && t->id == track_id) {
            target_stream_idx = t->stream_index;
            break;
        }
    }
    if (target_stream_idx < 0)
        return;

    self->active_audio_id = track_id;
    self->active_audio_stream_idx = target_stream_idx;

    if (self->conn_state == KAJO_CAST_CONN_READY && self->transport_id) {
        gint64 cur = kajo_cast_session_get_position_usec(self);
        dispatch_load_source(self, self->current_source, cur,
                             target_stream_idx, self->active_sub_id, NULL);
    }
}

const KajoCastState *
kajo_cast_session_get_state(const KajoCastSession *self)
{
    if (!self)
        return NULL;
    sync_public_state((KajoCastSession *)self);
    return &self->public_state;
}

gint64
kajo_cast_session_get_position_usec(const KajoCastSession *self)
{
    if (!self)
        return 0;
    gint64 pos = self->base_offset_usec + self->reported_pos_usec;
    if (self->player_state == KAJO_CAST_PLAYER_PLAYING && self->reported_at_mono > 0) {
        gint64 elapsed = g_get_monotonic_time() - self->reported_at_mono;
        if (elapsed > 0)
            pos += elapsed;
    }
    if (self->duration_usec > 0 && pos > self->duration_usec)
        pos = self->duration_usec;
    return MAX(0, pos);
}

void
kajo_cast_session_set_profile_override(KajoCastSession *self,
                                       KajoCastProfileOverride override)
{
    if (!self)
        return;

    self->profile_override = override;
    self->fallback_attempted = FALSE;
    self->force_transcode_once = FALSE;

    if (self->device) {
        const char *store_id = (self->device->id && self->device->id[0])
            ? self->device->id : self->device->host;
        kajo_cast_profile_store_set(store_id, override);
        self->active_caps = kajo_cast_profile_resolve(self->device, override);
    }

    if (self->conn_state == KAJO_CAST_CONN_READY && self->transport_id && self->current_source) {
        gint64 cur = kajo_cast_session_get_position_usec(self);
        dispatch_load_source(self, self->current_source, cur,
                             self->active_audio_stream_idx, self->active_sub_id, NULL);
    } else {
        emit_state(self, KAJO_CAST_DIRTY_CONNECTION);
    }
}

void
kajo_cast_session_set_test_bind_loopback(KajoCastSession *self, gboolean enabled)
{
    if (self)
        self->test_bind_loopback = enabled;
}

void
kajo_cast_session_set_test_blackscreen_timeout_ms(KajoCastSession *self, guint ms)
{
    if (self)
        self->blackscreen_timeout_ms = ms;
}
