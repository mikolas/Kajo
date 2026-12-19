#ifndef KAJO_FILES_THUMB_CACHE_H
#define KAJO_FILES_THUMB_CACHE_H

#include <gtk/gtk.h>
#include <gio/gio.h>

G_BEGIN_DECLS

#define KAJO_FILES_THUMB_LOGICAL_PX           48
#define KAJO_FILES_THUMB_MAX_PX               256
#define KAJO_FILES_THUMB_DEFAULT_BUDGET_BYTES (8u * 1024u * 1024u)
#define KAJO_FILES_THUMB_DEFAULT_MAX_WORKERS  4u
#define KAJO_FILES_THUMB_MAX_LOCAL_BYTES      (64ULL * 1024ULL * 1024ULL)
#define KAJO_FILES_THUMB_MAX_REMOTE_BYTES     (2ULL * 1024ULL * 1024ULL)

typedef struct _KajoFilesThumbCache KajoFilesThumbCache;

/* Called on the GTK main thread when a thumbnail finishes decoding, fails, or is cancelled.
 * `texture` is a borrowed reference valid for the duration of the callback (ref it to keep it). */
typedef void (*KajoFilesThumbCallback)(GdkTexture   *texture,
                                       const GError *error,
                                       gpointer      user_data);

/* Compute scaled decode pixel dimension for a widget scale factor (clamped to [48, 256]). */
int      kajo_files_thumb_target_px_for_scale(int scale_factor);

/* URI-first eligibility check for grid thumbnails with explicit local/remote size guards. */
gboolean kajo_files_thumb_should_load(GFile      *file,
                                      const char *content_type,
                                      guint64     file_size,
                                      gboolean    is_dir,
                                      gboolean    is_mountable);

/* RGBA memory footprint estimate (width * height * 4) for a GdkTexture. */
gsize    kajo_files_thumb_texture_bytes(GdkTexture *texture);

/* Build a cache key from canonical URI, mtime_sec, file_size, and target pixel dimension. */
char    *kajo_files_thumb_cache_make_key(const char *uri,
                                         gint64      mtime_sec,
                                         guint64     file_size,
                                         int         target_px);

/* Create a bounded in-memory LRU thumbnail cache + async GIO stream loader.
 * Pass 0 for `max_bytes` or `max_workers` to use the defaults (8 MiB, 4 workers). */
KajoFilesThumbCache *kajo_files_thumb_cache_new(gsize max_bytes, guint max_workers);

/* Cancel all in-flight work, release all cached textures, and free the cache. */
void                 kajo_files_thumb_cache_free(KajoFilesThumbCache *cache);

/* Evict all cached textures without cancelling in-flight requests. */
void                 kajo_files_thumb_cache_clear(KajoFilesThumbCache *cache);

/* Look up a cached thumbnail, promoting it to MRU. Returns a new ref or NULL on miss. */
GdkTexture          *kajo_files_thumb_cache_lookup(KajoFilesThumbCache *cache,
                                                   const char          *uri,
                                                   gint64               mtime_sec,
                                                   guint64              file_size,
                                                   int                  target_px);

/* Insert a decoded texture into the LRU cache, evicting LRU entries to stay within budget.
 * Returns TRUE if stored, FALSE if the texture alone exceeds the cache budget or args are invalid. */
gboolean             kajo_files_thumb_cache_insert(KajoFilesThumbCache *cache,
                                                   const char          *uri,
                                                   gint64               mtime_sec,
                                                   guint64              file_size,
                                                   int                  target_px,
                                                   GdkTexture          *texture);

/* Request an async scaled GIO stream thumbnail decode.
 * - If already cached, invokes `callback` synchronously and returns without spawning a worker.
 * - Deduplicates concurrent requests for identical keys across callers.
 * - Caps concurrent worker tasks to `max_workers`.
 * - Per-caller `cancellable` detaches that waiter; cancels the underlying worker only when
 *   no active waiters remain for that key.
 * - `destroy_notify` (if non-NULL) is always invoked once on `user_data` upon completion,
 *   cancellation, or cache destruction. */
void                 kajo_files_thumb_cache_load_async(KajoFilesThumbCache    *cache,
                                                       GFile                  *file,
                                                       const char             *uri,
                                                       gint64                  mtime_sec,
                                                       guint64                 file_size,
                                                       int                     target_px,
                                                       GCancellable           *cancellable,
                                                       KajoFilesThumbCallback  callback,
                                                       gpointer                user_data,
                                                       GDestroyNotify          destroy_notify);

/* Inspection helpers (primarily for tests & diagnostics). */
gsize                kajo_files_thumb_cache_get_bytes(const KajoFilesThumbCache *cache);
gsize                kajo_files_thumb_cache_get_max_bytes(const KajoFilesThumbCache *cache);
guint                kajo_files_thumb_cache_get_entry_count(const KajoFilesThumbCache *cache);
guint                kajo_files_thumb_cache_get_active_workers(const KajoFilesThumbCache *cache);
guint                kajo_files_thumb_cache_get_pending_jobs(const KajoFilesThumbCache *cache);
guint64              kajo_files_thumb_cache_get_decode_count(const KajoFilesThumbCache *cache);

G_END_DECLS

#endif /* KAJO_FILES_THUMB_CACHE_H */
