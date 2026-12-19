#include "ide_strip_graph_private.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ═══════════════════════════ Entry Lifecycle ═══════════════════════════ */

void
ide_strip_graph_entry_free(gpointer data)
{
  IdeStripGraphEntry *e = data;
  if (e == NULL) {
    return;
  }
  g_free(e->name);
  g_free(e->file_path);
  g_free(e->rel_path);
  g_free(e->peek_code);
  g_free(e);
}

void
ide_strip_graph_sym_def_free(gpointer data)
{
  SymDef *d = data;
  if (d == NULL) {
    return;
  }
  g_free(d->name);
  g_free(d->file_path);
  g_free(d->rel_path);
  g_free(d);
}

static void
file_entry_clear(gpointer data)
{
  FileEntry *fe = data;
  if (fe == NULL) {
    return;
  }
  g_free(fe->file_path);
  g_free(fe->rel_path);
  g_clear_pointer(&fe->defs, g_ptr_array_unref);
}

static FileEntry *
file_entry_ref(FileEntry *fe)
{
  return fe != NULL ? g_atomic_rc_box_acquire(fe) : NULL;
}

static void
file_entry_unref(gpointer data)
{
  if (data != NULL) {
    g_atomic_rc_box_release_full(data, file_entry_clear);
  }
}

static void
ptr_array_unref_cb(gpointer data)
{
  if (data != NULL) {
    g_ptr_array_unref(data);
  }
}

static void
snapshot_clear(gpointer data)
{
  StripIndexSnapshot *snap = data;
  if (snap == NULL) {
    return;
  }
  g_clear_pointer(&snap->by_name, g_hash_table_destroy);
  g_clear_pointer(&snap->files, g_hash_table_destroy);
  g_free(snap->workspace_root);
}

static StripIndexSnapshot *
snapshot_new(const char *workspace_root)
{
  StripIndexSnapshot *snap = g_atomic_rc_box_new0(StripIndexSnapshot);
  snap->workspace_root = g_strdup(workspace_root);
  snap->files = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, file_entry_unref);
  snap->by_name = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, ptr_array_unref_cb);
  return snap;
}

static StripIndexSnapshot *
snapshot_ref(StripIndexSnapshot *snap)
{
  return snap != NULL ? g_atomic_rc_box_acquire(snap) : NULL;
}

static void
snapshot_unref(gpointer data)
{
  if (data != NULL) {
    g_atomic_rc_box_release_full(data, snapshot_clear);
  }
}

static void
snapshot_add_file_entry(StripIndexSnapshot *snap, FileEntry *fe)
{
  if (snap == NULL || fe == NULL) {
    return;
  }
  for (guint i = 0; i < fe->defs->len; i++) {
    SymDef *d = g_ptr_array_index(fe->defs, i);
    GPtrArray *bucket = g_hash_table_lookup(snap->by_name, d->name);
    if (bucket == NULL) {
      bucket = g_ptr_array_new();
      g_hash_table_insert(snap->by_name, g_strdup(d->name), bucket);
    }
    g_ptr_array_add(bucket, d);
  }
  g_hash_table_insert(snap->files, g_strdup(fe->file_path), fe);
}

/* ═══════════════════════════ Path & Workspace Filter ═══════════════════════════ */

char *
ide_strip_graph_canonicalize_dir(const char *path)
{
  if (path == NULL || path[0] == '\0') {
    return NULL;
  }
  char *canon = g_canonicalize_filename(path, NULL);
  if (canon == NULL) {
    return NULL;
  }
  gsize n = strlen(canon);
  while (n > 1 && canon[n - 1] == '/') {
    canon[--n] = '\0';
  }
  return canon;
}

static gboolean
is_excluded_dir_name(const char *seg, gsize len)
{
  static const char *const kExcluded[] = {
    ".git", "builddir", "build", "node_modules", "target", "subprojects", NULL
  };
  for (gsize i = 0; kExcluded[i] != NULL; i++) {
    if (strlen(kExcluded[i]) == len && strncmp(seg, kExcluded[i], len) == 0) {
      return TRUE;
    }
  }
  return FALSE;
}

static gboolean
rel_has_excluded_segment(const char *rel)
{
  if (rel == NULL || rel[0] == '\0') {
    return FALSE;
  }
  const char *p = rel;
  while (*p != '\0') {
    while (*p == '/') {
      p++;
    }
    if (*p == '\0') {
      break;
    }
    const char *seg = p;
    while (*p != '\0' && *p != '/') {
      p++;
    }
    if (is_excluded_dir_name(seg, (gsize)(p - seg))) {
      return TRUE;
    }
  }
  return FALSE;
}

gboolean
ide_strip_path_in_workspace(const char *path, const char *workspace_root)
{
  if (path == NULL || path[0] == '\0' ||
      workspace_root == NULL || workspace_root[0] == '\0') {
    return FALSE;
  }

  g_autofree char *decoded = NULL;
  const char *raw_path = path;
  if (g_str_has_prefix(path, "file://")) {
    decoded = g_filename_from_uri(path, NULL, NULL);
    if (decoded == NULL || decoded[0] == '\0') {
      return FALSE;
    }
    raw_path = decoded;
  } else if (strstr(path, "://") != NULL ||
             g_str_has_prefix(path, "jdt:") ||
             g_str_has_prefix(path, "jar:")) {
    return FALSE;
  }

  g_autofree char *canon_root = ide_strip_graph_canonicalize_dir(workspace_root);
  if (canon_root == NULL) {
    return FALSE;
  }

  g_autofree char *canon_path = g_canonicalize_filename(raw_path, canon_root);
  if (canon_path == NULL) {
    return FALSE;
  }
  gsize plen = strlen(canon_path);
  while (plen > 1 && canon_path[plen - 1] == '/') {
    canon_path[--plen] = '\0';
  }

  gsize rlen = strlen(canon_root);
  const char *rel = NULL;
  if (rlen == 1 && canon_root[0] == '/') {
    if (canon_path[0] != '/') {
      return FALSE;
    }
    rel = canon_path + 1;
  } else {
    if (plen < rlen || strncmp(canon_path, canon_root, rlen) != 0) {
      return FALSE;
    }
    if (canon_path[rlen] != '\0' && canon_path[rlen] != '/') {
      return FALSE;
    }
    rel = canon_path + rlen;
  }

  if (rel_has_excluded_segment(rel)) {
    return FALSE;
  }
  return TRUE;
}

static char *
make_rel_path(const char *canon_path, const char *canon_root)
{
  if (canon_path == NULL) {
    return g_strdup("");
  }
  if (canon_root == NULL || canon_root[0] == '\0') {
    return g_path_get_basename(canon_path);
  }
  gsize rlen = strlen(canon_root);
  if (rlen == 1 && canon_root[0] == '/') {
    return g_strdup(canon_path[0] == '/' ? canon_path + 1 : canon_path);
  }
  if (strncmp(canon_path, canon_root, rlen) == 0 && canon_path[rlen] == '/') {
    return g_strdup(canon_path + rlen + 1);
  }
  return g_path_get_basename(canon_path);
}

static gboolean
is_supported_source_file(const char *name)
{
  if (name == NULL) {
    return FALSE;
  }
  static const char *const kExts[] = {
    ".c", ".h", ".cpp", ".cc", ".cxx", ".hpp", ".hh",
    ".go", ".rs", ".java", ".js", ".jsx", ".mjs",
    ".ts", ".tsx", ".py", ".lua", ".s", ".S", ".asm", NULL
  };
  for (gsize i = 0; kExts[i] != NULL; i++) {
    if (g_str_has_suffix(name, kExts[i])) {
      return TRUE;
    }
  }
  return FALSE;
}

static gboolean
is_header_file(const char *path)
{
  if (path == NULL) {
    return FALSE;
  }
  return g_str_has_suffix(path, ".h") || g_str_has_suffix(path, ".hpp") ||
         g_str_has_suffix(path, ".hh");
}

/* ═══════════════════════════ Line Index Helpers ═══════════════════════════ */

