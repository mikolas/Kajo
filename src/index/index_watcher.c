#define _POSIX_C_SOURCE 200809L
#include "index_private.h"

#include <errno.h>
#include <glib-unix.h>
#include <limits.h>
#include <stdalign.h>
#include <stdio.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    gint64   mtime_ns;
    gint64   size;
    gint64   inode;
    gboolean is_dir;
    gboolean seen;
} ExistingFileInfo;

static void
existing_file_info_free(gpointer p)
{
    g_free(p);
}

void
index_root_free(gpointer data)
{
    KajoIndexRoot *r = data;
    if (!r)
        return;
    g_free(r->path);
    g_free(r->source);
    g_free(r);
}

static gint
read_kernel_max_user_watches(void)
{
    g_autofree char *txt = NULL;
    if (g_file_get_contents("/proc/sys/fs/inotify/max_user_watches", &txt, NULL, NULL) && txt) {
        gint64 v = g_ascii_strtoll(g_strstrip(txt), NULL, 10);
        if (v > 0)
            return (gint)MIN(v, (gint64)G_MAXINT32);
    }
    return 65536;
}

static gint
compute_effective_watch_limit(gint cfg_limit)
{
    gint kern = read_kernel_max_user_watches();
    gint safe_kern = (gint)(((gint64)kern * 80) / 100);
    if (safe_kern < 512)
        safe_kern = kern;
    return MIN(CLAMP(cfg_limit, 4096, 524288), safe_kern);
}

static gint64
stat_mtime_ns(const struct stat *st)
{
    return (gint64)st->st_mtim.tv_sec * 1000000000LL + (gint64)st->st_mtim.tv_nsec;
}

static KajoIndexRoot *
find_root_by_id(const KajoIndexDaemon *d, gint64 root_id)
{
    for (guint i = 0; i < d->roots->len; i++) {
        KajoIndexRoot *r = g_ptr_array_index(d->roots, i);
        if (r->root_id == root_id)
            return r;
    }
    return NULL;
}

static KajoIndexRoot *
find_root_for_path(const KajoIndexDaemon *d, const char *path)
{
    KajoIndexRoot *best = NULL;
    gsize best_len = 0;
    for (guint i = 0; i < d->roots->len; i++) {
        KajoIndexRoot *r = g_ptr_array_index(d->roots, i);
        gsize rlen = strlen(r->path);
        if (g_strcmp0(path, r->path) == 0 ||
            (g_str_has_prefix(path, r->path) && (path[rlen] == '/' || r->path[rlen - 1] == '/'))) {
            if (rlen > best_len) {
                best = r;
                best_len = rlen;
            }
        }
    }
    return best;
}

static void
add_watch_for_dir(KajoIndexDaemon *d, const char *dir_path, gint64 root_id)
{
    if (d->inotify_fd < 0 || !dir_path || !*dir_path)
        return;
    if (g_hash_table_contains(d->dir_to_wd, dir_path))
        return;

    if ((gint)g_hash_table_size(d->wd_to_dir) >= d->effective_max_watches) {
        d->watch_limit_reached = TRUE;
        return;
    }

    uint32_t mask = IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE | IN_DELETE |
                    IN_MOVED_FROM | IN_DELETE_SELF | IN_MOVE_SELF;
    int wd = inotify_add_watch(d->inotify_fd, dir_path, mask);
    if (wd < 0) {
        if (errno == ENOSPC)
            d->watch_limit_reached = TRUE;
        return;
    }

    gpointer old_wd_ptr = NULL;
    if (g_hash_table_lookup_extended(d->wd_to_dir, GINT_TO_POINTER(wd), NULL, &old_wd_ptr)) {
        g_hash_table_remove(d->dir_to_wd, old_wd_ptr);
        g_hash_table_remove(d->dir_to_root, old_wd_ptr);
        g_hash_table_remove(d->wd_to_dir, GINT_TO_POINTER(wd));
    }

    char *dir_key1 = g_strdup(dir_path);
    char *dir_key2 = g_strdup(dir_path);
    char *dir_val  = g_strdup(dir_path);
    g_hash_table_replace(d->wd_to_dir, GINT_TO_POINTER(wd), dir_val);
    g_hash_table_replace(d->dir_to_wd, dir_key1, GINT_TO_POINTER(wd));
    g_hash_table_replace(d->dir_to_root, dir_key2, g_memdup2(&root_id, sizeof(root_id)));
}

