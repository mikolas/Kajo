#include <gtk/gtk.h>
#include <gio/gio.h>
#include <glib/gstdio.h>

#include "../src/amiga/amiga_window.h"
#include "../src/amiga/amiga_window_private.h"
#include "../src/amiga/amiga_hrm_view.h"
#include "../src/amiga/amiga_project.h"
#include "../src/amiga/amiga_project_ui.h"

static void
drain_main_context(void)
{
  for (int i = 0; i < 32 && g_main_context_iteration(NULL, FALSE); i++) {
    /* drain pending idle/timeout sources */
  }
}

static void
dispose_twice_and_unref(GtkWidget *w)
{
  g_assert_nonnull(w);
  g_object_ref_sink(w);
  if (GTK_IS_WINDOW(w)) {
    gtk_widget_realize(w);
  }
  drain_main_context();

  /* First dispose: Phase 1 (detach) + Phase 2 (parent dispose). */
  g_object_run_dispose(G_OBJECT(w));
  drain_main_context();

  /* Second dispose: must be a clean, idempotent no-op. */
  g_object_run_dispose(G_OBJECT(w));
  drain_main_context();

  /* Final unref: triggers Phase 3 (finalize) to free detached subviews. */
  g_object_unref(w);
  drain_main_context();
}

static void
test_amiga_window_preview_modes_lifecycle(void)
{
  const char *modes[] = {
    "welcome",
    "edit",
    "build_err",
    "setup",
    "running",
    "running_snap",
    "attach",
    "paused",
    "copper",
    "chips",
    "dma",
    "hrm",
  };

  for (size_t i = 0; i < G_N_ELEMENTS(modes); i++) {
    KajoAmigaWindow *win = kajo_amiga_window_new(NULL);
    kajo_amiga_window_set_preview_mode(win, modes[i]);
    dispose_twice_and_unref(GTK_WIDGET(win));
  }
}

static void
test_amiga_window_project_dir_lifecycle(void)
{
  g_autoptr(GError) err = NULL;
  g_autofree char *tmp_dir = g_dir_make_tmp("kajo-amiga-lifecycle-XXXXXX", &err);
  g_assert_no_error(err);
  g_assert_nonnull(tmp_dir);

  g_autofree char *src_dir = g_build_filename(tmp_dir, "src", NULL);
  g_assert_cmpint(g_mkdir_with_parents(src_dir, 0755), ==, 0);

  g_autofree char *asm_path = g_build_filename(src_dir, "main.s", NULL);
  gboolean ok = g_file_set_contents(
      asm_path,
      "  section code,code_c\nstart:\n  rts\n",
      -1,
      &err);
  g_assert_no_error(err);
  g_assert_true(ok);

  g_autofree char *toml_path = g_build_filename(tmp_dir, "kajo-amiga.toml", NULL);
  ok = g_file_set_contents(
      toml_path,
      "[project]\n"
      "name = \"LifecycleTest\"\n"
      "\n"
      "[[targets]]\n"
      "name = \"demo\"\n"
      "kind = \"exe_dh0\"\n"
      "toolchain = \"vasm_vlink\"\n"
      "sources = [\"src/main.s\"]\n",
      -1,
      &err);
  g_assert_no_error(err);
  g_assert_true(ok);

  for (int cycle = 0; cycle < 2; cycle++) {
    KajoAmigaWindow *win = kajo_amiga_window_new(NULL);
    kajo_amiga_window_open_project_dir(win, tmp_dir);
    if (cycle == 1) {
      kajo_amiga_window_set_simulated_column_width(win, 710);
      drain_main_context();
      kajo_amiga_window_set_simulated_column_width(win, 480);
      drain_main_context();
    }
    dispose_twice_and_unref(GTK_WIDGET(win));
  }

  /* Clean up temporary project directory. */
  g_autofree char *cc_dir = g_build_filename(tmp_dir, ".kajo-amiga", NULL);
  g_autofree char *cc_json = g_build_filename(cc_dir, "compile_commands.json", NULL);
  g_unlink(cc_json);
  g_rmdir(cc_dir);
  g_unlink(asm_path);
  g_rmdir(src_dir);
  g_unlink(toml_path);
  g_rmdir(tmp_dir);
}

