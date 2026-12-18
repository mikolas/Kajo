#include "../src/ide/ide_buffer.h"
#include "../src/ide/ide_session.h"
#include "../src/ide/ide_window.h"
#include "../src/ide/ide_window_private.h"

#include <glib.h>
#include <glib/gstdio.h>
#include <gtk/gtk.h>
#include <gtksourceview/gtksource.h>
#include <string.h>

static void
rm_rf(const char *path)
{
  if (!path || !g_file_test(path, G_FILE_TEST_EXISTS)) return;
  if (g_file_test(path, G_FILE_TEST_IS_DIR)) {
    GDir *dir = g_dir_open(path, 0, NULL);
    if (dir) {
      const char *name;
      while ((name = g_dir_read_name(dir)) != NULL) {
        g_autofree char *child = g_build_filename(path, name, NULL);
        rm_rf(child);
      }
      g_dir_close(dir);
    }
    g_rmdir(path);
  } else {
    g_unlink(path);
  }
}

static void
drain_main_context(void)
{
  GMainContext *ctx = g_main_context_default();
  for (int i = 0; i < 40 && g_main_context_pending(ctx); i++) {
    g_main_context_iteration(ctx, FALSE);
  }
}

static void
test_workspace_hash_isolation(void)
{
  g_autofree char *tmp = g_dir_make_tmp("kajo-sess-hash-XXXXXX", NULL);
  g_autofree char *ws_a = g_build_filename(tmp, "proj_a", NULL);
  g_autofree char *ws_b = g_build_filename(tmp, "proj_b", NULL);
  g_assert_cmpint(g_mkdir_with_parents(ws_a, 0700), ==, 0);
  g_assert_cmpint(g_mkdir_with_parents(ws_b, 0700), ==, 0);

  g_autofree char *ws_a_slash = g_strdup_printf("%s/", ws_a);
  g_autofree char *h_a1 = ide_session_workspace_hash(ws_a);
  g_autofree char *h_a2 = ide_session_workspace_hash(ws_a_slash);
  g_autofree char *h_b = ide_session_workspace_hash(ws_b);

  g_assert_cmpstr(h_a1, ==, h_a2);
  g_assert_cmpstr(h_a1, !=, h_b);

  g_autofree char *dir_a = ide_session_get_dir(ws_a);
  g_autofree char *dir_b = ide_session_get_dir(ws_b);
  g_assert_cmpstr(dir_a, !=, dir_b);

  rm_rf(tmp);
}