void
ide_strip_graph_line_index_init(LineIndex *li, const char *text, gsize len)
{
  li->starts = g_array_new(FALSE, FALSE, sizeof(gsize));
  li->len = len;
  gsize zero = 0;
  g_array_append_val(li->starts, zero);
  for (gsize i = 0; i < len; i++) {
    if (text[i] == '\n' && i + 1 <= len) {
      gsize next = i + 1;
      if (next < len) {
        g_array_append_val(li->starts, next);
      }
    }
  }
}

void
ide_strip_graph_line_index_clear(LineIndex *li)
{
  g_clear_pointer(&li->starts, g_array_unref);
  li->len = 0;
}

guint
ide_strip_graph_line_index_count(const LineIndex *li)
{
  return (li != NULL && li->starts != NULL && li->starts->len > 0) ? li->starts->len : 1u;
}

guint
ide_strip_graph_line_index_line_for_byte(const LineIndex *li, gsize byte)
{
  if (li == NULL || li->starts == NULL || li->starts->len == 0) {
    return 1;
  }
  guint lo = 0;
  guint hi = li->starts->len - 1;
  while (lo < hi) {
    guint mid = lo + (hi - lo + 1) / 2;
    gsize off = g_array_index(li->starts, gsize, mid);
    if (off <= byte) {
      lo = mid;
    } else {
      hi = mid - 1;
    }
  }
  return lo + 1;
}

gsize
ide_strip_graph_line_index_byte_for_line(const LineIndex *li, guint line_1based)
{
  if (li == NULL || li->starts == NULL || li->starts->len == 0) {
    return 0;
  }
  if (line_1based <= 1) {
    return 0;
  }
  guint idx = MIN(line_1based - 1, li->starts->len - 1);
  return g_array_index(li->starts, gsize, idx);
}

gsize
ide_strip_graph_line_index_end_byte_for_line(const LineIndex *li, guint line_1based)
{
  if (li == NULL || li->starts == NULL || li->starts->len == 0) {
    return 0;
  }
  if (line_1based == 0 || line_1based >= li->starts->len) {
    return li->len;
  }
  return g_array_index(li->starts, gsize, line_1based);
}

static void
file_lru_entry_free(StripFileLruEntry *e)
{
  if (e == NULL) {
    return;
  }
  ide_strip_graph_line_index_clear(&e->data.lines);
  g_free(e->data.text);
  g_free(e->file_path);
  g_free(e);
}

void
ide_strip_graph_file_cache_init(StripFileLruCache *cache, guint max_entries)
{
  if (cache == NULL) {
    return;
  }
  cache->map = g_hash_table_new(g_str_hash, g_str_equal);
  g_queue_init(&cache->lru);
  cache->max_entries = max_entries > 0 ? max_entries : STRIP_FILE_CACHE_MAX;
  cache->peak_entries = 0;
  cache->evictions = 0;
}

void
ide_strip_graph_file_cache_clear(StripFileLruCache *cache)
{
  if (cache == NULL) {
    return;
  }
  g_clear_pointer(&cache->map, g_hash_table_destroy);
  while (!g_queue_is_empty(&cache->lru)) {
    StripFileLruEntry *e = g_queue_pop_head(&cache->lru);
    if (e != NULL) {
      e->lru_link = NULL;
      file_lru_entry_free(e);
    }
  }
}

const CachedFileText *
ide_strip_graph_file_cache_get(StripFileLruCache *cache, const char *file_path,
                               const char *override_path, const char *override_text,
                               gsize override_len)
{
  if (cache == NULL || cache->map == NULL || file_path == NULL) {
    return NULL;
  }
  StripFileLruEntry *e = g_hash_table_lookup(cache->map, file_path);
  if (e != NULL) {
    if (e->lru_link != NULL) {
      g_queue_unlink(&cache->lru, e->lru_link);
      g_queue_push_head_link(&cache->lru, e->lru_link);
    }
    return &e->data;
  }

  e = g_new0(StripFileLruEntry, 1);
  if (override_path != NULL && override_text != NULL && strcmp(file_path, override_path) == 0) {
    e->data.text = g_strndup(override_text, override_len);
    e->data.len = override_len;
  } else {
    gsize len = 0;
    char *contents = NULL;
    if (!g_file_get_contents(file_path, &contents, &len, NULL)) {
      g_free(e);
      return NULL;
    }
    e->data.text = contents;
    e->data.len = len;
  }
  e->file_path = g_strdup(file_path);
  ide_strip_graph_line_index_init(&e->data.lines, e->data.text, e->data.len);

  g_queue_push_head(&cache->lru, e);
  e->lru_link = cache->lru.head;
  g_hash_table_insert(cache->map, e->file_path, e);

  while (cache->lru.length > cache->max_entries) {
    StripFileLruEntry *victim = g_queue_pop_tail(&cache->lru);
    if (victim == NULL) {
      break;
    }
    victim->lru_link = NULL;
    g_hash_table_remove(cache->map, victim->file_path);
    file_lru_entry_free(victim);
    cache->evictions++;
  }
  if (cache->lru.length > cache->peak_entries) {
    cache->peak_entries = cache->lru.length;
  }
  return &e->data;
}

/* ═══════════════════════════ Peek Reader ═══════════════════════════ */

static void
trim_trailing_blank_lines(GString *out)
{
  while (out->len > 0) {
    if (out->str[out->len - 1] == '\n') {
      g_string_truncate(out, out->len - 1);
      continue;
    }
    gsize line_start = out->len;
    while (line_start > 0 && out->str[line_start - 1] != '\n') {
      line_start--;
    }
    gboolean blank = TRUE;
    for (gsize k = line_start; k < out->len; k++) {
      if (out->str[k] != ' ' && out->str[k] != '\t') {
        blank = FALSE;
        break;
      }
    }
    if (blank) {
      g_string_truncate(out, line_start);
    } else {
      break;
    }
  }
}

char *
ide_strip_graph_slice_peek(const char *text, gsize len, const LineIndex *li,
                           guint start_line, guint max_lines)
{
  if (text == NULL || max_lines == 0) {
    return g_strdup("");
  }
  if (start_line == 0) {
    start_line = 1;
  }
  guint total = ide_strip_graph_line_index_count(li);
  if (start_line > total) {
    return g_strdup("");
  }
  guint end_line = MIN(total, start_line + max_lines - 1);
  gsize s = ide_strip_graph_line_index_byte_for_line(li, start_line);
  gsize e = ide_strip_graph_line_index_end_byte_for_line(li, end_line);
  if (e < s || s > len) {
    return g_strdup("");
  }
  e = MIN(e, len);

  GString *out = g_string_new(NULL);
  for (gsize i = s; i < e; i++) {
    if (text[i] != '\r') {
      g_string_append_c(out, text[i]);
    }
  }
  trim_trailing_blank_lines(out);
  return g_string_free(out, FALSE);
}

char *
ide_strip_graph_read_peek(const char *file_path,
                          guint       start_line,
                          guint       max_lines,
                          const char *override_text)
{
  if (max_lines == 0) {
    return g_strdup("");
  }
  if (start_line == 0) {
    start_line = 1;
  }

  if (override_text != NULL) {
    LineIndex li;
    gsize len = strlen(override_text);
    ide_strip_graph_line_index_init(&li, override_text, len);
    char *res = ide_strip_graph_slice_peek(override_text, len, &li, start_line, max_lines);
    ide_strip_graph_line_index_clear(&li);
    return res;
  }

  if (file_path == NULL || file_path[0] == '\0') {
    return NULL;
  }
  FILE *fp = fopen(file_path, "r");
  if (fp == NULL) {
    return NULL;
  }

  GString *out = g_string_new(NULL);
  guint cur_line = 1;
  guint end_line = start_line + max_lines - 1;
  char chunk[512];
  while (fgets(chunk, sizeof(chunk), fp) != NULL) {
    gsize n = strlen(chunk);
    gboolean has_nl = (n > 0 && chunk[n - 1] == '\n');
    if (cur_line >= start_line && cur_line <= end_line) {
      for (gsize i = 0; i < n; i++) {
        if (chunk[i] != '\r') {
          g_string_append_c(out, chunk[i]);
        }
      }
    }
    if (has_nl) {
      if (cur_line >= end_line) {
        break;
      }
      cur_line++;
    }
  }
  fclose(fp);

  trim_trailing_blank_lines(out);
  return g_string_free(out, FALSE);
}