typedef struct {
  int calls;
} SpyCounter;

static void
spy_project_saved(AmigaProject *proj G_GNUC_UNUSED, gpointer user_data)
{
  SpyCounter *c = user_data;
  if (c) c->calls++;
}

static void
test_amiga_subviews_two_phase_dispose(void)
{
  /* 1. AmigaHrmView embeds plain-C IdeMarkdownView; verify double-dispose + finalize. */
  AmigaHrmView *hrm = amiga_hrm_view_new();
  amiga_hrm_view_lookup(hrm, "$DFF180");
  dispose_twice_and_unref(GTK_WIDGET(hrm));

  /* 2. AmigaProjectSetupView detached before project free must not crash or fire callbacks. */
  SpyCounter spy = {0};
  AmigaProject *proj = amiga_project_new();
  proj->name = g_strdup("DetachTest");
  AmigaProjectSetupView *setup = amiga_project_setup_view_new(spy_project_saved, &spy);
  amiga_project_setup_view_bind(setup, proj, NULL);
  amiga_project_setup_view_detach(setup);
  amiga_project_setup_view_detach(setup); /* idempotent */
  amiga_project_free(proj);
  dispose_twice_and_unref(GTK_WIDGET(setup));
  g_assert_cmpint(spy.calls, ==, 0);
}

static GtkWindow *
find_wizard_modal(GtkWindow *exclude)
{
  GListModel *toplevels = gtk_window_get_toplevels();
  guint n = g_list_model_get_n_items(toplevels);
  for (guint i = 0; i < n; i++) {
    g_autoptr(GtkWindow) w = g_list_model_get_item(toplevels, i);
    if (w && w != exclude && gtk_widget_has_css_class(GTK_WIDGET(w), "shell-amiga-modal")) {
      return w;
    }
  }
  return NULL;
}

static GtkWidget *
find_button_by_label(GtkWidget *root, const char *label)
{
  if (!root) return NULL;
  if (GTK_IS_BUTTON(root)) {
    const char *lbl = gtk_button_get_label(GTK_BUTTON(root));
    if (g_strcmp0(lbl, label) == 0) return root;
  }
  for (GtkWidget *ch = gtk_widget_get_first_child(root);
       ch != NULL;
       ch = gtk_widget_get_next_sibling(ch)) {
    GtkWidget *found = find_button_by_label(ch, label);
    if (found) return found;
  }
  return NULL;
}

static void
collect_entries(GtkWidget *root, GPtrArray *out)
{
  if (!root) return;
  if (GTK_IS_ENTRY(root)) {
    g_ptr_array_add(out, root);
    return;
  }
  for (GtkWidget *ch = gtk_widget_get_first_child(root);
       ch != NULL;
       ch = gtk_widget_get_next_sibling(ch)) {
    collect_entries(ch, out);
  }
}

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
on_flag_destroy(GtkWindow *win G_GNUC_UNUSED, gpointer ud)
{
  gboolean *flag = ud;
  *flag = TRUE;
}

static void
test_amiga_wizard_parent_destroy(void)
{
  KajoAmigaWindow *win = kajo_amiga_window_new(NULL);
  g_object_ref_sink(win);
  gtk_widget_realize(GTK_WIDGET(win));
  drain_main_context();

  amiga_window_act_new_project(win);
  drain_main_context();

  GtkWindow *wiz = find_wizard_modal(GTK_WINDOW(win));
  g_assert_nonnull(wiz);
  g_assert_true(gtk_window_get_transient_for(wiz) == GTK_WINDOW(win));
  g_assert_true(gtk_window_get_destroy_with_parent(wiz));

  gboolean wiz_destroyed = FALSE;
  g_signal_connect(wiz, "destroy", G_CALLBACK(on_flag_destroy), &wiz_destroyed);
  GWeakRef wiz_weak;
  g_weak_ref_init(&wiz_weak, wiz);

  /* Dispose and finalize parent while wizard is still open. */
  g_object_run_dispose(G_OBJECT(win));
  drain_main_context();
  g_object_run_dispose(G_OBJECT(win));
  drain_main_context();
  g_object_unref(win);
  drain_main_context();

  g_assert_true(wiz_destroyed);
  g_autoptr(GtkWindow) still_alive = g_weak_ref_get(&wiz_weak);
  g_assert_null(still_alive);
  g_weak_ref_clear(&wiz_weak);
}

