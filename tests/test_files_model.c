#define _DEFAULT_SOURCE
#include <glib.h>
#include <glib/gstdio.h>
#include <gio/gio.h>
#include <archive.h>
#include <archive_entry.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>
#include <stdlib.h>
#include "../src/files/files_model.h"
#include "../src/files/files_network.h"
#include "../src/files/files_dnd.h"
#include "../src/files/files_ops.h"
#include "../src/files/files_ops_private.h"
#include "../src/files/files_diskimage.h"

static void
test_format_size(void)
{
    g_autofree char *s_dir = kajo_files_format_size(4096, TRUE);
    g_assert_cmpstr(s_dir, ==, "[ FOLDER ]");

    g_autofree char *s_b = kajo_files_format_size(512, FALSE);
    g_assert_cmpstr(s_b, ==, "512 B");

    g_autofree char *s_kb = kajo_files_format_size(1536, FALSE);
    g_assert_cmpstr(s_kb, ==, "1.5 KB");

    g_autofree char *s_mb = kajo_files_format_size(5ULL * 1024ULL * 1024ULL, FALSE);
    g_assert_cmpstr(s_mb, ==, "5.0 MB");

    g_autofree char *s_gb = kajo_files_format_size(2ULL * 1024ULL * 1024ULL * 1024ULL, FALSE);
    g_assert_cmpstr(s_gb, ==, "2.00 GB");
}

static void
test_format_permissions(void)
{
    g_autofree char *p_file = kajo_files_format_permissions(0644, FALSE, FALSE);
    g_assert_cmpstr(p_file, ==, "-rw-r--r-- (0644)");

    g_autofree char *p_dir = kajo_files_format_permissions(0755, TRUE, FALSE);
    g_assert_cmpstr(p_dir, ==, "drwxr-xr-x (0755)");

    g_autofree char *p_sym = kajo_files_format_permissions(0777, FALSE, TRUE);
    g_assert_cmpstr(p_sym, ==, "lrwxrwxrwx (0777)");
}

static void
test_sorting_and_filtering(void)
{
    g_autoptr(KajoFileItem) dir_b = kajo_file_item_new_manual(
        NULL, "src", "src", "inode/directory", 4096, 1000, 0755, TRUE, FALSE
    );
    g_autoptr(KajoFileItem) dir_a = kajo_file_item_new_manual(
        NULL, "build", "build", "inode/directory", 4096, 2000, 0755, TRUE, FALSE
    );
    g_autoptr(KajoFileItem) file_z = kajo_file_item_new_manual(
        NULL, "zeta.c", "zeta.c", "text/x-csrc", 2048, 3000, 0644, FALSE, FALSE
    );
    g_autoptr(KajoFileItem) file_a = kajo_file_item_new_manual(
        NULL, "alpha.md", "alpha.md", "text/markdown", 16384, 500, 0644, FALSE, FALSE
    );
    g_autoptr(KajoFileItem) file_hidden = kajo_file_item_new_manual(
        NULL, ".gitignore", ".gitignore", "text/plain", 128, 4000, 0644, FALSE, TRUE
    );

    /* Directories always sort before files regardless of field/direction */
    g_assert_cmpint(kajo_file_item_compare(dir_b, file_a, KAJO_SORT_NAME, TRUE), <, 0);
    g_assert_cmpint(kajo_file_item_compare(dir_b, file_a, KAJO_SORT_SIZE, FALSE), <, 0);

    /* Directory name comparison */
    g_assert_cmpint(kajo_file_item_compare(dir_a, dir_b, KAJO_SORT_NAME, TRUE), <, 0);
    g_assert_cmpint(kajo_file_item_compare(dir_a, dir_b, KAJO_SORT_NAME, FALSE), >, 0);

    /* File size comparison */
    g_assert_cmpint(kajo_file_item_compare(file_z, file_a, KAJO_SORT_SIZE, TRUE), <, 0);
    g_assert_cmpint(kajo_file_item_compare(file_z, file_a, KAJO_SORT_SIZE, FALSE), >, 0);

    /* File mtime comparison */
    g_assert_cmpint(kajo_file_item_compare(file_a, file_z, KAJO_SORT_MODIFIED, TRUE), <, 0);

    /* Hidden & search filter */
    g_assert_false(kajo_file_item_matches_filter(file_hidden, FALSE, NULL));
    g_assert_true(kajo_file_item_matches_filter(file_hidden, TRUE, NULL));
    g_assert_true(kajo_file_item_matches_filter(file_a, FALSE, "ALPHA"));
    g_assert_false(kajo_file_item_matches_filter(file_a, FALSE, "nonexistent"));

    /* Text / code detector */
    g_assert_true(kajo_files_is_text_or_code("text/markdown", "SPEC.md"));
    g_assert_true(kajo_files_is_text_or_code("application/octet-stream", "meson.build"));
    g_assert_false(kajo_files_is_text_or_code("image/png", "photo.png"));

    /* Archive detector */
    g_assert_true(kajo_files_is_archive("application/zip", "release.zip"));
    g_assert_true(kajo_files_is_archive("application/octet-stream", "source.tar.zst"));
    g_assert_false(kajo_files_is_archive("video/x-matroska", "movie.mkv"));

    /* Default sort direction per field */
    g_assert_true(kajo_file_sort_field_default_ascending(KAJO_SORT_NAME));
    g_assert_true(kajo_file_sort_field_default_ascending(KAJO_SORT_TYPE));
    g_assert_false(kajo_file_sort_field_default_ascending(KAJO_SORT_SIZE));
    g_assert_false(kajo_file_sort_field_default_ascending(KAJO_SORT_MODIFIED));

    /* Natural filename collation (Episode_2 < Episode_10 < Episode_100) */
    g_autoptr(KajoFileItem) ep2 = kajo_file_item_new_manual(
        NULL, "Episode_2.mkv", "Episode_2.mkv", "video/x-matroska", 1024, 100, 0644, FALSE, FALSE
    );
    g_autoptr(KajoFileItem) ep10 = kajo_file_item_new_manual(
        NULL, "Episode_10.mkv", "Episode_10.mkv", "video/x-matroska", 1024, 100, 0644, FALSE, FALSE
    );
    g_autoptr(KajoFileItem) ep100 = kajo_file_item_new_manual(
        NULL, "Episode_100.mkv", "Episode_100.mkv", "video/x-matroska", 1024, 100, 0644, FALSE, FALSE
    );
    g_assert_cmpint(kajo_file_item_compare_full(ep2, ep10, KAJO_SORT_NAME, TRUE, TRUE), <, 0);
    g_assert_cmpint(kajo_file_item_compare_full(ep10, ep100, KAJO_SORT_NAME, TRUE, TRUE), <, 0);
    g_assert_cmpint(kajo_file_item_compare_full(ep2, ep10, KAJO_SORT_NAME, FALSE, TRUE), >, 0);

    /* Tie-breaking on descending size/mtime sort remains natural A->Z */
    g_assert_cmpint(kajo_file_item_compare_full(ep2, ep10, KAJO_SORT_SIZE, FALSE, TRUE), <, 0);

    /* Folders First toggle: when FALSE, folders and files interleave by field */
    g_assert_cmpint(kajo_file_item_compare_full(file_a, dir_b, KAJO_SORT_NAME, TRUE, FALSE), <, 0);
    g_assert_cmpint(kajo_file_item_compare_full(file_a, dir_b, KAJO_SORT_NAME, TRUE, TRUE), >, 0);

    /* Sort field & view mode string serialization roundtrip */
    g_assert_cmpstr(kajo_file_sort_field_to_string(KAJO_SORT_NAME), ==, "name");
    g_assert_cmpstr(kajo_file_sort_field_to_string(KAJO_SORT_SIZE), ==, "size");
    g_assert_cmpstr(kajo_file_sort_field_to_string(KAJO_SORT_MODIFIED), ==, "modified");
    g_assert_cmpstr(kajo_file_sort_field_to_string(KAJO_SORT_TYPE), ==, "type");
    g_assert_cmpint(kajo_file_sort_field_from_string("size"), ==, KAJO_SORT_SIZE);
    g_assert_cmpint(kajo_file_sort_field_from_string("modified"), ==, KAJO_SORT_MODIFIED);
    g_assert_cmpint(kajo_file_sort_field_from_string("type"), ==, KAJO_SORT_TYPE);
    g_assert_cmpint(kajo_file_sort_field_from_string("unknown"), ==, KAJO_SORT_NAME);

    g_assert_cmpstr(kajo_file_view_mode_to_string(KAJO_VIEW_GRID), ==, "grid");
    g_assert_cmpstr(kajo_file_view_mode_to_string(KAJO_VIEW_LIST), ==, "list");
    g_assert_cmpint(kajo_file_view_mode_from_string("list"), ==, KAJO_VIEW_LIST);
    g_assert_cmpint(kajo_file_view_mode_from_string("grid"), ==, KAJO_VIEW_GRID);
    g_assert_cmpint(kajo_file_view_mode_from_string(NULL), ==, KAJO_VIEW_GRID);
}

typedef struct {
    GMainLoop *loop;
    GPtrArray *items;
    gboolean op_ok;
    gboolean op_cancelled;
} AsyncTestState;

static void
on_test_enum_done(GPtrArray *items, GError *error, gpointer user_data)
{
    AsyncTestState *st = user_data;
    g_assert_no_error(error);
    st->items = items;
    g_main_loop_quit(st->loop);
}

static void
on_test_op_done(gboolean success, const char *message G_GNUC_UNUSED, GError *error, gpointer user_data)
{
    AsyncTestState *st = user_data;
    if (error && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        st->op_cancelled = TRUE;
        st->op_ok = FALSE;
        g_main_loop_quit(st->loop);
        return;
    }
    g_assert_no_error(error);
    st->op_ok = success;
    g_main_loop_quit(st->loop);
}

static void
test_async_enum_and_ops(void)
{
    g_autoptr(GError) err = NULL;
    g_autofree char *tmp_path = g_dir_make_tmp("kajo-files-test-XXXXXX", &err);
    g_assert_no_error(err);
    g_autoptr(GFile) tmp_dir = g_file_new_for_path(tmp_path);

    AsyncTestState st = { 0 };
    st.loop = g_main_loop_new(NULL, FALSE);

    /* 1. Create folder via kajo_files_op_mkdir_async */
    kajo_files_op_mkdir_async(tmp_dir, "subdir", NULL, on_test_op_done, &st);
    g_main_loop_run(st.loop);
    g_assert_true(st.op_ok);

    /* 2. Create a sample file */
    g_autofree char *hello_path = g_build_filename(tmp_path, "hello.txt", NULL);
    g_assert_true(g_file_set_contents(hello_path, "Hello Kajo Files!\n", -1, &err));
    g_assert_no_error(err);

    /* 3. Enumerate tmp_dir */
    kajo_files_enumerate_async(tmp_dir, NULL, on_test_enum_done, &st);
    g_main_loop_run(st.loop);
    g_assert_nonnull(st.items);
    g_assert_cmpuint(st.items->len, ==, 2);
    g_ptr_array_unref(st.items);
    st.items = NULL;

    /* 4. Rename hello.txt -> renamed.txt */
    g_autoptr(GFile) hello_file = g_file_new_for_path(hello_path);
    kajo_files_op_rename_async(hello_file, "renamed.txt", NULL, on_test_op_done, &st);
    g_main_loop_run(st.loop);
    g_assert_true(st.op_ok);

    /* 5. Create empty file via kajo_files_op_create_file_async */
    kajo_files_op_create_file_async(tmp_dir, "created_empty.txt", NULL, on_test_op_done, &st);
    g_main_loop_run(st.loop);
    g_assert_true(st.op_ok);
    g_autoptr(GFile) created_file = g_file_get_child(tmp_dir, "created_empty.txt");
    g_assert_true(g_file_query_exists(created_file, NULL));

    /* 6. Verify non-clobbering move: moving a file into a directory that already has a file of the same name */
    g_autoptr(GFile) subdir_file = g_file_get_child(tmp_dir, "subdir");
    g_autofree char *sub_collision_path = g_build_filename(tmp_path, "subdir", "created_empty.txt", NULL);
    g_assert_true(g_file_set_contents(sub_collision_path, "Existing content\n", -1, &err));
    g_assert_no_error(err);

    g_autoptr(GPtrArray) move_arr = g_ptr_array_new_with_free_func(g_object_unref);
    g_ptr_array_add(move_arr, g_object_ref(created_file));
    kajo_files_op_transfer_async(move_arr, subdir_file, TRUE, NULL, on_test_op_done, &st);
    g_main_loop_run(st.loop);
    g_assert_true(st.op_ok);

    /* Both the original in subdir and the renamed moved file must exist */
    g_autoptr(GFile) sub_orig = g_file_new_for_path(sub_collision_path);
    g_autoptr(GFile) sub_moved = g_file_get_child(subdir_file, "created_empty (copy).txt");
    g_assert_true(g_file_query_exists(sub_orig, NULL));
    g_assert_true(g_file_query_exists(sub_moved, NULL));

    /* 6b. Verify GCancellable cancellation of transfer op */
    g_autoptr(GCancellable) cancel = g_cancellable_new();
    g_cancellable_cancel(cancel);
    st.op_cancelled = FALSE;
    g_autoptr(GPtrArray) cancel_arr = g_ptr_array_new_with_free_func(g_object_unref);
    g_ptr_array_add(cancel_arr, g_object_ref(sub_orig));
    kajo_files_op_transfer_async(cancel_arr, tmp_dir, FALSE, cancel, on_test_op_done, &st);
    g_main_loop_run(st.loop);
    g_assert_true(st.op_cancelled);

    /* 7. Clean up tmp_dir recursively via kajo_files_op_delete_permanent_async */
    g_autoptr(GPtrArray) del_arr = g_ptr_array_new_with_free_func(g_object_unref);
    g_ptr_array_add(del_arr, g_object_ref(tmp_dir));
    kajo_files_op_delete_permanent_async(del_arr, NULL, on_test_op_done, &st);
    g_main_loop_run(st.loop);
    g_assert_true(st.op_ok);
    g_assert_false(g_file_query_exists(tmp_dir, NULL));

    g_main_loop_unref(st.loop);
}

static gint
bench_sort_cb(gconstpointer a, gconstpointer b)
{
    const KajoFileItem *ia = *(const KajoFileItem *const *)a;
    const KajoFileItem *ib = *(const KajoFileItem *const *)b;
    return kajo_file_item_compare_full(ia, ib, KAJO_SORT_NAME, TRUE, TRUE);
}

static void
test_large_directory_scale(void)
{
    /* Verify that sorting + filtering 5,000 items completes in well under 200ms */
    gint64 t0 = g_get_monotonic_time();
    g_autoptr(GPtrArray) items = g_ptr_array_new_with_free_func(g_object_unref);

    for (int i = 0; i < 5000; i++) {
        g_autofree char *nm = g_strdup_printf("asset_texture_%04d.png", 5000 - i);
        KajoFileItem *it = kajo_file_item_new_manual(
            NULL, nm, nm, "image/png", (guint64)(i * 1024), 1700000000 + i, 0644, (i % 50 == 0), FALSE
        );
        g_ptr_array_add(items, it);
    }

    g_ptr_array_sort(items, bench_sort_cb);

    guint matched = 0;
    for (guint i = 0; i < items->len; i++) {
        KajoFileItem *it = g_ptr_array_index(items, i);
        if (kajo_file_item_matches_filter(it, FALSE, "0042"))
            matched++;
    }
    g_assert_cmpuint(matched, ==, 1);

    gint64 elapsed_ms = (g_get_monotonic_time() - t0) / 1000;
    g_assert_cmpint(elapsed_ms, <, 500);
}

