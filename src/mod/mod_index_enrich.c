#include "mod_index_enrich.h"
#include "mod_archive.h"
#include "mod_library_model.h"

#include <glib/gstdio.h>
#include <stdio.h>
#include <string.h>

void
kajo_mod_enriched_row_free(gpointer data)
{
    KajoModEnrichedRow *r = data;
    if (!r)
        return;
    g_free(r->uri);
    g_free(r->root_path);
    g_free(r->title);
    g_free(r->subtitle);
    g_free(r->tags);
    g_free(r->description);
    g_free(r);
}

static guint16
read_be16(const guint8 *p)
{
    return (guint16)(((guint16)p[0] << 8) | (guint16)p[1]);
}

static void
decode_latin1_trimmed(const guint8 *src, gsize max_len, char *dst, gsize dst_cap)
{
    if (!dst || dst_cap == 0)
        return;
    dst[0] = '\0';

    gsize len = 0;
    while (len < max_len && src[len] != '\0')
        len++;
    while (len > 0 && (src[len - 1] == ' ' || src[len - 1] == '\t'))
        len--;
    if (len == 0)
        return;

    g_autofree char *utf8 = g_convert((const char *)src, (gssize)len, "UTF-8", "ISO-8859-1", NULL, NULL, NULL);
    const char *use = utf8;
    g_autofree char *repaired = NULL;
    if (!use) {
        repaired = g_utf8_make_valid((const char *)src, (gssize)len);
        use = repaired;
    }
    if (use) {
        g_autofree char *copy = g_strdup(use);
        g_strstrip(copy);
        g_strlcpy(dst, copy, dst_cap);
    }
}

gboolean
kajo_mod_parse_sid_header_bytes(const guint8      *buf,
                                gsize              len,
                                KajoSidHeaderInfo *out)
{
    if (!buf || len < 0x76 || !out)
        return FALSE;

    if (memcmp(buf, "PSID", 4) != 0 && memcmp(buf, "RSID", 4) != 0)
        return FALSE;

    memset(out, 0, sizeof(*out));
    out->version    = read_be16(buf + 0x04);
    out->songs      = read_be16(buf + 0x0E);
    out->start_song = read_be16(buf + 0x10);
    if (out->songs == 0)
        out->songs = 1;
    if (out->start_song == 0)
        out->start_song = 1;

    decode_latin1_trimmed(buf + 0x16, 32, out->title, sizeof(out->title));
    decode_latin1_trimmed(buf + 0x36, 32, out->author, sizeof(out->author));
    decode_latin1_trimmed(buf + 0x56, 32, out->released, sizeof(out->released));

    if (out->version >= 2 && len >= 0x78) {
        guint16 flags = read_be16(buf + 0x76);
        guint vid = (flags >> 2) & 0x3u;
        guint sid = (flags >> 4) & 0x3u;
        if (vid == 1)      g_strlcpy(out->video_std, "PAL", sizeof(out->video_std));
        else if (vid == 2) g_strlcpy(out->video_std, "NTSC", sizeof(out->video_std));
        else if (vid == 3) g_strlcpy(out->video_std, "PAL/NTSC", sizeof(out->video_std));

        if (sid == 1)      g_strlcpy(out->chip_model, "MOS6581", sizeof(out->chip_model));
        else if (sid == 2) g_strlcpy(out->chip_model, "MOS8580", sizeof(out->chip_model));
        else if (sid == 3) g_strlcpy(out->chip_model, "MOS6581/8580", sizeof(out->chip_model));
    }
    return TRUE;
}

gboolean
kajo_mod_parse_sid_header_file(const char        *path,
                               KajoSidHeaderInfo *out)
{
    if (!path || !out)
        return FALSE;
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return FALSE;
    guint8 buf[124];
    size_t n = fread(buf, 1, sizeof(buf), fp);
    fclose(fp);
    return kajo_mod_parse_sid_header_bytes(buf, n, out);
}

static const char *
engine_tag_name(KajoModEngineKind kind)
{
    switch (kind) {
    case KAJO_MOD_ENGINE_UADE:      return "UADE";
    case KAJO_MOD_ENGINE_SIDPLAYFP: return "SID";
    case KAJO_MOD_ENGINE_GME:       return "GME";
    case KAJO_MOD_ENGINE_OPENMPT:   return "MPT";
    case KAJO_MOD_ENGINE_XMP:       return "XMP";
    default:                        return "MOD";
    }
}

