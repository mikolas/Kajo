#include "mod_playlist.h"
#include <gio/gio.h>
#include <string.h>

void
kajo_mod_playlist_item_free(KajoModPlaylistItem *it)
{
    if (!it) return;
    g_free(it->file_path);
    g_free(it->archive_path);
    g_free(it->archive_member);
    g_free(it->display_title);
    g_free(it->badge);
    g_free(it->badge_css);
    g_free(it->sub_text);
    g_free(it->dur_text);
    if (it->nfo)
        kajo_mod_nfo_unref(it->nfo);
    g_free(it);
}

static void
playlist_item_free_cb(gpointer data)
{
    kajo_mod_playlist_item_free((KajoModPlaylistItem *)data);
}

gboolean
kajo_mod_playlist_item_is_archive(const KajoModPlaylistItem *item)
{
    return (item && item->archive_path && *item->archive_path &&
            item->archive_member && *item->archive_member);
}

const gchar *
kajo_mod_playlist_item_get_nfo_name(const KajoModPlaylistItem *item)
{
    return (item && item->nfo) ? item->nfo->name : NULL;
}

const gchar *
kajo_mod_playlist_item_get_nfo_text(const KajoModPlaylistItem *item)
{
    return (item && item->nfo) ? item->nfo->text : NULL;
}

static void
badge_for_engine(KajoModEngineKind kind, const gchar **out_badge, const gchar **out_css)
{
    switch (kind) {
    case KAJO_MOD_ENGINE_UADE:
        *out_badge = "UADE 68K";
        *out_css   = "accent";
        break;
    case KAJO_MOD_ENGINE_SIDPLAYFP:
        *out_badge = "RESIDFP";
        *out_css   = "warning";
        break;
    case KAJO_MOD_ENGINE_GME:
        *out_badge = "LIBGME";
        *out_css   = "success";
        break;
    case KAJO_MOD_ENGINE_OPENMPT:
        *out_badge = "OPENMPT";
        *out_css   = "";
        break;
    case KAJO_MOD_ENGINE_XMP:
        *out_badge = "LIBXMP";
        *out_css   = "";
        break;
    default:
        *out_badge = "MODULE";
        *out_css   = "";
        break;
    }
}

static void
drop_all_tracked_archives(KajoModPlaylist *pl)
{
    if (!pl || !pl->archive_counts) return;
    GHashTableIter iter;
    gpointer key = NULL;
    gpointer val = NULL;
    g_hash_table_iter_init(&iter, pl->archive_counts);
    while (g_hash_table_iter_next(&iter, &key, &val)) {
        kajo_mod_archive_cache_drop((const gchar *)key);
    }
    g_hash_table_remove_all(pl->archive_counts);
}

KajoModPlaylist *
kajo_mod_playlist_new(void)
{
    KajoModPlaylist *pl = g_new0(KajoModPlaylist, 1);
    pl->items          = g_ptr_array_new_with_free_func(playlist_item_free_cb);
    pl->archive_counts = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    return pl;
}

void
kajo_mod_playlist_clear(KajoModPlaylist *pl)
{
    if (!pl) return;
    if (pl->items)
        g_ptr_array_set_size(pl->items, 0);
    drop_all_tracked_archives(pl);
}

void
kajo_mod_playlist_free(KajoModPlaylist *pl)
{
    if (!pl) return;
    if (pl->items) {
        g_ptr_array_unref(pl->items);
        pl->items = NULL;
    }
    drop_all_tracked_archives(pl);
    if (pl->archive_counts) {
        g_hash_table_unref(pl->archive_counts);
        pl->archive_counts = NULL;
    }
    g_free(pl);
}

void
kajo_mod_playlist_remove_at(KajoModPlaylist *pl, guint index)
{
    if (!pl || !pl->items || index >= pl->items->len) return;

    KajoModPlaylistItem *it = g_ptr_array_index(pl->items, index);
    g_autofree gchar *arch_path = it->archive_path ? g_strdup(it->archive_path) : NULL;

    g_ptr_array_remove_index(pl->items, index);

    if (arch_path && pl->archive_counts) {
        gpointer found_val = NULL;
        if (g_hash_table_lookup_extended(pl->archive_counts, arch_path, NULL, &found_val)) {
            guint count = GPOINTER_TO_UINT(found_val);
            if (count <= 1) {
                g_hash_table_remove(pl->archive_counts, arch_path);
                kajo_mod_archive_cache_drop(arch_path);
            } else {
                g_hash_table_replace(pl->archive_counts, g_strdup(arch_path),
                                     GUINT_TO_POINTER(count - 1));
            }
        }
    }
}

