#include "kajo_search_db.h"

#include <gio/gunixsocketaddress.h>
#include <json-glib/json-glib.h>
#include <string.h>

#define KAJO_SEARCH_DB_ERROR (kajo_search_db_error_quark())

static GQuark
kajo_search_db_error_quark(void)
{
    return g_quark_from_static_string("kajo-search-db-error");
}

void
kajo_search_result_free(gpointer data)
{
    KajoSearchResult *r = data;
    if (!r)
        return;
    g_free(r->uri);
    g_free(r->path);
    g_free(r->title);
    g_free(r->subtitle);
    g_free(r->tags);
    g_free(r->domain);
    g_free(r->root_path);
    g_free(r);
}

void
kajo_dirty_file_free(gpointer data)
{
    KajoDirtyFile *d = data;
    if (!d)
        return;
    g_free(d->path);
    g_free(d->name);
    g_free(d->ext);
    g_free(d->root_path);
    g_free(d);
}

void
kajo_index_root_info_free(gpointer data)
{
    KajoIndexRootInfo *ri = data;
    if (!ri)
        return;
    g_free(ri->path);
    g_free(ri->source);
    g_free(ri);
}

void
kajo_index_status_free(KajoIndexStatus *status)
{
    if (!status)
        return;
    g_clear_pointer(&status->roots, g_ptr_array_unref);
    g_free(status);
}

char *
kajo_search_db_get_default_path(void)
{
    const char *env_db = g_getenv("KAJO_INDEX_DB");
    if (env_db && *env_db)
        return g_strdup(env_db);
    return g_build_filename(g_get_user_cache_dir(), "kajo", "index.db", NULL);
}

char *
kajo_index_client_get_socket_path(void)
{
    const char *env_sock = g_getenv("KAJO_INDEX_SOCKET");
    if (env_sock && *env_sock)
        return g_strdup(env_sock);
    return g_build_filename(g_get_user_runtime_dir(), "kajo-index.sock", NULL);
}

static gboolean
exec_sql(sqlite3 *db, const char *sql, GError **err)
{
    char *errmsg = NULL;
    int rc = sqlite3_exec(db, sql, NULL, NULL, &errmsg);
    if (rc != SQLITE_OK) {
        g_set_error(err, KAJO_SEARCH_DB_ERROR, rc,
                    "SQLite error (%d): %s", rc, errmsg ? errmsg : sqlite3_errmsg(db));
        sqlite3_free(errmsg);
        return FALSE;
    }
    return TRUE;
}

static const char *k_schema_sql =
    "PRAGMA journal_mode=WAL;\n"
    "PRAGMA synchronous=NORMAL;\n"
    "PRAGMA foreign_keys=ON;\n"
    "PRAGMA recursive_triggers=ON;\n"
    "PRAGMA busy_timeout=2000;\n"
    "\n"
    "CREATE TABLE IF NOT EXISTS roots (\n"
    "    id          INTEGER PRIMARY KEY,\n"
    "    path        TEXT NOT NULL UNIQUE,\n"
    "    source      TEXT NOT NULL,\n"
    "    recursive   INTEGER NOT NULL DEFAULT 1,\n"
    "    added_at_ns INTEGER NOT NULL\n"
    ");\n"
    "\n"
    "CREATE TABLE IF NOT EXISTS files (\n"
    "    id          INTEGER PRIMARY KEY,\n"
    "    root_id     INTEGER NOT NULL REFERENCES roots(id) ON DELETE CASCADE,\n"
    "    path        TEXT NOT NULL UNIQUE,\n"
    "    dir_path    TEXT NOT NULL,\n"
    "    name        TEXT NOT NULL,\n"
    "    ext         TEXT NOT NULL DEFAULT '',\n"
    "    size        INTEGER NOT NULL DEFAULT 0,\n"
    "    mtime_ns    INTEGER NOT NULL,\n"
    "    inode       INTEGER NOT NULL DEFAULT 0,\n"
    "    is_dir      INTEGER NOT NULL DEFAULT 0\n"
    ");\n"
    "CREATE INDEX IF NOT EXISTS idx_files_dir  ON files(dir_path);\n"
    "CREATE INDEX IF NOT EXISTS idx_files_ext  ON files(ext);\n"
    "CREATE INDEX IF NOT EXISTS idx_files_root ON files(root_id);\n"
    "CREATE INDEX IF NOT EXISTS idx_files_root_dir ON files(root_id, dir_path);\n"
    "\n"
    "CREATE TABLE IF NOT EXISTS app_entries (\n"
    "    id              INTEGER PRIMARY KEY,\n"
    "    domain          TEXT NOT NULL,\n"
    "    file_id         INTEGER REFERENCES files(id) ON DELETE CASCADE,\n"
    "    uri             TEXT NOT NULL UNIQUE,\n"
    "    root_path       TEXT NOT NULL,\n"
    "    title           TEXT NOT NULL DEFAULT '',\n"
    "    subtitle        TEXT NOT NULL DEFAULT '',\n"
    "    tags            TEXT NOT NULL DEFAULT '',\n"
    "    description     TEXT NOT NULL DEFAULT '',\n"
    "    launcher_expose INTEGER NOT NULL DEFAULT 1,\n"
    "    source_mtime_ns INTEGER NOT NULL\n"
    ");\n"
    "CREATE INDEX IF NOT EXISTS idx_app_domain_file ON app_entries(domain, file_id);\n"
    "CREATE INDEX IF NOT EXISTS idx_app_domain_root ON app_entries(domain, root_path);\n"
    "\n"
    "CREATE VIRTUAL TABLE IF NOT EXISTS fts_docs USING fts5(\n"
    "    entity_kind UNINDEXED,\n"
    "    domain      UNINDEXED,\n"
    "    entity_id   UNINDEXED,\n"
    "    name,\n"
    "    title,\n"
    "    subtitle,\n"
    "    tags,\n"
    "    path,\n"
    "    description,\n"
    "    tokenize = 'unicode61 remove_diacritics 2'\n"
    ");\n"
    "\n"
    "CREATE VIRTUAL TABLE IF NOT EXISTS fts_trigram USING fts5(\n"
    "    entity_kind UNINDEXED,\n"
    "    domain      UNINDEXED,\n"
    "    entity_id   UNINDEXED,\n"
    "    name,\n"
    "    title,\n"
    "    subtitle,\n"
    "    tags,\n"
    "    path,\n"
    "    description,\n"
    "    tokenize = 'trigram'\n"
    ");\n"
    "\n"
    "CREATE TRIGGER IF NOT EXISTS trg_files_ai AFTER INSERT ON files BEGIN\n"
    "    INSERT INTO fts_docs(entity_kind, domain, entity_id, name, title, subtitle, tags, path, description)\n"
    "    VALUES ('file', '', NEW.id, NEW.name, '', '', NEW.ext, NEW.path, '');\n"
    "    INSERT INTO fts_trigram(entity_kind, domain, entity_id, name, title, subtitle, tags, path, description)\n"
    "    VALUES ('file', '', NEW.id, NEW.name, '', '', NEW.ext, NEW.path, '');\n"
    "END;\n"
    "CREATE TRIGGER IF NOT EXISTS trg_files_au AFTER UPDATE ON files BEGIN\n"
    "    DELETE FROM fts_docs WHERE entity_kind = 'file' AND entity_id = OLD.id;\n"
    "    DELETE FROM fts_trigram WHERE entity_kind = 'file' AND entity_id = OLD.id;\n"
    "    INSERT INTO fts_docs(entity_kind, domain, entity_id, name, title, subtitle, tags, path, description)\n"
    "    VALUES ('file', '', NEW.id, NEW.name, '', '', NEW.ext, NEW.path, '');\n"
    "    INSERT INTO fts_trigram(entity_kind, domain, entity_id, name, title, subtitle, tags, path, description)\n"
    "    VALUES ('file', '', NEW.id, NEW.name, '', '', NEW.ext, NEW.path, '');\n"
    "END;\n"
    "CREATE TRIGGER IF NOT EXISTS trg_files_ad AFTER DELETE ON files BEGIN\n"
    "    DELETE FROM fts_docs WHERE entity_kind = 'file' AND entity_id = OLD.id;\n"
    "    DELETE FROM fts_trigram WHERE entity_kind = 'file' AND entity_id = OLD.id;\n"
    "END;\n"
    "\n"
    "CREATE TRIGGER IF NOT EXISTS trg_app_ai AFTER INSERT ON app_entries BEGIN\n"
    "    INSERT INTO fts_docs(entity_kind, domain, entity_id, name, title, subtitle, tags, path, description)\n"
    "    VALUES ('app', NEW.domain, NEW.id, '', NEW.title, NEW.subtitle, NEW.tags, NEW.uri, NEW.description);\n"
    "    INSERT INTO fts_trigram(entity_kind, domain, entity_id, name, title, subtitle, tags, path, description)\n"
    "    VALUES ('app', NEW.domain, NEW.id, '', NEW.title, NEW.subtitle, NEW.tags, NEW.uri, NEW.description);\n"
    "END;\n"
    "CREATE TRIGGER IF NOT EXISTS trg_app_au AFTER UPDATE ON app_entries BEGIN\n"
    "    DELETE FROM fts_docs WHERE entity_kind = 'app' AND entity_id = OLD.id;\n"
    "    DELETE FROM fts_trigram WHERE entity_kind = 'app' AND entity_id = OLD.id;\n"
    "    INSERT INTO fts_docs(entity_kind, domain, entity_id, name, title, subtitle, tags, path, description)\n"
    "    VALUES ('app', NEW.domain, NEW.id, '', NEW.title, NEW.subtitle, NEW.tags, NEW.uri, NEW.description);\n"
    "    INSERT INTO fts_trigram(entity_kind, domain, entity_id, name, title, subtitle, tags, path, description)\n"
    "    VALUES ('app', NEW.domain, NEW.id, '', NEW.title, NEW.subtitle, NEW.tags, NEW.uri, NEW.description);\n"
    "END;\n"
    "CREATE TRIGGER IF NOT EXISTS trg_app_ad AFTER DELETE ON app_entries BEGIN\n"
    "    DELETE FROM fts_docs WHERE entity_kind = 'app' AND entity_id = OLD.id;\n"
    "    DELETE FROM fts_trigram WHERE entity_kind = 'app' AND entity_id = OLD.id;\n"
    "END;\n";