static void
test_breadcrumb_chain_and_selection_restore(void)
{
    /* 1. Full path chain from '/' through '$HOME' to leaf directory */
    const char *home = g_get_home_dir();
    g_autofree char *deep_path = g_build_filename(home, "projects", "kajo", "src", NULL);
    g_autoptr(GFile) deep_dir = g_file_new_for_path(deep_path);
    g_autoptr(GPtrArray) chain = kajo_files_build_breadcrumb_chain(deep_dir);
    g_assert_nonnull(chain);
    g_assert_cmpuint(chain->len, >=, 4);

    const KajoBreadcrumbSegment *root_seg = g_ptr_array_index(chain, 0);
    g_assert_cmpstr(root_seg->label, ==, "/");
    g_assert_cmpstr(root_seg->uri, ==, "file:///");

    const KajoBreadcrumbSegment *leaf_seg = g_ptr_array_index(chain, chain->len - 1);
    g_assert_cmpstr(leaf_seg->label, ==, "src");

    gboolean found_home_badge = FALSE;
    for (guint i = 0; i < chain->len; i++) {
        const KajoBreadcrumbSegment *s = g_ptr_array_index(chain, i);
        if (g_str_has_prefix(s->label, "⌂ ")) {
            found_home_badge = TRUE;
            break;
        }
    }
    g_assert_true(found_home_badge);

    /* Virtual URI chain */
    g_autoptr(GFile) trash_dir = g_file_new_for_uri("trash:///");
    g_autoptr(GPtrArray) trash_chain = kajo_files_build_breadcrumb_chain(trash_dir);
    g_assert_cmpuint(trash_chain->len, ==, 1);
    const KajoBreadcrumbSegment *tseg = g_ptr_array_index(trash_chain, 0);
    g_assert_cmpstr(tseg->label, ==, "🗑 TRASH");

    /* 2. Multi-selection URI matching across re-enumeration (newly allocated KajoFileItem instances) */
    g_autoptr(GFile) fa = g_file_new_for_path("/tmp/alpha.txt");
    g_autoptr(GFile) fb = g_file_new_for_path("/tmp/bravo.txt");
    g_autoptr(GFile) fc = g_file_new_for_path("/tmp/charlie.txt");
    g_autoptr(GFile) fd = g_file_new_for_path("/tmp/delta.txt");

    g_autoptr(GPtrArray) new_visible = g_ptr_array_new_with_free_func(g_object_unref);
    g_ptr_array_add(new_visible, kajo_file_item_new_manual(fa, "alpha.txt", "alpha.txt", "text/plain", 10, 1, 0644, FALSE, FALSE));
    g_ptr_array_add(new_visible, kajo_file_item_new_manual(fb, "bravo.txt", "bravo.txt", "text/plain", 20, 2, 0644, FALSE, FALSE));
    g_ptr_array_add(new_visible, kajo_file_item_new_manual(fc, "charlie.txt", "charlie.txt", "text/plain", 30, 3, 0644, FALSE, FALSE));
    g_ptr_array_add(new_visible, kajo_file_item_new_manual(fd, "delta.txt", "delta.txt", "text/plain", 40, 4, 0644, FALSE, FALSE));

    g_autoptr(GPtrArray) prev_uris = g_ptr_array_new_with_free_func(g_free);
    g_ptr_array_add(prev_uris, g_strdup("file:///tmp/bravo.txt"));
    g_ptr_array_add(prev_uris, g_strdup("file:///tmp/delta.txt"));
    g_ptr_array_add(prev_uris, g_strdup("file:///tmp/deleted_file.txt"));

    g_autoptr(GtkBitset) matched = kajo_files_match_selection_uris(new_visible, prev_uris);
    g_assert_nonnull(matched);
    g_assert_cmpuint(gtk_bitset_get_size(matched), ==, 2);
    g_assert_false(gtk_bitset_contains(matched, 0));
    g_assert_true(gtk_bitset_contains(matched, 1));
    g_assert_false(gtk_bitset_contains(matched, 2));
    g_assert_true(gtk_bitset_contains(matched, 3));
}

static void
test_clipboard_buffer_cap_never_truncates(void)
{
    g_autoptr(GByteArray) buf = g_byte_array_new();
    guint8 chunk[64 * 1024];
    memset(chunk, 'a', sizeof(chunk));

    /* 4 MB fits exactly (64 chunks of 64 KB), one more byte must be refused untouched */
    for (int i = 0; i < 64; i++)
        g_assert_true(kajo_files_clipboard_buffer_append(buf, chunk, sizeof(chunk)));
    g_assert_cmpuint(buf->len, ==, 4u * 1024u * 1024u);
    g_assert_false(kajo_files_clipboard_buffer_append(buf, chunk, 1));
    g_assert_cmpuint(buf->len, ==, 4u * 1024u * 1024u);

    /* empty chunk = EOF marker, always accepted */
    g_assert_true(kajo_files_clipboard_buffer_append(buf, chunk, 0));
}

static void
test_rebuild_selection_policy(void)
{
    /* previously selected items still present: always restore */
    g_assert_cmpint(kajo_files_rebuild_selection_action(TRUE, FALSE, FALSE), ==, KAJO_REBUILD_SEL_RESTORE);
    g_assert_cmpint(kajo_files_rebuild_selection_action(TRUE, TRUE, TRUE), ==, KAJO_REBUILD_SEL_RESTORE);
    /* new folder or active search: land on the first entry */
    g_assert_cmpint(kajo_files_rebuild_selection_action(FALSE, TRUE, FALSE), ==, KAJO_REBUILD_SEL_FIRST);
    g_assert_cmpint(kajo_files_rebuild_selection_action(FALSE, FALSE, TRUE), ==, KAJO_REBUILD_SEL_FIRST);
    /* monitor event / sort / hidden toggle / op reload with a cleared selection: stay cleared */
    g_assert_cmpint(kajo_files_rebuild_selection_action(FALSE, FALSE, FALSE), ==, KAJO_REBUILD_SEL_CLEAR);
}

static void
test_clipboard_parsing_and_exec_toggle(void)
{
    /* 1. x-special/gnome-copied-files with 'cut' */
    gboolean is_cut = FALSE;
    g_autoptr(GPtrArray) parsed_cut = NULL;
    const char *gnome_cut = "cut\nfile:///tmp/one.txt\nfile:///tmp/two%20space.txt\n";
    g_assert_true(kajo_files_parse_clipboard_data(
        "x-special/gnome-copied-files", gnome_cut, strlen(gnome_cut), &parsed_cut, &is_cut
    ));
    g_assert_nonnull(parsed_cut);
    g_assert_true(is_cut);
    g_assert_cmpuint(parsed_cut->len, ==, 2);

    /* 2. text/uri-list with comments, CRLF, and rejected http:// browser URLs */
    is_cut = TRUE;
    g_autoptr(GPtrArray) parsed_uris = NULL;
    const char *uri_list =
        "# Comment line\r\n"
        "https://example.com/archive.zip\r\n"
        "http://example.com/index.html\r\n"
        "file:///tmp/local_item.c\r\n";
    g_assert_true(kajo_files_parse_clipboard_data(
        "text/uri-list", uri_list, strlen(uri_list), &parsed_uris, &is_cut
    ));
    g_assert_nonnull(parsed_uris);
    g_assert_false(is_cut);
    g_assert_cmpuint(parsed_uris->len, ==, 1);
    g_autofree char *only_path = g_file_get_path(g_ptr_array_index(parsed_uris, 0));
    g_assert_cmpstr(only_path, ==, "/tmp/local_item.c");

    /* 3. Pure web URLs in text/uri-list produce 0 valid file items and return FALSE */
    g_autoptr(GPtrArray) parsed_web = NULL;
    const char *web_only = "https://kajo.org/docs\n";
    g_assert_false(kajo_files_parse_clipboard_data(
        "text/uri-list", web_only, strlen(web_only), &parsed_web, &is_cut
    ));
    g_assert_null(parsed_web);

    /* 4. Executable bit toggle on a real POSIX file */
    g_autoptr(GError) err = NULL;
    g_autofree char *tmp_dir = g_dir_make_tmp("kajo-exec-test-XXXXXX", &err);
    g_assert_no_error(err);
    g_autofree char *script_path = g_build_filename(tmp_dir, "run.sh", NULL);
    g_assert_true(g_file_set_contents(script_path, "#!/bin/sh\necho ok\n", -1, &err));
    g_assert_no_error(err);
    g_assert_cmpint(g_chmod(script_path, 0644), ==, 0);

    guint32 mode_after_on = 0;
    g_assert_true(kajo_files_toggle_executable(script_path, &mode_after_on, &err));
    g_assert_no_error(err);
    g_assert_cmpuint(mode_after_on, ==, 0755U);

    guint32 mode_after_off = 0;
    g_assert_true(kajo_files_toggle_executable(script_path, &mode_after_off, &err));
    g_assert_no_error(err);
    g_assert_cmpuint(mode_after_off, ==, 0644U);

    /* Calling toggle_executable on a directory must fail cleanly */
    g_assert_false(kajo_files_toggle_executable(tmp_dir, NULL, &err));
    g_assert_nonnull(err);
    g_clear_error(&err);

    g_unlink(script_path);
    g_rmdir(tmp_dir);
}

typedef struct {
    GMainLoop *loop;
    GFile *temp_file;
    GError *error;
} TempExtractTestState;

static void
on_test_temp_extract_done(GFile *temp_file, GError *error, gpointer user_data)
{
    TempExtractTestState *st = user_data;
    if (error)
        st->error = g_error_copy(error);
    if (temp_file)
        st->temp_file = g_object_ref(temp_file);
    g_main_loop_quit(st->loop);
}

static KajoFileItem *
find_item_by_name(GPtrArray *items, const char *name)
{
    if (!items || !name) return NULL;
    for (guint i = 0; i < items->len; i++) {
        KajoFileItem *it = g_ptr_array_index(items, i);
        if (g_strcmp0(kajo_file_item_get_name(it), name) == 0)
            return it;
    }
    return NULL;
}