static void
remove_watches_under_prefix(KajoIndexDaemon *d, const char *dir_prefix)
{
    if (!dir_prefix || !*dir_prefix)
        return;
    g_autofree char *slash = g_str_has_suffix(dir_prefix, "/")
        ? g_strdup(dir_prefix)
        : g_strdup_printf("%s/", dir_prefix);

    g_autoptr(GPtrArray) to_remove = g_ptr_array_new_with_free_func(g_free);
    GHashTableIter iter;
    gpointer k, v;
    g_hash_table_iter_init(&iter, d->dir_to_wd);
    while (g_hash_table_iter_next(&iter, &k, &v)) {
        const char *dp = k;
        if (g_strcmp0(dp, dir_prefix) == 0 || g_str_has_prefix(dp, slash)) {
            g_ptr_array_add(to_remove, g_strdup(dp));
        }
    }
    for (guint i = 0; i < to_remove->len; i++) {
        const char *dp = g_ptr_array_index(to_remove, i);
        int wd = GPOINTER_TO_INT(g_hash_table_lookup(d->dir_to_wd, dp));
        if (wd > 0 && d->inotify_fd >= 0)
            inotify_rm_watch(d->inotify_fd, wd);
        g_hash_table_remove(d->dir_to_wd, dp);
        g_hash_table_remove(d->dir_to_root, dp);
        g_hash_table_remove(d->wd_to_dir, GINT_TO_POINTER(wd));
    }
}

typedef struct {
    gint64  root_id;
    char   *root_path;
    GQueue *dir_queue; /* char *dir_path */
} WalkJob;

static void
walk_job_free(WalkJob *job)
{
    if (!job)
        return;
    g_free(job->root_path);
    if (job->dir_queue)
        g_queue_free_full(job->dir_queue, g_free);
    g_free(job);
}

static GHashTable *
load_existing_for_dir(sqlite3 *db, gint64 root_id, const char *dir_path)
{
    GHashTable *map = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, existing_file_info_free);
    const char *sql =
        "SELECT path, mtime_ns, size, inode, is_dir FROM files "
        "WHERE root_id = ?1 AND dir_path = ?2;";
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(stmt, 1, root_id);
        sqlite3_bind_text(stmt, 2, dir_path, -1, SQLITE_TRANSIENT);
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            const char *p = (const char *)sqlite3_column_text(stmt, 0);
            if (!p) continue;
            ExistingFileInfo *info = g_new0(ExistingFileInfo, 1);
            info->mtime_ns = sqlite3_column_int64(stmt, 1);
            info->size     = sqlite3_column_int64(stmt, 2);
            info->inode    = sqlite3_column_int64(stmt, 3);
            info->is_dir   = sqlite3_column_int(stmt, 4) != 0;
            g_hash_table_replace(map, g_strdup(p), info);
        }
        sqlite3_finalize(stmt);
    }
    return map;
}

