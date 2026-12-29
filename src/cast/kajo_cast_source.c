#include "kajo_cast_source.h"
#include <string.h>

const char *
kajo_cast_delivery_mode_label(KajoCastDeliveryMode mode)
{
    switch (mode) {
    case KAJO_CAST_DELIVERY_DIRECT:      return "DIRECT PLAY";
    case KAJO_CAST_DELIVERY_REMUX_AUDIO: return "AUDIO REMUX";
    case KAJO_CAST_DELIVERY_TRANSCODE:   return "TRANSCODE";
    case KAJO_CAST_DELIVERY_REMOTE:      return "REMOTE URL";
    case KAJO_CAST_DELIVERY_LIVE:        return "LIVE STREAM";
    }
    return "UNKNOWN";
}

KajoCastTrack *
kajo_cast_track_new(void)
{
    KajoCastTrack *t = g_new0(KajoCastTrack, 1);
    t->stream_index = -1;
    return t;
}

KajoCastTrack *
kajo_cast_track_copy(const KajoCastTrack *src)
{
    if (!src)
        return NULL;
    KajoCastTrack *t = g_new0(KajoCastTrack, 1);
    t->id = src->id;
    t->stream_index = src->stream_index;
    t->is_sub = src->is_sub;
    t->external = src->external;
    t->is_default = src->is_default;
    t->label = g_strdup(src->label);
    t->lang = g_strdup(src->lang);
    t->codec = g_strdup(src->codec);
    t->source_path = g_strdup(src->source_path);
    t->channels = src->channels;
    t->sample_rate = src->sample_rate;
    if (src->vtt_bytes)
        t->vtt_bytes = g_bytes_ref(src->vtt_bytes);
    return t;
}

void
kajo_cast_track_free(KajoCastTrack *track)
{
    if (!track)
        return;
    g_free(track->label);
    g_free(track->lang);
    g_free(track->codec);
    g_free(track->source_path);
    g_clear_pointer(&track->vtt_bytes, g_bytes_unref);
    g_free(track);
}

KajoCastMediaInfo *
kajo_cast_media_info_new(void)
{
    KajoCastMediaInfo *info = g_new0(KajoCastMediaInfo, 1);
    info->tracks = g_ptr_array_new_with_free_func((GDestroyNotify)kajo_cast_track_free);
    return info;
}

void
kajo_cast_media_info_free(KajoCastMediaInfo *info)
{
    if (!info)
        return;
    g_free(info->content_type);
    g_free(info->video_codec);
    g_free(info->audio_codec);
    g_free(info->reason);
    g_clear_pointer(&info->tracks, g_ptr_array_unref);
    g_free(info);
}

/* --- KajoCastByteStream --- */

struct _KajoCastByteStream {
    gatomicrefcount ref_count;
    GMutex lock;
    GCond cond_not_full;
    GQueue queue;          /* GBytes* */
    gsize queued_bytes;
    gsize max_queue_bytes;
    gboolean eof;
    gboolean cancelled;
    char *error_msg;

    GMainContext *wake_ctx;
    KajoCastStreamWakeFunc wake_cb;
    gpointer wake_data;
    GDestroyNotify wake_notify;
    gboolean wake_pending;
};

typedef struct {
    KajoCastByteStream *bs;
} WakeCall;

static gboolean
dispatch_wake_cb(gpointer data)
{
    WakeCall *wc = data;
    KajoCastByteStream *bs = wc->bs;
    KajoCastStreamWakeFunc cb = NULL;
    gpointer udata = NULL;

    g_mutex_lock(&bs->lock);
    bs->wake_pending = FALSE;
    if (!bs->cancelled && bs->wake_cb) {
        cb = bs->wake_cb;
        udata = bs->wake_data;
    }
    g_mutex_unlock(&bs->lock);

    if (cb)
        cb(udata);

    return G_SOURCE_REMOVE;
}

static void
wake_call_free(gpointer data)
{
    WakeCall *wc = data;
    kajo_cast_byte_stream_unref(wc->bs);
    g_free(wc);
}

static void
schedule_wake_locked(KajoCastByteStream *bs)
{
    if (!bs->wake_cb || !bs->wake_ctx || bs->wake_pending)
        return;
    bs->wake_pending = TRUE;
    WakeCall *wc = g_new0(WakeCall, 1);
    wc->bs = kajo_cast_byte_stream_ref(bs);
    g_main_context_invoke_full(bs->wake_ctx, G_PRIORITY_DEFAULT, dispatch_wake_cb, wc, wake_call_free);
}

KajoCastByteStream *
kajo_cast_byte_stream_new(gsize max_queue_bytes)
{
    KajoCastByteStream *bs = g_new0(KajoCastByteStream, 1);
    g_atomic_ref_count_init(&bs->ref_count);
    g_mutex_init(&bs->lock);
    g_cond_init(&bs->cond_not_full);
    g_queue_init(&bs->queue);
    bs->max_queue_bytes = max_queue_bytes > 0 ? max_queue_bytes : (1024 * 1024);
    return bs;
}