static void
test_session_atomic_roundtrip(void)
{
  g_autofree char *tmp = g_dir_make_tmp("kajo-sess-rt-XXXXXX", NULL);
  g_autofree char *state_dir = g_build_filename(tmp, "state", NULL);
  g_autofree char *ws_dir = g_build_filename(tmp, "workspace", NULL);
  g_assert_cmpint(g_mkdir_with_parents(ws_dir, 0700), ==, 0);
  g_setenv("XDG_STATE_HOME", state_dir, TRUE);

  g_autofree char *f1 = g_build_filename(ws_dir, "main.c", NULL);
  g_autofree char *f2 = g_build_filename(ws_dir, "util.c", NULL);

  g_autoptr(GPtrArray) tabs = g_ptr_array_new_with_free_func(ide_session_tab_free);

  IdeSessionTab *t0 = ide_session_tab_new();
  t0->id = g_strdup("tab-0");
  t0->file_path = g_strdup(f1);
  t0->title = g_strdup("main.c");
  t0->line_1based = 12;
  t0->col_1based = 5;
  t0->modified = FALSE;
  g_ptr_array_add(tabs, t0);

  IdeSessionTab *t1 = ide_session_tab_new();
  t1->id = g_strdup("tab-1");
  t1->file_path = g_strdup(f2);
  t1->title = g_strdup("util.c");
  t1->line_1based = 42;
  t1->col_1based = 9;
  t1->modified = TRUE;
  t1->draft_text = g_strdup("int dirty_fn(void) { return 7; }\n");
  t1->baseline_sha256 = ide_session_compute_sha256("int old_fn(void) { return 0; }\n");
  g_ptr_array_add(tabs, t1);

  IdeSessionTab *t2 = ide_session_tab_new();
  t2->id = g_strdup("tab-2");
  t2->file_path = NULL;
  t2->title = g_strdup("[No Name]");
  t2->line_1based = 2;
  t2->col_1based = 3;
  t2->modified = TRUE;
  t2->draft_text = g_strdup("scratch notes\nline 2\n");
  g_ptr_array_add(tabs, t2);

  GError *err = NULL;
  g_assert_true(ide_session_save(ws_dir, tabs, 1, &err));
  g_assert_no_error(err);

  IdeSessionState *loaded = ide_session_load(ws_dir, &err);
  g_assert_no_error(err);
  g_assert_nonnull(loaded);
  g_assert_cmpuint(loaded->active_index, ==, 1);
  g_assert_cmpuint(loaded->tabs->len, ==, 3);

  IdeSessionTab *r0 = g_ptr_array_index(loaded->tabs, 0);
  g_assert_cmpstr(r0->file_path, ==, f1);
  g_assert_cmpuint(r0->line_1based, ==, 12);
  g_assert_cmpuint(r0->col_1based, ==, 5);
  g_assert_false(r0->modified);
  g_assert_null(r0->draft_text);

  IdeSessionTab *r1 = g_ptr_array_index(loaded->tabs, 1);
  g_assert_cmpstr(r1->file_path, ==, f2);
  g_assert_cmpuint(r1->line_1based, ==, 42);
  g_assert_cmpuint(r1->col_1based, ==, 9);
  g_assert_true(r1->modified);
  g_assert_cmpstr(r1->draft_text, ==, "int dirty_fn(void) { return 7; }\n");
  g_assert_cmpstr(r1->baseline_sha256, ==, t1->baseline_sha256);

  IdeSessionTab *r2 = g_ptr_array_index(loaded->tabs, 2);
  g_assert_null(r2->file_path);
  g_assert_cmpstr(r2->title, ==, "[No Name]");
  g_assert_true(r2->modified);
  g_assert_cmpstr(r2->draft_text, ==, "scratch notes\nline 2\n");

  /* Single-file draft lookup for CLI open */
  IdeSessionTab *found = ide_session_find_draft_for_file(ws_dir, f2);
  g_assert_nonnull(found);
  g_assert_cmpstr(found->draft_text, ==, "int dirty_fn(void) { return 7; }\n");
  ide_session_tab_free(found);

  g_assert_null(ide_session_find_draft_for_file(ws_dir, f1));

  ide_session_state_free(loaded);

  /* Clear removes session manifest and drafts */
  ide_session_clear(ws_dir);
  g_assert_null(ide_session_load(ws_dir, NULL));

  rm_rf(tmp);
}