static void
reconcile_single_dir(KajoIndexDaemon *d,
                     WalkJob         *job,
                     const char      *dir_path,
                     guint           *io_ops)
{
    KajoIndexRoot *root = find_root_by_id(d, job->root_id);
    if (!root) {
        g_queue_clear_full(job->dir_queue, g_free);
        return;
    }

    add_watch_for_dir(d, dir_path, root->root_id);
    g_autoptr(GHashTable) existing = load_existing_for_dir(d->db, root->root_id, dir_path);

    GDir *gdir = g_dir_open(dir_path, 0, NULL);
    if (gdir) {
        g_autoptr(GPtrArray) local_ignores = index_load_dir_ignore_patterns(dir_path);
        gsize root_len = strlen(root->path);
        const char *name;
        while ((name = g_dir_read_name(gdir)) != NULL) {
            g_autofree char *full = g_build_filename(dir_path, name, NULL);
            struct stat st;
            if (lstat(full, &st) != 0)
                continue;
            if (S_ISLNK(st.st_mode))
                continue;

            gboolean is_dir = S_ISDIR(st.st_mode);
            gboolean is_reg = S_ISREG(st.st_mode);
            if (!is_dir && !is_reg)
                continue;

            const char *rel = full;
            if (g_str_has_prefix(full, root->path)) {
                rel = full + root_len;
                while (*rel == '/') rel++;
            }

            if (index_should_ignore(d, name, rel, is_dir, local_ignores))
                continue;

            gint64 mtime_ns = stat_mtime_ns(&st);
            gint64 size     = is_dir ? 0 : (gint64)st.st_size;
            gint64 inode    = (gint64)st.st_ino;

            ExistingFileInfo *ex = g_hash_table_lookup(existing, full);
            if (ex && ex->mtime_ns == mtime_ns && ex->size == size &&
                ex->inode == inode && ex->is_dir == is_dir) {
                ex->seen = TRUE;
                (*io_ops) += 1;
                if (is_dir)
                    g_queue_push_tail(job->dir_queue, g_strdup(full));
                continue;
            }
            if (ex)
                ex->seen = TRUE;

            g_autofree char *ext = is_dir ? g_strdup("") : index_extract_ext(name);
            kajo_search_db_upsert_file(d->db, root->root_id, full, dir_path,
                                       name, ext, size, mtime_ns, inode, is_dir, NULL, NULL);
            (*io_ops) += 4;

            if (is_dir)
                g_queue_push_tail(job->dir_queue, g_strdup(full));
        }
        g_dir_close(gdir);
    }

    GHashTableIter iter;
    gpointer k, v;
    g_hash_table_iter_init(&iter, existing);
    while (g_hash_table_iter_next(&iter, &k, &v)) {
        const char *missing_path = k;
        ExistingFileInfo *ex = v;
        if (ex->seen)
            continue;
        if (ex->is_dir) {
            remove_watches_under_prefix(d, missing_path);
            kajo_search_db_delete_prefix(d->db, missing_path, NULL);
        } else {
            kajo_search_db_delete_file_by_path(d->db, missing_path, NULL);
        }
        (*io_ops) += 4;
    }
}

static void
prune_empty_walk_jobs(KajoIndexDaemon *d)
{
    while (d->walk_queue && !g_queue_is_empty(d->walk_queue)) {
        WalkJob *head = g_queue_peek_head(d->walk_queue);
        if (head && head->dir_queue && !g_queue_is_empty(head->dir_queue))
            break;
        g_queue_pop_head(d->walk_queue);
        walk_job_free(head);
    }
}