/* ═══════════════════════════ Workspace Index Lifecycle ═══════════════════════════ */

typedef struct {
  IdeStripGraphIndexCb cb;
  gpointer             user_data;
  GDestroyNotify       user_data_free;
} IndexWaiter;

static void
index_waiter_free(gpointer data)
{
  IndexWaiter *w = data;
  if (w == NULL) {
    return;
  }
  if (w->user_data_free != NULL) {
    w->user_data_free(w->user_data);
  }
  g_free(w);
}

static void
notify_and_clear_index_waiters(IdeStripGraph *g, gboolean cancelled)
{
  if (g == NULL || g->index_waiters == NULL || g->index_waiters->len == 0) {
    return;
  }
  GPtrArray *waiters = g->index_waiters;
  g->index_waiters = g_ptr_array_new_with_free_func(index_waiter_free);
  for (guint i = 0; i < waiters->len; i++) {
    IndexWaiter *w = g_ptr_array_index(waiters, i);
    if (w != NULL && w->cb != NULL) {
      w->cb(g, cancelled, w->user_data);
    }
  }
  g_ptr_array_unref(waiters);
}

static void
reset_cached_child_counts(const StripIndexSnapshot *snap)
{
  if (snap == NULL || snap->files == NULL) {
    return;
  }
  GHashTableIter it;
  gpointer k, v;
  g_hash_table_iter_init(&it, snap->files);
  while (g_hash_table_iter_next(&it, &k, &v)) {
    FileEntry *fe = v;
    for (guint i = 0; i < fe->defs->len; i++) {
      SymDef *d = g_ptr_array_index(fe->defs, i);
      g_atomic_int_set(&d->cached_child_count, -1);
    }
  }
}

static FileEntry *
build_file_entry(const char *workspace_root, const char *canon_path, GCancellable *cancellable)
{
  if (workspace_root == NULL || canon_path == NULL ||
      g_cancellable_is_cancelled(cancellable) ||
      !ide_strip_path_in_workspace(canon_path, workspace_root)) {
    return NULL;
  }
  if (!is_supported_source_file(canon_path)) {
    return NULL;
  }

  g_autoptr(GFile) gf = g_file_new_for_path(canon_path);
  g_autoptr(GFileInfo) info = g_file_query_info(gf, G_FILE_ATTRIBUTE_STANDARD_SIZE ","
                                                    G_FILE_ATTRIBUTE_STANDARD_TYPE,
                                                G_FILE_QUERY_INFO_NONE, cancellable, NULL);
  if (info == NULL || g_file_info_get_file_type(info) != G_FILE_TYPE_REGULAR) {
    return NULL;
  }
  if ((guint64)g_file_info_get_size(info) > STRIP_MAX_FILE_BYTES) {
    return NULL;
  }

  g_autofree char *contents = NULL;
  gsize len = 0;
  if (g_cancellable_is_cancelled(cancellable) ||
      !g_file_get_contents(canon_path, &contents, &len, NULL)) {
    return NULL;
  }

  LineIndex li;
  ide_strip_graph_line_index_init(&li, contents, len);

  FileEntry *fe = g_atomic_rc_box_new0(FileEntry);
  fe->file_path = g_strdup(canon_path);
  fe->rel_path = make_rel_path(canon_path, workspace_root);
  fe->line_count = ide_strip_graph_line_index_count(&li);
  fe->defs = ide_strip_graph_extract_file_defs(fe->file_path, fe->rel_path, contents, len, &li);
  ide_strip_graph_line_index_clear(&li);
  return fe;
}

static void
index_single_file(StripIndexSnapshot *snap, const char *canon_path, GCancellable *cancellable)
{
  if (snap == NULL) {
    return;
  }
  FileEntry *fe = build_file_entry(snap->workspace_root, canon_path, cancellable);
  if (fe != NULL) {
    snapshot_add_file_entry(snap, fe);
  }
}

static void
scan_dir_recursive(StripIndexSnapshot *snap,
                   const char         *dir_path,
                   guint              *file_budget,
                   GCancellable       *cancellable)
{
  if (*file_budget >= STRIP_MAX_FILES || g_cancellable_is_cancelled(cancellable)) {
    return;
  }
  GDir *dir = g_dir_open(dir_path, 0, NULL);
  if (dir == NULL) {
    return;
  }
  const char *name = NULL;
  while (*file_budget < STRIP_MAX_FILES &&
         !g_cancellable_is_cancelled(cancellable) &&
         (name = g_dir_read_name(dir)) != NULL) {
    if (name[0] == '.') {
      continue; /* skip hidden files & directories (.git, .cache, ...) */
    }
    if (is_excluded_dir_name(name, strlen(name))) {
      continue;
    }
    g_autofree char *full = g_build_filename(dir_path, name, NULL);
    if (g_file_test(full, G_FILE_TEST_IS_SYMLINK)) {
      continue; /* avoid symlink loops */
    }
    if (g_file_test(full, G_FILE_TEST_IS_DIR)) {
      scan_dir_recursive(snap, full, file_budget, cancellable);
    } else if (g_file_test(full, G_FILE_TEST_IS_REGULAR) && is_supported_source_file(name)) {
      g_autofree char *canon = ide_strip_graph_canonicalize_dir(full);
      if (canon != NULL && !g_hash_table_contains(snap->files, canon)) {
        index_single_file(snap, canon, cancellable);
        (*file_budget)++;
      }
    }
  }
  g_dir_close(dir);
}

static StripIndexSnapshot *
snapshot_scan_workspace(const char *workspace_root, GCancellable *cancellable)
{
  StripIndexSnapshot *snap = snapshot_new(workspace_root);
  guint budget = 0;
  scan_dir_recursive(snap, workspace_root, &budget, cancellable);
  return snap;
}

typedef struct {
  KajoAliveToken *alive;
  guint64         gen;
} IndexTaskCtx;

static void
index_task_ctx_free(IndexTaskCtx *ctx)
{
  if (ctx == NULL) {
    return;
  }
  g_clear_pointer(&ctx->alive, kajo_alive_token_unref);
  g_free(ctx);
}

static void
index_task_thread_func(GTask        *task,
                       gpointer      source_object G_GNUC_UNUSED,
                       gpointer      task_data,
                       GCancellable *cancellable)
{
  const char *workspace_root = task_data;
  if (g_task_return_error_if_cancelled(task)) {
    return;
  }
  StripIndexSnapshot *snap = snapshot_scan_workspace(workspace_root, cancellable);
  if (g_cancellable_is_cancelled(cancellable)) {
    snapshot_unref(snap);
    g_task_return_error_if_cancelled(task);
    return;
  }
  g_task_return_pointer(task, snap, snapshot_unref);
}

static void
on_index_task_done(GObject      *source_object G_GNUC_UNUSED,
                   GAsyncResult *res,
                   gpointer      user_data)
{
  IndexTaskCtx *ctx = user_data;
  IdeStripGraph *g = ctx != NULL ? kajo_alive_token_get(ctx->alive) : NULL;
  guint64 gen = ctx != NULL ? ctx->gen : 0;
  index_task_ctx_free(ctx);

  g_autoptr(GError) err = NULL;
  StripIndexSnapshot *snap = g_task_propagate_pointer(G_TASK(res), &err);

  if (g == NULL) {
    snapshot_unref(snap);
    return;
  }
  if (gen != g->index_gen) {
    snapshot_unref(snap);
    return;
  }

  g->indexing = FALSE;
  gboolean cancelled = (snap == NULL || g_cancellable_is_cancelled(g->index_cancel));
  if (!cancelled) {
    g_clear_pointer(&g->snapshot, snapshot_unref);
    g->snapshot = snap;
    g->indexed = TRUE;
  } else {
    snapshot_unref(snap);
  }
  notify_and_clear_index_waiters(g, cancelled);
}

IdeStripGraph *
ide_strip_graph_new(const char *workspace_root)
{
  IdeStripGraph *g = g_new0(IdeStripGraph, 1);
  g->workspace_root = ide_strip_graph_canonicalize_dir(workspace_root ? workspace_root : ".");
  g->snapshot = snapshot_new(g->workspace_root);
  g->alive = kajo_alive_token_new(g);
  g->index_waiters = g_ptr_array_new_with_free_func(index_waiter_free);
  return g;
}

