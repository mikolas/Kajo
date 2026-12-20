#include "../src/ide/ide_buffer.h"
#include "../src/ide/ide_fsm.h"
#include "../src/ide/ide_gutter.h"
#include "../src/ide/ide_picker.h"
#include "../src/ide/ide_search.h"
#include "../src/ide/ide_tree.h"

#include <glib.h>
#include <glib/gstdio.h>
#include <string.h>

extern gboolean ide_gutter_line_has_fold_start(IdeBuffer *ide_buf, guint line_0based);
extern guint    ide_picker_get_item_count_for_test(const IdePicker *picker);
extern guint    ide_picker_get_filtered_count_for_test(const IdePicker *picker);
extern guint64  ide_picker_get_preview_read_count_for_test(const IdePicker *picker);
extern char    *ide_picker_dup_preview_text_for_test(const IdePicker *picker);
extern gboolean ide_picker_is_walk_in_flight_for_test(const IdePicker *picker);
extern guint    ide_tree_get_entry_count_for_test(const IdeTree *tree);
extern gboolean ide_tree_has_entry_named_for_test(const IdeTree *tree, const char *rel_path);
extern guint    ide_tree_get_monitor_count_for_test(const IdeTree *tree);

static void
test_utf8_utf16_lsp_coordinates(void)
{
  /* "int ö = 🚀; x"
   * "int " = 4 bytes, 4 utf16
   * "ö"    = 2 bytes (C3 B6), 1 utf16 -> byte 6, utf16 5
   * " = "  = 3 bytes, 3 utf16         -> byte 9, utf16 8
   * "🚀"   = 4 bytes (F0 9F 9A 80), 2 utf16 (surrogate pair) -> byte 13, utf16 10
   * "; x"  = 3 bytes, 3 utf16         -> byte 16, utf16 13
   */
  const char *line = "int \xC3\xB6 = \xF0\x9F\x9A\x80; x";

  g_assert_cmpuint(ide_utf8_byte_to_utf16_col(line, 0), ==, 0);
  g_assert_cmpuint(ide_utf8_byte_to_utf16_col(line, 4), ==, 4);
  g_assert_cmpuint(ide_utf8_byte_to_utf16_col(line, 6), ==, 5);
  g_assert_cmpuint(ide_utf8_byte_to_utf16_col(line, 9), ==, 8);
  g_assert_cmpuint(ide_utf8_byte_to_utf16_col(line, 13), ==, 10);
  g_assert_cmpuint(ide_utf8_byte_to_utf16_col(line, 16), ==, 13);

  g_assert_cmpuint((guint)ide_utf16_col_to_utf8_byte(line, 0), ==, 0);
  g_assert_cmpuint((guint)ide_utf16_col_to_utf8_byte(line, 4), ==, 4);
  g_assert_cmpuint((guint)ide_utf16_col_to_utf8_byte(line, 5), ==, 6);
  g_assert_cmpuint((guint)ide_utf16_col_to_utf8_byte(line, 8), ==, 9);
  g_assert_cmpuint((guint)ide_utf16_col_to_utf8_byte(line, 10), ==, 13);
  g_assert_cmpuint((guint)ide_utf16_col_to_utf8_byte(line, 13), ==, 16);
}

static void
test_nordic_structural_text_objects(void)
{
  const char *code =
      "static int\n"
      "compute_sum(int a, int b)\n"
      "{\n"
      "  const char *msg = \"hello {world}\";\n"
      "  int arr[3] = { 1, 2, 3 };\n"
      "  return (a + b);\n"
      "}\n";

  gsize start = 0;
  gsize end = 0;

  /* 1. Quote object: 'm i q' inside "hello {world}" */
  const char *quote_pos = strstr(code, "hello");
  g_assert_nonnull(quote_pos);
  gsize cursor = (gsize)(quote_pos - code);
  g_assert_true(ide_find_text_object(code, cursor, TRUE, 'q', &start, &end));
  g_autofree char *sub_q = g_strndup(code + start, end - start);
  g_assert_cmpstr(sub_q, ==, "hello {world}");

  /* 2. Array object: 'm i a' inside [3] */
  const char *arr_pos = strstr(code, "[3]");
  g_assert_nonnull(arr_pos);
  g_assert_true(ide_find_text_object(code, (gsize)(arr_pos - code) + 1, TRUE, 'a', &start, &end));
  g_autofree char *sub_a = g_strndup(code + start, end - start);
  g_assert_cmpstr(sub_a, ==, "3");

  /* 3. Parens object: 'm a p' around (a + b) */
  const char *paren_pos = strstr(code, "a + b");
  g_assert_nonnull(paren_pos);
  g_assert_true(ide_find_text_object(code, (gsize)(paren_pos - code), FALSE, 'p', &start, &end));
  g_autofree char *sub_p = g_strndup(code + start, end - start);
  g_assert_cmpstr(sub_p, ==, "(a + b)");

  /* 4. Function object: 'm a f' around entire function ( ignores "{world}" inside string! ) */
  g_assert_true(ide_find_text_object(code, (gsize)(paren_pos - code), FALSE, 'f', &start, &end));
  g_assert_cmpuint((guint)start, ==, 0);
  g_assert_cmpuint((guint)end, ==, (guint)strlen(code));
}

static void
test_line_diffs_and_unified_diff(void)
{
  const char *old_txt = "line1\nline2\nline3\n";
  const char *new_txt = "line1\nline2_mod\nline2_added\nline3\n";

  gsize count = 0;
  g_autofree IdeDiffState *diffs = ide_compute_line_diffs(old_txt, new_txt, &count);
  g_assert_nonnull(diffs);
  g_assert_cmpuint((guint)count, >=, 4);
  g_assert_cmpint(diffs[0], ==, IDE_DIFF_NONE);

  g_autofree char *udiff = ide_format_unified_diff("src/foo.c", old_txt, new_txt);
  g_assert_nonnull(strstr(udiff, "--- a/src/foo.c"));
  g_assert_nonnull(strstr(udiff, "+++ b/src/foo.c"));
  g_assert_nonnull(strstr(udiff, "-line2"));
  g_assert_nonnull(strstr(udiff, "+line2_mod"));
}

static void
test_alternate_path_and_atomic_buffer(void)
{
  g_autofree char *alt_c = ide_resolve_alternate_path("/tmp/foo_bar.c");
  g_assert_cmpstr(alt_c, ==, "/tmp/foo_bar.h");

  g_autofree char *alt_go = ide_resolve_alternate_path("/tmp/engine.go");
  g_assert_cmpstr(alt_go, ==, "/tmp/engine_test.go");

  g_autofree char *alt_go_back = ide_resolve_alternate_path("/tmp/engine_test.go");
  g_assert_cmpstr(alt_go_back, ==, "/tmp/engine.go");

  /* Test atomic save + IdeBuffer agent snapshot & rollback */
  g_autofree char *tmp_dir = g_dir_make_tmp("kajo-ide-buf-XXXXXX", NULL);
  g_assert_nonnull(tmp_dir);
  g_autofree char *tmp_file = g_build_filename(tmp_dir, "sample.c", NULL);

  GError *err = NULL;
  g_assert_true(ide_save_file_atomic(tmp_file, "int x = 1;\n", -1, &err));
  g_assert_no_error(err);

  IdeBuffer *buf = ide_buffer_new(tmp_file);
  g_assert_true(ide_buffer_load_from_disk(buf, &err));
  g_assert_no_error(err);

  /* Breakpoints */
  g_assert_false(ide_buffer_has_breakpoint(buf, 1));
  g_assert_true(ide_buffer_toggle_breakpoint(buf, 1));
  g_assert_true(ide_buffer_has_breakpoint(buf, 1));
  g_assert_false(ide_buffer_toggle_breakpoint(buf, 1));

  /* Agent snapshot & rollback */
  ide_buffer_record_agent_snapshot(buf);
  ide_buffer_set_text(buf, "int x = 42;\nint y = 99;\n");
  g_assert_true(ide_buffer_has_agent_changes(buf));
  g_assert_cmpint(ide_buffer_get_line_diff(buf, 1), ==, IDE_DIFF_AGENT);

  g_assert_true(ide_buffer_revert_agent_changes(buf, &err));
  g_assert_no_error(err);
  g_assert_false(ide_buffer_has_agent_changes(buf));

  g_autofree char *reverted = ide_buffer_get_text(buf);
  g_assert_cmpstr(reverted, ==, "int x = 1;\n");

  ide_buffer_free(buf);
  g_unlink(tmp_file);
  g_rmdir(tmp_dir);
}

