#include "../src/mod/mod_index_enrich.h"
#include "../src/common/kajo_search_db.h"

#include <archive.h>
#include <archive_entry.h>
#include <glib/gstdio.h>
#include <sqlite3.h>
#include <stdlib.h>
#include <string.h>

static void
build_psid_v2_header(guint8     *buf124,
                     const char *title,
                     const char *author,
                     const char *released,
                     guint16     songs,
                     guint16     start_song,
                     guint16     flags)
{
    memset(buf124, 0, 124);
    memcpy(buf124, "PSID", 4);
    buf124[0x04] = 0x00;
    buf124[0x05] = 0x02; /* version 2 */
    buf124[0x06] = 0x00;
    buf124[0x07] = 0x7C; /* data offset = 124 */
    buf124[0x0E] = (guint8)(songs >> 8);
    buf124[0x0F] = (guint8)(songs & 0xFF);
    buf124[0x10] = (guint8)(start_song >> 8);
    buf124[0x11] = (guint8)(start_song & 0xFF);
    if (title)
        memcpy(buf124 + 0x16, title, MIN(strlen(title), (gsize)32));
    if (author)
        memcpy(buf124 + 0x36, author, MIN(strlen(author), (gsize)32));
    if (released)
        memcpy(buf124 + 0x56, released, MIN(strlen(released), (gsize)32));
    buf124[0x76] = (guint8)(flags >> 8);
    buf124[0x77] = (guint8)(flags & 0xFF);
}

static void
rm_tree(const char *path)
{
    if (!path) return;
    if (g_file_test(path, G_FILE_TEST_IS_DIR)) {
        GDir *d = g_dir_open(path, 0, NULL);
        if (d) {
            const char *name;
            while ((name = g_dir_read_name(d)) != NULL) {
                g_autofree char *sub = g_build_filename(path, name, NULL);
                rm_tree(sub);
            }
            g_dir_close(d);
        }
        g_rmdir(path);
    } else {
        g_unlink(path);
    }
}

static gboolean
write_test_zip(const char *zip_path, const char *mem1, const char *data1,
               const char *mem2, const char *data2)
{
    struct archive *a = archive_write_new();
    if (!a) return FALSE;
    archive_write_set_format_zip(a);
    if (archive_write_open_filename(a, zip_path) != ARCHIVE_OK) {
        archive_write_free(a);
        return FALSE;
    }

    const char *names[2] = { mem1, mem2 };
    const char *datas[2] = { data1, data2 };
    for (int i = 0; i < 2; i++) {
        if (!names[i]) continue;
        struct archive_entry *e = archive_entry_new();
        archive_entry_set_pathname(e, names[i]);
        gsize len = datas[i] ? strlen(datas[i]) : 0;
        archive_entry_set_size(e, (la_int64_t)len);
        archive_entry_set_filetype(e, AE_IFREG);
        archive_entry_set_perm(e, 0644);
        archive_write_header(a, e);
        if (len > 0)
            archive_write_data(a, datas[i], len);
        archive_entry_free(e);
    }

    archive_write_close(a);
    archive_write_free(a);
    return TRUE;
}

static gint64
count_sql_rows(sqlite3 *db, const char *table)
{
    g_autofree char *sql = g_strdup_printf("SELECT COUNT(*) FROM %s;", table);
    sqlite3_stmt *stmt = NULL;
    g_assert_cmpint(sqlite3_prepare_v2(db, sql, -1, &stmt, NULL), ==, SQLITE_OK);
    g_assert_cmpint(sqlite3_step(stmt), ==, SQLITE_ROW);
    gint64 n = sqlite3_column_int64(stmt, 0);
    sqlite3_finalize(stmt);
    return n;
}

static void
test_sid_header_v2_parser(void)
{
    guint8 buf[124];
    /* flags: vid=1 (PAL -> 0x04), sid=1 (MOS6581 -> 0x10) => 0x0014 */
    build_psid_v2_header(buf,
                         "Ocean Loader\xF6", /* Latin-1 0xF6 -> ö */
                         "Martin Galway",
                         "1986 Imagine",
                         4, 2, 0x0014);

    KajoSidHeaderInfo hdr = { 0 };
    g_assert_true(kajo_mod_parse_sid_header_bytes(buf, sizeof(buf), &hdr));
    g_assert_cmpuint(hdr.version, ==, 2);
    g_assert_cmpuint(hdr.songs, ==, 4);
    g_assert_cmpuint(hdr.start_song, ==, 2);
    g_assert_cmpstr(hdr.title, ==, "Ocean Loaderö");
    g_assert_cmpstr(hdr.author, ==, "Martin Galway");
    g_assert_cmpstr(hdr.released, ==, "1986 Imagine");
    g_assert_cmpstr(hdr.video_std, ==, "PAL");
    g_assert_cmpstr(hdr.chip_model, ==, "MOS6581");

    /* Truncated / non-SID rejected */
    g_assert_false(kajo_mod_parse_sid_header_bytes(buf, 64, &hdr));
    buf[0] = 'X';
    g_assert_false(kajo_mod_parse_sid_header_bytes(buf, sizeof(buf), &hdr));
}

