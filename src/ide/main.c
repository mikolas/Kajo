#include "../config.h"
#include "../icons.h"
#include "../app_init.h"
#include "../theme.h"
#include "ide_buffer.h"
#include "ide_window.h"
#include <gtk/gtk.h>
#include <gtksourceview/gtksource.h>

static ShellTheme *g_ide_theme = NULL;
static int         g_ide_col_width = 0;

static void ensure_theme_and_schemes_loaded(void) {
  if (!g_ide_theme) {
    gtk_source_init();

    ide_buffer_register_scheme_paths();
    g_ide_theme = kajo_app_init_theme();
  }
}

static void on_app_activate(GtkApplication *app,
                            gpointer        user_data G_GNUC_UNUSED) {
  ensure_theme_and_schemes_loaded();
  KajoIdeWindow *win = kajo_ide_window_new(app, NULL);
  if (g_ide_col_width > 0) {
    kajo_ide_window_set_simulated_column_width(win, g_ide_col_width);
  }
  gtk_window_present(GTK_WINDOW(win));
}

static void on_app_open(GtkApplication *app,
                        GFile         **files,
                        gint            n_files,
                        const gchar    *hint G_GNUC_UNUSED,
                        gpointer        user_data G_GNUC_UNUSED) {
  ensure_theme_and_schemes_loaded();
  gboolean has_explicit_files = FALSE;
  g_autofree char *dir_arg = NULL;
  for (gint i = 0; i < n_files; i++) {
    g_autofree char *p = g_file_get_path(files[i]);
    if (!p) continue;
    if (g_file_test(p, G_FILE_TEST_IS_DIR)) {
      g_free(dir_arg);
      dir_arg = g_strdup(p);
    } else {
      has_explicit_files = TRUE;
    }
  }
  KajoIdeWindow *win = kajo_ide_window_new_with_options(
      app, dir_arg, !has_explicit_files);
  kajo_ide_window_open_files(win, files, n_files);
  if (g_ide_col_width > 0) {
    kajo_ide_window_set_simulated_column_width(win, g_ide_col_width);
  }
  gtk_window_present(GTK_WINDOW(win));
}

static void on_app_shutdown(GtkApplication *app G_GNUC_UNUSED,
                            gpointer        user_data G_GNUC_UNUSED) {
  kajo_app_shutdown_theme(g_ide_theme);
  g_ide_theme = NULL;
}

int main(int argc, char *argv[]) {
  GPtrArray *filtered = g_ptr_array_new();
  g_ptr_array_add(filtered, argv[0]);
  for (int i = 1; i < argc; i++) {
    if ((g_strcmp0(argv[i], "--column-width") == 0 || g_strcmp0(argv[i], "-w") == 0) &&
        i + 1 < argc) {
      g_ide_col_width = (int)g_ascii_strtoll(argv[++i], NULL, 10);
    } else if (g_str_has_prefix(argv[i], "--column-width=")) {
      g_ide_col_width = (int)g_ascii_strtoll(argv[i] + 15, NULL, 10);
    } else {
      g_ptr_array_add(filtered, argv[i]);
    }
  }
  g_ptr_array_add(filtered, NULL);

  g_set_prgname("org.kajo.IDE");
  g_set_application_name("Kajo IDE");

  g_autoptr(GtkApplication) app = gtk_application_new(
      "org.kajo.IDE", G_APPLICATION_HANDLES_OPEN | G_APPLICATION_NON_UNIQUE);

  g_signal_connect(app, "activate", G_CALLBACK(on_app_activate), NULL);
  g_signal_connect(app, "open", G_CALLBACK(on_app_open), NULL);
  g_signal_connect(app, "shutdown", G_CALLBACK(on_app_shutdown), NULL);

  int f_argc = (int)filtered->len - 1;
  char **f_argv = (char **)filtered->pdata;
  int rc = g_application_run(G_APPLICATION(app), f_argc, f_argv);
  g_ptr_array_unref(filtered);
  return rc;
}