static void
test_git_porcelain_fuzzy_and_search_parsers(void)
{
  /* 1. Git porcelain parser */
  const char *porcelain =
      " M src/ide/ide_window.c\n"
      "A  src/ide/ide_fsm.c\n"
      "?? src/ide/ide_markdown.c\n"
      " D old_file.c\n";
  GHashTable *git_map = ide_tree_parse_git_porcelain(porcelain);
  g_assert_cmpstr(g_hash_table_lookup(git_map, "src/ide/ide_window.c"), ==, "M");
  g_assert_cmpstr(g_hash_table_lookup(git_map, "src/ide/ide_fsm.c"), ==, "A");
  g_assert_cmpstr(g_hash_table_lookup(git_map, "src/ide/ide_markdown.c"), ==, "U");
  g_assert_cmpstr(g_hash_table_lookup(git_map, "old_file.c"), ==, "D");
  g_hash_table_destroy(git_map);

  /* 2. Subsequence fuzzy scorer */
  gint s_exact = ide_fuzzy_score("ide_win", "src/ide/ide_window.c");
  gint s_sparse = ide_fuzzy_score("ide_win", "src/index_de_winter.c");
  gint s_none = ide_fuzzy_score("zzz", "src/ide/ide_window.c");
  g_assert_cmpint(s_exact, >, s_sparse);
  g_assert_cmpint(s_sparse, >, 0);
  g_assert_cmpint(s_none, ==, 0);

  /* 3. Search & Replace engine (whole-word + regex) */
  guint matches = 0;
  g_autofree char *rep = ide_replace_text_all("foo foobar foo",
                                              "foo",
                                              "bar",
                                              TRUE,
                                              TRUE, /* whole_word */
                                              FALSE,
                                              &matches);
  g_assert_cmpuint(matches, ==, 2);
  g_assert_cmpstr(rep, ==, "bar foobar bar");

  /* 4. Compiler error regex parser */
  IdeBuildIssue *iss = ide_parse_compiler_error_line("/home/mikolas/src/Kajo",
                                                     "../src/ide/ide_window.c:141:5: error: undeclared identifier 'x'");
  g_assert_nonnull(iss);
  g_assert_cmpuint(iss->line_1based, ==, 141);
  g_assert_cmpuint(iss->col_1based, ==, 5);
  g_assert_cmpint(iss->severity, ==, IDE_DIAG_ERROR);
  g_assert_cmpstr(iss->message, ==, "undeclared identifier 'x'");
  ide_build_issue_free(iss);

  /* Maven / javac bracket format and plain javac / Gradle format */
  iss = ide_parse_compiler_error_line("/tmp/mvnp",
      "[ERROR] /tmp/mvnp/src/main/java/demo/App.java:[5,17] incompatible types: java.lang.String cannot be converted to int");
  g_assert_nonnull(iss);
  g_assert_cmpstr(iss->file_path, ==, "/tmp/mvnp/src/main/java/demo/App.java");
  g_assert_cmpuint(iss->line_1based, ==, 5);
  g_assert_cmpuint(iss->col_1based, ==, 17);
  g_assert_cmpint(iss->severity, ==, IDE_DIAG_ERROR);
  g_assert_true(g_str_has_prefix(iss->message, "incompatible types"));
  ide_build_issue_free(iss);

  iss = ide_parse_compiler_error_line("/tmp/mvnp", "[WARNING] /tmp/mvnp/src/A.java:[3,1] deprecated API");
  g_assert_nonnull(iss);
  g_assert_cmpint(iss->severity, ==, IDE_DIAG_WARNING);
  ide_build_issue_free(iss);

  iss = ide_parse_compiler_error_line("/w", "/w/src/main/java/App.java:12: error: ';' expected");
  g_assert_nonnull(iss);
  g_assert_cmpuint(iss->line_1based, ==, 12);
  g_assert_cmpint(iss->severity, ==, IDE_DIAG_ERROR);
  ide_build_issue_free(iss);

  /* non-diagnostic Maven lines are not issues */
  g_assert_null(ide_parse_compiler_error_line("/w", "[ERROR] Failed to execute goal org.apache.maven.plugins:maven-compiler-plugin"));
  g_assert_null(ide_parse_compiler_error_line("/w", "[INFO] BUILD FAILURE"));

  /* 5. IdeTree file creation, overwrite protection & path traversal guard */
  g_autofree char *tmp_ws = g_dir_make_tmp("kajo_tree_test_XXXXXX", NULL);
  g_assert_nonnull(tmp_ws);
  g_autofree char *created_target = NULL;
  g_assert_true(ide_tree_create_entry_at(tmp_ws, tmp_ws, "hello.txt", FALSE, &created_target));
  g_assert_nonnull(created_target);
  g_assert_true(g_file_test(created_target, G_FILE_TEST_EXISTS));
  g_assert_true(g_file_set_contents(created_target, "keep_me", -1, NULL));

  /* Attempting to create an already-existing file must fail and preserve content */
  g_assert_false(ide_tree_create_entry_at(tmp_ws, tmp_ws, "hello.txt", FALSE, NULL));
  g_autofree char *kept = NULL;
  g_assert_true(g_file_get_contents(created_target, &kept, NULL, NULL));
  g_assert_cmpstr(kept, ==, "keep_me");

  /* Attempting path traversal (..) outside workspace root must fail */
  g_assert_false(ide_tree_create_entry_at(tmp_ws, tmp_ws, "../escaped_kajo_test.txt", FALSE, NULL));
  g_assert_false(ide_tree_create_entry_at(tmp_ws, tmp_ws, "/tmp/abs_kajo_test.txt", FALSE, NULL));

  g_unlink(created_target);
  g_rmdir(tmp_ws);
}

static gboolean
iter_has_tag_named(GtkTextBuffer *tbuf, gint char_offset, const char *tag_name)
{
  GtkTextTagTable *table = gtk_text_buffer_get_tag_table(tbuf);
  GtkTextTag *tag = gtk_text_tag_table_lookup(table, tag_name);
  if (tag == NULL) {
    return FALSE;
  }
  GtkTextIter it;
  gtk_text_buffer_get_iter_at_offset(tbuf, &it, char_offset);
  return gtk_text_iter_has_tag(&it, tag);
}

static void
test_semantic_token_highlighter(void)
{
  IdeBuffer *buf = ide_buffer_new("sample.c");
  const char *code =
      "static gboolean\n"
      "ide_window_dispatch(KajoIdeWindow *self)\n"
      "{\n"
      "  if (self->state == IDE_ACTION_SAVE) return TRUE; /* ok */\n"
      "}\n";
  ide_buffer_set_text(buf, code);

  GtkTextBuffer *tbuf = GTK_TEXT_BUFFER(ide_buffer_get_source_buffer(buf));
  /* "static" at offset 0 -> ide-syn-kw */
  g_assert_true(iter_has_tag_named(tbuf, 1, "ide-syn-kw"));
  /* "gboolean" at offset 7 -> ide-syn-type */
  g_assert_true(iter_has_tag_named(tbuf, 8, "ide-syn-type"));
  /* "ide_window_dispatch" at offset 16 -> ide-syn-fn */
  g_assert_true(iter_has_tag_named(tbuf, 18, "ide-syn-fn"));
  /* "KajoIdeWindow" at offset 36 -> ide-syn-type */
  g_assert_true(iter_has_tag_named(tbuf, 38, "ide-syn-type"));
  /* "self" at offset 51 -> ide-syn-var */
  g_assert_true(iter_has_tag_named(tbuf, 52, "ide-syn-var"));
  /* "if" on line 4 -> ide-syn-ctrl */
  const char *if_pos = strstr(code, "if (");
  g_assert_nonnull(if_pos);
  g_assert_true(iter_has_tag_named(tbuf, (gint)(if_pos - code), "ide-syn-ctrl"));
  /* "IDE_ACTION_SAVE" -> ide-syn-mac */
  const char *mac_pos = strstr(code, "IDE_ACTION_SAVE");
  g_assert_nonnull(mac_pos);
  g_assert_true(iter_has_tag_named(tbuf, (gint)(mac_pos - code + 2), "ide-syn-mac"));
  /* Block comment -> ide-syn-cmt */
  const char *cmt_pos = strstr(code, "/* ok */");
  g_assert_nonnull(cmt_pos);
  g_assert_true(iter_has_tag_named(tbuf, (gint)(cmt_pos - code + 2), "ide-syn-cmt"));

  ide_buffer_free(buf);
}

static void
test_help_palette_leader_chords_crosscheck(void)
{
  const IdeHelpCommandSpec *cmds = ide_picker_get_help_commands();
  g_assert_nonnull(cmds);

  const char *const *valid_chords = ide_fsm_get_valid_leader_chords();
  g_assert_nonnull(valid_chords);

  IdeFsm *fsm = ide_fsm_new();
  gsize n_cmds = 0;

  for (gsize i = 0; cmds[i].chord != NULL; i++) {
    n_cmds++;
    g_assert_nonnull(cmds[i].title);
    g_assert_nonnull(cmds[i].category);
    g_assert_nonnull(cmds[i].description);

    /* Split chord alternatives on " / " and verify every "Space ..." chord
     * exists in kValidLeaderChords and dispatches to a real action. */
    g_auto(GStrv) alts = g_strsplit(cmds[i].chord, " / ", -1);
    for (guint a = 0; alts[a] != NULL; a++) {
      const char *alt = g_strstrip(alts[a]);
      if (!g_str_has_prefix(alt, "Space ")) continue;
      const char *rest = alt + 6;
      GString *compact = g_string_new("");
      if (g_strcmp0(rest, "Space") == 0) {
        g_string_assign(compact, " ");
      } else {
        for (const char *p = rest; *p; p++) {
          if (*p != ' ') g_string_append_c(compact, *p);
        }
      }

      gboolean found = FALSE;
      for (gsize v = 0; valid_chords[v] != NULL; v++) {
        if (g_strcmp0(valid_chords[v], compact->str) == 0) {
          found = TRUE;
          break;
        }
      }
      if (!found) {
        g_test_message("Help Palette chord '%s' (compact '%s') in '%s' not in kValidLeaderChords",
                       alt, compact->str, cmds[i].title);
      }
      g_assert_true(found);

      /* Also verify IdeFsm dispatches it to the expected action */
      ide_fsm_set_state(fsm, IDE_STATE_NORMAL);
      ide_fsm_handle_key(fsm, "Space");
      IdeAction act = { .type = IDE_ACTION_NONE };
      if (g_strcmp0(compact->str, " ") == 0) {
        act = ide_fsm_handle_key(fsm, "Space");
      } else {
        for (gsize k = 0; compact->str[k] != '\0'; k++) {
          char kstr[2] = { compact->str[k], '\0' };
          act = ide_fsm_handle_key(fsm, kstr);
        }
      }
      g_assert_cmpint(act.type, ==, cmds[i].action);
      g_string_free(compact, TRUE);
    }
  }
  g_assert_cmpuint(n_cmds, >=, 95);

  ide_fsm_free(fsm);
}

/* ---- Tree prompt: Enter/Esc must reach the visible prompt ------------------ */
static void
test_tree_prompt_confirm_cancel_routing(void)
{
  IdeFsm *fsm = ide_fsm_new();
  ide_fsm_set_state(fsm, IDE_STATE_TREE);

  IdeAction act = ide_fsm_handle_key(fsm, "a");
  g_assert_cmpint(act.type, ==, IDE_ACTION_TREE_CREATE_FILE);
  g_assert_true(ide_fsm_get_tree_editable(fsm));
  act = ide_fsm_handle_key(fsm, "x");
  g_assert_cmpint(act.type, ==, IDE_ACTION_INSERT_CHAR);

  /* Enter: the FSM clears its own flag while emitting CONFIRM. The dispatcher must
   * still route to the tree because the prompt is visible (this was the regression). */
  act = ide_fsm_handle_key(fsm, "enter");
  g_assert_cmpint(act.type, ==, IDE_ACTION_LSP_SELECT_CONFIRM);
  g_assert_false(ide_fsm_get_tree_editable(fsm));
  g_assert_true(ide_fsm_tree_prompt_active(fsm, TRUE));
  g_assert_false(ide_fsm_tree_prompt_active(fsm, FALSE));

  /* Same for Esc */
  ide_fsm_set_state(fsm, IDE_STATE_TREE);
  ide_fsm_handle_key(fsm, "A");
  g_assert_true(ide_fsm_tree_prompt_active(fsm, FALSE));
  act = ide_fsm_handle_key(fsm, "esc");
  g_assert_cmpint(act.type, ==, IDE_ACTION_LSP_CANCEL);
  g_assert_true(ide_fsm_tree_prompt_active(fsm, TRUE));
  ide_fsm_free(fsm);
}