sqlite3 *
kajo_search_db_open_rw(const char *db_path_opt, GError **err)
{
    g_autofree char *default_path = NULL;
    const char *path = db_path_opt;
    if (!path || !*path) {
        default_path = kajo_search_db_get_default_path();
        path = default_path;
    }

    g_autofree char *dir = g_path_get_dirname(path);
    g_mkdir_with_parents(dir, 0755);

    sqlite3 *db = NULL;
    int rc = sqlite3_open_v2(path, &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL);
    if (rc != SQLITE_OK) {
        g_set_error(err, KAJO_SEARCH_DB_ERROR, rc,
                    "Failed to open search DB '%s': %s",
                    path, db ? sqlite3_errmsg(db) : "oom");
        if (db)
            sqlite3_close(db);
        return NULL;
    }

    if (!exec_sql(db, k_schema_sql, err)) {
        sqlite3_close(db);
        return NULL;
    }
    return db;
}

gboolean
kajo_search_db_ensure_root(sqlite3    *db,
                           const char *path,
                           const char *source,
                           gint64     *out_root_id,
                           GError    **err)
{
    g_return_val_if_fail(db != NULL && path != NULL && *path, FALSE);
    const char *src = (source && *source) ? source : "user";

    const char *sql =
        "INSERT INTO roots(path, source, recursive, added_at_ns) "
        "VALUES(?1, ?2, 1, ?3) "
        "ON CONFLICT(path) DO UPDATE SET source=excluded.source "
        "RETURNING id;";
    sqlite3_stmt *stmt = NULL;
    int rc = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        g_set_error(err, KAJO_SEARCH_DB_ERROR, rc, "Prepare ensure_root: %s", sqlite3_errmsg(db));
        return FALSE;
    }

    sqlite3_bind_text(stmt, 1, path, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, src, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 3, g_get_real_time() * 1000LL);

    rc = sqlite3_step(stmt);
    if (rc == SQLITE_ROW) {
        if (out_root_id)
            *out_root_id = sqlite3_column_int64(stmt, 0);
        sqlite3_finalize(stmt);
        return TRUE;
    }

    g_set_error(err, KAJO_SEARCH_DB_ERROR, rc, "Step ensure_root: %s", sqlite3_errmsg(db));
    sqlite3_finalize(stmt);
    return FALSE;
}

gboolean
kajo_search_db_upsert_file(sqlite3    *db,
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
                           GError    **err)
{
    g_return_val_if_fail(db != NULL && path && dir_path && name, FALSE);

    const char *sql =
        "INSERT INTO files(root_id, path, dir_path, name, ext, size, mtime_ns, inode, is_dir) "
        "VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9) "
        "ON CONFLICT(path) DO UPDATE SET "
        "  root_id=excluded.root_id, dir_path=excluded.dir_path, name=excluded.name, "
        "  ext=excluded.ext, size=excluded.size, mtime_ns=excluded.mtime_ns, "
        "  inode=excluded.inode, is_dir=excluded.is_dir "
        "RETURNING id;";
    sqlite3_stmt *stmt = NULL;
    int rc = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        g_set_error(err, KAJO_SEARCH_DB_ERROR, rc, "Prepare upsert_file: %s", sqlite3_errmsg(db));
        return FALSE;
    }

    sqlite3_bind_int64(stmt, 1, root_id);
    sqlite3_bind_text(stmt, 2, path, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, dir_path, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 4, name, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 5, ext ? ext : "", -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 6, size);
    sqlite3_bind_int64(stmt, 7, mtime_ns);
    sqlite3_bind_int64(stmt, 8, inode);
    sqlite3_bind_int(stmt, 9, is_dir ? 1 : 0);

    rc = sqlite3_step(stmt);
    if (rc == SQLITE_ROW) {
        if (out_file_id)
            *out_file_id = sqlite3_column_int64(stmt, 0);
        sqlite3_finalize(stmt);
        return TRUE;
    }

    g_set_error(err, KAJO_SEARCH_DB_ERROR, rc, "Step upsert_file: %s", sqlite3_errmsg(db));
    sqlite3_finalize(stmt);
    return FALSE;
}