static KajoModEnrichedRow *
make_skip_marker(const KajoDirtyFile *df)
{
    KajoModEnrichedRow *row = g_new0(KajoModEnrichedRow, 1);
    row->file_id         = df->file_id;
    row->uri             = g_strdup(df->path);
    row->root_path       = g_strdup(df->root_path ? df->root_path : "");
    row->title           = g_strdup("");
    row->subtitle        = g_strdup("");
    row->tags            = g_strdup("SKIP");
    row->description     = g_strdup("");
    row->launcher_expose = FALSE;
    row->source_mtime_ns = df->mtime_ns;
    return row;
}

gboolean
kajo_mod_enrich_dirty_file(const KajoDirtyFile *df,
                           const char          *hvsc_root,
                           gboolean             index_sid_stil,
                           GPtrArray           *out_rows)
{
    if (!df || !df->path || !out_rows)
        return FALSE;

    if (kajo_mod_path_is_archive(df->path)) {
        g_autoptr(GPtrArray) members = kajo_mod_library_list_archive(df->path, NULL, NULL);
        g_autofree char *arch_base = g_path_get_basename(df->path);
        guint added = 0;

        if (members) {
            for (guint i = 0; i < members->len; i++) {
                const KajoModLibEntry *me = g_ptr_array_index(members, i);
                if (!me || me->kind != KAJO_MOD_LIB_ARCHIVE_MEMBER || !me->archive_member)
                    continue;
                KajoModEnrichedRow *row = g_new0(KajoModEnrichedRow, 1);
                row->file_id         = df->file_id;
                row->uri             = g_strdup_printf("archive://%s#%s", df->path, me->archive_member);
                row->root_path       = g_strdup(df->root_path ? df->root_path : "");
                row->title           = g_strdup(me->name ? me->name : me->archive_member);
                row->subtitle        = g_strdup(arch_base);
                row->tags            = g_strdup_printf("%s ARCHIVE", engine_tag_name(me->engine));
                row->description     = g_strdup("");
                row->launcher_expose = TRUE;
                row->source_mtime_ns = df->mtime_ns;
                g_ptr_array_add(out_rows, row);
                added++;
            }
        }
        if (added == 0)
            g_ptr_array_add(out_rows, make_skip_marker(df));
        return TRUE;
    }

    KajoModEngineKind kind = kajo_mod_probe_filename(df->path, NULL);
    if (kind == KAJO_MOD_ENGINE_NONE) {
        g_ptr_array_add(out_rows, make_skip_marker(df));
        return TRUE;
    }

    if (kind == KAJO_MOD_ENGINE_SIDPLAYFP) {
        KajoSidHeaderInfo hdr = { 0 };
        gboolean parsed = kajo_mod_parse_sid_header_file(df->path, &hdr);
        g_autofree char *base = g_path_get_basename(df->path);

        KajoModEnrichedRow *row = g_new0(KajoModEnrichedRow, 1);
        row->file_id         = df->file_id;
        row->uri             = g_strdup(df->path);
        row->root_path       = g_strdup(df->root_path ? df->root_path : "");
        row->title           = g_strdup((parsed && hdr.title[0]) ? hdr.title : base);

        if (parsed && hdr.author[0] && hdr.released[0])
            row->subtitle = g_strdup_printf("%s • %s", hdr.author, hdr.released);
        else if (parsed && hdr.author[0])
            row->subtitle = g_strdup(hdr.author);
        else if (parsed && hdr.released[0])
            row->subtitle = g_strdup(hdr.released);
        else
            row->subtitle = g_strdup("");

        GString *tgs = g_string_new("SID");
        if (parsed && hdr.chip_model[0])
            g_string_append_printf(tgs, " %s", hdr.chip_model);
        if (parsed && hdr.video_std[0])
            g_string_append_printf(tgs, " %s", hdr.video_std);
        row->tags = g_string_free(tgs, FALSE);

        g_autofree char *stil = (index_sid_stil && hvsc_root && *hvsc_root)
            ? kajo_mod_sid_lookup_stil_summary(hvsc_root, df->path)
            : NULL;
        row->description     = g_strdup(stil ? stil : "");
        row->launcher_expose = TRUE;
        row->source_mtime_ns = df->mtime_ns;
        g_ptr_array_add(out_rows, row);
        return TRUE;
    }

    /* Amiga & tracker formats: zero description and zero sample-text noise */
    g_autofree char *base = g_path_get_basename(df->path);
    g_autofree char *ext_up = (df->ext && *df->ext) ? g_ascii_strup(df->ext, -1) : g_strdup("");
    KajoModEnrichedRow *row = g_new0(KajoModEnrichedRow, 1);
    row->file_id         = df->file_id;
    row->uri             = g_strdup(df->path);
    row->root_path       = g_strdup(df->root_path ? df->root_path : "");
    row->title           = g_strdup(base);
    row->subtitle        = g_strdup("");
    row->tags            = (ext_up[0] != '\0')
        ? g_strdup_printf("%s %s", engine_tag_name(kind), ext_up)
        : g_strdup(engine_tag_name(kind));
    row->description     = g_strdup("");
    row->launcher_expose = TRUE;
    row->source_mtime_ns = df->mtime_ns;
    g_ptr_array_add(out_rows, row);
    return TRUE;
}

