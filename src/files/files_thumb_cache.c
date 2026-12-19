#include "files_thumb_cache.h"
#include "../common/alive_token.h"
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <string.h>

typedef struct {
    char       *key;
    GdkTexture *texture;
    gsize       bytes;
    GList       lru_link; /* intrusive node in KajoFilesThumbCache.lru */
} ThumbCacheEntry;

typedef struct _ThumbInflightJob ThumbInflightJob;

typedef struct {
    KajoFilesThumbCache   *cache;
    ThumbInflightJob      *job;
    KajoFilesThumbCallback callback;
    gpointer               user_data;
    GDestroyNotify         destroy_notify;
    GCancellable          *caller_cancel;
    gulong                 cancel_handler_id;
} ThumbWaiter;

struct _ThumbInflightJob {
    KajoAliveToken *cache_alive;
    char           *key;
    GFile          *file;
    int             target_px;
    GCancellable   *job_cancel;
    GPtrArray      *waiters; /* ThumbWaiter* (manual lifetime management) */
    gboolean        started;
    gboolean        in_inflight_map;
    GList           queue_link; /* intrusive node in KajoFilesThumbCache.pending_queue */
};

struct _KajoFilesThumbCache {
    KajoAliveToken *alive;
    gsize           max_bytes;
    gsize           current_bytes;
    guint           max_workers;
    guint           active_workers;
    guint64         decode_count;

    GHashTable     *entries;       /* char *key -> ThumbCacheEntry* */
    GQueue          lru;           /* head = MRU, tail = LRU */
    GHashTable     *inflight;      /* char *key -> ThumbInflightJob* */
    GQueue          pending_queue; /* FIFO of unstarted ThumbInflightJob* */
};

/* ─── Public Utility Helpers ─── */

int
kajo_files_thumb_target_px_for_scale(int scale_factor)
{
    int scale = (scale_factor > 0) ? scale_factor : 1;
    int target = KAJO_FILES_THUMB_LOGICAL_PX * scale;
    return CLAMP(target, KAJO_FILES_THUMB_LOGICAL_PX, KAJO_FILES_THUMB_MAX_PX);
}

gboolean
kajo_files_thumb_should_load(GFile      *file,
                             const char *content_type,
                             guint64     file_size,
                             gboolean    is_dir,
                             gboolean    is_mountable)
{
    if (!file || !content_type || is_dir || is_mountable || file_size == 0)
        return FALSE;
    if (!g_str_has_prefix(content_type, "image/"))
        return FALSE;
    if (g_file_has_uri_scheme(file, "archive") ||
        g_file_has_uri_scheme(file, "network"))
        return FALSE;

    guint64 max_bytes = g_file_is_native(file)
        ? KAJO_FILES_THUMB_MAX_LOCAL_BYTES
        : KAJO_FILES_THUMB_MAX_REMOTE_BYTES;
    return file_size <= max_bytes;
}

gsize
kajo_files_thumb_texture_bytes(GdkTexture *texture)
{
    if (!texture)
        return 0;
    int w = gdk_texture_get_width(texture);
    int h = gdk_texture_get_height(texture);
    if (w <= 0 || h <= 0)
        return 0;
    return (gsize)w * (gsize)h * 4u;
}

char *
kajo_files_thumb_cache_make_key(const char *uri,
                                gint64      mtime_sec,
                                guint64     file_size,
                                int         target_px)
{
    if (!uri || uri[0] == '\0' || target_px <= 0)
        return NULL;
    return g_strdup_printf("%s|%" G_GINT64_FORMAT "|%" G_GUINT64_FORMAT "|%d",
                           uri, mtime_sec, file_size, target_px);
}

/* ─── Internal Cache Entry & Waiter Helpers ─── */

static void
thumb_cache_entry_free(ThumbCacheEntry *entry)
{
    if (!entry)
        return;
    g_clear_object(&entry->texture);
    g_free(entry->key);
    g_free(entry);
}