gboolean
kajo_search_db_delete_file_by_path(sqlite3 *db, const char *path, GError **err)
{
    g_return_val_if_fail(db != NULL && path != NULL, FALSE);
    sqlite3_stmt *stmt = NULL;
    int rc = sqlite3_prepare_v2(db, "DELETE FROM files WHERE path = ?1;", -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        g_set_error(err, KAJO_SEARCH_DB_ERROR, rc, "Prepare delete_file: %s", sqlite3_errmsg(db));
        return FALSE;
    }
    sqlite3_bind_text(stmt, 1, path, -1, SQLITE_TRANSIENT);
    rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    if (rc != SQLITE_DONE) {
        g_set_error(err, KAJO_SEARCH_DB_ERROR, rc, "Step delete_file: %s", sqlite3_errmsg(db));
        return FALSE;
    }
    return TRUE;
}

gboolean
kajo_search_db_delete_prefix(sqlite3 *db, const char *dir_prefix, GError **err)
{
    g_return_val_if_fail(db != NULL && dir_prefix != NULL && *dir_prefix, FALSE);
    g_autofree char *slash_pat = g_str_has_suffix(dir_prefix, "/")
        ? g_strdup(dir_prefix)
        : g_strdup_printf("%s/", dir_prefix);

    sqlite3_stmt *stmt = NULL;
    const char *sql =
        "DELETE FROM files WHERE path = ?1 OR substr(path, 1, length(?2)) = ?2;";
    int rc = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        g_set_error(err, KAJO_SEARCH_DB_ERROR, rc, "Prepare delete_prefix: %s", sqlite3_errmsg(db));
        return FALSE;
    }
    sqlite3_bind_text(stmt, 1, dir_prefix, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, slash_pat, -1, SQLITE_TRANSIENT);
    rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    if (rc != SQLITE_DONE) {
        g_set_error(err, KAJO_SEARCH_DB_ERROR, rc, "Step delete_prefix: %s", sqlite3_errmsg(db));
        return FALSE;
    }
    return TRUE;
}

gboolean
kajo_search_db_upsert_app_entries(sqlite3                 *db,
                                  const char              *domain,
                                  const KajoAppEntryInput *entries,
                                  guint                    n_entries,
                                  GError                 **err)
{
    g_return_val_if_fail(db != NULL && domain && *domain, FALSE);
    if (n_entries == 0 || !entries)
        return TRUE;

    if (!exec_sql(db, "BEGIN IMMEDIATE;", err))
        return FALSE;

    const char *sql =
        "INSERT INTO app_entries("
        "  domain, file_id, uri, root_path, title, subtitle, tags, description, launcher_expose, source_mtime_ns"
        ") VALUES(?1, NULLIF(?2, 0), ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10) "
        "ON CONFLICT(uri) DO UPDATE SET "
        "  domain=excluded.domain, file_id=excluded.file_id, root_path=excluded.root_path, "
        "  title=excluded.title, subtitle=excluded.subtitle, tags=excluded.tags, "
        "  description=excluded.description, launcher_expose=excluded.launcher_expose, "
        "  source_mtime_ns=excluded.source_mtime_ns;";

    sqlite3_stmt *stmt = NULL;
    int rc = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        g_set_error(err, KAJO_SEARCH_DB_ERROR, rc, "Prepare upsert_app: %s", sqlite3_errmsg(db));
        exec_sql(db, "ROLLBACK;", NULL);
        return FALSE;
    }

    for (guint i = 0; i < n_entries; i++) {
        const KajoAppEntryInput *e = &entries[i];
        if (!e->uri || !*e->uri)
            continue;
        sqlite3_reset(stmt);
        sqlite3_clear_bindings(stmt);
        sqlite3_bind_text(stmt, 1, domain, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, 2, e->file_id);
        sqlite3_bind_text(stmt, 3, e->uri, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 4, e->root_path ? e->root_path : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 5, e->title ? e->title : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 6, e->subtitle ? e->subtitle : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 7, e->tags ? e->tags : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 8, e->description ? e->description : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(stmt, 9, e->launcher_expose ? 1 : 0);
        sqlite3_bind_int64(stmt, 10, e->source_mtime_ns);
        rc = sqlite3_step(stmt);
        if (rc != SQLITE_DONE) {
            g_set_error(err, KAJO_SEARCH_DB_ERROR, rc, "Step upsert_app: %s", sqlite3_errmsg(db));
            sqlite3_finalize(stmt);
            exec_sql(db, "ROLLBACK;", NULL);
            return FALSE;
        }
    }

    sqlite3_finalize(stmt);
    return exec_sql(db, "COMMIT;", err);
}

typedef struct {
    GPtrArray *tokens; /* sanitized free-text tokens */
    GPtrArray *exts;   /* ext: values (lowercase, no leading dot) */
    GPtrArray *ins;    /* in: path fragment values (lowercase) */
    GPtrArray *artists;/* artist: values (lowercase) */
    GPtrArray *chips;  /* chip: values (lowercase) */
} ParsedSearchQuery;

static void
parsed_query_clear(ParsedSearchQuery *pq)
{
    g_clear_pointer(&pq->tokens, g_ptr_array_unref);
    g_clear_pointer(&pq->exts, g_ptr_array_unref);
    g_clear_pointer(&pq->ins, g_ptr_array_unref);
    g_clear_pointer(&pq->artists, g_ptr_array_unref);
    g_clear_pointer(&pq->chips, g_ptr_array_unref);
}

static char *
sanitize_fts_token(const char *raw)
{
    if (!raw || !*raw)
        return NULL;
    GString *s = g_string_new(NULL);
    for (const char *p = raw; *p; p = g_utf8_next_char(p)) {
        gunichar ch = g_utf8_get_char(p);
        if (ch == '"' || ch == '*' || ch == '\0')
            continue;
        g_string_append_unichar(s, ch);
    }
    if (s->len == 0) {
        g_string_free(s, TRUE);
        return NULL;
    }
    return g_string_free(s, FALSE);
}

static void
parse_search_query(const char *raw, ParsedSearchQuery *out)
{
    out->tokens  = g_ptr_array_new_with_free_func(g_free);
    out->exts    = g_ptr_array_new_with_free_func(g_free);
    out->ins     = g_ptr_array_new_with_free_func(g_free);
    out->artists = g_ptr_array_new_with_free_func(g_free);
    out->chips   = g_ptr_array_new_with_free_func(g_free);

    if (!raw || !*raw)
        return;

    g_autofree char *copy = g_strdup(raw);
    g_strstrip(copy);
    if (!*copy)
        return;

    g_auto(GStrv) parts = g_strsplit_set(copy, " \t\r\n", -1);
    for (int i = 0; parts && parts[i]; i++) {
        const char *tok = parts[i];
        if (!*tok)
            continue;
        if (g_ascii_strncasecmp(tok, "ext:", 4) == 0 && tok[4] != '\0') {
            const char *v = tok + 4;
            if (*v == '.') v++;
            if (*v) g_ptr_array_add(out->exts, g_utf8_strdown(v, -1));
        } else if (g_ascii_strncasecmp(tok, "in:", 3) == 0 && tok[3] != '\0') {
            g_ptr_array_add(out->ins, g_utf8_strdown(tok + 3, -1));
        } else if (g_ascii_strncasecmp(tok, "artist:", 7) == 0 && tok[7] != '\0') {
            g_ptr_array_add(out->artists, g_utf8_strdown(tok + 7, -1));
        } else if (g_ascii_strncasecmp(tok, "chip:", 5) == 0 && tok[5] != '\0') {
            g_ptr_array_add(out->chips, g_utf8_strdown(tok + 5, -1));
        } else {
            char *clean = sanitize_fts_token(tok);
            if (clean)
                g_ptr_array_add(out->tokens, clean);
        }
    }
}

