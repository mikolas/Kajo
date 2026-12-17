#ifndef KAJO_MOD_ARCHIVE_H
#define KAJO_MOD_ARCHIVE_H

#include <gio/gio.h>
#include <glib.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Safety caps for archive extraction and NFO text loading */
#define KAJO_MOD_NFO_MAX_BYTES                (1u * 1024u * 1024u)   /* 1 MB */
#define KAJO_MOD_ARCHIVE_MAX_ENTRY_BYTES      (64u * 1024u * 1024u)  /* 64 MB */
#define KAJO_MOD_ARCHIVE_MAX_ARCHIVE_BYTES    (128u * 1024u * 1024u) /* 128 MB */
#define KAJO_MOD_ARCHIVE_CACHE_DEFAULT_BYTES  (256u * 1024u * 1024u) /* 256 MB */
#define KAJO_MOD_ARCHIVE_CACHE_DEFAULT_COUNT  8u

/* Reference-counted NFO / DIZ / README metadata shared across tracks
 * originating from the same archive or directory. */
typedef struct {
    gatomicrefcount ref_count;
    gchar          *name;
    gchar          *text;
} KajoModNfo;

KajoModNfo *kajo_mod_nfo_new(const gchar *name, const gchar *text);
KajoModNfo *kajo_mod_nfo_load_from_file(const gchar *path, const gchar *display_name);
KajoModNfo *kajo_mod_nfo_ref(KajoModNfo *nfo);
void        kajo_mod_nfo_unref(KajoModNfo *nfo);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(KajoModNfo, kajo_mod_nfo_unref)

/* Header-only scan result for an archive (zero module payload extraction). */
typedef struct {
    gchar      *archive_path;  /* Original archive path on disk */
    GPtrArray  *member_paths;  /* Sanitized relative paths of candidate module entries (gchar *) */
    KajoModNfo *nfo;           /* Optional shared NFO extracted in-memory (capped at 1 MB) */
} KajoModArchiveIndex;

/* Legacy eager extraction result (still supported for direct callers & tests). */
typedef struct {
    gchar     *archive_path;     /* Original archive path on disk */
    gchar     *extract_dir;      /* Private extraction directory */
    GPtrArray *module_paths;     /* Playable primary module file paths (gchar *) */
    GPtrArray *companion_paths;  /* Companion sample/instrument files (smpl.*, smp.*, ins.*) */
    gchar     *nfo_name;         /* Basename of extracted .NFO / .DIZ / README */
    gchar     *nfo_text;         /* UTF-8 converted text of .NFO / .DIZ / README */
} KajoModArchive;

/* Opaque pinned handle to an extracted archive directory inside the global
 * bounded disk-backed LRU cache. */
typedef struct _KajoModArchiveCacheEntry KajoModArchiveCacheEntry;

/* Returns TRUE if path has a supported archive extension or magic signature
 * (.lha, .lzh, .lzx, .zip, .7z, .tar, .tgz, .gz). Note: .vgz is handled
 * natively by libgme and is NOT treated as a multi-file container. */
gboolean             kajo_mod_path_is_archive(const gchar *path);

/* Returns TRUE if basename is a secondary companion sample/instrument file
 * (e.g. smpl.turrican2, smp.song, ins.song, *.smpl, *.smp, *.str) that belongs
 * to a primary module in the same directory rather than a standalone track. */
gboolean             kajo_mod_filename_is_companion(const gchar *filename);

/* Returns TRUE if basename is an archive info/readme file (*.nfo, *.diz,
 * *.txt, *.readme, readme*). */
gboolean             kajo_mod_filename_is_nfo(const gchar *filename);

/* Convert raw Amiga ISO-8859-1 / CP437 text buffer to valid UTF-8. */
gchar               *kajo_mod_text_to_utf8(const guint8 *data, gsize len);

/* Header-only archive scanner: iterates archive headers, skips non-NFO
 * payloads with archive_read_data_skip, and reads the first NFO (<= 1 MB). */
KajoModArchiveIndex *kajo_mod_archive_scan(const gchar  *archive_path,
                                           GCancellable *cancellable,
                                           GError      **error);
void                 kajo_mod_archive_index_free(KajoModArchiveIndex *idx);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(KajoModArchiveIndex, kajo_mod_archive_index_free)

/* Extract archive to a private cache directory and classify its contents. */
KajoModArchive      *kajo_mod_archive_extract(const gchar *archive_path, GError **error);

/* Remove temporary extraction directory and free all resources. */
void                 kajo_mod_archive_free(KajoModArchive *arch);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(KajoModArchive, kajo_mod_archive_free)

/* Bounded disk-backed LRU archive cache (thread-safe).
 * Extracts into $XDG_CACHE_HOME/kajo-mod/archives (falling back to
 * XDG_RUNTIME_DIR / tmp only if disk cache creation fails). */
void                      kajo_mod_archive_cache_sweep_stale(void);
void                      kajo_mod_archive_cache_set_limits(gsize max_bytes, guint max_entries);
void                      kajo_mod_archive_cache_get_stats(gsize *out_bytes, guint *out_entries);
void                      kajo_mod_archive_cache_clear_unpinned(void);

/* Materialize (if not cached) and pin an archive in the LRU cache.
 * Caller must release the returned pin via kajo_mod_archive_cache_release(). */
KajoModArchiveCacheEntry *kajo_mod_archive_cache_acquire(const gchar  *archive_path,
                                                         GCancellable *cancellable,
                                                         GError      **error);
void                      kajo_mod_archive_cache_release(KajoModArchiveCacheEntry *entry);

/* Notify cache that no playlist item references @archive_path anymore.
 * Deletes immediately if unpinned, or as soon as playback releases the pin. */
void                      kajo_mod_archive_cache_drop(const gchar *archive_path);

const gchar              *kajo_mod_archive_cache_entry_get_extract_dir(const KajoModArchiveCacheEntry *entry);
gchar                    *kajo_mod_archive_cache_entry_resolve(const KajoModArchiveCacheEntry *entry,
                                                               const gchar                    *member_relpath);

#ifdef __cplusplus
}
#endif

#endif /* KAJO_MOD_ARCHIVE_H */
