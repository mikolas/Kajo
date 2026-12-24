#include <gio/gio.h>
#include <glib/gstdio.h>
#include <string.h>

#include "../src/common/kajo_search_db.h"

static void
rm_rf_dir(const char *path)
{
    if (!path || !g_file_test(path, G_FILE_TEST_EXISTS))
        return;
    GDir *d = g_dir_open(path, 0, NULL);
    if (d) {
        const char *nm;
        while ((nm = g_dir_read_name(d)) != NULL) {
            g_autofree char *sub = g_build_filename(path, nm, NULL);
            if (g_file_test(sub, G_FILE_TEST_IS_DIR) && !g_file_test(sub, G_FILE_TEST_IS_SYMLINK))
                rm_rf_dir(sub);
            else
                g_unlink(sub);
        }
        g_dir_close(d);
    }
    g_rmdir(path);
}

static void
test_fts_ranking_utf8_trigram_qualifiers(void)
{
    g_autofree char *tmp = g_dir_make_tmp("kajo-searchdb-XXXXXX", NULL);
    g_autofree char *dbp = g_build_filename(tmp, "index.db", NULL);

    g_autoptr(GError) err = NULL;
    sqlite3 *db = kajo_search_db_open_rw(dbp, &err);
    g_assert_no_error(err);
    g_assert_nonnull(db);

    gint64 rid = 0;
    g_assert_true(kajo_search_db_ensure_root(db, "/music", "app:mod", &rid, &err));

    gint64 fid1 = 0, fid2 = 0, fid3 = 0;
    g_assert_true(kajo_search_db_upsert_file(
        db, rid, "/music/Ocean_Loader_1.sid", "/music", "Ocean_Loader_1.sid",
        "sid", 4096, 1000, 1, FALSE, &fid1, &err));
    g_assert_true(kajo_search_db_upsert_file(
        db, rid, "/music/Wizball.sid", "/music", "Wizball.sid",
        "sid", 8192, 2000, 2, FALSE, &fid2, &err));
    g_assert_true(kajo_search_db_upsert_file(
        db, rid, "/music/Turrican_II.mod", "/music", "Turrican_II.mod",
        "mod", 99000, 3000, 3, FALSE, &fid3, &err));

    const KajoAppEntryInput entries[3] = {
        {
            .file_id = fid1, .uri = "/music/Ocean_Loader_1.sid", .root_path = "/music",
            .title = "Ocean Loader 1", .subtitle = "Martin Galway • 1988 Ocean",
            .tags = "SID MOS6581 PAL", .description = "",
            .launcher_expose = TRUE, .source_mtime_ns = 1000,
        },
        {
            .file_id = fid2, .uri = "/music/Wizball.sid", .root_path = "/music",
            .title = "Wizball", .subtitle = "Martin Galway • 1987 Ocean",
            .tags = "SID MOS8580 PAL", .description = "",
            .launcher_expose = TRUE, .source_mtime_ns = 2000,
        },
        {
            .file_id = fid3, .uri = "/music/Turrican_II.mod", .root_path = "/music",
            .title = "Turrican II Intro", .subtitle = "Chris Hülsbeck • 1991",
            .tags = "UADE MOD", .description = "ocean reference in liner note only",
            .launcher_expose = TRUE, .source_mtime_ns = 3000,
        },
    };
    g_assert_true(kajo_search_db_upsert_app_entries(db, "mod", entries, 3, &err));

    /* 1. FTS5 BM25 ranking + deduplication across file & app rows */
    KajoSearchQuery q = { .query = "ocean", .include_files = TRUE, .limit = 20 };
    g_autoptr(GPtrArray) hits = kajo_search_db_query(dbp, &q, &err);
    g_assert_no_error(err);
    g_assert_cmpuint(hits->len, ==, 3);
    /* Ocean Loader 1 (name+title match) must beat Turrican (description-only match) */
    const KajoSearchResult *top = g_ptr_array_index(hits, 0);
    const KajoSearchResult *last = g_ptr_array_index(hits, 2);
    g_assert_cmpstr(top->title, ==, "Ocean Loader 1");
    g_assert_cmpstr(last->title, ==, "Turrican II Intro");
    g_assert_cmpstr(top->domain, ==, "mod");

    /* 2. UTF-8 diacritic folding ("hulsbeck" -> "Chris Hülsbeck") */
    KajoSearchQuery q_utf = { .query = "hulsbeck", .include_files = TRUE, .limit = 10 };
    g_autoptr(GPtrArray) utf_hits = kajo_search_db_query(dbp, &q_utf, &err);
    g_assert_cmpuint(utf_hits->len, ==, 1);
    g_assert_cmpstr(((KajoSearchResult *)g_ptr_array_index(utf_hits, 0))->title, ==, "Turrican II Intro");

    /* 3. Trigram substring matching ("rican" inside "Turrican", "6581" inside MOS6581) */
    KajoSearchQuery q_tri = { .query = "rican", .include_files = TRUE, .limit = 10 };
    g_autoptr(GPtrArray) tri_hits = kajo_search_db_query(dbp, &q_tri, &err);
    g_assert_cmpuint(tri_hits->len, ==, 1);

    /* 4. Field qualifiers (ext:, chip:, artist:, in:) */
    KajoSearchQuery q_qual = { .query = "galway ext:sid chip:8580 in:music", .include_files = TRUE, .limit = 10 };
    g_autoptr(GPtrArray) q_hits = kajo_search_db_query(dbp, &q_qual, &err);
    g_assert_cmpuint(q_hits->len, ==, 1);
    g_assert_cmpstr(((KajoSearchResult *)g_ptr_array_index(q_hits, 0))->title, ==, "Wizball");

    /* 5. Dirty file detection (mtime change & new un-enriched file) */
    g_assert_true(kajo_search_db_upsert_file(
        db, rid, "/music/Wizball.sid", "/music", "Wizball.sid",
        "sid", 8192, 2005, 2, FALSE, &fid2, &err));
    const char *roots[2] = { "/music", NULL };
    g_autoptr(GPtrArray) dirty = kajo_search_db_get_dirty_files(dbp, "mod", roots, &err);
    g_assert_cmpuint(dirty->len, ==, 1);
    g_assert_cmpstr(((KajoDirtyFile *)g_ptr_array_index(dirty, 0))->name, ==, "Wizball.sid");

    /* 6. ON DELETE CASCADE removes app_entries AND triggers clean FTS5/trigram ghosts */
    g_assert_true(kajo_search_db_delete_file_by_path(db, "/music/Wizball.sid", &err));
    KajoSearchQuery q_gone = { .query = "Wizball", .include_files = TRUE, .limit = 10 };
    g_autoptr(GPtrArray) gone = kajo_search_db_query(dbp, &q_gone, &err);
    g_assert_cmpuint(gone->len, ==, 0);

    KajoSearchQuery q_gone_tri = { .query = "izbal", .include_files = TRUE, .limit = 10 };
    g_autoptr(GPtrArray) gone_tri = kajo_search_db_query(dbp, &q_gone_tri, &err);
    g_assert_cmpuint(gone_tri->len, ==, 0);

    sqlite3_close(db);
    rm_rf_dir(tmp);
}