typedef struct {
  int   created_calls;
  int   destroy_calls;
  bool  alive_during_created;
  char *last_dir;
} WizardOwnerSpy;

typedef struct {
  WizardOwnerSpy *spy;
  bool            freed;
} WizardOwnerToken;

static void
spy_wizard_created(const char *dir, gpointer ud)
{
  WizardOwnerToken *tok = ud;
  g_assert_nonnull(tok);
  g_assert_false(tok->freed);
  tok->spy->created_calls++;
  tok->spy->alive_during_created = !tok->freed;
  g_free(tok->spy->last_dir);
  tok->spy->last_dir = g_strdup(dir);
}

static void
spy_wizard_token_destroy(gpointer ud)
{
  WizardOwnerToken *tok = ud;
  g_assert_nonnull(tok);
  g_assert_false(tok->freed);
  tok->freed = true;
  tok->spy->destroy_calls++;
  g_free(tok);
}

static void
test_amiga_wizard_complete_after_parent_dispose(void)
{
  g_autoptr(GError) err = NULL;
  g_autofree char *tmp_dir = g_dir_make_tmp("kajo-amiga-wiz-XXXXXX", &err);
  g_assert_no_error(err);
  g_assert_nonnull(tmp_dir);

  /* 1. Parent window disposed & freed before wizard completes. */
  KajoAmigaWindow *win = kajo_amiga_window_new(NULL);
  g_object_ref_sink(win);
  gtk_widget_realize(GTK_WIDGET(win));
  drain_main_context();

  amiga_window_act_new_project(win);
  drain_main_context();

  GtkWindow *wiz = find_wizard_modal(GTK_WINDOW(win));
  g_assert_nonnull(wiz);

  /* Detach destroy-with-parent to exercise the GWeakRef defense in on_wizard_created. */
  gtk_window_set_destroy_with_parent(wiz, FALSE);

  g_autoptr(GPtrArray) entries = g_ptr_array_new();
  collect_entries(GTK_WIDGET(wiz), entries);
  g_assert_cmpuint(entries->len, >=, 2);
  gtk_editable_set_text(GTK_EDITABLE(g_ptr_array_index(entries, 0)), "AfterDisposeProj");
  gtk_editable_set_text(GTK_EDITABLE(g_ptr_array_index(entries, 1)), tmp_dir);

  GtkWidget *btn_create = find_button_by_label(GTK_WIDGET(wiz), "CREATE PROJECT");
  g_assert_nonnull(btn_create);

  GWeakRef wiz_weak;
  g_weak_ref_init(&wiz_weak, wiz);

  /* Completely dispose and finalize parent window before clicking Create. */
  g_object_run_dispose(G_OBJECT(win));
  drain_main_context();
  g_object_run_dispose(G_OBJECT(win));
  drain_main_context();
  g_object_unref(win);
  drain_main_context();

  /* Completing the wizard must resolve the dead GWeakRef safely without UAF. */
  g_signal_emit_by_name(btn_create, "clicked");
  drain_main_context();

  g_autoptr(GtkWindow) still_alive = g_weak_ref_get(&wiz_weak);
  g_assert_null(still_alive);
  g_weak_ref_clear(&wiz_weak);

  g_autofree char *manifest = g_build_filename(tmp_dir, "AfterDisposeProj", "kajo-amiga.toml", NULL);
  g_assert_true(g_file_test(manifest, G_FILE_TEST_IS_REGULAR));

  /* 2. Verify user_data ownership transfer on create (destroy runs AFTER on_created). */
  WizardOwnerSpy spy_create = {0};
  WizardOwnerToken *tok_create = g_new0(WizardOwnerToken, 1);
  tok_create->spy = &spy_create;

  amiga_project_wizard_present(NULL, NULL, spy_wizard_created, tok_create, spy_wizard_token_destroy);
  drain_main_context();

  GtkWindow *wiz2 = find_wizard_modal(NULL);
  g_assert_nonnull(wiz2);
  g_autoptr(GPtrArray) entries2 = g_ptr_array_new();
  collect_entries(GTK_WIDGET(wiz2), entries2);
  g_assert_cmpuint(entries2->len, >=, 2);
  gtk_editable_set_text(GTK_EDITABLE(g_ptr_array_index(entries2, 0)), "OwnerCreateProj");
  gtk_editable_set_text(GTK_EDITABLE(g_ptr_array_index(entries2, 1)), tmp_dir);

  GtkWidget *btn_create2 = find_button_by_label(GTK_WIDGET(wiz2), "CREATE PROJECT");
  g_assert_nonnull(btn_create2);
  g_signal_emit_by_name(btn_create2, "clicked");
  drain_main_context();

  g_assert_cmpint(spy_create.created_calls, ==, 1);
  g_assert_true(spy_create.alive_during_created);
  g_assert_cmpint(spy_create.destroy_calls, ==, 1);
  g_free(spy_create.last_dir);

  /* 3. Verify user_data_destroy runs exactly once on cancel and on_created is skipped. */
  WizardOwnerSpy spy_cancel = {0};
  WizardOwnerToken *tok_cancel = g_new0(WizardOwnerToken, 1);
  tok_cancel->spy = &spy_cancel;

  amiga_project_wizard_present(NULL, NULL, spy_wizard_created, tok_cancel, spy_wizard_token_destroy);
  drain_main_context();

  GtkWindow *wiz3 = find_wizard_modal(NULL);
  g_assert_nonnull(wiz3);
  GtkWidget *btn_cancel = find_button_by_label(GTK_WIDGET(wiz3), "CANCEL");
  g_assert_nonnull(btn_cancel);
  g_signal_emit_by_name(btn_cancel, "clicked");
  drain_main_context();

  g_assert_cmpint(spy_cancel.created_calls, ==, 0);
  g_assert_cmpint(spy_cancel.destroy_calls, ==, 1);
  g_free(spy_cancel.last_dir);

  rm_rf(tmp_dir);
}

