#include "ide_buffer.h"

#include <ctype.h>
#include <string.h>

struct _IdeBuffer {
  GtkSourceBuffer          *source_buf;
  GFile                    *file;
  char                     *file_path;
  char                     *title;
  char                     *scheme_id;
  char                     *disk_baseline;
  char                     *agent_snapshot;
  GFileMonitor             *monitor;
  gulong                    monitor_handler_id;
  guint                     monitor_debounce_id;
  gulong                    changed_handler_id;
  gulong                    insert_text_handler_id;
  gulong                    delete_range_handler_id;
  guint                     highlight_source_id;
  gboolean                  highlight_dirty;
  GArray                   *line_byte_lens;       /* guint32 per line, incl. '\n' */
  GArray                   *pending_edits;        /* IdeTsEdit queued since last highlight */
  gboolean                  pending_edits_invalid;
  gboolean                  suppress_edit_tracking;
  guint                     diff_timer_id;
  IdeBufferDiffUpdatedCb    diff_updated_cb;
  gpointer                  diff_updated_data;
  gboolean                  saving_internally;
  gboolean                  external_reloaded;
  gboolean                  collision;
  IdeBufferExternalChangeCb external_cb;
  gpointer                  external_cb_data;
  GHashTable               *breakpoints;
  GPtrArray                *diagnostics;
  GHashTable               *line_diagnostics;     /* GUINT_TO_POINTER(line_1based) -> borrowed IdeDiagnostic* */
  guint                     dap_pc_line;
  IdeDiffState             *line_diffs;
  gsize                     line_diffs_len;
  IdeBufferDestroyNotify    destroy_notify;
  gpointer                  destroy_notify_data;
};

void
ide_diagnostic_free(gpointer data)
{
  IdeDiagnostic *d = data;
  if (d == NULL) {
    return;
  }
  g_free(d->message);
  g_free(d->source);
  g_free(d);
}

guint
ide_utf8_byte_to_utf16_col(const char *line_utf8, gsize byte_offset)
{
  if (line_utf8 == NULL || byte_offset == 0) {
    return 0;
  }
  gsize max_len = strlen(line_utf8);
  if (byte_offset > max_len) {
    byte_offset = max_len;
  }

  guint utf16_units = 0;
  const char *p = line_utf8;
  const char *end = line_utf8 + byte_offset;

  while (p < end && *p != '\0') {
    gunichar ch = g_utf8_get_char_validated(p, end - p);
    if (ch == (gunichar)-1 || ch == (gunichar)-2) {
      utf16_units++;
      p++;
      continue;
    }
    utf16_units += (ch > 0xFFFF) ? 2 : 1;
    p = g_utf8_next_char(p);
  }
  return utf16_units;
}

gsize
ide_utf16_col_to_utf8_byte(const char *line_utf8, guint utf16_col)
{
  if (line_utf8 == NULL || utf16_col == 0) {
    return 0;
  }

  guint cur_utf16 = 0;
  const char *p = line_utf8;

  while (*p != '\0' && *p != '\n' && *p != '\r' && cur_utf16 < utf16_col) {
    gunichar ch = g_utf8_get_char_validated(p, -1);
    if (ch == (gunichar)-1 || ch == (gunichar)-2) {
      cur_utf16++;
      p++;
      continue;
    }
    guint step = (ch > 0xFFFF) ? 2 : 1;
    if (cur_utf16 + step > utf16_col) {
      break;
    }
    cur_utf16 += step;
    p = g_utf8_next_char(p);
  }
  return (gsize)(p - line_utf8);
}

static gboolean
find_balanced_pair(const char *text,
                   gsize       len,
                   gsize       cursor,
                   char        open_ch,
                   char        close_ch,
                   gboolean    inside,
                   gsize      *out_start,
                   gsize      *out_end)
{
  /* If cursor is directly on open_ch, scan forward from cursor */
  gssize open_pos = -1;
  int depth = 0;

  if (cursor < len && text[cursor] == open_ch) {
    open_pos = (gssize)cursor;
  } else {
    for (gssize i = (gssize)MIN(cursor, len > 0 ? len - 1 : 0); i >= 0; i--) {
      if (text[i] == close_ch && (gsize)i != cursor) {
        depth++;
      } else if (text[i] == open_ch) {
        if (depth == 0) {
          open_pos = i;
          break;
        }
        depth--;
      }
    }
  }

  /* If not enclosing cursor, search forward on current or following lines */
  if (open_pos < 0) {
    for (gsize i = cursor; i < len; i++) {
      if (text[i] == open_ch) {
        open_pos = (gssize)i;
        break;
      }
    }
  }
  if (open_pos < 0) {
    return FALSE;
  }

  depth = 0;
  gssize close_pos = -1;
  gboolean in_str = FALSE;
  char str_delim = '\0';

  for (gsize i = (gsize)open_pos; i < len; i++) {
    char c = text[i];
    if (in_str) {
      if (c == '\\' && i + 1 < len) {
        i++;
        continue;
      }
      if (c == str_delim) {
        in_str = FALSE;
      }
      continue;
    }
    if (c == '"' || c == '\'' || c == '`') {
      in_str = TRUE;
      str_delim = c;
      continue;
    }
    if (c == open_ch) {
      depth++;
    } else if (c == close_ch) {
      depth--;
      if (depth == 0) {
        close_pos = (gssize)i;
        break;
      }
    }
  }

  if (close_pos < 0) {
    return FALSE;
  }

  if (inside) {
    *out_start = (gsize)open_pos + 1;
    *out_end = (gsize)close_pos;
  } else {
    *out_start = (gsize)open_pos;
    *out_end = (gsize)close_pos + 1;
  }
  return TRUE;
}

static gboolean
find_quote_object(const char *text,
                  gsize       len,
                  gsize       cursor,
                  gboolean    inside,
                  gsize      *out_start,
                  gsize      *out_end)
{
  /* Find current line boundaries */
  gsize line_start = cursor;
  while (line_start > 0 && text[line_start - 1] != '\n') {
    line_start--;
  }
  gsize line_end = cursor;
  while (line_end < len && text[line_end] != '\n') {
    line_end++;
  }

  for (gsize i = line_start; i < line_end; i++) {
    char q = text[i];
    if (q != '"' && q != '\'' && q != '`') {
      continue;
    }
    gsize open_idx = i;
    gsize close_idx = open_idx + 1;
    while (close_idx < line_end) {
      if (text[close_idx] == '\\' && close_idx + 1 < line_end) {
        close_idx += 2;
        continue;
      }
      if (text[close_idx] == q) {
        break;
      }
      close_idx++;
    }
    if (close_idx < line_end && text[close_idx] == q) {
      if (cursor <= close_idx) {
        *out_start = inside ? (open_idx + 1) : open_idx;
        *out_end = inside ? close_idx : (close_idx + 1);
        return TRUE;
      }
      i = close_idx;
    }
  }
  return FALSE;
}

