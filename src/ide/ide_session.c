#define _DEFAULT_SOURCE

#include "ide_session.h"
#include "ide_buffer.h"

#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

IdeSessionTab *
ide_session_tab_new(void)
{
  IdeSessionTab *t = g_new0(IdeSessionTab, 1);
  t->line_1based = 1;
  t->col_1based = 1;
  return t;
}

void
ide_session_tab_free(gpointer data)
{
  IdeSessionTab *t = data;
  if (!t) return;
  g_free(t->id);
  g_free(t->file_path);
  g_free(t->title);
  g_free(t->draft_file);
  g_free(t->baseline_sha256);
  g_free(t->draft_text);
  g_free(t);
}

IdeSessionState *
ide_session_state_new(const char *workspace_root)
{
  IdeSessionState *s = g_new0(IdeSessionState, 1);
  s->workspace_root = g_strdup(workspace_root ? workspace_root : "");
  s->tabs = g_ptr_array_new_with_free_func(ide_session_tab_free);
  return s;
}

void
ide_session_state_free(IdeSessionState *state)
{
  if (!state) return;
  g_free(state->workspace_root);
  if (state->tabs) {
    g_ptr_array_free(state->tabs, TRUE);
  }
  g_free(state);
}

char *
ide_session_canonical_workspace(const char *workspace_root)
{
  if (!workspace_root || !*workspace_root) {
    return g_get_current_dir();
  }

  char resolved[PATH_MAX];
  char *out = NULL;
  if (realpath(workspace_root, resolved) != NULL) {
    out = g_strdup(resolved);
  } else {
    out = g_canonicalize_filename(workspace_root, NULL);
  }

  /* Strip trailing slashes except root "/" */
  gsize len = strlen(out);
  while (len > 1 && out[len - 1] == '/') {
    out[--len] = '\0';
  }
  return out;
}

char *
ide_session_workspace_hash(const char *workspace_root)
{
  g_autofree char *canon = ide_session_canonical_workspace(workspace_root);
  return g_compute_checksum_for_string(G_CHECKSUM_SHA256, canon, -1);
}

char *
ide_session_get_dir(const char *workspace_root)
{
  g_autofree char *hash = ide_session_workspace_hash(workspace_root);
  const char *state_dir = g_getenv("XDG_STATE_HOME");
  if (!state_dir || !g_path_is_absolute(state_dir)) {
    state_dir = g_get_user_state_dir();
  }
  return g_build_filename(state_dir, "kajo", "ide", "sessions", hash, NULL);
}

char *
ide_session_compute_sha256(const char *text)
{
  const char *safe = text ? text : "";
  return g_compute_checksum_for_string(G_CHECKSUM_SHA256, safe, -1);
}

static void
prune_stale_drafts(const char *drafts_dir, GHashTable *kept_names)
{
  GDir *dir = g_dir_open(drafts_dir, 0, NULL);
  if (!dir) return;
  const char *name;
  while ((name = g_dir_read_name(dir)) != NULL) {
    if (!kept_names || !g_hash_table_contains(kept_names, name)) {
      g_autofree char *path = g_build_filename(drafts_dir, name, NULL);
      g_unlink(path);
    }
  }
  g_dir_close(dir);
}