void
ide_strip_graph_cancel_async(IdeStripGraph *g)
{
  if (g == NULL) {
    return;
  }
  g->index_gen++;
  g->impact_gen++;
  g->indexing = FALSE;
  if (g->index_cancel != NULL) {
    g_cancellable_cancel(g->index_cancel);
    g_clear_object(&g->index_cancel);
  }
  if (g->impact_cancel != NULL) {
    g_cancellable_cancel(g->impact_cancel);
    g_clear_object(&g->impact_cancel);
  }
  notify_and_clear_index_waiters(g, TRUE);
}

void
ide_strip_graph_free(IdeStripGraph *g)
{
  if (g == NULL) {
    return;
  }
  kajo_alive_token_invalidate(g->alive);
  if (g->index_cancel != NULL) {
    g_cancellable_cancel(g->index_cancel);
    g_clear_object(&g->index_cancel);
  }
  if (g->impact_cancel != NULL) {
    g_cancellable_cancel(g->impact_cancel);
    g_clear_object(&g->impact_cancel);
  }
  g_clear_pointer(&g->index_waiters, g_ptr_array_unref);
  g_clear_pointer(&g->snapshot, snapshot_unref);
  g_free(g->workspace_root);
  g_clear_pointer(&g->alive, kajo_alive_token_unref);
  g_free(g);
}

void
ide_strip_graph_set_workspace_root(IdeStripGraph *g, const char *workspace_root)
{
  g_return_if_fail(g != NULL);
  char *next = ide_strip_graph_canonicalize_dir(workspace_root ? workspace_root : ".");
  if (g_strcmp0(g->workspace_root, next) == 0) {
    g_free(next);
    return;
  }
  ide_strip_graph_cancel_async(g);
  g_free(g->workspace_root);
  g->workspace_root = next;
  g_clear_pointer(&g->snapshot, snapshot_unref);
  g->snapshot = snapshot_new(g->workspace_root);
  g->indexed = FALSE;
}

const char *
ide_strip_graph_get_workspace_root(const IdeStripGraph *g)
{
  return g != NULL ? g->workspace_root : NULL;
}

void
ide_strip_graph_ensure_indexed(IdeStripGraph *g)
{
  if (g == NULL || g->indexed || g->workspace_root == NULL) {
    return;
  }
  if (g->indexing) {
    g->index_gen++;
    g->indexing = FALSE;
    if (g->index_cancel != NULL) {
      g_cancellable_cancel(g->index_cancel);
      g_clear_object(&g->index_cancel);
    }
  }
  StripIndexSnapshot *snap = snapshot_scan_workspace(g->workspace_root, NULL);
  g_clear_pointer(&g->snapshot, snapshot_unref);
  g->snapshot = snap;
  g->indexed = TRUE;
  notify_and_clear_index_waiters(g, FALSE);
}

gboolean
ide_strip_graph_is_indexed(const IdeStripGraph *g)
{
  return g != NULL && g->indexed;
}

gboolean
ide_strip_graph_is_indexing(const IdeStripGraph *g)
{
  return g != NULL && g->indexing;
}

void
ide_strip_graph_index_async(IdeStripGraph       *g,
                            IdeStripGraphIndexCb cb,
                            gpointer             user_data,
                            GDestroyNotify       user_data_free)
{
  if (g == NULL || g->workspace_root == NULL) {
    if (user_data_free != NULL) {
      user_data_free(user_data);
    }
    return;
  }
  if (g->indexed) {
    if (cb != NULL) {
      cb(g, FALSE, user_data);
    }
    if (user_data_free != NULL) {
      user_data_free(user_data);
    }
    return;
  }

  if (cb != NULL || user_data_free != NULL) {
    IndexWaiter *w = g_new0(IndexWaiter, 1);
    w->cb = cb;
    w->user_data = user_data;
    w->user_data_free = user_data_free;
    g_ptr_array_add(g->index_waiters, w);
  }
  if (g->indexing) {
    return;
  }

  if (g->index_cancel != NULL) {
    g_cancellable_cancel(g->index_cancel);
    g_clear_object(&g->index_cancel);
  }
  g->index_cancel = g_cancellable_new();
  g->index_gen++;
  g->indexing = TRUE;

  IndexTaskCtx *ctx = g_new0(IndexTaskCtx, 1);
  ctx->alive = kajo_alive_token_ref(g->alive);
  ctx->gen = g->index_gen;

  g_autoptr(GTask) task = g_task_new(NULL, g->index_cancel, on_index_task_done, ctx);
  g_task_set_task_data(task, g_strdup(g->workspace_root), g_free);
  g_task_run_in_thread(task, index_task_thread_func);
}

void
ide_strip_graph_invalidate_file(IdeStripGraph *g, const char *file_path)
{
  if (g == NULL || file_path == NULL || !g->indexed || g->snapshot == NULL) {
    return;
  }
  g_autofree char *canon = ide_strip_graph_canonicalize_dir(file_path);
  if (canon == NULL) {
    return;
  }

  /* Build a fresh immutable snapshot sharing unchanged FileEntry refs so any
   * in-flight background IMPACT worker holding the previous snapshot stays
   * completely race-free. */
  StripIndexSnapshot *next = snapshot_new(g->workspace_root);
  GHashTableIter it;
  gpointer k, v;
  g_hash_table_iter_init(&it, g->snapshot->files);
  while (g_hash_table_iter_next(&it, &k, &v)) {
    const char *path = k;
    FileEntry *fe = v;
    if (strcmp(path, canon) == 0) {
      continue;
    }
    snapshot_add_file_entry(next, file_entry_ref(fe));
  }

  if (g_file_test(canon, G_FILE_TEST_IS_REGULAR)) {
    index_single_file(next, canon, NULL);
  }
  reset_cached_child_counts(next);
  g_clear_pointer(&g->snapshot, snapshot_unref);
  g->snapshot = next;
}

guint
ide_strip_graph_file_count(const IdeStripGraph *g)
{
  return (g != NULL && g->snapshot != NULL && g->snapshot->files != NULL)
             ? g_hash_table_size(g->snapshot->files)
             : 0u;
}

guint
ide_strip_graph_symbol_count(const IdeStripGraph *g)
{
  if (g == NULL || g->snapshot == NULL || g->snapshot->files == NULL) {
    return 0u;
  }
  guint total = 0;
  GHashTableIter it;
  gpointer k, v;
  g_hash_table_iter_init(&it, g->snapshot->files);
  while (g_hash_table_iter_next(&it, &k, &v)) {
    FileEntry *fe = v;
    total += fe->defs->len;
  }
  return total;
}

SymDef *
ide_strip_graph_snapshot_resolve_symbol(const StripIndexSnapshot *snap,
                                        const char               *name,
                                        const char               *prefer_file,
                                        gboolean                  want_type)
{
  if (snap == NULL || snap->by_name == NULL || name == NULL || name[0] == '\0') {
    return NULL;
  }
  GPtrArray *bucket = g_hash_table_lookup(snap->by_name, name);
  if (bucket == NULL || bucket->len == 0) {
    return NULL;
  }

  SymDef *best = NULL;
  int best_score = -1;
  for (guint i = 0; i < bucket->len; i++) {
    SymDef *d = g_ptr_array_index(bucket, i);
    if (!ide_strip_path_in_workspace(d->file_path, snap->workspace_root)) {
      continue;
    }
    int score = 0;
    if (want_type) {
      if (d->kind != IDE_STRIP_SYM_TYPE) {
        continue;
      }
      score += 100;
    } else {
      if (d->kind == IDE_STRIP_SYM_FUNC) score += 100;
      else if (d->kind == IDE_STRIP_SYM_MACRO) score += 60;
      else if (d->kind == IDE_STRIP_SYM_TYPE) score += 20;
      else continue;
    }
    if (prefer_file != NULL && strcmp(d->file_path, prefer_file) == 0) {
      score += 40;
    }
    if (!is_header_file(d->file_path)) {
      score += 10;
    }
    if (score > best_score) {
      best_score = score;
      best = d;
    }
  }
  return best;
}