static void
test_archive_virtual_folders_and_ops(void)
{
    /* 1. URI building, parsing, and traversal rejection */
    g_autofree char *built_root = kajo_files_build_archive_uri("/tmp/my archive.zip", NULL);
    g_assert_cmpstr(built_root, ==, "archive:///tmp/my%20archive.zip!/");

    g_autofree char *arch_path = NULL;
    g_autofree char *inner_path = NULL;
    g_assert_true(kajo_files_parse_archive_uri(built_root, &arch_path, &inner_path));
    g_assert_cmpstr(arch_path, ==, "/tmp/my archive.zip");
    g_assert_cmpstr(inner_path, ==, "");
    g_clear_pointer(&arch_path, g_free);
    g_clear_pointer(&inner_path, g_free);

    g_autofree char *built_sub = kajo_files_build_archive_uri("/tmp/my archive.zip", "/src/core/main.c/");
    g_assert_cmpstr(built_sub, ==, "archive:///tmp/my%20archive.zip!/src/core/main.c");
    g_assert_true(kajo_files_parse_archive_uri(built_sub, &arch_path, &inner_path));
    g_assert_cmpstr(arch_path, ==, "/tmp/my archive.zip");
    g_assert_cmpstr(inner_path, ==, "src/core/main.c");
    g_clear_pointer(&arch_path, g_free);
    g_clear_pointer(&inner_path, g_free);

    g_assert_false(kajo_files_parse_archive_uri("archive:///tmp/foo.zip!/../etc/passwd", NULL, NULL));
    g_assert_false(kajo_files_parse_archive_uri("file:///tmp/foo.zip", NULL, NULL));

    /* 2. Parent URI navigation inside and out of archive:// */
    g_autoptr(GFile) f_deep = g_file_new_for_uri("archive:///tmp/dir/bundle.zip!/src/sub");
    g_autofree char *p1 = kajo_files_get_parent_uri(f_deep);
    g_assert_cmpstr(p1, ==, "archive:///tmp/dir/bundle.zip!/src");

    g_autoptr(GFile) f_one = g_file_new_for_uri(p1);
    g_autofree char *p2 = kajo_files_get_parent_uri(f_one);
    g_assert_cmpstr(p2, ==, "archive:///tmp/dir/bundle.zip!/");

    g_autoptr(GFile) f_root = g_file_new_for_uri(p2);
    g_autofree char *p3 = kajo_files_get_parent_uri(f_root);
    g_assert_cmpstr(p3, ==, "file:///tmp/dir");

    /* 3. Breadcrumb chain for archive:///tmp/dir/bundle.zip!/src/core */
    g_autoptr(GFile) bc_file = g_file_new_for_uri("archive:///tmp/dir/bundle.zip!/src/core");
    g_autoptr(GPtrArray) bc_chain = kajo_files_build_breadcrumb_chain(bc_file);
    g_assert_nonnull(bc_chain);
    g_assert_cmpuint(bc_chain->len, ==, 6);
    const KajoBreadcrumbSegment *seg_arch = g_ptr_array_index(bc_chain, 3);
    g_assert_cmpstr(seg_arch->label, ==, "📦 bundle.zip");
    g_assert_cmpstr(seg_arch->uri, ==, "archive:///tmp/dir/bundle.zip!/");
    const KajoBreadcrumbSegment *seg_src = g_ptr_array_index(bc_chain, 4);
    g_assert_cmpstr(seg_src->label, ==, "src");
    g_assert_cmpstr(seg_src->uri, ==, "archive:///tmp/dir/bundle.zip!/src");
    const KajoBreadcrumbSegment *seg_core = g_ptr_array_index(bc_chain, 5);
    g_assert_cmpstr(seg_core->label, ==, "core");
    g_assert_cmpstr(seg_core->uri, ==, "archive:///tmp/dir/bundle.zip!/src/core");

    /* 4. Create sample workspace and compress to .zip, .tar.gz, and .tar.zst */
    g_autoptr(GError) err = NULL;
    g_autofree char *tmp_path = g_dir_make_tmp("kajo-archive-test-XXXXXX", &err);
    g_assert_no_error(err);
    g_autoptr(GFile) tmp_dir = g_file_new_for_path(tmp_path);

    g_autofree char *src_root = g_build_filename(tmp_path, "src_tree", NULL);
    g_autofree char *nested_dir = g_build_filename(src_root, "nested", NULL);
    g_autofree char *deep_dir = g_build_filename(nested_dir, "deep", NULL);
    g_assert_cmpint(g_mkdir_with_parents(deep_dir, 0755), ==, 0);

    g_autofree char *alpha_path = g_build_filename(src_root, "alpha.txt", NULL);
    g_autofree char *beta_path = g_build_filename(nested_dir, "beta.txt", NULL);
    g_autofree char *gamma_path = g_build_filename(deep_dir, "gamma.c", NULL);
    g_assert_true(g_file_set_contents(alpha_path, "Alpha payload\n", -1, &err));
    g_assert_true(g_file_set_contents(beta_path, "Beta payload\n", -1, &err));
    g_assert_true(g_file_set_contents(gamma_path, "int main(void) { return 0; }\n", -1, &err));

    AsyncTestState st = { 0 };
    st.loop = g_main_loop_new(NULL, FALSE);

    /* Compress multi-item selection (alpha.txt + nested/) into multi.zip and multi.tar.gz */
    g_autoptr(GPtrArray) multi_sources = g_ptr_array_new_with_free_func(g_object_unref);
    g_ptr_array_add(multi_sources, g_file_new_for_path(alpha_path));
    g_ptr_array_add(multi_sources, g_file_new_for_path(nested_dir));

    kajo_files_op_compress_async(multi_sources, tmp_dir, "multi.zip", NULL, on_test_op_done, &st);
    g_main_loop_run(st.loop);
    g_assert_true(st.op_ok);

    kajo_files_op_compress_async(multi_sources, tmp_dir, "multi.tar.gz", NULL, on_test_op_done, &st);
    g_main_loop_run(st.loop);
    g_assert_true(st.op_ok);

    /* Compress single-root directory (nested/) into single.tar.zst */
    g_autoptr(GPtrArray) single_sources = g_ptr_array_new_with_free_func(g_object_unref);
    g_ptr_array_add(single_sources, g_file_new_for_path(nested_dir));
    kajo_files_op_compress_async(single_sources, tmp_dir, "single.tar.zst", NULL, on_test_op_done, &st);
    g_main_loop_run(st.loop);
    g_assert_true(st.op_ok);

    /* 5. Enumerate archive://<tmp>/multi.zip!/ and nested subfolders */
    g_autofree char *multi_zip_path = g_build_filename(tmp_path, "multi.zip", NULL);
    g_autofree char *uri_zip_root = kajo_files_build_archive_uri(multi_zip_path, "");
    g_autoptr(GFile) gf_zip_root = g_file_new_for_uri(uri_zip_root);

    kajo_files_enumerate_async(gf_zip_root, NULL, on_test_enum_done, &st);
    g_main_loop_run(st.loop);
    g_assert_nonnull(st.items);
    g_assert_cmpuint(st.items->len, ==, 2);
    KajoFileItem *it_alpha = find_item_by_name(st.items, "alpha.txt");
    KajoFileItem *it_nested = find_item_by_name(st.items, "nested");
    g_assert_nonnull(it_alpha);
    g_assert_false(kajo_file_item_is_dir(it_alpha));
    g_assert_nonnull(it_nested);
    g_assert_true(kajo_file_item_is_dir(it_nested));
    g_ptr_array_unref(st.items);
    st.items = NULL;

    /* Enumerate archive://<tmp>/multi.zip!/nested */
    g_autofree char *uri_zip_nested = kajo_files_build_archive_uri(multi_zip_path, "nested");
    g_autoptr(GFile) gf_zip_nested = g_file_new_for_uri(uri_zip_nested);
    kajo_files_enumerate_async(gf_zip_nested, NULL, on_test_enum_done, &st);
    g_main_loop_run(st.loop);
    g_assert_nonnull(st.items);
    g_assert_cmpuint(st.items->len, ==, 2);
    KajoFileItem *it_beta = find_item_by_name(st.items, "beta.txt");
    KajoFileItem *it_deep = find_item_by_name(st.items, "deep");
    g_assert_nonnull(it_beta);
    g_assert_false(kajo_file_item_is_dir(it_beta));
    g_assert_nonnull(it_deep);
    g_assert_true(kajo_file_item_is_dir(it_deep));
    g_autofree char *beta_archive_uri = g_strdup(kajo_file_item_get_uri(it_beta));
    g_ptr_array_unref(st.items);
    st.items = NULL;

    /* 6. Extract single entry to temp for Quick Look / Open */
    TempExtractTestState tst = { 0 };
    tst.loop = st.loop;
    kajo_files_op_extract_entry_to_temp_async(beta_archive_uri, NULL, on_test_temp_extract_done, &tst);
    g_main_loop_run(st.loop);
    g_assert_no_error(tst.error);
    g_assert_nonnull(tst.temp_file);
    g_autofree char *temp_beta_path = g_file_get_path(tst.temp_file);
    g_autofree char *temp_beta_contents = NULL;
    g_assert_true(g_file_get_contents(temp_beta_path, &temp_beta_contents, NULL, &err));
    g_assert_cmpstr(temp_beta_contents, ==, "Beta payload\n");
    g_clear_object(&tst.temp_file);

    /* 7. Copy/Paste from archive:// URI into a normal folder via kajo_files_op_transfer_async */
    g_autofree char *paste_dir_path = g_build_filename(tmp_path, "paste_out", NULL);
    g_assert_cmpint(g_mkdir_with_parents(paste_dir_path, 0755), ==, 0);
    g_autoptr(GFile) paste_dir = g_file_new_for_path(paste_dir_path);
    g_autoptr(GPtrArray) copy_from_arch = g_ptr_array_new_with_free_func(g_object_unref);
    g_ptr_array_add(copy_from_arch, g_object_ref(gf_zip_nested));

    kajo_files_op_transfer_async(copy_from_arch, paste_dir, FALSE, NULL, on_test_op_done, &st);
    g_main_loop_run(st.loop);
    g_assert_true(st.op_ok);
    g_autofree char *pasted_gamma = g_build_filename(paste_dir_path, "nested", "deep", "gamma.c", NULL);
    g_assert_true(g_file_test(pasted_gamma, G_FILE_TEST_IS_REGULAR));

    /* 8. Smart Extraction: multi-root tarbomb wraps in <stem>/, single-root extracts directly without double nesting */
    g_autofree char *ext_multi_dir_path = g_build_filename(tmp_path, "ext_multi", NULL);
    g_autofree char *ext_single_dir_path = g_build_filename(tmp_path, "ext_single", NULL);
    g_assert_cmpint(g_mkdir_with_parents(ext_multi_dir_path, 0755), ==, 0);
    g_assert_cmpint(g_mkdir_with_parents(ext_single_dir_path, 0755), ==, 0);
    g_autoptr(GFile) ext_multi_dir = g_file_new_for_path(ext_multi_dir_path);
    g_autoptr(GFile) ext_single_dir = g_file_new_for_path(ext_single_dir_path);

    g_autoptr(GFile) multi_targz_file = g_file_get_child(tmp_dir, "multi.tar.gz");
    kajo_files_op_extract_archive_async(multi_targz_file, ext_multi_dir, NULL, on_test_op_done, &st);
    g_main_loop_run(st.loop);
    g_assert_true(st.op_ok);
    /* Wrapped inside ext_multi/multi/ */
    g_autofree char *wrapped_alpha = g_build_filename(ext_multi_dir_path, "multi", "alpha.txt", NULL);
    g_autofree char *wrapped_gamma = g_build_filename(ext_multi_dir_path, "multi", "nested", "deep", "gamma.c", NULL);
    g_assert_true(g_file_test(wrapped_alpha, G_FILE_TEST_IS_REGULAR));
    g_assert_true(g_file_test(wrapped_gamma, G_FILE_TEST_IS_REGULAR));

    g_autoptr(GFile) single_tarzst_file = g_file_get_child(tmp_dir, "single.tar.zst");
    kajo_files_op_extract_archive_async(single_tarzst_file, ext_single_dir, NULL, on_test_op_done, &st);
    g_main_loop_run(st.loop);
    g_assert_true(st.op_ok);
    /* Extracted directly to ext_single/nested/ without ext_single/single/nested/ double-nesting */
    g_autofree char *direct_beta = g_build_filename(ext_single_dir_path, "nested", "beta.txt", NULL);
    g_autofree char *double_nested = g_build_filename(ext_single_dir_path, "single", "nested", "beta.txt", NULL);
    g_assert_true(g_file_test(direct_beta, G_FILE_TEST_IS_REGULAR));
    g_assert_false(g_file_test(double_nested, G_FILE_TEST_EXISTS));

    /* Cleanup tmp_dir */
    g_autoptr(GPtrArray) del_arr = g_ptr_array_new_with_free_func(g_object_unref);
    g_ptr_array_add(del_arr, g_object_ref(tmp_dir));
    kajo_files_op_delete_permanent_async(del_arr, NULL, on_test_op_done, &st);
    g_main_loop_run(st.loop);
    g_assert_true(st.op_ok);

    g_main_loop_unref(st.loop);
}

/* ─── Archive hardening tests (string handling, extraction safety, preview extraction) ─── */

typedef struct {
    const char *path;      /* raw bytes, deliberately not normalized */
    int         type;      /* AE_IFREG / AE_IFDIR / AE_IFLNK */
    const char *data;
    unsigned    perm;
    const char *symlink;
    const char *hardlink;
} TarSpec;

static void
write_test_tar(const char *file, const TarSpec *specs, gsize n)
{
    struct archive *w = archive_write_new();
    archive_write_set_format_gnutar(w);
    g_assert_cmpint(archive_write_open_filename(w, file), ==, ARCHIVE_OK);
    for (gsize i = 0; i < n; i++) {
        struct archive_entry *e = archive_entry_new();
        archive_entry_set_pathname(e, specs[i].path);
        archive_entry_set_filetype(e, (mode_t)specs[i].type);
        archive_entry_set_perm(e, specs[i].perm ? specs[i].perm : 0644);
        archive_entry_set_mtime(e, 1700000000, 0);
        gsize len = specs[i].data ? strlen(specs[i].data) : 0;
        archive_entry_set_size(e, specs[i].type == AE_IFREG ? (la_int64_t)len : 0);
        if (specs[i].symlink)
            archive_entry_set_symlink(e, specs[i].symlink);
        if (specs[i].hardlink) {
            archive_entry_set_hardlink(e, specs[i].hardlink);
            archive_entry_set_size(e, 0);
        }
        g_assert_cmpint(archive_write_header(w, e), >=, ARCHIVE_WARN);
        if (len > 0 && specs[i].type == AE_IFREG && !specs[i].hardlink)
            archive_write_data(w, specs[i].data, len);
        archive_entry_free(e);
    }
    archive_write_close(w);
    archive_write_free(w);
}

typedef struct {
    GMainLoop *loop;
    gboolean   ok;
    char      *msg;
    GError    *err;
} MsgState;

static void
on_msg_done(gboolean success, const char *message, GError *error, gpointer user_data)
{
    MsgState *st = user_data;
    st->ok = success;
    g_free(st->msg);
    st->msg = message ? g_strdup(message) : NULL;
    g_clear_error(&st->err);
    if (error)
        st->err = g_error_copy(error);
    g_main_loop_quit(st->loop);
}

static void
msg_state_clear(MsgState *st)
{
    g_free(st->msg);
    st->msg = NULL;
    g_clear_error(&st->err);
}

static void
test_archive_uri_roundtrip_table(void)
{
    /* Every awkward inner name must survive build -> GIO normalization -> parse byte for byte. */
    const char *names[] = {
        "plain.txt", "a b", "100%", "50%2F", "a#b", "q?x", "p+q", "a&b;c", "it's",
        "(x)[y]", "back\\slash", "new\nline", "é日本", "a:b", "a@b", "a=b", "wow!", "dir!",
        "\xff\xfe.bin", NULL
    };
    for (int i = 0; names[i]; i++) {
        g_autofree char *u = kajo_files_build_archive_uri("/tmp/pack.zip", names[i]);
        g_assert_nonnull(u);
        g_autoptr(GFile) f = g_file_new_for_uri(u);
        g_autofree char *norm_uri = g_file_get_uri(f);
        g_autofree char *ap = NULL;
        g_autofree char *ip = NULL;
        g_assert_true(kajo_files_parse_archive_uri(norm_uri, &ap, &ip));
        g_assert_cmpstr(ap, ==, "/tmp/pack.zip");
        g_assert_cmpstr(ip, ==, names[i]);
    }

    /* Hostile URIs: encoded NUL, encoded slash, parent segments */
    g_assert_false(kajo_files_parse_archive_uri("archive:///tmp/a%00b.zip!/x", NULL, NULL));
    g_assert_false(kajo_files_parse_archive_uri("archive:///tmp/a.zip!/a%2Fb", NULL, NULL));
    g_assert_false(kajo_files_parse_archive_uri("archive:///tmp/a.zip!/x/../../y", NULL, NULL));
    g_assert_false(kajo_files_parse_archive_uri("archive:///tmp/../etc/a.zip!/x", NULL, NULL));

    /* A directory whose name ends in '!' puts an earlier "!/" in front of the real delimiter
     * once GIO has decoded %21: the parser must pick the split that names an existing file. */
    g_autofree char *tmp = g_dir_make_tmp("kajo-bang-XXXXXX", NULL);
    g_assert_nonnull(tmp);
    g_autofree char *bang_dir = g_build_filename(tmp, "wow!", NULL);
    g_assert_cmpint(g_mkdir_with_parents(bang_dir, 0755), ==, 0);
    g_autofree char *pack = g_build_filename(bang_dir, "pack.zip", NULL);
    g_assert_true(g_file_set_contents(pack, "x", -1, NULL));

    g_autofree char *u = kajo_files_build_archive_uri(pack, "in/ner.txt");
    g_autoptr(GFile) f = g_file_new_for_uri(u);
    g_autofree char *norm_uri = g_file_get_uri(f);
    g_assert_nonnull(strstr(norm_uri, "wow!/pack.zip!/in/ner.txt"));
    g_autofree char *ap = NULL;
    g_autofree char *ip = NULL;
    g_assert_true(kajo_files_parse_archive_uri(norm_uri, &ap, &ip));
    g_assert_cmpstr(ap, ==, pack);
    g_assert_cmpstr(ip, ==, "in/ner.txt");

    g_unlink(pack);
    g_rmdir(bang_dir);
    g_rmdir(tmp);
}

static void
test_archive_path_normalizer(void)
{
    g_autofree char *a = kajo_files_normalize_archive_path("/abs/x.txt");
    g_assert_cmpstr(a, ==, "abs/x.txt");
    g_autofree char *b = kajo_files_normalize_archive_path("./a//b/./c/");
    g_assert_cmpstr(b, ==, "a/b/c");
    g_autofree char *c = kajo_files_normalize_archive_path("./");
    g_assert_cmpstr(c, ==, "");
    g_assert_null(kajo_files_normalize_archive_path("a/../b"));
    g_assert_null(kajo_files_normalize_archive_path(".."));
    g_autofree char *d = kajo_files_normalize_archive_path("..foo/.bar");
    g_assert_cmpstr(d, ==, "..foo/.bar");
}

static void
test_real_path_and_prune(void)
{
    g_autofree char *tmp = g_dir_make_tmp("kajo-real-XXXXXX", NULL);
    g_autofree char *real = g_build_filename(tmp, "real", NULL);
    g_autofree char *link = g_build_filename(tmp, "link", NULL);
    g_assert_cmpint(g_mkdir_with_parents(real, 0755), ==, 0);
    g_assert_cmpint(symlink("real", link), ==, 0);

    g_autofree char *via_link = g_build_filename(link, "out", "new", NULL);
    g_autofree char *resolved = kajo_files_resolve_real_path(via_link);
    g_autofree char *want_prefix = realpath(tmp, NULL);
    g_autofree char *want = g_build_filename(want_prefix, "real", "out", "new", NULL);
    g_assert_cmpstr(resolved, ==, want);
    g_assert_null(kajo_files_resolve_real_path("relative/path"));

    /* prune: old child dirs go, fresh ones stay, symlinks are never followed */
    g_autofree char *root = g_build_filename(tmp, "cache", NULL);
    g_autofree char *old_dir = g_build_filename(root, "old", NULL);
    g_autofree char *new_dir = g_build_filename(root, "new", NULL);
    g_autofree char *victim = g_build_filename(tmp, "victim.txt", NULL);
    g_autofree char *old_link = g_build_filename(root, "oldlink", NULL);
    g_assert_cmpint(g_mkdir_with_parents(old_dir, 0755), ==, 0);
    g_assert_cmpint(g_mkdir_with_parents(new_dir, 0755), ==, 0);
    g_autofree char *old_file = g_build_filename(old_dir, "f.txt", NULL);
    g_assert_true(g_file_set_contents(old_file, "x", -1, NULL));
    g_assert_true(g_file_set_contents(victim, "keep", -1, NULL));
    g_assert_cmpint(symlink(victim, old_link), ==, 0);
    struct utimbuf ut = { time(NULL) - 10 * 24 * 3600, time(NULL) - 10 * 24 * 3600 };
    g_assert_cmpint(utime(old_dir, &ut), ==, 0);

    kajo_files_prune_cache_dir(root, 7 * 24 * 3600);
    g_assert_false(g_file_test(old_dir, G_FILE_TEST_EXISTS));
    g_assert_true(g_file_test(new_dir, G_FILE_TEST_IS_DIR));
    g_assert_true(g_file_test(victim, G_FILE_TEST_EXISTS)); /* the link target survives */

    g_unlink(old_link);
    g_unlink(victim);
    g_rmdir(new_dir);
    g_rmdir(root);
    g_unlink(link);
    g_rmdir(real);
    g_rmdir(tmp);
}