/* ---- Which-key HUD must match the chord table in both directions ------------ */
static gboolean
chord_is_valid(const char *chord)
{
  const char *const *valid = ide_fsm_get_valid_leader_chords();
  for (gsize i = 0; valid[i] != NULL; i++) {
    if (g_strcmp0(valid[i], chord) == 0) return TRUE;
  }
  return FALSE;
}

static gboolean
hud_has_pair(const char *hud, char first, char second)
{
  g_autofree char *needle = g_strdup_printf("%c %c ", first, second);
  const char *p = hud;
  while ((p = strstr(p, needle)) != NULL) {
    gboolean boundary = (p == hud) || !g_ascii_isalpha(p[-1]);
    gboolean tail_ok = p[3] == ' ' || p[3] == '\0' || p[3] == '\n' || p[3] == '/';
    if (boundary && tail_ok) return TRUE;
    p++;
  }
  return FALSE;
}

static void
test_which_key_hud_matches_chord_table(void)
{
  const char *const *valid = ide_fsm_get_valid_leader_chords();
  const char *root = ide_fsm_get_chord_hud_text(IDE_STATE_LEADER, "");
  g_assert_nonnull(root);

  /* Forward: every two-key chord is listed under its first key's HUD. */
  for (gsize i = 0; valid[i] != NULL; i++) {
    const char *c = valid[i];
    if (strlen(c) == 2) {
      char pending[2] = { c[0], '\0' };
      const char *hud = ide_fsm_get_chord_hud_text(IDE_STATE_LEADER, pending);
      if (!hud_has_pair(hud, c[0], c[1])) {
        g_test_message("HUD for '%s' does not list chord '%s'", pending, c);
      }
      g_assert_true(hud_has_pair(hud, c[0], c[1]));
      /* and the root HUD names the group key */
      g_autofree char *tok = g_strdup_printf("%c ", c[0]);
      g_assert_nonnull(strstr(root, tok));
    } else if (strlen(c) == 1 && c[0] != ' ') {
      g_autofree char *tok = g_strdup_printf("%c ", c[0]);
      if (strstr(root, tok) == NULL) {
        g_test_message("Root HUD does not mention single-key chord '%s'", c);
      }
      g_assert_nonnull(strstr(root, tok));
    }
  }

  /* Backward: every "x y" pair a group HUD advertises is a real chord. */
  const char groups[] = "bcdfgmnprstvw";
  for (const char *g = groups; *g; g++) {
    char pending[2] = { *g, '\0' };
    const char *hud = ide_fsm_get_chord_hud_text(IDE_STATE_LEADER, pending);
    g_assert_nonnull(hud);
    g_assert_true(hud[0] != '\0');
    for (const char *p = hud; *p; p++) {
      if (*p == *g && (p == hud || !g_ascii_isalpha(p[-1])) && p[1] == ' ' &&
          p[2] != '\0' && p[2] != ' ' && p[3] == ' ' &&
          !(p[2] == '/' && p[4] != ' ')) { /* "d / d c" is an alternation separator, "s /  x" is the chord */
        char chord[3] = { *g, p[2], '\0' };
        if (!chord_is_valid(chord)) {
          g_test_message("HUD for '%s' advertises non-existent chord '%s'", pending, chord);
        }
        g_assert_true(chord_is_valid(chord));
      }
    }
  }
}

/* ---- Documented palette size must match the table -------------------------- */
static void
test_documented_palette_count(void)
{
  const char *root = g_getenv("KAJO_SOURCE_ROOT");
  if (root == NULL) {
    g_test_skip("KAJO_SOURCE_ROOT not set");
    return;
  }
  const IdeHelpCommandSpec *cmds = ide_picker_get_help_commands();
  guint n = 0;
  while (cmds[n].chord != NULL) n++;

  const char *files[] = { "README.md", "DEVELOPMENT.md", "docs/kajo_ide_manual.md" };
  g_autofree char *want_a = g_strdup_printf("%u-Command", n);
  g_autofree char *want_b = g_strdup_printf("%u-command", n);
  g_autofree char *want_c = g_strdup_printf("%u commands", n);
  for (guint i = 0; i < G_N_ELEMENTS(files); i++) {
    g_autofree char *path = g_build_filename(root, files[i], NULL);
    g_autofree char *text = NULL;
    g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
    if (strstr(text, want_a) == NULL && strstr(text, want_b) == NULL && strstr(text, want_c) == NULL) {
      g_test_message("%s does not state the real palette size (%u commands)", files[i], n);
    }
    g_assert_true(strstr(text, want_a) != NULL || strstr(text, want_b) != NULL ||
                  strstr(text, want_c) != NULL);
  }
}

/* ---- Atomic save keeps the file mode (project replace rewrites files) ------- */
static void
test_atomic_save_preserves_mode(void)
{
  g_autofree char *dir = g_dir_make_tmp("kajo_mode_test_XXXXXX", NULL);
  g_assert_nonnull(dir);
  g_autofree char *path = g_build_filename(dir, "run.sh", NULL);
  g_assert_true(g_file_set_contents(path, "old\n", -1, NULL));
  g_assert_cmpint(g_chmod(path, 0750), ==, 0);

  g_assert_true(ide_save_file_atomic(path, "new\n", -1, NULL));

  GStatBuf st;
  g_assert_cmpint(g_stat(path, &st), ==, 0);
  g_assert_cmpuint(st.st_mode & 0777, ==, 0750);
  g_autofree char *got = NULL;
  g_assert_true(g_file_get_contents(path, &got, NULL, NULL));
  g_assert_cmpstr(got, ==, "new\n");

  g_unlink(path);
  g_rmdir(dir);
}

static void
test_vasm_diagnostics_are_clickable(void)
{
  IdeBuildIssue *iss = ide_parse_compiler_error_line(
      "/w", "error 2001 in line 14 of \"src/main.s\": instruction not supported on selected architecture");
  g_assert_nonnull(iss);
  g_assert_cmpstr(iss->file_path, ==, "/w/src/main.s");
  g_assert_cmpuint(iss->line_1based, ==, 14);
  g_assert_cmpint(iss->severity, ==, IDE_DIAG_ERROR);
  g_assert_true(g_str_has_prefix(iss->message, "[2001] instruction not supported"));
  ide_build_issue_free(iss);

  iss = ide_parse_compiler_error_line("/w", "warning 62 in line 3 of \"/abs/x.asm\": something odd");
  g_assert_nonnull(iss);
  g_assert_cmpstr(iss->file_path, ==, "/abs/x.asm");
  g_assert_cmpint(iss->severity, ==, IDE_DIAG_WARNING);
  ide_build_issue_free(iss);

  g_assert_null(ide_parse_compiler_error_line("/w", "error in the middle of nowhere"));
}

static gint
cmp_str_ptr(gconstpointer a, gconstpointer b)
{
  return g_strcmp0(*(const char *const *)a, *(const char *const *)b);
}

static char *
tag_signature(GtkTextBuffer *tbuf)
{
  GString *sig = g_string_new(NULL);
  gint n = gtk_text_buffer_get_char_count(tbuf);
  for (gint i = 0; i < n; i++) {
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_offset(tbuf, &it, i);
    GSList *tags = gtk_text_iter_get_tags(&it);
    GPtrArray *names = g_ptr_array_new();
    for (GSList *l = tags; l; l = l->next) {
      gchar *nm = NULL;
      g_object_get(l->data, "name", &nm, NULL);
      if (nm != NULL && g_str_has_prefix(nm, "ide-syn-")) {
        g_ptr_array_add(names, nm);
      } else {
        g_free(nm);
      }
    }
    g_ptr_array_sort(names, cmp_str_ptr);
    for (guint k = 0; k < names->len; k++) {
      g_string_append(sig, g_ptr_array_index(names, k));
      g_string_append_c(sig, ',');
    }
    g_string_append_c(sig, ';');
    g_ptr_array_set_free_func(names, g_free);
    g_ptr_array_free(names, TRUE);
    g_slist_free(tags);
  }
  return g_string_free(sig, FALSE);
}

/* Incremental tree-sitter re-highlighting after a sequence of edits must leave
 * exactly the tags a from-scratch highlight produces. */
static void
test_treesitter_incremental_tags_match_fresh(void)
{
  const char *files[] = { "A.java", "m.go", "x.c" };
  const char *inits[] = {
    "class A {\n  int f() { return 1; }\n}\n",
    "package m\nfunc f() int { return 1 }\n",
    "int f(void) { return 1; }\n",
  };
  for (guint i = 0; i < G_N_ELEMENTS(files); i++) {
    IdeBuffer *buf = ide_buffer_new(files[i]);
    ide_buffer_set_text(buf, inits[i]);
    GtkTextBuffer *tbuf = GTK_TEXT_BUFFER(ide_buffer_get_source_buffer(buf));

    /* insert a comment opener mid-file, then close it, then delete a chunk */
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_offset(tbuf, &it, 8);
    gtk_text_buffer_insert(tbuf, &it, "/* ", -1);
    gtk_text_buffer_get_iter_at_offset(tbuf, &it, 14);
    gtk_text_buffer_insert(tbuf, &it, " */", -1);
    GtkTextIter a, b;
    gtk_text_buffer_get_iter_at_offset(tbuf, &a, 2);
    gtk_text_buffer_get_iter_at_offset(tbuf, &b, 5);
    gtk_text_buffer_delete(tbuf, &a, &b);

    ide_buffer_flush_highlight(buf);
    g_autofree char *incremental = tag_signature(tbuf);

    g_autofree char *final_text = ide_buffer_get_text(buf);
    IdeBuffer *fresh = ide_buffer_new(files[i]);
    ide_buffer_set_text(fresh, final_text);
    g_autofree char *expected = tag_signature(GTK_TEXT_BUFFER(ide_buffer_get_source_buffer(fresh)));

    g_assert_cmpstr(incremental, ==, expected);
    ide_buffer_free(fresh);
    ide_buffer_free(buf);
  }
}

