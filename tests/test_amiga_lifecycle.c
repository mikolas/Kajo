#include <gtk/gtk.h>
#include <gio/gio.h>
#include <glib/gstdio.h>

#include "../src/amiga/amiga_window.h"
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

int
main(int argc, char **argv)
{
  /* Avoid AT-SPI D-Bus launch warnings, GVFS daemon probe warnings under
   * isolated XDG_RUNTIME_DIR, and slow software GL in headless tests. */
  g_setenv("GTK_A11Y", "none", FALSE);
  g_setenv("GSK_RENDERER", "cairo", FALSE);
  g_setenv("GIO_USE_VFS", "local", FALSE);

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

  return g_test_run();
}