KajoCastByteStream *
kajo_cast_byte_stream_ref(KajoCastByteStream *bs)
{
    if (bs)
        g_atomic_ref_count_inc(&bs->ref_count);
    return bs;
}

void
kajo_cast_byte_stream_unref(KajoCastByteStream *bs)
{
    if (!bs)
        return;
    if (!g_atomic_ref_count_dec(&bs->ref_count))
        return;

    g_mutex_lock(&bs->lock);
    GBytes *chunk;
    while ((chunk = g_queue_pop_head(&bs->queue)) != NULL)
        g_bytes_unref(chunk);
    g_clear_pointer(&bs->error_msg, g_free);
    GDestroyNotify notify = bs->wake_notify;
    gpointer udata = bs->wake_data;
    GMainContext *ctx = bs->wake_ctx;
    bs->wake_notify = NULL;
    bs->wake_data = NULL;
    bs->wake_cb = NULL;
    bs->wake_ctx = NULL;
    g_mutex_unlock(&bs->lock);

    if (notify)
        notify(udata);
    if (ctx)
        g_main_context_unref(ctx);
    g_cond_clear(&bs->cond_not_full);
    g_mutex_clear(&bs->lock);
    g_free(bs);
}

void
kajo_cast_byte_stream_set_wake_cb(KajoCastByteStream *bs,
                                  GMainContext *ctx,
                                  KajoCastStreamWakeFunc cb,
                                  gpointer user_data,
                                  GDestroyNotify notify)
{
    if (!bs)
        return;

    g_mutex_lock(&bs->lock);
    GDestroyNotify old_notify = bs->wake_notify;
    gpointer old_data = bs->wake_data;
    GMainContext *old_ctx = bs->wake_ctx;

    bs->wake_cb = cb;
    bs->wake_data = user_data;
    bs->wake_notify = notify;
    bs->wake_ctx = ctx ? g_main_context_ref(ctx)
                       : (cb ? g_main_context_ref_thread_default() : NULL);
    bs->wake_pending = FALSE;
    gboolean should_wake = (cb != NULL && (bs->queued_bytes > 0 || bs->eof));
    if (should_wake)
        schedule_wake_locked(bs);
    g_mutex_unlock(&bs->lock);

    if (old_notify)
        old_notify(old_data);
    if (old_ctx)
        g_main_context_unref(old_ctx);
}

gboolean
kajo_cast_byte_stream_push(KajoCastByteStream *bs, GBytes *chunk)
{
    if (!bs || !chunk)
        return FALSE;

    gsize len = g_bytes_get_size(chunk);
    if (len == 0)
        return TRUE;

    g_mutex_lock(&bs->lock);
    while (!bs->cancelled && !bs->eof &&
           bs->queued_bytes >= bs->max_queue_bytes &&
           !g_queue_is_empty(&bs->queue)) {
        g_cond_wait(&bs->cond_not_full, &bs->lock);
    }

    if (bs->cancelled || bs->eof) {
        g_mutex_unlock(&bs->lock);
        return FALSE;
    }

    g_queue_push_tail(&bs->queue, g_bytes_ref(chunk));
    bs->queued_bytes += len;
    schedule_wake_locked(bs);
    g_mutex_unlock(&bs->lock);
    return TRUE;
}

void
kajo_cast_byte_stream_finish(KajoCastByteStream *bs, const char *error_msg)
{
    if (!bs)
        return;

    g_mutex_lock(&bs->lock);
    if (!bs->eof) {
        bs->eof = TRUE;
        if (error_msg && !bs->error_msg)
            bs->error_msg = g_strdup(error_msg);
        schedule_wake_locked(bs);
    }
    g_cond_broadcast(&bs->cond_not_full);
    g_mutex_unlock(&bs->lock);
}

void
kajo_cast_byte_stream_cancel(KajoCastByteStream *bs)
{
    if (!bs)
        return;

    g_mutex_lock(&bs->lock);
    bs->cancelled = TRUE;
    bs->eof = TRUE;
    GBytes *chunk;
    while ((chunk = g_queue_pop_head(&bs->queue)) != NULL)
        g_bytes_unref(chunk);
    bs->queued_bytes = 0;
    g_cond_broadcast(&bs->cond_not_full);
    g_mutex_unlock(&bs->lock);
}

gboolean
kajo_cast_byte_stream_is_cancelled(KajoCastByteStream *bs)
{
    if (!bs)
        return TRUE;
    g_mutex_lock(&bs->lock);
    gboolean c = bs->cancelled;
    g_mutex_unlock(&bs->lock);
    return c;
}