static gboolean
on_wait_timeout(gpointer ud)
{
  gboolean *expired = ud;
  *expired = TRUE;
  return G_SOURCE_REMOVE;
}

static void
wait_weak_ref_cleared(GWeakRef *weak, guint timeout_ms)
{
  gboolean expired = FALSE;
  guint tid = g_timeout_add(timeout_ms, on_wait_timeout, &expired);
  while (!expired) {
    g_autoptr(GObject) obj = g_weak_ref_get(weak);
    if (!obj) break;
    g_main_context_iteration(NULL, TRUE);
  }
  if (!expired) {
    g_source_remove(tid);
  }
  drain_main_context();
}

static void
test_amiga_wizard_browse_cancel_on_destroy(void)
{
  /* 1. Direct wizard destroy with repeated browse clicks and in-flight cancellable. */
  amiga_project_wizard_present(NULL, NULL, NULL, NULL, NULL);
  drain_main_context();

  GtkWindow *wiz = find_wizard_modal(NULL);
  g_assert_nonnull(wiz);
  GtkWidget *btn_browse = find_button_by_label(GTK_WIDGET(wiz), "BROWSE…");
  g_assert_nonnull(btn_browse);

  GWeakRef wiz_weak;
  g_weak_ref_init(&wiz_weak, wiz);

  /* Repeated clicks must cancel and replace prior browse_cancel without leaking. */
  g_signal_emit_by_name(btn_browse, "clicked");
  drain_main_context();
  g_signal_emit_by_name(btn_browse, "clicked");
  drain_main_context();

  /* Destroy wizard while browse dialog is active; pending callback must not UAF. */
  gtk_window_destroy(wiz);
  wait_weak_ref_cleared(&wiz_weak, 2000);

  g_autoptr(GtkWindow) still_alive = g_weak_ref_get(&wiz_weak);
  g_assert_null(still_alive);
  g_weak_ref_clear(&wiz_weak);

  /* 2. Parent destroy while wizard has an active browse dialog. */
  KajoAmigaWindow *win = kajo_amiga_window_new(NULL);
  g_object_ref_sink(win);
  gtk_widget_realize(GTK_WIDGET(win));
  drain_main_context();

  amiga_window_act_new_project(win);
  drain_main_context();

  GtkWindow *wiz2 = find_wizard_modal(GTK_WINDOW(win));
  g_assert_nonnull(wiz2);
  GtkWidget *btn_browse2 = find_button_by_label(GTK_WIDGET(wiz2), "BROWSE…");
  g_assert_nonnull(btn_browse2);

  GWeakRef wiz2_weak;
  g_weak_ref_init(&wiz2_weak, wiz2);

  g_signal_emit_by_name(btn_browse2, "clicked");
  drain_main_context();

  g_object_run_dispose(G_OBJECT(win));
  drain_main_context();
  g_object_run_dispose(G_OBJECT(win));
  drain_main_context();
  g_object_unref(win);
  wait_weak_ref_cleared(&wiz2_weak, 2000);

  g_autoptr(GtkWindow) still_alive2 = g_weak_ref_get(&wiz2_weak);
  g_assert_null(still_alive2);
  g_weak_ref_clear(&wiz2_weak);
}