gboolean
ide_session_save(const char      *workspace_root,
                 const GPtrArray *tabs,
                 guint            active_index,
                 GError         **error)
{
  g_autofree char *canon_ws = ide_session_canonical_workspace(workspace_root);
  g_autofree char *session_dir = ide_session_get_dir(canon_ws);
  g_autofree char *drafts_dir = g_build_filename(session_dir, "drafts", NULL);

  if (g_mkdir_with_parents(drafts_dir, 0700) != 0) {
    g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED,
                "Failed to create session directory: %s", drafts_dir);
    return FALSE;
  }

  g_autoptr(GHashTable) kept_drafts =
      g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);

  g_autoptr(JsonBuilder) b = json_builder_new();
  json_builder_begin_object(b);
  json_builder_set_member_name(b, "version");
  json_builder_add_int_value(b, 1);
  json_builder_set_member_name(b, "workspace_root");
  json_builder_add_string_value(b, canon_ws);
  json_builder_set_member_name(b, "active_index");
  json_builder_add_int_value(b, (gint64)active_index);

  json_builder_set_member_name(b, "tabs");
  json_builder_begin_array(b);

  if (tabs) {
    for (guint i = 0; i < tabs->len; i++) {
      const IdeSessionTab *t = g_ptr_array_index(tabs, i);
      if (!t) continue;

      g_autofree char *tab_id =
          (t->id && *t->id) ? g_strdup(t->id) : g_strdup_printf("tab-%u", i);
      g_autofree char *draft_rel = NULL;

      if (t->modified) {
        draft_rel = g_strdup_printf("%s.draft", tab_id);
        g_autofree char *draft_path = g_build_filename(drafts_dir, draft_rel, NULL);
        const char *text = t->draft_text ? t->draft_text : "";
        if (!ide_save_file_atomic(draft_path, text, -1, error)) {
          return FALSE;
        }
        g_hash_table_add(kept_drafts, g_strdup(draft_rel));
      }

      json_builder_begin_object(b);
      json_builder_set_member_name(b, "id");
      json_builder_add_string_value(b, tab_id);

      json_builder_set_member_name(b, "file_path");
      if (t->file_path && *t->file_path) {
        json_builder_add_string_value(b, t->file_path);
      } else {
        json_builder_add_null_value(b);
      }

      json_builder_set_member_name(b, "title");
      json_builder_add_string_value(b, (t->title && *t->title) ? t->title : "[No Name]");

      json_builder_set_member_name(b, "line");
      json_builder_add_int_value(b, (gint64)(t->line_1based > 0 ? t->line_1based : 1));

      json_builder_set_member_name(b, "col");
      json_builder_add_int_value(b, (gint64)(t->col_1based > 0 ? t->col_1based : 1));

      json_builder_set_member_name(b, "modified");
      json_builder_add_boolean_value(b, t->modified);

      if (draft_rel) {
        json_builder_set_member_name(b, "draft_file");
        json_builder_add_string_value(b, draft_rel);
      }
      if (t->modified && t->baseline_sha256 && *t->baseline_sha256) {
        json_builder_set_member_name(b, "baseline_sha256");
        json_builder_add_string_value(b, t->baseline_sha256);
      }

      json_builder_end_object(b);
    }
  }

  json_builder_end_array(b);
  json_builder_end_object(b);

  g_autoptr(JsonGenerator) gen = json_generator_new();
  json_generator_set_pretty(gen, TRUE);
  g_autoptr(JsonNode) root = json_builder_get_root(b);
  json_generator_set_root(gen, root);
  gsize json_len = 0;
  g_autofree char *json_str = json_generator_to_data(gen, &json_len);

  g_autofree char *manifest_path = g_build_filename(session_dir, "session.json", NULL);
  if (!ide_save_file_atomic(manifest_path, json_str, (gssize)json_len, error)) {
    return FALSE;
  }

  prune_stale_drafts(drafts_dir, kept_drafts);
  return TRUE;
}

static gboolean
is_safe_draft_filename(const char *name)
{
  if (!name || !*name) return FALSE;
  if (strstr(name, "..") != NULL) return FALSE;
  if (strchr(name, '/') != NULL || strchr(name, '\\') != NULL) return FALSE;
  return TRUE;
}