static gboolean
find_function_or_class_object(const char *text,
                              gsize       len,
                              gsize       cursor,
                              gboolean    inside,
                              gsize      *out_start,
                              gsize      *out_end)
{
  gsize body_start = 0;
  gsize body_end = 0;
  if (!find_balanced_pair(text, len, cursor, '{', '}', inside, &body_start, &body_end)) {
    return FALSE;
  }
  if (inside) {
    /* Trim leading newline and trailing whitespace before closing brace if multi-line */
    if (body_start < body_end && text[body_start] == '\n') {
      body_start++;
    }
    *out_start = body_start;
    *out_end = body_end;
    return TRUE;
  }

  /* For 'around' (m a f / m a c), extend start backward to the beginning of the signature/declaration */
  gsize sig_start = body_start;
  while (sig_start > 0 && (text[sig_start - 1] == ' ' || text[sig_start - 1] == '\t' ||
                           text[sig_start - 1] == '\n' || text[sig_start - 1] == '\r')) {
    sig_start--;
  }
  while (sig_start > 0 && text[sig_start - 1] != '\n' && text[sig_start - 1] != ';' &&
         text[sig_start - 1] != '}') {
    sig_start--;
  }
  /* Also include a return-type line directly above if it's C-style (e.g. `static void\nfunc_name(...)`) */
  if (sig_start > 1 && text[sig_start - 1] == '\n') {
    gsize prev_end = sig_start - 1;
    gsize prev_start = prev_end;
    while (prev_start > 0 && text[prev_start - 1] != '\n') {
      prev_start--;
    }
    gboolean has_ident = FALSE;
    gboolean ends_with_semi_or_brace = FALSE;
    for (gsize i = prev_start; i < prev_end; i++) {
      if (g_ascii_isalnum(text[i]) || text[i] == '_') {
        has_ident = TRUE;
      }
      if (text[i] == ';' || text[i] == '}' || text[i] == '{' || text[i] == '#') {
        ends_with_semi_or_brace = TRUE;
      }
    }
    if (has_ident && !ends_with_semi_or_brace) {
      sig_start = prev_start;
    }
  }

  *out_start = sig_start;
  *out_end = (body_end < len && text[body_end] == '\n') ? (body_end + 1) : body_end;
  return TRUE;
}

static gboolean
find_statement_or_paragraph(const char *text,
                            gsize       len,
                            gsize       cursor,
                            gboolean    inside,
                            gsize      *out_start,
                            gsize      *out_end)
{
  if (len == 0) {
    return FALSE;
  }
  gsize p = MIN(cursor, len - 1);
  gsize start = p;
  while (start > 0) {
    if (text[start - 1] == '\n' && start >= 2 && text[start - 2] == '\n') {
      break;
    }
    start--;
  }
  gsize end = p;
  while (end < len) {
    if (text[end] == '\n' && (end + 1 >= len || text[end + 1] == '\n')) {
      if (!inside && end + 1 < len) {
        end += 2;
      } else {
        end += 1;
      }
      break;
    }
    end++;
  }
  *out_start = start;
  *out_end = end;
  return (*out_end > *out_start);
}

gboolean
ide_find_text_object(const char *text,
                     gsize       cursor_byte,
                     gboolean    inside,
                     char        target,
                     gsize      *out_start_byte,
                     gsize      *out_end_byte)
{
  g_return_val_if_fail(out_start_byte != NULL, FALSE);
  g_return_val_if_fail(out_end_byte != NULL, FALSE);

  if (text == NULL || text[0] == '\0') {
    return FALSE;
  }
  gsize len = strlen(text);
  if (cursor_byte > len) {
    cursor_byte = len;
  }

  switch (target) {
    case 'b':
    case '{':
    case '}':
      return find_balanced_pair(text, len, cursor_byte, '{', '}', inside, out_start_byte, out_end_byte);
    case 'a':
    case '[':
    case ']':
      return find_balanced_pair(text, len, cursor_byte, '[', ']', inside, out_start_byte, out_end_byte);
    case 'p':
    case '(':
    case ')':
      return find_balanced_pair(text, len, cursor_byte, '(', ')', inside, out_start_byte, out_end_byte);
    case 'q':
    case '"':
    case '\'':
      return find_quote_object(text, len, cursor_byte, inside, out_start_byte, out_end_byte);
    case 'f':
    case 'c':
      return find_function_or_class_object(text, len, cursor_byte, inside, out_start_byte, out_end_byte);
    case 's':
      return find_statement_or_paragraph(text, len, cursor_byte, inside, out_start_byte, out_end_byte);
    default:
      return FALSE;
  }
}

typedef struct {
  const char *ptr;
  gsize       len;
} IdeLineSlice;

static GArray *
split_line_slices(const char *text)
{
  GArray *arr = g_array_new(FALSE, FALSE, sizeof(IdeLineSlice));
  if (text == NULL || text[0] == '\0') {
    return arr;
  }
  const char *p = text;
  for (;;) {
    const char *nl = strchr(p, '\n');
    if (nl == NULL) {
      IdeLineSlice sl = { p, strlen(p) };
      g_array_append_val(arr, sl);
      break;
    }
    IdeLineSlice sl = { p, (gsize)(nl - p) };
    g_array_append_val(arr, sl);
    p = nl + 1;
  }
  return arr;
}

static inline gboolean
line_slice_equal(const IdeLineSlice *a, const IdeLineSlice *b)
{
  return a->len == b->len && (a->len == 0 || memcmp(a->ptr, b->ptr, a->len) == 0);
}

IdeDiffState *
ide_compute_line_diffs(const char *old_text,
                       const char *new_text,
                       gsize      *out_line_count)
{
  g_return_val_if_fail(out_line_count != NULL, NULL);

  if (new_text == NULL) {
    *out_line_count = 0;
    return NULL;
  }

  g_autoptr(GArray) new_slices = split_line_slices(new_text);
  gsize n_new = new_slices->len;
  gsize out_n = (n_new == 0) ? 1 : n_new;
  *out_line_count = out_n;

  IdeDiffState *states = g_new0(IdeDiffState, out_n);
  if (old_text == NULL || n_new == 0) {
    if (old_text != NULL && old_text[0] != '\0' && n_new == 0) {
      states[0] = IDE_DIFF_MODIFIED;
    }
    return states;
  }

  g_autoptr(GArray) old_slices = split_line_slices(old_text);
  gsize n_old = old_slices->len;
  const IdeLineSlice *old_s = (const IdeLineSlice *)old_slices->data;
  const IdeLineSlice *new_s = (const IdeLineSlice *)new_slices->data;

  /* Fast two-pointer + lookahead line comparison over zero-copy slices */
  gsize i = 0;
  gsize j = 0;
  while (i < n_old && j < n_new) {
    if (line_slice_equal(&old_s[i], &new_s[j])) {
      states[j] = IDE_DIFF_NONE;
      i++;
      j++;
      continue;
    }

    /* Check if new_s[j..j+k] was inserted before old_s[i] */
    gssize found_new = -1;
    for (gsize k = 1; k <= 8 && (j + k) < n_new; k++) {
      if (line_slice_equal(&old_s[i], &new_s[j + k])) {
        found_new = (gssize)k;
        break;
      }
    }
    if (found_new > 0) {
      for (gssize k = 0; k < found_new; k++) {
        states[j + (gsize)k] = IDE_DIFF_ADDED;
      }
      j += (gsize)found_new;
      continue;
    }

    /* Check if old_s[i..i+k] was deleted before new_s[j] */
    gssize found_old = -1;
    for (gsize k = 1; k <= 8 && (i + k) < n_old; k++) {
      if (line_slice_equal(&old_s[i + k], &new_s[j])) {
        found_old = (gssize)k;
        break;
      }
    }
    if (found_old > 0) {
      states[j] = IDE_DIFF_DELETED;
      i += (gsize)found_old + 1;
      j++;
      continue;
    }

    /* Otherwise line j was modified in-place */
    states[j] = IDE_DIFF_MODIFIED;
    i++;
    j++;
  }

  while (j < n_new) {
    states[j++] = IDE_DIFF_ADDED;
  }

  return states;
}

