#include <gtk/gtk.h>
#include "monitor_window.h"
#include "../app_init.h"

static ShellTheme *g_monitor_theme = NULL;
static char       *g_start_tab = NULL;
static char       *g_start_metric = NULL;
static gboolean    g_start_inspect = FALSE;
static gint        g_column_width = 0;

static void
ensure_theme_loaded(void)
{
    if (!g_monitor_theme)
        g_monitor_theme = kajo_app_init_theme();
}

static void
on_app_activate(GtkApplication *app, gpointer user_data G_GNUC_UNUSED)
{
    ensure_theme_loaded();
    GtkWindow *existing = gtk_application_get_active_window(app);
    KajoMonitorWindow *win = existing ? KAJO_MONITOR_WINDOW(existing)
                                      : kajo_monitor_window_new(app);
    if (g_start_tab && *g_start_tab) {
        kajo_monitor_window_set_tab(win, g_start_tab);
        g_clear_pointer(&g_start_tab, g_free);
    }
    if (g_start_metric && *g_start_metric) {
        kajo_monitor_window_set_metric(win, g_start_metric);
        g_clear_pointer(&g_start_metric, g_free);
    }
    if (g_start_inspect) {
        kajo_monitor_window_open_inspector(win);
        g_start_inspect = FALSE;
    }
    if (g_column_width >= 460)
        kajo_monitor_window_set_simulated_column_width(win, g_column_width);
    gtk_window_present(GTK_WINDOW(win));
}

static gint
on_handle_local_options(GApplication *app G_GNUC_UNUSED,
                        GVariantDict *options,
                        gpointer      user_data G_GNUC_UNUSED)
{
    const char *tab = NULL;
    if (g_variant_dict_lookup(options, "tab", "&s", &tab) && tab) {
        g_free(g_start_tab);
        g_start_tab = g_strdup(tab);
    }
    const char *metric = NULL;
    if (g_variant_dict_lookup(options, "metric", "&s", &metric) && metric) {
        g_free(g_start_metric);
        g_start_metric = g_strdup(metric);
    }
    gboolean insp = FALSE;
    if (g_variant_dict_lookup(options, "inspect", "b", &insp) && insp)
        g_start_inspect = TRUE;
    gint cw = 0;
    if (g_variant_dict_lookup(options, "column-width", "i", &cw) && cw >= 460)
        g_column_width = cw;
    return -1;
}

static void
on_app_shutdown(GtkApplication *app G_GNUC_UNUSED, gpointer user_data G_GNUC_UNUSED)
{
    g_clear_pointer(&g_start_tab, g_free);
    g_clear_pointer(&g_start_metric, g_free);
    kajo_app_shutdown_theme(g_monitor_theme);
    g_monitor_theme = NULL;
}

int
main(int argc, char *argv[])
{
    g_set_prgname("org.kajo.Monitor");
    g_set_application_name("Kajo Monitor");

    g_autoptr(GtkApplication) app = gtk_application_new(
        "org.kajo.Monitor",
        G_APPLICATION_DEFAULT_FLAGS
    );

    const GOptionEntry entries[] = {
        { "tab", 't', 0, G_OPTION_ARG_STRING, NULL, "Initial tab (processes|performance)", "TAB" },
        { "metric", 'm', 0, G_OPTION_ARG_STRING, NULL, "Initial performance metric (cpu|mem|gpu|disk|net|therm)", "METRIC" },
        { "inspect", 'i', 0, G_OPTION_ARG_NONE, NULL, "Open process inspector drawer on start", NULL },
        { "column-width", 'w', 0, G_OPTION_ARG_INT, NULL, "Simulate column width in px (>= 460)", "PX" },
        { NULL, 0, 0, 0, NULL, NULL, NULL }
    };
    g_application_add_main_option_entries(G_APPLICATION(app), entries);

    g_signal_connect(app, "handle-local-options", G_CALLBACK(on_handle_local_options), NULL);
    g_signal_connect(app, "activate", G_CALLBACK(on_app_activate), NULL);
    g_signal_connect(app, "shutdown", G_CALLBACK(on_app_shutdown), NULL);

    return g_application_run(G_APPLICATION(app), argc, argv);
}