static void
test_archive_extraction_hardening(void)
{
    g_autofree char *tmp = g_dir_make_tmp("kajo-hard-XXXXXX", NULL);
    g_autofree char *real = g_build_filename(tmp, "real", NULL);
    g_autofree char *link = g_build_filename(tmp, "link", NULL);
    g_assert_cmpint(g_mkdir_with_parents(real, 0755), ==, 0);
    g_assert_cmpint(symlink("real", link), ==, 0);

    g_autofree char *tar = g_build_filename(tmp, "pkg.tar", NULL);
    const TarSpec specs[] = {
        { "pkg/", AE_IFDIR, NULL, 0777, NULL, NULL },
        { "pkg/a.txt", AE_IFREG, "abc", 0777, NULL, NULL },
        { "pkg/hl", AE_IFREG, NULL, 0644, NULL, "pkg/a.txt" },
        { "pkg/ln", AE_IFLNK, NULL, 0777, "a.txt", NULL },
        { "/pkg/abs.txt", AE_IFREG, "absolute", 0644, NULL, NULL },
        { "pkg/../evil.txt", AE_IFREG, "evil", 0644, NULL, NULL },
        { "pkg/sub/deep.txt", AE_IFREG, "deep", 0644, NULL, NULL },
        { "pkg/orphan", AE_IFREG, NULL, 0644, NULL, "elsewhere/missing" },
    };
    write_test_tar(tar, specs, G_N_ELEMENTS(specs));

    /* Destination reached through a symlinked parent (like a symlinked /home or ~/Downloads). */
    g_autofree char *dest_via_link = g_build_filename(link, "out", NULL);
    g_assert_cmpint(g_mkdir_with_parents(dest_via_link, 0755), ==, 0);
    g_autoptr(GFile) arch = g_file_new_for_path(tar);
    g_autoptr(GFile) dest = g_file_new_for_path(dest_via_link);

    MsgState st = { .loop = g_main_loop_new(NULL, FALSE) };
    kajo_files_op_extract_archive_async(arch, dest, NULL, on_msg_done, &st);
    g_main_loop_run(st.loop);
    g_assert_no_error(st.err);
    g_assert_true(st.ok);
    /* two entries could not be extracted: the ".." one and the hardlink to an unknown target */
    g_assert_nonnull(strstr(st.msg, "2 skipped"));

    g_autofree char *out = g_build_filename(real, "out", "pkg", NULL);
    g_autofree char *a_txt = g_build_filename(out, "a.txt", NULL);
    g_autofree char *hl = g_build_filename(out, "hl", NULL);
    g_autofree char *ln = g_build_filename(out, "ln", NULL);
    g_autofree char *abs_txt = g_build_filename(out, "abs.txt", NULL);
    g_autofree char *deep = g_build_filename(out, "sub", "deep.txt", NULL);
    g_autofree char *evil_in = g_build_filename(real, "out", "evil.txt", NULL);
    g_autofree char *evil_up = g_build_filename(real, "evil.txt", NULL);
    g_autofree char *orphan = g_build_filename(out, "orphan", NULL);

    g_autofree char *content = NULL;
    g_assert_true(g_file_get_contents(a_txt, &content, NULL, NULL));
    g_assert_cmpstr(content, ==, "abc");
    g_free(content);
    content = NULL;
    g_assert_true(g_file_get_contents(hl, &content, NULL, NULL));   /* hardlink resolved inside the target */
    g_assert_cmpstr(content, ==, "abc");
    g_assert_true(g_file_test(ln, G_FILE_TEST_IS_SYMLINK));
    g_assert_true(g_file_test(abs_txt, G_FILE_TEST_IS_REGULAR));    /* absolute name stays inside */
    g_assert_true(g_file_test(deep, G_FILE_TEST_IS_REGULAR));
    g_assert_false(g_file_test(evil_in, G_FILE_TEST_EXISTS));
    g_assert_false(g_file_test(evil_up, G_FILE_TEST_EXISTS));
    g_assert_false(g_file_test(orphan, G_FILE_TEST_EXISTS));        /* not turned into an empty file */

    /* archive modes are sanitized: 0777 in the archive must not become world/group writable */
    GStatBuf sb;
    g_assert_cmpint(g_stat(a_txt, &sb), ==, 0);
    g_assert_cmpuint(sb.st_mode & 0022, ==, 0);
    g_assert_cmpuint(sb.st_mode & 0700, ==, 0700);

    msg_state_clear(&st);

    /* An archive where nothing can be extracted fails and leaves no folder behind. */
    g_autofree char *bad_tar = g_build_filename(tmp, "bad.tar", NULL);
    const TarSpec bad[] = { { "../x.txt", AE_IFREG, "x", 0644, NULL, NULL } };
    write_test_tar(bad_tar, bad, 1);
    g_autoptr(GFile) bad_arch = g_file_new_for_path(bad_tar);
    g_autoptr(GFile) tmp_dir_file = g_file_new_for_path(tmp);
    kajo_files_op_extract_archive_async(bad_arch, tmp_dir_file, NULL, on_msg_done, &st);
    g_main_loop_run(st.loop);
    g_assert_false(st.ok);
    g_assert_nonnull(st.err);
    g_autofree char *bad_dir = g_build_filename(tmp, "bad", NULL);
    g_assert_false(g_file_test(bad_dir, G_FILE_TEST_EXISTS));
    msg_state_clear(&st);

    g_main_loop_unref(st.loop);

    g_autoptr(GFile) cleanup = g_file_new_for_path(tmp);
    GPtrArray *del = g_ptr_array_new_with_free_func(g_object_unref);
    g_ptr_array_add(del, g_object_ref(cleanup));
    AsyncTestState ast = { .loop = g_main_loop_new(NULL, FALSE) };
    kajo_files_op_delete_permanent_async(del, NULL, on_test_op_done, &ast);
    g_main_loop_run(ast.loop);
    g_main_loop_unref(ast.loop);
    g_ptr_array_unref(del);
}

static void
test_archive_listing_and_preview_safety(void)
{
    g_autofree char *tmp = g_dir_make_tmp("kajo-prev-XXXXXX", NULL);
    g_autofree char *tar = g_build_filename(tmp, "mix.tar", NULL);
    const TarSpec specs[] = {
        { "a", AE_IFREG, "i am a file named a", 0644, NULL, NULL },
        { "a/b.txt", AE_IFREG, "inside", 0644, NULL, NULL },
        { "run.sh", AE_IFREG, "#!/bin/sh\necho hi\n", 0755, NULL, NULL },
        { "link", AE_IFLNK, NULL, 0777, "/etc/hostname", NULL },
        { "\xff\xfe.txt", AE_IFREG, "bytes", 0644, NULL, NULL },
        { "/abs/x.txt", AE_IFREG, "abs", 0644, NULL, NULL },
    };
    write_test_tar(tar, specs, G_N_ELEMENTS(specs));

    g_autofree char *root_uri = kajo_files_build_archive_uri(tar, "");
    g_autoptr(GFile) root = g_file_new_for_uri(root_uri);
    AsyncTestState st = { .loop = g_main_loop_new(NULL, FALSE) };
    kajo_files_enumerate_async(root, NULL, on_test_enum_done, &st);
    g_main_loop_run(st.loop);
    g_assert_nonnull(st.items);

    /* "a" as a file and "a/b.txt" as a path: a single directory entry named "a" */
    guint a_count = 0;
    for (guint i = 0; i < st.items->len; i++) {
        KajoFileItem *it = g_ptr_array_index(st.items, i);
        if (g_strcmp0(kajo_file_item_get_name(it), "a") == 0) {
            a_count++;
            g_assert_true(kajo_file_item_is_dir(it));
        }
        g_assert_true(g_utf8_validate(kajo_file_item_get_display_name(it), -1, NULL));
        const char *sym = kajo_file_item_get_symlink_target(it);
        if (sym)
            g_assert_true(g_utf8_validate(sym, -1, NULL));
    }
    g_assert_cmpuint(a_count, ==, 1);
    KajoFileItem *abs_dir = find_item_by_name(st.items, "abs"); /* absolute names are listed... */
    g_assert_nonnull(abs_dir);
    KajoFileItem *odd = NULL;
    for (guint i = 0; i < st.items->len; i++) {
        KajoFileItem *it = g_ptr_array_index(st.items, i);
        if (g_str_has_suffix(kajo_file_item_get_name(it), ".txt") &&
            !g_utf8_validate(kajo_file_item_get_name(it), -1, NULL))
            odd = it;
    }
    g_assert_nonnull(odd); /* the non-UTF-8 name is preserved raw, only the display name is repaired */

    /* ...and extractable, because listing and extraction share one normalizer */
    TempExtractTestState ts = { .loop = g_main_loop_new(NULL, FALSE) };
    g_autofree char *abs_uri = kajo_files_build_archive_uri(tar, "abs/x.txt");
    kajo_files_op_extract_entry_to_temp_async(abs_uri, NULL, on_test_temp_extract_done, &ts);
    g_main_loop_run(ts.loop);
    g_assert_no_error(ts.error);
    g_assert_nonnull(ts.temp_file);
    g_autofree char *abs_tmp_path = g_file_get_path(ts.temp_file);
    g_autofree char *abs_content = NULL;
    g_assert_true(g_file_get_contents(abs_tmp_path, &abs_content, NULL, NULL));
    g_assert_cmpstr(abs_content, ==, "abs");
    g_clear_object(&ts.temp_file);

    /* byte-exact round trip for the non-UTF-8 entry */
    g_autofree char *odd_uri = g_strdup(kajo_file_item_get_uri(odd));
    kajo_files_op_extract_entry_to_temp_async(odd_uri, NULL, on_test_temp_extract_done, &ts);
    g_main_loop_run(ts.loop);
    g_assert_no_error(ts.error);
    g_assert_nonnull(ts.temp_file);
    g_clear_object(&ts.temp_file);

    /* previews never keep executable bits */
    g_autofree char *sh_uri = kajo_files_build_archive_uri(tar, "run.sh");
    kajo_files_op_extract_entry_to_temp_async(sh_uri, NULL, on_test_temp_extract_done, &ts);
    g_main_loop_run(ts.loop);
    g_assert_no_error(ts.error);
    g_autofree char *sh_path = g_file_get_path(ts.temp_file);
    GStatBuf sb;
    g_assert_cmpint(g_stat(sh_path, &sb), ==, 0);
    g_assert_cmpuint(sb.st_mode & 0111, ==, 0);
    g_assert_cmpuint(sb.st_mode & 0600, ==, 0600);
    g_clear_object(&ts.temp_file);

    /* previews refuse symlink entries instead of following them */
    g_autofree char *ln_uri = kajo_files_build_archive_uri(tar, "link");
    kajo_files_op_extract_entry_to_temp_async(ln_uri, NULL, on_test_temp_extract_done, &ts);
    g_main_loop_run(ts.loop);
    g_assert_nonnull(ts.error);
    g_assert_null(ts.temp_file);
    g_clear_error(&ts.error);

    g_main_loop_unref(ts.loop);
    g_ptr_array_unref(st.items);
    g_main_loop_unref(st.loop);

    g_unlink(tar);
    g_rmdir(tmp);
}

static void
test_archive_root_copy_and_odd_archive_names(void)
{
    g_autofree char *tmp = g_dir_make_tmp("kajo-root-XXXXXX", NULL);
    g_autofree char *tar = g_build_filename(tmp, "multi.tar", NULL);
    const TarSpec specs[] = {
        { "one.txt", AE_IFREG, "1", 0644, NULL, NULL },
        { "two.txt", AE_IFREG, "2", 0644, NULL, NULL },
    };
    write_test_tar(tar, specs, G_N_ELEMENTS(specs));

    /* Copying the archive root used to feed a full path to the name helper. */
    g_autofree char *dest_path = g_build_filename(tmp, "dest", NULL);
    g_assert_cmpint(g_mkdir_with_parents(dest_path, 0755), ==, 0);
    g_autoptr(GFile) dest = g_file_new_for_path(dest_path);
    g_autofree char *root_uri = kajo_files_build_archive_uri(tar, "");
    g_autoptr(GFile) root = g_file_new_for_uri(root_uri);
    g_autoptr(GPtrArray) src = g_ptr_array_new_with_free_func(g_object_unref);
    g_ptr_array_add(src, g_object_ref(root));

    MsgState st = { .loop = g_main_loop_new(NULL, FALSE) };
    kajo_files_op_transfer_async(src, dest, FALSE, NULL, on_msg_done, &st);
    g_main_loop_run(st.loop);
    g_assert_no_error(st.err);
    g_assert_true(st.ok);
    g_autofree char *copied = g_build_filename(dest_path, "multi", "one.txt", NULL);
    g_assert_true(g_file_test(copied, G_FILE_TEST_IS_REGULAR));
    msg_state_clear(&st);

    /* Archive names that are not a plain component never escape or crash. */
    g_autofree char *src_file_path = g_build_filename(tmp, "payload.txt", NULL);
    g_assert_true(g_file_set_contents(src_file_path, "payload", -1, NULL));
    g_autoptr(GFile) src_file = g_file_new_for_path(src_file_path);
    g_autoptr(GPtrArray) comp_src = g_ptr_array_new_with_free_func(g_object_unref);
    g_ptr_array_add(comp_src, g_object_ref(src_file));
    kajo_files_op_compress_async(comp_src, dest, "/", NULL, on_msg_done, &st);
    g_main_loop_run(st.loop);
    g_assert_no_error(st.err);
    g_assert_true(st.ok);
    g_autofree char *made = g_build_filename(dest_path, "archive.zip", NULL);
    g_assert_true(g_file_test(made, G_FILE_TEST_IS_REGULAR));
    msg_state_clear(&st);
    g_main_loop_unref(st.loop);

    g_autoptr(GFile) cleanup = g_file_new_for_path(tmp);
    GPtrArray *del = g_ptr_array_new_with_free_func(g_object_unref);
    g_ptr_array_add(del, g_object_ref(cleanup));
    AsyncTestState ast = { .loop = g_main_loop_new(NULL, FALSE) };
    kajo_files_op_delete_permanent_async(del, NULL, on_test_op_done, &ast);
    g_main_loop_run(ast.loop);
    g_main_loop_unref(ast.loop);
    g_ptr_array_unref(del);
}

/* ─── Disk image classification and UDisks2 reply helpers ─── */

static void
test_disk_image_classification(void)
{
    g_assert_true(kajo_files_is_disk_image("application/x-iso9660-image", "anything.bin"));
    g_assert_true(kajo_files_is_disk_image("application/x-cd-image", "x"));
    /* shared-mime-info >= 2.2 type (what GIO reports for ISOs today), upper-case extension */
    g_assert_true(kajo_files_is_disk_image("application/vnd.efi.iso", "AmigaDeveloperCDV2.1.ISO"));
    g_assert_true(kajo_files_is_archive("application/vnd.efi.iso", "AmigaDeveloperCDV2.1.ISO"));
    g_assert_true(kajo_files_is_archive(NULL, "BACKUP.TAR.GZ"));
    g_assert_true(kajo_files_is_disk_image("application/x-raw-disk-image", "disk.img"));
    g_assert_true(kajo_files_is_disk_image("application/octet-stream", "SYSTEM.ISO"));
    g_assert_true(kajo_files_is_disk_image(NULL, "disk.img"));
    /* a known, different type wins over the extension: camera RAW photos, plain text, zip */
    g_assert_false(kajo_files_is_disk_image("image/x-panasonic-raw", "photo.raw"));
    g_assert_false(kajo_files_is_disk_image("text/plain", "notes.iso"));
    g_assert_false(kajo_files_is_disk_image("application/zip", "bundle.iso"));
    /* Apple images cannot be loop-mounted by UDisks2 */
    g_assert_false(kajo_files_is_disk_image("application/x-apple-diskimage", "installer.dmg"));
    g_assert_false(kajo_files_is_disk_image("application/octet-stream", "data.bin"));
    g_assert_false(kajo_files_is_disk_image(NULL, NULL));
}