IdeSessionState *
ide_session_load(const char *workspace_root, GError **error)
{
  g_autofree char *canon_ws = ide_session_canonical_workspace(workspace_root);
  g_autofree char *session_dir = ide_session_get_dir(canon_ws);
  g_autofree char *manifest_path = g_build_filename(session_dir, "session.json", NULL);

  if (!g_file_test(manifest_path, G_FILE_TEST_IS_REGULAR)) {
    return NULL;
  }

  g_autoptr(JsonParser) parser = json_parser_new();
  if (!json_parser_load_from_file(parser, manifest_path, error)) {
    return NULL;
  }

  JsonNode *root = json_parser_get_root(parser);
  if (!root || !JSON_NODE_HOLDS_OBJECT(root)) {
    return NULL;
  }
  JsonObject *obj = json_node_get_object(root);

  IdeSessionState *state = ide_session_state_new(canon_ws);
  if (json_object_has_member(obj, "active_index")) {
    gint64 idx = json_object_get_int_member(obj, "active_index");
    state->active_index = idx >= 0 ? (guint)idx : 0;
  }

  g_autofree char *drafts_dir = g_build_filename(session_dir, "drafts", NULL);

  if (json_object_has_member(obj, "tabs")) {
    JsonArray *arr = json_object_get_array_member(obj, "tabs");
    guint len = arr ? json_array_get_length(arr) : 0;
    for (guint i = 0; i < len; i++) {
      JsonNode *elem = json_array_get_element(arr, i);
      if (!elem || !JSON_NODE_HOLDS_OBJECT(elem)) continue;
      JsonObject *tobj = json_node_get_object(elem);

      IdeSessionTab *t = ide_session_tab_new();
      if (json_object_has_member(tobj, "id") && !json_object_get_null_member(tobj, "id")) {
        t->id = g_strdup(json_object_get_string_member(tobj, "id"));
      }
      if (json_object_has_member(tobj, "file_path") &&
          !json_object_get_null_member(tobj, "file_path")) {
        const char *fp = json_object_get_string_member(tobj, "file_path");
        if (fp && *fp) t->file_path = g_strdup(fp);
      }
      if (json_object_has_member(tobj, "title") &&
          !json_object_get_null_member(tobj, "title")) {
        t->title = g_strdup(json_object_get_string_member(tobj, "title"));
      } else {
        t->title = t->file_path ? g_path_get_basename(t->file_path) : g_strdup("[No Name]");
      }
      if (json_object_has_member(tobj, "line")) {
        gint64 ln = json_object_get_int_member(tobj, "line");
        t->line_1based = ln > 0 ? (guint)ln : 1;
      }
      if (json_object_has_member(tobj, "col")) {
        gint64 col = json_object_get_int_member(tobj, "col");
        t->col_1based = col > 0 ? (guint)col : 1;
      }
      if (json_object_has_member(tobj, "modified")) {
        t->modified = json_object_get_boolean_member(tobj, "modified");
      }
      if (json_object_has_member(tobj, "baseline_sha256") &&
          !json_object_get_null_member(tobj, "baseline_sha256")) {
        t->baseline_sha256 = g_strdup(json_object_get_string_member(tobj, "baseline_sha256"));
      }
      if (t->modified && json_object_has_member(tobj, "draft_file") &&
          !json_object_get_null_member(tobj, "draft_file")) {
        const char *df = json_object_get_string_member(tobj, "draft_file");
        if (is_safe_draft_filename(df)) {
          t->draft_file = g_strdup(df);
          g_autofree char *draft_path = g_build_filename(drafts_dir, df, NULL);
          char *contents = NULL;
          gsize dlen = 0;
          if (g_file_get_contents(draft_path, &contents, &dlen, NULL)) {
            if (g_utf8_validate(contents, (gssize)dlen, NULL)) {
              t->draft_text = contents;
            } else {
              t->draft_text = g_utf8_make_valid(contents, (gssize)dlen);
              g_free(contents);
            }
          } else {
            /* Draft file missing; fall back to clean file or skip unnamed */
            t->modified = FALSE;
          }
        } else {
          t->modified = FALSE;
        }
      }

      g_ptr_array_add(state->tabs, t);
    }
  }

  if (state->tabs->len == 0) {
    ide_session_state_free(state);
    return NULL;
  }
  if (state->active_index >= state->tabs->len) {
    state->active_index = state->tabs->len - 1;
  }
  return state;
}

IdeSessionTab *
ide_session_find_draft_for_file(const char *workspace_root, const char *file_path)
{
  if (!file_path || !*file_path) return NULL;

  IdeSessionState *state = ide_session_load(workspace_root, NULL);
  if (!state) return NULL;

  g_autofree char *target_canon = ide_session_canonical_workspace(file_path);
  IdeSessionTab *found = NULL;

  for (guint i = 0; i < state->tabs->len; i++) {
    IdeSessionTab *t = g_ptr_array_index(state->tabs, i);
    if (!t || !t->modified || !t->file_path) continue;
    g_autofree char *tab_canon = ide_session_canonical_workspace(t->file_path);
    if (g_strcmp0(tab_canon, target_canon) == 0) {
      found = ide_session_tab_new();
      found->id = g_strdup(t->id);
      found->file_path = g_strdup(t->file_path);
      found->title = g_strdup(t->title);
      found->line_1based = t->line_1based;
      found->col_1based = t->col_1based;
      found->modified = t->modified;
      found->draft_file = g_strdup(t->draft_file);
      found->baseline_sha256 = g_strdup(t->baseline_sha256);
      found->draft_text = g_strdup(t->draft_text);
      break;
    }
  }

  ide_session_state_free(state);
  return found;
}

void
ide_session_clear(const char *workspace_root)
{
  g_autofree char *session_dir = ide_session_get_dir(workspace_root);
  g_autofree char *drafts_dir = g_build_filename(session_dir, "drafts", NULL);
  g_autofree char *manifest_path = g_build_filename(session_dir, "session.json", NULL);

  prune_stale_drafts(drafts_dir, NULL);
  g_rmdir(drafts_dir);
  g_unlink(manifest_path);
  g_rmdir(session_dir);
}