typedef struct {
    GStrv    roots;
    char    *hvsc_root;
    gboolean index_sid_stil;
} ModSyncTaskData;

static void
mod_sync_task_data_free(gpointer data)
{
    ModSyncTaskData *td = data;
    if (!td)
        return;
    g_strfreev(td->roots);
    g_free(td->hvsc_root);
    g_free(td);
}

static void
mod_sync_thread(GTask        *task,
                gpointer      src G_GNUC_UNUSED,
                gpointer      task_data,
                GCancellable *cancellable)
{
    ModSyncTaskData *td = task_data;
    if (!td || !td->roots || !td->roots[0]) {
        g_task_return_int(task, 0);
        return;
    }

    kajo_index_client_ensure_running(NULL);

    for (gsize i = 0; td->roots[i]; i++) {
        if (g_cancellable_is_cancelled(cancellable)) {
            g_task_return_int(task, 0);
            return;
        }
        kajo_index_client_register_root(td->roots[i], "app:mod", NULL);
    }

    /* Only .sid headers and archives need extra app_entries beyond files.
     * Plain tracker modules (.mod, .xm, .it, ...) are queried directly from files. */
    static const char *const k_mod_enrich_exts[] = {
        "sid", "lha", "lzh", "lzx", "zip", "7z", "tar", "tgz", "gz", NULL
    };
    g_autoptr(GPtrArray) dirty = kajo_search_db_get_dirty_files_for_exts(
        NULL, "mod", (const char *const *)td->roots, k_mod_enrich_exts, NULL);
    if (!dirty || dirty->len == 0) {
        g_task_return_int(task, 0);
        return;
    }

    guint total_upserted = 0;
    g_autoptr(GPtrArray) batch = g_ptr_array_new_with_free_func(kajo_mod_enriched_row_free);

    for (guint i = 0; i < dirty->len; i++) {
        if (g_cancellable_is_cancelled(cancellable))
            break;

        const KajoDirtyFile *df = g_ptr_array_index(dirty, i);
        kajo_mod_enrich_dirty_file(df, td->hvsc_root, td->index_sid_stil, batch);

        if (batch->len >= 500 || (i + 1 == dirty->len && batch->len > 0)) {
            g_autofree KajoAppEntryInput *inputs = g_new0(KajoAppEntryInput, batch->len);
            for (guint j = 0; j < batch->len; j++) {
                const KajoModEnrichedRow *r = g_ptr_array_index(batch, j);
                inputs[j].file_id         = r->file_id;
                inputs[j].uri             = r->uri;
                inputs[j].root_path       = r->root_path;
                inputs[j].title           = r->title;
                inputs[j].subtitle        = r->subtitle;
                inputs[j].tags            = r->tags;
                inputs[j].description     = r->description;
                inputs[j].launcher_expose = r->launcher_expose;
                inputs[j].source_mtime_ns = r->source_mtime_ns;
            }
            if (kajo_index_client_upsert_app_entries("mod", inputs, batch->len, NULL))
                total_upserted += batch->len;
            g_ptr_array_set_size(batch, 0);
        }
    }

    g_task_return_int(task, (gssize)total_upserted);
}

void
kajo_mod_index_sync_roots_async(const char *const *roots,
                                const char        *hvsc_root,
                                gboolean           index_sid_stil,
                                GCancellable      *cancellable,
                                GAsyncReadyCallback callback,
                                gpointer           user_data)
{
    ModSyncTaskData *td = g_new0(ModSyncTaskData, 1);
    td->roots          = roots ? g_strdupv((GStrv)roots) : NULL;
    td->hvsc_root      = g_strdup(hvsc_root ? hvsc_root : "");
    td->index_sid_stil = index_sid_stil;

    g_autoptr(GTask) task = g_task_new(NULL, cancellable, callback, user_data);
    g_task_set_task_data(task, td, mod_sync_task_data_free);
    g_task_run_in_thread(task, mod_sync_thread);
}

guint
kajo_mod_index_sync_roots_finish(GAsyncResult *res, GError **err)
{
    gssize v = g_task_propagate_int(G_TASK(res), err);
    return (v > 0) ? (guint)v : 0u;
}