static gboolean
on_walk_idle_step(gpointer user_data)
{
    KajoIndexDaemon *d = user_data;
    if (!d || !d->db || !d->walk_queue) {
        if (d) d->walk_idle_id = 0;
        return G_SOURCE_REMOVE;
    }

    prune_empty_walk_jobs(d);
    if (g_queue_is_empty(d->walk_queue)) {
        d->walk_idle_id = 0;
        return G_SOURCE_REMOVE;
    }

    sqlite3_exec(d->db, "BEGIN IMMEDIATE;", NULL, NULL, NULL);
    gint64 t0 = g_get_monotonic_time();
    guint ops = 0;

    while (!g_queue_is_empty(d->walk_queue) &&
           ops < 1200u &&
           (g_get_monotonic_time() - t0) < 25000) {
        WalkJob *job = g_queue_peek_head(d->walk_queue);
        if (!job || !job->dir_queue || g_queue_is_empty(job->dir_queue)) {
            g_queue_pop_head(d->walk_queue);
            walk_job_free(job);
            continue;
        }
        g_autofree char *dir_path = g_queue_pop_head(job->dir_queue);
        reconcile_single_dir(d, job, dir_path, &ops);
        if (g_queue_is_empty(job->dir_queue)) {
            g_queue_pop_head(d->walk_queue);
            walk_job_free(job);
        }
    }

    sqlite3_exec(d->db, "COMMIT;", NULL, NULL, NULL);
    prune_empty_walk_jobs(d);

    if (g_queue_is_empty(d->walk_queue)) {
        d->walk_idle_id = 0;
        sqlite3_wal_checkpoint_v2(d->db, NULL, SQLITE_CHECKPOINT_PASSIVE, NULL, NULL);
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

static void
enqueue_walk_start_dir(KajoIndexDaemon *d,
                       gint64           root_id,
                       const char      *root_path,
                       const char      *start_dir,
                       gboolean         replace_root_jobs)
{
    if (!d || !d->walk_queue || !root_path || !start_dir || !g_file_test(start_dir, G_FILE_TEST_IS_DIR))
        return;

    if (replace_root_jobs) {
        GList *l = d->walk_queue->head;
        while (l) {
            GList *next = l->next;
            WalkJob *j = l->data;
            if (j && j->root_id == root_id) {
                g_queue_delete_link(d->walk_queue, l);
                walk_job_free(j);
            }
            l = next;
        }
    }

    WalkJob *job = g_new0(WalkJob, 1);
    job->root_id = root_id;
    job->root_path = g_strdup(root_path);
    job->dir_queue = g_queue_new();
    g_queue_push_tail(job->dir_queue, g_strdup(start_dir));
    g_queue_push_tail(d->walk_queue, job);

    if (d->walk_idle_id == 0)
        d->walk_idle_id = g_idle_add_full(G_PRIORITY_LOW, on_walk_idle_step, d, NULL);
}

gboolean
index_daemon_is_scanning(const KajoIndexDaemon *d)
{
    return (d && d->walk_queue && !g_queue_is_empty(d->walk_queue));
}

void
index_daemon_enqueue_reconcile_root(KajoIndexDaemon *d, KajoIndexRoot *root)
{
    if (!d || !d->db || !root)
        return;

    kajo_search_db_ensure_root(d->db, root->path, root->source, &root->root_id, NULL);
    enqueue_walk_start_dir(d, root->root_id, root->path, root->path, TRUE);
}

void
index_daemon_enqueue_reconcile_all(KajoIndexDaemon *d)
{
    if (!d || !d->db)
        return;
    for (guint i = 0; i < d->roots->len; i++) {
        index_daemon_enqueue_reconcile_root(d, g_ptr_array_index(d->roots, i));
    }
}

static gboolean
root_exists_in_mem(const KajoIndexDaemon *d, const char *path)
{
    for (guint i = 0; i < d->roots->len; i++) {
        KajoIndexRoot *r = g_ptr_array_index(d->roots, i);
        if (g_strcmp0(r->path, path) == 0)
            return TRUE;
    }
    return FALSE;
}

static void
load_persisted_app_roots(KajoIndexDaemon *d)
{
    if (!d->db)
        return;
    const char *sql = "SELECT id, path, source FROM roots WHERE source != 'user';";
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(d->db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            gint64 id = sqlite3_column_int64(stmt, 0);
            const char *p = (const char *)sqlite3_column_text(stmt, 1);
            const char *s = (const char *)sqlite3_column_text(stmt, 2);
            if (!p || !*p || root_exists_in_mem(d, p))
                continue;
            KajoIndexRoot *r = g_new0(KajoIndexRoot, 1);
            r->root_id = id;
            r->path    = g_strdup(p);
            r->source  = g_strdup(s ? s : "app");
            g_ptr_array_add(d->roots, r);
        }
        sqlite3_finalize(stmt);
    }
}

void
index_daemon_reload_settings(KajoIndexDaemon *d)
{
    if (!d || d->cli_only_roots || !d->cfg_store)
        return;

    g_autoptr(KajoSearchCfgRef) scfg = kajo_config_store_acquire_search(d->cfg_store);
    if (!scfg)
        return;

    d->max_watches_cfg = scfg->max_watches;
    d->effective_max_watches = compute_effective_watch_limit(scfg->max_watches);

    g_ptr_array_set_size(d->user_excludes, 0);
    if (scfg->exclude_patterns) {
        for (guint i = 0; i < scfg->exclude_patterns->len; i++) {
            const char *pat = g_ptr_array_index(scfg->exclude_patterns, i);
            if (pat && *pat)
                g_ptr_array_add(d->user_excludes, g_strdup(pat));
        }
    }

    /* Rebuild user roots list while retaining app:* roots */
    g_autoptr(GPtrArray) desired_user = g_ptr_array_new_with_free_func(g_free);
    if (scfg->roots) {
        for (guint i = 0; i < scfg->roots->len; i++) {
            char *exp = index_expand_path(g_ptr_array_index(scfg->roots, i));
            if (exp && g_file_test(exp, G_FILE_TEST_IS_DIR))
                g_ptr_array_add(desired_user, exp);
            else
                g_free(exp);
        }
    }

    for (gint i = (gint)d->roots->len - 1; i >= 0; i--) {
        KajoIndexRoot *r = g_ptr_array_index(d->roots, (guint)i);
        if (g_strcmp0(r->source, "user") != 0)
            continue;
        gboolean keep = FALSE;
        for (guint j = 0; j < desired_user->len; j++) {
            if (g_strcmp0(r->path, g_ptr_array_index(desired_user, j)) == 0) {
                keep = TRUE;
                break;
            }
        }
        if (!keep) {
            remove_watches_under_prefix(d, r->path);
            sqlite3_stmt *del = NULL;
            if (sqlite3_prepare_v2(d->db, "DELETE FROM roots WHERE path = ?1 AND source = 'user';", -1, &del, NULL) == SQLITE_OK) {
                sqlite3_bind_text(del, 1, r->path, -1, SQLITE_TRANSIENT);
                sqlite3_step(del);
                sqlite3_finalize(del);
            }
            g_ptr_array_remove_index(d->roots, (guint)i);
        }
    }

    for (guint i = 0; i < desired_user->len; i++) {
        const char *p = g_ptr_array_index(desired_user, i);
        if (!root_exists_in_mem(d, p)) {
            KajoIndexRoot *r = g_new0(KajoIndexRoot, 1);
            r->path = g_strdup(p);
            r->source = g_strdup("user");
            g_ptr_array_add(d->roots, r);
        }
    }
    load_persisted_app_roots(d);
}

gboolean
index_daemon_add_root(KajoIndexDaemon *d, const char *raw_path, const char *source, GError **err)
{
    g_autofree char *path = index_expand_path(raw_path);
    if (!path || !*path) {
        g_set_error_literal(err, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Empty root path");
        return FALSE;
    }

    const char *src = (source && *source) ? source : "user";
    for (guint i = 0; i < d->roots->len; i++) {
        KajoIndexRoot *r = g_ptr_array_index(d->roots, i);
        if (g_strcmp0(r->path, path) == 0) {
            if (g_strcmp0(r->source, src) != 0 && g_strcmp0(src, "user") != 0) {
                g_free(r->source);
                r->source = g_strdup(src);
                kajo_search_db_ensure_root(d->db, path, src, &r->root_id, NULL);
            }
            return TRUE;
        }
    }

    KajoIndexRoot *r = g_new0(KajoIndexRoot, 1);
    r->path = g_strdup(path);
    r->source = g_strdup(src);
    if (!kajo_search_db_ensure_root(d->db, r->path, r->source, &r->root_id, err)) {
        index_root_free(r);
        return FALSE;
    }
    g_ptr_array_add(d->roots, r);
    index_daemon_enqueue_reconcile_root(d, r);
    return TRUE;
}

gboolean
index_daemon_remove_root(KajoIndexDaemon *d, const char *raw_path, GError **err)
{
    g_autofree char *path = index_expand_path(raw_path);
    if (!path || !*path) {
        g_set_error_literal(err, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Empty root path");
        return FALSE;
    }
    remove_watches_under_prefix(d, path);
    if (d->walk_queue) {
        GList *l = d->walk_queue->head;
        while (l) {
            GList *next = l->next;
            WalkJob *j = l->data;
            if (j && g_strcmp0(j->root_path, path) == 0) {
                g_queue_delete_link(d->walk_queue, l);
                walk_job_free(j);
            }
            l = next;
        }
    }
    for (guint i = 0; i < d->roots->len; i++) {
        KajoIndexRoot *r = g_ptr_array_index(d->roots, i);
        if (g_strcmp0(r->path, path) == 0) {
            g_ptr_array_remove_index(d->roots, i);
            break;
        }
    }
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(d->db, "DELETE FROM roots WHERE path = ?1;", -1, &stmt, NULL) != SQLITE_OK) {
        g_set_error_literal(err, G_IO_ERROR, G_IO_ERROR_FAILED, sqlite3_errmsg(d->db));
        return FALSE;
    }
    sqlite3_bind_text(stmt, 1, path, -1, SQLITE_TRANSIENT);
    sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return TRUE;
}

static gboolean
on_flush_pending_timeout(gpointer user_data)
{
    KajoIndexDaemon *d = user_data;
    d->flush_timer_id = 0;

    if (g_hash_table_size(d->pending_paths) == 0)
        return G_SOURCE_REMOVE;

    sqlite3_exec(d->db, "BEGIN IMMEDIATE;", NULL, NULL, NULL);

    GHashTableIter iter;
    gpointer k, v;
    g_hash_table_iter_init(&iter, d->pending_paths);
    while (g_hash_table_iter_next(&iter, &k, &v)) {
        const char *full = k;
        gint64 rid = *(const gint64 *)v;
        KajoIndexRoot *root = find_root_by_id(d, rid);
        if (!root)
            root = find_root_for_path(d, full);
        if (!root)
            continue;

        struct stat st;
        if (lstat(full, &st) != 0) {
            remove_watches_under_prefix(d, full);
            kajo_search_db_delete_prefix(d->db, full, NULL);
            continue;
        }
        if (S_ISLNK(st.st_mode))
            continue;

        gboolean is_dir = S_ISDIR(st.st_mode);
        gboolean is_reg = S_ISREG(st.st_mode);
        if (!is_dir && !is_reg)
            continue;

        g_autofree char *name = g_path_get_basename(full);
        g_autofree char *dir_path = g_path_get_dirname(full);
        const char *rel = full;
        gsize rlen = strlen(root->path);
        if (g_str_has_prefix(full, root->path)) {
            rel = full + rlen;
            while (*rel == '/') rel++;
        }
        g_autoptr(GPtrArray) local_ig = index_load_dir_ignore_patterns(dir_path);
        if (index_should_ignore(d, name, rel, is_dir, local_ig))
            continue;

        gint64 mtime_ns = stat_mtime_ns(&st);
        gint64 size     = is_dir ? 0 : (gint64)st.st_size;
        gint64 inode    = (gint64)st.st_ino;
        g_autofree char *ext = is_dir ? g_strdup("") : index_extract_ext(name);

        kajo_search_db_upsert_file(d->db, root->root_id, full, dir_path,
                                   name, ext, size, mtime_ns, inode, is_dir, NULL, NULL);

        if (is_dir && !g_hash_table_contains(d->dir_to_wd, full)) {
            enqueue_walk_start_dir(d, root->root_id, root->path, full, FALSE);
        }
    }

    sqlite3_exec(d->db, "COMMIT;", NULL, NULL, NULL);
    g_hash_table_remove_all(d->pending_paths);
    return G_SOURCE_REMOVE;
}

static void
queue_pending_path(KajoIndexDaemon *d, const char *full, gint64 root_id)
{
    g_hash_table_replace(d->pending_paths, g_strdup(full), g_memdup2(&root_id, sizeof(root_id)));
    if (d->flush_timer_id == 0)
        d->flush_timer_id = g_timeout_add(400, on_flush_pending_timeout, d);
}

static gboolean
on_inotify_fd_ready(gint fd, GIOCondition cond G_GNUC_UNUSED, gpointer user_data)
{
    KajoIndexDaemon *d = user_data;
    alignas(struct inotify_event) char buf[16384];

    for (;;) {
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n <= 0) {
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                break;
            break;
        }

        const char *ptr = buf;
        while (ptr < buf + n) {
            const struct inotify_event *ev = (const struct inotify_event *)ptr;
            ptr += sizeof(struct inotify_event) + ev->len;

            const char *dir = g_hash_table_lookup(d->wd_to_dir, GINT_TO_POINTER(ev->wd));
            if (!dir)
                continue;

            gint64 *rid_p = g_hash_table_lookup(d->dir_to_root, dir);
            gint64 root_id = rid_p ? *rid_p : 0;

            if (ev->mask & (IN_IGNORED | IN_DELETE_SELF | IN_MOVE_SELF)) {
                g_autofree char *dir_copy = g_strdup(dir);
                queue_pending_path(d, dir_copy, root_id);
                continue;
            }

            if (ev->len > 0 && ev->name[0] != '\0') {
                g_autofree char *full = g_build_filename(dir, ev->name, NULL);
                queue_pending_path(d, full, root_id);
            }
        }
    }
    return G_SOURCE_CONTINUE;
}

gboolean
index_watcher_init(KajoIndexDaemon *d, GError **err)
{
    d->inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (d->inotify_fd < 0) {
        g_set_error(err, G_IO_ERROR, g_io_error_from_errno(errno),
                    "inotify_init1 failed: %s", g_strerror(errno));
        return FALSE;
    }

    d->wd_to_dir     = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_free);
    d->dir_to_wd     = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    d->dir_to_root   = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    d->pending_paths = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    d->walk_queue    = g_queue_new();

    if (d->effective_max_watches <= 0) {
        d->max_watches_cfg = 131072;
        d->effective_max_watches = compute_effective_watch_limit(131072);
    }

    d->inotify_src_id = g_unix_fd_add(d->inotify_fd, G_IO_IN, on_inotify_fd_ready, d);
    return TRUE;
}

void
index_watcher_shutdown(KajoIndexDaemon *d)
{
    if (!d)
        return;
    g_clear_handle_id(&d->walk_idle_id, g_source_remove);
    if (d->walk_queue) {
        g_queue_free_full(d->walk_queue, (GDestroyNotify)walk_job_free);
        d->walk_queue = NULL;
    }
    g_clear_handle_id(&d->flush_timer_id, g_source_remove);
    g_clear_handle_id(&d->inotify_src_id, g_source_remove);
    if (d->inotify_fd >= 0) {
        close(d->inotify_fd);
        d->inotify_fd = -1;
    }
    g_clear_pointer(&d->wd_to_dir, g_hash_table_unref);
    g_clear_pointer(&d->dir_to_wd, g_hash_table_unref);
    g_clear_pointer(&d->dir_to_root, g_hash_table_unref);
    g_clear_pointer(&d->pending_paths, g_hash_table_unref);
}
