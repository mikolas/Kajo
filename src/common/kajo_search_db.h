#pragma once

#include <gio/gio.h>
#include <glib.h>
#include <sqlite3.h>

G_BEGIN_DECLS

typedef struct {
    char    *uri;          /* POSIX path or virtual URI (archive:///...) */
    char    *path;         /* backing filesystem path */
    char    *title;        /* app_entries.title or filename */
    char    *subtitle;     /* app_entries.subtitle or "" */
    char    *tags;         /* app_entries.tags or ext */
    char    *domain;       /* "" for raw file, "mod", ... */
    char    *root_path;    /* owning root path */
    gint64   file_id;
    gint64   size;
    gint64   mtime_ns;
    gboolean is_dir;
    double   rank;         /* higher = more relevant */
} KajoSearchResult;

typedef struct {
    const char *domain;        /* NULL = all launcher-exposed + files; "files"; "mod" */
    const char *root_prefix;   /* Optional directory/root scope filter */
    const char *query;         /* Supports space tokens + field qualifiers ext:, in:, artist:, chip: */
    gboolean    include_dirs;
    gboolean    include_files;
    guint       limit;         /* 0 -> default 40 */
} KajoSearchQuery;

typedef struct {
    gint64      file_id;
    char       *path;
    char       *name;
    char       *ext;
    char       *root_path;
    gint64      size;
    gint64      mtime_ns;
} KajoDirtyFile;

typedef struct {
    gint64      file_id;       /* 0 if standalone app row without backing file */
    const char *uri;           /* POSIX path or archive:///abs/path#member */
    const char *root_path;
    const char *title;
    const char *subtitle;
    const char *tags;
    const char *description;
    gboolean    launcher_expose;
    gint64      source_mtime_ns;
} KajoAppEntryInput;

typedef struct {
    char *path;
    char *source;
} KajoIndexRootInfo;

typedef struct {
    gboolean   online;
    gboolean   scanning;
    gint64     files_count;
    gint64     app_entries_count;
    gint       watches_used;
    gint       max_watches;
    gboolean   watch_limit_reached;
    GPtrArray *roots; /* KajoIndexRootInfo* */
} KajoIndexStatus;

void              kajo_search_result_free(gpointer data);
void              kajo_dirty_file_free(gpointer data);
void              kajo_index_root_info_free(gpointer data);
void              kajo_index_status_free(KajoIndexStatus *status);

char             *kajo_search_db_get_default_path(void);
char             *kajo_index_client_get_socket_path(void);

/* Schema & writer helpers (for kajo-indexd and tests) */
sqlite3          *kajo_search_db_open_rw(const char *db_path_opt, GError **err);
gboolean          kajo_search_db_ensure_root(sqlite3    *db,
                                             const char *path,
                                             const char *source,
                                             gint64     *out_root_id,
                                             GError    **err);
gboolean          kajo_search_db_upsert_file(sqlite3    *db,
                                             gint64      root_id,
                                             const char *path,
                                             const char *dir_path,
                                             const char *name,
                                             const char *ext,
                                             gint64      size,
                                             gint64      mtime_ns,
                                             gint64      inode,
                                             gboolean    is_dir,
                                             gint64     *out_file_id,
                                             GError    **err);
gboolean          kajo_search_db_delete_file_by_path(sqlite3 *db, const char *path, GError **err);
gboolean          kajo_search_db_delete_prefix(sqlite3 *db, const char *dir_prefix, GError **err);
gboolean          kajo_search_db_upsert_app_entries(sqlite3                 *db,
                                                    const char              *domain,
                                                    const KajoAppEntryInput *entries,
                                                    guint                    n_entries,
                                                    GError                 **err);

/* Direct SQLITE_OPEN_READONLY query (< 3ms typical, thread-safe, zero daemon dependency) */
GPtrArray        *kajo_search_db_query(const char            *db_path_opt,
                                       const KajoSearchQuery *q,
                                       GError               **err);

/* Returns KajoDirtyFile* where domain app_entry is missing or source_mtime_ns != files.mtime_ns */
GPtrArray        *kajo_search_db_get_dirty_files(const char        *db_path_opt,
                                                 const char        *domain,
                                                 const char *const *roots,
                                                 GError           **err);
GPtrArray        *kajo_search_db_get_dirty_files_for_exts(const char        *db_path_opt,
                                                          const char        *domain,
                                                          const char *const *roots,
                                                          const char *const *exts_opt,
                                                          GError           **err);

/* Writer / Control Unix Socket IPC ($XDG_RUNTIME_DIR/kajo-index.sock or $KAJO_INDEX_SOCKET) */
gboolean          kajo_index_client_ensure_running(GError **err);
KajoIndexStatus  *kajo_index_client_get_status(GError **err);
gboolean          kajo_index_client_register_root(const char *path, const char *source, GError **err);
gboolean          kajo_index_client_remove_root(const char *path, const char *source, GError **err);
gboolean          kajo_index_client_upsert_app_entries(const char              *domain,
                                                       const KajoAppEntryInput *entries,
                                                       guint                    n_entries,
                                                       GError                 **err);
gboolean          kajo_index_client_trigger_reindex(const char *root_opt, GError **err);
gboolean          kajo_index_client_reload_config(GError **err);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(KajoIndexStatus, kajo_index_status_free)

G_END_DECLS