static void
thumb_waiter_free(ThumbWaiter *waiter, gboolean disconnect_cancel)
{
    if (!waiter)
        return;
    if (disconnect_cancel && waiter->caller_cancel && waiter->cancel_handler_id != 0) {
        gulong id = waiter->cancel_handler_id;
        waiter->cancel_handler_id = 0;
        g_cancellable_disconnect(waiter->caller_cancel, id);
    }
    if (waiter->destroy_notify) {
        GDestroyNotify notify = waiter->destroy_notify;
        gpointer ud = waiter->user_data;
        waiter->destroy_notify = NULL;
        waiter->user_data = NULL;
        notify(ud);
    }
    g_clear_object(&waiter->caller_cancel);
    g_free(waiter);
}

static void
thumb_job_free(gpointer data)
{
    ThumbInflightJob *job = data;
    if (!job)
        return;
    if (job->waiters) {
        for (guint i = 0; i < job->waiters->len; i++) {
            ThumbWaiter *w = g_ptr_array_index(job->waiters, i);
            thumb_waiter_free(w, TRUE);
        }
        g_ptr_array_unref(job->waiters);
        job->waiters = NULL;
    }
    g_clear_pointer(&job->cache_alive, kajo_alive_token_unref);
    g_clear_object(&job->job_cancel);
    g_clear_object(&job->file);
    g_free(job->key);
    g_free(job);
}

static void
thumb_cache_evict_lru_one(KajoFilesThumbCache *cache)
{
    GList *tail = g_queue_pop_tail_link(&cache->lru);
    if (!tail)
        return;
    ThumbCacheEntry *victim = tail->data;
    g_hash_table_remove(cache->entries, victim->key);
    if (cache->current_bytes >= victim->bytes)
        cache->current_bytes -= victim->bytes;
    else
        cache->current_bytes = 0;
    thumb_cache_entry_free(victim);
}

static gboolean
thumb_cache_insert_by_key(KajoFilesThumbCache *cache,
                          const char          *key,
                          GdkTexture          *texture)
{
    if (!cache || !key || !texture)
        return FALSE;

    gsize entry_bytes = kajo_files_thumb_texture_bytes(texture);
    if (entry_bytes == 0 || entry_bytes > cache->max_bytes)
        return FALSE;

    ThumbCacheEntry *existing = g_hash_table_lookup(cache->entries, key);
    if (existing) {
        if (cache->current_bytes >= existing->bytes)
            cache->current_bytes -= existing->bytes;
        else
            cache->current_bytes = 0;
        g_set_object(&existing->texture, texture);
        existing->bytes = entry_bytes;
        g_queue_unlink(&cache->lru, &existing->lru_link);
        while (cache->current_bytes + entry_bytes > cache->max_bytes && cache->lru.tail != NULL)
            thumb_cache_evict_lru_one(cache);
        g_queue_push_head_link(&cache->lru, &existing->lru_link);
        cache->current_bytes += entry_bytes;
        return TRUE;
    }

    while (cache->current_bytes + entry_bytes > cache->max_bytes && cache->lru.tail != NULL)
        thumb_cache_evict_lru_one(cache);

    ThumbCacheEntry *entry = g_new0(ThumbCacheEntry, 1);
    entry->key = g_strdup(key);
    entry->texture = g_object_ref(texture);
    entry->bytes = entry_bytes;
    entry->lru_link.data = entry;

    g_hash_table_insert(cache->entries, entry->key, entry);
    g_queue_push_head_link(&cache->lru, &entry->lru_link);
    cache->current_bytes += entry_bytes;
    return TRUE;
}

static GdkTexture *
thumb_cache_lookup_by_key(KajoFilesThumbCache *cache, const char *key)
{
    if (!cache || !key)
        return NULL;
    ThumbCacheEntry *entry = g_hash_table_lookup(cache->entries, key);
    if (!entry)
        return NULL;
    g_queue_unlink(&cache->lru, &entry->lru_link);
    g_queue_push_head_link(&cache->lru, &entry->lru_link);
    return g_object_ref(entry->texture);
}

/* ─── GIO Stream Scaled Decode Worker ─── */