SymDef *
ide_strip_graph_resolve_symbol(IdeStripGraph *g, const char *name, const char *prefer_file,
                               gboolean want_type)
{
  if (g == NULL) {
    return NULL;
  }
  return ide_strip_graph_snapshot_resolve_symbol(g->snapshot, name, prefer_file, want_type);
}

/* ═══════════════════════════ IMPACT & DIFF Lenses ═══════════════════════════ */

static gint
impact_entry_cmp(gconstpointer a, gconstpointer b)
{
  const IdeStripGraphEntry *x = *(const IdeStripGraphEntry *const *)a;
  const IdeStripGraphEntry *y = *(const IdeStripGraphEntry *const *)b;
  gint rc = g_strcmp0(x->rel_path, y->rel_path);
  if (rc != 0) {
    return rc;
  }
  if (x->call_line != y->call_line) {
    return x->call_line < y->call_line ? -1 : 1;
  }
  return g_strcmp0(x->name, y->name);
}

static GPtrArray *
extract_impact_fallback_with_snapshot(const StripIndexSnapshot *snap,
                                      const char               *canon_file,
                                      const char               *override_text,
                                      gsize                     override_len,
                                      const char               *target_name,
                                      guint                     sym_s,
                                      guint                     sym_e,
                                      int                       sym_kind,
                                      StripFileLruCache        *file_cache,
                                      GCancellable             *cancellable)
{
  GPtrArray *out = g_ptr_array_new_with_free_func(ide_strip_graph_entry_free);
  if (snap == NULL || snap->files == NULL || target_name == NULL || target_name[0] == '\0') {
    return out;
  }

  gsize tlen = strlen(target_name);
  g_autoptr(GHashTable) dedup = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);

  GHashTableIter it;
  gpointer k, v;
  g_hash_table_iter_init(&it, snap->files);
  while (!g_cancellable_is_cancelled(cancellable) && g_hash_table_iter_next(&it, &k, &v)) {
    FileEntry *fe = v;
    gboolean same_file = (canon_file != NULL && strcmp(fe->file_path, canon_file) == 0);

    /* Stream one file at a time and free its buffer immediately after scanning
     * instead of accumulating every workspace file into file_cache. */
    g_autofree char *streamed_alloc = NULL;
    const char *ftext = NULL;
    gsize flen = 0;
    if (same_file && override_text != NULL) {
      ftext = override_text;
      flen = override_len;
    } else {
      if (!g_file_get_contents(fe->file_path, &streamed_alloc, &flen, NULL)) {
        continue;
      }
      ftext = streamed_alloc;
    }
    if (ftext == NULL || flen < tlen) {
      continue;
    }

    LineIndex li;
    ide_strip_graph_line_index_init(&li, ftext, flen);

    gsize i = 0;
    while (i < flen) {
      if (ide_strip_graph_skip_comment_or_string_c(ftext, flen, &i)) {
        continue;
      }
      if (ide_strip_graph_is_ident_start(ftext[i])) {
        gsize ws = i;
        while (i < flen && ide_strip_graph_is_ident_char(ftext[i])) {
          i++;
        }
        if (i - ws != tlen || strncmp(ftext + ws, target_name, tlen) != 0) {
          continue;
        }
        guint ref_line = ide_strip_graph_line_index_line_for_byte(&li, ws);
        if (same_file && ref_line >= sym_s && ref_line <= sym_e) {
          continue; /* skip self-definition / recursive self-call */
        }

        /* Map ref_line to enclosing caller symbol in fe->defs */
        const SymDef *caller = NULL;
        guint best_span = G_MAXUINT;
        for (guint d = 0; d < fe->defs->len; d++) {
          const SymDef *cand = g_ptr_array_index(fe->defs, d);
          if (ref_line >= cand->start_line && ref_line <= cand->end_line) {
            guint sp = cand->end_line - cand->start_line;
            if (caller == NULL || sp < best_span) {
              caller = cand;
              best_span = sp;
            }
          }
        }
        if (caller == NULL && sym_kind == IDE_STRIP_SYM_FUNC &&
            ide_strip_graph_looks_like_c_prototype(ftext, flen, ws, i)) {
          continue; /* skip forward declaration prototypes */
        }

        const char *cname = caller ? caller->name : fe->rel_path;
        guint cs = caller ? caller->start_line : 1;
        guint ce = caller ? caller->end_line : fe->line_count;
        int ckind = caller ? caller->kind : IDE_STRIP_SYM_FILE;
        g_autofree char *dkey = g_strdup_printf("%s:%s:%u", fe->file_path, cname, cs);
        IdeStripGraphEntry *existing = g_hash_table_lookup(dedup, dkey);
        if (existing != NULL) {
          existing->call_count++;
          continue;
        }

        IdeStripGraphEntry *e = g_new0(IdeStripGraphEntry, 1);
        e->name = g_strdup(cname);
        e->file_path = g_strdup(fe->file_path);
        e->rel_path = g_strdup(fe->rel_path);
        e->start_line = cs;
        e->end_line = ce;
        e->call_line = ref_line;
        e->call_count = 1;
        e->kind = ckind;
        e->peek_code = ide_strip_graph_slice_peek(ftext, flen, &li,
                                                  ref_line, STRIP_DEFAULT_PEEK);
        e->child_count = caller
                             ? ide_strip_graph_compute_child_count_snap(
                                   snap, (SymDef *)caller, file_cache,
                                   fe->file_path, ftext, flen)
                             : 0;
        e->is_fallback = TRUE;
        g_ptr_array_add(out, e);
        g_hash_table_insert(dedup, g_steal_pointer(&dkey), e);
      } else {
        i++;
      }
    }

    ide_strip_graph_line_index_clear(&li);
  }

  g_ptr_array_sort(out, impact_entry_cmp);
  return out;
}

GPtrArray *
ide_strip_graph_extract_impact_fallback(IdeStripGraph     *g,
                                        const char        *canon_file,
                                        const char        *text,
                                        gsize              len,
                                        guint              start_line,
                                        StripFileLruCache *file_cache)
{
  g_autofree char *target_name = NULL;
  guint sym_s = 1, sym_e = 1;
  int sym_kind = IDE_STRIP_SYM_FILE;
  if (g == NULL ||
      !ide_strip_graph_find_enclosing_symbol(g, canon_file, text, start_line,
                                             &target_name, &sym_s, &sym_e, &sym_kind) ||
      target_name == NULL || sym_kind == IDE_STRIP_SYM_FILE) {
    return g_ptr_array_new_with_free_func(ide_strip_graph_entry_free);
  }
  return extract_impact_fallback_with_snapshot(g->snapshot, canon_file, text, len,
                                               target_name, sym_s, sym_e, sym_kind,
                                               file_cache, NULL);
}

typedef struct {
  StripIndexSnapshot *snap;
  char               *canon_file;
  char               *text;
  gsize               len;
  char               *target_name;
  guint               sym_s;
  guint               sym_e;
  int                 sym_kind;
} ImpactWorkerData;

static void
impact_worker_data_free(gpointer data)
{
  ImpactWorkerData *w = data;
  if (w == NULL) {
    return;
  }
  g_clear_pointer(&w->snap, snapshot_unref);
  g_free(w->canon_file);
  g_free(w->text);
  g_free(w->target_name);
  g_free(w);
}

typedef struct {
  KajoAliveToken       *alive;
  guint64               gen;
  IdeStripGraphAsyncCb  cb;
  gpointer              user_data;
  GDestroyNotify        user_data_free;
} ImpactTaskCtx;

static void
impact_task_ctx_free(ImpactTaskCtx *ctx)
{
  if (ctx == NULL) {
    return;
  }
  if (ctx->user_data_free != NULL) {
    ctx->user_data_free(ctx->user_data);
  }
  g_clear_pointer(&ctx->alive, kajo_alive_token_unref);
  g_free(ctx);
}

