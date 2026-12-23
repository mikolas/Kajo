#ifndef KAJO_MOD_LIBRARY_MODEL_H
#define KAJO_MOD_LIBRARY_MODEL_H

#include "mod_engine.h"
#include "mod_archive.h"
#include <gio/gio.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    KAJO_MOD_LIB_DIR = 0,
    KAJO_MOD_LIB_ARCHIVE,
    KAJO_MOD_LIB_FILE,
    KAJO_MOD_LIB_ARCHIVE_MEMBER,
} KajoModLibEntryKind;

typedef struct {
    KajoModLibEntryKind kind;
    gchar              *name;           /* Display basename */
    gchar              *path;           /* Full path on disk (or archive_path for ARCHIVE_MEMBER) */
    gchar              *archive_member; /* Relative member path inside archive, or NULL */
    KajoModEngineKind   engine;         /* KAJO_MOD_ENGINE_NONE for DIR / ARCHIVE */
    KajoModNfo         *nfo;            /* Optional ref-counted NFO for archive members */
} KajoModLibEntry;

void       kajo_mod_lib_entry_free(KajoModLibEntry *entry);

/* Non-recursive single-directory listing (dirs first, then archives, then fast
 * filename-probed playable files). Skips hidden, companion, NFO, and unknown files. */
GPtrArray *kajo_mod_library_list_dir(const gchar  *dir_path,
                                     GCancellable *cancellable,
                                     GError      **error);

/* Non-recursive single-directory container listing (DIR and ARCHIVE entries only;
 * skips all regular files for the Explorer left folder tree). */
GPtrArray *kajo_mod_library_list_containers(const gchar  *dir_path,
                                            GCancellable *cancellable,
                                            GError      **error);

/* Header-only archive member listing (zero payload extraction). */
GPtrArray *kajo_mod_library_list_archive(const gchar  *archive_path,
                                         GCancellable *cancellable,
                                         GError      **error);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(KajoModLibEntry, kajo_mod_lib_entry_free)

#ifdef __cplusplus
}
#endif

#endif /* KAJO_MOD_LIBRARY_MODEL_H */