static gboolean
wait_for_query_count(const char *db_path, const char *query, guint expected, int timeout_ms)
{
    gint64 deadline = g_get_monotonic_time() + (gint64)timeout_ms * 1000LL;
    while (g_get_monotonic_time() < deadline) {
        KajoSearchQuery sq = { .query = query, .include_files = TRUE, .include_dirs = TRUE, .limit = 20 };
        g_autoptr(GPtrArray) hits = kajo_search_db_query(db_path, &sq, NULL);
        if (hits && hits->len == expected)
            return TRUE;
        g_usleep(60000);
    }
    return FALSE;
}

static void
test_live_indexd_inotify_and_ipc(void)
{
    const char *daemon_bin = g_getenv("KAJO_INDEXD_BIN");
    g_assert_nonnull(daemon_bin);
    g_assert_true(g_file_test(daemon_bin, G_FILE_TEST_IS_EXECUTABLE));

    g_autofree char *tmp = g_dir_make_tmp("kajo-indexd-test-XXXXXX", NULL);
    g_autofree char *root_dir = g_build_filename(tmp, "root", NULL);
    g_autofree char *ignored_dir = g_build_filename(root_dir, ".git", NULL);
    g_autofree char *db_path = g_build_filename(tmp, "index.db", NULL);
    g_autofree char *sock_path = g_build_filename(tmp, "index.sock", NULL);
    g_mkdir_with_parents(ignored_dir, 0755);

    g_autofree char *init_file = g_build_filename(root_dir, "initial_note.txt", NULL);
    g_autofree char *ignored_file = g_build_filename(ignored_dir, "HEAD", NULL);
    g_assert_true(g_file_set_contents(init_file, "hello", -1, NULL));
    g_assert_true(g_file_set_contents(ignored_file, "ref", -1, NULL));

    g_setenv("KAJO_INDEX_SOCKET", sock_path, TRUE);

    const char *argv[] = {
        daemon_bin, "--db", db_path, "--socket", sock_path, "--root", root_dir, NULL
    };
    g_autoptr(GError) err = NULL;
    g_autoptr(GSubprocess) proc = g_subprocess_newv(
        argv, G_SUBPROCESS_FLAGS_STDERR_SILENCE | G_SUBPROCESS_FLAGS_STDOUT_SILENCE, &err);
    g_assert_no_error(err);
    g_assert_nonnull(proc);

    /* Wait up to 3s for daemon socket readiness & initial chunked walk completion */
    g_autoptr(KajoIndexStatus) st = NULL;
    for (int i = 0; i < 60; i++) {
        g_clear_pointer(&st, kajo_index_status_free);
        st = kajo_index_client_get_status(NULL);
        if (st && st->online && !st->scanning)
            break;
        g_usleep(50000);
    }
    g_assert_nonnull(st);
    g_assert_true(st->online);
    g_assert_false(st->scanning);
    g_assert_cmpint(st->files_count, ==, 1); /* .git/HEAD ignored */

    /* Register an extra app:mod root asynchronously and wait for progressive scan */
    g_autofree char *mod_dir = g_build_filename(tmp, "mods", NULL);
    g_autofree char *mod_nested = g_build_filename(mod_dir, "Amiga", NULL);
    g_mkdir_with_parents(mod_nested, 0755);
    g_autofree char *mod_file = g_build_filename(mod_nested, "Ocean_Wave.mod", NULL);
    g_assert_true(g_file_set_contents(mod_file, "M.K.", 4, NULL));

    g_assert_true(kajo_index_client_register_root(mod_dir, "app:mod", &err));
    g_assert_no_error(err);
    g_assert_true(wait_for_query_count(db_path, "Ocean_Wave", 1, 2500));

    /* Wait for scan completion, then verify repeated register_root is idempotent (no restart) */
    g_autoptr(KajoIndexStatus) st_mod = NULL;
    for (int i = 0; i < 40; i++) {
        g_clear_pointer(&st_mod, kajo_index_status_free);
        st_mod = kajo_index_client_get_status(NULL);
        if (st_mod && st_mod->online && !st_mod->scanning)
            break;
        g_usleep(50000);
    }
    g_assert_nonnull(st_mod);
    g_assert_false(st_mod->scanning);
    g_assert_true(kajo_index_client_register_root(mod_dir, "app:mod", &err));
    g_assert_no_error(err);
    g_autoptr(KajoIndexStatus) st_idem = kajo_index_client_get_status(NULL);
    g_assert_nonnull(st_idem);
    g_assert_true(st_idem->online);
    g_assert_false(st_idem->scanning);

    /* Create a new file -> verify inotify catches & debounces it */
    g_autofree char *created = g_build_filename(root_dir, "Sanxion_Remix.sid", NULL);
    g_assert_true(g_file_set_contents(created, "PSID", 4, NULL));
    g_assert_true(wait_for_query_count(db_path, "Sanxion", 1, 2500));

    /* Rename file -> old name disappears, new name searchable */
    g_autofree char *renamed = g_build_filename(root_dir, "Delta_Load.sid", NULL);
    g_assert_cmpint(g_rename(created, renamed), ==, 0);
    g_assert_true(wait_for_query_count(db_path, "Delta_Load", 1, 2500));
    g_assert_true(wait_for_query_count(db_path, "Sanxion", 0, 2500));

    /* Delete file -> disappears from index */
    g_assert_cmpint(g_unlink(renamed), ==, 0);
    g_assert_true(wait_for_query_count(db_path, "Delta_Load", 0, 2500));

    /* Clean shutdown */
    g_subprocess_send_signal(proc, SIGTERM);
    g_assert_true(g_subprocess_wait(proc, NULL, &err));
    g_assert_no_error(err);

    g_unsetenv("KAJO_INDEX_SOCKET");
    rm_rf_dir(tmp);
}

int
main(int argc, char *argv[])
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/search-db/fts-utf8-trigram-qualifiers-cascade", test_fts_ranking_utf8_trigram_qualifiers);
    g_test_add_func("/search-db/live-indexd-inotify-ipc", test_live_indexd_inotify_and_ipc);
    return g_test_run();
}