static void
impact_task_thread_func(GTask        *task,
                        gpointer      source_object G_GNUC_UNUSED,
                        gpointer      task_data,
                        GCancellable *cancellable)
{
  ImpactWorkerData *w = task_data;
  if (g_task_return_error_if_cancelled(task)) {
    return;
  }
  StripFileLruCache file_cache;
  ide_strip_graph_file_cache_init(&file_cache, STRIP_FILE_CACHE_MAX);
  GPtrArray *entries = extract_impact_fallback_with_snapshot(
      w->snap, w->canon_file, w->text, w->len,
      w->target_name, w->sym_s, w->sym_e, w->sym_kind,
      &file_cache, cancellable);
  ide_strip_graph_file_cache_clear(&file_cache);

  if (g_cancellable_is_cancelled(cancellable)) {
    g_ptr_array_unref(entries);
    g_task_return_error_if_cancelled(task);
    return;
  }
  g_task_return_pointer(task, entries, ptr_array_unref_cb);
}

static void
on_impact_task_done(GObject      *source_object G_GNUC_UNUSED,
                    GAsyncResult *res,
                    gpointer      user_data)
{
  ImpactTaskCtx *ctx = user_data;
  IdeStripGraph *g = ctx != NULL ? kajo_alive_token_get(ctx->alive) : NULL;

  g_autoptr(GError) err = NULL;
  g_autoptr(GPtrArray) entries = g_task_propagate_pointer(G_TASK(res), &err);

  if (g != NULL && entries != NULL &&
      ctx->gen == g->impact_gen &&
      !g_cancellable_is_cancelled(g->impact_cancel)) {
    ctx->cb(entries, 0, TRUE, ctx->user_data);
  }
  impact_task_ctx_free(ctx);
}

gboolean
ide_strip_graph_extract_impact_fallback_async(IdeStripGraph       *g,
                                              const char          *file_path,
                                              const char          *text,
                                              guint                start_line,
                                              IdeStripGraphAsyncCb cb,
                                              gpointer             user_data,
                                              GDestroyNotify       user_data_free)
{
  if (g == NULL || cb == NULL || !g->indexed || g->snapshot == NULL) {
    if (user_data_free != NULL) {
      user_data_free(user_data);
    }
    return FALSE;
  }

  g_autofree char *canon_file = file_path ? ide_strip_graph_canonicalize_dir(file_path) : NULL;
  g_autofree char *loaded = NULL;
  gsize len = 0;
  if (text != NULL) {
    len = strlen(text);
  } else if (canon_file != NULL && g_file_get_contents(canon_file, &loaded, &len, NULL)) {
    text = loaded;
  } else {
    if (user_data_free != NULL) {
      user_data_free(user_data);
    }
    return FALSE;
  }

  /* Resolve enclosing symbol on main thread (uses shared Tree-sitter LRU). */
  g_autofree char *target_name = NULL;
  guint sym_s = 1, sym_e = 1;
  int sym_kind = IDE_STRIP_SYM_FILE;
  if (!ide_strip_graph_find_enclosing_symbol(g, canon_file ? canon_file : file_path,
                                             text, start_line,
                                             &target_name, &sym_s, &sym_e, &sym_kind) ||
      target_name == NULL || sym_kind == IDE_STRIP_SYM_FILE) {
    if (user_data_free != NULL) {
      user_data_free(user_data);
    }
    return FALSE;
  }

  if (g->impact_cancel != NULL) {
    g_cancellable_cancel(g->impact_cancel);
    g_clear_object(&g->impact_cancel);
  }
  g->impact_cancel = g_cancellable_new();
  g->impact_gen++;

  ImpactWorkerData *w = g_new0(ImpactWorkerData, 1);
  w->snap = snapshot_ref(g->snapshot);
  w->canon_file = g_steal_pointer(&canon_file);
  w->text = g_strndup(text, len);
  w->len = len;
  w->target_name = g_steal_pointer(&target_name);
  w->sym_s = sym_s;
  w->sym_e = sym_e;
  w->sym_kind = sym_kind;

  ImpactTaskCtx *ctx = g_new0(ImpactTaskCtx, 1);
  ctx->alive = kajo_alive_token_ref(g->alive);
  ctx->gen = g->impact_gen;
  ctx->cb = cb;
  ctx->user_data = user_data;
  ctx->user_data_free = user_data_free;

  g_autoptr(GTask) task = g_task_new(NULL, g->impact_cancel, on_impact_task_done, ctx);
  g_task_set_task_data(task, w, impact_worker_data_free);
  g_task_run_in_thread(task, impact_task_thread_func);
  return TRUE;
}

GPtrArray *
ide_strip_graph_extract_diff_targets(IdeStripGraph *g, GPtrArray *open_buffers)
{
  GPtrArray *out = g_ptr_array_new_with_free_func(ide_strip_graph_entry_free);
  if (g == NULL || open_buffers == NULL) {
    return out;
  }
  ide_strip_graph_ensure_indexed(g);

  StripFileLruCache file_cache;
  ide_strip_graph_file_cache_init(&file_cache, STRIP_FILE_CACHE_MAX);
  g_autoptr(GHashTable) dedup = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);

  for (guint b = 0; b < open_buffers->len; b++) {
    IdeBuffer *buf = g_ptr_array_index(open_buffers, b);
    if (buf == NULL) {
      continue;
    }
    const char *path = ide_buffer_get_file_path(buf);
    if (!ide_strip_path_in_workspace(path, g->workspace_root)) {
      continue;
    }
    g_autofree char *canon = ide_strip_graph_canonicalize_dir(path);
    g_autofree char *rel = make_rel_path(canon, g->workspace_root);
    gboolean is_agent = ide_buffer_has_agent_changes(buf);
    gboolean is_dirty = ide_buffer_get_modified(buf);

    g_autofree char *text = ide_buffer_get_text(buf);
    if (text == NULL) {
      continue;
    }
    gsize len = strlen(text);
    LineIndex li;
    ide_strip_graph_line_index_init(&li, text, len);
    guint total = ide_strip_graph_line_index_count(&li);

    gboolean added_any_for_buf = FALSE;
    for (guint ln = 1; ln <= total; ln++) {
      IdeDiffState ds = ide_buffer_get_line_diff(buf, ln);
      if (ds == IDE_DIFF_NONE) {
        continue;
      }
      g_autofree char *sym_name = NULL;
      guint s_line = 1, e_line = total;
      int kind = IDE_STRIP_SYM_FILE;
      ide_strip_graph_find_enclosing_symbol(g, canon, text, ln, &sym_name, &s_line, &e_line, &kind);
      if (sym_name == NULL) {
        sym_name = g_strdup(rel);
      }

      g_autofree char *dkey = g_strdup_printf("%s:%s:%u", canon, sym_name, s_line);
      IdeStripGraphEntry *existing = g_hash_table_lookup(dedup, dkey);
      if (existing != NULL) {
        existing->call_count++;
        if (ds == IDE_DIFF_AGENT || is_agent) {
          existing->is_agent_modified = TRUE;
        }
        existing->is_dirty |= is_dirty;
        added_any_for_buf = TRUE;
        continue;
      }

      IdeStripGraphEntry *e = g_new0(IdeStripGraphEntry, 1);
      e->name = g_steal_pointer(&sym_name);
      e->file_path = g_strdup(canon);
      e->rel_path = g_strdup(rel);
      e->start_line = s_line;
      e->end_line = e_line;
      e->call_line = ln;
      e->call_count = 1;
      e->kind = kind;
      e->peek_code = ide_strip_graph_slice_peek(text, len, &li, s_line, STRIP_DEFAULT_PEEK);
      e->is_agent_modified = (ds == IDE_DIFF_AGENT || is_agent);
      e->is_dirty = is_dirty;
      e->is_fallback = FALSE;
      SymDef *def = ide_strip_graph_resolve_symbol(g, e->name, canon, kind == IDE_STRIP_SYM_TYPE);
      if (def != NULL) {
        e->child_count = ide_strip_graph_compute_child_count(g, def, &file_cache, canon, text, len);
      }
      g_ptr_array_add(out, e);
      g_hash_table_insert(dedup, g_steal_pointer(&dkey), e);
      added_any_for_buf = TRUE;
    }

    if (!added_any_for_buf && (is_agent || is_dirty)) {
      IdeStripGraphEntry *e = g_new0(IdeStripGraphEntry, 1);
      e->name = g_strdup(rel);
      e->file_path = g_strdup(canon);
      e->rel_path = g_strdup(rel);
      e->start_line = 1;
      e->end_line = total;
      e->call_line = 1;
      e->call_count = 1;
      e->kind = IDE_STRIP_SYM_FILE;
      e->peek_code = ide_strip_graph_slice_peek(text, len, &li, 1, STRIP_DEFAULT_PEEK);
      e->is_agent_modified = is_agent;
      e->is_dirty = is_dirty;
      e->is_fallback = FALSE;
      g_ptr_array_add(out, e);
    }
    ide_strip_graph_line_index_clear(&li);
  }
  ide_strip_graph_file_cache_clear(&file_cache);
  return out;
}