static void
test_buffer_save_as_unnamed(void)
{
  g_autofree char *tmp = g_dir_make_tmp("kajo-saveas-XXXXXX", NULL);
  g_autofree char *dest = g_build_filename(tmp, "created.c", NULL);

  IdeBuffer *buf = ide_buffer_new(NULL);
  g_assert_null(ide_buffer_get_file_path(buf));
  g_assert_cmpstr(ide_buffer_get_title(buf), ==, "[No Name]");

  ide_buffer_set_text(buf, "int answer = 42;\n");
  g_assert_true(ide_buffer_get_modified(buf));

  /* Normal save on unnamed buffer returns INVALID_FILENAME */
  GError *err = NULL;
  g_assert_false(ide_buffer_save(buf, &err));
  g_assert_error(err, G_IO_ERROR, G_IO_ERROR_INVALID_FILENAME);
  g_clear_error(&err);

  /* Save As writes atomically, updates path/title, clears modified */
  g_assert_true(ide_buffer_save_as(buf, dest, &err));
  g_assert_no_error(err);
  g_assert_cmpstr(ide_buffer_get_file_path(buf), ==, dest);
  g_assert_cmpstr(ide_buffer_get_title(buf), ==, "created.c");
  g_assert_false(ide_buffer_get_modified(buf));

  g_autofree char *disk = NULL;
  g_assert_true(g_file_get_contents(dest, &disk, NULL, NULL));
  g_assert_cmpstr(disk, ==, "int answer = 42;\n");

  /* Subsequent normal save works */
  ide_buffer_set_text(buf, "int answer = 99;\n");
  g_assert_true(ide_buffer_get_modified(buf));
  g_assert_true(ide_buffer_save(buf, &err));
  g_assert_no_error(err);
  g_assert_false(ide_buffer_get_modified(buf));

  g_free(disk);
  disk = NULL;
  g_assert_true(g_file_get_contents(dest, &disk, NULL, NULL));
  g_assert_cmpstr(disk, ==, "int answer = 99;\n");

  ide_buffer_free(buf);
  rm_rf(tmp);
}