char *
ide_format_unified_diff(const char *rel_path,
                        const char *old_text,
                        const char *new_text)
{
  const char *label = (rel_path != NULL && rel_path[0] != '\0') ? rel_path : "buffer";
  if (g_strcmp0(old_text ? old_text : "", new_text ? new_text : "") == 0) {
    return g_strdup("");
  }

  g_auto(GStrv) old_lines = g_strsplit(old_text ? old_text : "", "\n", -1);
  g_auto(GStrv) new_lines = g_strsplit(new_text ? new_text : "", "\n", -1);
  gsize n_old = g_strv_length(old_lines);
  gsize n_new = g_strv_length(new_lines);

  GString *out = g_string_new(NULL);
  g_string_append_printf(out, "--- a/%s\n+++ b/%s\n", label, label);

  gsize i = 0;
  gsize j = 0;
  while (i < n_old || j < n_new) {
    if (i < n_old && j < n_new && g_strcmp0(old_lines[i], new_lines[j]) == 0) {
      i++;
      j++;
      continue;
    }

    gsize hunk_old_start = i + 1;
    gsize hunk_new_start = j + 1;
    GString *body = g_string_new(NULL);
    gsize old_cnt = 0;
    gsize new_cnt = 0;

    if (i > 0 && j > 0) {
      g_string_append_printf(body, " %s\n", old_lines[i - 1]);
      hunk_old_start = i;
      hunk_new_start = j;
      old_cnt++;
      new_cnt++;
    }

    while (i < n_old || j < n_new) {
      if (i < n_old && j < n_new && g_strcmp0(old_lines[i], new_lines[j]) == 0) {
        g_string_append_printf(body, " %s\n", old_lines[i]);
        old_cnt++;
        new_cnt++;
        i++;
        j++;
        break;
      }

      /* Check if new_lines[j..j+k] was inserted before old_lines[i] */
      gssize sync_new = -1;
      if (i < n_old) {
        for (gsize k = 1; k <= 8 && (j + k) < n_new; k++) {
          if (g_strcmp0(old_lines[i], new_lines[j + k]) == 0) {
            sync_new = (gssize)k;
            break;
          }
        }
      }
      if (sync_new > 0) {
        for (gssize k = 0; k < sync_new; k++) {
          g_string_append_printf(body, "+%s\n", new_lines[j]);
          new_cnt++;
          j++;
        }
        continue;
      }

      /* Check if old_lines[i..i+k] was deleted before new_lines[j] */
      gssize sync_old = -1;
      if (j < n_new) {
        for (gsize k = 1; k <= 8 && (i + k) < n_old; k++) {
          if (g_strcmp0(old_lines[i + k], new_lines[j]) == 0) {
            sync_old = (gssize)k;
            break;
          }
        }
      }
      if (sync_old > 0) {
        for (gssize k = 0; k < sync_old; k++) {
          g_string_append_printf(body, "-%s\n", old_lines[i]);
          old_cnt++;
          i++;
        }
        continue;
      }

      if (i < n_old) {
        g_string_append_printf(body, "-%s\n", old_lines[i]);
        old_cnt++;
        i++;
      }
      if (j < n_new) {
        g_string_append_printf(body, "+%s\n", new_lines[j]);
        new_cnt++;
        j++;
      }
    }

    g_string_append_printf(out,
                           "@@ -%" G_GSIZE_FORMAT ",%" G_GSIZE_FORMAT " +%" G_GSIZE_FORMAT ",%" G_GSIZE_FORMAT " @@\n%s",
                           hunk_old_start,
                           old_cnt,
                           hunk_new_start,
                           new_cnt,
                           body->str);
    g_string_free(body, TRUE);
  }

  return g_string_free(out, FALSE);
}

char *
ide_resolve_alternate_path(const char *file_path)
{
  if (file_path == NULL || file_path[0] == '\0') {
    return NULL;
  }

  /* Go: foo_test.go <-> foo.go */
  if (g_str_has_suffix(file_path, "_test.go")) {
    gsize base_len = strlen(file_path) - strlen("_test.go");
    g_autofree char *prefix = g_strndup(file_path, base_len);
    return g_strconcat(prefix, ".go", NULL);
  }
  if (g_str_has_suffix(file_path, ".go")) {
    gsize base_len = strlen(file_path) - strlen(".go");
    g_autofree char *prefix = g_strndup(file_path, base_len);
    return g_strconcat(prefix, "_test.go", NULL);
  }

  /* C/C++ implementation -> header */
  static const char *const kImplExts[] = { ".c", ".cpp", ".cc", ".cxx", NULL };
  static const char *const kHdrExts[] = { ".h", ".hpp", ".hh", NULL };

  for (gsize i = 0; kImplExts[i] != NULL; i++) {
    if (g_str_has_suffix(file_path, kImplExts[i])) {
      gsize base_len = strlen(file_path) - strlen(kImplExts[i]);
      g_autofree char *prefix = g_strndup(file_path, base_len);
      for (gsize h = 0; kHdrExts[h] != NULL; h++) {
        char *cand = g_strconcat(prefix, kHdrExts[h], NULL);
        if (g_file_test(cand, G_FILE_TEST_EXISTS)) {
          return cand;
        }
        g_free(cand);
      }
      return g_strconcat(prefix, ".h", NULL);
    }
  }

  /* C/C++ header -> implementation */
  for (gsize h = 0; kHdrExts[h] != NULL; h++) {
    if (g_str_has_suffix(file_path, kHdrExts[h])) {
      gsize base_len = strlen(file_path) - strlen(kHdrExts[h]);
      g_autofree char *prefix = g_strndup(file_path, base_len);
      for (gsize i = 0; kImplExts[i] != NULL; i++) {
        char *cand = g_strconcat(prefix, kImplExts[i], NULL);
        if (g_file_test(cand, G_FILE_TEST_EXISTS)) {
          return cand;
        }
        g_free(cand);
      }
      return g_strconcat(prefix, ".c", NULL);
    }
  }

  return NULL;
}

gboolean
ide_save_file_atomic(const char  *path,
                     const char  *contents,
                     gssize       len,
                     GError     **error)
{
  g_return_val_if_fail(path != NULL && path[0] != '\0', FALSE);
  if (contents == NULL) {
    contents = "";
    len = 0;
  } else if (len < 0) {
    len = (gssize)strlen(contents);
  }

  g_autoptr(GFile) file = g_file_new_for_path(path);
  return g_file_replace_contents(file,
                                 contents,
                                 (gsize)len,
                                 NULL,
                                 FALSE,
                                 G_FILE_CREATE_NONE,
                                 NULL,
                                 NULL,
                                 error);
}

static void
rebuild_line_byte_lens_from_text(IdeBuffer *buf, const char *text)
{
  g_array_set_size(buf->line_byte_lens, 0);
  if (text == NULL || text[0] == '\0') {
    guint32 zero = 0;
    g_array_append_val(buf->line_byte_lens, zero);
    return;
  }
  const char *p = text;
  for (;;) {
    const char *nl = strchr(p, '\n');
    if (nl == NULL) {
      guint32 len = (guint32)strlen(p);
      g_array_append_val(buf->line_byte_lens, len);
      break;
    }
    guint32 len = (guint32)(nl - p + 1);
    g_array_append_val(buf->line_byte_lens, len);
    p = nl + 1;
  }
}

static gboolean
text_has_non_lf_linebreak(const char *text, gsize len)
{
  for (gsize i = 0; i < len; i++) {
    unsigned char c = (unsigned char)text[i];
    if (c == '\r' && (i + 1 >= len || text[i + 1] != '\n')) {
      return TRUE;
    }
    if (c == 0xE2 && i + 2 < len &&
        (unsigned char)text[i + 1] == 0x80 &&
        ((unsigned char)text[i + 2] == 0xA8 || (unsigned char)text[i + 2] == 0xA9)) {
      return TRUE;
    }
  }
  return FALSE;
}