typedef struct {
  int      reload_count;
  int      collision_count;
} ExtChangeProbe;

static void
on_test_external_change(IdeBuffer *buf G_GNUC_UNUSED,
                        gboolean   reloaded_cleanly,
                        gpointer   user_data)
{
  ExtChangeProbe *p = user_data;
  if (reloaded_cleanly)
    p->reload_count++;
  else
    p->collision_count++;
}

static gboolean
pump_quit_cb(gpointer user_data)
{
  g_main_loop_quit((GMainLoop *)user_data);
  return G_SOURCE_REMOVE;
}

static void
pump_main_loop_ms(guint ms)
{
  GMainLoop *loop = g_main_loop_new(NULL, FALSE);
  g_timeout_add(ms, pump_quit_cb, loop);
  g_main_loop_run(loop);
  g_main_loop_unref(loop);
}

static void
test_file_monitor_self_save_reload_and_collision(void)
{
  g_autofree char *tmp_dir = g_dir_make_tmp("kajo_ide_mon_XXXXXX", NULL);
  g_assert_nonnull(tmp_dir);
  g_autofree char *fpath = g_build_filename(tmp_dir, "sample.c", NULL);

  g_autoptr(GError) err = NULL;
  g_assert_true(g_file_set_contents(fpath, "line 0\nline 1\nline 2\n", -1, &err));
  g_assert_no_error(err);

  IdeBuffer *buf = ide_buffer_new(fpath);
  g_assert_true(ide_buffer_load_from_disk(buf, &err));
  g_assert_no_error(err);

  ExtChangeProbe probe = { 0, 0 };
  ide_buffer_set_external_change_callback(buf, on_test_external_change, &probe);

  /* 1. Local edit + save must NOT echo back as an external reload or wipe undo */
  GtkTextBuffer *tbuf = GTK_TEXT_BUFFER(ide_buffer_get_source_buffer(buf));
  gtk_text_buffer_begin_user_action(tbuf);
  GtkTextIter end_it;
  gtk_text_buffer_get_end_iter(tbuf, &end_it);
  gtk_text_buffer_insert(tbuf, &end_it, "line 3\n", -1);
  gtk_text_buffer_end_user_action(tbuf);
  g_assert_true(gtk_text_buffer_get_can_undo(tbuf));

  g_assert_true(ide_buffer_save(buf, &err));
  g_assert_no_error(err);

  /* Wait past the 120ms GFileMonitor debounce window */
  pump_main_loop_ms(260);
  g_assert_cmpint(probe.reload_count, ==, 0);
  g_assert_cmpint(probe.collision_count, ==, 0);
  g_assert_false(ide_buffer_get_collision(buf));
  g_assert_true(gtk_text_buffer_get_can_undo(tbuf));

  /* 2. External disk edit on a clean buffer hot-reloads and preserves cursor */
  GtkTextIter cur;
  gtk_text_buffer_get_iter_at_line_offset(tbuf, &cur, 2, 4);
  gtk_text_buffer_place_cursor(tbuf, &cur);

  g_assert_true(g_file_set_contents(fpath,
                                    "line 0\nline 1\nline TWO\nline 3\n",
                                    -1,
                                    &err));
  g_assert_no_error(err);
  pump_main_loop_ms(300);

  g_assert_cmpint(probe.reload_count, ==, 1);
  g_assert_cmpint(probe.collision_count, ==, 0);
  g_autofree char *reloaded = ide_buffer_get_text(buf);
  g_assert_nonnull(strstr(reloaded, "line TWO"));

  GtkTextIter after_cur;
  gtk_text_buffer_get_iter_at_mark(tbuf, &after_cur, gtk_text_buffer_get_insert(tbuf));
  g_assert_cmpint(gtk_text_iter_get_line(&after_cur), ==, 2);
  g_assert_cmpint(gtk_text_iter_get_line_offset(&after_cur), ==, 4);

  /* 3. External disk edit on a dirty buffer flags collision without clobbering edits */
  gtk_text_buffer_get_end_iter(tbuf, &end_it);
  gtk_text_buffer_insert(tbuf, &end_it, "local unsaved\n", -1);
  g_assert_true(ide_buffer_get_modified(buf));

  g_assert_true(g_file_set_contents(fpath,
                                    "completely different disk text\n",
                                    -1,
                                    &err));
  g_assert_no_error(err);
  pump_main_loop_ms(300);

  g_assert_cmpint(probe.collision_count, ==, 1);
  g_assert_true(ide_buffer_get_collision(buf));
  g_autofree char *still_local = ide_buffer_get_text(buf);
  g_assert_nonnull(strstr(still_local, "local unsaved"));

  /* Dismissing collision clears the warning while keeping local edits dirty */
  ide_buffer_clear_collision(buf);
  g_assert_false(ide_buffer_get_collision(buf));
  g_assert_true(ide_buffer_get_modified(buf));

  ide_buffer_free(buf);
  g_unlink(fpath);
  g_rmdir(tmp_dir);
}

static void
test_gutter_relative_numbers_and_conditional_breakpoints(void)
{
  /* 1. Hybrid relative line numbers: cursor line shows absolute, others distance */
  g_assert_cmpuint(ide_gutter_display_line_number(10, 10, FALSE), ==, 10);
  g_assert_cmpuint(ide_gutter_display_line_number(7, 10, FALSE), ==, 7);
  g_assert_cmpuint(ide_gutter_display_line_number(10, 10, TRUE), ==, 10);
  g_assert_cmpuint(ide_gutter_display_line_number(7, 10, TRUE), ==, 3);
  g_assert_cmpuint(ide_gutter_display_line_number(15, 10, TRUE), ==, 5);
  g_assert_cmpuint(ide_gutter_display_line_number(4, 0, TRUE), ==, 4);

  /* 2. Conditional breakpoint API on IdeBuffer */
  IdeBuffer *buf = ide_buffer_new("bp.c");
  g_assert_false(ide_buffer_has_breakpoint(buf, 12));
  g_assert_false(ide_buffer_has_breakpoint_condition(buf, 12));
  g_assert_null(ide_buffer_get_breakpoint_condition(buf, 12));

  /* Setting condition on a line without a breakpoint creates it */
  ide_buffer_set_breakpoint_condition(buf, 12, "  count > 5  ");
  g_assert_true(ide_buffer_has_breakpoint(buf, 12));
  g_assert_true(ide_buffer_has_breakpoint_condition(buf, 12));
  g_assert_cmpstr(ide_buffer_get_breakpoint_condition(buf, 12), ==, "count > 5");

  /* Clearing condition keeps the breakpoint enabled as unconditional */
  ide_buffer_set_breakpoint_condition(buf, 12, "");
  g_assert_true(ide_buffer_has_breakpoint(buf, 12));
  g_assert_false(ide_buffer_has_breakpoint_condition(buf, 12));
  g_assert_null(ide_buffer_get_breakpoint_condition(buf, 12));

  /* Toggling removes the breakpoint cleanly */
  g_assert_false(ide_buffer_toggle_breakpoint(buf, 12));
  g_assert_false(ide_buffer_has_breakpoint(buf, 12));
  ide_buffer_free(buf);
}

static void
on_tag_table_changed(GtkTextTagTable *table G_GNUC_UNUSED,
                     GtkTextTag      *tag G_GNUC_UNUSED,
                     gboolean         size_changed G_GNUC_UNUSED,
                     gpointer         user_data)
{
  int *count = user_data;
  (*count)++;
}

static void
test_coalesced_highlight_and_tag_scheme_guard(void)
{
  IdeBuffer *buf = ide_buffer_new("burst.c");
  ide_buffer_set_text(buf, "int main(void) {\n  return 0;\n}\n");

  GtkTextBuffer *tbuf = GTK_TEXT_BUFFER(ide_buffer_get_source_buffer(buf));
  GtkTextTagTable *table = gtk_text_buffer_get_tag_table(tbuf);
  GtkTextTag *kw_tag = gtk_text_tag_table_lookup(table, "ide-syn-kw");
  g_assert_nonnull(kw_tag);

  int tag_mutations = 0;
  gulong sig_id = g_signal_connect(table, "tag-changed",
                                   G_CALLBACK(on_tag_table_changed), &tag_mutations);

  /* Burst of edits should coalesce onto idle and NOT mutate tags when scheme is unchanged. */
  GtkTextIter it;
  gtk_text_buffer_get_iter_at_offset(tbuf, &it, 0);
  gtk_text_buffer_insert(tbuf, &it, "static ", -1);
  gtk_text_buffer_get_end_iter(tbuf, &it);
  gtk_text_buffer_insert(tbuf, &it, "const int k = 1;\n", -1);

  /* Before pumping the main loop, newly inserted "static" is not yet tagged. */
  g_assert_false(iter_has_tag_named(tbuf, 1, "ide-syn-kw"));

  /* Pump idle loop once: coalesced highlight applies tags with zero tag mutations. */
  while (g_main_context_iteration(NULL, FALSE)) {
  }
  g_assert_true(iter_has_tag_named(tbuf, 1, "ide-syn-kw"));
  g_assert_cmpint(tag_mutations, ==, 0);

  /* Changing theme updates all 11 syntax tags immediately. */
  ide_buffer_set_style_scheme(buf, "kajo-nord-frost");
  g_assert_cmpint(tag_mutations, >, 0);
  int after_change = tag_mutations;

  GdkRGBA *rgba = NULL;
  GdkRGBA expected = { 0 };
  g_assert_true(gdk_rgba_parse(&expected, "#81a1c1"));
  g_object_get(kw_tag, "foreground-rgba", &rgba, NULL);
  g_assert_nonnull(rgba);
  g_assert_true(gdk_rgba_equal(rgba, &expected));
  gdk_rgba_free(rgba);

  /* Re-applying the same scheme does NOT call g_object_set on tags again. */
  ide_buffer_set_style_scheme(buf, "kajo-nord-frost");
  g_assert_cmpint(tag_mutations, ==, after_change);

  g_signal_handler_disconnect(table, sig_id);
  ide_buffer_free(buf);
}