static GdkTexture *
pixbuf_to_memory_texture(GdkPixbuf *pixbuf)
{
    if (!pixbuf)
        return NULL;
    if (gdk_pixbuf_get_colorspace(pixbuf) != GDK_COLORSPACE_RGB ||
        gdk_pixbuf_get_bits_per_sample(pixbuf) != 8)
        return NULL;

    int w = gdk_pixbuf_get_width(pixbuf);
    int h = gdk_pixbuf_get_height(pixbuf);
    int stride = gdk_pixbuf_get_rowstride(pixbuf);
    if (w <= 0 || h <= 0 || stride <= 0)
        return NULL;

    GdkMemoryFormat fmt = gdk_pixbuf_get_has_alpha(pixbuf)
        ? GDK_MEMORY_R8G8B8A8
        : GDK_MEMORY_R8G8B8;

    const guchar *pixels = gdk_pixbuf_read_pixels(pixbuf);
    gsize byte_len = gdk_pixbuf_get_byte_length(pixbuf);
    g_autoptr(GBytes) bytes = g_bytes_new(pixels, byte_len);
    return gdk_memory_texture_new(w, h, fmt, bytes, (gsize)stride);
}

static void
thumb_decode_thread_cb(GTask        *task,
                       gpointer      source_object,
                       gpointer      task_data,
                       GCancellable *cancellable)
{
    GFile *file = G_FILE(source_object);
    const ThumbInflightJob *job = task_data;
    int target_px = job ? job->target_px : KAJO_FILES_THUMB_LOGICAL_PX;
    GError *error = NULL;

    if (g_cancellable_set_error_if_cancelled(cancellable, &error)) {
        g_task_return_error(task, error);
        return;
    }

    g_autoptr(GFileInputStream) stream = g_file_read(file, cancellable, &error);
    if (!stream) {
        g_task_return_error(task, error ? error :
            g_error_new_literal(G_IO_ERROR, G_IO_ERROR_FAILED, "Failed to open thumbnail stream"));
        return;
    }

    g_autoptr(GdkPixbuf) pixbuf = gdk_pixbuf_new_from_stream_at_scale(
        G_INPUT_STREAM(stream),
        target_px,
        target_px,
        TRUE,
        cancellable,
        &error
    );
    g_input_stream_close(G_INPUT_STREAM(stream), NULL, NULL);

    if (!pixbuf) {
        g_task_return_error(task, error ? error :
            g_error_new_literal(G_IO_ERROR, G_IO_ERROR_FAILED, "Failed to decode thumbnail stream"));
        return;
    }

    if (g_cancellable_set_error_if_cancelled(cancellable, &error)) {
        g_task_return_error(task, error);
        return;
    }

    g_autoptr(GdkPixbuf) oriented = gdk_pixbuf_apply_embedded_orientation(pixbuf);
    GdkTexture *tex = pixbuf_to_memory_texture(oriented ? oriented : pixbuf);
    if (!tex) {
        g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_FAILED,
                                "Unsupported thumbnail pixbuf format");
        return;
    }

    if (g_cancellable_set_error_if_cancelled(cancellable, &error)) {
        g_object_unref(tex);
        g_task_return_error(task, error);
        return;
    }

    g_task_return_pointer(task, tex, g_object_unref);
}

static void thumb_cache_dispatch_pending(KajoFilesThumbCache *cache);

