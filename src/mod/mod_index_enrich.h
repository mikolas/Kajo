#pragma once

#include "../common/kajo_search_db.h"
#include "mod_engine.h"
#include <gio/gio.h>
#include <glib.h>

G_BEGIN_DECLS

typedef struct {
    char    title[128];
    char    author[128];
    char    released[128];
    guint16 version;
    guint16 songs;
    guint16 start_song;
    char    chip_model[24]; /* "MOS6581" | "MOS8580" | "MOS6581/8580" | "" */
    char    video_std[16];  /* "PAL" | "NTSC" | "PAL/NTSC" | "" */
} KajoSidHeaderInfo;

typedef struct {
    gint64   file_id;
    char    *uri;
    char    *root_path;
    char    *title;
    char    *subtitle;
    char    *tags;
    char    *description;
    gboolean launcher_expose;
    gint64   source_mtime_ns;
} KajoModEnrichedRow;

void     kajo_mod_enriched_row_free(gpointer data);

/* Fast 124-byte PSID/RSID header parser (never initializes libsidplayfp). */
gboolean kajo_mod_parse_sid_header_bytes(const guint8      *buf,
                                         gsize              len,
                                         KajoSidHeaderInfo *out);
gboolean kajo_mod_parse_sid_header_file(const char        *path,
                                        KajoSidHeaderInfo *out);

/* Enrich a single dirty file into 1+ KajoModEnrichedRow* (including virtual archive members). */
gboolean kajo_mod_enrich_dirty_file(const KajoDirtyFile *df,
                                    const char          *hvsc_root,
                                    gboolean             index_sid_stil,
                                    GPtrArray           *out_rows);

/* Background sync task: registers mod roots, fetches dirty files, batches upserts (500/msg). */
void     kajo_mod_index_sync_roots_async(const char *const *roots,
                                         const char        *hvsc_root,
                                         gboolean           index_sid_stil,
                                         GCancellable      *cancellable,
                                         GAsyncReadyCallback callback,
                                         gpointer           user_data);

guint    kajo_mod_index_sync_roots_finish(GAsyncResult *res, GError **err);

G_END_DECLS