/* ═══════════════════════════ Async LSP Raw Query Bridge ═══════════════════════════ */

typedef struct {
  KajoAliveToken      *alive;
  IdeLspManager       *lsp;
  IdeBuffer           *buf;
  char                *source_path;
  int                  lens_mode;
  IdeStripGraphAsyncCb cb;
  gpointer             user_data;
} StripLspQuery;

static void
strip_lsp_query_free(StripLspQuery *q)
{
  if (q == NULL) {
    return;
  }
  g_clear_pointer(&q->alive, kajo_alive_token_unref);
  g_free(q->source_path);
  g_free(q);
}

static guint
utf16_col_for_buf_line(IdeBuffer *buf, guint line0, guint col_1based)
{
  if (col_1based <= 1) {
    return 0;
  }
  g_autofree char *text = ide_buffer_get_text(buf);
  if (text == NULL) {
    return col_1based - 1;
  }
  LineIndex li;
  gsize len = strlen(text);
  ide_strip_graph_line_index_init(&li, text, len);
  guint target_line = MIN(line0 + 1, ide_strip_graph_line_index_count(&li));
  gsize s = ide_strip_graph_line_index_byte_for_line(&li, target_line);
  gsize e = ide_strip_graph_line_index_end_byte_for_line(&li, target_line);
  ide_strip_graph_line_index_clear(&li);
  if (e > s && text[e - 1] == '\n') {
    e--;
  }
  g_autofree char *line = g_strndup(text + s, e - s);
  glong chars = g_utf8_strlen(line, -1);
  glong off = MIN((glong)(col_1based - 1), chars);
  const char *p = g_utf8_offset_to_pointer(line, off);
  return ide_utf8_byte_to_utf16_col(line, (gsize)(p - line));
}

static int
kind_from_badge(const char *badge)
{
  if (badge == NULL) {
    return IDE_STRIP_SYM_FUNC;
  }
  if (strcmp(badge, "T") == 0) return IDE_STRIP_SYM_TYPE;
  if (strcmp(badge, "F") == 0) return IDE_STRIP_SYM_FILE;
  if (strcmp(badge, "c") == 0) return IDE_STRIP_SYM_MACRO;
  return IDE_STRIP_SYM_FUNC;
}

static gint
entry_by_call_line_cmp(gconstpointer a, gconstpointer b)
{
  const IdeStripGraphEntry *x = *(const IdeStripGraphEntry *const *)a;
  const IdeStripGraphEntry *y = *(const IdeStripGraphEntry *const *)b;
  if (x->call_line != y->call_line) {
    return x->call_line < y->call_line ? -1 : 1;
  }
  return g_strcmp0(x->name, y->name);
}

static void
on_lsp_references_cb(JsonNode *result, const char *error, gpointer user_data)
{
  StripLspQuery *q = user_data;
  IdeStripGraph *g = q != NULL ? kajo_alive_token_get(q->alive) : NULL;
  if (g == NULL) {
    strip_lsp_query_free(q);
    return;
  }

  g_autoptr(GPtrArray) entries = g_ptr_array_new_with_free_func(ide_strip_graph_entry_free);
  if (error != NULL || result == NULL) {
    q->cb(entries, 0, error != NULL, q->user_data);
    strip_lsp_query_free(q);
    return;
  }

  g_autoptr(GPtrArray) locs = ide_lsp_parse_locations(result);
  StripFileLruCache file_cache;
  ide_strip_graph_file_cache_init(&file_cache, STRIP_FILE_CACHE_MAX);
  g_autoptr(GHashTable) dedup = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  guint ext_suppressed = 0;
  if (JSON_NODE_HOLDS_ARRAY(result)) {
    guint raw_len = json_array_get_length(json_node_get_array(result));
    if (raw_len > locs->len) {
      ext_suppressed += raw_len - locs->len; /* non-file URIs such as jdt:// */
    }
  }

  for (guint i = 0; i < locs->len; i++) {
    const IdeLspLocation *loc = g_ptr_array_index(locs, i);
    if (!ide_strip_path_in_workspace(loc->path, g->workspace_root)) {
      ext_suppressed++;
      continue;
    }
    g_autofree char *canon = ide_strip_graph_canonicalize_dir(loc->path);
    g_autofree char *rel = make_rel_path(canon, g->workspace_root);

    g_autofree char *sym_name = NULL;
    guint s_line = loc->line_1based, e_line = loc->line_1based;
    int kind = IDE_STRIP_SYM_FILE;
    ide_strip_graph_find_enclosing_symbol(g, canon, NULL, loc->line_1based,
                                          &sym_name, &s_line, &e_line, &kind);
    if (sym_name == NULL) {
      sym_name = g_strdup(rel);
    }

    g_autofree char *dkey = g_strdup_printf("%s:%s:%u", canon, sym_name, s_line);
    IdeStripGraphEntry *existing = g_hash_table_lookup(dedup, dkey);
    if (existing != NULL) {
      existing->call_count++;
      continue;
    }

    IdeStripGraphEntry *e = g_new0(IdeStripGraphEntry, 1);
    e->name = g_steal_pointer(&sym_name);
    e->file_path = g_strdup(canon);
    e->rel_path = g_strdup(rel);
    e->start_line = s_line;
    e->end_line = e_line;
    e->call_line = loc->line_1based;
    e->call_count = 1;
    e->kind = kind;
    e->peek_code = ide_strip_graph_read_peek(canon, loc->line_1based, STRIP_DEFAULT_PEEK, NULL);
    SymDef *def = ide_strip_graph_resolve_symbol(g, e->name, canon, kind == IDE_STRIP_SYM_TYPE);
    if (def != NULL) {
      e->child_count = ide_strip_graph_compute_child_count(g, def, &file_cache, NULL, NULL, 0);
    }
    e->is_fallback = FALSE;
    g_ptr_array_add(entries, e);
    g_hash_table_insert(dedup, g_steal_pointer(&dkey), e);
  }

  ide_strip_graph_file_cache_clear(&file_cache);
  q->cb(entries, ext_suppressed, FALSE, q->user_data);
  strip_lsp_query_free(q);
}

static void
extract_from_ranges_for_entry(JsonNode *result, const IdeLspCallEntry *ce,
                              guint *out_call_line, guint *out_call_count)
{
  *out_call_line = 0;
  *out_call_count = 1;
  if (result == NULL || !JSON_NODE_HOLDS_ARRAY(result) || ce == NULL) {
    return;
  }
  JsonArray *arr = json_node_get_array(result);
  for (guint i = 0; i < json_array_get_length(arr); i++) {
    JsonNode *el = json_array_get_element(arr, i);
    if (el == NULL || !JSON_NODE_HOLDS_OBJECT(el)) {
      continue;
    }
    JsonObject *o = json_node_get_object(el);
    if (!json_object_has_member(o, "to")) {
      continue;
    }
    JsonNode *tn = json_object_get_member(o, "to");
    if (tn == NULL || !JSON_NODE_HOLDS_OBJECT(tn)) {
      continue;
    }
    JsonObject *to = json_node_get_object(tn);
    const char *nm = json_object_has_member(to, "name") ? json_object_get_string_member(to, "name") : NULL;
    const char *uri = json_object_has_member(to, "uri") ? json_object_get_string_member(to, "uri") : NULL;
    if (g_strcmp0(nm, ce->name) != 0 || uri == NULL) {
      continue;
    }
    g_autofree char *p = g_filename_from_uri(uri, NULL, NULL);
    if (g_strcmp0(p, ce->path) != 0) {
      continue;
    }
    if (!json_object_has_member(o, "fromRanges")) {
      return;
    }
    JsonNode *rn = json_object_get_member(o, "fromRanges");
    if (rn == NULL || !JSON_NODE_HOLDS_ARRAY(rn)) {
      return;
    }
    JsonArray *rarr = json_node_get_array(rn);
    guint rlen = json_array_get_length(rarr);
    if (rlen == 0) {
      return;
    }
    *out_call_count = rlen;
    JsonNode *r0 = json_array_get_element(rarr, 0);
    if (r0 != NULL && JSON_NODE_HOLDS_OBJECT(r0)) {
      JsonObject *ro = json_node_get_object(r0);
      if (json_object_has_member(ro, "start")) {
        JsonObject *st = json_object_get_object_member(ro, "start");
        if (st != NULL) {
          gint64 ln0 = MAX(0, json_object_get_int_member_with_default(st, "line", 0));
          *out_call_line = (guint)ln0 + 1;
        }
      }
    }
    return;
  }
}

