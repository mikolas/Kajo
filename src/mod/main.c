#include <gtk/gtk.h>
#include <stdlib.h>
#include <string.h>
#include "mod_window.h"
#include "mod_engine.h"
#include "../config.h"
#include "../theme.h"
#include "../app_init.h"

static ShellTheme  *g_mod_theme     = NULL;
static int          g_opt_col_width = 0;
static const gchar *g_opt_view      = NULL;

static void
ensure_theme_loaded(void)
{
    if (!g_mod_theme) {
        g_mod_theme = kajo_app_init_theme();
    }
}

static KajoModWindow *
find_or_create_mod_window(GtkApplication *app, int col_width, const gchar *view_name)
{
    GtkWindow *active = gtk_application_get_active_window(app);
    if (active && KAJO_IS_MOD_WINDOW(active)) {
        if (view_name && *view_name)
            kajo_mod_window_set_view_name(KAJO_MOD_WINDOW(active), view_name);
        return KAJO_MOD_WINDOW(active);
    }

    GList *wins = gtk_application_get_windows(app);
    for (GList *l = wins; l != NULL; l = l->next) {
        if (KAJO_IS_MOD_WINDOW(l->data)) {
            if (view_name && *view_name)
                kajo_mod_window_set_view_name(KAJO_MOD_WINDOW(l->data), view_name);
            return KAJO_MOD_WINDOW(l->data);
        }
    }

    int w = (col_width >= 460) ? col_width : 1070;
    KajoModWindow *win = kajo_mod_window_new(app, w, 856);
    if (col_width >= 460) {
        kajo_mod_window_set_simulated_column_width(win, col_width);
    }
    if (view_name && *view_name) {
        kajo_mod_window_set_view_name(win, view_name);
    }
    return win;
}

static void
on_app_activate(GtkApplication *app, gpointer user_data G_GNUC_UNUSED)
{
    ensure_theme_loaded();
    KajoModWindow *win = find_or_create_mod_window(app, g_opt_col_width, g_opt_view);
    gtk_window_present(GTK_WINDOW(win));
}

static KajoModOpenMode
default_external_open_mode(void)
{
    g_autoptr(KajoModCfgRef) cfg = kajo_config_store_acquire_mod(NULL);
    if (cfg && cfg->external_open_mode == KAJO_MOD_EXT_OPEN_REPLACE)
        return KAJO_MOD_OPEN_REPLACE;
    return KAJO_MOD_OPEN_APPEND_PLAY;
}

static gint
on_app_command_line(GtkApplication          *app,
                    GApplicationCommandLine *cmdline,
                    gpointer                 user_data G_GNUC_UNUSED)
{
    ensure_theme_loaded();

    gint n_args = 0;
    gchar **args = g_application_command_line_get_arguments(cmdline, &n_args);
    g_autoptr(GPtrArray) paths = g_ptr_array_new_with_free_func(g_free);

    int col_width = g_opt_col_width;
    const gchar *view_name = g_opt_view;
    gboolean has_explicit_mode = FALSE;
    KajoModOpenMode open_mode = KAJO_MOD_OPEN_APPEND_PLAY;

    for (gint i = 1; i < n_args; i++) {
        const gchar *arg = args[i];
        if (!arg || *arg == '\0')
            continue;
        if ((g_strcmp0(arg, "--column-width") == 0 ||
             g_strcmp0(arg, "--col-width") == 0) && i + 1 < n_args) {
            col_width = atoi(args[++i]);
        } else if (g_str_has_prefix(arg, "--column-width=")) {
            col_width = atoi(arg + strlen("--column-width="));
        } else if (g_str_has_prefix(arg, "--col-width=")) {
            col_width = atoi(arg + strlen("--col-width="));
        } else if (g_strcmp0(arg, "--view") == 0 && i + 1 < n_args) {
            view_name = args[++i];
        } else if (g_strcmp0(arg, "--new-instance") == 0) {
            continue;
        } else if (g_strcmp0(arg, "--replace") == 0) {
            has_explicit_mode = TRUE;
            open_mode = KAJO_MOD_OPEN_REPLACE;
        } else if (g_strcmp0(arg, "--append-play") == 0) {
            has_explicit_mode = TRUE;
            open_mode = KAJO_MOD_OPEN_APPEND_PLAY;
        } else if (g_strcmp0(arg, "--enqueue") == 0) {
            has_explicit_mode = TRUE;
            open_mode = KAJO_MOD_OPEN_ENQUEUE;
        } else if (g_str_has_prefix(arg, "archive://")) {
            g_ptr_array_add(paths, g_strdup(arg));
        } else if (arg[0] != '-') {
            g_autoptr(GFile) f = g_application_command_line_create_file_for_arg(cmdline, arg);
            gchar *p = f ? g_file_get_path(f) : NULL;
            if (p && *p)
                g_ptr_array_add(paths, p);
            else {
                g_free(p);
                g_ptr_array_add(paths, g_strdup(arg));
            }
        }
    }

    KajoModWindow *win = find_or_create_mod_window(app, col_width, view_name);
    if (paths->len > 0) {
        if (!has_explicit_mode)
            open_mode = default_external_open_mode();
        kajo_mod_window_open_paths_mode(win,
                                        (const char * const *)paths->pdata,
                                        (int)paths->len,
                                        open_mode);
    }
    g_strfreev(args);
    gtk_window_present(GTK_WINDOW(win));
    return 0;
}

static void
on_app_shutdown(GtkApplication *app G_GNUC_UNUSED, gpointer user_data G_GNUC_UNUSED)
{
    kajo_mod_uade_probe_shutdown();
    kajo_app_shutdown_theme(g_mod_theme);
    g_mod_theme = NULL;
}

int
main(int argc, char *argv[])
{
    gboolean non_unique = FALSE;
    for (int i = 1; i < argc; i++) {
        if ((g_strcmp0(argv[i], "--column-width") == 0 ||
             g_strcmp0(argv[i], "--col-width") == 0) && i + 1 < argc) {
            g_opt_col_width = atoi(argv[++i]);
            non_unique = TRUE;
        } else if (g_str_has_prefix(argv[i], "--column-width=")) {
            g_opt_col_width = atoi(argv[i] + strlen("--column-width="));
            non_unique = TRUE;
        } else if (g_str_has_prefix(argv[i], "--col-width=")) {
            g_opt_col_width = atoi(argv[i] + strlen("--col-width="));
            non_unique = TRUE;
        } else if (g_strcmp0(argv[i], "--view") == 0 && i + 1 < argc) {
            g_opt_view = argv[++i];
        } else if (g_strcmp0(argv[i], "--new-instance") == 0) {
            non_unique = TRUE;
        }
    }

    g_set_prgname("org.kajo.Mod");
    g_set_application_name("Kajo Mod");

    GApplicationFlags app_flags = G_APPLICATION_HANDLES_COMMAND_LINE;
    if (non_unique)
        app_flags |= G_APPLICATION_NON_UNIQUE;

    g_autoptr(GtkApplication) app = gtk_application_new("org.kajo.Mod", app_flags);

    g_signal_connect(app, "activate",     G_CALLBACK(on_app_activate),     NULL);
    g_signal_connect(app, "command-line", G_CALLBACK(on_app_command_line), NULL);
    g_signal_connect(app, "shutdown",     G_CALLBACK(on_app_shutdown),     NULL);

    return g_application_run(G_APPLICATION(app), argc, argv);
}