static guint32
byte_offset_before_row(const GArray *line_byte_lens, guint32 row)
{
  const guint32 *lens = (const guint32 *)line_byte_lens->data;
  guint32 sum = 0;
  for (guint32 r = 0; r < row; r++) {
    sum += lens[r];
  }
  return sum;
}

static void
invalidate_pending_edits(IdeBuffer *buf)
{
  buf->pending_edits_invalid = TRUE;
  g_array_set_size(buf->pending_edits, 0);
}

static void
on_source_buffer_insert_text(GtkTextBuffer *tbuf G_GNUC_UNUSED,
                             GtkTextIter   *location,
                             gchar         *text,
                             gint           len,
                             gpointer       user_data)
{
  IdeBuffer *buf = user_data;
  if (buf == NULL || text == NULL) {
    return;
  }
  if (buf->suppress_edit_tracking || buf->pending_edits_invalid) {
    invalidate_pending_edits(buf);
    return;
  }

  gsize blen = (len < 0) ? strlen(text) : (gsize)len;
  if (blen == 0) {
    return;
  }
  if (text_has_non_lf_linebreak(text, blen)) {
    invalidate_pending_edits(buf);
    return;
  }

  gint row_i = gtk_text_iter_get_line(location);
  gint col_i = gtk_text_iter_get_line_index(location);
  if (row_i < 0 || col_i < 0 || (guint)row_i >= buf->line_byte_lens->len) {
    invalidate_pending_edits(buf);
    return;
  }

  guint32 row = (guint32)row_i;
  guint32 col = (guint32)col_i;
  guint32 old_line_len = g_array_index(buf->line_byte_lens, guint32, row);
  if (col > old_line_len) {
    invalidate_pending_edits(buf);
    return;
  }

  guint32 start_byte = byte_offset_before_row(buf->line_byte_lens, row) + col;

  /* Count newlines in inserted slice and update line_byte_lens. */
  guint32 nl_count = 0;
  gsize first_nl = 0;
  gsize last_nl = 0;
  for (gsize i = 0; i < blen; i++) {
    if (text[i] == '\n') {
      if (nl_count == 0) {
        first_nl = i;
      }
      last_nl = i;
      nl_count++;
    }
  }

  guint32 new_end_row;
  guint32 new_end_col;
  if (nl_count == 0) {
    new_end_row = row;
    new_end_col = col + (guint32)blen;
    g_array_index(buf->line_byte_lens, guint32, row) = old_line_len + (guint32)blen;
  } else {
    guint32 tail_len = old_line_len - col;
    g_array_index(buf->line_byte_lens, guint32, row) = col + (guint32)(first_nl + 1);

    g_autofree guint32 *new_lens = g_new(guint32, nl_count);
    guint32 idx = 0;
    gsize seg_start = first_nl + 1;
    for (gsize i = first_nl + 1; i < blen; i++) {
      if (text[i] == '\n') {
        new_lens[idx++] = (guint32)(i - seg_start + 1);
        seg_start = i + 1;
      }
    }
    new_lens[idx] = (guint32)(blen - seg_start) + tail_len;
    g_array_insert_vals(buf->line_byte_lens, row + 1, new_lens, nl_count);

    new_end_row = row + nl_count;
    new_end_col = (guint32)(blen - (last_nl + 1));
  }

  IdeTsEdit edit = {
    .start_byte   = start_byte,
    .old_end_byte = start_byte,
    .new_end_byte = start_byte + (guint32)blen,
    .start_row    = row,
    .start_col    = col,
    .old_end_row  = row,
    .old_end_col  = col,
    .new_end_row  = new_end_row,
    .new_end_col  = new_end_col,
  };
  g_array_append_val(buf->pending_edits, edit);
}

static void
on_source_buffer_delete_range(GtkTextBuffer *tbuf G_GNUC_UNUSED,
                              GtkTextIter   *start,
                              GtkTextIter   *end,
                              gpointer       user_data)
{
  IdeBuffer *buf = user_data;
  if (buf == NULL) {
    return;
  }
  if (buf->suppress_edit_tracking || buf->pending_edits_invalid) {
    invalidate_pending_edits(buf);
    return;
  }

  GtkTextIter s = *start;
  GtkTextIter e = *end;
  gtk_text_iter_order(&s, &e);

  gint s_row_i = gtk_text_iter_get_line(&s);
  gint s_col_i = gtk_text_iter_get_line_index(&s);
  gint e_row_i = gtk_text_iter_get_line(&e);
  gint e_col_i = gtk_text_iter_get_line_index(&e);
  if (s_row_i == e_row_i && s_col_i == e_col_i) {
    return;
  }
  if (s_row_i < 0 || s_col_i < 0 || e_row_i < 0 || e_col_i < 0 ||
      (guint)s_row_i >= buf->line_byte_lens->len ||
      (guint)e_row_i >= buf->line_byte_lens->len) {
    invalidate_pending_edits(buf);
    return;
  }

  guint32 s_row = (guint32)s_row_i;
  guint32 s_col = (guint32)s_col_i;
  guint32 e_row = (guint32)e_row_i;
  guint32 e_col = (guint32)e_col_i;
  guint32 s_line_len = g_array_index(buf->line_byte_lens, guint32, s_row);
  guint32 e_line_len = g_array_index(buf->line_byte_lens, guint32, e_row);
  if (s_col > s_line_len || e_col > e_line_len) {
    invalidate_pending_edits(buf);
    return;
  }

  /* Full-buffer replacement falls back to prefix/suffix diffing. */
  if (s_row == 0 && s_col == 0 &&
      e_row + 1 == buf->line_byte_lens->len && e_col == e_line_len) {
    invalidate_pending_edits(buf);
    return;
  }

  guint32 start_byte = byte_offset_before_row(buf->line_byte_lens, s_row) + s_col;
  guint32 old_end_byte = start_byte - s_col;
  const guint32 *lens = (const guint32 *)buf->line_byte_lens->data;
  for (guint32 r = s_row; r < e_row; r++) {
    old_end_byte += lens[r];
  }
  old_end_byte += e_col;

  if (s_row == e_row) {
    g_array_index(buf->line_byte_lens, guint32, s_row) = s_line_len - (e_col - s_col);
  } else {
    guint32 tail_len = e_line_len - e_col;
    g_array_index(buf->line_byte_lens, guint32, s_row) = s_col + tail_len;
    g_array_remove_range(buf->line_byte_lens, s_row + 1, e_row - s_row);
  }

  IdeTsEdit edit = {
    .start_byte   = start_byte,
    .old_end_byte = old_end_byte,
    .new_end_byte = start_byte,
    .start_row    = s_row,
    .start_col    = s_col,
    .old_end_row  = e_row,
    .old_end_col  = e_col,
    .new_end_row  = s_row,
    .new_end_col  = s_col,
  };
  g_array_append_val(buf->pending_edits, edit);
}

static void
ide_buffer_run_highlight_now(IdeBuffer *buf)
{
  if (buf == NULL || buf->source_buf == NULL) {
    return;
  }

  const IdeTsEdit *edits = NULL;
  gsize n_edits = 0;
  if (!buf->pending_edits_invalid && buf->pending_edits != NULL && buf->pending_edits->len > 0) {
    edits = (const IdeTsEdit *)buf->pending_edits->data;
    n_edits = buf->pending_edits->len;
  }

  ide_highlight_source_buffer_with_edits(buf->source_buf,
                                         buf->file_path,
                                         buf->scheme_id,
                                         edits,
                                         n_edits);

  if (buf->pending_edits_invalid) {
    g_autofree char *cur = ide_buffer_get_text(buf);
    rebuild_line_byte_lens_from_text(buf, cur);
    buf->pending_edits_invalid = FALSE;
  }
  if (buf->pending_edits != NULL) {
    g_array_set_size(buf->pending_edits, 0);
  }
  buf->highlight_dirty = FALSE;
}