static gboolean
qualifiers_match(const ParsedSearchQuery *pq,
                 const char              *path,
                 const char              *uri,
                 const char              *ext,
                 const char              *subtitle,
                 const char              *tags)
{
    for (guint i = 0; i < pq->exts->len; i++) {
        const char *want = g_ptr_array_index(pq->exts, i);
        g_autofree char *ext_low = ext ? g_utf8_strdown(ext, -1) : g_strdup("");
        if (g_strcmp0(ext_low, want) != 0) {
            g_autofree char *uri_low = uri ? g_utf8_strdown(uri, -1) : g_strdup("");
            g_autofree char *dot_want = g_strdup_printf(".%s", want);
            if (!g_str_has_suffix(uri_low, dot_want))
                return FALSE;
        }
    }
    if (pq->ins->len > 0) {
        const char *hay = (path && *path) ? path : (uri ? uri : "");
        g_autofree char *hay_low = g_utf8_strdown(hay, -1);
        for (guint i = 0; i < pq->ins->len; i++) {
            const char *want = g_ptr_array_index(pq->ins, i);
            if (strstr(hay_low, want) == NULL)
                return FALSE;
        }
    }
    if (pq->artists->len > 0 || pq->chips->len > 0) {
        g_autofree char *meta = g_strdup_printf("%s %s",
                                                subtitle ? subtitle : "",
                                                tags ? tags : "");
        g_autofree char *meta_low = g_utf8_strdown(meta, -1);
        for (guint i = 0; i < pq->artists->len; i++) {
            if (strstr(meta_low, g_ptr_array_index(pq->artists, i)) == NULL)
                return FALSE;
        }
        for (guint i = 0; i < pq->chips->len; i++) {
            if (strstr(meta_low, g_ptr_array_index(pq->chips, i)) == NULL)
                return FALSE;
        }
    }
    return TRUE;
}

static gboolean
prefix_matches(const char *path_or_uri, const char *root_prefix)
{
    if (!root_prefix || !*root_prefix)
        return TRUE;
    if (!path_or_uri)
        return FALSE;
    const char *p = path_or_uri;
    if (g_str_has_prefix(p, "archive://")) {
        p += strlen("archive://");
    }
    if (g_strcmp0(p, root_prefix) == 0)
        return TRUE;
    gsize plen = strlen(root_prefix);
    if (g_str_has_prefix(p, root_prefix)) {
        if (root_prefix[plen - 1] == '/' || p[plen] == '/' || p[plen] == '#')
            return TRUE;
    }
    return FALSE;
}

static gint
cmp_search_results(gconstpointer a, gconstpointer b)
{
    const KajoSearchResult *ra = *(const KajoSearchResult *const *)a;
    const KajoSearchResult *rb = *(const KajoSearchResult *const *)b;
    if (rb->rank > ra->rank) return 1;
    if (rb->rank < ra->rank) return -1;
    if (rb->is_dir != ra->is_dir)
        return rb->is_dir - ra->is_dir;
    return g_strcmp0(ra->title, rb->title);
}

static char *
build_fts_match_expr(const GPtrArray *tokens, gboolean prefix_wildcard)
{
    GString *s = g_string_new(NULL);
    for (guint i = 0; i < tokens->len; i++) {
        const char *tok = g_ptr_array_index(tokens, i);
        if (prefix_wildcard && g_utf8_strlen(tok, -1) < 1)
            continue;
        if (!prefix_wildcard && g_utf8_strlen(tok, -1) < 3)
            continue;
        if (s->len > 0)
            g_string_append(s, " AND ");
        if (prefix_wildcard)
            g_string_append_printf(s, "\"%s\"*", tok);
        else
            g_string_append_printf(s, "\"%s\"", tok);
    }
    return g_string_free(s, FALSE);
}

static void
collect_from_fts_table(sqlite3                 *db,
                       const char              *fts_table,
                       const char              *match_expr,
                       const KajoSearchQuery   *q,
                       const ParsedSearchQuery *pq,
                       double                   rank_bias,
                       guint                    fetch_limit,
                       GHashTable              *seen_entities,
                       GPtrArray               *out_rows)
{
    if (!match_expr || !*match_expr)
        return;

    const gboolean use_bm25 = (g_strcmp0(fts_table, "fts_docs") == 0);
    g_autofree char *sql = g_strdup_printf(
        "SELECT d.entity_kind, d.domain, d.entity_id, "
        "       COALESCE(f.path, af.path, ''), "
        "       COALESCE(a.uri, f.path, ''), "
        "       COALESCE(NULLIF(a.title, ''), f.name, ''), "
        "       COALESCE(a.subtitle, ''), "
        "       COALESCE(a.tags, f.ext, ''), "
        "       COALESCE(r.path, a.root_path, ''), "
        "       COALESCE(f.ext, af.ext, ''), "
        "       COALESCE(f.size, af.size, 0), "
        "       COALESCE(f.mtime_ns, a.source_mtime_ns, 0), "
        "       COALESCE(f.is_dir, 0), "
        "       COALESCE(f.id, a.file_id, 0), "
        "       COALESCE(a.launcher_expose, 1), "
        "       COALESCE(r.source, ''), "
        "       CASE WHEN d.entity_kind = 'file' AND r.source LIKE 'app:%%' THEN "
        "            EXISTS(SELECT 1 FROM app_entries sa "
        "                   WHERE sa.domain = substr(r.source, 5) "
        "                     AND sa.file_id = f.id AND sa.launcher_expose = 0) "
        "            ELSE 0 END AS suppressed, "
        "       %s AS rscore "
        "FROM %s d "
        "LEFT JOIN files f       ON d.entity_kind = 'file' AND f.id = d.entity_id "
        "LEFT JOIN roots r       ON f.root_id = r.id "
        "LEFT JOIN app_entries a ON d.entity_kind = 'app'  AND a.id = d.entity_id "
        "LEFT JOIN files af      ON d.entity_kind = 'app'  AND af.id = a.file_id "
        "WHERE %s MATCH ?1 "
        "ORDER BY rscore ASC LIMIT ?2;",
        use_bm25 ? "bm25(fts_docs, 0.0, 0.0, 0.0, 10.0, 9.0, 5.0, 4.0, 2.0, 1.0)" : "-1.0",
        fts_table,
        fts_table);

    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK)
        return;

    sqlite3_bind_text(stmt, 1, match_expr, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 2, (int)fetch_limit);

    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const char *ekind = (const char *)sqlite3_column_text(stmt, 0);
        const char *dom   = (const char *)sqlite3_column_text(stmt, 1);
        gint64 eid        = sqlite3_column_int64(stmt, 2);
        const char *fpath = (const char *)sqlite3_column_text(stmt, 3);
        const char *uri   = (const char *)sqlite3_column_text(stmt, 4);
        const char *title = (const char *)sqlite3_column_text(stmt, 5);
        const char *sub   = (const char *)sqlite3_column_text(stmt, 6);
        const char *tags  = (const char *)sqlite3_column_text(stmt, 7);
        const char *rpath = (const char *)sqlite3_column_text(stmt, 8);
        const char *ext   = (const char *)sqlite3_column_text(stmt, 9);
        gint64 size       = sqlite3_column_int64(stmt, 10);
        gint64 mtime_ns   = sqlite3_column_int64(stmt, 11);
        gboolean is_dir   = sqlite3_column_int(stmt, 12) != 0;
        gint64 file_id    = sqlite3_column_int64(stmt, 13);
        gboolean lexpose  = sqlite3_column_int(stmt, 14) != 0;
        const char *rsrc  = (const char *)sqlite3_column_text(stmt, 15);
        gboolean suppressed = sqlite3_column_int(stmt, 16) != 0;
        double bm25_val   = sqlite3_column_double(stmt, 17);

        if (g_strcmp0(ekind, "app") == 0) {
            if (!lexpose)
                continue;
            if (g_strcmp0(q->domain, "files") == 0)
                continue;
            if (q->domain && g_strcmp0(q->domain, dom) != 0)
                continue;
        } else {
            if (suppressed && g_strcmp0(q->domain, "files") != 0)
                continue;
            if (!q->include_files && !is_dir)
                continue;
            if (!q->include_dirs && is_dir)
                continue;
            if (q->domain && g_strcmp0(q->domain, "files") != 0) {
                g_autofree char *want_src = g_strdup_printf("app:%s", q->domain);
                gboolean src_ok = (g_strcmp0(rsrc, want_src) == 0);
                if (!src_ok && q->root_prefix && *q->root_prefix && g_strcmp0(rsrc, "user") == 0)
                    src_ok = TRUE;
                if (!src_ok)
                    continue;
            }
        }

        if (!prefix_matches((fpath && *fpath) ? fpath : uri, q->root_prefix))
            continue;
        if (!qualifiers_match(pq, fpath, uri, ext, sub, tags))
            continue;

        g_autofree char *key = g_strdup_printf("%s:%" G_GINT64_FORMAT, ekind ? ekind : "", eid);
        if (g_hash_table_contains(seen_entities, key))
            continue;
        g_hash_table_add(seen_entities, g_steal_pointer(&key));

        KajoSearchResult *res = g_new0(KajoSearchResult, 1);
        res->uri       = g_strdup(uri ? uri : "");
        res->path      = g_strdup(fpath ? fpath : "");
        res->title     = g_strdup(title ? title : "");
        res->subtitle  = g_strdup(sub ? sub : "");
        res->tags      = g_strdup(tags ? tags : "");
        res->domain    = g_strdup(dom ? dom : "");
        res->root_path = g_strdup(rpath ? rpath : "");
        res->file_id   = file_id;
        res->size      = size;
        res->mtime_ns  = mtime_ns;
        res->is_dir    = is_dir;
        res->rank      = (-bm25_val) + rank_bias;
        g_ptr_array_add(out_rows, res);
    }

    sqlite3_finalize(stmt);
}