static GVariant *
parse_managed(const char *text)
{
    g_autoptr(GError) err = NULL;
    GVariant *v = g_variant_parse(G_VARIANT_TYPE("a{oa{sa{sv}}}"), text, NULL, NULL, &err);
    g_assert_no_error(err);
    g_assert_nonnull(v);
    return g_variant_ref_sink(v);
}

static void
test_diskimage_reply_helpers(void)
{
    const char *base = "/org/freedesktop/UDisks2/block_devices/";
    g_autofree char *loop0 = g_strconcat(base, "loop0", NULL);
    g_autofree char *loop1 = g_strconcat(base, "loop1", NULL);
    g_autofree char *loop0p1 = g_strconcat(base, "loop0p1", NULL);
    g_autofree char *loop0p2 = g_strconcat(base, "loop0p2", NULL);
    g_autofree char *loop0p3 = g_strconcat(base, "loop0p3", NULL);
    g_autofree char *loop1p1 = g_strconcat(base, "loop1p1", NULL);

    /* loop0: partitioned image (p2 has a filesystem, p1 is mounted, p3 has none); loop1: other user's */
    g_autoptr(GVariant) managed = parse_managed(
        "{ objectpath '/org/freedesktop/UDisks2/block_devices/loop0': {"
        "    'org.freedesktop.UDisks2.Loop': {'BackingFile': <b'/home/u/disk.img'>, 'SetupByUID': <uint32 1000>},"
        "    'org.freedesktop.UDisks2.PartitionTable': {'Type': <'dos'>} },"
        "  objectpath '/org/freedesktop/UDisks2/block_devices/loop0p2': {"
        "    'org.freedesktop.UDisks2.Partition': {'Table': <objectpath '/org/freedesktop/UDisks2/block_devices/loop0'>, 'Number': <uint32 2>},"
        "    'org.freedesktop.UDisks2.Filesystem': {'MountPoints': <@aay []>} },"
        "  objectpath '/org/freedesktop/UDisks2/block_devices/loop0p1': {"
        "    'org.freedesktop.UDisks2.Partition': {'Table': <objectpath '/org/freedesktop/UDisks2/block_devices/loop0'>, 'Number': <uint32 1>},"
        "    'org.freedesktop.UDisks2.Filesystem': {'MountPoints': <[b'/run/media/u/BOOT']>} },"
        "  objectpath '/org/freedesktop/UDisks2/block_devices/loop0p3': {"
        "    'org.freedesktop.UDisks2.Partition': {'Table': <objectpath '/org/freedesktop/UDisks2/block_devices/loop0'>, 'Number': <uint32 3>} },"
        "  objectpath '/org/freedesktop/UDisks2/block_devices/loop1': {"
        "    'org.freedesktop.UDisks2.Loop': {'BackingFile': <b'/home/u/other.iso'>, 'SetupByUID': <uint32 0>} },"
        "  objectpath '/org/freedesktop/UDisks2/block_devices/loop1p1': {"
        "    'org.freedesktop.UDisks2.Partition': {'Table': <objectpath '/org/freedesktop/UDisks2/block_devices/loop1'>, 'Number': <uint32 1>},"
        "    'org.freedesktop.UDisks2.Filesystem': {'MountPoints': <@aay []>} } }");

    /* loop lookup: exact backing file AND the caller's uid */
    g_autofree char *found = kajo_diskimage_find_loop(managed, "/home/u/disk.img", 1000);
    g_assert_cmpstr(found, ==, loop0);
    g_assert_null(kajo_diskimage_find_loop(managed, "/home/u/disk.img", 1001));
    g_assert_null(kajo_diskimage_find_loop(managed, "/home/u/disk.im", 1000));
    g_assert_null(kajo_diskimage_find_loop(managed, "/home/u/other.iso", 1000));

    /* filesystem lookup: lowest-numbered partition with a filesystem, never another table's */
    g_autofree char *fs = kajo_diskimage_find_filesystem(managed, loop0);
    g_assert_cmpstr(fs, ==, loop0p1);
    g_autofree char *fs1 = kajo_diskimage_find_filesystem(managed, loop1);
    g_assert_cmpstr(fs1, ==, loop1p1);
    g_assert_null(kajo_diskimage_find_filesystem(managed, "/org/freedesktop/UDisks2/block_devices/loop9"));

    /* mount points */
    g_autofree char *mp = kajo_diskimage_first_mount_point(managed, loop0p1);
    g_assert_cmpstr(mp, ==, "/run/media/u/BOOT");
    g_assert_null(kajo_diskimage_first_mount_point(managed, loop0p2));   /* not mounted */
    g_assert_null(kajo_diskimage_first_mount_point(managed, loop0p3));

    /* a filesystem directly on the loop device wins over its (absent) partitions */
    g_autoptr(GVariant) plain = parse_managed(
        "{ objectpath '/org/freedesktop/UDisks2/block_devices/loop4': {"
        "    'org.freedesktop.UDisks2.Loop': {'BackingFile': <b'/tmp/x.iso'>, 'SetupByUID': <uint32 1000>},"
        "    'org.freedesktop.UDisks2.Filesystem': {'MountPoints': <[b'/run/media/u/CD\\303\\244']>} } }");
    g_autofree char *plain_fs = kajo_diskimage_find_filesystem(plain, "/org/freedesktop/UDisks2/block_devices/loop4");
    g_assert_cmpstr(plain_fs, ==, "/org/freedesktop/UDisks2/block_devices/loop4");
    g_autofree char *plain_mp = kajo_diskimage_first_mount_point(plain, plain_fs);
    g_assert_cmpstr(plain_mp, ==, "/run/media/u/CDä");

    /* NULL-safety */
    g_assert_null(kajo_diskimage_find_loop(NULL, "/x", 0));
    g_assert_null(kajo_diskimage_find_filesystem(managed, NULL));
    g_assert_null(kajo_diskimage_first_mount_point(NULL, "/x"));
}

static void
test_network_uri_and_shortcut_items(void)
{
    /* 1. G_FILE_TYPE_SHORTCUT with target_uri becomes mountable & keeps GIcon */
    g_autoptr(GFile) net_root = g_file_new_for_uri("network:///");
    g_autoptr(GFileInfo) sc_info = g_file_info_new();
    g_file_info_set_name(sc_info, "dnssd-domain-MEDIASERVER._smb._tcp");
    g_file_info_set_display_name(sc_info, "MEDIASERVER");
    g_file_info_set_file_type(sc_info, G_FILE_TYPE_SHORTCUT);
    g_file_info_set_attribute_string(sc_info, G_FILE_ATTRIBUTE_STANDARD_TARGET_URI, "smb://192.168.0.154/");
    g_autoptr(GIcon) themed = g_themed_icon_new("network-server-symbolic");
    g_file_info_set_icon(sc_info, themed);

    g_autoptr(KajoFileItem) sc_item = kajo_file_item_new_from_info(net_root, sc_info);
    g_assert_nonnull(sc_item);
    g_assert_true(kajo_file_item_is_mountable(sc_item));
    g_assert_false(kajo_file_item_is_dir(sc_item));
    g_assert_cmpstr(kajo_file_item_get_target_uri(sc_item), ==, "smb://192.168.0.154/");
    g_assert_nonnull(kajo_file_item_get_gicon(sc_item));
    g_assert_cmpstr(kajo_file_item_get_type_description(sc_item), ==, "SMB Network Location");
    g_autofree char *sub_smb = kajo_file_item_format_subtitle(sc_item);
    g_assert_cmpstr(sub_smb, ==, "[ SMB ]");

    /* Shortcut without target_uri stays non-mountable */
    g_autoptr(GFileInfo) bare_sc = g_file_info_new();
    g_file_info_set_name(bare_sc, "orphan");
    g_file_info_set_file_type(bare_sc, G_FILE_TYPE_SHORTCUT);
    g_autoptr(KajoFileItem) bare_item = kajo_file_item_new_from_info(net_root, bare_sc);
    g_assert_nonnull(bare_item);
    g_assert_false(kajo_file_item_is_mountable(bare_item));

    /* 2. Remote scheme detection, labels, and URI canonicalization */
    g_assert_true(kajo_files_network_is_remote_uri("smb://192.168.0.154/"));
    g_assert_true(kajo_files_network_is_remote_uri("sftp://user@nas.local/data"));
    g_assert_true(kajo_files_network_is_remote_uri("davs://cloud.example/remote.php/dav"));
    g_assert_false(kajo_files_network_is_remote_uri("file:///home/user"));
    g_assert_false(kajo_files_network_is_remote_uri("network:///"));
    g_assert_false(kajo_files_network_is_remote_uri("trash:///"));

    g_assert_cmpstr(kajo_files_network_scheme_label("smb://192.168.0.154/"), ==, "[ SMB ]");
    g_assert_cmpstr(kajo_files_network_scheme_label("sftp://host/"), ==, "[ SFTP ]");
    g_assert_cmpstr(kajo_files_network_scheme_label("davs://host/"), ==, "[ WEBDAV ]");
    g_assert_cmpstr(kajo_files_network_scheme_label("ftp://host/"), ==, "[ FTP ]");
    g_assert_cmpstr(kajo_files_network_scheme_label("nfs://host/"), ==, "[ NFS ]");

    g_autofree char *c1 = kajo_files_network_canonicalize_uri("SMB://MEDIASERVER.LOCAL/");
    g_autofree char *c2 = kajo_files_network_canonicalize_uri("smb://mediaserver.local");
    g_assert_cmpstr(c1, ==, c2);
    g_assert_cmpstr(c1, ==, "smb://mediaserver.local");

    /* 3. Avahi DNS-SD service URI builder */
    g_autofree char *u_smb = kajo_files_network_build_service_uri("_smb._tcp", "mediaserver.local", "192.168.0.154", 445, NULL, NULL);
    g_assert_cmpstr(u_smb, ==, "smb://192.168.0.154/");

    g_autofree char *u_smb_port = kajo_files_network_build_service_uri("_smb._tcp", "mediaserver.local", "192.168.0.154", 1445, NULL, NULL);
    g_assert_cmpstr(u_smb_port, ==, "smb://192.168.0.154:1445/");

    g_autofree char *u_smb_v6 = kajo_files_network_build_service_uri("_smb._tcp", "mediaserver.local", "fd5d::1", 445, NULL, NULL);
    g_assert_cmpstr(u_smb_v6, ==, "smb://[fd5d::1]/");

    g_autofree char *u_sftp = kajo_files_network_build_service_uri("_sftp-ssh._tcp", "nas.local", NULL, 2222, "srv/files", "alice");
    g_assert_cmpstr(u_sftp, ==, "sftp://alice@nas.local:2222/srv/files");

    g_autofree char *u_davs = kajo_files_network_build_service_uri("_webdavs._tcp", "cloud.local", "10.0.0.5", 443, "/remote.php/dav", NULL);
    g_assert_cmpstr(u_davs, ==, "davs://10.0.0.5/remote.php/dav");

    g_assert_null(kajo_files_network_build_service_uri("_airplay._tcp", "tv.local", "10.0.0.9", 7000, NULL, NULL));

    /* 4. XBEL saved servers persistence and deduplication */
    g_autoptr(GError) err = NULL;
    g_autofree char *tmp_dir = g_dir_make_tmp("kajo-net-servers-XXXXXX", &err);
    g_assert_no_error(err);
    g_autofree char *servers_path = g_build_filename(tmp_dir, "gtk-4.0", "servers", NULL);

    g_assert_true(kajo_files_network_record_server_to_file(servers_path, "smb://192.168.0.154/", "Windows shares on 192.168.0.154", &err));
    g_assert_no_error(err);
    g_assert_true(kajo_files_network_record_server_to_file(servers_path, "sftp://nas.local/media", NULL, &err));
    g_assert_no_error(err);
    g_assert_false(kajo_files_network_record_server_to_file(servers_path, "file:///tmp", "Local", &err));
    g_assert_nonnull(err);
    g_clear_error(&err);

    g_autoptr(GPtrArray) loaded = g_ptr_array_new_with_free_func(g_object_unref);
    g_autoptr(GHashTable) seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    /* Pre-seed SMB server without trailing slash to test canonical deduplication */
    g_hash_table_add(seen, kajo_files_network_canonicalize_uri("smb://192.168.0.154"));

    kajo_files_network_load_saved_servers_from_file(servers_path, loaded, seen);
    g_assert_cmpuint(loaded->len, ==, 1);
    KajoFileItem *only = g_ptr_array_index(loaded, 0);
    g_assert_cmpstr(kajo_file_item_get_target_uri(only), ==, "sftp://nas.local/media");
    g_assert_cmpstr(kajo_file_item_get_display_name(only), ==, "media on nas.local");
    g_assert_true(kajo_file_item_is_mountable(only));

    /* 5. Cancelled network:/// enumeration returns G_IO_ERROR_CANCELLED immediately */
    g_autoptr(GCancellable) cancel = g_cancellable_new();
    g_cancellable_cancel(cancel);
    GPtrArray *cancelled_res = kajo_files_network_enumerate_sync(net_root, NULL, cancel, &err);
    g_assert_null(cancelled_res);
    g_assert_true(g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED));
    g_clear_error(&err);

    g_unlink(servers_path);
    g_autofree char *gtk4_dir = g_build_filename(tmp_dir, "gtk-4.0", NULL);
    g_rmdir(gtk4_dir);
    g_rmdir(tmp_dir);
}