static gboolean
on_highlight_coalesced(gpointer user_data)
{
  IdeBuffer *buf = user_data;
  buf->highlight_source_id = 0;
  ide_buffer_run_highlight_now(buf);
  return G_SOURCE_REMOVE;
}

void
ide_buffer_flush_highlight(IdeBuffer *buf)
{
  if (buf == NULL || buf->source_buf == NULL) {
    return;
  }
  g_clear_handle_id(&buf->highlight_source_id, g_source_remove);
  if (buf->highlight_dirty || ide_highlight_ts_is_evicted(buf->source_buf, buf->file_path)) {
    ide_buffer_run_highlight_now(buf);
  } else {
    ide_highlight_touch_ts(buf->source_buf);
  }
}

static void
on_source_buffer_text_changed(GtkTextBuffer *tbuf, gpointer user_data)
{
  (void)tbuf;
  IdeBuffer *buf = user_data;
  if (buf == NULL || buf->source_buf == NULL) {
    return;
  }
  buf->highlight_dirty = TRUE;
  if (buf->highlight_source_id == 0) {
    buf->highlight_source_id = g_idle_add_full(G_PRIORITY_DEFAULT_IDLE,
                                               on_highlight_coalesced,
                                               buf,
                                               NULL);
  }
}

void
ide_buffer_set_style_scheme(IdeBuffer *buf, const char *scheme_id)
{
  if (buf == NULL || buf->source_buf == NULL) {
    return;
  }

  const char *wanted = (scheme_id && scheme_id[0] != '\0') ? scheme_id : "kajo-metro-dark";
  /* `scheme_id` may alias buf->scheme_id (ide_buffer_apply_style_and_language
   * passes it back in), so duplicate before freeing the old value. */
  char *new_id = g_strdup(wanted);
  g_free(buf->scheme_id);
  buf->scheme_id = new_id;
  wanted = buf->scheme_id;

  GtkSourceStyleScheme *scheme = ide_resolve_style_scheme(wanted);
  if (scheme != NULL) {
    gtk_source_buffer_set_style_scheme(buf->source_buf, scheme);
  }

  /* Update the 11 syntax tags in-place without forcing a Tree-sitter re-parse
   * of unchanged text or thrashing the LRU cache on inactive tabs. */
  ide_syntax_update_scheme_tags(buf->source_buf, buf->scheme_id);
}

static void
ide_buffer_apply_style_and_language(IdeBuffer *buf)
{
  if (buf->source_buf == NULL) {
    return;
  }

  if (buf->file_path != NULL) {
    GtkSourceLanguageManager *lm = gtk_source_language_manager_get_default();
    GtkSourceLanguage *lang = gtk_source_language_manager_guess_language(lm, buf->file_path, NULL);
    if (lang != NULL) {
      gtk_source_buffer_set_language(buf->source_buf, lang);
    }
  }

  ide_buffer_set_style_scheme(buf, buf->scheme_id ? buf->scheme_id : "kajo-metro-dark");
}

static gboolean
on_file_monitor_debounced(gpointer user_data)
{
  IdeBuffer *buf = user_data;
  buf->monitor_debounce_id = 0;

  if (buf->saving_internally || buf->file_path == NULL) {
    return G_SOURCE_REMOVE;
  }

  /* Compare disk content against our baseline first. This filters out async
   * inotify echoes from our own ide_buffer_save() and no-op touches without
   * ever wiping the GTK undo stack or firing spurious reload notifications. */
  g_autofree char *contents = NULL;
  gsize len = 0;
  if (!g_file_get_contents(buf->file_path, &contents, &len, NULL)) {
    return G_SOURCE_REMOVE;
  }
  g_autofree char *valid_utf8 = NULL;
  const char *disk_text = contents;
  if (!g_utf8_validate(contents, (gssize)len, NULL)) {
    valid_utf8 = g_utf8_make_valid(contents, (gssize)len);
    disk_text = valid_utf8;
  }
  if (buf->disk_baseline != NULL && g_strcmp0(disk_text, buf->disk_baseline) == 0) {
    return G_SOURCE_REMOVE;
  }

  if (ide_buffer_get_modified(buf)) {
    /* Dirty buffer protection: never overwrite unsaved user edits */
    buf->collision = TRUE;
    if (buf->external_cb != NULL) {
      buf->external_cb(buf, FALSE, buf->external_cb_data);
    }
    return G_SOURCE_REMOVE;
  }

  /* Record pre-agent snapshot if not already recorded before hot-reloading */
  if (buf->agent_snapshot == NULL && buf->disk_baseline != NULL) {
    buf->agent_snapshot = g_strdup(buf->disk_baseline);
  }

  if (ide_buffer_load_from_disk(buf, NULL)) {
    buf->external_reloaded = TRUE;
    buf->collision = FALSE;
    if (buf->external_cb != NULL) {
      buf->external_cb(buf, TRUE, buf->external_cb_data);
    }
  }
  return G_SOURCE_REMOVE;
}

static void
on_file_monitor_changed(GFileMonitor      *monitor,
                        GFile             *file,
                        GFile             *other_file,
                        GFileMonitorEvent  event_type,
                        gpointer           user_data)
{
  (void)monitor;
  (void)file;
  (void)other_file;
  IdeBuffer *buf = user_data;
  if (buf->saving_internally) {
    return;
  }
  if (event_type != G_FILE_MONITOR_EVENT_CHANGED &&
      event_type != G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT &&
      event_type != G_FILE_MONITOR_EVENT_CREATED &&
      event_type != G_FILE_MONITOR_EVENT_MOVED_IN) {
    return;
  }

  /* Coalesce atomic-rename / write bursts (CREATED + CHANGED + DONE_HINT). */
  g_clear_handle_id(&buf->monitor_debounce_id, g_source_remove);
  buf->monitor_debounce_id = g_timeout_add(120, on_file_monitor_debounced, buf);
}

IdeBuffer *
ide_buffer_new(const char *file_path)
{
  IdeBuffer *buf = g_new0(IdeBuffer, 1);
  buf->source_buf = gtk_source_buffer_new(NULL);
  buf->scheme_id = g_strdup("kajo-metro-dark");
  gtk_source_buffer_set_highlight_syntax(buf->source_buf, FALSE);
  gtk_source_buffer_set_highlight_matching_brackets(buf->source_buf, TRUE);
  buf->line_byte_lens = g_array_new(FALSE, FALSE, sizeof(guint32));
  guint32 init_line_len = 0;
  g_array_append_val(buf->line_byte_lens, init_line_len);
  buf->pending_edits = g_array_new(FALSE, FALSE, sizeof(IdeTsEdit));

  buf->insert_text_handler_id = g_signal_connect(buf->source_buf,
                                                 "insert-text",
                                                 G_CALLBACK(on_source_buffer_insert_text),
                                                 buf);
  buf->delete_range_handler_id = g_signal_connect(buf->source_buf,
                                                  "delete-range",
                                                  G_CALLBACK(on_source_buffer_delete_range),
                                                  buf);
  buf->changed_handler_id = g_signal_connect(buf->source_buf,
                                             "changed",
                                             G_CALLBACK(on_source_buffer_text_changed),
                                             buf);

  buf->breakpoints = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_free);
  buf->diagnostics = g_ptr_array_new_with_free_func(ide_diagnostic_free);
  buf->line_diagnostics = g_hash_table_new(g_direct_hash, g_direct_equal);

  if (file_path != NULL && file_path[0] != '\0') {
    buf->file = g_file_new_for_path(file_path);
    buf->file_path = g_file_get_path(buf->file);
    if (buf->file_path == NULL) {
      buf->file_path = g_strdup(file_path);
    }
    buf->title = g_path_get_basename(buf->file_path);
    buf->monitor = g_file_monitor_file(buf->file, G_FILE_MONITOR_NONE, NULL, NULL);
    if (buf->monitor != NULL) {
      buf->monitor_handler_id = g_signal_connect(buf->monitor,
                                                 "changed",
                                                 G_CALLBACK(on_file_monitor_changed),
                                                 buf);
    }
  } else {
    buf->title = g_strdup("[No Name]");
  }

  ide_buffer_apply_style_and_language(buf);
  return buf;
}