static void
collect_fallback_like(sqlite3                 *db,
                      const KajoSearchQuery   *q,
                      const ParsedSearchQuery *pq,
                      guint                    fetch_limit,
                      GHashTable              *seen_entities,
                      GPtrArray               *out_rows)
{
    /* Scan files + app_entries with LIKE for < 3 char queries or qualifier-only queries. */
    const gboolean include_app = (!q->domain || g_strcmp0(q->domain, "files") != 0);
    const gboolean include_raw = TRUE;

    if (include_app) {
        const char *sql =
            "SELECT a.id, a.domain, COALESCE(f.path, ''), a.uri, a.title, a.subtitle, a.tags, "
            "       a.root_path, COALESCE(f.ext, ''), COALESCE(f.size, 0), a.source_mtime_ns, "
            "       COALESCE(f.id, 0) "
            "FROM app_entries a "
            "LEFT JOIN files f ON f.id = a.file_id "
            "WHERE (?1 IS NULL OR a.domain = ?1) "
            "  AND a.launcher_expose = 1 "
            "LIMIT ?2;";
        sqlite3_stmt *stmt = NULL;
        if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
            if (q->domain)
                sqlite3_bind_text(stmt, 1, q->domain, -1, SQLITE_TRANSIENT);
            else
                sqlite3_bind_null(stmt, 1);
            sqlite3_bind_int(stmt, 2, (int)(fetch_limit * 4));

            while (sqlite3_step(stmt) == SQLITE_ROW) {
                gint64 eid        = sqlite3_column_int64(stmt, 0);
                const char *dom   = (const char *)sqlite3_column_text(stmt, 1);
                const char *fpath = (const char *)sqlite3_column_text(stmt, 2);
                const char *uri   = (const char *)sqlite3_column_text(stmt, 3);
                const char *title = (const char *)sqlite3_column_text(stmt, 4);
                const char *sub   = (const char *)sqlite3_column_text(stmt, 5);
                const char *tags  = (const char *)sqlite3_column_text(stmt, 6);
                const char *rpath = (const char *)sqlite3_column_text(stmt, 7);
                const char *ext   = (const char *)sqlite3_column_text(stmt, 8);
                gint64 size       = sqlite3_column_int64(stmt, 9);
                gint64 mtime_ns   = sqlite3_column_int64(stmt, 10);
                gint64 file_id    = sqlite3_column_int64(stmt, 11);

                if (!prefix_matches((fpath && *fpath) ? fpath : uri, q->root_prefix))
                    continue;
                if (!qualifiers_match(pq, fpath, uri, ext, sub, tags))
                    continue;

                g_autofree char *hay = g_utf8_strdown(
                    title && *title ? title : (uri ? uri : ""), -1);
                g_autofree char *sub_low = sub ? g_utf8_strdown(sub, -1) : g_strdup("");
                gboolean tok_ok = TRUE;
                for (guint ti = 0; ti < pq->tokens->len; ti++) {
                    g_autofree char *tl = g_utf8_strdown(g_ptr_array_index(pq->tokens, ti), -1);
                    if (strstr(hay, tl) == NULL && strstr(sub_low, tl) == NULL) {
                        tok_ok = FALSE;
                        break;
                    }
                }
                if (!tok_ok)
                    continue;

                g_autofree char *key = g_strdup_printf("app:%" G_GINT64_FORMAT, eid);
                if (g_hash_table_contains(seen_entities, key))
                    continue;
                g_hash_table_add(seen_entities, g_steal_pointer(&key));

                KajoSearchResult *res = g_new0(KajoSearchResult, 1);
                res->uri       = g_strdup(uri ? uri : "");
                res->path      = g_strdup(fpath ? fpath : "");
                res->title     = g_strdup(title ? title : "");
                res->subtitle  = g_strdup(sub ? sub : "");
                res->tags      = g_strdup(tags ? tags : "");
                res->domain    = g_strdup(dom ? dom : "");
                res->root_path = g_strdup(rpath ? rpath : "");
                res->file_id   = file_id;
                res->size      = size;
                res->mtime_ns  = mtime_ns;
                res->is_dir    = FALSE;
                res->rank      = 2.0;
                g_ptr_array_add(out_rows, res);
            }
            sqlite3_finalize(stmt);
        }
    }

    if (include_raw) {
        const char *sql =
            "SELECT f.id, f.path, f.name, f.ext, f.size, f.mtime_ns, f.is_dir, r.path, r.source, "
            "       CASE WHEN r.source LIKE 'app:%' THEN "
            "            EXISTS(SELECT 1 FROM app_entries sa "
            "                   WHERE sa.domain = substr(r.source, 5) "
            "                     AND sa.file_id = f.id AND sa.launcher_expose = 0) "
            "            ELSE 0 END AS suppressed "
            "FROM files f JOIN roots r ON r.id = f.root_id "
            "WHERE (?1 IS NULL OR f.is_dir = 0) "
            "ORDER BY f.is_dir DESC, f.mtime_ns DESC LIMIT ?2;";
        sqlite3_stmt *stmt = NULL;
        if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
            if (q->include_dirs)
                sqlite3_bind_null(stmt, 1);
            else
                sqlite3_bind_int(stmt, 1, 1);
            sqlite3_bind_int(stmt, 2, (int)(fetch_limit * 6));

            while (sqlite3_step(stmt) == SQLITE_ROW) {
                gint64 fid        = sqlite3_column_int64(stmt, 0);
                const char *fpath = (const char *)sqlite3_column_text(stmt, 1);
                const char *fname = (const char *)sqlite3_column_text(stmt, 2);
                const char *ext   = (const char *)sqlite3_column_text(stmt, 3);
                gint64 size       = sqlite3_column_int64(stmt, 4);
                gint64 mtime_ns   = sqlite3_column_int64(stmt, 5);
                gboolean is_dir   = sqlite3_column_int(stmt, 6) != 0;
                const char *rpath = (const char *)sqlite3_column_text(stmt, 7);
                const char *rsrc  = (const char *)sqlite3_column_text(stmt, 8);
                gboolean suppressed = sqlite3_column_int(stmt, 9) != 0;

                if (suppressed && g_strcmp0(q->domain, "files") != 0)
                    continue;
                if (q->domain && g_strcmp0(q->domain, "files") != 0) {
                    g_autofree char *want_src = g_strdup_printf("app:%s", q->domain);
                    gboolean src_ok = (g_strcmp0(rsrc, want_src) == 0);
                    if (!src_ok && q->root_prefix && *q->root_prefix && g_strcmp0(rsrc, "user") == 0)
                        src_ok = TRUE;
                    if (!src_ok)
                        continue;
                }

                if (is_dir && !q->include_dirs) continue;
                if (!is_dir && !q->include_files) continue;
                if (!prefix_matches(fpath, q->root_prefix)) continue;
                if (!qualifiers_match(pq, fpath, fpath, ext, "", ext)) continue;

                g_autofree char *hay = g_utf8_strdown(fpath ? fpath : "", -1);
                gboolean tok_ok = TRUE;
                for (guint ti = 0; ti < pq->tokens->len; ti++) {
                    g_autofree char *tl = g_utf8_strdown(g_ptr_array_index(pq->tokens, ti), -1);
                    if (strstr(hay, tl) == NULL) {
                        tok_ok = FALSE;
                        break;
                    }
                }
                if (!tok_ok)
                    continue;

                g_autofree char *key = g_strdup_printf("file:%" G_GINT64_FORMAT, fid);
                if (g_hash_table_contains(seen_entities, key))
                    continue;
                g_hash_table_add(seen_entities, g_steal_pointer(&key));

                KajoSearchResult *res = g_new0(KajoSearchResult, 1);
                res->uri       = g_strdup(fpath ? fpath : "");
                res->path      = g_strdup(fpath ? fpath : "");
                res->title     = g_strdup(fname ? fname : "");
                res->subtitle  = g_strdup("");
                res->tags      = g_strdup(ext ? ext : "");
                res->domain    = g_strdup("");
                res->root_path = g_strdup(rpath ? rpath : "");
                res->file_id   = fid;
                res->size      = size;
                res->mtime_ns  = mtime_ns;
                res->is_dir    = is_dir;
                res->rank      = 1.0;
                g_ptr_array_add(out_rows, res);
            }
            sqlite3_finalize(stmt);
        }
    }
}