static void
test_enrich_sid_mod_and_skip(void)
{
    g_autoptr(GError) err = NULL;
    g_autofree char *tmp = g_dir_make_tmp("kajo-mod-idx-XXXXXX", &err);
    g_assert_no_error(err);

    g_autofree char *db_path  = g_build_filename(tmp, "search.db", NULL);
    g_autofree char *sid_path = g_build_filename(tmp, "Ocean_Loader.sid", NULL);
    g_autofree char *mod_path = g_build_filename(tmp, "mod.space_debris", NULL);
    g_autofree char *txt_path = g_build_filename(tmp, "readme_notes.txt", NULL);

    /* Write PSID v2 file */
    guint8 sid_bytes[130];
    build_psid_v2_header(sid_bytes,
                         "Ocean Loader 2",
                         "Martin Galway",
                         "1986 Imagine",
                         1, 1, (2u << 2) | (2u << 4)); /* NTSC + MOS8580 */
    memset(sid_bytes + 124, 0xEA, 6);
    g_assert_true(g_file_set_contents(sid_path, (const char *)sid_bytes, sizeof(sid_bytes), &err));
    g_assert_no_error(err);

    /* Write tracker module with sample-text noise that MUST NOT enter description */
    const char *mod_payload = "M.K. sample_01 greets to everybody in 1991!";
    g_assert_true(g_file_set_contents(mod_path, mod_payload, (gssize)strlen(mod_payload), &err));
    g_assert_no_error(err);

    /* Write non-playable text file */
    g_assert_true(g_file_set_contents(txt_path, "not audio", 9, &err));
    g_assert_no_error(err);

    sqlite3 *db = kajo_search_db_open_rw(db_path, &err);
    g_assert_no_error(err);
    g_assert_nonnull(db);

    gint64 root_id = 0;
    g_assert_true(kajo_search_db_ensure_root(db, tmp, "app:mod", &root_id, &err));
    g_assert_no_error(err);

    gint64 f_sid = 0, f_mod = 0, f_txt = 0;
    g_assert_true(kajo_search_db_upsert_file(
        db, root_id, sid_path, tmp, "Ocean_Loader.sid", "sid", 130, 1001, 1, FALSE, &f_sid, &err));
    g_assert_true(kajo_search_db_upsert_file(
        db, root_id, mod_path, tmp, "mod.space_debris", "mod", 43, 1002, 2, FALSE, &f_mod, &err));
    g_assert_true(kajo_search_db_upsert_file(
        db, root_id, txt_path, tmp, "readme_notes.txt", "txt", 9, 1003, 3, FALSE, &f_txt, &err));

    static const char *const k_exts[] = { "sid", "lha", "zip", NULL };
    g_autoptr(GPtrArray) dirty_exts = kajo_search_db_get_dirty_files_for_exts(
        db_path, "mod", NULL, k_exts, &err);
    g_assert_no_error(err);
    g_assert_cmpuint(dirty_exts->len, ==, 1);
    const KajoDirtyFile *df_sid_only = g_ptr_array_index(dirty_exts, 0);
    g_assert_cmpstr(df_sid_only->path, ==, sid_path);

    g_autoptr(GPtrArray) dirty = kajo_search_db_get_dirty_files(db_path, "mod", NULL, &err);
    g_assert_no_error(err);
    g_assert_cmpuint(dirty->len, ==, 3);

    g_autoptr(GPtrArray) enriched = g_ptr_array_new_with_free_func(kajo_mod_enriched_row_free);
    for (guint i = 0; i < dirty->len; i++) {
        const KajoDirtyFile *df = g_ptr_array_index(dirty, i);
        g_assert_true(kajo_mod_enrich_dirty_file(df, tmp, FALSE, enriched));
    }
    g_assert_cmpuint(enriched->len, ==, 3);

    g_autofree KajoAppEntryInput *inputs = g_new0(KajoAppEntryInput, enriched->len);
    gboolean saw_sid = FALSE, saw_mod = FALSE, saw_skip = FALSE;
    for (guint i = 0; i < enriched->len; i++) {
        const KajoModEnrichedRow *r = g_ptr_array_index(enriched, i);
        if (g_strcmp0(r->uri, sid_path) == 0) {
            saw_sid = TRUE;
            g_assert_true(r->launcher_expose);
            g_assert_cmpstr(r->title, ==, "Ocean Loader 2");
            g_assert_cmpstr(r->subtitle, ==, "Martin Galway • 1986 Imagine");
            g_assert_nonnull(strstr(r->tags, "SID"));
            g_assert_nonnull(strstr(r->tags, "MOS8580"));
            g_assert_nonnull(strstr(r->tags, "NTSC"));
            g_assert_cmpstr(r->description, ==, ""); /* index_sid_stil == FALSE */
        } else if (g_strcmp0(r->uri, mod_path) == 0) {
            saw_mod = TRUE;
            g_assert_true(r->launcher_expose);
            g_assert_cmpstr(r->description, ==, "");
            g_assert_cmpstr(r->subtitle, ==, "");
            g_assert_cmpstr(r->tags, !=, "SKIP");
        } else if (g_strcmp0(r->uri, txt_path) == 0) {
            saw_skip = TRUE;
            g_assert_false(r->launcher_expose);
            g_assert_cmpstr(r->tags, ==, "SKIP");
        }
        inputs[i].file_id         = r->file_id;
        inputs[i].uri             = r->uri;
        inputs[i].root_path       = r->root_path;
        inputs[i].title           = r->title;
        inputs[i].subtitle        = r->subtitle;
        inputs[i].tags            = r->tags;
        inputs[i].description     = r->description;
        inputs[i].launcher_expose = r->launcher_expose;
        inputs[i].source_mtime_ns = r->source_mtime_ns;
    }
    g_assert_true(saw_sid && saw_mod && saw_skip);

    g_assert_true(kajo_search_db_upsert_app_entries(db, "mod", inputs, enriched->len, &err));
    g_assert_no_error(err);

    /* Non-playable SKIP entry must not show up in domain="mod" query */
    KajoSearchQuery q_skip = {
        .domain = "mod", .query = "readme_notes", .include_files = TRUE, .limit = 20
    };
    g_autoptr(GPtrArray) skip_hits = kajo_search_db_query(db_path, &q_skip, &err);
    g_assert_no_error(err);
    g_assert_cmpuint(skip_hits->len, ==, 0);

    /* SID searchable by artist + chip qualifier */
    KajoSearchQuery q_galway = {
        .domain = "mod", .query = "artist:galway chip:8580", .include_files = TRUE, .limit = 20
    };
    g_autoptr(GPtrArray) sid_hits = kajo_search_db_query(db_path, &q_galway, &err);
    g_assert_no_error(err);
    g_assert_cmpuint(sid_hits->len, ==, 1);
    KajoSearchResult *sr = g_ptr_array_index(sid_hits, 0);
    g_assert_cmpstr(sr->uri, ==, sid_path);
    g_assert_cmpstr(sr->title, ==, "Ocean Loader 2");

    /* Plain module stored only in files (no app_entries row) is searchable in domain="mod" */
    g_autofree char *raw_mod = g_build_filename(tmp, "mod.ocean_raw_track", NULL);
    gint64 f_raw = 0;
    g_assert_true(kajo_search_db_upsert_file(
        db, root_id, raw_mod, tmp, "mod.ocean_raw_track", "ocean_raw_track", 4, 1004, 4, FALSE, &f_raw, &err));
    KajoSearchQuery q_raw = {
        .domain = "mod", .query = "ocean_raw_track", .include_files = TRUE, .limit = 20
    };
    g_autoptr(GPtrArray) raw_hits = kajo_search_db_query(db_path, &q_raw, &err);
    g_assert_no_error(err);
    g_assert_cmpuint(raw_hits->len, ==, 1);
    KajoSearchResult *rr = g_ptr_array_index(raw_hits, 0);
    g_assert_cmpstr(rr->uri, ==, raw_mod);

    sqlite3_close(db);
    rm_tree(tmp);
}