static void
test_amiga_cycle_cache_and_invalidation(void)
{
  g_autoptr(GError) err = NULL;
  g_autofree char *tmp_dir = g_dir_make_tmp("kajo-amiga-cycle-cache-XXXXXX", &err);
  g_assert_no_error(err);
  g_assert_nonnull(tmp_dir);

  g_autofree char *src_dir = g_build_filename(tmp_dir, "src", NULL);
  g_assert_cmpint(g_mkdir_with_parents(src_dir, 0755), ==, 0);

  /* Build a >1024-byte assembly line to verify 512-byte clamping */
  GString *asm1 = g_string_new("  move.l d0,d1\n; comment line\n  nop ; ");
  for (int i = 0; i < 1024; i++) {
    g_string_append_c(asm1, 'z');
  }
  g_string_append_c(asm1, '\n');

  g_autofree char *asm1_path = g_build_filename(src_dir, "main.s", NULL);
  g_assert_true(g_file_set_contents(asm1_path, asm1->str, -1, &err));
  g_assert_no_error(err);
  g_string_free(asm1, TRUE);

  g_autofree char *asm2_path = g_build_filename(src_dir, "other.s", NULL);
  g_assert_true(g_file_set_contents(asm2_path, "  rts\n", -1, &err));
  g_assert_no_error(err);

  g_autofree char *toml_path = g_build_filename(tmp_dir, "kajo-amiga.toml", NULL);
  g_assert_true(g_file_set_contents(
      toml_path,
      "[project]\n"
      "name = \"CycleCacheTest\"\n\n"
      "[[target]]\n"
      "name = \"demo\"\n"
      "kind = \"exe_dh0\"\n"
      "toolchain = \"vasm_vlink\"\n"
      "sources = [\"src/main.s\", \"src/other.s\"]\n",
      -1,
      &err));
  g_assert_no_error(err);

  KajoAmigaWindow *win = kajo_amiga_window_new(NULL);
  kajo_amiga_window_open_project_dir(win, tmp_dir);
  g_assert_nonnull(win->active_buf);
  g_assert_nonnull(win->cycle_cache);
  g_assert_cmpuint(g_hash_table_size(win->cycle_cache), ==, 0);

  char out[64] = {0};
  double r = 0.0, g = 0.0, b = 0.0;

  /* 1. First query populates cache for instruction, comment, and >512B line */
  g_assert_true(amiga_window_gutter_cycle_annotate(
      win->active_buf, 1, out, sizeof(out), &r, &g, &b, win));
  g_assert_cmpstr(out, !=, "");
  g_assert_true(win->cycle_cache_buf == win->active_buf);
  g_assert_cmpuint(g_hash_table_size(win->cycle_cache), ==, 1);

  g_assert_false(amiga_window_gutter_cycle_annotate(
      win->active_buf, 2, out, sizeof(out), &r, &g, &b, win));
  g_assert_cmpuint(g_hash_table_size(win->cycle_cache), ==, 2);

  g_assert_true(amiga_window_gutter_cycle_annotate(
      win->active_buf, 3, out, sizeof(out), &r, &g, &b, win));
  g_assert_cmpuint(g_hash_table_size(win->cycle_cache), ==, 3);

  /* 2. Repeat query hits cache without growing it */
  char out_cached[64] = {0};
  g_assert_true(amiga_window_gutter_cycle_annotate(
      win->active_buf, 1, out_cached, sizeof(out_cached), &r, &g, &b, win));
  g_assert_cmpuint(g_hash_table_size(win->cycle_cache), ==, 3);

  /* 3. Buffer edit invalidates cycle cache via on_buffer_changed */
  GtkTextBuffer *tb = GTK_TEXT_BUFFER(ide_buffer_get_source_buffer(win->active_buf));
  gtk_text_buffer_set_text(tb, "  rts\n", -1);
  g_assert_cmpuint(g_hash_table_size(win->cycle_cache), ==, 0);
  g_assert_null(win->cycle_cache_buf);

  char out_rts[64] = {0};
  g_assert_true(amiga_window_gutter_cycle_annotate(
      win->active_buf, 1, out_rts, sizeof(out_rts), &r, &g, &b, win));
  g_assert_cmpstr(out_rts, !=, out_cached);
  g_assert_cmpuint(g_hash_table_size(win->cycle_cache), ==, 1);

  /* 4. Switching buffers clears cache via select_buffer */
  amiga_window_open_file_at_line(win, asm2_path, 1);
  g_assert_cmpuint(g_hash_table_size(win->cycle_cache), ==, 0);
  g_assert_null(win->cycle_cache_buf);

  g_assert_true(amiga_window_gutter_cycle_annotate(
      win->active_buf, 1, out, sizeof(out), &r, &g, &b, win));
  g_assert_true(win->cycle_cache_buf == win->active_buf);

  dispose_twice_and_unref(GTK_WIDGET(win));

  g_autofree char *cc_dir = g_build_filename(tmp_dir, ".kajo-amiga", NULL);
  g_autofree char *cc_json = g_build_filename(cc_dir, "compile_commands.json", NULL);
  g_unlink(cc_json);
  g_rmdir(cc_dir);
  g_unlink(asm1_path);
  g_unlink(asm2_path);
  g_rmdir(src_dir);
  g_unlink(toml_path);
  g_rmdir(tmp_dir);
}