static void
test_dnd_validation_and_actions(void)
{
    g_autofree char *tmp = g_dir_make_tmp("kajo-dnd-XXXXXX", NULL);
    g_assert_nonnull(tmp);
    g_autofree char *dir_a = g_build_filename(tmp, "a", NULL);
    g_autofree char *dir_a_sub = g_build_filename(dir_a, "sub", NULL);
    g_autofree char *dir_b = g_build_filename(tmp, "b", NULL);
    g_autofree char *file_in_a = g_build_filename(dir_a, "doc.txt", NULL);
    g_assert_cmpint(g_mkdir_with_parents(dir_a_sub, 0755), ==, 0);
    g_assert_cmpint(g_mkdir_with_parents(dir_b, 0755), ==, 0);
    g_assert_true(g_file_set_contents(file_in_a, "hello", -1, NULL));

    g_autoptr(GFile) fa = g_file_new_for_path(dir_a);
    g_autoptr(GFile) fa_sub = g_file_new_for_path(dir_a_sub);
    g_autoptr(GFile) fb = g_file_new_for_path(dir_b);
    g_autoptr(GFile) fdoc = g_file_new_for_path(file_in_a);
    g_autoptr(GFile) ftrash = g_file_new_for_uri("trash:///");
    g_autoptr(GFile) farch = g_file_new_for_uri("archive:///tmp/x.zip!/");
    g_autoptr(GFile) frec = g_file_new_for_uri("recent:///");
    g_autoptr(GFile) fnet = g_file_new_for_uri("network:///");

    /* Destination writability */
    g_assert_true(kajo_files_dnd_dest_is_writable(fb));
    g_assert_true(kajo_files_dnd_dest_is_writable(ftrash));
    g_assert_false(kajo_files_dnd_dest_is_writable(farch));
    g_assert_false(kajo_files_dnd_dest_is_writable(frec));
    g_assert_false(kajo_files_dnd_dest_is_writable(fnet));
    g_assert_false(kajo_files_dnd_dest_is_writable(NULL));

    /* Reject dropping folder onto itself or into its descendant */
    g_autoptr(GPtrArray) src_dir = g_ptr_array_new_with_free_func(g_object_unref);
    g_ptr_array_add(src_dir, g_object_ref(fa));
    gboolean is_trash = FALSE;
    g_assert_false(kajo_files_dnd_can_drop_files(src_dir, fa, &is_trash));
    g_assert_false(kajo_files_dnd_can_drop_files(src_dir, fa_sub, &is_trash));
    g_assert_true(kajo_files_dnd_can_drop_files(src_dir, fb, &is_trash));
    g_assert_false(is_trash);

    /* Drop onto Trash sets is_trash = TRUE and action = MOVE */
    g_assert_true(kajo_files_dnd_can_drop_files(src_dir, ftrash, &is_trash));
    g_assert_true(is_trash);
    g_assert_cmpuint(kajo_files_dnd_choose_action(src_dir, ftrash, 0), ==, GDK_ACTION_MOVE);

    /* Same-filesystem move vs same-dir move no-op vs explicit copy */
    g_autoptr(GPtrArray) src_file = g_ptr_array_new_with_free_func(g_object_unref);
    g_ptr_array_add(src_file, g_object_ref(fdoc));
    g_assert_cmpuint(kajo_files_dnd_choose_action(src_file, fb, 0), ==, GDK_ACTION_MOVE);
    g_assert_cmpuint(kajo_files_dnd_choose_action(src_file, fb, GDK_ACTION_COPY), ==, GDK_ACTION_COPY);
    g_assert_cmpuint(kajo_files_dnd_choose_action(src_file, fa, 0), ==, 0);
    g_assert_cmpuint(kajo_files_dnd_choose_action(src_file, fa, GDK_ACTION_COPY), ==, GDK_ACTION_COPY);

    /* GDK_TYPE_FILE_LIST and text/uri-list GValue extraction */
    GSList *fl = g_slist_append(NULL, fdoc);
    GdkFileList *gdk_fl = gdk_file_list_new_from_list(fl);
    g_slist_free(fl);
    GValue v_fl = G_VALUE_INIT;
    g_value_init(&v_fl, GDK_TYPE_FILE_LIST);
    g_value_set_boxed(&v_fl, gdk_fl);
    g_boxed_free(GDK_TYPE_FILE_LIST, gdk_fl);
    g_autoptr(GPtrArray) ext1 = kajo_files_dnd_extract_files_from_value(&v_fl);
    g_value_unset(&v_fl);
    g_assert_nonnull(ext1);
    g_assert_cmpuint(ext1->len, ==, 1);
    g_assert_true(g_file_equal(g_ptr_array_index(ext1, 0), fdoc));

    g_autofree char *uri_a = g_file_get_uri(fdoc);
    g_autofree char *uri_list = g_strdup_printf("# comment\r\n%s\r\n", uri_a);
    GValue v_str = G_VALUE_INIT;
    g_value_init(&v_str, G_TYPE_STRING);
    g_value_set_string(&v_str, uri_list);
    g_autoptr(GPtrArray) ext2 = kajo_files_dnd_extract_files_from_value(&v_str);
    g_value_unset(&v_str);
    g_assert_nonnull(ext2);
    g_assert_cmpuint(ext2->len, ==, 1);
    g_assert_true(g_file_equal(g_ptr_array_index(ext2, 0), fdoc));

    g_unlink(file_in_a);
    g_rmdir(dir_a_sub);
    g_rmdir(dir_a);
    g_rmdir(dir_b);
    g_rmdir(tmp);
}

typedef struct {
    guint    events;
    guint    finished_events;
    guint    max_item_index;
    guint    last_item_total;
    guint64  max_bytes_done;
    guint64  last_bytes_total;
    gboolean saw_is_move;
    gboolean saw_source_uri;
    gboolean saw_dest_uri;
    gboolean destroyed;
    gboolean done_already;
    gboolean fired_after_done;
} ProgressProbe;

static void
on_test_transfer_progress(const KajoFileOpProgress *p, gpointer user_data)
{
    ProgressProbe *pr = user_data;
    if (pr->done_already) {
        pr->fired_after_done = TRUE;
        return;
    }
    pr->events++;
    if (p->item_finished)
        pr->finished_events++;
    if (p->item_index > pr->max_item_index)
        pr->max_item_index = p->item_index;
    pr->last_item_total = p->item_total;
    if (p->bytes_done > pr->max_bytes_done)
        pr->max_bytes_done = p->bytes_done;
    pr->last_bytes_total = p->bytes_total;
    if (p->is_move)
        pr->saw_is_move = TRUE;
    if (p->source_dir_uri && p->source_dir_uri[0] != '\0')
        pr->saw_source_uri = TRUE;
    if (p->dest_dir_uri && p->dest_dir_uri[0] != '\0')
        pr->saw_dest_uri = TRUE;
}

static void
on_test_progress_destroy(gpointer user_data)
{
    ProgressProbe *pr = user_data;
    pr->destroyed = TRUE;
}

typedef struct {
    GMainLoop     *loop;
    gboolean       ok;
    ProgressProbe *probe;
} ProgressDoneCtx;

static void
on_progress_done_cb(gboolean success,
                    const char *msg G_GNUC_UNUSED,
                    GError *err G_GNUC_UNUSED,
                    gpointer user_data)
{
    ProgressDoneCtx *d = user_data;
    d->ok = success;
    if (d->probe)
        d->probe->done_already = TRUE;
    g_main_loop_quit(d->loop);
}

static void
test_transfer_progress_and_headless_paste(void)
{
    g_autofree char *tmp = g_dir_make_tmp("kajo-files-prog-XXXXXX", NULL);
    g_assert_nonnull(tmp);
    g_autofree char *src_dir = g_build_filename(tmp, "src", NULL);
    g_autofree char *dst_dir = g_build_filename(tmp, "dst", NULL);
    g_autofree char *sub_dir = g_build_filename(src_dir, "nested", NULL);
    g_assert_cmpint(g_mkdir_with_parents(sub_dir, 0755), ==, 0);
    g_assert_cmpint(g_mkdir_with_parents(dst_dir, 0755), ==, 0);

    g_autofree char *buf = g_malloc(16384);
    memset(buf, 'K', 16384);
    g_autofree char *f1 = g_build_filename(src_dir, "alpha.bin", NULL);
    g_autofree char *f2 = g_build_filename(sub_dir, "beta.bin", NULL);
    g_assert_true(g_file_set_contents(f1, buf, 16384, NULL));
    g_assert_true(g_file_set_contents(f2, buf, 8192, NULL));

    g_autoptr(GFile) gf1 = g_file_new_for_path(f1);
    g_autoptr(GFile) gsub = g_file_new_for_path(sub_dir);
    g_autoptr(GFile) gdst = g_file_new_for_path(dst_dir);
    g_autoptr(GPtrArray) items = g_ptr_array_new_with_free_func(g_object_unref);
    g_ptr_array_add(items, g_object_ref(gf1));
    g_ptr_array_add(items, g_object_ref(gsub));

    /* 1. Copy with byte progress + item_finished callbacks */
    ProgressProbe copy_probe = {0};
    ProgressDoneCtx done = { .loop = g_main_loop_new(NULL, FALSE), .probe = &copy_probe };
    kajo_files_op_transfer_with_progress_async(
        items, gdst, FALSE, NULL,
        on_test_transfer_progress, &copy_probe, on_test_progress_destroy,
        on_progress_done_cb, &done);
    g_main_loop_run(done.loop);
    /* Drain any queued idles to verify zero callbacks fire after completion */
    while (g_main_context_pending(NULL))
        g_main_context_iteration(NULL, FALSE);

    g_assert_true(done.ok);
    g_assert_true(copy_probe.destroyed);
    g_assert_false(copy_probe.fired_after_done);
    g_assert_cmpuint(copy_probe.events, >=, 2);
    g_assert_cmpuint(copy_probe.last_item_total, ==, 2);
    g_assert_cmpuint(copy_probe.last_bytes_total, ==, 16384 + 8192);
    g_assert_cmpuint(copy_probe.max_bytes_done, ==, 16384 + 8192);
    g_assert_true(copy_probe.saw_source_uri);
    g_assert_true(copy_probe.saw_dest_uri);

    /* 2. Headless cut-paste with progress */
    g_autofree char *dst2_dir = g_build_filename(tmp, "dst2", NULL);
    g_assert_cmpint(g_mkdir_with_parents(dst2_dir, 0755), ==, 0);
    g_autoptr(GFile) gdst2 = g_file_new_for_path(dst2_dir);

    kajo_files_clipboard_set(items, TRUE);
    ProgressProbe move_probe = {0};
    done.ok = FALSE;
    done.probe = &move_probe;
    kajo_files_clipboard_paste_with_progress_async(
        gdst2, NULL,
        on_test_transfer_progress, &move_probe, on_test_progress_destroy,
        on_progress_done_cb, &done);
    g_main_loop_run(done.loop);
    while (g_main_context_pending(NULL))
        g_main_context_iteration(NULL, FALSE);

    g_assert_true(done.ok);
    g_assert_true(move_probe.destroyed);
    g_assert_false(move_probe.fired_after_done);
    g_assert_true(move_probe.saw_is_move);
    g_assert_cmpuint(move_probe.last_item_total, ==, 2);
    g_assert_false(g_file_test(f1, G_FILE_TEST_EXISTS));
    g_autofree char *moved_f1 = g_build_filename(dst2_dir, "alpha.bin", NULL);
    g_assert_true(g_file_test(moved_f1, G_FILE_TEST_IS_REGULAR));

    /* 3. Empty clipboard still destroys progress_user_data cleanly */
    ProgressProbe empty_probe = {0};
    done.ok = TRUE;
    done.probe = &empty_probe;
    kajo_files_clipboard_paste_with_progress_async(
        gdst2, NULL,
        on_test_transfer_progress, &empty_probe, on_test_progress_destroy,
        on_progress_done_cb, &done);
    g_assert_false(done.ok);
    g_assert_true(empty_probe.destroyed);

    g_main_loop_unref(done.loop);

    g_autoptr(GFile) cleanup = g_file_new_for_path(tmp);
    GPtrArray *del = g_ptr_array_new_with_free_func(g_object_unref);
    g_ptr_array_add(del, g_object_ref(cleanup));
    AsyncTestState ast = { .loop = g_main_loop_new(NULL, FALSE) };
    kajo_files_op_delete_permanent_async(del, NULL, on_test_op_done, &ast);
    g_main_loop_run(ast.loop);
    g_main_loop_unref(ast.loop);
    g_ptr_array_unref(del);
}