static void
test_ts_lru_eviction_and_lazy_restore(void)
{
  if (!ide_ts_lang_available(IDE_TS_LANG_C)) {
    g_test_skip("tree-sitter-c grammar not available");
    return;
  }

  guint cap = ide_highlight_get_ts_lru_capacity();
  g_assert_cmpuint(cap, >=, 2);
  guint total = cap + 3;
  IdeBuffer **bufs = g_new0(IdeBuffer *, total);

  for (guint i = 0; i < total; i++) {
    g_autofree char *name = g_strdup_printf("tab_%u.c", i);
    g_autofree char *src = g_strdup_printf("int fn_%u(int x) {\n  return x + %u;\n}\n", i, i);
    bufs[i] = ide_buffer_new(name);
    ide_buffer_set_text(bufs[i], src);
  }

  /* LRU count is bounded at capacity; oldest inactive tabs have evicted TSTree/text. */
  g_assert_cmpuint(ide_highlight_get_ts_lru_count(), <=, cap);
  for (guint i = 0; i < total - cap; i++) {
    GtkSourceBuffer *sb = ide_buffer_get_source_buffer(bufs[i]);
    g_assert_null(ide_highlight_get_ts_doc(sb));
    g_assert_true(ide_highlight_ts_is_evicted(sb, ide_buffer_get_file_path(bufs[i])));
  }
  for (guint i = total - cap; i < total; i++) {
    GtkSourceBuffer *sb = ide_buffer_get_source_buffer(bufs[i]);
    g_assert_nonnull(ide_highlight_get_ts_doc(sb));
  }

  /* Theme hot-reload across all tabs updates tags without re-parsing evicted tabs. */
  for (guint i = 0; i < total; i++) {
    ide_buffer_set_style_scheme(bufs[i], "kajo-tokyo-night");
  }
  g_assert_null(ide_highlight_get_ts_doc(ide_buffer_get_source_buffer(bufs[0])));

  /* Switching back / flushing an evicted tab lazily restores IdeTsDoc and text objects. */
  ide_buffer_flush_highlight(bufs[0]);
  const IdeTsDoc *restored = ide_highlight_get_ts_doc(ide_buffer_get_source_buffer(bufs[0]));
  g_assert_nonnull(restored);
  gsize s = 0, e = 0;
  g_autofree char *txt0 = ide_buffer_get_text(bufs[0]);
  const char *ret_pos = strstr(txt0, "return");
  g_assert_nonnull(ret_pos);
  g_assert_true(ide_ts_doc_find_object(restored, (gsize)(ret_pos - txt0), TRUE, 'f', &s, &e));
  g_assert_cmpuint(e, >, s);

  for (guint i = 0; i < total; i++) {
    ide_buffer_free(bufs[i]);
  }
  g_free(bufs);
  g_assert_cmpuint(ide_highlight_get_ts_lru_count(), ==, 0);
}

static void
test_zero_copy_line_diffs_parity(void)
{
  gsize n = 99;
  g_assert_null(ide_compute_line_diffs("a\n", NULL, &n));
  g_assert_cmpuint(n, ==, 0);

  /* Empty strings */
  g_autofree IdeDiffState *d_empty = ide_compute_line_diffs("", "", &n);
  g_assert_nonnull(d_empty);
  g_assert_cmpuint(n, ==, 1);
  g_assert_cmpint(d_empty[0], ==, IDE_DIFF_NONE);

  /* Pure insertion within lookahead window */
  const char *old_ins = "a\nb\nc\n";
  const char *new_ins = "a\nx1\nx2\nb\nc\n";
  g_autofree IdeDiffState *d_ins = ide_compute_line_diffs(old_ins, new_ins, &n);
  g_assert_cmpuint(n, ==, 6);
  g_assert_cmpint(d_ins[0], ==, IDE_DIFF_NONE);
  g_assert_cmpint(d_ins[1], ==, IDE_DIFF_ADDED);
  g_assert_cmpint(d_ins[2], ==, IDE_DIFF_ADDED);
  g_assert_cmpint(d_ins[3], ==, IDE_DIFF_NONE);
  g_assert_cmpint(d_ins[4], ==, IDE_DIFF_NONE);

  /* Pure deletion within lookahead window */
  const char *old_del = "a\nremoved1\nremoved2\nb\n";
  const char *new_del = "a\nb\n";
  g_autofree IdeDiffState *d_del = ide_compute_line_diffs(old_del, new_del, &n);
  g_assert_cmpuint(n, ==, 3);
  g_assert_cmpint(d_del[0], ==, IDE_DIFF_NONE);
  g_assert_cmpint(d_del[1], ==, IDE_DIFF_DELETED);

  /* In-place modification + EOF append */
  const char *old_mod = "one\ntwo\n";
  const char *new_mod = "one\nTWO\nthree\n";
  g_autofree IdeDiffState *d_mod = ide_compute_line_diffs(old_mod, new_mod, &n);
  g_assert_cmpuint(n, ==, 4);
  g_assert_cmpint(d_mod[0], ==, IDE_DIFF_NONE);
  g_assert_cmpint(d_mod[1], ==, IDE_DIFF_MODIFIED);
  g_assert_cmpint(d_mod[2], ==, IDE_DIFF_ADDED);
}

static void
on_test_diff_updated(IdeBuffer *buf G_GNUC_UNUSED, gpointer user_data)
{
  int *count = user_data;
  (*count)++;
}

static void
test_coalesced_diff_recompute_and_cancel(void)
{
  g_autofree char *tmp_dir = g_dir_make_tmp("kajo_diff_coalesce_XXXXXX", NULL);
  g_autofree char *fpath = g_build_filename(tmp_dir, "d.c", NULL);
  g_assert_true(g_file_set_contents(fpath, "line1\nline2\n", -1, NULL));

  IdeBuffer *buf = ide_buffer_new(fpath);
  g_assert_true(ide_buffer_load_from_disk(buf, NULL));

  int diff_calls = 0;
  ide_buffer_set_diff_updated_callback(buf, on_test_diff_updated, &diff_calls);

  GtkTextBuffer *tbuf = GTK_TEXT_BUFFER(ide_buffer_get_source_buffer(buf));
  GtkTextIter end_it;
  gtk_text_buffer_get_end_iter(tbuf, &end_it);
  gtk_text_buffer_insert(tbuf, &end_it, "line3\n", -1);

  /* Rapidly scheduling 5 diff recomputes coalesces into 1 callback. */
  for (int i = 0; i < 5; i++) {
    ide_buffer_schedule_diff_recompute(buf);
  }
  g_assert_cmpint(diff_calls, ==, 0);

  pump_main_loop_ms(160);
  g_assert_cmpint(diff_calls, ==, 1);
  g_assert_cmpint(ide_buffer_get_line_diff(buf, 3), ==, IDE_DIFF_ADDED);

  /* Scheduling and immediately freeing must cancel the timer cleanly. */
  ide_buffer_schedule_diff_recompute(buf);
  ide_buffer_free(buf);
  pump_main_loop_ms(160);
  g_assert_cmpint(diff_calls, ==, 1);

  g_unlink(fpath);
  g_rmdir(tmp_dir);
}

static void
test_diagnostic_line_index_precedence_and_clear(void)
{
  IdeBuffer *buf = ide_buffer_new("diag_index.c");
  ide_buffer_set_text(buf, "line1\nline2\nline3\nline4\n");

  /* Empty buffer and line 0 return NULL */
  g_assert_null(ide_buffer_get_line_diagnostic(buf, 0));
  g_assert_null(ide_buffer_get_line_diagnostic(buf, 1));
  g_assert_null(ide_buffer_get_line_diagnostic(buf, 2));

  /* Severity precedence: HINT < INFO < WARNING < ERROR, first-seen wins on tie */
  ide_buffer_add_diagnostic(buf, 2, 1, IDE_DIAG_HINT, "hint-first", "lsp");
  const IdeDiagnostic *d = ide_buffer_get_line_diagnostic(buf, 2);
  g_assert_nonnull(d);
  g_assert_cmpint(d->severity, ==, IDE_DIAG_HINT);
  g_assert_cmpstr(d->message, ==, "hint-first");

  ide_buffer_add_diagnostic(buf, 2, 2, IDE_DIAG_HINT, "hint-second", "lsp");
  d = ide_buffer_get_line_diagnostic(buf, 2);
  g_assert_cmpstr(d->message, ==, "hint-first");

  ide_buffer_add_diagnostic(buf, 2, 3, IDE_DIAG_INFO, "info-first", "lsp");
  d = ide_buffer_get_line_diagnostic(buf, 2);
  g_assert_cmpint(d->severity, ==, IDE_DIAG_INFO);
  g_assert_cmpstr(d->message, ==, "info-first");

  ide_buffer_add_diagnostic(buf, 2, 4, IDE_DIAG_WARNING, "warn-first", "lsp");
  ide_buffer_add_diagnostic(buf, 2, 5, IDE_DIAG_WARNING, "warn-second", "lsp");
  d = ide_buffer_get_line_diagnostic(buf, 2);
  g_assert_cmpint(d->severity, ==, IDE_DIAG_WARNING);
  g_assert_cmpstr(d->message, ==, "warn-first");

  ide_buffer_add_diagnostic(buf, 2, 6, IDE_DIAG_ERROR, "err-first", "lsp");
  ide_buffer_add_diagnostic(buf, 2, 7, IDE_DIAG_ERROR, "err-second", "lsp");
  ide_buffer_add_diagnostic(buf, 2, 8, IDE_DIAG_WARNING, "warn-after-err", "lsp");
  d = ide_buffer_get_line_diagnostic(buf, 2);
  g_assert_cmpint(d->severity, ==, IDE_DIAG_ERROR);
  g_assert_cmpstr(d->message, ==, "err-first");

  /* Line 0 is clamped to line 1 by ide_buffer_add_diagnostic */
  ide_buffer_add_diagnostic(buf, 0, 1, IDE_DIAG_WARNING, "clamped-line1", "lsp");
  g_assert_null(ide_buffer_get_line_diagnostic(buf, 0));
  d = ide_buffer_get_line_diagnostic(buf, 1);
  g_assert_nonnull(d);
  g_assert_cmpstr(d->message, ==, "clamped-line1");
  g_assert_null(ide_buffer_get_line_diagnostic(buf, 3));

  /* Clear empties both the backing array and the line index */
  ide_buffer_clear_diagnostics(buf);
  g_assert_cmpuint(ide_buffer_get_diagnostics(buf)->len, ==, 0);
  g_assert_null(ide_buffer_get_line_diagnostic(buf, 1));
  g_assert_null(ide_buffer_get_line_diagnostic(buf, 2));

  /* Re-adding after clear works cleanly */
  ide_buffer_add_diagnostic(buf, 3, 1, IDE_DIAG_INFO, "after-clear", "lsp");
  d = ide_buffer_get_line_diagnostic(buf, 3);
  g_assert_nonnull(d);
  g_assert_cmpstr(d->message, ==, "after-clear");

  ide_buffer_free(buf);
}