static void
test_archive_cascade_cleanup(void)
{
    g_autoptr(GError) err = NULL;
    g_autofree char *tmp = g_dir_make_tmp("kajo-mod-arch-XXXXXX", &err);
    g_assert_no_error(err);

    g_autofree char *db_path  = g_build_filename(tmp, "search.db", NULL);
    g_autofree char *zip_path = g_build_filename(tmp, "delitracker_pack.zip", NULL);

    g_assert_true(write_test_zip(
        zip_path,
        "pack/mod.ocean_theme", "M.K. fake module header",
        "pack/readme.txt", "ignore this readme"));

    sqlite3 *db = kajo_search_db_open_rw(db_path, &err);
    g_assert_no_error(err);

    gint64 root_id = 0, file_id = 0;
    g_assert_true(kajo_search_db_ensure_root(db, tmp, "app:mod", &root_id, &err));
    g_assert_true(kajo_search_db_upsert_file(
        db, root_id, zip_path, tmp, "delitracker_pack.zip", "zip", 256, 2002, 42, FALSE,
        &file_id, &err));

    g_autoptr(GPtrArray) dirty = kajo_search_db_get_dirty_files(db_path, "mod", NULL, &err);
    g_assert_no_error(err);
    g_assert_cmpuint(dirty->len, ==, 1);

    g_autoptr(GPtrArray) enriched = g_ptr_array_new_with_free_func(kajo_mod_enriched_row_free);
    const KajoDirtyFile *df = g_ptr_array_index(dirty, 0);
    g_assert_true(kajo_mod_enrich_dirty_file(df, NULL, FALSE, enriched));
    /* Only the playable module inside zip is indexed, readme.txt ignored */
    g_assert_cmpuint(enriched->len, ==, 1);

    const KajoModEnrichedRow *r = g_ptr_array_index(enriched, 0);
    g_autofree char *expected_uri = g_strdup_printf("archive://%s#pack/mod.ocean_theme", zip_path);
    g_assert_cmpstr(r->uri, ==, expected_uri);
    g_assert_true(r->launcher_expose);

    KajoAppEntryInput in = {
        .file_id         = r->file_id,
        .uri             = r->uri,
        .root_path       = r->root_path,
        .title           = r->title,
        .subtitle        = r->subtitle,
        .tags            = r->tags,
        .description     = r->description,
        .launcher_expose = r->launcher_expose,
        .source_mtime_ns = r->source_mtime_ns,
    };
    g_assert_true(kajo_search_db_upsert_app_entries(db, "mod", &in, 1, &err));

    KajoSearchQuery q = { .domain = "mod", .query = "ocean", .include_files = TRUE, .limit = 20 };
    g_autoptr(GPtrArray) hits = kajo_search_db_query(db_path, &q, &err);
    g_assert_no_error(err);
    g_assert_cmpuint(hits->len, ==, 1);
    KajoSearchResult *hit = g_ptr_array_index(hits, 0);
    g_assert_cmpstr(hit->uri, ==, expected_uri);

    /* Delete backing archive file -> ON DELETE CASCADE + AFTER DELETE triggers must purge FTS! */
    g_assert_true(kajo_search_db_delete_file_by_path(db, zip_path, &err));
    g_assert_no_error(err);

    g_autoptr(GPtrArray) after_hits = kajo_search_db_query(db_path, &q, &err);
    g_assert_no_error(err);
    g_assert_cmpuint(after_hits->len, ==, 0);
    g_assert_cmpint(count_sql_rows(db, "files"), ==, 0);
    g_assert_cmpint(count_sql_rows(db, "app_entries"), ==, 0);
    g_assert_cmpint(count_sql_rows(db, "fts_docs"), ==, 0);
    g_assert_cmpint(count_sql_rows(db, "fts_trigram"), ==, 0);

    sqlite3_close(db);
    rm_tree(tmp);
}

