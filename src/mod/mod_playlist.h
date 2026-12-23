#ifndef KAJO_MOD_PLAYLIST_H
#define KAJO_MOD_PLAYLIST_H

#include "mod_engine.h"
#include "mod_archive.h"
#include <gio/gio.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    gchar            *file_path;       /* Regular file path on disk, or NULL for unmaterialized archive items */
    gchar            *archive_path;    /* Original archive path on disk, or NULL for standalone files */
    gchar            *archive_member;  /* Sanitized relative member path inside archive, or NULL */
    gchar            *display_title;
    gchar            *badge;
    gchar            *badge_css;
    gchar            *sub_text;
    gchar            *dur_text;
    KajoModNfo       *nfo;             /* Reference-counted shared NFO (name + text) */
    KajoModEngineKind engine;
} KajoModPlaylistItem;

typedef struct {
    GPtrArray  *items;          /* Element: KajoModPlaylistItem * */
    GHashTable *archive_counts; /* Key: gchar *archive_path, Value: GUINT_TO_POINTER(count) */
} KajoModPlaylist;

/* Callback receiving newly discovered playlist items (callee takes ownership). */
typedef void (*KajoModPlaylistItemCb)(KajoModPlaylistItem *item, gpointer user_data);

KajoModPlaylist     *kajo_mod_playlist_new(void);
void                 kajo_mod_playlist_free(KajoModPlaylist *pl);
void                 kajo_mod_playlist_clear(KajoModPlaylist *pl);
void                 kajo_mod_playlist_remove_at(KajoModPlaylist *pl, guint index);

void                 kajo_mod_playlist_item_free(KajoModPlaylistItem *item);
gboolean             kajo_mod_playlist_item_is_archive(const KajoModPlaylistItem *item);
const gchar         *kajo_mod_playlist_item_get_nfo_name(const KajoModPlaylistItem *item);
const gchar         *kajo_mod_playlist_item_get_nfo_text(const KajoModPlaylistItem *item);

/* Thread-safe cancellable scanner that walks a file, archive (header-only),
 * or directory recursively and delivers discovered KajoModPlaylistItem *s to @cb.
 * Returns number of playable items discovered. */
int                  kajo_mod_playlist_scan_path_cb(const gchar          *path,
                                                    GCancellable         *cancellable,
                                                    KajoModPlaylistItemCb cb,
                                                    gpointer              user_data,
                                                    GError              **error);

/* Appends a single item or batch of items into @pl (taking ownership) and updates
 * archive reference counts. Returns number of items appended. */
void                 kajo_mod_playlist_append_item(KajoModPlaylist     *pl,
                                                   KajoModPlaylistItem *item);
guint                kajo_mod_playlist_append_items(KajoModPlaylist *pl,
                                                    GPtrArray       *items);

KajoModPlaylistItem *kajo_mod_playlist_item_new_file(const gchar      *file_path,
                                                     KajoModEngineKind kind,
                                                     KajoModNfo       *shared_nfo);
KajoModPlaylistItem *kajo_mod_playlist_item_new_archive_member(const gchar      *archive_path,
                                                               const gchar      *archive_member,
                                                               KajoModEngineKind kind,
                                                               KajoModNfo       *shared_nfo);
int                  kajo_mod_playlist_find_file(const KajoModPlaylist *pl,
                                                 const gchar           *file_path);
int                  kajo_mod_playlist_find_archive_member(const KajoModPlaylist *pl,
                                                           const gchar           *archive_path,
                                                           const gchar           *archive_member);
void                 kajo_mod_playlist_shuffle(KajoModPlaylist *pl,
                                               int             *io_active_index);

/* Adds a file, archive (.lha/.zip/.7z/...), or directory recursively.
 * Archives are indexed from headers only without upfront extraction.
 * Returns number of playable items added. */
int                  kajo_mod_playlist_add_path(KajoModPlaylist *pl,
                                                const gchar     *path,
                                                GError         **error);

/* Update a playlist item's display fields once opened by its engine */
void                 kajo_mod_playlist_item_update_from_meta(KajoModPlaylistItem   *item,
                                                             const KajoModMetadata *meta);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(KajoModPlaylist, kajo_mod_playlist_free)

#ifdef __cplusplus
}
#endif

#endif /* KAJO_MOD_PLAYLIST_H */