static void
on_lsp_outgoing_calls_cb(JsonNode *result, const char *error, gpointer user_data)
{
  StripLspQuery *q = user_data;
  IdeStripGraph *g = q != NULL ? kajo_alive_token_get(q->alive) : NULL;
  if (g == NULL) {
    strip_lsp_query_free(q);
    return;
  }

  g_autoptr(GPtrArray) entries = g_ptr_array_new_with_free_func(ide_strip_graph_entry_free);
  if (error != NULL || result == NULL) {
    q->cb(entries, 0, error != NULL, q->user_data);
    strip_lsp_query_free(q);
    return;
  }

  g_autoptr(GPtrArray) calls = ide_lsp_parse_call_hierarchy(result, TRUE);
  StripFileLruCache file_cache;
  ide_strip_graph_file_cache_init(&file_cache, STRIP_FILE_CACHE_MAX);
  guint ext_suppressed = 0;
  if (JSON_NODE_HOLDS_ARRAY(result)) {
    guint raw_len = json_array_get_length(json_node_get_array(result));
    if (raw_len > calls->len) {
      ext_suppressed += raw_len - calls->len; /* non-file URIs such as jdt:// */
    }
  }

  for (guint i = 0; i < calls->len; i++) {
    const IdeLspCallEntry *ce = g_ptr_array_index(calls, i);
    if (!ide_strip_path_in_workspace(ce->path, g->workspace_root)) {
      ext_suppressed++;
      continue;
    }
    g_autofree char *canon = ide_strip_graph_canonicalize_dir(ce->path);
    g_autofree char *rel = make_rel_path(canon, g->workspace_root);

    guint call_line = 0;
    guint call_count = 1;
    extract_from_ranges_for_entry(result, ce, &call_line, &call_count);

    IdeStripGraphEntry *e = g_new0(IdeStripGraphEntry, 1);
    e->name = g_strdup(ce->name);
    e->file_path = g_strdup(canon);
    e->rel_path = g_strdup(rel);
    e->start_line = ce->line_1based;
    e->end_line = ce->line_1based;
    e->call_line = call_line > 0 ? call_line : ce->line_1based;
    e->call_count = call_count;
    e->kind = kind_from_badge(ce->kind_badge);
    e->peek_code = ide_strip_graph_read_peek(canon, ce->line_1based, STRIP_DEFAULT_PEEK, NULL);
    e->is_fallback = FALSE;

    SymDef *def = ide_strip_graph_resolve_symbol(g, ce->name, canon, e->kind == IDE_STRIP_SYM_TYPE);
    if (def != NULL) {
      e->end_line = def->end_line;
      e->child_count = ide_strip_graph_compute_child_count(g, def, &file_cache, NULL, NULL, 0);
    }
    g_ptr_array_add(entries, e);
  }

  ide_strip_graph_file_cache_clear(&file_cache);
  g_ptr_array_sort(entries, entry_by_call_line_cmp);
  q->cb(entries, ext_suppressed, FALSE, q->user_data);
  strip_lsp_query_free(q);
}

static void
on_lsp_prepare_call_hierarchy_cb(JsonNode *result, const char *error, gpointer user_data)
{
  StripLspQuery *q = user_data;
  if (q == NULL || kajo_alive_token_get(q->alive) == NULL) {
    strip_lsp_query_free(q);
    return;
  }

  JsonNode *first = NULL;
  if (error == NULL && result != NULL) {
    if (JSON_NODE_HOLDS_ARRAY(result)) {
      JsonArray *arr = json_node_get_array(result);
      if (json_array_get_length(arr) > 0) {
        JsonNode *n0 = json_array_get_element(arr, 0);
        if (n0 != NULL && JSON_NODE_HOLDS_OBJECT(n0)) {
          first = n0;
        }
      }
    } else if (JSON_NODE_HOLDS_OBJECT(result)) {
      first = result;
    }
  }

  if (first == NULL) {
    g_autoptr(GPtrArray) empty = g_ptr_array_new_with_free_func(ide_strip_graph_entry_free);
    q->cb(empty, 0, error != NULL, q->user_data);
    strip_lsp_query_free(q);
    return;
  }

  g_autoptr(JsonBuilder) b = json_builder_new();
  json_builder_begin_object(b);
  json_builder_set_member_name(b, "item");
  json_builder_add_value(b, json_node_copy(first));
  json_builder_end_object(b);

  if (!ide_lsp_manager_request_raw(q->lsp, q->buf, "callHierarchy/outgoingCalls",
                                   json_builder_get_root(b),
                                   on_lsp_outgoing_calls_cb, q)) {
    g_autoptr(GPtrArray) empty = g_ptr_array_new_with_free_func(ide_strip_graph_entry_free);
    q->cb(empty, 0, TRUE, q->user_data);
    strip_lsp_query_free(q);
  }
}

gboolean
ide_strip_graph_query_lsp_async(IdeStripGraph       *g,
                                IdeLspManager       *lsp,
                                IdeBuffer           *buf,
                                guint                line_1based,
                                guint                col_1based,
                                int                  lens_mode,
                                IdeStripGraphAsyncCb cb,
                                gpointer             user_data)
{
  if (g == NULL || lsp == NULL || buf == NULL || cb == NULL) {
    return FALSE;
  }
  if (lens_mode != IDE_STRIP_GRAPH_LENS_CALLS && lens_mode != IDE_STRIP_GRAPH_LENS_IMPACT) {
    return FALSE;
  }
  if (!ide_lsp_manager_is_ready(lsp, buf)) {
    return FALSE;
  }

  const char *path = ide_buffer_get_file_path(buf);
  if (path == NULL) {
    return FALSE;
  }
  g_autofree char *uri = g_filename_to_uri(path, NULL, NULL);
  if (uri == NULL) {
    return FALSE;
  }

  guint line0 = (line_1based > 0) ? (line_1based - 1) : 0;
  guint utf16 = utf16_col_for_buf_line(buf, line0, col_1based);

  StripLspQuery *q = g_new0(StripLspQuery, 1);
  q->alive = kajo_alive_token_ref(g->alive);
  q->lsp = lsp;
  q->buf = buf;
  q->source_path = g_strdup(path);
  q->lens_mode = lens_mode;
  q->cb = cb;
  q->user_data = user_data;

  if (lens_mode == IDE_STRIP_GRAPH_LENS_IMPACT) {
    JsonNode *params = ide_lsp_position_params(uri, line0, utf16);
    JsonObject *po = json_node_get_object(params);
    JsonObject *ctx = json_object_new();
    json_object_set_boolean_member(ctx, "includeDeclaration", FALSE);
    json_object_set_object_member(po, "context", ctx);

    if (!ide_lsp_manager_request_raw(lsp, buf, "textDocument/references",
                                     params, on_lsp_references_cb, q)) {
      strip_lsp_query_free(q);
      return FALSE;
    }
    return TRUE;
  }

  /* IDE_STRIP_LENS_CALLS: prepareCallHierarchy -> outgoingCalls */
  JsonNode *params = ide_lsp_position_params(uri, line0, utf16);
  if (!ide_lsp_manager_request_raw(lsp, buf, "textDocument/prepareCallHierarchy",
                                   params, on_lsp_prepare_call_hierarchy_cb, q)) {
    strip_lsp_query_free(q);
    return FALSE;
  }
  return TRUE;
}