static int
cmp_int64_asc(const void *a, const void *b)
{
    gint64 va = *(const gint64 *)a;
    gint64 vb = *(const gint64 *)b;
    return (va > vb) - (va < vb);
}

static void
test_60k_mod_search_latency(void)
{
    g_autoptr(GError) err = NULL;
    g_autofree char *tmp = g_dir_make_tmp("kajo-mod-60k-XXXXXX", &err);
    g_assert_no_error(err);

    g_autofree char *db_path = g_build_filename(tmp, "search60k.db", NULL);
    sqlite3 *db = kajo_search_db_open_rw(db_path, &err);
    g_assert_no_error(err);

    gint64 root_id = 0;
    g_assert_true(kajo_search_db_ensure_root(db, "/music/hvsc", "app:mod", &root_id, &err));

    g_assert_cmpint(sqlite3_exec(db, "BEGIN IMMEDIATE;", NULL, NULL, NULL), ==, SQLITE_OK);

    sqlite3_stmt *ins_file = NULL;
    g_assert_cmpint(sqlite3_prepare_v2(
        db,
        "INSERT INTO files(root_id, path, dir_path, name, ext, size, mtime_ns, inode, is_dir) "
        "VALUES (?1, ?2, ?3, ?4, 'sid', 4096, 12345, ?5, 0);",
        -1, &ins_file, NULL), ==, SQLITE_OK);

    sqlite3_stmt *ins_app = NULL;
    g_assert_cmpint(sqlite3_prepare_v2(
        db,
        "INSERT INTO app_entries(file_id, domain, uri, root_path, title, subtitle, tags, description, launcher_expose, source_mtime_ns) "
        "VALUES (?1, 'mod', ?2, '/music/hvsc', ?3, ?4, 'SID MOS6581 PAL', '', 1, 12345);",
        -1, &ins_app, NULL), ==, SQLITE_OK);

    for (int i = 0; i < 60000; i++) {
        gboolean is_hit = (i % 3000 == 123); /* 20 hits */
        char path[160], name[64], title[64], sub[96];
        g_snprintf(name, sizeof(name), is_hit ? "Ocean_Loader_%05d.sid" : "Track_%05d.sid", i);
        g_snprintf(path, sizeof(path), "/music/hvsc/MUSICIANS/G/Galway_Martin/%s", name);
        g_snprintf(title, sizeof(title), is_hit ? "Ocean Loader #%d" : "Tune Number %d", i);
        g_snprintf(sub, sizeof(sub), is_hit ? "Martin Galway • 1986 Imagine" : "Composer_%04d • 1989 Demo", i % 1000);

        sqlite3_reset(ins_file);
        sqlite3_bind_int64(ins_file, 1, root_id);
        sqlite3_bind_text(ins_file, 2, path, -1, SQLITE_STATIC);
        sqlite3_bind_text(ins_file, 3, "/music/hvsc/MUSICIANS/G/Galway_Martin", -1, SQLITE_STATIC);
        sqlite3_bind_text(ins_file, 4, name, -1, SQLITE_STATIC);
        sqlite3_bind_int64(ins_file, 5, (sqlite3_int64)i + 1);
        g_assert_cmpint(sqlite3_step(ins_file), ==, SQLITE_DONE);

        gint64 fid = sqlite3_last_insert_rowid(db);
        sqlite3_reset(ins_app);
        sqlite3_bind_int64(ins_app, 1, fid);
        sqlite3_bind_text(ins_app, 2, path, -1, SQLITE_STATIC);
        sqlite3_bind_text(ins_app, 3, title, -1, SQLITE_STATIC);
        sqlite3_bind_text(ins_app, 4, sub, -1, SQLITE_STATIC);
        g_assert_cmpint(sqlite3_step(ins_app), ==, SQLITE_DONE);
    }

    sqlite3_finalize(ins_file);
    sqlite3_finalize(ins_app);
    g_assert_cmpint(sqlite3_exec(db, "COMMIT;", NULL, NULL, NULL), ==, SQLITE_OK);
    sqlite3_close(db);

    KajoSearchQuery q = {
        .domain = "mod", .query = "ocean", .include_files = TRUE, .limit = 50
    };

    /* Warm page cache once */
    g_autoptr(GPtrArray) warm = kajo_search_db_query(db_path, &q, &err);
    g_assert_no_error(err);
    g_assert_cmpuint(warm->len, ==, 20);

    gint64 samples[5] = { 0 };
    for (int run = 0; run < 5; run++) {
        gint64 t0 = g_get_monotonic_time();
        g_autoptr(GPtrArray) res = kajo_search_db_query(db_path, &q, &err);
        gint64 t1 = g_get_monotonic_time();
        g_assert_no_error(err);
        g_assert_cmpuint(res->len, ==, 20);
        samples[run] = t1 - t0;
    }

    qsort(samples, 5, sizeof(gint64), cmp_int64_asc);
    gint64 median_us = samples[2];
#if defined(__SANITIZE_ADDRESS__)
    const gint64 limit_us = 150000;
#else
    const gint64 limit_us = 15000;
#endif
    g_test_message("mod-index 60,000-entry FTS query 'ocean' median latency: %" G_GINT64_FORMAT
                   " us (limit %" G_GINT64_FORMAT " us)",
                   median_us, limit_us);
    g_assert_cmpint(median_us, <, limit_us);

    rm_tree(tmp);
}

int
main(int argc, char *argv[])
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/mod-index/sid-header-v2-parser", test_sid_header_v2_parser);
    g_test_add_func("/mod-index/enrich-sid-mod-skip", test_enrich_sid_mod_and_skip);
    g_test_add_func("/mod-index/archive-cascade-cleanup", test_archive_cascade_cleanup);
    g_test_add_func("/mod-index/60k-fts-latency", test_60k_mod_search_latency);
    return g_test_run();
}