void
ide_buffer_set_destroy_notify(IdeBuffer *buf, IdeBufferDestroyNotify notify, gpointer user_data)
{
  g_return_if_fail(buf != NULL);
  buf->destroy_notify = notify;
  buf->destroy_notify_data = user_data;
}

void
ide_buffer_free(IdeBuffer *buf)
{
  if (buf == NULL) {
    return;
  }
  if (buf->destroy_notify != NULL) {
    IdeBufferDestroyNotify notify = buf->destroy_notify;
    buf->destroy_notify = NULL;
    notify(buf, buf->destroy_notify_data);
  }
  g_clear_handle_id(&buf->monitor_debounce_id, g_source_remove);
  g_clear_handle_id(&buf->highlight_source_id, g_source_remove);
  g_clear_handle_id(&buf->diff_timer_id, g_source_remove);
  if (buf->monitor != NULL) {
    if (buf->monitor_handler_id != 0) {
      g_signal_handler_disconnect(buf->monitor, buf->monitor_handler_id);
    }
    g_file_monitor_cancel(buf->monitor);
    g_clear_object(&buf->monitor);
  }
  if (buf->source_buf != NULL) {
    if (buf->insert_text_handler_id != 0) {
      g_signal_handler_disconnect(buf->source_buf, buf->insert_text_handler_id);
      buf->insert_text_handler_id = 0;
    }
    if (buf->delete_range_handler_id != 0) {
      g_signal_handler_disconnect(buf->source_buf, buf->delete_range_handler_id);
      buf->delete_range_handler_id = 0;
    }
    if (buf->changed_handler_id != 0) {
      g_signal_handler_disconnect(buf->source_buf, buf->changed_handler_id);
      buf->changed_handler_id = 0;
    }
  }
  g_clear_object(&buf->file);
  g_clear_object(&buf->source_buf);
  g_clear_pointer(&buf->line_byte_lens, g_array_unref);
  g_clear_pointer(&buf->pending_edits, g_array_unref);
  g_free(buf->file_path);
  g_free(buf->title);
  g_free(buf->scheme_id);
  g_free(buf->disk_baseline);
  g_free(buf->agent_snapshot);
  g_clear_pointer(&buf->breakpoints, g_hash_table_destroy);
  g_clear_pointer(&buf->line_diagnostics, g_hash_table_destroy);
  g_clear_pointer(&buf->diagnostics, g_ptr_array_unref);
  g_free(buf->line_diffs);
  g_free(buf);
}

GtkSourceBuffer *
ide_buffer_get_source_buffer(IdeBuffer *buf)
{
  g_return_val_if_fail(buf != NULL, NULL);
  return buf->source_buf;
}

const char *
ide_buffer_get_file_path(const IdeBuffer *buf)
{
  g_return_val_if_fail(buf != NULL, NULL);
  return buf->file_path;
}

const char *
ide_buffer_get_title(const IdeBuffer *buf)
{
  g_return_val_if_fail(buf != NULL, "[No Name]");
  return buf->title;
}

char *
ide_buffer_get_text(IdeBuffer *buf)
{
  g_return_val_if_fail(buf != NULL && buf->source_buf != NULL, g_strdup(""));
  GtkTextIter start;
  GtkTextIter end;
  gtk_text_buffer_get_bounds(GTK_TEXT_BUFFER(buf->source_buf), &start, &end);
  return gtk_text_buffer_get_text(GTK_TEXT_BUFFER(buf->source_buf), &start, &end, FALSE);
}

void
ide_buffer_set_text(IdeBuffer *buf, const char *text)
{
  g_return_if_fail(buf != NULL && buf->source_buf != NULL);
  const char *safe = text ? text : "";
  GtkTextBuffer *tbuf = GTK_TEXT_BUFFER(buf->source_buf);
  GtkTextIter start, end;
  buf->suppress_edit_tracking = TRUE;
  gtk_text_buffer_begin_user_action(tbuf);
  gtk_text_buffer_get_bounds(tbuf, &start, &end);
  gtk_text_buffer_delete(tbuf, &start, &end);
  gtk_text_buffer_get_start_iter(tbuf, &start);
  gtk_text_buffer_insert(tbuf, &start, safe, -1);
  gtk_text_buffer_end_user_action(tbuf);
  buf->suppress_edit_tracking = FALSE;
  invalidate_pending_edits(buf);
  rebuild_line_byte_lens_from_text(buf, safe);
  buf->pending_edits_invalid = FALSE;
  ide_buffer_flush_highlight(buf);
  ide_buffer_recompute_diffs(buf);
}

gboolean
ide_buffer_load_from_disk(IdeBuffer *buf, GError **error)
{
  g_return_val_if_fail(buf != NULL, FALSE);
  if (buf->file_path == NULL) {
    return FALSE;
  }

  g_autofree char *contents = NULL;
  gsize len = 0;
  if (!g_file_get_contents(buf->file_path, &contents, &len, error)) {
    return FALSE;
  }

  /* Ensure valid UTF-8 for GtkTextBuffer */
  g_autofree char *valid_utf8 = NULL;
  const char *text_to_set = contents;
  if (!g_utf8_validate(contents, (gssize)len, NULL)) {
    valid_utf8 = g_utf8_make_valid(contents, (gssize)len);
    text_to_set = valid_utf8;
  }

  GtkTextBuffer *tbuf = GTK_TEXT_BUFFER(buf->source_buf);
  GtkTextIter saved_it;
  gtk_text_buffer_get_iter_at_mark(tbuf, &saved_it, gtk_text_buffer_get_insert(tbuf));
  int saved_line = gtk_text_iter_get_line(&saved_it);
  int saved_col = gtk_text_iter_get_line_offset(&saved_it);

  buf->suppress_edit_tracking = TRUE;
  gtk_text_buffer_begin_irreversible_action(tbuf);
  gtk_text_buffer_set_text(tbuf, text_to_set, -1);
  gtk_text_buffer_end_irreversible_action(tbuf);
  buf->suppress_edit_tracking = FALSE;
  invalidate_pending_edits(buf);
  rebuild_line_byte_lens_from_text(buf, text_to_set);
  buf->pending_edits_invalid = FALSE;
  gtk_text_buffer_set_modified(tbuf, FALSE);

  /* Preserve cursor line & column clamped to the reloaded file bounds. */
  int max_line = MAX(0, gtk_text_buffer_get_line_count(tbuf) - 1);
  int target_line = CLAMP(saved_line, 0, max_line);
  GtkTextIter restored;
  gtk_text_buffer_get_iter_at_line_offset(tbuf, &restored, target_line, 0);
  if (saved_col > 0) {
    GtkTextIter line_end = restored;
    if (!gtk_text_iter_ends_line(&line_end)) {
      gtk_text_iter_forward_to_line_end(&line_end);
    }
    int max_col = gtk_text_iter_get_line_offset(&line_end);
    gtk_text_iter_set_line_offset(&restored, MIN(saved_col, max_col));
  }
  gtk_text_buffer_place_cursor(tbuf, &restored);

  g_free(buf->disk_baseline);
  buf->disk_baseline = g_strdup(text_to_set);
  buf->collision = FALSE;
  ide_buffer_flush_highlight(buf);
  ide_buffer_recompute_diffs(buf);
  return TRUE;
}