GPtrArray *
kajo_search_db_query(const char            *db_path_opt,
                     const KajoSearchQuery *q,
                     GError               **err)
{
    GPtrArray *results = g_ptr_array_new_with_free_func(kajo_search_result_free);
    if (!q)
        return results;

    g_autofree char *default_path = NULL;
    const char *path = db_path_opt;
    if (!path || !*path) {
        default_path = kajo_search_db_get_default_path();
        path = default_path;
    }

    if (!g_file_test(path, G_FILE_TEST_EXISTS))
        return results;

    sqlite3 *db = NULL;
    int rc = sqlite3_open_v2(path, &db, SQLITE_OPEN_READONLY, NULL);
    if (rc != SQLITE_OK) {
        g_set_error(err, KAJO_SEARCH_DB_ERROR, rc,
                    "Failed to open search DB '%s' readonly: %s",
                    path, db ? sqlite3_errmsg(db) : "oom");
        if (db)
            sqlite3_close(db);
        return results;
    }
    sqlite3_busy_timeout(db, 200);

    KajoSearchQuery eff = *q;
    if (!eff.include_files && !eff.include_dirs) {
        eff.include_files = TRUE;
        eff.include_dirs = TRUE;
    }
    guint limit = (eff.limit > 0) ? eff.limit : 40u;
    guint fetch_limit = MAX(limit * 4u, 120u);

    ParsedSearchQuery pq = { 0 };
    parse_search_query(eff.query, &pq);

    g_autoptr(GHashTable) seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    g_autoptr(GPtrArray) raw = g_ptr_array_new_with_free_func(kajo_search_result_free);

    if (pq.tokens->len > 0) {
        g_autofree char *fts_expr = build_fts_match_expr(pq.tokens, TRUE);
        collect_from_fts_table(db, "fts_docs", fts_expr, &eff, &pq, 10.0, fetch_limit, seen, raw);

        if (raw->len < limit) {
            g_autofree char *tri_expr = build_fts_match_expr(pq.tokens, FALSE);
            if (tri_expr && *tri_expr) {
                collect_from_fts_table(db, "fts_trigram", tri_expr, &eff, &pq, 1.0, fetch_limit, seen, raw);
            }
        }
        if (raw->len < limit) {
            gboolean has_short_tok = FALSE;
            for (guint i = 0; i < pq.tokens->len; i++) {
                if (g_utf8_strlen(g_ptr_array_index(pq.tokens, i), -1) < 3) {
                    has_short_tok = TRUE;
                    break;
                }
            }
            if (has_short_tok)
                collect_fallback_like(db, &eff, &pq, fetch_limit, seen, raw);
        }
    } else {
        collect_fallback_like(db, &eff, &pq, fetch_limit, seen, raw);
    }

    parsed_query_clear(&pq);
    sqlite3_close(db);

    /* Deduplicate by file_id when not querying raw files-only (prefer enriched app_entries),
     * while preserving multiple archive members sharing a backing archive file_id! */
    if (!eff.domain || g_strcmp0(eff.domain, "files") != 0) {
        g_autoptr(GHashTable) app_file_ids = g_hash_table_new(g_direct_hash, g_direct_equal);
        for (guint i = 0; i < raw->len; i++) {
            KajoSearchResult *r = g_ptr_array_index(raw, i);
            if (r->domain && *r->domain && r->file_id > 0)
                g_hash_table_add(app_file_ids, GINT_TO_POINTER((gint)r->file_id));
        }
        g_autoptr(GPtrArray) dedup = g_ptr_array_new_with_free_func(kajo_search_result_free);
        for (guint i = 0; i < raw->len; i++) {
            KajoSearchResult *r = g_ptr_array_index(raw, i);
            if ((!r->domain || !*r->domain) && r->file_id > 0 &&
                g_hash_table_contains(app_file_ids, GINT_TO_POINTER((gint)r->file_id))) {
                continue;
            }
            g_ptr_array_index(raw, i) = NULL;
            g_ptr_array_add(dedup, r);
        }
        g_ptr_array_sort(dedup, cmp_search_results);
        guint take = MIN(dedup->len, limit);
        for (guint i = 0; i < take; i++) {
            g_ptr_array_add(results, g_ptr_array_index(dedup, i));
            g_ptr_array_index(dedup, i) = NULL;
        }
    } else {
        g_ptr_array_sort(raw, cmp_search_results);
        guint take = MIN(raw->len, limit);
        for (guint i = 0; i < take; i++) {
            g_ptr_array_add(results, g_ptr_array_index(raw, i));
            g_ptr_array_index(raw, i) = NULL;
        }
    }

    return results;
}

