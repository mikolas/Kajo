#pragma once

#include "../common/kajo_search_db.h"
#include "../config/kajo_config_store.h"

#include <gio/gio.h>
#include <glib.h>
#include <sqlite3.h>

G_BEGIN_DECLS

typedef struct {
    gint64  root_id;
    char   *path;
    char   *source;
} KajoIndexRoot;

typedef struct {
    sqlite3         *db;
    char            *db_path;
    char            *socket_path;
    GMainLoop       *loop;

    KajoConfigStore *cfg_store;
    guint            cfg_sub_id;
    gboolean         cli_only_roots;

    GPtrArray       *roots;         /* KajoIndexRoot* */
    GPtrArray       *user_excludes; /* char* */
    gint             max_watches_cfg;
    gint             effective_max_watches;
    gboolean         watch_limit_reached;

    int              inotify_fd;
    guint            inotify_src_id;
    GHashTable      *wd_to_dir;     /* int wd -> char* dir_path */
    GHashTable      *dir_to_wd;     /* char* dir_path -> int wd */
    GHashTable      *dir_to_root;   /* char* dir_path -> gint64 root_id */

    GHashTable      *pending_paths; /* char* path -> gint64 root_id */
    guint            flush_timer_id;

    GQueue          *walk_queue;    /* WalkJob* */
    guint            walk_idle_id;

    GSocketService  *server;
} KajoIndexDaemon;

void      index_root_free(gpointer data);
char     *index_expand_path(const char *raw_path);
char     *index_extract_ext(const char *name);

/* Ignore & exclusion helpers (index_ignore.c) */
GPtrArray *index_load_dir_ignore_patterns(const char *dir_path);
gboolean   index_should_ignore(const KajoIndexDaemon *d,
                               const char            *name,
                               const char            *rel_path,
                               gboolean               is_dir,
                               const GPtrArray       *local_ignores);

/* Watcher & reconciliation engine (index_watcher.c) */
gboolean  index_watcher_init(KajoIndexDaemon *d, GError **err);
void      index_watcher_shutdown(KajoIndexDaemon *d);
void      index_daemon_reload_settings(KajoIndexDaemon *d);
void      index_daemon_enqueue_reconcile_all(KajoIndexDaemon *d);
void      index_daemon_enqueue_reconcile_root(KajoIndexDaemon *d, KajoIndexRoot *root);
gboolean  index_daemon_is_scanning(const KajoIndexDaemon *d);
gboolean  index_daemon_add_root(KajoIndexDaemon *d, const char *path, const char *source, GError **err);
gboolean  index_daemon_remove_root(KajoIndexDaemon *d, const char *path, GError **err);

/* Unix Socket IPC server (index_server.c) */
gboolean  index_server_start(KajoIndexDaemon *d, GError **err);
void      index_server_stop(KajoIndexDaemon *d);

G_END_DECLS