static gboolean
ref_line_has_fold_start_copy(IdeBuffer *ide_buf, guint line_0based)
{
  if (!ide_buf) return FALSE;
  GtkSourceBuffer *sbuf = ide_buffer_get_source_buffer(ide_buf);
  if (!sbuf) return FALSE;
  GtkTextIter start, end;
  gtk_text_buffer_get_iter_at_line(GTK_TEXT_BUFFER(sbuf), &start, (int)line_0based);
  end = start;
  if (!gtk_text_iter_ends_line(&end)) {
    gtk_text_iter_forward_to_line_end(&end);
  }
  g_autofree char *txt = gtk_text_buffer_get_text(GTK_TEXT_BUFFER(sbuf), &start, &end, FALSE);
  if (!txt || txt[0] == '\0') return FALSE;
  g_strstrip(txt);
  gsize len = strlen(txt);
  if (len == 0) return FALSE;
  if (txt[len - 1] == '{') return TRUE;
  if (txt[0] == '#' && len > 1 && (txt[1] == ' ' || txt[1] == '#')) return TRUE;
  return FALSE;
}

static void
test_gutter_zero_copy_fold_start(void)
{
  g_assert_false(ide_gutter_line_has_fold_start(NULL, 0));

  const struct {
    const char *line;
    gboolean    expected;
  } cases[] = {
    { "", FALSE },
    { "   \t  \r", FALSE },
    { "int main() {", TRUE },
    { "   if (x) {   \t  ", TRUE },
    { "# Heading", TRUE },
    { "   # Heading   ", TRUE },
    { "##", TRUE },
    { "  ## Subheading  ", TRUE },
    { "   #   ", FALSE },
    { "#include <stdio.h>", FALSE },
    { "\xC2\xA0# Heading", FALSE },
    { "func() {\xC2\xA0", FALSE },
    { "  \xC3\xB6\xF0\x9F\x9A\x80 {  ", TRUE },
    { "  # \xC3\xB6\xF0\x9F\x9A\x80  ", TRUE },
    { "plain statement;", FALSE },
  };

  GString *doc = g_string_new("");
  for (gsize i = 0; i < G_N_ELEMENTS(cases); i++) {
    g_string_append(doc, cases[i].line);
    g_string_append_c(doc, '\n');
  }

  /* Append two 64 KB minified lines (one non-fold, one fold) */
  g_autofree char *long_body = g_malloc(65536 + 1);
  memset(long_body, 'a', 65536);
  long_body[65536] = '\0';
  g_string_append(doc, long_body);
  g_string_append(doc, ";\n");
  g_string_append(doc, long_body);
  g_string_append(doc, "{   \n");

  IdeBuffer *buf = ide_buffer_new("fold_test.c");
  ide_buffer_set_text(buf, doc->str);

  for (gsize i = 0; i < G_N_ELEMENTS(cases); i++) {
    gboolean got = ide_gutter_line_has_fold_start(buf, (guint)i);
    gboolean ref = ref_line_has_fold_start_copy(buf, (guint)i);
    g_assert_cmpint(got, ==, cases[i].expected);
    g_assert_cmpint(got, ==, ref);
  }

  guint long_non_fold = (guint)G_N_ELEMENTS(cases);
  guint long_fold = long_non_fold + 1;
  g_assert_false(ide_gutter_line_has_fold_start(buf, long_non_fold));
  g_assert_false(ref_line_has_fold_start_copy(buf, long_non_fold));
  g_assert_true(ide_gutter_line_has_fold_start(buf, long_fold));
  g_assert_true(ref_line_has_fold_start_copy(buf, long_fold));

  ide_buffer_free(buf);
  g_string_free(doc, TRUE);
}

static void
test_gutter_frame_lifecycle_and_font_cache(void)
{
  if (!gtk_init_check()) {
    g_test_skip("GTK4 display unavailable; skipping gutter widget lifecycle test");
    return;
  }

  IdeBuffer *buf = ide_buffer_new("gutter_life.c");
  ide_buffer_set_text(buf, "int a = 1;\nint b = 2;\n");

  GtkSourceGutterRenderer *renderer = kajo_ide_gutter_renderer_new(buf);
  g_object_ref_sink(renderer);
  KajoIdeGutterRenderer *self = KAJO_IDE_GUTTER_RENDERER(renderer);

  /* Exercise font cache rebuild across normal, NULL, and clamped sizes */
  kajo_ide_gutter_renderer_set_font(self, "JetBrains Mono", 16);
  kajo_ide_gutter_renderer_set_font(self, NULL, 6);
  kajo_ide_gutter_renderer_set_font(self, "Fira Code", 40);
  kajo_ide_gutter_renderer_set_relative_numbers(self, TRUE);

  /* Empty frame: begin() followed directly by end() with no snapshot_line()
   * must leave frame_cr == NULL safely without crashing or leaking. */
  GtkSourceGutterRendererClass *klass = GTK_SOURCE_GUTTER_RENDERER_GET_CLASS(renderer);
  g_assert_nonnull(klass->begin);
  g_assert_nonnull(klass->end);
  klass->begin(renderer, NULL);
  klass->end(renderer);

  /* Repeat once more to verify idempotent teardown */
  klass->begin(renderer, NULL);
  klass->end(renderer);

  kajo_ide_gutter_renderer_set_buffer(self, NULL);
  g_object_run_dispose(G_OBJECT(renderer));
  g_object_unref(renderer);
  ide_buffer_free(buf);
}

static const IdeDiagnostic *
ref_linear_get_line_diagnostic(const IdeBuffer *buf, guint line_1based)
{
  const GPtrArray *diags = ide_buffer_get_diagnostics(buf);
  const IdeDiagnostic *best = NULL;
  for (guint i = 0; i < diags->len; i++) {
    const IdeDiagnostic *d = g_ptr_array_index(diags, i);
    if (d->line == line_1based) {
      if (best == NULL || d->severity > best->severity) {
        best = d;
      }
    }
  }
  return best;
}

static void
test_gutter_frame_lookup_benchmark(void)
{
  const guint n_lines = 60;
  const guint n_diags = 500;
  const guint n_frames = 50;

  /* Build 60 long minified lines (64 KB each) */
  g_autofree char *chunk = g_malloc(65536 + 1);
  memset(chunk, 'x', 65536);
  chunk[65536] = '\0';

  GString *doc = g_string_sized_new((gsize)n_lines * 65540);
  for (guint i = 0; i < n_lines; i++) {
    g_string_append(doc, chunk);
    g_string_append(doc, (i % 2 == 0) ? "{\n" : ";\n");
  }

  IdeBuffer *buf = ide_buffer_new("bench_minified.js");
  ide_buffer_set_text(buf, doc->str);
  g_string_free(doc, TRUE);

  /* Add 500 diagnostics spread across lines 1..100 */
  for (guint i = 0; i < n_diags; i++) {
    guint line = (i % 100) + 1;
    IdeDiagSeverity sev = (IdeDiagSeverity)((i % 4) + 1);
    ide_buffer_add_diagnostic(buf, line, 1, sev, "bench diag", "lsp");
  }

  /* Verify exact equivalence across all 60 visible lines first */
  for (guint i = 0; i < n_lines; i++) {
    g_assert_true(ide_buffer_get_line_diagnostic(buf, i + 1) ==
                  ref_linear_get_line_diagnostic(buf, i + 1));
    g_assert_cmpint(ide_gutter_line_has_fold_start(buf, i), ==,
                    ref_line_has_fold_start_copy(buf, i));
  }

  guint64 before_hits = 0;
  gint64 t0 = g_get_monotonic_time();
  for (guint f = 0; f < n_frames; f++) {
    for (guint i = 0; i < n_lines; i++) {
      if (ref_linear_get_line_diagnostic(buf, i + 1) != NULL) before_hits++;
      if (ref_line_has_fold_start_copy(buf, i)) before_hits++;
    }
  }
  gint64 before_us = g_get_monotonic_time() - t0;

  guint64 after_hits = 0;
  gint64 t1 = g_get_monotonic_time();
  for (guint f = 0; f < n_frames; f++) {
    for (guint i = 0; i < n_lines; i++) {
      if (ide_buffer_get_line_diagnostic(buf, i + 1) != NULL) after_hits++;
      if (ide_gutter_line_has_fold_start(buf, i)) after_hits++;
    }
  }
  gint64 after_us = g_get_monotonic_time() - t1;

  g_assert_cmpuint(after_hits, ==, before_hits);
  g_test_message("Gutter 60-line x %u-frame lookup benchmark (500 diags, 64KB lines): "
                 "before=%lld us (%.1f us/frame), after=%lld us (%.1f us/frame), speedup=%.1fx",
                 n_frames,
                 (long long)before_us,
                 (double)before_us / (double)n_frames,
                 (long long)after_us,
                 (double)after_us / (double)n_frames,
                 after_us > 0 ? (double)before_us / (double)after_us : 999.0);
  g_assert_cmpint(after_us, <, before_us);

  ide_buffer_free(buf);
}

static void
picker_test_rm_rf(const char *path)
{
  if (path == NULL) {
    return;
  }
  GDir *dir = g_dir_open(path, 0, NULL);
  if (dir != NULL) {
    const char *name = NULL;
    while ((name = g_dir_read_name(dir)) != NULL) {
      g_autofree char *child = g_build_filename(path, name, NULL);
      if (g_file_test(child, G_FILE_TEST_IS_DIR)) {
        picker_test_rm_rf(child);
      } else {
        g_unlink(child);
      }
    }
    g_dir_close(dir);
    g_rmdir(path);
  } else {
    g_unlink(path);
  }
}

static gboolean
picker_test_stop_loop_cb(gpointer user_data)
{
  g_main_loop_quit((GMainLoop *)user_data);
  return G_SOURCE_REMOVE;
}

