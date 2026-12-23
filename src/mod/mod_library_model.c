#include "mod_library_model.h"

void
kajo_mod_lib_entry_free(KajoModLibEntry *entry)
{
    if (!entry) return;
    g_free(entry->name);
    g_free(entry->path);
    g_free(entry->archive_member);
    if (entry->nfo)
        kajo_mod_nfo_unref(entry->nfo);
    g_free(entry);
}

static KajoModLibEntry *
lib_entry_new(KajoModLibEntryKind kind,
              const gchar        *name,
              const gchar        *path,
              const gchar        *archive_member,
              KajoModEngineKind   engine,
              KajoModNfo         *nfo)
{
    KajoModLibEntry *e = g_new0(KajoModLibEntry, 1);
    e->kind           = kind;
    e->name           = g_strdup(name);
    e->path           = g_strdup(path);
    e->archive_member = g_strdup(archive_member);
    e->engine         = engine;
    e->nfo            = kajo_mod_nfo_ref(nfo);
    return e;
}

static int
kind_rank(KajoModLibEntryKind kind)
{
    switch (kind) {
    case KAJO_MOD_LIB_DIR:            return 0;
    case KAJO_MOD_LIB_ARCHIVE:        return 1;
    case KAJO_MOD_LIB_FILE:           return 2;
    case KAJO_MOD_LIB_ARCHIVE_MEMBER: return 3;
    default:                          return 4;
    }
}

static int
cmp_lib_entry(gconstpointer a, gconstpointer b)
{
    const KajoModLibEntry *ea = *(const KajoModLibEntry * const *)a;
    const KajoModLibEntry *eb = *(const KajoModLibEntry * const *)b;
    int ra = kind_rank(ea->kind);
    int rb = kind_rank(eb->kind);
    if (ra != rb)
        return (ra < rb) ? -1 : 1;
    return g_ascii_strcasecmp(ea->name ? ea->name : "", eb->name ? eb->name : "");
}

static GPtrArray *
list_dir_internal(const gchar  *dir_path,
                  gboolean      include_files,
                  GCancellable *cancellable,
                  GError      **error)
{
    if (!dir_path || *dir_path == '\0') {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Empty directory path");
        return NULL;
    }
    if (g_cancellable_set_error_if_cancelled(cancellable, error))
        return NULL;

    GDir *dir = g_dir_open(dir_path, 0, error);
    if (!dir)
        return NULL;

    GPtrArray *entries = g_ptr_array_new_with_free_func((GDestroyNotify)kajo_mod_lib_entry_free);
    const gchar *name = NULL;
    while ((name = g_dir_read_name(dir)) != NULL) {
        if (g_cancellable_is_cancelled(cancellable)) {
            g_dir_close(dir);
            g_ptr_array_unref(entries);
            g_cancellable_set_error_if_cancelled(cancellable, error);
            return NULL;
        }
        if (name[0] == '.')
            continue;

        g_autofree gchar *child_path = g_build_filename(dir_path, name, NULL);
        if (g_file_test(child_path, G_FILE_TEST_IS_DIR)) {
            g_ptr_array_add(entries,
                            lib_entry_new(KAJO_MOD_LIB_DIR, name, child_path, NULL,
                                          KAJO_MOD_ENGINE_NONE, NULL));
            continue;
        }

        if (kajo_mod_filename_is_companion(name) || kajo_mod_filename_is_nfo(name))
            continue;

        if (kajo_mod_path_is_archive(child_path)) {
            g_ptr_array_add(entries,
                            lib_entry_new(KAJO_MOD_LIB_ARCHIVE, name, child_path, NULL,
                                          KAJO_MOD_ENGINE_NONE, NULL));
            continue;
        }

        if (include_files && g_file_test(child_path, G_FILE_TEST_IS_REGULAR)) {
            KajoModEngineKind kind = kajo_mod_probe_filename(name, NULL);
            if (kind != KAJO_MOD_ENGINE_NONE) {
                g_ptr_array_add(entries,
                                lib_entry_new(KAJO_MOD_LIB_FILE, name, child_path, NULL,
                                              kind, NULL));
            }
        }
    }
    g_dir_close(dir);

    g_ptr_array_sort(entries, cmp_lib_entry);
    return entries;
}

GPtrArray *
kajo_mod_library_list_dir(const gchar  *dir_path,
                          GCancellable *cancellable,
                          GError      **error)
{
    return list_dir_internal(dir_path, TRUE, cancellable, error);
}

GPtrArray *
kajo_mod_library_list_containers(const gchar  *dir_path,
                                 GCancellable *cancellable,
                                 GError      **error)
{
    return list_dir_internal(dir_path, FALSE, cancellable, error);
}

GPtrArray *
kajo_mod_library_list_archive(const gchar  *archive_path,
                              GCancellable *cancellable,
                              GError      **error)
{
    if (!archive_path || *archive_path == '\0') {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Empty archive path");
        return NULL;
    }
    if (g_cancellable_set_error_if_cancelled(cancellable, error))
        return NULL;

    g_autoptr(KajoModArchiveIndex) idx = kajo_mod_archive_scan(archive_path, cancellable, error);
    if (!idx)
        return NULL;

    GPtrArray *entries = g_ptr_array_new_with_free_func((GDestroyNotify)kajo_mod_lib_entry_free);
    for (guint i = 0; i < idx->member_paths->len; i++) {
        if (g_cancellable_set_error_if_cancelled(cancellable, error)) {
            g_ptr_array_unref(entries);
            return NULL;
        }
        const gchar *rel = g_ptr_array_index(idx->member_paths, i);
        KajoModEngineKind kind = kajo_mod_probe_filename(rel, NULL);
        if (kind == KAJO_MOD_ENGINE_NONE)
            continue;

        g_autofree gchar *base = g_path_get_basename(rel);
        g_ptr_array_add(entries,
                        lib_entry_new(KAJO_MOD_LIB_ARCHIVE_MEMBER, base, archive_path, rel,
                                      kind, idx->nfo));
    }

    g_ptr_array_sort(entries, cmp_lib_entry);
    return entries;
}