static void
on_thumb_task_ready(GObject      *source G_GNUC_UNUSED,
                    GAsyncResult *res,
                    gpointer      user_data G_GNUC_UNUSED)
{
    GTask *task = G_TASK(res);
    ThumbInflightJob *job = g_task_get_task_data(task);
    g_autoptr(GError) error = NULL;
    g_autoptr(GdkTexture) tex = g_task_propagate_pointer(task, &error);

    if (!job)
        return;

    g_autoptr(KajoAliveToken) cache_tok = kajo_alive_token_ref(job->cache_alive);
    KajoFilesThumbCache *cache = kajo_alive_token_get(cache_tok);
    if (!cache)
        return;

    if (cache->active_workers > 0)
        cache->active_workers--;

    if (job->in_inflight_map) {
        g_hash_table_remove(cache->inflight, job->key);
        job->in_inflight_map = FALSE;
    }

    if (tex && !error)
        thumb_cache_insert_by_key(cache, job->key, tex);

    /* Take ownership of the waiter list before invoking user callbacks so re-entrant
     * calls into the cache (or cache destruction) cannot mutate our iteration state. */
    GPtrArray *waiters = job->waiters;
    job->waiters = NULL;

    if (waiters) {
        for (guint i = 0; i < waiters->len; i++) {
            ThumbWaiter *w = g_ptr_array_index(waiters, i);
            w->job = NULL;
            if (w->caller_cancel && w->cancel_handler_id != 0) {
                gulong id = w->cancel_handler_id;
                w->cancel_handler_id = 0;
                g_cancellable_disconnect(w->caller_cancel, id);
            }
            if (w->callback) {
                if (w->caller_cancel && g_cancellable_is_cancelled(w->caller_cancel)) {
                    g_autoptr(GError) cancel_err = g_error_new_literal(
                        G_IO_ERROR, G_IO_ERROR_CANCELLED, "Operation was cancelled");
                    w->callback(NULL, cancel_err, w->user_data);
                } else {
                    w->callback(tex, error, w->user_data);
                }
            }
            thumb_waiter_free(w, FALSE);
        }
        g_ptr_array_unref(waiters);
    }

    /* Re-check cache liveness in case a waiter callback freed the cache. */
    cache = kajo_alive_token_get(cache_tok);
    if (cache)
        thumb_cache_dispatch_pending(cache);
}

static void
thumb_cache_dispatch_pending(KajoFilesThumbCache *cache)
{
    if (!cache)
        return;

    while (cache->active_workers < cache->max_workers && cache->pending_queue.head != NULL) {
        GList *link = g_queue_pop_head_link(&cache->pending_queue);
        ThumbInflightJob *job = link->data;
        job->started = TRUE;
        cache->active_workers++;
        cache->decode_count++;

        /* GTask takes ownership of `job` once started so teardown can never UAF it. */
        g_autoptr(GTask) task = g_task_new(job->file, job->job_cancel, on_thumb_task_ready, NULL);
        g_task_set_task_data(task, job, thumb_job_free);
        g_task_run_in_thread(task, thumb_decode_thread_cb);
    }
}

static void
on_waiter_cancelled(GCancellable *cancellable G_GNUC_UNUSED, gpointer user_data)
{
    ThumbWaiter *waiter = user_data;
    if (!waiter)
        return;

    /* Inside the "cancelled" signal handler: never call g_cancellable_disconnect(). */
    waiter->cancel_handler_id = 0;

    KajoFilesThumbCache *cache = waiter->cache;
    ThumbInflightJob *job = waiter->job;
    waiter->job = NULL;

    if (job && job->waiters) {
        g_ptr_array_remove(job->waiters, waiter);
        if (job->waiters->len == 0) {
            if (cache && job->in_inflight_map) {
                g_hash_table_remove(cache->inflight, job->key);
                job->in_inflight_map = FALSE;
            }
            if (!job->started) {
                if (cache)
                    g_queue_unlink(&cache->pending_queue, &job->queue_link);
                thumb_job_free(job);
            } else if (job->job_cancel) {
                g_cancellable_cancel(job->job_cancel);
            }
        }
    }

    if (waiter->callback) {
        g_autoptr(GError) cancel_err = g_error_new_literal(
            G_IO_ERROR, G_IO_ERROR_CANCELLED, "Operation was cancelled");
        waiter->callback(NULL, cancel_err, waiter->user_data);
    }
    thumb_waiter_free(waiter, FALSE);
}

/* ─── Public Cache Lifecycle & API ─── */