GPtrArray *
kajo_search_db_get_dirty_files_for_exts(const char        *db_path_opt,
                                        const char        *domain,
                                        const char *const *roots,
                                        const char *const *exts_opt,
                                        GError           **err)
{
    GPtrArray *dirty = g_ptr_array_new_with_free_func(kajo_dirty_file_free);
    if (!domain || !*domain)
        return dirty;

    g_autofree char *default_path = NULL;
    const char *path = db_path_opt;
    if (!path || !*path) {
        default_path = kajo_search_db_get_default_path();
        path = default_path;
    }
    if (!g_file_test(path, G_FILE_TEST_EXISTS))
        return dirty;

    sqlite3 *db = NULL;
    int rc = sqlite3_open_v2(path, &db, SQLITE_OPEN_READONLY, NULL);
    if (rc != SQLITE_OK) {
        g_set_error(err, KAJO_SEARCH_DB_ERROR, rc,
                    "Failed to open search DB '%s' readonly: %s",
                    path, db ? sqlite3_errmsg(db) : "oom");
        if (db)
            sqlite3_close(db);
        return dirty;
    }
    sqlite3_busy_timeout(db, 200);

    guint n_exts = 0;
    if (exts_opt) {
        while (exts_opt[n_exts])
            n_exts++;
    }

    GString *sql = g_string_new(
        "SELECT f.id, f.path, f.name, f.ext, f.size, f.mtime_ns, r.path "
        "FROM files f "
        "JOIN roots r ON r.id = f.root_id "
        "LEFT JOIN app_entries a ON a.file_id = f.id AND a.domain = ?1 "
        "WHERE f.is_dir = 0 ");
    if (n_exts > 0) {
        g_string_append(sql, "AND f.ext IN (");
        for (guint ei = 0; ei < n_exts; ei++) {
            g_string_append_printf(sql, "%s?%u", ei > 0 ? "," : "", 2u + ei);
        }
        g_string_append(sql, ") ");
    }
    g_string_append(sql,
        "GROUP BY f.id "
        "HAVING COUNT(a.id) = 0 OR MAX(a.source_mtime_ns) != f.mtime_ns;");

    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db, sql->str, -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_text(stmt, 1, domain, -1, SQLITE_TRANSIENT);
        for (guint ei = 0; ei < n_exts; ei++)
            sqlite3_bind_text(stmt, (int)(2u + ei), exts_opt[ei], -1, SQLITE_TRANSIENT);
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            const char *fpath = (const char *)sqlite3_column_text(stmt, 1);
            const char *rpath = (const char *)sqlite3_column_text(stmt, 6);
            if (roots) {
                gboolean in_roots = FALSE;
                for (gsize ri = 0; roots[ri]; ri++) {
                    if (prefix_matches(fpath, roots[ri])) {
                        in_roots = TRUE;
                        break;
                    }
                }
                if (!in_roots)
                    continue;
            }
            KajoDirtyFile *df = g_new0(KajoDirtyFile, 1);
            df->file_id   = sqlite3_column_int64(stmt, 0);
            df->path      = g_strdup(fpath ? fpath : "");
            df->name      = g_strdup((const char *)sqlite3_column_text(stmt, 2));
            df->ext       = g_strdup((const char *)sqlite3_column_text(stmt, 3));
            df->size      = sqlite3_column_int64(stmt, 4);
            df->mtime_ns  = sqlite3_column_int64(stmt, 5);
            df->root_path = g_strdup(rpath ? rpath : "");
            g_ptr_array_add(dirty, df);
        }
        sqlite3_finalize(stmt);
    }
    g_string_free(sql, TRUE);

    sqlite3_close(db);
    return dirty;
}

GPtrArray *
kajo_search_db_get_dirty_files(const char        *db_path_opt,
                               const char        *domain,
                               const char *const *roots,
                               GError           **err)
{
    return kajo_search_db_get_dirty_files_for_exts(db_path_opt, domain, roots, NULL, err);
}

/* ─── Unix Socket Client IPC ─── */

static JsonNode *
send_ipc_command(JsonBuilder *builder, GError **err)
{
    g_autofree char *sock_path = kajo_index_client_get_socket_path();
    g_autoptr(GSocketClient) client = g_socket_client_new();
    g_socket_client_set_timeout(client, 5);

    g_autoptr(GSocketAddress) addr = g_unix_socket_address_new(sock_path);
    g_autoptr(GSocketConnection) conn = g_socket_client_connect(
        client, G_SOCKET_CONNECTABLE(addr), NULL, err);
    if (!conn)
        return NULL;

    JsonNode *req_root = json_builder_get_root(builder);
    g_autoptr(JsonGenerator) gen = json_generator_new();
    json_generator_set_root(gen, req_root);
    gsize len = 0;
    g_autofree char *json_line = json_generator_to_data(gen, &len);
    json_node_unref(req_root);

    g_autofree char *payload = g_strdup_printf("%s\n", json_line);
    GOutputStream *out = g_io_stream_get_output_stream(G_IO_STREAM(conn));
    if (!g_output_stream_write_all(out, payload, strlen(payload), NULL, NULL, err))
        return NULL;

    GInputStream *in = g_io_stream_get_input_stream(G_IO_STREAM(conn));
    g_autoptr(GDataInputStream) din = g_data_input_stream_new(in);
    g_autofree char *reply = g_data_input_stream_read_line_utf8(din, NULL, NULL, err);
    if (!reply)
        return NULL;

    g_autoptr(JsonParser) parser = json_parser_new();
    if (!json_parser_load_from_data(parser, reply, -1, err))
        return NULL;

    JsonNode *root = json_parser_get_root(parser);
    if (!root || !JSON_NODE_HOLDS_OBJECT(root)) {
        g_set_error(err, KAJO_SEARCH_DB_ERROR, 1, "Invalid IPC reply JSON");
        return NULL;
    }

    JsonObject *obj = json_node_get_object(root);
    if (json_object_has_member(obj, "ok") && !json_object_get_boolean_member(obj, "ok")) {
        const char *msg = json_object_has_member(obj, "error")
            ? json_object_get_string_member(obj, "error")
            : "Daemon returned error";
        g_set_error(err, KAJO_SEARCH_DB_ERROR, 2, "%s", msg);
        return NULL;
    }

    return json_node_ref(root);
}