void
kajo_mod_playlist_append_item(KajoModPlaylist     *pl,
                              KajoModPlaylistItem *item)
{
    if (!pl || !item) {
        kajo_mod_playlist_item_free(item);
        return;
    }
    if (item->archive_path && *item->archive_path && pl->archive_counts) {
        guint count = GPOINTER_TO_UINT(g_hash_table_lookup(pl->archive_counts, item->archive_path));
        g_hash_table_replace(pl->archive_counts, g_strdup(item->archive_path),
                             GUINT_TO_POINTER(count + 1));
    }
    g_ptr_array_add(pl->items, item);
}

guint
kajo_mod_playlist_append_items(KajoModPlaylist *pl,
                               GPtrArray       *items)
{
    if (!pl || !items || items->len == 0) return 0;
    guint n = items->len;
    for (guint i = 0; i < n; i++) {
        KajoModPlaylistItem *it = g_ptr_array_index(items, i);
        g_ptr_array_index(items, i) = NULL;
        if (it) {
            kajo_mod_playlist_append_item(pl, it);
        }
    }
    g_ptr_array_set_size(items, 0);
    return n;
}

void
kajo_mod_playlist_item_update_from_meta(KajoModPlaylistItem   *item,
                                        const KajoModMetadata *meta)
{
    if (!item || !meta) return;
    item->engine = meta->engine;
    const gchar *ref_path = item->file_path      ? item->file_path
                          : item->archive_member ? item->archive_member
                          : meta->file_path;
    if (meta->title && *meta->title && ref_path) {
        g_autofree gchar *base = g_path_get_basename(ref_path);
        if (g_ascii_strcasecmp(meta->title, base) != 0) {
            g_free(item->display_title);
            if (item->archive_path) {
                g_autofree gchar *arch_base = g_path_get_basename(item->archive_path);
                item->display_title = g_strdup_printf("%s ▸ %s  [%s]", arch_base, meta->title, base);
            } else {
                item->display_title = g_strdup_printf("%s  [%s]", meta->title, base);
            }
        }
    }
    if (meta->pl_badge && *meta->pl_badge) {
        g_free(item->badge);
        item->badge = g_strdup(meta->pl_badge);
    }
    if (meta->pl_badge_css) {
        g_free(item->badge_css);
        item->badge_css = g_strdup(meta->pl_badge_css);
    }
    g_free(item->sub_text);
    item->sub_text = g_strdup_printf("%d SUB", MAX(1, meta->subsong_max));

    int dur = (int)MAX(0.0, meta->duration_sec);
    g_free(item->dur_text);
    item->dur_text = g_strdup_printf("%02d:%02d", dur / 60, dur % 60);
}

static KajoModPlaylistItem *
make_playlist_item(const gchar      *file_path,
                   const gchar      *archive_path,
                   const gchar      *archive_member,
                   const gchar      *archive_label,
                   const gchar      *basename,
                   KajoModEngineKind kind,
                   KajoModNfo       *shared_nfo)
{
    const gchar *bdg = "MODULE";
    const gchar *css = "";
    badge_for_engine(kind, &bdg, &css);

    KajoModPlaylistItem *it = g_new0(KajoModPlaylistItem, 1);
    it->file_path      = g_strdup(file_path);
    it->archive_path   = g_strdup(archive_path);
    it->archive_member = g_strdup(archive_member);
    it->display_title  = archive_label ? g_strdup_printf("%s ▸ %s", archive_label, basename)
                                       : g_strdup(basename);
    it->badge          = g_strdup(bdg);
    it->badge_css      = g_strdup(css);
    it->sub_text       = g_strdup("1 SUB");
    it->dur_text       = g_strdup("--:--");
    it->nfo            = kajo_mod_nfo_ref(shared_nfo);
    it->engine         = kind;
    return it;
}