KajoFilesThumbCache *
kajo_files_thumb_cache_new(gsize max_bytes, guint max_workers)
{
    KajoFilesThumbCache *cache = g_new0(KajoFilesThumbCache, 1);
    cache->alive = kajo_alive_token_new(cache);
    cache->max_bytes = (max_bytes > 0) ? max_bytes : KAJO_FILES_THUMB_DEFAULT_BUDGET_BYTES;
    cache->max_workers = (max_workers > 0) ? max_workers : KAJO_FILES_THUMB_DEFAULT_MAX_WORKERS;
    cache->entries = g_hash_table_new(g_str_hash, g_str_equal);
    cache->inflight = g_hash_table_new(g_str_hash, g_str_equal);
    g_queue_init(&cache->lru);
    g_queue_init(&cache->pending_queue);
    return cache;
}

void
kajo_files_thumb_cache_clear(KajoFilesThumbCache *cache)
{
    if (!cache)
        return;

    while (cache->lru.tail != NULL)
        thumb_cache_evict_lru_one(cache);
    g_hash_table_remove_all(cache->entries);
    cache->current_bytes = 0;
}

void
kajo_files_thumb_cache_free(KajoFilesThumbCache *cache)
{
    if (!cache)
        return;

    kajo_alive_token_invalidate(cache->alive);

    /* Drop all unstarted queued jobs. */
    while (cache->pending_queue.head != NULL) {
        GList *link = g_queue_pop_head_link(&cache->pending_queue);
        ThumbInflightJob *job = link->data;
        if (job->in_inflight_map) {
            g_hash_table_remove(cache->inflight, job->key);
            job->in_inflight_map = FALSE;
        }
        thumb_job_free(job);
    }

    /* Cancel all remaining running jobs; GTask owns the ThumbInflightJob structs
     * and will free them when their worker threads wind down. Detach waiters now
     * so caller cancellables and user_data destroy notifies run deterministically. */
    GHashTableIter iter;
    gpointer k, v;
    g_hash_table_iter_init(&iter, cache->inflight);
    while (g_hash_table_iter_next(&iter, &k, &v)) {
        ThumbInflightJob *job = v;
        job->in_inflight_map = FALSE;
        if (job->waiters) {
            for (guint i = 0; i < job->waiters->len; i++) {
                ThumbWaiter *w = g_ptr_array_index(job->waiters, i);
                w->job = NULL;
                w->cache = NULL;
                thumb_waiter_free(w, TRUE);
            }
            g_ptr_array_set_size(job->waiters, 0);
        }
        if (job->job_cancel)
            g_cancellable_cancel(job->job_cancel);
    }
    g_hash_table_destroy(cache->inflight);
    cache->inflight = NULL;

    kajo_files_thumb_cache_clear(cache);
    g_hash_table_destroy(cache->entries);
    cache->entries = NULL;

    g_clear_pointer(&cache->alive, kajo_alive_token_unref);
    g_free(cache);
}

GdkTexture *
kajo_files_thumb_cache_lookup(KajoFilesThumbCache *cache,
                              const char          *uri,
                              gint64               mtime_sec,
                              guint64              file_size,
                              int                  target_px)
{
    if (!cache)
        return NULL;
    g_autofree char *key = kajo_files_thumb_cache_make_key(uri, mtime_sec, file_size, target_px);
    if (!key)
        return NULL;
    return thumb_cache_lookup_by_key(cache, key);
}

gboolean
kajo_files_thumb_cache_insert(KajoFilesThumbCache *cache,
                              const char          *uri,
                              gint64               mtime_sec,
                              guint64              file_size,
                              int                  target_px,
                              GdkTexture          *texture)
{
    if (!cache || !texture)
        return FALSE;
    g_autofree char *key = kajo_files_thumb_cache_make_key(uri, mtime_sec, file_size, target_px);
    if (!key)
        return FALSE;
    return thumb_cache_insert_by_key(cache, key, texture);
}