static void
test_audit_regression_fixes(void)
{
    g_autofree char *tmp = g_dir_make_tmp("kajo-files-audit-XXXXXX", NULL);
    g_assert_nonnull(tmp);

    /* 1. P0-1: Archive symlink escape & g_mkdir_with_parents directory traversal */
    g_autofree char *outside_dir = g_build_filename(tmp, "outside_target", NULL);
    g_autofree char *ext_dest = g_build_filename(tmp, "ext_dest", NULL);
    g_assert_cmpint(g_mkdir_with_parents(outside_dir, 0755), ==, 0);
    g_assert_cmpint(g_mkdir_with_parents(ext_dest, 0755), ==, 0);

    g_autofree char *sym_tar = g_build_filename(tmp, "symlink_escape.tar", NULL);
    const TarSpec sym_specs[] = {
        { "pkg/a", AE_IFLNK, NULL, 0777, outside_dir, NULL },
        { "pkg/a/evil_abs/payload.txt", AE_IFREG, "pwn", 0644, NULL, NULL },
        { "pkg/b", AE_IFLNK, NULL, 0777, "../../outside_target", NULL },
        { "pkg/b/evil_rel/payload.txt", AE_IFREG, "pwn", 0644, NULL, NULL },
        { "pkg/good.txt", AE_IFREG, "safe", 0644, NULL, NULL },
        { "pkg/sub/safe_link", AE_IFLNK, NULL, 0777, "../good.txt", NULL },
    };
    write_test_tar(sym_tar, sym_specs, G_N_ELEMENTS(sym_specs));

    g_autoptr(GFile) sym_arch = g_file_new_for_path(sym_tar);
    g_autoptr(GFile) ext_dest_f = g_file_new_for_path(ext_dest);
    MsgState st = { .loop = g_main_loop_new(NULL, FALSE) };
    kajo_files_op_extract_archive_async(sym_arch, ext_dest_f, NULL, on_msg_done, &st);
    g_main_loop_run(st.loop);
    g_assert_no_error(st.err);
    g_assert_true(st.ok);

    g_autofree char *evil_abs_dir = g_build_filename(outside_dir, "evil_abs", NULL);
    g_autofree char *evil_rel_dir = g_build_filename(outside_dir, "evil_rel", NULL);
    g_autofree char *out_pkg = g_build_filename(ext_dest, "pkg", NULL);
    g_autofree char *out_a = g_build_filename(out_pkg, "a", NULL);
    g_autofree char *out_b = g_build_filename(out_pkg, "b", NULL);
    g_autofree char *out_good = g_build_filename(out_pkg, "good.txt", NULL);
    g_autofree char *out_safe_link = g_build_filename(out_pkg, "sub", "safe_link", NULL);
    g_assert_false(g_file_test(evil_abs_dir, G_FILE_TEST_EXISTS));
    g_assert_false(g_file_test(evil_rel_dir, G_FILE_TEST_EXISTS));
    g_assert_false(g_file_test(out_a, G_FILE_TEST_IS_SYMLINK));
    g_assert_false(g_file_test(out_b, G_FILE_TEST_IS_SYMLINK));
    g_assert_true(g_file_test(out_good, G_FILE_TEST_IS_REGULAR));
    g_assert_true(g_file_test(out_safe_link, G_FILE_TEST_IS_SYMLINK));
    msg_state_clear(&st);

    /* 2. P1-2: Streaming archive entry with unset size extracts full data (not 0 bytes) */
    g_autofree char *stream_zip = g_build_filename(tmp, "streaming.zip", NULL);
    {
        struct archive *w = archive_write_new();
        g_assert_cmpint(archive_write_set_format_zip(w), ==, ARCHIVE_OK);
        g_assert_cmpint(archive_write_open_filename(w, stream_zip), ==, ARCHIVE_OK);
        struct archive_entry *e = archive_entry_new();
        archive_entry_set_pathname(e, "streamed.txt");
        archive_entry_set_filetype(e, AE_IFREG);
        archive_entry_set_perm(e, 0644);
        archive_entry_unset_size(e);
        g_assert_cmpint(archive_write_header(w, e), >=, ARCHIVE_WARN);
        const char *payload = "streaming-zip-payload-12345";
        g_assert_cmpint(archive_write_data(w, payload, strlen(payload)), ==, (la_ssize_t)strlen(payload));
        archive_entry_free(e);
        archive_write_close(w);
        archive_write_free(w);
    }
    g_autofree char *stream_out = g_build_filename(tmp, "stream_out", NULL);
    g_assert_cmpint(g_mkdir_with_parents(stream_out, 0755), ==, 0);
    g_autoptr(GFile) stream_arch_f = g_file_new_for_path(stream_zip);
    g_autoptr(GFile) stream_out_f = g_file_new_for_path(stream_out);
    kajo_files_op_extract_archive_async(stream_arch_f, stream_out_f, NULL, on_msg_done, &st);
    g_main_loop_run(st.loop);
    g_assert_no_error(st.err);
    g_assert_true(st.ok);
    g_autofree char *streamed_file = g_build_filename(stream_out, "streamed.txt", NULL);
    g_autofree char *streamed_data = NULL;
    g_assert_true(g_file_get_contents(streamed_file, &streamed_data, NULL, NULL));
    g_assert_cmpstr(streamed_data, ==, "streaming-zip-payload-12345");
    msg_state_clear(&st);

    /* 3. P0-2: Copy/move folder into self, descendant, or symlink-aliased descendant rejected */
    g_autofree char *foo_dir = g_build_filename(tmp, "foo", NULL);
    g_autofree char *foo_sub = g_build_filename(foo_dir, "sub", NULL);
    g_autofree char *foo_link = g_build_filename(tmp, "foo_link", NULL);
    g_autofree char *foo_file = g_build_filename(foo_dir, "data.txt", NULL);
    g_assert_cmpint(g_mkdir_with_parents(foo_sub, 0755), ==, 0);
    g_assert_true(g_file_set_contents(foo_file, "hello", -1, NULL));
    g_assert_cmpint(symlink(foo_dir, foo_link), ==, 0);

    g_autoptr(GFile) g_foo = g_file_new_for_path(foo_dir);
    g_autoptr(GFile) g_foo_sub = g_file_new_for_path(foo_sub);
    g_autofree char *foo_link_sub = g_build_filename(foo_link, "sub", NULL);
    g_autoptr(GFile) g_foo_link_sub = g_file_new_for_path(foo_link_sub);
    g_autoptr(GPtrArray) foo_arr = g_ptr_array_new_with_free_func(g_object_unref);
    g_ptr_array_add(foo_arr, g_object_ref(g_foo));

    /* Self copy */
    kajo_files_op_transfer_async(foo_arr, g_foo, FALSE, NULL, on_msg_done, &st);
    g_main_loop_run(st.loop);
    g_assert_false(st.ok);
    g_assert_true(g_error_matches(st.err, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT));
    msg_state_clear(&st);

    /* Descendant copy */
    kajo_files_op_transfer_async(foo_arr, g_foo_sub, FALSE, NULL, on_msg_done, &st);
    g_main_loop_run(st.loop);
    g_assert_false(st.ok);
    g_assert_true(g_error_matches(st.err, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT));
    msg_state_clear(&st);

    /* Symlink-aliased descendant copy */
    kajo_files_op_transfer_async(foo_arr, g_foo_link_sub, FALSE, NULL, on_msg_done, &st);
    g_main_loop_run(st.loop);
    g_assert_false(st.ok);
    g_assert_true(g_error_matches(st.err, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT));
    msg_state_clear(&st);

    /* 4. P2-6: Failed cut-paste preserves cut clipboard until a valid paste succeeds */
    kajo_files_clipboard_set(foo_arr, TRUE);
    g_assert_true(kajo_files_clipboard_has_files());
    kajo_files_clipboard_paste_async(g_foo_sub, NULL, on_msg_done, &st);
    g_main_loop_run(st.loop);
    g_assert_false(st.ok);
    g_assert_true(kajo_files_clipboard_has_files()); /* preserved on failure! */
    msg_state_clear(&st);

    g_autofree char *valid_dest = g_build_filename(tmp, "valid_dest", NULL);
    g_assert_cmpint(g_mkdir_with_parents(valid_dest, 0755), ==, 0);
    g_autoptr(GFile) g_valid_dest = g_file_new_for_path(valid_dest);
    kajo_files_clipboard_paste_async(g_valid_dest, NULL, on_msg_done, &st);
    g_main_loop_run(st.loop);
    g_assert_no_error(st.err);
    g_assert_true(st.ok);
    g_assert_false(kajo_files_clipboard_has_files()); /* cleared only on success! */
    msg_state_clear(&st);

    /* 5. P1-3: Broken symlink at destination is not overwritten on copy */
    g_autofree char *broken_dst = g_build_filename(tmp, "broken_dst", NULL);
    g_assert_cmpint(g_mkdir_with_parents(broken_dst, 0755), ==, 0);
    g_autofree char *dangling = g_build_filename(broken_dst, "note.txt", NULL);
    g_assert_cmpint(symlink("/nonexistent/kajo-target-missing", dangling), ==, 0);
    g_autofree char *src_note = g_build_filename(tmp, "note.txt", NULL);
    g_assert_true(g_file_set_contents(src_note, "fresh", -1, NULL));

    g_autoptr(GFile) g_src_note = g_file_new_for_path(src_note);
    g_autoptr(GFile) g_broken_dst = g_file_new_for_path(broken_dst);
    g_autoptr(GPtrArray) note_arr = g_ptr_array_new_with_free_func(g_object_unref);
    g_ptr_array_add(note_arr, g_object_ref(g_src_note));
    kajo_files_op_transfer_async(note_arr, g_broken_dst, FALSE, NULL, on_msg_done, &st);
    g_main_loop_run(st.loop);
    g_assert_no_error(st.err);
    g_assert_true(st.ok);
    g_assert_true(g_file_test(dangling, G_FILE_TEST_IS_SYMLINK)); /* intact! */
    g_autofree char *copied_note = g_build_filename(broken_dst, "note (copy).txt", NULL);
    g_assert_true(g_file_test(copied_note, G_FILE_TEST_IS_REGULAR));
    msg_state_clear(&st);

    /* 6. P1-1: Deeply nested directory compression (heap buffer, no 64 KiB/frame stack blowup) */
    g_autofree char *deep_root = g_build_filename(tmp, "deep_root", NULL);
    g_autofree char *deep_cur = g_strdup(deep_root);
    for (int d = 0; d < 40; d++) {
        char *next = g_strdup_printf("%s/d%d", deep_cur, d);
        g_free(deep_cur);
        deep_cur = next;
    }
    g_assert_cmpint(g_mkdir_with_parents(deep_cur, 0755), ==, 0);
    g_autofree char *deep_leaf = g_build_filename(deep_cur, "leaf.txt", NULL);
    g_assert_true(g_file_set_contents(deep_leaf, "deep-ok", -1, NULL));
    g_autoptr(GFile) g_deep_root = g_file_new_for_path(deep_root);
    g_autoptr(GFile) g_tmp_dir = g_file_new_for_path(tmp);
    g_autoptr(GPtrArray) deep_arr = g_ptr_array_new_with_free_func(g_object_unref);
    g_ptr_array_add(deep_arr, g_object_ref(g_deep_root));
    kajo_files_op_compress_async(deep_arr, g_tmp_dir, "deep.tar.gz", NULL, on_msg_done, &st);
    g_main_loop_run(st.loop);
    g_assert_no_error(st.err);
    g_assert_true(st.ok);
    msg_state_clear(&st);

    /* 7. P2-8: Non-UTF-8 raw POSIX filename safely sanitized before casefolding */
    const char raw_non_utf8[] = "bad_\xFF\xFE_file.txt";
    g_autoptr(KajoFileItem) bad_utf8_item = kajo_file_item_new_manual(
        NULL, raw_non_utf8, raw_non_utf8, "text/plain", 10, 0, 0644, FALSE, FALSE);
    g_assert_nonnull(bad_utf8_item);
    g_assert_true(g_utf8_validate(kajo_file_item_get_display_name(bad_utf8_item), -1, NULL));
    g_assert_true(kajo_file_item_matches_filter(bad_utf8_item, TRUE, "bad_"));

    g_main_loop_unref(st.loop);

    g_autoptr(GFile) cleanup = g_file_new_for_path(tmp);
    GPtrArray *del = g_ptr_array_new_with_free_func(g_object_unref);
    g_ptr_array_add(del, g_object_ref(cleanup));
    AsyncTestState ast = { .loop = g_main_loop_new(NULL, FALSE) };
    kajo_files_op_delete_permanent_async(del, NULL, on_test_op_done, &ast);
    g_main_loop_run(ast.loop);
    g_main_loop_unref(ast.loop);
    g_ptr_array_unref(del);
}

/* ─── Mock gvfsd-trash GFile to test trash:/// deletion & Empty Trash without touching user Trash ─── */

typedef struct {
    char     *name;
    gboolean  is_dir;
    gboolean  fail_not_found;
    gboolean  fail_perm_denied;
    gboolean  deleted;
} MockTrashEntry;

typedef struct {
    GPtrArray *entries;          /* MockTrashEntry* (top-level items) */
    gboolean   enum_open;
    guint      nested_delete_attempts;
    guint      delete_while_enum_open;
} MockTrashStore;

static void
mock_trash_entry_free(gpointer data)
{
    MockTrashEntry *e = data;
    if (!e) return;
    g_free(e->name);
    g_free(e);
}

static MockTrashEntry *
mock_trash_store_add(MockTrashStore *store, const char *name, gboolean is_dir)
{
    MockTrashEntry *e = g_new0(MockTrashEntry, 1);
    e->name = g_strdup(name);
    e->is_dir = is_dir;
    g_ptr_array_add(store->entries, e);
    return e;
}

typedef struct _MockTrashFile MockTrashFile;
typedef struct _MockTrashFileClass MockTrashFileClass;
struct _MockTrashFile {
    GObject         parent_instance;
    MockTrashStore *store;
    char           *path; /* "/", "/foo", or "/dir/child" */
};
struct _MockTrashFileClass {
    GObjectClass parent_class;
};

#define MOCK_TYPE_TRASH_FILE (mock_trash_file_get_type())
GType mock_trash_file_get_type(void);
static void mock_trash_file_iface_init(GFileIface *iface);

G_DEFINE_TYPE_WITH_CODE(MockTrashFile, mock_trash_file, G_TYPE_OBJECT,
                        G_IMPLEMENT_INTERFACE(G_TYPE_FILE, mock_trash_file_iface_init))

static MockTrashFile *
mock_trash_file_new(MockTrashStore *store, const char *path)
{
    MockTrashFile *f = g_object_new(MOCK_TYPE_TRASH_FILE, NULL);
    f->store = store;
    f->path = g_strdup(path);
    return f;
}

typedef struct _MockTrashEnum MockTrashEnum;
typedef struct _MockTrashEnumClass MockTrashEnumClass;
struct _MockTrashEnum {
    GFileEnumerator parent_instance;
    MockTrashStore *store;
    char           *dir_path;
    guint           idx;
    gboolean        closed;
};
struct _MockTrashEnumClass {
    GFileEnumeratorClass parent_class;
};

#define MOCK_TYPE_TRASH_ENUM (mock_trash_enum_get_type())
GType mock_trash_enum_get_type(void);
G_DEFINE_TYPE(MockTrashEnum, mock_trash_enum, G_TYPE_FILE_ENUMERATOR)

static GFileInfo *
mock_trash_enum_next_file(GFileEnumerator *enumerator,
                          GCancellable    *cancellable G_GNUC_UNUSED,
                          GError         **error G_GNUC_UNUSED)
{
    MockTrashEnum *self = (MockTrashEnum *)enumerator;
    if (g_strcmp0(self->dir_path, "/") == 0) {
        while (self->idx < self->store->entries->len) {
            MockTrashEntry *e = g_ptr_array_index(self->store->entries, self->idx++);
            if (e->deleted)
                continue;
            GFileInfo *info = g_file_info_new();
            g_file_info_set_name(info, e->name);
            g_file_info_set_file_type(info, e->is_dir ? G_FILE_TYPE_DIRECTORY : G_FILE_TYPE_REGULAR);
            return info;
        }
        return NULL;
    }
    /* Any trashed directory exposes a nested child to catch illegal recursion. */
    if (self->idx == 0) {
        self->idx = 1;
        GFileInfo *info = g_file_info_new();
        g_file_info_set_name(info, "nested.txt");
        g_file_info_set_file_type(info, G_FILE_TYPE_REGULAR);
        return info;
    }
    return NULL;
}

static gboolean
mock_trash_enum_close(GFileEnumerator *enumerator,
                      GCancellable    *cancellable G_GNUC_UNUSED,
                      GError         **error G_GNUC_UNUSED)
{
    MockTrashEnum *self = (MockTrashEnum *)enumerator;
    if (!self->closed) {
        self->closed = TRUE;
        if (g_strcmp0(self->dir_path, "/") == 0)
            self->store->enum_open = FALSE;
    }
    return TRUE;
}

static void
mock_trash_enum_finalize(GObject *obj)
{
    MockTrashEnum *self = (MockTrashEnum *)obj;
    if (!self->closed && g_strcmp0(self->dir_path, "/") == 0)
        self->store->enum_open = FALSE;
    g_free(self->dir_path);
    G_OBJECT_CLASS(mock_trash_enum_parent_class)->finalize(obj);
}

static void
mock_trash_enum_class_init(MockTrashEnumClass *klass)
{
    GObjectClass *oclass = G_OBJECT_CLASS(klass);
    GFileEnumeratorClass *eclass = G_FILE_ENUMERATOR_CLASS(klass);
    oclass->finalize = mock_trash_enum_finalize;
    eclass->next_file = mock_trash_enum_next_file;
    eclass->close_fn = mock_trash_enum_close;
}

static void
mock_trash_enum_init(MockTrashEnum *self G_GNUC_UNUSED)
{
}

static char *
mock_trash_get_uri_scheme(GFile *file G_GNUC_UNUSED)
{
    return g_strdup("trash");
}

static gboolean
mock_trash_has_uri_scheme(GFile *file G_GNUC_UNUSED, const char *uri_scheme)
{
    return g_ascii_strcasecmp(uri_scheme, "trash") == 0;
}

static char *
mock_trash_get_uri(GFile *file)
{
    MockTrashFile *self = (MockTrashFile *)file;
    return g_strconcat("trash://", self->path, NULL);
}

static char *
mock_trash_get_basename(GFile *file)
{
    MockTrashFile *self = (MockTrashFile *)file;
    return g_path_get_basename(self->path);
}

static GFile *
mock_trash_get_child_for_display_name(GFile *file, const char *display_name, GError **error G_GNUC_UNUSED)
{
    MockTrashFile *self = (MockTrashFile *)file;
    g_autofree char *child_path = g_strcmp0(self->path, "/") == 0
        ? g_strconcat("/", display_name, NULL)
        : g_strconcat(self->path, "/", display_name, NULL);
    return G_FILE(mock_trash_file_new(self->store, child_path));
}

static GFile *
mock_trash_resolve_relative_path(GFile *file, const char *relative_path)
{
    return mock_trash_get_child_for_display_name(file, relative_path, NULL);
}

static GFileInfo *
mock_trash_query_info(GFile               *file,
                      const char          *attributes G_GNUC_UNUSED,
                      GFileQueryInfoFlags  flags G_GNUC_UNUSED,
                      GCancellable        *cancellable G_GNUC_UNUSED,
                      GError             **error)
{
    MockTrashFile *self = (MockTrashFile *)file;
    if (g_strcmp0(self->path, "/") == 0) {
        GFileInfo *info = g_file_info_new();
        g_file_info_set_name(info, "/");
        g_file_info_set_file_type(info, G_FILE_TYPE_DIRECTORY);
        return info;
    }
    const char *rel = self->path[0] == '/' ? self->path + 1 : self->path;
    if (strchr(rel, '/') != NULL) {
        g_autofree char *bn = g_path_get_basename(rel);
        GFileInfo *info = g_file_info_new();
        g_file_info_set_name(info, bn);
        g_file_info_set_file_type(info, G_FILE_TYPE_REGULAR);
        return info;
    }
    for (guint i = 0; i < self->store->entries->len; i++) {
        MockTrashEntry *e = g_ptr_array_index(self->store->entries, i);
        if (!e->deleted && g_strcmp0(e->name, rel) == 0) {
            GFileInfo *info = g_file_info_new();
            g_file_info_set_name(info, e->name);
            g_file_info_set_file_type(info, e->is_dir ? G_FILE_TYPE_DIRECTORY : G_FILE_TYPE_REGULAR);
            return info;
        }
    }
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "No such trash entry");
    return NULL;
}