KajoModPlaylistItem *
kajo_mod_playlist_item_new_file(const gchar      *file_path,
                                KajoModEngineKind kind,
                                KajoModNfo       *shared_nfo)
{
    if (!file_path || *file_path == '\0')
        return NULL;
    if (kind == KAJO_MOD_ENGINE_NONE)
        kind = kajo_mod_probe_file(file_path, NULL);
    g_autofree gchar *base = g_path_get_basename(file_path);
    return make_playlist_item(file_path, NULL, NULL, NULL, base, kind, shared_nfo);
}

KajoModPlaylistItem *
kajo_mod_playlist_item_new_archive_member(const gchar      *archive_path,
                                          const gchar      *archive_member,
                                          KajoModEngineKind kind,
                                          KajoModNfo       *shared_nfo)
{
    if (!archive_path || *archive_path == '\0' || !archive_member || *archive_member == '\0')
        return NULL;
    if (kind == KAJO_MOD_ENGINE_NONE)
        kind = kajo_mod_probe_filename(archive_member, NULL);
    g_autofree gchar *arch_base = g_path_get_basename(archive_path);
    g_autofree gchar *base = g_path_get_basename(archive_member);
    return make_playlist_item(NULL, archive_path, archive_member, arch_base, base, kind, shared_nfo);
}

int
kajo_mod_playlist_find_file(const KajoModPlaylist *pl, const gchar *file_path)
{
    if (!pl || !pl->items || !file_path || *file_path == '\0')
        return -1;
    for (guint i = 0; i < pl->items->len; i++) {
        const KajoModPlaylistItem *it = g_ptr_array_index(pl->items, i);
        if (it && it->file_path && g_strcmp0(it->file_path, file_path) == 0)
            return (int)i;
    }
    return -1;
}

int
kajo_mod_playlist_find_archive_member(const KajoModPlaylist *pl,
                                      const gchar           *archive_path,
                                      const gchar           *archive_member)
{
    if (!pl || !pl->items || !archive_path || *archive_path == '\0' ||
        !archive_member || *archive_member == '\0') {
        return -1;
    }
    for (guint i = 0; i < pl->items->len; i++) {
        const KajoModPlaylistItem *it = g_ptr_array_index(pl->items, i);
        if (it && it->archive_path && it->archive_member &&
            g_strcmp0(it->archive_path, archive_path) == 0 &&
            g_strcmp0(it->archive_member, archive_member) == 0) {
            return (int)i;
        }
    }
    return -1;
}

void
kajo_mod_playlist_shuffle(KajoModPlaylist *pl, int *io_active_index)
{
    if (!pl || !pl->items || pl->items->len <= 1)
        return;

    const KajoModPlaylistItem *active_ptr = NULL;
    if (io_active_index && *io_active_index >= 0 && *io_active_index < (int)pl->items->len)
        active_ptr = g_ptr_array_index(pl->items, (guint)*io_active_index);

    for (guint i = pl->items->len - 1; i > 0; i--) {
        guint j = (guint)g_random_int_range(0, (gint)(i + 1));
        if (i != j) {
            gpointer tmp = pl->items->pdata[i];
            pl->items->pdata[i] = pl->items->pdata[j];
            pl->items->pdata[j] = tmp;
        }
    }

    if (io_active_index && active_ptr) {
        for (guint i = 0; i < pl->items->len; i++) {
            if (g_ptr_array_index(pl->items, i) == active_ptr) {
                *io_active_index = (int)i;
                break;
            }
        }
    }
}

static int
scan_single_file(const gchar          *file_path,
                 KajoModNfo           *shared_nfo,
                 KajoModPlaylistItemCb cb,
                 gpointer              user_data)
{
    g_autofree gchar *base = g_path_get_basename(file_path);
    if (kajo_mod_filename_is_companion(base) || kajo_mod_filename_is_nfo(base)) {
        return 0;
    }

    KajoModEngineKind kind = kajo_mod_probe_file(file_path, NULL);
    if (kind == KAJO_MOD_ENGINE_NONE) {
        return 0;
    }

    KajoModPlaylistItem *it = make_playlist_item(file_path, NULL, NULL, NULL, base, kind, shared_nfo);
    if (cb)
        cb(it, user_data);
    else
        kajo_mod_playlist_item_free(it);
    return 1;
}

static int
cmp_str_ptr(gconstpointer a, gconstpointer b)
{
    const gchar *sa = *(const gchar * const *)a;
    const gchar *sb = *(const gchar * const *)b;
    return g_ascii_strcasecmp(sa ? sa : "", sb ? sb : "");
}