void
kajo_files_thumb_cache_load_async(KajoFilesThumbCache    *cache,
                                  GFile                  *file,
                                  const char             *uri,
                                  gint64                  mtime_sec,
                                  guint64                 file_size,
                                  int                     target_px,
                                  GCancellable           *cancellable,
                                  KajoFilesThumbCallback  callback,
                                  gpointer                user_data,
                                  GDestroyNotify          destroy_notify)
{
    if (cancellable && g_cancellable_is_cancelled(cancellable)) {
        if (callback) {
            g_autoptr(GError) cancel_err = g_error_new_literal(
                G_IO_ERROR, G_IO_ERROR_CANCELLED, "Operation was cancelled");
            callback(NULL, cancel_err, user_data);
        }
        if (destroy_notify)
            destroy_notify(user_data);
        return;
    }

    if (!cache || !file) {
        if (callback) {
            g_autoptr(GError) err = g_error_new_literal(
                G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Invalid thumbnail request");
            callback(NULL, err, user_data);
        }
        if (destroy_notify)
            destroy_notify(user_data);
        return;
    }

    int clamped_px = CLAMP(target_px, KAJO_FILES_THUMB_LOGICAL_PX, KAJO_FILES_THUMB_MAX_PX);
    g_autofree char *owned_uri = NULL;
    const char *canonical_uri = uri;
    if (!canonical_uri || canonical_uri[0] == '\0') {
        owned_uri = g_file_get_uri(file);
        canonical_uri = owned_uri;
    }

    g_autofree char *key = kajo_files_thumb_cache_make_key(canonical_uri, mtime_sec, file_size, clamped_px);
    if (!key) {
        if (callback) {
            g_autoptr(GError) err = g_error_new_literal(
                G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Missing thumbnail URI");
            callback(NULL, err, user_data);
        }
        if (destroy_notify)
            destroy_notify(user_data);
        return;
    }

    /* Fast path: serve directly from LRU cache with zero worker dispatch. */
    g_autoptr(GdkTexture) cached = thumb_cache_lookup_by_key(cache, key);
    if (cached) {
        if (callback)
            callback(cached, NULL, user_data);
        if (destroy_notify)
            destroy_notify(user_data);
        return;
    }

    ThumbInflightJob *job = g_hash_table_lookup(cache->inflight, key);
    if (!job) {
        job = g_new0(ThumbInflightJob, 1);
        job->cache_alive = kajo_alive_token_ref(cache->alive);
        job->key = g_strdup(key);
        job->file = g_object_ref(file);
        job->target_px = clamped_px;
        job->job_cancel = g_cancellable_new();
        job->waiters = g_ptr_array_new();
        job->started = FALSE;
        job->in_inflight_map = TRUE;
        job->queue_link.data = job;

        g_hash_table_insert(cache->inflight, job->key, job);
        g_queue_push_tail_link(&cache->pending_queue, &job->queue_link);
    }

    ThumbWaiter *waiter = g_new0(ThumbWaiter, 1);
    waiter->cache = cache;
    waiter->job = job;
    waiter->callback = callback;
    waiter->user_data = user_data;
    waiter->destroy_notify = destroy_notify;
    g_ptr_array_add(job->waiters, waiter);
    if (cancellable) {
        waiter->caller_cancel = g_object_ref(cancellable);
        waiter->cancel_handler_id = g_cancellable_connect(
            cancellable,
            G_CALLBACK(on_waiter_cancelled),
            waiter,
            NULL
        );
    }

    thumb_cache_dispatch_pending(cache);
}

/* ─── Inspection Getters ─── */

gsize
kajo_files_thumb_cache_get_bytes(const KajoFilesThumbCache *cache)
{
    return cache ? cache->current_bytes : 0;
}

gsize
kajo_files_thumb_cache_get_max_bytes(const KajoFilesThumbCache *cache)
{
    return cache ? cache->max_bytes : 0;
}

guint
kajo_files_thumb_cache_get_entry_count(const KajoFilesThumbCache *cache)
{
    return (cache && cache->entries) ? g_hash_table_size(cache->entries) : 0;
}

guint
kajo_files_thumb_cache_get_active_workers(const KajoFilesThumbCache *cache)
{
    return cache ? cache->active_workers : 0;
}

guint
kajo_files_thumb_cache_get_pending_jobs(const KajoFilesThumbCache *cache)
{
    return cache ? cache->pending_queue.length : 0;
}

guint64
kajo_files_thumb_cache_get_decode_count(const KajoFilesThumbCache *cache)
{
    return cache ? cache->decode_count : 0;
}