gboolean
ide_buffer_save(IdeBuffer *buf, GError **error)
{
  g_return_val_if_fail(buf != NULL, FALSE);
  if (buf->file_path == NULL) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_FILENAME, "Buffer has no file path");
    return FALSE;
  }

  g_autofree char *text = ide_buffer_get_text(buf);
  buf->saving_internally = TRUE;
  gboolean ok = ide_save_file_atomic(buf->file_path, text, -1, error);
  buf->saving_internally = FALSE;

  if (ok) {
    gtk_text_buffer_set_modified(GTK_TEXT_BUFFER(buf->source_buf), FALSE);
    g_free(buf->disk_baseline);
    buf->disk_baseline = g_strdup(text);
    buf->collision = FALSE;
    ide_buffer_recompute_diffs(buf);
  }
  return ok;
}

gboolean
ide_buffer_save_as(IdeBuffer *buf, const char *new_path, GError **error)
{
  g_return_val_if_fail(buf != NULL, FALSE);
  if (new_path == NULL || new_path[0] == '\0') {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_FILENAME, "Target file path is empty");
    return FALSE;
  }

  /* Copy before mutating buf->file_path in case new_path aliases it. */
  g_autofree char *target_copy = g_strdup(new_path);
  g_autofree char *text = ide_buffer_get_text(buf);

  buf->saving_internally = TRUE;
  gboolean ok = ide_save_file_atomic(target_copy, text, -1, error);
  buf->saving_internally = FALSE;
  if (!ok) {
    return FALSE;
  }

  /* Detach any previous file monitor before rebinding to the new path. */
  g_clear_handle_id(&buf->monitor_debounce_id, g_source_remove);
  if (buf->monitor != NULL) {
    if (buf->monitor_handler_id != 0) {
      g_signal_handler_disconnect(buf->monitor, buf->monitor_handler_id);
      buf->monitor_handler_id = 0;
    }
    g_file_monitor_cancel(buf->monitor);
    g_clear_object(&buf->monitor);
  }
  g_clear_object(&buf->file);

  buf->file = g_file_new_for_path(target_copy);
  g_free(buf->file_path);
  buf->file_path = g_file_get_path(buf->file);
  if (buf->file_path == NULL) {
    buf->file_path = g_strdup(target_copy);
  }
  g_free(buf->title);
  buf->title = g_path_get_basename(buf->file_path);

  buf->monitor = g_file_monitor_file(buf->file, G_FILE_MONITOR_NONE, NULL, NULL);
  if (buf->monitor != NULL) {
    buf->monitor_handler_id = g_signal_connect(buf->monitor,
                                               "changed",
                                               G_CALLBACK(on_file_monitor_changed),
                                               buf);
  }

  gtk_text_buffer_set_modified(GTK_TEXT_BUFFER(buf->source_buf), FALSE);
  g_free(buf->disk_baseline);
  buf->disk_baseline = g_strdup(text);
  buf->collision = FALSE;

  ide_buffer_apply_style_and_language(buf);
  ide_buffer_flush_highlight(buf);
  ide_buffer_recompute_diffs(buf);
  return TRUE;
}

gboolean
ide_buffer_get_modified(const IdeBuffer *buf)
{
  g_return_val_if_fail(buf != NULL && buf->source_buf != NULL, FALSE);
  return gtk_text_buffer_get_modified(GTK_TEXT_BUFFER(buf->source_buf));
}

void
ide_buffer_set_modified(IdeBuffer *buf, gboolean modified)
{
  g_return_if_fail(buf != NULL && buf->source_buf != NULL);
  gtk_text_buffer_set_modified(GTK_TEXT_BUFFER(buf->source_buf), modified);
}

gboolean
ide_buffer_get_external_reloaded(const IdeBuffer *buf)
{
  g_return_val_if_fail(buf != NULL, FALSE);
  return buf->external_reloaded;
}

void
ide_buffer_clear_external_reloaded(IdeBuffer *buf)
{
  g_return_if_fail(buf != NULL);
  buf->external_reloaded = FALSE;
}

gboolean
ide_buffer_get_collision(const IdeBuffer *buf)
{
  g_return_val_if_fail(buf != NULL, FALSE);
  return buf->collision;
}

void
ide_buffer_set_collision(IdeBuffer *buf, gboolean collision)
{
  g_return_if_fail(buf != NULL);
  buf->collision = collision;
}

const char *
ide_buffer_get_disk_baseline(const IdeBuffer *buf)
{
  g_return_val_if_fail(buf != NULL, NULL);
  return buf->disk_baseline;
}

void
ide_buffer_clear_collision(IdeBuffer *buf)
{
  g_return_if_fail(buf != NULL);
  buf->collision = FALSE;
  if (buf->file_path != NULL) {
    g_autofree char *contents = NULL;
    gsize len = 0;
    if (g_file_get_contents(buf->file_path, &contents, &len, NULL)) {
      g_autofree char *valid_utf8 = NULL;
      const char *disk_text = contents;
      if (!g_utf8_validate(contents, (gssize)len, NULL)) {
        valid_utf8 = g_utf8_make_valid(contents, (gssize)len);
        disk_text = valid_utf8;
      }
      g_free(buf->disk_baseline);
      buf->disk_baseline = g_strdup(disk_text);
    }
  }
}

void
ide_buffer_set_external_change_callback(IdeBuffer                *buf,
                                        IdeBufferExternalChangeCb cb,
                                        gpointer                  user_data)
{
  g_return_if_fail(buf != NULL);
  buf->external_cb = cb;
  buf->external_cb_data = user_data;
}

gboolean
ide_buffer_has_breakpoint(const IdeBuffer *buf, guint line_1based)
{
  g_return_val_if_fail(buf != NULL, FALSE);
  return g_hash_table_contains(buf->breakpoints, GUINT_TO_POINTER(line_1based));
}

gboolean
ide_buffer_toggle_breakpoint(IdeBuffer *buf, guint line_1based)
{
  g_return_val_if_fail(buf != NULL, FALSE);
  if (line_1based == 0) {
    return FALSE;
  }
  gpointer key = GUINT_TO_POINTER(line_1based);
  if (g_hash_table_contains(buf->breakpoints, key)) {
    g_hash_table_remove(buf->breakpoints, key);
    return FALSE;
  }
  g_hash_table_insert(buf->breakpoints, key, g_strdup(""));
  return TRUE;
}

const char *
ide_buffer_get_breakpoint_condition(const IdeBuffer *buf, guint line_1based)
{
  g_return_val_if_fail(buf != NULL, NULL);
  if (line_1based == 0) {
    return NULL;
  }
  const char *cond = g_hash_table_lookup(buf->breakpoints, GUINT_TO_POINTER(line_1based));
  if (cond == NULL || cond[0] == '\0') {
    return NULL;
  }
  return cond;
}

gboolean
ide_buffer_has_breakpoint_condition(const IdeBuffer *buf, guint line_1based)
{
  return ide_buffer_get_breakpoint_condition(buf, line_1based) != NULL;
}