KajoIndexStatus *
kajo_index_client_get_status(GError **err)
{
    KajoIndexStatus *st = g_new0(KajoIndexStatus, 1);
    st->roots = g_ptr_array_new_with_free_func(kajo_index_root_info_free);

    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "cmd");
    json_builder_add_string_value(b, "status");
    json_builder_end_object(b);

    JsonNode *rep = send_ipc_command(b, err);
    if (!rep)
        return st; /* online = FALSE */

    JsonObject *obj = json_node_get_object(rep);
    st->online = TRUE;
    st->scanning = json_object_has_member(obj, "scanning")
        ? json_object_get_boolean_member(obj, "scanning") : FALSE;
    st->files_count = json_object_has_member(obj, "files")
        ? json_object_get_int_member(obj, "files") : 0;
    st->app_entries_count = json_object_has_member(obj, "app_entries")
        ? json_object_get_int_member(obj, "app_entries") : 0;
    st->watches_used = json_object_has_member(obj, "watches")
        ? (gint)json_object_get_int_member(obj, "watches") : 0;
    st->max_watches = json_object_has_member(obj, "max_watches")
        ? (gint)json_object_get_int_member(obj, "max_watches") : 0;
    st->watch_limit_reached = json_object_has_member(obj, "watch_limit_reached")
        ? json_object_get_boolean_member(obj, "watch_limit_reached") : FALSE;

    if (json_object_has_member(obj, "roots")) {
        JsonArray *arr = json_object_get_array_member(obj, "roots");
        guint n = arr ? json_array_get_length(arr) : 0;
        for (guint i = 0; i < n; i++) {
            JsonObject *ro = json_array_get_object_element(arr, i);
            if (!ro) continue;
            KajoIndexRootInfo *ri = g_new0(KajoIndexRootInfo, 1);
            ri->path = g_strdup(json_object_get_string_member_with_default(ro, "path", ""));
            ri->source = g_strdup(json_object_get_string_member_with_default(ro, "source", "user"));
            g_ptr_array_add(st->roots, ri);
        }
    }

    json_node_unref(rep);
    return st;
}

gboolean
kajo_index_client_ensure_running(GError **err)
{
    g_autoptr(KajoIndexStatus) st = kajo_index_client_get_status(NULL);
    if (st && st->online)
        return TRUE;

    /* Isolated test runs use KAJO_INDEX_SOCKET and manage their own daemon. */
    const char *env_sock = g_getenv("KAJO_INDEX_SOCKET");
    if (env_sock && *env_sock)
        return FALSE;

    const char *sys_argv[] = { "systemctl", "--user", "start", "kajo-indexd.service", NULL };
    gboolean started_any = g_spawn_async(
        NULL, (char **)sys_argv, NULL,
        G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
        NULL, NULL, NULL, NULL);

    gboolean spawned_direct = FALSE;
    for (int i = 0; i < 12; i++) {
        g_usleep(125000);
        g_autoptr(KajoIndexStatus) probe = kajo_index_client_get_status(NULL);
        if (probe && probe->online)
            return TRUE;
        if (i == 3 && !spawned_direct) {
            const char *bin_argv[] = { "kajo-indexd", NULL };
            if (g_spawn_async(
                    NULL, (char **)bin_argv, NULL,
                    G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                    NULL, NULL, NULL, err)) {
                started_any = TRUE;
            }
            spawned_direct = TRUE;
        }
    }
    if (!started_any && err && !*err) {
        g_set_error_literal(err, KAJO_SEARCH_DB_ERROR, 3,
                            "Unable to start kajo-indexd");
    }
    return FALSE;
}

static gboolean
send_simple_root_cmd(const char *cmd, const char *path, const char *source, GError **err)
{
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "cmd");
    json_builder_add_string_value(b, cmd);
    if (path) {
        json_builder_set_member_name(b, "path");
        json_builder_add_string_value(b, path);
    }
    if (source) {
        json_builder_set_member_name(b, "source");
        json_builder_add_string_value(b, source);
    }
    json_builder_end_object(b);

    JsonNode *rep = send_ipc_command(b, err);
    if (!rep)
        return FALSE;
    json_node_unref(rep);
    return TRUE;
}

gboolean
kajo_index_client_register_root(const char *path, const char *source, GError **err)
{
    g_return_val_if_fail(path != NULL && *path, FALSE);
    return send_simple_root_cmd("register_root", path, source ? source : "user", err);
}

gboolean
kajo_index_client_remove_root(const char *path, const char *source, GError **err)
{
    g_return_val_if_fail(path != NULL && *path, FALSE);
    return send_simple_root_cmd("remove_root", path, source ? source : "user", err);
}

gboolean
kajo_index_client_trigger_reindex(const char *root_opt, GError **err)
{
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "cmd");
    json_builder_add_string_value(b, "reindex");
    if (root_opt && *root_opt) {
        json_builder_set_member_name(b, "root");
        json_builder_add_string_value(b, root_opt);
    }
    json_builder_end_object(b);

    JsonNode *rep = send_ipc_command(b, err);
    if (!rep)
        return FALSE;
    json_node_unref(rep);
    return TRUE;
}

gboolean
kajo_index_client_reload_config(GError **err)
{
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "cmd");
    json_builder_add_string_value(b, "reload_config");
    json_builder_end_object(b);

    JsonNode *rep = send_ipc_command(b, err);
    if (!rep)
        return FALSE;
    json_node_unref(rep);
    return TRUE;
}

gboolean
kajo_index_client_upsert_app_entries(const char              *domain,
                                     const KajoAppEntryInput *entries,
                                     guint                    n_entries,
                                     GError                 **err)
{
    g_return_val_if_fail(domain != NULL && *domain, FALSE);
    if (n_entries == 0 || !entries)
        return TRUE;

    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "cmd");
    json_builder_add_string_value(b, "upsert_app_entries");
    json_builder_set_member_name(b, "domain");
    json_builder_add_string_value(b, domain);
    json_builder_set_member_name(b, "entries");
    json_builder_begin_array(b);
    for (guint i = 0; i < n_entries; i++) {
        const KajoAppEntryInput *e = &entries[i];
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "file_id");
        json_builder_add_int_value(b, e->file_id);
        json_builder_set_member_name(b, "uri");
        json_builder_add_string_value(b, e->uri ? e->uri : "");
        json_builder_set_member_name(b, "root_path");
        json_builder_add_string_value(b, e->root_path ? e->root_path : "");
        json_builder_set_member_name(b, "title");
        json_builder_add_string_value(b, e->title ? e->title : "");
        json_builder_set_member_name(b, "subtitle");
        json_builder_add_string_value(b, e->subtitle ? e->subtitle : "");
        json_builder_set_member_name(b, "tags");
        json_builder_add_string_value(b, e->tags ? e->tags : "");
        json_builder_set_member_name(b, "description");
        json_builder_add_string_value(b, e->description ? e->description : "");
        json_builder_set_member_name(b, "launcher_expose");
        json_builder_add_boolean_value(b, e->launcher_expose);
        json_builder_set_member_name(b, "source_mtime_ns");
        json_builder_add_int_value(b, e->source_mtime_ns);
        json_builder_end_object(b);
    }
    json_builder_end_array(b);
    json_builder_end_object(b);

    JsonNode *rep = send_ipc_command(b, err);
    if (!rep)
        return FALSE;
    json_node_unref(rep);
    return TRUE;
}