static GFileEnumerator *
mock_trash_enumerate_children(GFile               *file,
                              const char          *attributes G_GNUC_UNUSED,
                              GFileQueryInfoFlags  flags G_GNUC_UNUSED,
                              GCancellable        *cancellable G_GNUC_UNUSED,
                              GError             **error G_GNUC_UNUSED)
{
    MockTrashFile *self = (MockTrashFile *)file;
    MockTrashEnum *en = g_object_new(MOCK_TYPE_TRASH_ENUM, "container", file, NULL);
    en->store = self->store;
    en->dir_path = g_strdup(self->path);
    if (g_strcmp0(self->path, "/") == 0)
        self->store->enum_open = TRUE;
    return G_FILE_ENUMERATOR(en);
}

static gboolean
mock_trash_delete_file(GFile         *file,
                       GCancellable  *cancellable G_GNUC_UNUSED,
                       GError       **error)
{
    MockTrashFile *self = (MockTrashFile *)file;
    if (self->store->enum_open)
        self->store->delete_while_enum_open++;

    if (g_strcmp0(self->path, "/") == 0) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
                            "The trash folder may not be deleted");
        return FALSE;
    }

    const char *rel = self->path[0] == '/' ? self->path + 1 : self->path;
    if (strchr(rel, '/') != NULL) {
        /* Exact gvfsd-trash behavior: non-top-level trash items cannot be deleted. */
        self->store->nested_delete_attempts++;
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
                            "Items in the trash may not be modified");
        return FALSE;
    }

    for (guint i = 0; i < self->store->entries->len; i++) {
        MockTrashEntry *e = g_ptr_array_index(self->store->entries, i);
        if (g_strcmp0(e->name, rel) == 0) {
            if (e->deleted || e->fail_not_found) {
                g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "Already gone");
                return FALSE;
            }
            if (e->fail_perm_denied) {
                g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
                                    "Failed to delete the item from the trash");
                return FALSE;
            }
            e->deleted = TRUE;
            return TRUE;
        }
    }

    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "No such trash entry");
    return FALSE;
}

static void
mock_trash_file_finalize(GObject *obj)
{
    MockTrashFile *self = (MockTrashFile *)obj;
    g_free(self->path);
    G_OBJECT_CLASS(mock_trash_file_parent_class)->finalize(obj);
}

static void
mock_trash_file_class_init(MockTrashFileClass *klass)
{
    G_OBJECT_CLASS(klass)->finalize = mock_trash_file_finalize;
}

static void
mock_trash_file_init(MockTrashFile *self G_GNUC_UNUSED)
{
}

static void
mock_trash_file_iface_init(GFileIface *iface)
{
    iface->get_uri_scheme = mock_trash_get_uri_scheme;
    iface->has_uri_scheme = mock_trash_has_uri_scheme;
    iface->get_uri = mock_trash_get_uri;
    iface->get_basename = mock_trash_get_basename;
    iface->resolve_relative_path = mock_trash_resolve_relative_path;
    iface->get_child_for_display_name = mock_trash_get_child_for_display_name;
    iface->query_info = mock_trash_query_info;
    iface->enumerate_children = mock_trash_enumerate_children;
    iface->delete_file = mock_trash_delete_file;
}

static void
test_trash_nonrecursive_delete_and_empty(void)
{
    /* 1. Deleting a non-empty trashed directory directly must NOT recurse into trash:/// */
    MockTrashStore store = { .entries = g_ptr_array_new_with_free_func(mock_trash_entry_free) };
    MockTrashEntry *dir_entry = mock_trash_store_add(&store, "trashed_folder", TRUE);
    g_autoptr(GFile) trashed_dir = G_FILE(mock_trash_file_new(&store, "/trashed_folder"));
    g_autoptr(GError) err = NULL;

    g_assert_true(files_ops_delete_file_recursive_sync(trashed_dir, NULL, &err));
    g_assert_no_error(err);
    g_assert_true(dir_entry->deleted);
    g_assert_cmpuint(store.nested_delete_attempts, ==, 0);

    /* 2. Empty Trash closes enumerator before deleting and removes files + non-empty dirs */
    g_ptr_array_set_size(store.entries, 0);
    MockTrashEntry *e_file = mock_trash_store_add(&store, "doc.txt", FALSE);
    MockTrashEntry *e_dir  = mock_trash_store_add(&store, "project_dir", TRUE);
    MockTrashEntry *e_gone = mock_trash_store_add(&store, "vanished.txt", FALSE);
    e_gone->fail_not_found = TRUE;

    g_autoptr(GFile) trash_root = G_FILE(mock_trash_file_new(&store, "/"));
    g_autofree char *msg = NULL;
    g_assert_true(files_ops_empty_trash_root_sync(trash_root, NULL, &msg, &err));
    g_assert_no_error(err);
    g_assert_true(e_file->deleted);
    g_assert_true(e_dir->deleted);
    g_assert_cmpuint(store.nested_delete_attempts, ==, 0);
    g_assert_cmpuint(store.delete_while_enum_open, ==, 0);
    g_assert_cmpstr(msg, ==, "Emptied Trash (2 item(s) removed)");
    g_clear_pointer(&msg, g_free);

    /* 3. Empty Trash when already empty returns clean message */
    g_ptr_array_set_size(store.entries, 0);
    g_assert_true(files_ops_empty_trash_root_sync(trash_root, NULL, &msg, &err));
    g_assert_no_error(err);
    g_assert_cmpstr(msg, ==, "Trash is already empty");
    g_clear_pointer(&msg, g_free);

    /* 4. Single failing item does not abort deleting subsequent trash items */
    MockTrashEntry *e_bad   = mock_trash_store_add(&store, "locked_dir", TRUE);
    e_bad->fail_perm_denied = TRUE;
    MockTrashEntry *e_after = mock_trash_store_add(&store, "after_locked.txt", FALSE);

    g_assert_false(files_ops_empty_trash_root_sync(trash_root, NULL, &msg, &err));
    g_assert_nonnull(err);
    g_assert_true(strstr(err->message, "Emptied 1 item(s), failed to delete 1 item(s)") != NULL);
    g_assert_false(e_bad->deleted);
    g_assert_true(e_after->deleted);
    g_assert_cmpuint(store.nested_delete_attempts, ==, 0);
    g_assert_cmpuint(store.delete_while_enum_open, ==, 0);

    g_ptr_array_unref(store.entries);
}

typedef struct {
    GMainLoop *loop;
    GPtrArray *items;
    gboolean   truncated;
    GError    *error;
    gboolean   done;
} RecursiveSearchResultCtx;

static void
on_test_recursive_search_done(GPtrArray *items, gboolean truncated, GError *error, gpointer user_data)
{
    RecursiveSearchResultCtx *ctx = user_data;
    ctx->items = items;
    ctx->truncated = truncated;
    ctx->error = error ? g_error_copy(error) : NULL;
    ctx->done = TRUE;
    if (ctx->loop)
        g_main_loop_quit(ctx->loop);
}

static gboolean
on_search_test_timeout(gpointer user_data)
{
    g_main_loop_quit((GMainLoop *)user_data);
    return G_SOURCE_REMOVE;
}

static void
test_recursive_subfolder_search(void)
{
    g_autofree char *root = g_dir_make_tmp("kajo-rec-search-XXXXXX", NULL);
    g_assert_nonnull(root);

    /* Create nested directory structure including .git, hidden dir, and symlink loop */
    g_autofree char *sub_a = g_build_filename(root, "alpha", "nested", NULL);
    g_autofree char *sub_git = g_build_filename(root, ".git", "objects", NULL);
    g_autofree char *sub_hidden = g_build_filename(root, ".secret", NULL);
    g_assert_cmpint(g_mkdir_with_parents(sub_a, 0755), ==, 0);
    g_assert_cmpint(g_mkdir_with_parents(sub_git, 0755), ==, 0);
    g_assert_cmpint(g_mkdir_with_parents(sub_hidden, 0755), ==, 0);

    g_autofree char *f_top = g_build_filename(root, "report_top.txt", NULL);
    g_autofree char *f_nested = g_build_filename(sub_a, "report_deep.txt", NULL);
    g_autofree char *f_other = g_build_filename(sub_a, "notes.md", NULL);
    g_autofree char *f_git = g_build_filename(sub_git, "report_git.txt", NULL);
    g_autofree char *f_hidden = g_build_filename(sub_hidden, "report_hidden.txt", NULL);
    g_assert_true(g_file_set_contents(f_top, "top", -1, NULL));
    g_assert_true(g_file_set_contents(f_nested, "deep", -1, NULL));
    g_assert_true(g_file_set_contents(f_other, "other", -1, NULL));
    g_assert_true(g_file_set_contents(f_git, "git", -1, NULL));
    g_assert_true(g_file_set_contents(f_hidden, "hidden", -1, NULL));

    /* Circular directory symlink should never infinite-loop */
    g_autofree char *loop_link = g_build_filename(sub_a, "loop_back", NULL);
    g_assert_cmpint(symlink(root, loop_link), ==, 0);

    g_autoptr(GFile) root_dir = g_file_new_for_path(root);
    g_autoptr(GMainLoop) loop = g_main_loop_new(NULL, FALSE);
    g_autoptr(GCancellable) cancel = g_cancellable_new();

    /* 1. Default search (show_hidden=FALSE): skips .git & .secret, finds top + nested */
    RecursiveSearchResultCtx ctx = { .loop = loop };
    guint tid = g_timeout_add_seconds(5, on_search_test_timeout, loop);
    kajo_files_search_recursive_async(root_dir, "report", FALSE, 100, cancel,
                                      on_test_recursive_search_done, &ctx);
    g_main_loop_run(loop);
    g_source_remove(tid);

    g_assert_true(ctx.done);
    g_assert_no_error(ctx.error);
    g_assert_false(ctx.truncated);
    g_assert_nonnull(ctx.items);
    g_assert_cmpuint(ctx.items->len, ==, 2);

    gboolean saw_top = FALSE, saw_deep = FALSE;
    for (guint i = 0; i < ctx.items->len; i++) {
        KajoFileItem *it = g_ptr_array_index(ctx.items, i);
        const char *nm = kajo_file_item_get_name(it);
        const char *rel = kajo_file_item_get_rel_path(it);
        if (g_strcmp0(nm, "report_top.txt") == 0) {
            saw_top = TRUE;
            g_assert_cmpstr(rel, ==, "");
        } else if (g_strcmp0(nm, "report_deep.txt") == 0) {
            saw_deep = TRUE;
            g_assert_cmpstr(rel, ==, "alpha/nested");
        }
    }
    g_assert_true(saw_top);
    g_assert_true(saw_deep);
    g_clear_pointer(&ctx.items, g_ptr_array_unref);

    /* 2. show_hidden=TRUE finds .secret/report_hidden.txt while still skipping .git */
    RecursiveSearchResultCtx ctx_h = { .loop = loop };
    tid = g_timeout_add_seconds(5, on_search_test_timeout, loop);
    kajo_files_search_recursive_async(root_dir, "report", TRUE, 100, cancel,
                                      on_test_recursive_search_done, &ctx_h);
    g_main_loop_run(loop);
    g_source_remove(tid);

    g_assert_true(ctx_h.done);
    g_assert_no_error(ctx_h.error);
    g_assert_cmpuint(ctx_h.items->len, ==, 3);
    g_clear_pointer(&ctx_h.items, g_ptr_array_unref);

    /* 3. Truncation cap (max_results=1) sets truncated=TRUE */
    RecursiveSearchResultCtx ctx_cap = { .loop = loop };
    tid = g_timeout_add_seconds(5, on_search_test_timeout, loop);
    kajo_files_search_recursive_async(root_dir, "report", FALSE, 1, cancel,
                                      on_test_recursive_search_done, &ctx_cap);
    g_main_loop_run(loop);
    g_source_remove(tid);

    g_assert_true(ctx_cap.done);
    g_assert_no_error(ctx_cap.error);
    g_assert_true(ctx_cap.truncated);
    g_assert_cmpuint(ctx_cap.items->len, ==, 1);
    g_clear_pointer(&ctx_cap.items, g_ptr_array_unref);

    /* 4. Pre-cancelled cancellable returns G_IO_ERROR_CANCELLED */
    g_autoptr(GCancellable) precancel = g_cancellable_new();
    g_cancellable_cancel(precancel);
    RecursiveSearchResultCtx ctx_can = { .loop = loop };
    tid = g_timeout_add_seconds(5, on_search_test_timeout, loop);
    kajo_files_search_recursive_async(root_dir, "report", FALSE, 100, precancel,
                                      on_test_recursive_search_done, &ctx_can);
    g_main_loop_run(loop);
    g_source_remove(tid);

    g_assert_true(ctx_can.done);
    g_assert_null(ctx_can.items);
    g_assert_error(ctx_can.error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
    g_clear_error(&ctx_can.error);

    /* Cleanup temp tree */
    g_unlink(loop_link);
    g_unlink(f_hidden);
    g_unlink(f_git);
    g_unlink(f_other);
    g_unlink(f_nested);
    g_unlink(f_top);
    g_rmdir(sub_hidden);
    g_rmdir(sub_git);
    g_autofree char *dotgit = g_build_filename(root, ".git", NULL);
    g_rmdir(dotgit);
    g_rmdir(sub_a);
    g_autofree char *alpha = g_build_filename(root, "alpha", NULL);
    g_rmdir(alpha);
    g_rmdir(root);
}

int
main(int argc, char *argv[])
{
    g_autofree char *cache_tmp = g_dir_make_tmp("kajo-test-cache-XXXXXX", NULL);
    g_setenv("XDG_CACHE_HOME", cache_tmp, TRUE);
    g_test_init(&argc, &argv, NULL);

    g_test_add_func("/files/format-size", test_format_size);
    g_test_add_func("/files/format-permissions", test_format_permissions);
    g_test_add_func("/files/sorting-and-filtering", test_sorting_and_filtering);
    g_test_add_func("/files/async-enum-and-ops", test_async_enum_and_ops);
    g_test_add_func("/files/large-directory-scale", test_large_directory_scale);
    g_test_add_func("/files/breadcrumb-and-selection-restore", test_breadcrumb_chain_and_selection_restore);
    g_test_add_func("/files/clipboard-and-exec-toggle", test_clipboard_parsing_and_exec_toggle);
    g_test_add_func("/files/clipboard-cap-no-truncation", test_clipboard_buffer_cap_never_truncates);
    g_test_add_func("/files/rebuild-selection-policy", test_rebuild_selection_policy);
    g_test_add_func("/files/archive-uri-roundtrip-table", test_archive_uri_roundtrip_table);
    g_test_add_func("/files/archive-path-normalizer", test_archive_path_normalizer);
    g_test_add_func("/files/real-path-and-prune", test_real_path_and_prune);
    g_test_add_func("/files/archive-extraction-hardening", test_archive_extraction_hardening);
    g_test_add_func("/files/archive-listing-and-preview-safety", test_archive_listing_and_preview_safety);
    g_test_add_func("/files/archive-root-copy-and-odd-names", test_archive_root_copy_and_odd_archive_names);
    g_test_add_func("/files/disk-image-classification", test_disk_image_classification);
    g_test_add_func("/files/disk-image-udisks-reply-helpers", test_diskimage_reply_helpers);
    g_test_add_func("/files/archive-virtual-folders-and-ops", test_archive_virtual_folders_and_ops);
    g_test_add_func("/files/network-uri-and-shortcut-items", test_network_uri_and_shortcut_items);
    g_test_add_func("/files/dnd-validation-and-actions", test_dnd_validation_and_actions);
    g_test_add_func("/files/transfer-progress-and-paste", test_transfer_progress_and_headless_paste);
    g_test_add_func("/files/audit-regression-fixes", test_audit_regression_fixes);
    g_test_add_func("/files/trash-nonrecursive-delete-and-empty", test_trash_nonrecursive_delete_and_empty);
    g_test_add_func("/files/recursive-subfolder-search", test_recursive_subfolder_search);

    return g_test_run();
}