int
main(int argc, char **argv)
{
  /* Avoid AT-SPI D-Bus launch warnings, live session portal/dconf access,
   * GVFS daemon probe warnings under isolated XDG_RUNTIME_DIR, and slow
   * software GL in headless tests. */
  g_setenv("GTK_A11Y", "none", FALSE);
  g_setenv("GSK_RENDERER", "cairo", FALSE);
  g_setenv("GIO_USE_VFS", "local", FALSE);
  g_setenv("GSETTINGS_BACKEND", "memory", FALSE);
  g_setenv("DBUS_SESSION_BUS_ADDRESS", "", TRUE);

  g_test_init(&argc, &argv, NULL);

  if (!gtk_init_check()) {
    g_test_skip("GTK4 display unavailable; skipping amiga window lifecycle tests");
    return 0;
  }

  g_test_add_func("/lifecycle/amiga/window/preview-modes",
                  test_amiga_window_preview_modes_lifecycle);
  g_test_add_func("/lifecycle/amiga/window/project-dir",
                  test_amiga_window_project_dir_lifecycle);
  g_test_add_func("/lifecycle/amiga/subview/hrm-and-setup",
                  test_amiga_subviews_two_phase_dispose);
  g_test_add_func("/lifecycle/amiga/wizard/parent-destroy",
                  test_amiga_wizard_parent_destroy);
  g_test_add_func("/lifecycle/amiga/wizard/complete-after-parent-dispose",
                  test_amiga_wizard_complete_after_parent_dispose);
  g_test_add_func("/lifecycle/amiga/wizard/browse-cancel-on-destroy",
                  test_amiga_wizard_browse_cancel_on_destroy);
  g_test_add_func("/lifecycle/amiga/window/cycle-cache-invalidation",
                  test_amiga_cycle_cache_and_invalidation);

  return g_test_run();
}