gboolean
kajo_cast_byte_stream_try_pop(KajoCastByteStream *bs,
                              GBytes **out_chunk,
                              gboolean *out_eof,
                              char **out_error)
{
    if (out_chunk) *out_chunk = NULL;
    if (out_eof)   *out_eof = FALSE;
    if (out_error) *out_error = NULL;
    if (!bs) {
        if (out_eof) *out_eof = TRUE;
        return FALSE;
    }

    g_mutex_lock(&bs->lock);
    GBytes *chunk = g_queue_pop_head(&bs->queue);
    if (chunk) {
        bs->queued_bytes -= MIN(bs->queued_bytes, g_bytes_get_size(chunk));
        if (bs->queued_bytes < bs->max_queue_bytes)
            g_cond_signal(&bs->cond_not_full);
        g_mutex_unlock(&bs->lock);
        if (out_chunk)
            *out_chunk = chunk;
        else
            g_bytes_unref(chunk);
        return TRUE;
    }

    if (bs->eof) {
        if (out_eof) *out_eof = TRUE;
        if (out_error && bs->error_msg)
            *out_error = g_strdup(bs->error_msg);
    }
    g_mutex_unlock(&bs->lock);
    return FALSE;
}

/* --- KajoCastSource --- */

KajoCastSource *
kajo_cast_source_new_local_file(GFile *file, const char *title, const char *subtitle)
{
    g_return_val_if_fail(G_IS_FILE(file), NULL);
    KajoCastSource *s = g_new0(KajoCastSource, 1);
    s->kind = KAJO_CAST_SOURCE_LOCAL_FILE;
    s->file = g_object_ref(file);
    s->title = g_strdup(title);
    s->subtitle = g_strdup(subtitle);
    s->ext_sub_files = g_ptr_array_new_with_free_func(g_free);
    return s;
}

KajoCastSource *
kajo_cast_source_new_remote_url(const char *url,
                                const char *content_type,
                                const char *title,
                                const char *subtitle)
{
    g_return_val_if_fail(url != NULL && *url != '\0', NULL);
    KajoCastSource *s = g_new0(KajoCastSource, 1);
    s->kind = KAJO_CAST_SOURCE_REMOTE_URL;
    s->remote_url = g_strdup(url);
    s->content_type = g_strdup(content_type);
    s->title = g_strdup(title);
    s->subtitle = g_strdup(subtitle);
    s->ext_sub_files = g_ptr_array_new_with_free_func(g_free);
    return s;
}

KajoCastSource *
kajo_cast_source_new_live_stream(KajoCastByteStream *stream,
                                 const char *content_type,
                                 const char *title,
                                 const char *subtitle)
{
    g_return_val_if_fail(stream != NULL, NULL);
    KajoCastSource *s = g_new0(KajoCastSource, 1);
    s->kind = KAJO_CAST_SOURCE_LIVE_STREAM;
    s->live_bs = kajo_cast_byte_stream_ref(stream);
    s->content_type = g_strdup(content_type);
    s->title = g_strdup(title);
    s->subtitle = g_strdup(subtitle);
    s->ext_sub_files = g_ptr_array_new_with_free_func(g_free);
    return s;
}

void
kajo_cast_source_add_ext_sub(KajoCastSource *src, const char *path)
{
    if (!src || !path || !*path)
        return;
    if (!src->ext_sub_files)
        src->ext_sub_files = g_ptr_array_new_with_free_func(g_free);
    for (guint i = 0; i < src->ext_sub_files->len; i++) {
        if (g_strcmp0(g_ptr_array_index(src->ext_sub_files, i), path) == 0)
            return;
    }
    g_ptr_array_add(src->ext_sub_files, g_strdup(path));
}

KajoCastSource *
kajo_cast_source_copy(const KajoCastSource *src)
{
    if (!src)
        return NULL;
    KajoCastSource *c = g_new0(KajoCastSource, 1);
    c->kind = src->kind;
    if (src->file)
        c->file = g_object_ref(src->file);
    c->remote_url = g_strdup(src->remote_url);
    if (src->live_bs)
        c->live_bs = kajo_cast_byte_stream_ref(src->live_bs);
    c->content_type = g_strdup(src->content_type);
    c->title = g_strdup(src->title);
    c->subtitle = g_strdup(src->subtitle);
    c->ext_sub_files = g_ptr_array_new_with_free_func(g_free);
    if (src->ext_sub_files) {
        for (guint i = 0; i < src->ext_sub_files->len; i++)
            g_ptr_array_add(c->ext_sub_files, g_strdup(g_ptr_array_index(src->ext_sub_files, i)));
    }
    return c;
}

void
kajo_cast_source_free(KajoCastSource *src)
{
    if (!src)
        return;
    g_clear_object(&src->file);
    g_free(src->remote_url);
    g_clear_pointer(&src->live_bs, kajo_cast_byte_stream_unref);
    g_free(src->content_type);
    g_free(src->title);
    g_free(src->subtitle);
    g_clear_pointer(&src->ext_sub_files, g_ptr_array_unref);
    g_free(src);
}