static void
test_window_close_guard_and_hot_exit(void)
{
  if (!gdk_display_get_default()) {
    g_test_skip("No GDK display available for GTK4 window test");
    return;
  }

  g_autofree char *tmp = g_dir_make_tmp("kajo-win-he-XXXXXX", NULL);
  g_autofree char *state_dir = g_build_filename(tmp, "state", NULL);
  g_autofree char *ws_dir = g_build_filename(tmp, "ws", NULL);
  g_assert_cmpint(g_mkdir_with_parents(ws_dir, 0700), ==, 0);
  g_setenv("XDG_STATE_HOME", state_dir, TRUE);

  g_autofree char *f_path = g_build_filename(ws_dir, "demo.c", NULL);
  g_assert_true(g_file_set_contents(f_path, "line1\nline2\nline3\nline4\n", -1, NULL));

  /* 1. Open window, edit file, verify normal close triggers confirm overlay */
  KajoIdeWindow *win = kajo_ide_window_new(NULL, ws_dir);
  g_assert_nonnull(win);
  kajo_ide_window_open_path(win, f_path, 3, 2);

  IdeBuffer *buf = ide_window_get_active_buffer(win);
  g_assert_nonnull(buf);
  ide_buffer_set_text(buf, "line1\nline2\nline3_edited\nline4\n");
  ide_window_move_cursor_to_line_col(win, 3, 4);
  g_assert_true(ide_buffer_get_modified(buf));

  IdeAction close_act = { .type = IDE_ACTION_BUFFER_CLOSE };
  ide_window_dispatch_action(win, &close_act);
  g_assert_true(gtk_widget_get_visible(win->confirm_overlay));
  g_assert_false(win->confirm_is_window_close);
  g_assert_cmpuint(win->buffers->len, ==, 1);

  /* Cancel closes modal and preserves edits */
  ide_window_confirm_action_cancel(win);
  g_assert_false(gtk_widget_get_visible(win->confirm_overlay));
  g_assert_true(ide_buffer_get_modified(ide_window_get_active_buffer(win)));

  /* Add a second modified [No Name] buffer */
  IdeBuffer *unnamed = ide_buffer_new(NULL);
  ide_buffer_set_text(unnamed, "unsaved scratch\n");
  g_ptr_array_add(win->buffers, unnamed);
  win->active_buf_idx = 1;
  ide_window_bind_active_buffer_to_view(win);

  /* Force close closes unnamed immediately without confirmation overlay */
  IdeAction force_act = { .type = IDE_ACTION_BUFFER_FORCE_CLOSE };
  ide_window_dispatch_action(win, &force_act);
  g_assert_false(gtk_widget_get_visible(win->confirm_overlay));
  g_assert_cmpuint(win->buffers->len, ==, 1);

  /* Re-add unnamed dirty buffer for Hot Exit round-trip test */
  IdeBuffer *unnamed2 = ide_buffer_new(NULL);
  ide_buffer_set_text(unnamed2, "hot exit scratch\n");
  g_ptr_array_add(win->buffers, unnamed2);

  /* 2. Hot Exit disabled -> close-request blocks teardown & opens window modal */
  win->config_hot_exit = FALSE;
  gboolean handled = FALSE;
  g_signal_emit_by_name(win, "close-request", &handled);
  g_assert_true(handled);
  g_assert_true(gtk_widget_get_visible(win->confirm_overlay));
  g_assert_true(win->confirm_is_window_close);
  ide_window_confirm_action_cancel(win);

  /* 3. Hot Exit enabled -> close-request saves session & drafts and allows close */
  win->config_hot_exit = TRUE;
  handled = TRUE;
  g_signal_emit_by_name(win, "close-request", &handled);
  g_assert_false(handled);

  gtk_window_destroy(GTK_WINDOW(win));
  drain_main_context();

  /* Simulate external disk edit while IDE is closed */
  g_assert_true(g_file_set_contents(f_path, "line1_external\nline2\nline3\nline4\n", -1, NULL));

  /* 4. Reopen window on same workspace -> restores tabs, drafts, banner & conflict */
  KajoIdeWindow *win2 = kajo_ide_window_new(NULL, ws_dir);
  g_assert_nonnull(win2);
  g_assert_cmpuint(win2->buffers->len, ==, 2);
  g_assert_true(gtk_widget_get_visible(win2->recovery_bar));

  IdeBuffer *r0 = g_ptr_array_index(win2->buffers, 0);
  g_assert_cmpstr(ide_buffer_get_file_path(r0), ==, f_path);
  g_assert_true(ide_buffer_get_modified(r0));
  g_assert_true(ide_buffer_get_collision(r0));
  g_autofree char *r0_txt = ide_buffer_get_text(r0);
  g_assert_cmpstr(r0_txt, ==, "line1\nline2\nline3_edited\nline4\n");

  guint cur_ln = 0, cur_col = 0;
  ide_window_get_cursor_line_col(win2, &cur_ln, &cur_col);
  g_assert_cmpuint(cur_ln, ==, 3);
  g_assert_cmpuint(cur_col, ==, 4);

  IdeBuffer *r1 = g_ptr_array_index(win2->buffers, 1);
  g_assert_null(ide_buffer_get_file_path(r1));
  g_assert_true(ide_buffer_get_modified(r1));
  g_autofree char *r1_txt = ide_buffer_get_text(r1);
  g_assert_cmpstr(r1_txt, ==, "hot exit scratch\n");

  /* 5. DISCARD DRAFTS clears drafts, reloads disk file, hides recovery banner */
  ide_window_recovery_discard_drafts(win2);
  g_assert_false(gtk_widget_get_visible(win2->recovery_bar));
  g_assert_null(ide_session_load(ws_dir, NULL));
  g_assert_cmpuint(win2->buffers->len, ==, 1);
  IdeBuffer *after = g_ptr_array_index(win2->buffers, 0);
  g_assert_false(ide_buffer_get_modified(after));
  g_autofree char *after_txt = ide_buffer_get_text(after);
  g_assert_cmpstr(after_txt, ==, "line1_external\nline2\nline3\nline4\n");

  gtk_window_destroy(GTK_WINDOW(win2));
  drain_main_context();

  rm_rf(tmp);
}

int
main(int argc, char *argv[])
{
  gtk_init_check();
  gtk_source_init();
  g_test_init(&argc, &argv, NULL);

  g_test_add_func("/ide/session/workspace_hash_isolation", test_workspace_hash_isolation);
  g_test_add_func("/ide/session/atomic_roundtrip", test_session_atomic_roundtrip);
  g_test_add_func("/ide/buffer/save_as_unnamed", test_buffer_save_as_unnamed);
  g_test_add_func("/ide/window/close_guard_and_hot_exit", test_window_close_guard_and_hot_exit);

  return g_test_run();
}