int
kajo_mod_playlist_scan_path_cb(const gchar          *path,
                               GCancellable         *cancellable,
                               KajoModPlaylistItemCb cb,
                               gpointer              user_data,
                               GError              **error)
{
    if (!path || *path == '\0') return 0;
    if (g_cancellable_set_error_if_cancelled(cancellable, error)) return 0;

    if (g_file_test(path, G_FILE_TEST_IS_DIR)) {
        GDir *dir = g_dir_open(path, 0, error);
        if (!dir) return 0;

        g_autoptr(GPtrArray) names = g_ptr_array_new_with_free_func(g_free);
        const gchar *name = NULL;
        while ((name = g_dir_read_name(dir)) != NULL) {
            if (name[0] == '.') continue;
            g_ptr_array_add(names, g_strdup(name));
        }
        g_dir_close(dir);
        g_ptr_array_sort(names, cmp_str_ptr);

        /* First look for a directory-level .nfo / .diz / README (shared via ref-count, capped at 1 MB) */
        g_autoptr(KajoModNfo) dir_nfo = NULL;
        for (guint i = 0; i < names->len; i++) {
            if (g_cancellable_is_cancelled(cancellable))
                break;
            const gchar *nm = g_ptr_array_index(names, i);
            if (kajo_mod_filename_is_nfo(nm)) {
                g_autofree gchar *fp = g_build_filename(path, nm, NULL);
                dir_nfo = kajo_mod_nfo_load_from_file(fp, nm);
                if (dir_nfo)
                    break;
            }
        }

        int total_added = 0;
        for (guint i = 0; i < names->len; i++) {
            if (g_cancellable_set_error_if_cancelled(cancellable, error))
                return total_added;

            const gchar *nm = g_ptr_array_index(names, i);
            g_autofree gchar *child = g_build_filename(path, nm, NULL);
            if (g_file_test(child, G_FILE_TEST_IS_DIR)) {
                total_added += kajo_mod_playlist_scan_path_cb(child, cancellable, cb, user_data, NULL);
            } else if (kajo_mod_path_is_archive(child)) {
                if (kajo_mod_get_auto_extract_archives())
                    total_added += kajo_mod_playlist_scan_path_cb(child, cancellable, cb, user_data, NULL);
            } else {
                total_added += scan_single_file(child, dir_nfo, cb, user_data);
            }
        }
        return total_added;
    }

    if (kajo_mod_path_is_archive(path)) {
        if (!kajo_mod_get_auto_extract_archives()) return 0;

        /* Header-only scan: zero module payload extraction to disk or tmpfs */
        g_autoptr(KajoModArchiveIndex) idx = kajo_mod_archive_scan(path, cancellable, error);
        if (!idx) return 0;

        g_autofree gchar *arch_base = g_path_get_basename(path);
        int added = 0;
        for (guint i = 0; i < idx->member_paths->len; i++) {
            if (g_cancellable_set_error_if_cancelled(cancellable, error))
                return added;

            const gchar *rel = g_ptr_array_index(idx->member_paths, i);
            g_autofree gchar *base = g_path_get_basename(rel);
            KajoModEngineKind kind = kajo_mod_probe_filename(rel, NULL);
            if (kind == KAJO_MOD_ENGINE_NONE)
                continue;

            KajoModPlaylistItem *it = make_playlist_item(
                NULL, path, rel, arch_base, base, kind, idx->nfo);
            if (cb)
                cb(it, user_data);
            else
                kajo_mod_playlist_item_free(it);
            added++;
        }
        return added;
    }

    if (g_file_test(path, G_FILE_TEST_IS_REGULAR)) {
        return scan_single_file(path, NULL, cb, user_data);
    }

    return 0;
}

static void
append_item_cb(KajoModPlaylistItem *item, gpointer user_data)
{
    kajo_mod_playlist_append_item((KajoModPlaylist *)user_data, item);
}

int
kajo_mod_playlist_add_path(KajoModPlaylist *pl,
                           const gchar     *path,
                           GError         **error)
{
    if (!pl || !path || *path == '\0') return 0;
    return kajo_mod_playlist_scan_path_cb(path, NULL, append_item_cb, pl, error);
}
