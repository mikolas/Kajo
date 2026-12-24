#include "index_private.h"

#include <glib-unix.h>
#include <stdio.h>

static void
on_config_changed(KajoConfigStore *store G_GNUC_UNUSED,
                  KajoConfigDomain domains,
                  gpointer         user_data)
{
    KajoIndexDaemon *d = user_data;
    if (domains & KAJO_CONFIG_DOMAIN_SEARCH) {
        index_daemon_reload_settings(d);
        index_daemon_enqueue_reconcile_all(d);
    }
}

static gboolean
on_sig_quit(gpointer user_data)
{
    KajoIndexDaemon *d = user_data;
    if (d && d->loop)
        g_main_loop_quit(d->loop);
    return G_SOURCE_REMOVE;
}

int
main(int argc, char *argv[])
{
    g_autofree char *opt_db     = NULL;
    g_autofree char *opt_socket = NULL;
    g_auto(GStrv)    opt_roots  = NULL;

    const GOptionEntry entries[] = {
        { "db",     0, 0, G_OPTION_ARG_FILENAME,     &opt_db,     "Path to SQLite index database", "PATH" },
        { "socket", 0, 0, G_OPTION_ARG_FILENAME,     &opt_socket, "Path to Unix IPC socket",       "PATH" },
        { "root",   0, 0, G_OPTION_ARG_FILENAME_ARRAY, &opt_roots, "Explicit root(s) for isolated run", "DIR" },
        { NULL }
    };

    g_autoptr(GError) err = NULL;
    g_autoptr(GOptionContext) ctx = g_option_context_new("- Kajo thin inotify file index daemon");
    g_option_context_add_main_entries(ctx, entries, NULL);
    if (!g_option_context_parse(ctx, &argc, &argv, &err)) {
        g_printerr("kajo-indexd: %s\n", err->message);
        return 1;
    }

    KajoIndexDaemon d = {
        .inotify_fd = -1,
        .roots = g_ptr_array_new_with_free_func(index_root_free),
        .user_excludes = g_ptr_array_new_with_free_func(g_free),
        .db_path = (opt_db && *opt_db) ? g_strdup(opt_db) : kajo_search_db_get_default_path(),
        .socket_path = (opt_socket && *opt_socket) ? g_strdup(opt_socket) : kajo_index_client_get_socket_path(),
        .cli_only_roots = (opt_roots != NULL && opt_roots[0] != NULL),
    };

    int ret = 1;
    d.db = kajo_search_db_open_rw(d.db_path, &err);
    if (!d.db) {
        g_printerr("kajo-indexd: %s\n", err->message);
        goto cleanup;
    }

    if (!index_watcher_init(&d, &err)) {
        g_printerr("kajo-indexd: %s\n", err->message);
        goto cleanup;
    }

    if (!index_server_start(&d, &err)) {
        g_printerr("kajo-indexd: %s\n", err->message);
        goto cleanup;
    }

    if (d.cli_only_roots) {
        for (int i = 0; opt_roots && opt_roots[i]; i++) {
            index_daemon_add_root(&d, opt_roots[i], "user", NULL);
        }
    } else {
        d.cfg_store = kajo_config_store_get_default();
        d.cfg_sub_id = kajo_config_store_subscribe(
            d.cfg_store, KAJO_CONFIG_DOMAIN_SEARCH, on_config_changed, &d, NULL);
        index_daemon_reload_settings(&d);
        index_daemon_enqueue_reconcile_all(&d);
    }

    d.loop = g_main_loop_new(NULL, FALSE);
    guint s1 = g_unix_signal_add(SIGINT, on_sig_quit, &d);
    guint s2 = g_unix_signal_add(SIGTERM, on_sig_quit, &d);

    g_main_loop_run(d.loop);
    ret = 0;

    g_clear_handle_id(&s1, g_source_remove);
    g_clear_handle_id(&s2, g_source_remove);

cleanup:
    if (d.cfg_store && d.cfg_sub_id > 0)
        kajo_config_store_unsubscribe(d.cfg_store, d.cfg_sub_id);

    index_server_stop(&d);
    index_watcher_shutdown(&d);
    g_clear_pointer(&d.loop, g_main_loop_unref);
    g_clear_pointer(&d.db, sqlite3_close);
    g_clear_pointer(&d.roots, g_ptr_array_unref);
    g_clear_pointer(&d.user_excludes, g_ptr_array_unref);
    g_free(d.db_path);
    g_free(d.socket_path);
    return ret;
}