static void
picker_test_pump_ms(guint ms)
{
  GMainLoop *loop = g_main_loop_new(NULL, FALSE);
  g_timeout_add(ms, picker_test_stop_loop_cb, loop);
  g_main_loop_run(loop);
  g_main_loop_unref(loop);
}

static gboolean
picker_test_wait_walk_done(IdePicker *picker, guint max_ms)
{
  guint waited = 0;
  while (ide_picker_is_walk_in_flight_for_test(picker) && waited < max_ms) {
    picker_test_pump_ms(10);
    waited += 10;
  }
  /* Drain any remaining idle/task callbacks queued on the main context */
  while (g_main_context_iteration(NULL, FALSE)) {
  }
  return !ide_picker_is_walk_in_flight_for_test(picker);
}

static void
test_picker_async_walk_flat_2000_cap(void)
{
  if (!gtk_init_check()) {
    g_test_skip("GTK4 display not available");
    return;
  }

  g_autofree char *tmp_dir = g_dir_make_tmp("kajo-picker-cap-XXXXXX", NULL);
  g_assert_nonnull(tmp_dir);

  /* Create 2,500 files in a single flat directory to verify the in-loop cap */
  for (guint i = 0; i < 2500; i++) {
    g_autofree char *fpath = g_strdup_printf("%s/f_%04u.txt", tmp_dir, i);
    g_assert_true(g_file_set_contents(fpath, "x\n", 2, NULL));
  }

  IdePicker *picker = ide_picker_new(tmp_dir, NULL, NULL, NULL);
  GtkWidget *w = g_object_ref_sink(ide_picker_get_widget(picker));

  ide_picker_open_files(picker, tmp_dir);
  /* Must return asynchronously before populating the list */
  g_assert_true(ide_picker_is_visible(picker));
  g_assert_cmpuint(ide_picker_get_item_count_for_test(picker), ==, 0);

  /* Typing while the walk is in flight must filter results once walk finishes */
  ide_picker_append_input(picker, "f_000");

  g_assert_true(picker_test_wait_walk_done(picker, 5000));
  g_assert_cmpuint(ide_picker_get_item_count_for_test(picker), ==, 2000);
  g_assert_cmpuint(ide_picker_get_filtered_count_for_test(picker), >, 0);
  g_assert_cmpuint(ide_picker_get_filtered_count_for_test(picker), <, 2000);

  ide_picker_detach(picker);
  ide_picker_free(picker);
  g_object_run_dispose(G_OBJECT(w));
  g_object_unref(w);
  picker_test_rm_rf(tmp_dir);
}

static void
test_picker_async_walk_cancel_and_supersede(void)
{
  if (!gtk_init_check()) {
    g_test_skip("GTK4 display not available");
    return;
  }

  g_autofree char *dir_a = g_dir_make_tmp("kajo-picker-sup-a-XXXXXX", NULL);
  g_autofree char *dir_b = g_dir_make_tmp("kajo-picker-sup-b-XXXXXX", NULL);
  g_assert_nonnull(dir_a);
  g_assert_nonnull(dir_b);

  for (guint i = 0; i < 400; i++) {
    g_autofree char *p = g_strdup_printf("%s/alpha_%03u.c", dir_a, i);
    g_assert_true(g_file_set_contents(p, "int a;\n", -1, NULL));
  }
  for (guint i = 0; i < 7; i++) {
    g_autofree char *p = g_strdup_printf("%s/beta_%02u.c", dir_b, i);
    g_assert_true(g_file_set_contents(p, "int b;\n", -1, NULL));
  }

  IdePicker *picker = ide_picker_new(dir_a, NULL, NULL, NULL);
  GtkWidget *w = g_object_ref_sink(ide_picker_get_widget(picker));

  /* 1. Supersede first walk with second walk immediately */
  ide_picker_open_files(picker, dir_a);
  ide_picker_open_files(picker, dir_b);
  g_assert_true(picker_test_wait_walk_done(picker, 5000));
  /* Give any stale callback from dir_a time to arrive and be ignored */
  picker_test_pump_ms(60);
  g_assert_cmpuint(ide_picker_get_item_count_for_test(picker), ==, 7);

  /* 2. Open then immediately close: cancelled walk must not populate */
  ide_picker_open_files(picker, dir_a);
  ide_picker_close(picker);
  g_assert_false(ide_picker_is_visible(picker));
  picker_test_pump_ms(100);
  g_assert_cmpuint(ide_picker_get_item_count_for_test(picker), ==, 0);

  ide_picker_detach(picker);
  ide_picker_free(picker);
  g_object_run_dispose(G_OBJECT(w));
  g_object_unref(w);
  picker_test_rm_rf(dir_a);
  picker_test_rm_rf(dir_b);
}

static void
test_picker_debounced_bounded_preview(void)
{
  if (!gtk_init_check()) {
    g_test_skip("GTK4 display not available");
    return;
  }

  g_autofree char *tmp_dir = g_dir_make_tmp("kajo-picker-prev-XXXXXX", NULL);
  g_assert_nonnull(tmp_dir);

  /* Create 4 files; one is 80 KiB (well above the 24,576-byte preview cap) */
  gsize big_sz = 80 * 1024;
  g_autofree char *big_buf = g_malloc(big_sz + 1);
  memset(big_buf, 'A', big_sz);
  for (gsize i = 79; i < big_sz; i += 80) {
    big_buf[i] = '\n';
  }
  big_buf[big_sz] = '\0';

  g_autofree char *f0 = g_build_filename(tmp_dir, "01_first.c", NULL);
  g_autofree char *f1 = g_build_filename(tmp_dir, "02_second.c", NULL);
  g_autofree char *f2 = g_build_filename(tmp_dir, "03_third.c", NULL);
  g_autofree char *f3 = g_build_filename(tmp_dir, "04_big.c", NULL);
  g_assert_true(g_file_set_contents(f0, "int first = 1;\n", -1, NULL));
  g_assert_true(g_file_set_contents(f1, "int second = 2;\n", -1, NULL));
  g_assert_true(g_file_set_contents(f2, "int third = 3;\n", -1, NULL));
  g_assert_true(g_file_set_contents(f3, big_buf, (gssize)big_sz, NULL));

  IdePicker *picker = ide_picker_new(tmp_dir, NULL, NULL, NULL);
  GtkWidget *w = g_object_ref_sink(ide_picker_get_widget(picker));

  /* Open via open_buffers so order is deterministic: f0, f1, f2, f3, f_missing */
  g_autofree char *f_missing = g_build_filename(tmp_dir, "05_missing.c", NULL);
  IdeBuffer *b0 = ide_buffer_new(f0);
  IdeBuffer *b1 = ide_buffer_new(f1);
  IdeBuffer *b2 = ide_buffer_new(f2);
  IdeBuffer *b3 = ide_buffer_new(f3);
  IdeBuffer *b4 = ide_buffer_new(f_missing);

  GPtrArray *bufs = g_ptr_array_new();
  g_ptr_array_add(bufs, b0);
  g_ptr_array_add(bufs, b1);
  g_ptr_array_add(bufs, b2);
  g_ptr_array_add(bufs, b3);
  g_ptr_array_add(bufs, b4);

  ide_picker_open_buffers(picker, bufs);
  /* Rapidly step through items within the 50 ms debounce window */
  ide_picker_move_next(picker);
  ide_picker_move_next(picker);
  ide_picker_move_next(picker); /* lands on 04_big.c */

  /* Before debounce fires, zero async file reads should have started */
  g_assert_cmpuint(ide_picker_get_preview_read_count_for_test(picker), ==, 0);

  /* Wait past the 50 ms debounce and async GIO read completion */
  picker_test_pump_ms(160);

  /* All 4 rapid selections must have coalesced into a single read */
  g_assert_cmpuint(ide_picker_get_preview_read_count_for_test(picker), ==, 1);

  /* Preview text must be bounded to at most 24,576 bytes */
  g_autofree char *preview = ide_picker_dup_preview_text_for_test(picker);
  g_assert_nonnull(preview);
  g_assert_cmpuint(strlen(preview), ==, 24576);

  /* Selecting the already-displayed file again must not trigger another read */
  ide_picker_move_prev(picker); /* 03_third.c (debounced, not fired yet) */
  ide_picker_move_next(picker); /* back to 04_big.c (already displayed) */
  picker_test_pump_ms(120);
  g_assert_cmpuint(ide_picker_get_preview_read_count_for_test(picker), ==, 1);

  /* Selecting a nonexistent file must show the exact unreadable fallback text */
  ide_picker_move_next(picker); /* 05_missing.c */
  picker_test_pump_ms(160);
  g_assert_cmpuint(ide_picker_get_preview_read_count_for_test(picker), ==, 2);
  g_autofree char *err_preview = ide_picker_dup_preview_text_for_test(picker);
  g_assert_cmpstr(err_preview, ==, "[Unable to read file preview]");

  g_ptr_array_unref(bufs);
  ide_buffer_free(b0);
  ide_buffer_free(b1);
  ide_buffer_free(b2);
  ide_buffer_free(b3);
  ide_buffer_free(b4);
  ide_picker_detach(picker);
  ide_picker_free(picker);
  g_object_run_dispose(G_OBJECT(w));
  g_object_unref(w);
  picker_test_rm_rf(tmp_dir);
}

static void
test_picker_detach_free_during_inflight_ops(void)
{
  if (!gtk_init_check()) {
    g_test_skip("GTK4 display not available");
    return;
  }

  g_autofree char *tmp_dir = g_dir_make_tmp("kajo-picker-life-XXXXXX", NULL);
  g_assert_nonnull(tmp_dir);

  for (guint i = 0; i < 300; i++) {
    g_autofree char *p = g_strdup_printf("%s/file_%03u.c", tmp_dir, i);
    g_assert_true(g_file_set_contents(p, "int main(void) { return 0; }\n", -1, NULL));
  }

  /* 1. Detach (idempotent) + free while async walk is in flight */
  IdePicker *p1 = ide_picker_new(tmp_dir, NULL, NULL, NULL);
  GtkWidget *w1 = g_object_ref_sink(ide_picker_get_widget(p1));
  ide_picker_open_files(p1, tmp_dir);
  ide_picker_detach(p1);
  ide_picker_detach(p1);
  ide_picker_free(p1);
  g_object_run_dispose(G_OBJECT(w1));
  g_object_unref(w1);

  /* 2. Detach + free while debounced preview timer & async read are in flight */
  IdePicker *p2 = ide_picker_new(tmp_dir, NULL, NULL, NULL);
  GtkWidget *w2 = g_object_ref_sink(ide_picker_get_widget(p2));
  ide_picker_open_files(p2, tmp_dir);
  g_assert_true(picker_test_wait_walk_done(p2, 5000));
  /* Let debounce fire so g_file_read_async is in flight */
  picker_test_pump_ms(55);
  ide_picker_detach(p2);
  ide_picker_free(p2);
  g_object_run_dispose(G_OBJECT(w2));
  g_object_unref(w2);

  /* Pump main loop to let all cancelled/late async callbacks drain safely */
  picker_test_pump_ms(120);
  picker_test_rm_rf(tmp_dir);
}