void
ide_buffer_set_breakpoint_condition(IdeBuffer  *buf,
                                    guint       line_1based,
                                    const char *condition)
{
  g_return_if_fail(buf != NULL);
  if (line_1based == 0) {
    return;
  }
  gpointer key = GUINT_TO_POINTER(line_1based);
  g_autofree char *trimmed = (condition != NULL) ? g_strstrip(g_strdup(condition)) : NULL;
  if (trimmed != NULL && trimmed[0] != '\0') {
    g_hash_table_replace(buf->breakpoints, key, g_steal_pointer(&trimmed));
  } else if (g_hash_table_contains(buf->breakpoints, key)) {
    g_hash_table_replace(buf->breakpoints, key, g_strdup(""));
  }
}

static gint
cmp_guint(gconstpointer a, gconstpointer b)
{
  guint ua = *(const guint *)a;
  guint ub = *(const guint *)b;
  return (ua > ub) - (ua < ub);
}

GArray *
ide_buffer_get_breakpoints(const IdeBuffer *buf)
{
  g_return_val_if_fail(buf != NULL, NULL);
  GArray *arr = g_array_new(FALSE, FALSE, sizeof(guint));
  GHashTableIter iter;
  gpointer key = NULL;
  g_hash_table_iter_init(&iter, buf->breakpoints);
  while (g_hash_table_iter_next(&iter, &key, NULL)) {
    guint line = GPOINTER_TO_UINT(key);
    g_array_append_val(arr, line);
  }
  g_array_sort(arr, cmp_guint);
  return arr;
}

void
ide_buffer_clear_diagnostics(IdeBuffer *buf)
{
  g_return_if_fail(buf != NULL);
  if (buf->line_diagnostics != NULL) {
    g_hash_table_remove_all(buf->line_diagnostics);
  }
  g_ptr_array_set_size(buf->diagnostics, 0);
}

void
ide_buffer_add_diagnostic(IdeBuffer      *buf,
                          guint           line_1based,
                          guint           col_1based,
                          IdeDiagSeverity severity,
                          const char     *message,
                          const char     *source)
{
  g_return_if_fail(buf != NULL);
  IdeDiagnostic *d = g_new0(IdeDiagnostic, 1);
  d->line = MAX(1u, line_1based);
  d->col = MAX(1u, col_1based);
  d->severity = severity;
  d->message = g_strdup(message ? message : "");
  d->source = g_strdup(source ? source : "lsp");
  g_ptr_array_add(buf->diagnostics, d);

  if (buf->line_diagnostics != NULL) {
    gpointer key = GUINT_TO_POINTER(d->line);
    const IdeDiagnostic *cur = g_hash_table_lookup(buf->line_diagnostics, key);
    if (cur == NULL || d->severity > cur->severity) {
      g_hash_table_insert(buf->line_diagnostics, key, d);
    }
  }
}

const GPtrArray *
ide_buffer_get_diagnostics(const IdeBuffer *buf)
{
  g_return_val_if_fail(buf != NULL, NULL);
  return buf->diagnostics;
}

const IdeDiagnostic *
ide_buffer_get_line_diagnostic(const IdeBuffer *buf, guint line_1based)
{
  g_return_val_if_fail(buf != NULL, NULL);
  if (line_1based == 0 || buf->line_diagnostics == NULL) {
    return NULL;
  }
  return g_hash_table_lookup(buf->line_diagnostics, GUINT_TO_POINTER(line_1based));
}

void
ide_buffer_set_dap_pc_line(IdeBuffer *buf, guint line_1based)
{
  g_return_if_fail(buf != NULL);
  buf->dap_pc_line = line_1based;
}

guint
ide_buffer_get_dap_pc_line(const IdeBuffer *buf)
{
  g_return_val_if_fail(buf != NULL, 0);
  return buf->dap_pc_line;
}

static gboolean
on_diff_recompute_timer(gpointer user_data)
{
  IdeBuffer *buf = user_data;
  buf->diff_timer_id = 0;
  ide_buffer_recompute_diffs(buf);
  return G_SOURCE_REMOVE;
}

void
ide_buffer_schedule_diff_recompute(IdeBuffer *buf)
{
  g_return_if_fail(buf != NULL);
  g_clear_handle_id(&buf->diff_timer_id, g_source_remove);
  buf->diff_timer_id = g_timeout_add(100, on_diff_recompute_timer, buf);
}

void
ide_buffer_set_diff_updated_callback(IdeBuffer             *buf,
                                     IdeBufferDiffUpdatedCb cb,
                                     gpointer               user_data)
{
  g_return_if_fail(buf != NULL);
  buf->diff_updated_cb = cb;
  buf->diff_updated_data = user_data;
}

void
ide_buffer_recompute_diffs(IdeBuffer *buf)
{
  g_return_if_fail(buf != NULL);
  g_clear_handle_id(&buf->diff_timer_id, g_source_remove);
  g_autofree char *cur = ide_buffer_get_text(buf);
  const char *base = (buf->agent_snapshot != NULL) ? buf->agent_snapshot : buf->disk_baseline;

  g_free(buf->line_diffs);
  buf->line_diffs = ide_compute_line_diffs(base, cur, &buf->line_diffs_len);

  if (buf->agent_snapshot != NULL && buf->line_diffs != NULL) {
    for (gsize i = 0; i < buf->line_diffs_len; i++) {
      if (buf->line_diffs[i] != IDE_DIFF_NONE) {
        buf->line_diffs[i] = IDE_DIFF_AGENT;
      }
    }
  }

  if (buf->diff_updated_cb != NULL) {
    buf->diff_updated_cb(buf, buf->diff_updated_data);
  }
}

IdeDiffState
ide_buffer_get_line_diff(const IdeBuffer *buf, guint line_1based)
{
  g_return_val_if_fail(buf != NULL, IDE_DIFF_NONE);
  if (line_1based == 0 || buf->line_diffs == NULL || (gsize)line_1based > buf->line_diffs_len) {
    return IDE_DIFF_NONE;
  }
  return buf->line_diffs[line_1based - 1];
}

void
ide_buffer_record_agent_snapshot(IdeBuffer *buf)
{
  g_return_if_fail(buf != NULL);
  if (buf->agent_snapshot == NULL) {
    buf->agent_snapshot = ide_buffer_get_text(buf);
  }
}

gboolean
ide_buffer_has_agent_changes(const IdeBuffer *buf)
{
  g_return_val_if_fail(buf != NULL, FALSE);
  if (buf->agent_snapshot == NULL) {
    return FALSE;
  }
  g_autofree char *cur = ide_buffer_get_text((IdeBuffer *)buf);
  return g_strcmp0(buf->agent_snapshot, cur) != 0;
}

const char *
ide_buffer_get_agent_snapshot(const IdeBuffer *buf)
{
  g_return_val_if_fail(buf != NULL, NULL);
  return buf->agent_snapshot;
}

void
ide_buffer_accept_agent_changes(IdeBuffer *buf)
{
  g_return_if_fail(buf != NULL);
  g_clear_pointer(&buf->agent_snapshot, g_free);
  ide_buffer_recompute_diffs(buf);
}

gboolean
ide_buffer_revert_agent_changes(IdeBuffer *buf, GError **error)
{
  g_return_val_if_fail(buf != NULL, FALSE);
  if (buf->agent_snapshot == NULL) {
    return TRUE;
  }
  ide_buffer_set_text(buf, buf->agent_snapshot);
  g_clear_pointer(&buf->agent_snapshot, g_free);
  if (buf->file_path != NULL) {
    return ide_buffer_save(buf, error);
  }
  return TRUE;
}