static gboolean
tree_test_wait_for_entry(IdeTree *tree, const char *rel_path, gboolean want_present, gint64 max_ms)
{
  gint64 deadline = g_get_monotonic_time() + max_ms * 1000;
  GMainContext *ctx = g_main_context_default();
  while (g_get_monotonic_time() < deadline) {
    while (g_main_context_iteration(ctx, FALSE)) {
    }
    if (ide_tree_has_entry_named_for_test(tree, rel_path) == want_present) {
      return TRUE;
    }
    g_usleep(10000);
  }
  while (g_main_context_iteration(ctx, FALSE)) {
  }
  return ide_tree_has_entry_named_for_test(tree, rel_path) == want_present;
}

static void
test_tree_live_fs_watch_root_and_expanded_subdir(void)
{
  if (!gtk_init_check()) {
    g_test_skip("GTK4 display not available");
    return;
  }

  g_autofree char *tmp_dir = g_dir_make_tmp("kajo-tree-watch-XXXXXX", NULL);
  g_assert_nonnull(tmp_dir);
  g_autofree char *sub_dir = g_build_filename(tmp_dir, "sub", NULL);
  g_assert_cmpint(g_mkdir_with_parents(sub_dir, 0755), ==, 0);

  g_autofree char *main_c = g_build_filename(tmp_dir, "main.c", NULL);
  g_autofree char *sub_init_c = g_build_filename(sub_dir, "init.c", NULL);
  g_assert_true(g_file_set_contents(main_c, "int main(void) { return 0; }\n", -1, NULL));
  g_assert_true(g_file_set_contents(sub_init_c, "void init(void) {}\n", -1, NULL));

  IdeTree *tree = ide_tree_new(tmp_dir, NULL, NULL);
  GtkWidget *w = g_object_ref_sink(ide_tree_get_widget(tree));

  g_assert_cmpuint(ide_tree_get_monitor_count_for_test(tree), ==, 1);
  g_assert_true(ide_tree_has_entry_named_for_test(tree, "sub"));
  g_assert_true(ide_tree_has_entry_named_for_test(tree, "main.c"));
  g_assert_false(ide_tree_has_entry_named_for_test(tree, "sub/init.c"));

  /* 1. External file creation in workspace root updates tree automatically */
  g_autofree char *ext_c = g_build_filename(tmp_dir, "created_externally.c", NULL);
  g_assert_true(g_file_set_contents(ext_c, "int ext = 1;\n", -1, NULL));
  g_assert_true(tree_test_wait_for_entry(tree, "created_externally.c", TRUE, 1500));

  /* 2. Expanding 'sub' (index 0 since directories sort before files) watches it */
  ide_tree_move_top(tree);
  ide_tree_toggle_or_open(tree);
  g_assert_true(ide_tree_has_entry_named_for_test(tree, "sub/init.c"));
  g_assert_cmpuint(ide_tree_get_monitor_count_for_test(tree), ==, 2);

  /* 3. External file creation inside expanded subdirectory updates tree */
  g_autofree char *sub_new_c = g_build_filename(sub_dir, "added_in_sub.c", NULL);
  g_assert_true(g_file_set_contents(sub_new_c, "void sub_added(void) {}\n", -1, NULL));
  g_assert_true(tree_test_wait_for_entry(tree, "sub/added_in_sub.c", TRUE, 1500));

  /* 4. External file deletion removes the entry automatically */
  g_assert_cmpint(g_unlink(ext_c), ==, 0);
  g_assert_true(tree_test_wait_for_entry(tree, "created_externally.c", FALSE, 1500));

  /* 5. Collapsing 'sub' releases its directory monitor */
  ide_tree_move_top(tree);
  ide_tree_collapse_or_parent(tree);
  g_assert_false(ide_tree_has_entry_named_for_test(tree, "sub/init.c"));
  g_assert_cmpuint(ide_tree_get_monitor_count_for_test(tree), ==, 1);

  ide_tree_detach(tree);
  g_assert_cmpuint(ide_tree_get_monitor_count_for_test(tree), ==, 0);
  ide_tree_free(tree);
  g_object_run_dispose(G_OBJECT(w));
  g_object_unref(w);
  picker_test_rm_rf(tmp_dir);
}

static void
test_tree_detach_free_with_pending_fs_refresh(void)
{
  if (!gtk_init_check()) {
    g_test_skip("GTK4 display not available");
    return;
  }

  g_autofree char *tmp_dir = g_dir_make_tmp("kajo-tree-life-XXXXXX", NULL);
  g_assert_nonnull(tmp_dir);

  IdeTree *tree = ide_tree_new(tmp_dir, NULL, NULL);
  GtkWidget *w = g_object_ref_sink(ide_tree_get_widget(tree));

  /* Trigger fs monitor event to arm debounce timer, then immediately detach & free */
  g_autofree char *f = g_build_filename(tmp_dir, "burst.c", NULL);
  g_assert_true(g_file_set_contents(f, "int x;\n", -1, NULL));
  picker_test_pump_ms(20);

  ide_tree_detach(tree);
  ide_tree_detach(tree);
  ide_tree_free(tree);
  g_object_run_dispose(G_OBJECT(w));
  g_object_unref(w);

  /* Drain past the 150 ms debounce window to ensure no UAF or dangling timers */
  picker_test_pump_ms(220);
  picker_test_rm_rf(tmp_dir);
}

int
main(int argc, char *argv[])
{
  g_setenv("GTK_A11Y", "none", FALSE);
  g_setenv("GSK_RENDERER", "cairo", FALSE);
  g_setenv("GSETTINGS_BACKEND", "memory", FALSE);
  g_setenv("DBUS_SESSION_BUS_ADDRESS", "", TRUE);

  g_test_init(&argc, &argv, NULL);

  g_test_add_func("/ide/buffer/utf8-utf16-lsp-coordinates", test_utf8_utf16_lsp_coordinates);
  g_test_add_func("/ide/buffer/nordic-structural-text-objects", test_nordic_structural_text_objects);
  g_test_add_func("/ide/buffer/line-diffs-and-unified-diff", test_line_diffs_and_unified_diff);
  g_test_add_func("/ide/buffer/alternate-path-and-atomic-buffer", test_alternate_path_and_atomic_buffer);
  g_test_add_func("/ide/buffer/git-porcelain-fuzzy-and-search", test_git_porcelain_fuzzy_and_search_parsers);
  g_test_add_func("/ide/buffer/semantic-token-highlighter", test_semantic_token_highlighter);
  g_test_add_func("/ide/buffer/treesitter-incremental-tags", test_treesitter_incremental_tags_match_fresh);
  g_test_add_func("/ide/buffer/coalesced-highlight-and-tag-scheme-guard",
                  test_coalesced_highlight_and_tag_scheme_guard);
  g_test_add_func("/ide/buffer/ts-lru-eviction-and-lazy-restore",
                  test_ts_lru_eviction_and_lazy_restore);
  g_test_add_func("/ide/buffer/zero-copy-line-diffs-parity", test_zero_copy_line_diffs_parity);
  g_test_add_func("/ide/buffer/coalesced-diff-recompute-and-cancel",
                  test_coalesced_diff_recompute_and_cancel);
  g_test_add_func("/ide/buffer/help-palette-leader-crosscheck", test_help_palette_leader_chords_crosscheck);
  g_test_add_func("/ide/buffer/tree-prompt-routing", test_tree_prompt_confirm_cancel_routing);
  g_test_add_func("/ide/buffer/which-key-hud-table", test_which_key_hud_matches_chord_table);
  g_test_add_func("/ide/buffer/documented-palette-count", test_documented_palette_count);
  g_test_add_func("/ide/buffer/atomic-save-mode", test_atomic_save_preserves_mode);
  g_test_add_func("/ide/buffer/vasm-diagnostics", test_vasm_diagnostics_are_clickable);
  g_test_add_func("/ide/buffer/file-monitor-self-save-reload-collision",
                  test_file_monitor_self_save_reload_and_collision);
  g_test_add_func("/ide/buffer/gutter-relative-and-conditional-bp",
                  test_gutter_relative_numbers_and_conditional_breakpoints);
  g_test_add_func("/ide/buffer/diagnostic-line-index",
                  test_diagnostic_line_index_precedence_and_clear);
  g_test_add_func("/ide/buffer/gutter-zero-copy-fold-start",
                  test_gutter_zero_copy_fold_start);
  g_test_add_func("/ide/buffer/gutter-frame-lifecycle-and-font-cache",
                  test_gutter_frame_lifecycle_and_font_cache);
  g_test_add_func("/ide/buffer/gutter-frame-lookup-benchmark",
                  test_gutter_frame_lookup_benchmark);
  g_test_add_func("/ide/picker/async-walk-flat-2000-cap",
                  test_picker_async_walk_flat_2000_cap);
  g_test_add_func("/ide/picker/async-walk-cancel-and-supersede",
                  test_picker_async_walk_cancel_and_supersede);
  g_test_add_func("/ide/picker/debounced-bounded-preview",
                  test_picker_debounced_bounded_preview);
  g_test_add_func("/ide/picker/detach-free-during-inflight-ops",
                  test_picker_detach_free_during_inflight_ops);
  g_test_add_func("/ide/tree/live-fs-watch-root-and-expanded-subdir",
                  test_tree_live_fs_watch_root_and_expanded_subdir);
  g_test_add_func("/ide/tree/detach-free-with-pending-fs-refresh",
                  test_tree_detach_free_with_pending_fs_refresh);

  return g_test_run();
}
