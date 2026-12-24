#include "ide_picker.h"
#include "ide_buffer.h"
#include "../common/alive_token.h"
#include "../common/kajo_widget_detach.h"

#include <gtksourceview/gtksource.h>
#include <string.h>

#define IDE_PICKER_MAX_WALK_DEPTH      8u
#define IDE_PICKER_MAX_WALK_FILES      2000u
#define IDE_PICKER_PREVIEW_MAX_BYTES   24576u
#define IDE_PICKER_PREVIEW_DEBOUNCE_MS 50u

typedef struct {
  char         *category;
  char         *title;
  char         *label;
  char         *subtitle;
  char         *abs_path;
  guint         line_1based;
  guint         col_1based;
  IdeActionType cmd_action;
  gint          score;
} IdePickerItem;

struct _IdePicker {
  KajoAliveToken     *alive;
  char               *workspace_root;
  GCancellable       *walk_cancel;
  guint64             walk_gen;
  GCancellable       *preview_cancel;
  guint64             preview_gen;
  guint               preview_debounce_id;
  char               *pending_preview_path;
  guint               pending_preview_line;
  char               *displayed_preview_path;
  guint               displayed_preview_line;
  guint64             preview_read_count;
  GCancellable       *grep_cancel;     /* in-flight live grep; cancelled in _free() */
  GSubprocess        *grep_proc;
  char               *grep_done_query; /* query whose results are in all_items */
  IdePickerMode       mode;
  IdePickerOpenFileCb open_file_cb;
  IdePickerCommandCb  command_cb;
  gpointer            cb_data;

  GtkWidget          *backdrop_box;
  GtkWidget          *card_box;
  GtkWidget          *header_title;
  GtkWidget          *count_badge;
  GtkWidget          *search_entry;
  GtkWidget          *category_scroll;
  GtkWidget          *category_bar;
  GtkWidget          *help_col_header;
  GtkWidget          *col_chord;
  GtkWidget          *col_cmd;
  GtkWidget          *col_cat;
  GtkWidget          *col_desc;
  GtkWidget          *paned;
  GtkWidget          *list_scroll;
  GtkWidget          *list_box;
  GtkWidget          *preview_pane;
  GtkWidget          *preview_header_lbl;
  GtkWidget          *preview_scrolled;
  GtkWidget          *preview_view;
  GtkSourceBuffer    *preview_buf;
  GtkWidget          *footer_left_lbl;
  GtkWidget          *footer_mid_lbl;
  GtkWidget          *footer_right_lbl;

  char               *active_category;
  GPtrArray          *all_items;
  GPtrArray          *filtered_items;
  gint                selected_idx;
  gboolean            updating_selection;
  int                 card_width;
  int                 help_tier;
  gboolean            surface_connected;
};

static const IdeHelpCommandSpec kHelpCommands[] = {
  /* 1. Navigation & Viewport */
  { "NAVIGATION", "Move Left", "Move cursor left 1 column", "h / Left", IDE_ACTION_MOVE_LEFT },
  { "NAVIGATION", "Move Right", "Move cursor right 1 column", "l / Right", IDE_ACTION_MOVE_RIGHT },
  { "NAVIGATION", "Move Up", "Move cursor up 1 row", "k / Up", IDE_ACTION_MOVE_UP },
  { "NAVIGATION", "Move Down", "Move cursor down 1 row", "j / Down", IDE_ACTION_MOVE_DOWN },
  { "NAVIGATION", "Line Start", "Jump to beginning of current line", "0 / Home / g h", IDE_ACTION_MOVE_LINE_START },
  { "NAVIGATION", "Line End", "Jump to end of current line", "$ / End / g l", IDE_ACTION_MOVE_LINE_END },
  { "NAVIGATION", "Buffer Start", "Jump to very first line of buffer", "g g / Ctrl+Home", IDE_ACTION_MOVE_BUFFER_START },
  { "NAVIGATION", "Buffer End", "Jump to very last line of buffer", "G / Ctrl+End", IDE_ACTION_MOVE_BUFFER_END },
  { "NAVIGATION", "Page Up", "Scroll viewport up by 18 lines", "Ctrl+U / PgUp", IDE_ACTION_PAGE_UP },
  { "NAVIGATION", "Page Down", "Scroll viewport down by 18 lines", "Ctrl+D / PgDn", IDE_ACTION_PAGE_DOWN },
  { "NAVIGATION", "Jumplist Back", "Jump backward in cross-file location history", "Ctrl+O", IDE_ACTION_JUMPLIST_BACK },
  { "NAVIGATION", "Jumplist Forward", "Jump forward in cross-file location history", "Ctrl+I", IDE_ACTION_JUMPLIST_FORWARD },
  { "NAVIGATION", "Word Backward", "Move cursor one word backward", "Alt+Left", IDE_ACTION_MOVE_WORD_BACKWARD },
  { "NAVIGATION", "Word Forward", "Move cursor one word forward", "Alt+Right", IDE_ACTION_MOVE_WORD_FORWARD },

  /* 2. Selection-First & Mutations */
  { "SELECT & EDIT", "Select Word", "Select word forward and enter SELECT mode", "w", IDE_ACTION_SELECT_WORD },
  { "SELECT & EDIT", "Select Word Back", "Select word backward and enter SELECT mode", "b", IDE_ACTION_SELECT_WORD_BACKWARD },
  { "SELECT & EDIT", "Select Line", "Select entire current line (repeat x to extend)", "x", IDE_ACTION_SELECT_LINE },
  { "SELECT & EDIT", "Visual Select Mode", "Toggle character-wise SELECT mode at cursor", "v", IDE_ACTION_NONE },
  { "SELECT & EDIT", "Insert Mode", "Enter INSERT mode before cursor", "i", IDE_ACTION_NONE },
  { "SELECT & EDIT", "Append Mode", "Enter INSERT mode after cursor", "a", IDE_ACTION_NONE },
  { "SELECT & EDIT", "Open Line Below", "Insert newline below and enter INSERT mode", "o", IDE_ACTION_NONE },
  { "SELECT & EDIT", "Open Line Above", "Insert newline above and enter INSERT mode", "O", IDE_ACTION_NONE },
  { "SELECT & EDIT", "Fast Exit Insert", "Type j then k within 200ms to return to NORMAL", "j k", IDE_ACTION_NONE },
  { "SELECT & EDIT", "Collapse Selection", "Collapse active selection and return to NORMAL", "Esc", IDE_ACTION_COLLAPSE_SELECTION },
  { "SELECT & EDIT", "Delete Selection", "Delete active selection (or char under cursor)", "d", IDE_ACTION_DELETE_SELECTION },
  { "SELECT & EDIT", "Change Selection", "Delete selection and immediately enter INSERT", "c", IDE_ACTION_CHANGE_SELECTION },
  { "SELECT & EDIT", "Yank to Clipboard", "Copy selection (or current line) to Wayland clipboard", "y / Ctrl+C", IDE_ACTION_YANK },
  { "SELECT & EDIT", "Paste Clipboard", "Paste clipboard contents after / before cursor", "p / P / Ctrl+V", IDE_ACTION_PASTE_AFTER },
  { "SELECT & EDIT", "Undo", "Undo last buffer edit transaction", "u / Ctrl+Z", IDE_ACTION_UNDO },
  { "SELECT & EDIT", "Redo", "Redo previously undone edit transaction", "U / Ctrl+Y / Ctrl+R", IDE_ACTION_REDO },
  { "SELECT & EDIT", "Indent / Outdent", "Indent or outdent selected lines by 1 tab stop", "> / <", IDE_ACTION_INDENT },

  /* 3. Nordic Semantic Text Objects */
  { "OBJECTS", "Function Object", "Select inside / around brace-delimited function body { ... }", "m i f / m a f", IDE_ACTION_NONE },
  { "OBJECTS", "Class / Struct", "Select inside / around struct, class, or TOML table", "m i c / m a c", IDE_ACTION_NONE },
  { "OBJECTS", "Block Object {}", "Select inside / around curly brace block { ... }", "m i b / m a b", IDE_ACTION_NONE },
  { "OBJECTS", "Array Object []", "Select inside / around bracket array [ ... ]", "m i a / m a a", IDE_ACTION_NONE },
  { "OBJECTS", "Parens Object ()", "Select inside / around parenthesized group ( ... )", "m i p / m a p", IDE_ACTION_NONE },
  { "OBJECTS", "Quotes Object", "Select inside / around quoted string \"...\" or '...'", "m i q / m a q", IDE_ACTION_NONE },
  { "OBJECTS", "Word Object", "Select inside / around identifier word under cursor", "m i w / m a w", IDE_ACTION_NONE },

  /* 4. Space Leader Catalog */
  { "LEADER", "Fuzzy Find Files", "Open workspace file picker with syntax preview", "Space Space / Space f f", IDE_ACTION_PICKER_OPEN_FILES },
  { "LEADER", "Live Ripgrep", "Real-time workspace regex search via ripgrep", "Ctrl+Shift+F / Space /", IDE_ACTION_PICKER_OPEN_GREP },
  { "LEADER", "Switch Buffers", "Fuzzy filter across currently open editor buffers", "Space b b / Space ,", IDE_ACTION_PICKER_OPEN_BUFFERS },
  { "LEADER", "Save Buffer", "Atomically save active buffer to disk", "Space w s / Space f s / Ctrl+S", IDE_ACTION_SAVE },
  { "LEADER", "Save All Buffers", "Atomically save all modified open buffers", "Space w a / Space f a", IDE_ACTION_SAVE_ALL },
  { "LEADER", "Close Buffer", "Close active buffer tab", "Space q / Space b d", IDE_ACTION_BUFFER_CLOSE },
  { "LEADER", "Force Close Buffer", "Force close active buffer without saving", "Space Q / Space b D / Space w q", IDE_ACTION_BUFFER_FORCE_CLOSE },
  { "LEADER", "Alternate File", "Switch between .c source, .h header, and unit test", "Space a", IDE_ACTION_ALTERNATE_FILE },
  { "LEADER", "In-Buffer Search", "Start incremental case-insensitive search in buffer", "Ctrl+F / / / Space s f", IDE_ACTION_SEARCH_OPEN },
  { "LEADER", "Next / Prev Match", "Jump to next or previous in-buffer search match", "n / N", IDE_ACTION_SEARCH_NEXT },
  { "LEADER", "Replace in Buffer", "Open Search & Replace drawer for active buffer", "Space s r", IDE_ACTION_REPLACE_OPEN },
  { "LEADER", "Replace in Project", "Open project-wide Search & Replace with diff preview", "Space s p", IDE_ACTION_PROJECT_REPLACE_OPEN },
  { "LEADER", "Clear Highlights", "Clear active search match highlights", "Space c h", IDE_ACTION_SEARCH_CLEAR_HIGHLIGHT },
  { "LEADER", "Next Diff Hunk", "Jump to next modified diff hunk in buffer", "Space n h", IDE_ACTION_NEXT_HUNK },
  { "LEADER", "Prev Diff Hunk", "Jump to previous modified diff hunk in buffer", "Space p h", IDE_ACTION_PREV_HUNK },
  { "LEADER", "Help & Palette", "Toggle this Help & Keyboard Reference modal", "? / F1 / Space h", IDE_ACTION_HELP_TOGGLE },

  /* 5. File Tree Explorer */
  { "FILE TREE", "Toggle File Tree", "Toggle left workspace File Tree sidebar", "Ctrl+B / Space e", IDE_ACTION_TOGGLE_FILE_TREE },
  { "FILE TREE", "Open / Expand", "Open selected file or toggle folder expansion", "Enter / l / Right", IDE_ACTION_TREE_TOGGLE_OR_OPEN },
  { "FILE TREE", "Collapse / Parent", "Collapse open folder or jump to parent directory", "h / Left / Backspace", IDE_ACTION_TREE_COLLAPSE_OR_PARENT },
  { "FILE TREE", "New File in Tree", "Prompt to create a new file in selected directory", "Tree: a", IDE_ACTION_TREE_CREATE_FILE },
  { "FILE TREE", "New Folder in Tree", "Prompt to create a new folder in selected directory", "Tree: A", IDE_ACTION_TREE_CREATE_DIR },
  { "FILE TREE", "Delete in Tree", "Delete selected file or directory from workspace", "Tree: d", IDE_ACTION_TREE_DELETE },
  { "FILE TREE", "Refresh Git Tree", "Rescan workspace filesystem and git status badges", "Tree: r", IDE_ACTION_TREE_REFRESH },

  /* 6. LSP 3.17 Code Intelligence */
  { "LSP", "Go to Definition", "Jump to symbol definition via clangd / gopls / rust-analyzer", "g d / Space g d", IDE_ACTION_LSP_DEFINITION },
  { "LSP", "Go to Implementation", "Jump to interface or trait implementation", "Space g i", IDE_ACTION_LSP_IMPLEMENTATION },
  { "LSP", "Find References", "List all workspace references to symbol under cursor via LSP", "g r / Space g r", IDE_ACTION_LSP_REFERENCES },
  { "LSP", "Signature Help", "Show active function signature and parameter hint popover", "Ctrl+Shift+Space / Space g s", IDE_ACTION_LSP_SIGNATURE_HELP },
  { "LSP", "Call Hierarchy (Incoming)", "Show incoming callers of symbol under cursor (Tab flips direction)", "Space g c", IDE_ACTION_LSP_CALL_HIERARCHY_IN },
  { "LSP", "Call Hierarchy (Outgoing)", "Show outgoing callees of symbol under cursor (Tab flips direction)", "Space g o", IDE_ACTION_LSP_CALL_HIERARCHY_OUT },
  { "LSP", "Hover Documentation", "Show pixel-anchored signature and doc comment popover", "K / Space k", IDE_ACTION_LSP_HOVER },
  { "LSP", "Autocomplete", "Trigger pixel-anchored LSP completion popover at cursor", "Ctrl+Space", IDE_ACTION_LSP_COMPLETE },
  { "LSP", "Code Actions", "Open LSP quickfix and refactoring action menu", "Space c a", IDE_ACTION_LSP_CODE_ACTION },
  { "LSP", "Rename Symbol", "Rename identifier across workspace via LSP", "Space c r", IDE_ACTION_LSP_RENAME },
  { "TASKS", "Build Project", "Build with Maven / Gradle / Meson / CMake / Cargo / Go / Make (detected from the file)", "Space r b", IDE_ACTION_TASK_BUILD },
  { "TASKS", "Run Tests", "Run the project's test suite (mvn test, gradle test, meson test, ctest, cargo test, go test)", "Space r t", IDE_ACTION_TASK_TEST },
  { "TASKS", "Run Current File / Project", "Run the main class (Java), package (Go) or crate (Rust); output in the build drawer", "Space r r", IDE_ACTION_TASK_RUN },
  { "TASKS", "Clean Project", "Clean build outputs", "Space r c", IDE_ACTION_TASK_CLEAN },
  { "LSP", "Format Buffer", "Format the whole buffer with the language server (gofmt, clang-format, jdt, rustfmt)", "Space c f", IDE_ACTION_LSP_FORMAT },
  { "LSP", "Next Diagnostic", "Jump to next LSP error or warning in buffer", "Space n d / ] d", IDE_ACTION_NEXT_DIAGNOSTIC },
  { "LSP", "Prev Diagnostic", "Jump to previous LSP error or warning in buffer", "Space p d / [ d", IDE_ACTION_PREV_DIAGNOSTIC },
  { "LSP", "Nordic Quick Step", "Step forward / backward across diagnostics or tabs", "ä / ö", IDE_ACTION_STEP_FORWARD },

  /* 7. DAP Interactive Debugger */
  { "DEBUGGER", "Toggle Breakpoint", "Set or clear red breakpoint dot on current line", "F9 / Space d b", IDE_ACTION_DAP_TOGGLE_BREAKPOINT },
  { "DEBUGGER", "Conditional Breakpoint", "Set or edit condition expression for breakpoint on current line", "Shift+F9 / Space d B", IDE_ACTION_DAP_CONDITIONAL_BREAKPOINT },
  { "DEBUGGER", "Start Debug Session", "Launch gdb / lldb / delve DAP session for target", "Space d d", IDE_ACTION_DAP_START },
  { "DEBUGGER", "Continue Execution", "Start or resume paused program execution", "F5 / Space d c", IDE_ACTION_DAP_CONTINUE },
  { "DEBUGGER", "Step Over Line", "Execute current line without stepping into calls", "F10 / Space d n", IDE_ACTION_DAP_STEP_OVER },
  { "DEBUGGER", "Step Into Function", "Step into function call on current line", "F11 / Space d i", IDE_ACTION_DAP_STEP_INTO },
  { "DEBUGGER", "Step Out of Function", "Finish current function and pause at caller", "F12 / Shift+F11 / Space d o", IDE_ACTION_DAP_STEP_OUT },
  { "DEBUGGER", "Pause Execution", "Pause running debuggee process", "Space d p", IDE_ACTION_DAP_PAUSE },
  { "DEBUGGER", "Stop Debugger", "Terminate active DAP debug session", "Shift+F5 / Space d q", IDE_ACTION_DAP_STOP },
  { "DEBUGGER", "DAP Inspector Drawer", "Open 3-pane Call Stack, Scopes & REPL drawer", "Space d v", IDE_ACTION_DAP_TOGGLE_VIEW },

  /* 8. Graphical Markdown & Cairo Vector Mermaid */
  { "MARKDOWN", "GUI Markdown Split", "Toggle side-by-side GUI Markdown & Mermaid preview", "Space m p", IDE_ACTION_TOGGLE_MARKDOWN_PREVIEW },
  { "MARKDOWN", "Mermaid Vector Drawer", "Open Cairo vector Mermaid diagram viewer in drawer", "Space m m / Space m d", IDE_ACTION_TOGGLE_MERMAID_MODE },
  { "MARKDOWN", "Toggle Task Checkbox", "Toggle GFM task item - [ ] <-> - [x] on current line", "Space m t", IDE_ACTION_TOGGLE_CHECKLIST },

  /* 9. AI Agent IPC & Batch Diff Review */
  { "AGENT", "Review Agent Diffs", "Open AI Agent batch transaction unified diff drawer", "Space d s", IDE_ACTION_AGENT_REVIEW_OPEN },
  { "AGENT", "Accept All Agent Edits", "Accept all pending AI agent modifications across files", "Space d a", IDE_ACTION_AGENT_ACCEPT_ALL },
  { "AGENT", "Revert All Agent Edits", "Atomically roll back all pending AI agent modifications", "Space d r", IDE_ACTION_AGENT_REVERT_ALL },

  /* 10. Panes, Tabs & Typography Zoom */
  { "LAYOUT", "Cycle Pane Focus", "Cycle keyboard focus between Editor, Tree, and Drawer", "Ctrl+W / Space w w", IDE_ACTION_PANE_CYCLE },
  { "LAYOUT", "Prev / Next Tab", "Switch to previous or next open buffer tab", "H / L", IDE_ACTION_TAB_PREV },
  { "LAYOUT", "Direct Tab 1..9", "Jump directly to buffer tab 1 through 9", "Alt+1 .. Alt+9", IDE_ACTION_TAB_SWITCH },
  { "LAYOUT", "Build Output Drawer", "Toggle bottom Build / Quickfix / Search drawer", "Space o", IDE_ACTION_TOGGLE_DRAWER },
  { "LAYOUT", "Resize File Tree", "Grow or shrink File Tree sidebar width (+/- 24px)", "Space w > / <", IDE_ACTION_RESIZE_TREE_GROW },
  { "LAYOUT", "Resize Bottom Drawer", "Grow or shrink Bottom Drawer height (+/- 30px)", "Space w + / -", IDE_ACTION_RESIZE_DRAWER_GROW },
  { "LAYOUT", "Zoom Editor Font", "Increase, decrease, or reset editor font size (10-24px)", "Ctrl++ / Ctrl+- / Ctrl+0", IDE_ACTION_NONE },
  { "LAYOUT", "IDE Settings", "Open Kajo Settings on the IDE configuration page", "Ctrl+,", IDE_ACTION_NONE },
  { "LAYOUT", "Close IDE Window", "Close the IDE window (honors Hot Exit / unsaved confirmation)", "Ctrl+Q", IDE_ACTION_NONE },
  { "LAYOUT", "Toggle Relative Line Numbers", "Switch 6-column Cairo gutter between absolute and hybrid relative line numbers", "Space v r", IDE_ACTION_TOGGLE_RELATIVE_LINES },

  /* 11. Code Strip & Dependency Graph Lenses (60/25/15 Call-Depth View) */
  { "CODE STRIP", "Toggle Code Strip", "Switch between Classic File Tabs and 60/25/15 Call-Depth Code Strip", "Space t s", IDE_ACTION_STRIP_TOGGLE },
  { "CODE STRIP", "Promote D+1 Target -> D0", "Slide active D+1 target tile left into leftmost 60% editor", "Space t e", IDE_ACTION_STRIP_PROMOTE },
  { "CODE STRIP", "Surface Back (-1 Depth)", "Pop Ancestor Spine and restore caller tile leftmost", "Space t u", IDE_ACTION_STRIP_SURFACE },
  { "CODE STRIP", "Step D+1 Target Tiles", "Move active peekish tile down / up inside D+1 column", "Space t j / k", IDE_ACTION_STRIP_STEP_DOWN },
  { "CODE STRIP", "Focus Strip Column", "Move focus right / left between D0, D+1, and D+2 columns", "Space t l / h", IDE_ACTION_STRIP_FOCUS_RIGHT },
  { "CODE STRIP", "Toggle Symbol Veil / Full File", "Lift or restore out-of-scope dimming veil in D0", "Space t f", IDE_ACTION_STRIP_TOGGLE_FULL_FILE },
  { "CODE STRIP", "Pin Reference Tile in D0", "Dock active D+1 target into top 30% vertical split in D0", "Space t p", IDE_ACTION_STRIP_PIN_TOGGLE },
  { "CODE STRIP", "Resync Magnetic Follow", "Re-engage automatic D+1 spring alignment after manual scroll", "Space t r", IDE_ACTION_STRIP_RESYNC },
  { "CODE STRIP", "Code Strip Zen (96/4)", "Expand D0 to 96% width with slim 4% right depth edge rail", "Space t z", IDE_ACTION_STRIP_TOGGLE_ZEN },
  { "CODE STRIP", "Bird's-Eye Strip Overview", "Zoom out to interactive multi-depth dependency map with filter", "Space t o", IDE_ACTION_STRIP_TOGGLE_OVERVIEW },
  { "CODE STRIP", "Switch Strip Lens (1..4)", "Switch D+1/D+2 lens: 1=CALLS, 2=TYPES, 3=IMPACT, 4=DIFF", "Space t 1 / 2 / 3 / 4", IDE_ACTION_STRIP_LENS_CALLS },
  { "CODE STRIP", "Branch / Switch Trail", "Fork a vertical Trail or switch between saved Trails", "Space t b / [ / ]", IDE_ACTION_STRIP_BRANCH_TRAIL },

  /* 12. Mouse & Touchpad */
  { "MOUSE", "Gutter Breakpoint", "Click column 1 in the left gutter to toggle a breakpoint", "Left Click Gutter", IDE_ACTION_NONE },
  { "MOUSE", "Splitter Drag", "Drag vertical or horizontal paned dividers to resize panes", "Drag Divider", IDE_ACTION_NONE },
  { "MOUSE", "Mermaid Pan & Zoom", "Use toolbar buttons (🔍-/100%/🔍+/⛶ FIT/💾 SVG) on diagrams", "Diagram Toolbar", IDE_ACTION_NONE },
  { "MOUSE", "Code Menu", "Right-click in the editor for Go to Definition, Rename, Code Actions, Format, Breakpoint", "Right Click", IDE_ACTION_NONE },
  { "MOUSE", "Jump to Definition", "Ctrl+click a symbol to go to its definition", "Ctrl+Click", IDE_ACTION_NONE },
  { NULL, NULL, NULL, NULL, IDE_ACTION_NONE }
};

static const char *const kHelpCategories[] = {
  "ALL",
  "NAVIGATION",
  "SELECT & EDIT",
  "OBJECTS",
  "LEADER",
  "FILE TREE",
  "LSP",
  "DEBUGGER",
  "MARKDOWN",
  "AGENT",
  "LAYOUT",
  "CODE STRIP",
  "MOUSE",
  NULL
};

const IdeHelpCommandSpec *
ide_picker_get_help_commands(void)
{
  return kHelpCommands;
}

static void
ide_picker_item_free(gpointer data)
{
  IdePickerItem *it = data;
  if (it == NULL) {
    return;
  }
  g_free(it->category);
  g_free(it->title);
  g_free(it->label);
  g_free(it->subtitle);
  g_free(it->abs_path);
  g_free(it);
}

gint
ide_fuzzy_score(const char *query, const char *candidate)
{
  if (candidate == NULL) {
    return 0;
  }
  if (query == NULL || query[0] == '\0') {
    return 100;
  }

  gsize qlen = strlen(query);
  gsize clen = strlen(candidate);
  if (qlen > clen) {
    return 0;
  }

  gint score = 100;
  gsize qi = 0;
  gssize prev_match = -1;

  for (gsize ci = 0; ci < clen && qi < qlen; ci++) {
    if (query[qi] == ' ') {
      qi++;
      if (qi >= qlen) {
        break;
      }
    }
    if (g_ascii_tolower(query[qi]) == g_ascii_tolower(candidate[ci])) {
      score += 15;
      if (prev_match >= 0 && (gsize)(prev_match + 1) == ci) {
        score += 25;
      }
      if (ci == 0 || candidate[ci - 1] == '/' || candidate[ci - 1] == '_' ||
          candidate[ci - 1] == '-' || candidate[ci - 1] == '.' ||
          candidate[ci - 1] == ' ') {
        score += 20;
      }
      prev_match = (gssize)ci;
      qi++;
    } else {
      score -= 1;
    }
  }

  while (qi < qlen && query[qi] == ' ') {
    qi++;
  }
  if (qi < qlen) {
    return 0;
  }
  return MAX(1, score);
}

static gint
cmp_picker_items(gconstpointer a, gconstpointer b)
{
  const IdePickerItem *ia = *(const IdePickerItem *const *)a;
  const IdePickerItem *ib = *(const IdePickerItem *const *)b;
  if (ia->score != ib->score) {
    return (ib->score > ia->score) - (ib->score < ia->score);
  }
  return g_ascii_strcasecmp(ia->label, ib->label);
}

static const char *
get_category_badge_class(const char *category)
{
  if (g_strcmp0(category, "DEBUGGER") == 0) return "ide-git-deleted";
  if (g_strcmp0(category, "SELECT & EDIT") == 0 ||
      g_strcmp0(category, "FILE TREE") == 0) return "ide-git-modified";
  if (g_strcmp0(category, "MARKDOWN") == 0) return "ide-git-added";
  return "ide-git-untracked";
}

typedef struct {
  KajoAliveToken *alive;
  guint64         gen;
  char           *abs_path;
  guint           line_1based;
} PickerPreviewCtx;

static PickerPreviewCtx *
picker_preview_ctx_new(KajoAliveToken *alive,
                       guint64         gen,
                       const char     *abs_path,
                       guint           line_1based)
{
  PickerPreviewCtx *ctx = g_new0(PickerPreviewCtx, 1);
  ctx->alive = kajo_alive_token_ref(alive);
  ctx->gen = gen;
  ctx->abs_path = g_strdup(abs_path);
  ctx->line_1based = line_1based;
  return ctx;
}

static void
picker_preview_ctx_free(PickerPreviewCtx *ctx)
{
  if (ctx == NULL) {
    return;
  }
  kajo_alive_token_unref(ctx->alive);
  g_free(ctx->abs_path);
  g_free(ctx);
}

static void
ide_picker_cancel_walk(IdePicker *picker)
{
  if (picker == NULL) {
    return;
  }
  picker->walk_gen++;
  if (picker->walk_cancel != NULL) {
    g_cancellable_cancel(picker->walk_cancel);
    g_clear_object(&picker->walk_cancel);
  }
}

static void
ide_picker_cancel_preview(IdePicker *picker)
{
  if (picker == NULL) {
    return;
  }
  picker->preview_gen++;
  if (picker->preview_debounce_id != 0) {
    g_source_remove(picker->preview_debounce_id);
    picker->preview_debounce_id = 0;
  }
  if (picker->preview_cancel != NULL) {
    g_cancellable_cancel(picker->preview_cancel);
    g_clear_object(&picker->preview_cancel);
  }
  g_clear_pointer(&picker->pending_preview_path, g_free);
  picker->pending_preview_line = 0;
}

static void
ide_picker_cancel_grep(IdePicker *picker)
{
  if (picker == NULL) {
    return;
  }
  if (picker->grep_cancel != NULL) {
    g_cancellable_cancel(picker->grep_cancel);
  }
  if (picker->grep_proc != NULL) {
    g_subprocess_force_exit(picker->grep_proc);
  }
  g_clear_object(&picker->grep_proc);
  g_clear_object(&picker->grep_cancel);
}

static void
ide_picker_cancel_async_ops(IdePicker *picker)
{
  if (picker == NULL) {
    return;
  }
  ide_picker_cancel_walk(picker);
  ide_picker_cancel_preview(picker);
  ide_picker_cancel_grep(picker);
  g_clear_pointer(&picker->displayed_preview_path, g_free);
  picker->displayed_preview_line = 0;
}

static void
on_preview_bytes_ready(GObject *source, GAsyncResult *res, gpointer user_data)
{
  PickerPreviewCtx *ctx = user_data;
  IdePicker *picker = kajo_alive_token_get(ctx->alive);
  g_autoptr(GError) err = NULL;
  g_autoptr(GBytes) bytes =
      g_input_stream_read_bytes_finish(G_INPUT_STREAM(source), res, &err);
  g_input_stream_close_async(
      G_INPUT_STREAM(source), G_PRIORITY_DEFAULT, NULL, NULL, NULL);

  if (picker == NULL || ctx->gen != picker->preview_gen ||
      picker->preview_buf == NULL || picker->preview_view == NULL) {
    picker_preview_ctx_free(ctx);
    return;
  }

  if (err != NULL && g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
    picker_preview_ctx_free(ctx);
    return;
  }

  g_clear_object(&picker->preview_cancel);
  g_clear_pointer(&picker->pending_preview_path, g_free);
  picker->pending_preview_line = 0;

  if (bytes == NULL || err != NULL) {
    g_clear_pointer(&picker->displayed_preview_path, g_free);
    picker->displayed_preview_line = 0;
    gtk_text_buffer_set_text(
        GTK_TEXT_BUFFER(picker->preview_buf), "[Unable to read file preview]", -1);
    picker_preview_ctx_free(ctx);
    return;
  }

  gsize len = 0;
  const char *raw = g_bytes_get_data(bytes, &len);
  if (raw == NULL) {
    raw = "";
    len = 0;
  }
  if (len > IDE_PICKER_PREVIEW_MAX_BYTES) {
    len = IDE_PICKER_PREVIEW_MAX_BYTES;
  }

  g_autofree char *valid = NULL;
  const char *txt = raw;
  gsize txt_len = len;
  if (!g_utf8_validate(raw, (gssize)len, NULL)) {
    valid = g_utf8_make_valid(raw, (gssize)len);
    txt = valid;
    txt_len = strlen(valid);
  }

  GtkSourceLanguageManager *lm = gtk_source_language_manager_get_default();
  GtkSourceLanguage *lang =
      gtk_source_language_manager_guess_language(lm, ctx->abs_path, NULL);
  gtk_source_buffer_set_language(picker->preview_buf, lang);
  gtk_text_buffer_set_text(GTK_TEXT_BUFFER(picker->preview_buf), txt, (gint)txt_len);
  ide_highlight_source_buffer(picker->preview_buf, ctx->abs_path, "kajo-metro-dark");

  GtkTextIter line_iter;
  guint target_line = (ctx->line_1based > 0) ? (ctx->line_1based - 1) : 0;
  gtk_text_buffer_get_iter_at_line(
      GTK_TEXT_BUFFER(picker->preview_buf), &line_iter, (gint)target_line);
  gtk_text_buffer_place_cursor(GTK_TEXT_BUFFER(picker->preview_buf), &line_iter);
  gtk_text_view_scroll_to_iter(
      GTK_TEXT_VIEW(picker->preview_view), &line_iter, 0.2, TRUE, 0.0, 0.35);

  g_free(picker->displayed_preview_path);
  picker->displayed_preview_path = g_strdup(ctx->abs_path);
  picker->displayed_preview_line = ctx->line_1based;
  picker_preview_ctx_free(ctx);
}

static void
on_preview_open_ready(GObject *source, GAsyncResult *res, gpointer user_data)
{
  PickerPreviewCtx *ctx = user_data;
  IdePicker *picker = kajo_alive_token_get(ctx->alive);
  g_autoptr(GError) err = NULL;
  g_autoptr(GFileInputStream) stream = g_file_read_finish(G_FILE(source), res, &err);

  if (picker == NULL || ctx->gen != picker->preview_gen ||
      picker->preview_buf == NULL) {
    if (stream != NULL) {
      g_input_stream_close_async(
          G_INPUT_STREAM(stream), G_PRIORITY_DEFAULT, NULL, NULL, NULL);
    }
    picker_preview_ctx_free(ctx);
    return;
  }

  if (err != NULL && g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
    if (stream != NULL) {
      g_input_stream_close_async(
          G_INPUT_STREAM(stream), G_PRIORITY_DEFAULT, NULL, NULL, NULL);
    }
    picker_preview_ctx_free(ctx);
    return;
  }

  if (stream == NULL) {
    g_clear_object(&picker->preview_cancel);
    g_clear_pointer(&picker->pending_preview_path, g_free);
    picker->pending_preview_line = 0;
    g_clear_pointer(&picker->displayed_preview_path, g_free);
    picker->displayed_preview_line = 0;
    gtk_text_buffer_set_text(
        GTK_TEXT_BUFFER(picker->preview_buf), "[Unable to read file preview]", -1);
    picker_preview_ctx_free(ctx);
    return;
  }

  g_input_stream_read_bytes_async(
      G_INPUT_STREAM(stream),
      IDE_PICKER_PREVIEW_MAX_BYTES,
      G_PRIORITY_DEFAULT,
      picker->preview_cancel,
      on_preview_bytes_ready,
      ctx);
}

static gboolean
on_preview_debounce_timeout(gpointer user_data)
{
  KajoAliveToken *token = user_data;
  IdePicker *picker = kajo_alive_token_get(token);
  if (picker == NULL) {
    return G_SOURCE_REMOVE;
  }

  picker->preview_debounce_id = 0;

  if (picker->mode == IDE_PICKER_HELP || picker->preview_pane == NULL ||
      !gtk_widget_get_visible(picker->preview_pane) ||
      picker->pending_preview_path == NULL) {
    return G_SOURCE_REMOVE;
  }

  if (picker->preview_cancel != NULL) {
    g_cancellable_cancel(picker->preview_cancel);
    g_clear_object(&picker->preview_cancel);
  }
  picker->preview_cancel = g_cancellable_new();
  picker->preview_read_count++;

  g_autoptr(GFile) file = g_file_new_for_path(picker->pending_preview_path);
  PickerPreviewCtx *ctx = picker_preview_ctx_new(
      picker->alive, picker->preview_gen,
      picker->pending_preview_path, picker->pending_preview_line);
  g_file_read_async(
      file, G_PRIORITY_DEFAULT, picker->preview_cancel, on_preview_open_ready, ctx);
  return G_SOURCE_REMOVE;
}

static void
ide_picker_update_preview(IdePicker *picker)
{
  if (picker == NULL || picker->mode == IDE_PICKER_HELP ||
      picker->preview_header_lbl == NULL || picker->preview_buf == NULL) {
    return;
  }
  if (picker->preview_pane == NULL || !gtk_widget_get_visible(picker->preview_pane)) {
    ide_picker_cancel_preview(picker);
    return;
  }
  if (picker->selected_idx < 0 ||
      (guint)picker->selected_idx >= picker->filtered_items->len) {
    ide_picker_cancel_preview(picker);
    g_clear_pointer(&picker->displayed_preview_path, g_free);
    picker->displayed_preview_line = 0;
    gtk_label_set_text(GTK_LABEL(picker->preview_header_lbl), "PREVIEW: NONE");
    gtk_text_buffer_set_text(GTK_TEXT_BUFFER(picker->preview_buf), "", -1);
    return;
  }

  const IdePickerItem *it =
      g_ptr_array_index(picker->filtered_items, picker->selected_idx);
  if (it->abs_path == NULL) {
    ide_picker_cancel_preview(picker);
    g_clear_pointer(&picker->displayed_preview_path, g_free);
    picker->displayed_preview_line = 0;
    gtk_label_set_text(GTK_LABEL(picker->preview_header_lbl), "PREVIEW: [UNSAVED BUFFER]");
    gtk_text_buffer_set_text(GTK_TEXT_BUFFER(picker->preview_buf), "", -1);
    return;
  }

  g_autofree char *hdr_txt = g_strdup_printf(
      "PREVIEW: %s:%u", it->label ? it->label : it->abs_path, it->line_1based);
  gtk_label_set_text(GTK_LABEL(picker->preview_header_lbl), hdr_txt);

  /* Skip scheduling preview I/O when the same (abs_path, line_1based) is
   * already displayed. Cancel any superseded pending/in-flight request. */
  if (picker->displayed_preview_path != NULL &&
      g_strcmp0(picker->displayed_preview_path, it->abs_path) == 0 &&
      picker->displayed_preview_line == it->line_1based) {
    ide_picker_cancel_preview(picker);
    return;
  }

  /* If the exact same target is already queued or in flight, keep it running. */
  if ((picker->preview_debounce_id != 0 || picker->preview_cancel != NULL) &&
      picker->pending_preview_path != NULL &&
      g_strcmp0(picker->pending_preview_path, it->abs_path) == 0 &&
      picker->pending_preview_line == it->line_1based) {
    return;
  }

  ide_picker_cancel_preview(picker);
  picker->pending_preview_path = g_strdup(it->abs_path);
  picker->pending_preview_line = it->line_1based;
  picker->preview_debounce_id = g_timeout_add_full(
      G_PRIORITY_DEFAULT,
      IDE_PICKER_PREVIEW_DEBOUNCE_MS,
      on_preview_debounce_timeout,
      kajo_alive_token_ref(picker->alive),
      (GDestroyNotify)kajo_alive_token_unref);
}

static void
scroll_row_into_view(IdePicker *picker, gint idx, gint total)
{
  if (!picker || !picker->list_scroll || total <= 0) return;
  GtkAdjustment *vadj = gtk_scrolled_window_get_vadjustment(
      GTK_SCROLLED_WINDOW(picker->list_scroll));
  if (!vadj) return;

  double page = gtk_adjustment_get_page_size(vadj);
  double upper = gtk_adjustment_get_upper(vadj);
  double cur = gtk_adjustment_get_value(vadj);

  /* Estimate row height or use upper / total when realized */
  double row_h = (upper > 60.0 && total > 0) ? (upper / (double)total) : 30.0;
  double row_top = idx * row_h;
  double row_bot = row_top + row_h;

  if (page <= 10.0) page = 320.0;

  if (row_top < cur) {
    gtk_adjustment_set_value(vadj, MAX(0.0, row_top));
  } else if (row_bot > cur + page) {
    double max_val = MAX(0.0, upper - page);
    gtk_adjustment_set_value(
        vadj, max_val > 0.0 ? MIN(max_val, row_bot - page + row_h) : (row_bot - page));
  }
}

static void
ide_picker_select_index(IdePicker *picker, gint idx)
{
  if (picker->filtered_items->len == 0) {
    picker->selected_idx = -1;
    ide_picker_update_preview(picker);
    return;
  }
  idx = CLAMP(idx, 0, (gint)picker->filtered_items->len - 1);
  picker->selected_idx = idx;

  picker->updating_selection = TRUE;
  GtkListBoxRow *row =
      gtk_list_box_get_row_at_index(GTK_LIST_BOX(picker->list_box), idx);
  if (row != NULL) {
    gtk_list_box_select_row(GTK_LIST_BOX(picker->list_box), row);
  }
  picker->updating_selection = FALSE;

  scroll_row_into_view(picker, idx, (gint)picker->filtered_items->len);
  ide_picker_update_preview(picker);
}

static void ide_picker_rebuild_list(IdePicker *picker);

static void
get_help_col_metrics(int       card_width,
                     int      *out_tier,
                     int      *out_chord_w,
                     int      *out_chord_chars,
                     int      *out_title_w,
                     int      *out_title_chars,
                     int      *out_cat_w,
                     gboolean *out_show_cat)
{
  int tier = 0;
  int chord_w = 190, chord_chars = 22;
  int title_w = 165, title_chars = 20;
  int cat_w = 118;
  gboolean show_cat = TRUE;

  if (card_width < 520) {
    tier = 2;
    chord_w = 108;
    chord_chars = 12;
    title_w = 118;
    title_chars = 14;
    cat_w = 0;
    show_cat = FALSE;
  } else if (card_width < 760) {
    tier = 1;
    chord_w = 136;
    chord_chars = 16;
    title_w = 136;
    title_chars = 16;
    cat_w = 92;
    show_cat = TRUE;
  }

  if (out_tier) *out_tier = tier;
  if (out_chord_w) *out_chord_w = chord_w;
  if (out_chord_chars) *out_chord_chars = chord_chars;
  if (out_title_w) *out_title_w = title_w;
  if (out_title_chars) *out_title_chars = title_chars;
  if (out_cat_w) *out_cat_w = cat_w;
  if (out_show_cat) *out_show_cat = show_cat;
}

static void
apply_help_column_layout(IdePicker *picker)
{
  if (!picker)
    return;

  int tier = 0, chord_w = 190, chord_chars = 22, title_w = 165, title_chars = 20, cat_w = 118;
  gboolean show_cat = TRUE;
  get_help_col_metrics(picker->card_width, &tier, &chord_w, &chord_chars,
                       &title_w, &title_chars, &cat_w, &show_cat);
  picker->help_tier = tier;

  if (picker->col_chord) {
    gtk_widget_set_size_request(picker->col_chord, chord_w, -1);
    gtk_label_set_max_width_chars(GTK_LABEL(picker->col_chord), chord_chars);
  }
  if (picker->col_cmd) {
    gtk_widget_set_size_request(picker->col_cmd, title_w, -1);
    gtk_label_set_max_width_chars(GTK_LABEL(picker->col_cmd), title_chars);
  }
  if (picker->col_cat) {
    gtk_widget_set_visible(picker->col_cat, show_cat);
    if (show_cat)
      gtk_widget_set_size_request(picker->col_cat, cat_w, -1);
  }

  if (picker->mode != IDE_PICKER_HELP || !picker->list_box)
    return;

  for (GtkWidget *row = gtk_widget_get_first_child(picker->list_box);
       row != NULL;
       row = gtk_widget_get_next_sibling(row)) {
    GtkWidget *hbox = GTK_IS_LIST_BOX_ROW(row)
                          ? gtk_list_box_row_get_child(GTK_LIST_BOX_ROW(row))
                          : NULL;
    if (!hbox)
      continue;
    GtkWidget *chord_lbl = g_object_get_data(G_OBJECT(hbox), "col-chord");
    GtkWidget *title_lbl = g_object_get_data(G_OBJECT(hbox), "col-title");
    GtkWidget *cat_box = g_object_get_data(G_OBJECT(hbox), "col-cat");
    if (chord_lbl) {
      gtk_widget_set_size_request(chord_lbl, chord_w, -1);
      gtk_label_set_max_width_chars(GTK_LABEL(chord_lbl), chord_chars);
    }
    if (title_lbl) {
      gtk_widget_set_size_request(title_lbl, title_w, -1);
      gtk_label_set_max_width_chars(GTK_LABEL(title_lbl), title_chars);
    }
    if (cat_box) {
      gtk_widget_set_visible(cat_box, show_cat);
      if (show_cat)
        gtk_widget_set_size_request(cat_box, cat_w, -1);
    }
  }
}

static void
ide_picker_update_responsive_size(IdePicker *picker)
{
  if (!picker || !picker->backdrop_box || !picker->card_box)
    return;

  int avail_w = 0;
  int avail_h = 0;

  GtkWidget *parent = gtk_widget_get_parent(picker->backdrop_box);
  if (parent) {
    avail_w = gtk_widget_get_width(parent);
    avail_h = gtk_widget_get_height(parent);
  }
  if (avail_w <= 0 || avail_h <= 0) {
    GtkRoot *root = gtk_widget_get_root(picker->backdrop_box);
    GdkSurface *surface = root ? gtk_native_get_surface(GTK_NATIVE(root)) : NULL;
    if (surface) {
      if (avail_w <= 0) avail_w = gdk_surface_get_width(surface);
      if (avail_h <= 0) avail_h = gdk_surface_get_height(surface);
    }
  }

  int margin_x = (avail_w > 0 && avail_w < 640) ? 16 : 32;
  int margin_top = (avail_h > 0 && avail_h < 520) ? 12 : 36;
  int margin_bottom = 20;

  int target_w = 920;
  int target_h = 520;
  if (avail_w > 0) {
    int max_w = MAX(180, avail_w - margin_x);
    target_w = MIN(920, max_w);
  }
  if (avail_h > 0) {
    int max_h = MAX(160, avail_h - margin_top - margin_bottom);
    target_h = MIN(520, max_h);
  }

  picker->card_width = target_w;
  gtk_widget_set_margin_top(picker->backdrop_box, margin_top);
  gtk_widget_set_margin_start(picker->backdrop_box, margin_x / 2);
  gtk_widget_set_margin_end(picker->backdrop_box, margin_x / 2);
  gtk_widget_set_size_request(picker->card_box, target_w, target_h);

  gboolean was_preview_visible =
      picker->preview_pane != NULL && gtk_widget_get_visible(picker->preview_pane);
  gboolean is_help = (picker->mode == IDE_PICKER_HELP);
  gboolean show_preview = !is_help && (target_w >= 560);
  if (picker->preview_pane)
    gtk_widget_set_visible(picker->preview_pane, show_preview);
  if (!show_preview) {
    ide_picker_cancel_preview(picker);
  } else if (!was_preview_visible && picker->backdrop_box &&
             gtk_widget_get_visible(picker->backdrop_box) &&
             picker->filtered_items->len > 0) {
    ide_picker_update_preview(picker);
  }
  if (picker->paned) {
    int paned_pos = show_preview ? (int)(target_w * 0.46) : target_w;
    gtk_paned_set_position(GTK_PANED(picker->paned), paned_pos);
  }

  if (picker->footer_mid_lbl)
    gtk_widget_set_visible(picker->footer_mid_lbl, target_w >= 640);
  if (picker->footer_left_lbl)
    gtk_widget_set_visible(picker->footer_left_lbl, target_w >= 420);

  int new_tier = 0;
  get_help_col_metrics(target_w, &new_tier, NULL, NULL, NULL, NULL, NULL, NULL);
  if (new_tier != picker->help_tier)
    apply_help_column_layout(picker);
}

static void
on_picker_surface_resized(GdkSurface *surface G_GNUC_UNUSED,
                          GParamSpec *pspec G_GNUC_UNUSED,
                          gpointer    user_data)
{
  GtkWidget *backdrop = GTK_WIDGET(user_data);
  if (!gtk_widget_get_visible(backdrop))
    return;
  IdePicker *picker = g_object_get_data(G_OBJECT(backdrop), "ide-picker");
  if (picker)
    ide_picker_update_responsive_size(picker);
}

static void
on_picker_backdrop_realize(GtkWidget *widget, gpointer user_data G_GNUC_UNUSED)
{
  IdePicker *picker = g_object_get_data(G_OBJECT(widget), "ide-picker");
  if (!picker)
    return;
  if (!picker->surface_connected) {
    GtkRoot *root = gtk_widget_get_root(widget);
    GdkSurface *surface = root ? gtk_native_get_surface(GTK_NATIVE(root)) : NULL;
    if (surface) {
      g_signal_connect_object(surface, "notify::width",
                              G_CALLBACK(on_picker_surface_resized), widget, 0);
      g_signal_connect_object(surface, "notify::height",
                              G_CALLBACK(on_picker_surface_resized), widget, 0);
      picker->surface_connected = TRUE;
    }
  }
  ide_picker_update_responsive_size(picker);
}

typedef struct {
  IdePicker    *picker;
  char         *query;
  GCancellable *cancellable;
} GrepJob;

static void
ide_picker_apply_grep_output(IdePicker *picker, const char *stdout_buf)
{
  g_ptr_array_set_size(picker->all_items, 0);
  gsize root_len = strlen(picker->workspace_root);
  g_auto(GStrv) lines = g_strsplit(stdout_buf, "\n", 120);
  for (gsize i = 0; lines[i] != NULL && picker->all_items->len < 100; i++) {
    const char *l = lines[i];
    if (l[0] == '\0') {
      continue;
    }
    g_auto(GStrv) parts = g_strsplit(l, ":", 4);
    if (g_strv_length(parts) < 4) {
      continue;
    }
    const char *abs_p = parts[0];
    const char *rel_p = abs_p;
    if (g_str_has_prefix(abs_p, picker->workspace_root)) {
      rel_p = abs_p + root_len;
      while (*rel_p == '/') {
        rel_p++;
      }
    }

    IdePickerItem *it = g_new0(IdePickerItem, 1);
    it->abs_path = g_strdup(abs_p);
    it->line_1based = (guint)MAX(1, g_ascii_strtoll(parts[1], NULL, 10));
    it->col_1based = (guint)MAX(1, g_ascii_strtoll(parts[2], NULL, 10));
    it->label = g_strdup_printf("%s:%u", rel_p, it->line_1based);
    g_autofree char *snippet = g_strdup(parts[3]);
    g_strstrip(snippet);
    it->subtitle = g_strdup(snippet);
    it->score = 200 - (gint)i;
    g_ptr_array_add(picker->all_items, it);
  }
}

static void
on_live_grep_finished(GObject *source, GAsyncResult *res, gpointer user_data)
{
  GrepJob *job = user_data;
  g_autofree char *stdout_buf = NULL;
  g_autoptr(GError) err = NULL;
  gboolean ok = g_subprocess_communicate_utf8_finish(G_SUBPROCESS(source), res,
                                                     &stdout_buf, NULL, &err);
  /* Cancelled => picker freed or superseded by a newer query: don't touch it. */
  if (g_cancellable_is_cancelled(job->cancellable) ||
      (!ok && err != NULL && g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED))) {
    g_clear_object(&job->cancellable);
    g_free(job->query);
    g_free(job);
    return;
  }

  IdePicker *picker = job->picker;
  g_clear_object(&job->cancellable);
  g_clear_object(&picker->grep_proc);
  g_clear_object(&picker->grep_cancel);

  if (picker->mode == IDE_PICKER_GREP) {
    if (ok && stdout_buf != NULL) {
      ide_picker_apply_grep_output(picker, stdout_buf);
    } else {
      g_ptr_array_set_size(picker->all_items, 0);
    }
    g_free(picker->grep_done_query);
    picker->grep_done_query = job->query; /* ownership moves to the picker */
    job->query = NULL;
    ide_picker_rebuild_list(picker);
  }
  g_free(job->query);
  g_free(job);
}

/* Starts an asynchronous ripgrep for `query`. Results arrive in
 * on_live_grep_finished(); until then the previous results stay visible, so
 * typing never blocks the UI on a slow search. */
static void
ide_picker_run_live_grep(IdePicker *picker, const char *query)
{
  if (query == NULL || strlen(query) < 2 || picker->workspace_root == NULL) {
    if (picker->grep_cancel != NULL) {
      g_cancellable_cancel(picker->grep_cancel);
    }
    if (picker->grep_proc != NULL) {
      g_subprocess_force_exit(picker->grep_proc);
    }
    g_clear_object(&picker->grep_proc);
    g_clear_object(&picker->grep_cancel);
    g_clear_pointer(&picker->grep_done_query, g_free);
    g_ptr_array_set_size(picker->all_items, 0);
    return;
  }
  if (g_strcmp0(query, picker->grep_done_query) == 0) {
    return; /* results for this query are already loaded */
  }

  if (picker->grep_cancel != NULL) {
    g_cancellable_cancel(picker->grep_cancel);
  }
  if (picker->grep_proc != NULL) {
    g_subprocess_force_exit(picker->grep_proc);
  }
  g_clear_object(&picker->grep_proc);
  g_clear_object(&picker->grep_cancel);

  const char *argv[] = {
    "rg", "--vimgrep", "--no-heading", "--smart-case", "--max-count=80",
    "--glob=!.git", "--glob=!builddir", "--", query, picker->workspace_root, NULL
  };
  g_autoptr(GSubprocessLauncher) launcher = g_subprocess_launcher_new(
      G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE);
  picker->grep_proc = g_subprocess_launcher_spawnv(launcher, argv, NULL);
  if (picker->grep_proc == NULL) {
    return; /* rg not installed */
  }

  GrepJob *job = g_new0(GrepJob, 1);
  job->picker = picker;
  job->query = g_strdup(query);
  picker->grep_cancel = g_cancellable_new();
  job->cancellable = g_object_ref(picker->grep_cancel);
  g_subprocess_communicate_utf8_async(picker->grep_proc, NULL, picker->grep_cancel,
                                      on_live_grep_finished, job);
}

static void
ide_picker_rebuild_list(IdePicker *picker)
{
  const char *query = gtk_editable_get_text(GTK_EDITABLE(picker->search_entry));
  if (picker->mode == IDE_PICKER_GREP) {
    ide_picker_run_live_grep(picker, query);
  }

  g_ptr_array_set_size(picker->filtered_items, 0);
  for (guint i = 0; i < picker->all_items->len; i++) {
    IdePickerItem *it = g_ptr_array_index(picker->all_items, i);
    if (picker->mode == IDE_PICKER_GREP) {
      g_ptr_array_add(picker->filtered_items, it);
      continue;
    }
    if (picker->mode == IDE_PICKER_HELP &&
        picker->active_category != NULL &&
        g_strcmp0(picker->active_category, "ALL") != 0 &&
        g_strcmp0(it->category, picker->active_category) != 0) {
      continue;
    }

    gint s1 = ide_fuzzy_score(query, it->label);
    gint s2 = (it->subtitle != NULL) ? ide_fuzzy_score(query, it->subtitle) : 0;
    gint s3 = (it->title != NULL) ? ide_fuzzy_score(query, it->title) : 0;
    gint s4 = (it->category != NULL) ? ide_fuzzy_score(query, it->category) : 0;
    gint best = MAX(MAX(s1, s2), MAX(s3, s4));
    if (best > 0) {
      it->score = best;
      g_ptr_array_add(picker->filtered_items, it);
    }
  }

  if (picker->mode != IDE_PICKER_GREP && query != NULL && query[0] != '\0') {
    g_ptr_array_sort(picker->filtered_items, cmp_picker_items);
  }

  GtkWidget *child = gtk_widget_get_first_child(picker->list_box);
  while (child != NULL) {
    GtkWidget *next = gtk_widget_get_next_sibling(child);
    gtk_list_box_remove(GTK_LIST_BOX(picker->list_box), child);
    child = next;
  }

  guint limit = (picker->mode == IDE_PICKER_HELP) ? 200u : 80u;
  guint max_rows = MIN(picker->filtered_items->len, limit);
  for (guint i = 0; i < max_rows; i++) {
    const IdePickerItem *it = g_ptr_array_index(picker->filtered_items, i);

    GtkWidget *row = gtk_list_box_row_new();
    gtk_widget_set_focusable(row, FALSE);
    gtk_widget_add_css_class(row, "ide-tree-row");
    gtk_widget_add_css_class(row, "ide-picker-row");

    if (picker->mode == IDE_PICKER_HELP) {
      int chord_w = 190, chord_chars = 22, title_w = 165, title_chars = 20, cat_w = 118;
      gboolean show_cat = TRUE;
      get_help_col_metrics(picker->card_width, NULL, &chord_w, &chord_chars,
                           &title_w, &title_chars, &cat_w, &show_cat);

      /* Responsive 4-Column Help & Command Palette Row */
      GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
      gtk_widget_set_valign(hbox, GTK_ALIGN_CENTER);

      /* Column 1: Key Chord Keycap Pill */
      GtkWidget *chord_lbl = gtk_label_new(it->subtitle ? it->subtitle : "");
      gtk_label_set_xalign(GTK_LABEL(chord_lbl), 0.0f);
      gtk_label_set_ellipsize(GTK_LABEL(chord_lbl), PANGO_ELLIPSIZE_END);
      gtk_label_set_width_chars(GTK_LABEL(chord_lbl), 4);
      gtk_label_set_max_width_chars(GTK_LABEL(chord_lbl), chord_chars);
      gtk_widget_set_size_request(chord_lbl, chord_w, -1);
      gtk_widget_set_valign(chord_lbl, GTK_ALIGN_CENTER);
      gtk_widget_add_css_class(chord_lbl, "ide-help-chord");
      gtk_box_append(GTK_BOX(hbox), chord_lbl);

      /* Column 2: Command Title */
      GtkWidget *title_lbl = gtk_label_new(it->title ? it->title : "");
      gtk_label_set_xalign(GTK_LABEL(title_lbl), 0.0f);
      gtk_label_set_ellipsize(GTK_LABEL(title_lbl), PANGO_ELLIPSIZE_END);
      gtk_label_set_width_chars(GTK_LABEL(title_lbl), 4);
      gtk_label_set_max_width_chars(GTK_LABEL(title_lbl), title_chars);
      gtk_widget_set_size_request(title_lbl, title_w, -1);
      gtk_widget_set_valign(title_lbl, GTK_ALIGN_CENTER);
      gtk_widget_add_css_class(title_lbl, "ide-help-title");
      gtk_box_append(GTK_BOX(hbox), title_lbl);

      /* Column 3: Semantic Category Badge */
      GtkWidget *cat_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
      gtk_widget_set_valign(cat_box, GTK_ALIGN_CENTER);
      gtk_widget_set_visible(cat_box, show_cat);
      if (show_cat)
        gtk_widget_set_size_request(cat_box, cat_w, -1);
      GtkWidget *cat_lbl = gtk_label_new(it->category ? it->category : "GENERAL");
      gtk_label_set_ellipsize(GTK_LABEL(cat_lbl), PANGO_ELLIPSIZE_END);
      gtk_label_set_width_chars(GTK_LABEL(cat_lbl), 4);
      gtk_widget_set_valign(cat_lbl, GTK_ALIGN_CENTER);
      gtk_widget_add_css_class(cat_lbl, "ide-git-badge");
      gtk_widget_add_css_class(cat_lbl, get_category_badge_class(it->category));
      gtk_box_append(GTK_BOX(cat_box), cat_lbl);
      gtk_box_append(GTK_BOX(hbox), cat_box);

      g_object_set_data(G_OBJECT(hbox), "col-chord", chord_lbl);
      g_object_set_data(G_OBJECT(hbox), "col-title", title_lbl);
      g_object_set_data(G_OBJECT(hbox), "col-cat", cat_box);

      /* Column 4: Full Description */
      GtkWidget *desc_lbl = gtk_label_new(it->label ? it->label : "");
      gtk_label_set_xalign(GTK_LABEL(desc_lbl), 0.0f);
      gtk_label_set_ellipsize(GTK_LABEL(desc_lbl), PANGO_ELLIPSIZE_END);
      gtk_label_set_width_chars(GTK_LABEL(desc_lbl), 4);
      gtk_widget_set_hexpand(desc_lbl, TRUE);
      gtk_widget_set_valign(desc_lbl, GTK_ALIGN_CENTER);
      gtk_widget_add_css_class(desc_lbl, "ide-help-desc");
      gtk_box_append(GTK_BOX(hbox), desc_lbl);

      if (it->cmd_action == IDE_ACTION_NONE) {
        GtkWidget *ref_badge = gtk_label_new("REF ONLY");
        gtk_widget_set_valign(ref_badge, GTK_ALIGN_CENTER);
        gtk_widget_add_css_class(ref_badge, "shell-popover-badge");
        gtk_box_append(GTK_BOX(hbox), ref_badge);
      }

      gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), hbox);
    } else {
      /* File / Buffer / Live Grep Row */
      GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
      gtk_widget_set_valign(hbox, GTK_ALIGN_CENTER);

      gboolean is_md = it->label &&
                       (g_str_has_suffix(it->label, ".md") ||
                        g_str_has_suffix(it->label, ".markdown"));
      GtkWidget *ic = gtk_label_new(is_md ? "📖" : "📄");
      gtk_widget_set_valign(ic, GTK_ALIGN_CENTER);
      gtk_box_append(GTK_BOX(hbox), ic);

      GtkWidget *lbl = gtk_label_new(it->label);
      gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
      gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_MIDDLE);
      gtk_widget_set_hexpand(lbl, TRUE);
      gtk_widget_set_valign(lbl, GTK_ALIGN_CENTER);
      gtk_box_append(GTK_BOX(hbox), lbl);

      if (it->subtitle != NULL && it->subtitle[0] != '\0') {
        GtkWidget *sub = gtk_label_new(it->subtitle);
        gtk_label_set_ellipsize(GTK_LABEL(sub), PANGO_ELLIPSIZE_END);
        gtk_widget_set_valign(sub, GTK_ALIGN_CENTER);
        gtk_widget_add_css_class(sub, "ide-help-desc");
        gtk_box_append(GTK_BOX(hbox), sub);
      }

      gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), hbox);
    }

    gtk_list_box_append(GTK_LIST_BOX(picker->list_box), row);
  }

  const char *unit = (picker->mode == IDE_PICKER_HELP)
                         ? "COMMANDS"
                         : (picker->mode == IDE_PICKER_GREP ? "MATCHES" : "FILES");
  g_autofree char *cnt = g_strdup_printf("%u / %u %s",
                                         picker->filtered_items->len,
                                         picker->all_items->len,
                                         unit);
  gtk_label_set_text(GTK_LABEL(picker->count_badge), cnt);

  ide_picker_select_index(picker, 0);
}

typedef struct {
  char *workspace_root;
} PickerWalkTaskData;

static void
picker_walk_task_data_free(gpointer data)
{
  PickerWalkTaskData *d = data;
  if (d == NULL) {
    return;
  }
  g_free(d->workspace_root);
  g_free(d);
}

typedef struct {
  KajoAliveToken *alive;
  guint64         gen;
} PickerWalkCallbackData;

static void
picker_walk_callback_data_free(PickerWalkCallbackData *cb)
{
  if (cb == NULL) {
    return;
  }
  kajo_alive_token_unref(cb->alive);
  g_free(cb);
}

static void
collect_workspace_files_recursive(GPtrArray    *items,
                                  const char   *workspace_root,
                                  gsize         root_len,
                                  const char   *dir_path,
                                  guint         depth,
                                  GCancellable *cancellable)
{
  if (depth > IDE_PICKER_MAX_WALK_DEPTH ||
      items->len >= IDE_PICKER_MAX_WALK_FILES ||
      g_cancellable_is_cancelled(cancellable)) {
    return;
  }
  GDir *dir = g_dir_open(dir_path, 0, NULL);
  if (dir == NULL) {
    return;
  }

  const char *name = NULL;
  while ((name = g_dir_read_name(dir)) != NULL) {
    if (items->len >= IDE_PICKER_MAX_WALK_FILES ||
        g_cancellable_is_cancelled(cancellable)) {
      break;
    }
    if (name[0] == '.' || g_strcmp0(name, "builddir") == 0 ||
        g_strcmp0(name, "node_modules") == 0 || g_strcmp0(name, "target") == 0) {
      continue;
    }
    char *abs_p = g_build_filename(dir_path, name, NULL);
    if (g_file_test(abs_p, G_FILE_TEST_IS_DIR)) {
      collect_workspace_files_recursive(items, workspace_root, root_len,
                                        abs_p, depth + 1, cancellable);
      g_free(abs_p);
      continue;
    }

    const char *rel = abs_p;
    if (g_str_has_prefix(abs_p, workspace_root)) {
      rel = abs_p + root_len;
      while (*rel == '/') {
        rel++;
      }
    }

    IdePickerItem *it = g_new0(IdePickerItem, 1);
    it->label = g_strdup(rel);
    it->abs_path = abs_p;
    it->line_1based = 1;
    it->col_1based = 1;
    g_ptr_array_add(items, it);
  }
  g_dir_close(dir);
}

static void
ide_picker_walk_thread_func(GTask        *task,
                            gpointer      source_object G_GNUC_UNUSED,
                            gpointer      task_data,
                            GCancellable *cancellable)
{
  PickerWalkTaskData *td = task_data;
  GPtrArray *items = g_ptr_array_new_with_free_func(ide_picker_item_free);
  if (td != NULL && td->workspace_root != NULL &&
      !g_cancellable_is_cancelled(cancellable)) {
    collect_workspace_files_recursive(items,
                                      td->workspace_root,
                                      strlen(td->workspace_root),
                                      td->workspace_root,
                                      0,
                                      cancellable);
  }
  if (g_task_return_error_if_cancelled(task)) {
    g_ptr_array_unref(items);
    return;
  }
  g_task_return_pointer(task, items, (GDestroyNotify)g_ptr_array_unref);
}

static void
on_workspace_walk_finished(GObject      *source G_GNUC_UNUSED,
                           GAsyncResult *res,
                           gpointer      user_data)
{
  PickerWalkCallbackData *cb = user_data;
  IdePicker *picker = kajo_alive_token_get(cb->alive);
  guint64 gen = cb->gen;
  picker_walk_callback_data_free(cb);

  g_autoptr(GError) err = NULL;
  g_autoptr(GPtrArray) items = g_task_propagate_pointer(G_TASK(res), &err);

  if (picker == NULL || gen != picker->walk_gen) {
    return;
  }

  g_clear_object(&picker->walk_cancel);

  if (items == NULL ||
      (err != NULL && g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED))) {
    return;
  }

  if (picker->mode != IDE_PICKER_FILES || picker->backdrop_box == NULL ||
      !gtk_widget_get_visible(picker->backdrop_box)) {
    return;
  }

  g_ptr_array_set_size(picker->filtered_items, 0);
  g_clear_pointer(&picker->all_items, g_ptr_array_unref);
  picker->all_items = g_steal_pointer(&items);
  ide_picker_rebuild_list(picker);
}

static void
on_picker_row_selected(GtkListBox    *box,
                       GtkListBoxRow *row,
                       gpointer       user_data)
{
  (void)box;
  IdePicker *picker = user_data;
  if (!picker || picker->updating_selection || row == NULL) {
    return;
  }
  picker->selected_idx = gtk_list_box_row_get_index(row);
  ide_picker_update_preview(picker);
}

static void
on_picker_row_activated(GtkListBox    *box,
                        GtkListBoxRow *row,
                        gpointer       user_data)
{
  (void)box;
  IdePicker *picker = user_data;
  if (row == NULL) {
    return;
  }
  picker->selected_idx = gtk_list_box_row_get_index(row);
  ide_picker_confirm(picker);
}

static void
on_picker_esc_clicked(GtkButton *btn, gpointer user_data)
{
  (void)btn;
  IdePicker *picker = user_data;
  ide_picker_close(picker);
  if (picker->command_cb != NULL) {
    picker->command_cb(IDE_ACTION_HELP_CANCEL, picker->cb_data);
  }
}

static void
on_category_pill_clicked(GtkButton *btn, gpointer user_data)
{
  IdePicker *picker = user_data;
  const char *cat = g_object_get_data(G_OBJECT(btn), "help-category");
  if (!cat) return;

  g_free(picker->active_category);
  picker->active_category = g_strdup(cat);

  for (GtkWidget *c = gtk_widget_get_first_child(picker->category_bar);
       c != NULL;
       c = gtk_widget_get_next_sibling(c)) {
    const char *c_cat = g_object_get_data(G_OBJECT(c), "help-category");
    if (g_strcmp0(c_cat, cat) == 0)
      gtk_widget_add_css_class(c, "active");
    else
      gtk_widget_remove_css_class(c, "active");
  }

  ide_picker_rebuild_list(picker);
}

static void
configure_picker_layout_for_mode(IdePicker *picker, IdePickerMode mode)
{
  ide_picker_cancel_async_ops(picker);
  picker->mode = mode;
  gboolean is_help = (mode == IDE_PICKER_HELP);

  gtk_widget_set_visible(picker->category_scroll, is_help);
  gtk_widget_set_visible(picker->help_col_header, is_help);

  if (is_help) {
    gtk_entry_set_placeholder_text(
        GTK_ENTRY(picker->search_entry),
        "Filter commands by key chord, title, category, or description (↑/↓/Tab to select, Enter to run)...");
    gtk_label_set_text(GTK_LABEL(picker->footer_left_lbl),
                       "[ ↑/↓/Tab: Select Command ]   [ PgUp/PgDn: Page ]");
    gtk_label_set_text(GTK_LABEL(picker->footer_mid_lbl),
                       "[ Enter: Execute Command Immediately ]");
    gtk_label_set_text(GTK_LABEL(picker->footer_right_lbl),
                       "[ Esc / ? / F1: Dismiss ]");
  } else {
    gtk_entry_set_placeholder_text(
        GTK_ENTRY(picker->search_entry),
        "Type to fuzzy-filter files or symbols (↑/↓ or Ctrl+P/N, Enter to open, Esc to cancel)...");
    gtk_label_set_text(GTK_LABEL(picker->footer_left_lbl),
                       "[ ↑/↓ or Ctrl+P/N: Navigate ]");
    gtk_label_set_text(GTK_LABEL(picker->footer_mid_lbl),
                       "[ Enter: Open Selected File ]");
    gtk_label_set_text(GTK_LABEL(picker->footer_right_lbl),
                       "[ Space f g: Live Ripgrep • Esc: Cancel ]");
  }

  ide_picker_update_responsive_size(picker);
}

IdePicker *
ide_picker_new(const char         *workspace_root,
               IdePickerOpenFileCb open_file_cb,
               IdePickerCommandCb  command_cb,
               gpointer            user_data)
{
  IdePicker *picker = g_new0(IdePicker, 1);
  picker->alive = kajo_alive_token_new(picker);
  picker->workspace_root = g_strdup(workspace_root ? workspace_root : ".");
  picker->open_file_cb = open_file_cb;
  picker->command_cb = command_cb;
  picker->cb_data = user_data;
  picker->active_category = g_strdup("ALL");
  picker->all_items = g_ptr_array_new_with_free_func(ide_picker_item_free);
  picker->filtered_items = g_ptr_array_new();
  picker->card_width = 920;
  picker->help_tier = -1;

  picker->backdrop_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_set_halign(picker->backdrop_box, GTK_ALIGN_CENTER);
  gtk_widget_set_valign(picker->backdrop_box, GTK_ALIGN_START);
  gtk_widget_set_margin_top(picker->backdrop_box, 36);
  gtk_widget_set_visible(picker->backdrop_box, FALSE);
  g_object_add_weak_pointer(G_OBJECT(picker->backdrop_box),
                            (gpointer *)&picker->backdrop_box);
  g_object_set_data(G_OBJECT(picker->backdrop_box), "ide-picker", picker);
  g_signal_connect(picker->backdrop_box, "realize",
                   G_CALLBACK(on_picker_backdrop_realize), NULL);

  picker->card_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_add_css_class(picker->card_box, "ide-picker-card");
  gtk_widget_add_css_class(picker->card_box, "ide-picker-modal");

  /* 1. Header Bar */
  GtkWidget *hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_add_css_class(hdr, "settings-header-bar");
  gtk_widget_set_valign(hdr, GTK_ALIGN_CENTER);

  picker->header_title = gtk_label_new("🔍 FUZZY FIND FILES (Space f f)");
  gtk_label_set_xalign(GTK_LABEL(picker->header_title), 0.0f);
  gtk_label_set_ellipsize(GTK_LABEL(picker->header_title), PANGO_ELLIPSIZE_END);
  gtk_label_set_width_chars(GTK_LABEL(picker->header_title), 8);
  gtk_widget_set_hexpand(picker->header_title, TRUE);
  gtk_widget_set_valign(picker->header_title, GTK_ALIGN_CENTER);
  gtk_widget_add_css_class(picker->header_title, "settings-header-title");
  gtk_box_append(GTK_BOX(hdr), picker->header_title);

  picker->count_badge = gtk_label_new("0 / 0 FILES");
  gtk_widget_set_valign(picker->count_badge, GTK_ALIGN_CENTER);
  gtk_widget_add_css_class(picker->count_badge, "shell-popover-badge");
  gtk_widget_add_css_class(picker->count_badge, "accent");
  gtk_box_append(GTK_BOX(hdr), picker->count_badge);

  GtkWidget *esc_btn = gtk_button_new_with_label("✕ ESC");
  gtk_widget_set_focusable(esc_btn, FALSE);
  gtk_widget_set_valign(esc_btn, GTK_ALIGN_CENTER);
  gtk_widget_add_css_class(esc_btn, "ide-toolbar-btn");
  g_signal_connect(esc_btn, "clicked", G_CALLBACK(on_picker_esc_clicked), picker);
  gtk_box_append(GTK_BOX(hdr), esc_btn);
  gtk_box_append(GTK_BOX(picker->card_box), hdr);

  /* 2. Search Input Strip */
  GtkWidget *search_strip = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  gtk_widget_add_css_class(search_strip, "ide-picker-search-strip");

  picker->search_entry = gtk_entry_new();
  gtk_widget_set_focusable(picker->search_entry, FALSE);
  gtk_widget_add_css_class(picker->search_entry, "shell-launcher-input");
  gtk_box_append(GTK_BOX(search_strip), picker->search_entry);

  /* Category Filter Pills (shown in IDE_PICKER_HELP mode; horizontally scrollable) */
  picker->category_scroll = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(picker->category_scroll),
                                 GTK_POLICY_EXTERNAL, GTK_POLICY_NEVER);
  gtk_scrolled_window_set_propagate_natural_width(
      GTK_SCROLLED_WINDOW(picker->category_scroll), FALSE);
  gtk_widget_set_hexpand(picker->category_scroll, TRUE);

  picker->category_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
  gtk_widget_set_valign(picker->category_bar, GTK_ALIGN_CENTER);
  for (gsize i = 0; kHelpCategories[i] != NULL; i++) {
    GtkWidget *pill = gtk_button_new_with_label(kHelpCategories[i]);
    gtk_widget_set_focusable(pill, FALSE);
    gtk_widget_set_valign(pill, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(pill, "files-nav-btn");
    if (i == 0) gtk_widget_add_css_class(pill, "active");
    g_object_set_data(G_OBJECT(pill), "help-category", (gpointer)kHelpCategories[i]);
    g_signal_connect(pill, "clicked", G_CALLBACK(on_category_pill_clicked), picker);
    gtk_box_append(GTK_BOX(picker->category_bar), pill);
  }
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(picker->category_scroll),
                                picker->category_bar);
  gtk_box_append(GTK_BOX(search_strip), picker->category_scroll);
  gtk_box_append(GTK_BOX(picker->card_box), search_strip);

  /* 3. Sticky 4-Column Header for Help & Command Palette */
  picker->help_col_header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
  gtk_widget_add_css_class(picker->help_col_header, "ide-help-col-header");
  gtk_widget_set_valign(picker->help_col_header, GTK_ALIGN_CENTER);

  picker->col_chord = gtk_label_new("CHORD / KEYBINDING");
  gtk_label_set_xalign(GTK_LABEL(picker->col_chord), 0.0f);
  gtk_label_set_ellipsize(GTK_LABEL(picker->col_chord), PANGO_ELLIPSIZE_END);
  gtk_label_set_width_chars(GTK_LABEL(picker->col_chord), 4);
  gtk_widget_set_valign(picker->col_chord, GTK_ALIGN_CENTER);

  picker->col_cmd = gtk_label_new("COMMAND");
  gtk_label_set_xalign(GTK_LABEL(picker->col_cmd), 0.0f);
  gtk_label_set_ellipsize(GTK_LABEL(picker->col_cmd), PANGO_ELLIPSIZE_END);
  gtk_label_set_width_chars(GTK_LABEL(picker->col_cmd), 4);
  gtk_widget_set_valign(picker->col_cmd, GTK_ALIGN_CENTER);

  picker->col_cat = gtk_label_new("CATEGORY");
  gtk_label_set_xalign(GTK_LABEL(picker->col_cat), 0.0f);
  gtk_label_set_ellipsize(GTK_LABEL(picker->col_cat), PANGO_ELLIPSIZE_END);
  gtk_label_set_width_chars(GTK_LABEL(picker->col_cat), 4);
  gtk_widget_set_valign(picker->col_cat, GTK_ALIGN_CENTER);

  picker->col_desc = gtk_label_new("ACTION DESCRIPTION (ENTER TO EXECUTE)");
  gtk_label_set_xalign(GTK_LABEL(picker->col_desc), 0.0f);
  gtk_label_set_ellipsize(GTK_LABEL(picker->col_desc), PANGO_ELLIPSIZE_END);
  gtk_label_set_width_chars(GTK_LABEL(picker->col_desc), 4);
  gtk_widget_set_hexpand(picker->col_desc, TRUE);
  gtk_widget_set_valign(picker->col_desc, GTK_ALIGN_CENTER);

  gtk_box_append(GTK_BOX(picker->help_col_header), picker->col_chord);
  gtk_box_append(GTK_BOX(picker->help_col_header), picker->col_cmd);
  gtk_box_append(GTK_BOX(picker->help_col_header), picker->col_cat);
  gtk_box_append(GTK_BOX(picker->help_col_header), picker->col_desc);
  gtk_box_append(GTK_BOX(picker->card_box), picker->help_col_header);

  /* 4. Split Body: Left Match List + Right Syntax-Highlighted Preview */
  picker->paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
  gtk_widget_add_css_class(picker->paned, "ide-paned");
  gtk_paned_set_position(GTK_PANED(picker->paned), 420);
  gtk_widget_set_vexpand(picker->paned, TRUE);
  gtk_widget_set_hexpand(picker->paned, TRUE);

  picker->list_scroll = gtk_scrolled_window_new();
  gtk_widget_set_hexpand(picker->list_scroll, TRUE);
  gtk_widget_set_vexpand(picker->list_scroll, TRUE);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(picker->list_scroll),
                                 GTK_POLICY_NEVER,
                                 GTK_POLICY_AUTOMATIC);
  picker->list_box = gtk_list_box_new();
  gtk_widget_set_focusable(picker->list_box, FALSE);
  gtk_widget_add_css_class(picker->list_box, "ide-tree-listbox");
  gtk_list_box_set_selection_mode(GTK_LIST_BOX(picker->list_box), GTK_SELECTION_SINGLE);
  gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(picker->list_box), FALSE);
  g_signal_connect(
      picker->list_box, "row-selected", G_CALLBACK(on_picker_row_selected), picker);
  g_signal_connect(
      picker->list_box, "row-activated", G_CALLBACK(on_picker_row_activated), picker);
  gtk_scrolled_window_set_child(
      GTK_SCROLLED_WINDOW(picker->list_scroll), picker->list_box);
  gtk_paned_set_start_child(GTK_PANED(picker->paned), picker->list_scroll);
  gtk_paned_set_resize_start_child(GTK_PANED(picker->paned), TRUE);
  gtk_paned_set_shrink_start_child(GTK_PANED(picker->paned), TRUE);

  /* Right Preview Pane (Files / Buffers / Grep) */
  picker->preview_pane = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_add_css_class(picker->preview_pane, "ide-picker-preview");
  gtk_widget_set_hexpand(picker->preview_pane, TRUE);
  gtk_widget_set_vexpand(picker->preview_pane, TRUE);

  GtkWidget *prev_hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_add_css_class(prev_hdr, "ide-drawer-header");
  gtk_widget_set_valign(prev_hdr, GTK_ALIGN_CENTER);
  picker->preview_header_lbl = gtk_label_new("PREVIEW");
  gtk_label_set_xalign(GTK_LABEL(picker->preview_header_lbl), 0.0f);
  gtk_widget_set_valign(picker->preview_header_lbl, GTK_ALIGN_CENTER);
  gtk_box_append(GTK_BOX(prev_hdr), picker->preview_header_lbl);
  gtk_box_append(GTK_BOX(picker->preview_pane), prev_hdr);

  picker->preview_scrolled = gtk_scrolled_window_new();
  gtk_widget_set_hexpand(picker->preview_scrolled, TRUE);
  gtk_widget_set_vexpand(picker->preview_scrolled, TRUE);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(picker->preview_scrolled),
                                 GTK_POLICY_AUTOMATIC,
                                 GTK_POLICY_AUTOMATIC);

  picker->preview_buf = gtk_source_buffer_new(NULL);
  GtkSourceStyleSchemeManager *sm = gtk_source_style_scheme_manager_get_default();
  GtkSourceStyleScheme *scheme =
      gtk_source_style_scheme_manager_get_scheme(sm, "kajo-metro-dark");
  if (scheme != NULL) {
    gtk_source_buffer_set_style_scheme(picker->preview_buf, scheme);
  }
  picker->preview_view = gtk_source_view_new_with_buffer(picker->preview_buf);
  gtk_widget_set_focusable(picker->preview_view, FALSE);
  gtk_text_view_set_editable(GTK_TEXT_VIEW(picker->preview_view), FALSE);
  gtk_text_view_set_monospace(GTK_TEXT_VIEW(picker->preview_view), TRUE);
  gtk_source_view_set_show_line_numbers(GTK_SOURCE_VIEW(picker->preview_view), TRUE);
  gtk_source_view_set_highlight_current_line(
      GTK_SOURCE_VIEW(picker->preview_view), TRUE);
  gtk_widget_add_css_class(picker->preview_view, "ide-source-view");

  gtk_scrolled_window_set_child(
      GTK_SCROLLED_WINDOW(picker->preview_scrolled), picker->preview_view);
  gtk_box_append(GTK_BOX(picker->preview_pane), picker->preview_scrolled);
  gtk_paned_set_end_child(GTK_PANED(picker->paned), picker->preview_pane);
  gtk_paned_set_resize_end_child(GTK_PANED(picker->paned), TRUE);
  gtk_paned_set_shrink_end_child(GTK_PANED(picker->paned), TRUE);

  gtk_box_append(GTK_BOX(picker->card_box), picker->paned);

  /* 5. Canonical Modal Footer Bar */
  GtkWidget *footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
  gtk_widget_add_css_class(footer, "ide-picker-footer");
  gtk_widget_set_valign(footer, GTK_ALIGN_CENTER);

  picker->footer_left_lbl = gtk_label_new("[ ↑/↓ or Ctrl+P/N: Navigate ]");
  gtk_label_set_ellipsize(GTK_LABEL(picker->footer_left_lbl), PANGO_ELLIPSIZE_END);
  gtk_widget_set_valign(picker->footer_left_lbl, GTK_ALIGN_CENTER);

  GtkWidget *f_sp1 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_set_hexpand(f_sp1, TRUE);

  picker->footer_mid_lbl = gtk_label_new("[ Enter: Open File ]");
  gtk_label_set_ellipsize(GTK_LABEL(picker->footer_mid_lbl), PANGO_ELLIPSIZE_END);
  gtk_widget_set_valign(picker->footer_mid_lbl, GTK_ALIGN_CENTER);

  GtkWidget *f_sp2 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_set_hexpand(f_sp2, TRUE);

  picker->footer_right_lbl = gtk_label_new("[ Esc: Cancel ]");
  gtk_label_set_ellipsize(GTK_LABEL(picker->footer_right_lbl), PANGO_ELLIPSIZE_END);
  gtk_widget_set_valign(picker->footer_right_lbl, GTK_ALIGN_CENTER);

  gtk_box_append(GTK_BOX(footer), picker->footer_left_lbl);
  gtk_box_append(GTK_BOX(footer), f_sp1);
  gtk_box_append(GTK_BOX(footer), picker->footer_mid_lbl);
  gtk_box_append(GTK_BOX(footer), f_sp2);
  gtk_box_append(GTK_BOX(footer), picker->footer_right_lbl);
  gtk_box_append(GTK_BOX(picker->card_box), footer);

  gtk_box_append(GTK_BOX(picker->backdrop_box), picker->card_box);
  apply_help_column_layout(picker);

  return picker;
}

void
ide_picker_detach(IdePicker *picker)
{
  if (picker == NULL) {
    return;
  }
  kajo_alive_token_invalidate(picker->alive);
  ide_picker_cancel_async_ops(picker);
  if (picker->backdrop_box != NULL) {
    g_object_set_data(G_OBJECT(picker->backdrop_box), "ide-picker", NULL);
    kajo_widget_disconnect_tree_by_data(picker->backdrop_box, picker);
    g_object_remove_weak_pointer(G_OBJECT(picker->backdrop_box),
                                 (gpointer *)&picker->backdrop_box);
    picker->backdrop_box = NULL;
  }
  picker->card_box = NULL;
  picker->header_title = NULL;
  picker->count_badge = NULL;
  picker->search_entry = NULL;
  picker->category_scroll = NULL;
  picker->category_bar = NULL;
  picker->help_col_header = NULL;
  picker->col_chord = NULL;
  picker->col_cmd = NULL;
  picker->col_cat = NULL;
  picker->col_desc = NULL;
  picker->paned = NULL;
  picker->list_scroll = NULL;
  picker->list_box = NULL;
  picker->preview_pane = NULL;
  picker->preview_header_lbl = NULL;
  picker->preview_scrolled = NULL;
  picker->preview_view = NULL;
  picker->footer_left_lbl = NULL;
  picker->footer_mid_lbl = NULL;
  picker->footer_right_lbl = NULL;
}

void
ide_picker_free(IdePicker *picker)
{
  if (picker == NULL) {
    return;
  }
  ide_picker_detach(picker);
  g_clear_pointer(&picker->alive, kajo_alive_token_unref);
  g_free(picker->pending_preview_path);
  g_free(picker->displayed_preview_path);
  g_free(picker->grep_done_query);
  g_free(picker->workspace_root);
  g_free(picker->active_category);
  g_clear_pointer(&picker->filtered_items, g_ptr_array_unref);
  g_clear_pointer(&picker->all_items, g_ptr_array_unref);
  g_clear_object(&picker->preview_buf);
  g_free(picker);
}

void
ide_picker_set_workspace_root(IdePicker *picker, const char *workspace_root)
{
  g_return_if_fail(picker != NULL);
  char *dup = g_strdup(workspace_root ? workspace_root : ".");
  g_free(picker->workspace_root);
  picker->workspace_root = dup;
}

GtkWidget *
ide_picker_get_widget(IdePicker *picker)
{
  g_return_val_if_fail(picker != NULL, NULL);
  return picker->backdrop_box;
}

gboolean
ide_picker_is_visible(const IdePicker *picker)
{
  g_return_val_if_fail(picker != NULL, FALSE);
  return gtk_widget_get_visible(picker->backdrop_box);
}

IdePickerMode
ide_picker_get_mode(const IdePicker *picker)
{
  g_return_val_if_fail(picker != NULL, IDE_PICKER_FILES);
  return picker->mode;
}

gboolean
ide_picker_has_query(const IdePicker *picker)
{
  g_return_val_if_fail(picker != NULL, FALSE);
  const char *q = gtk_editable_get_text(GTK_EDITABLE(picker->search_entry));
  return (q != NULL && q[0] != '\0');
}

void
ide_picker_open_files(IdePicker *picker, const char *workspace_root)
{
  g_return_if_fail(picker != NULL);
  if (workspace_root != NULL) {
    ide_picker_set_workspace_root(picker, workspace_root);
  }
  configure_picker_layout_for_mode(picker, IDE_PICKER_FILES);
  gtk_label_set_text(
      GTK_LABEL(picker->header_title), "🔍 FUZZY FIND FILES (Space f f)");
  gtk_editable_set_text(GTK_EDITABLE(picker->search_entry), "");

  g_ptr_array_set_size(picker->filtered_items, 0);
  g_ptr_array_set_size(picker->all_items, 0);
  gtk_widget_set_visible(picker->backdrop_box, TRUE);
  ide_picker_rebuild_list(picker);

  picker->walk_gen++;
  picker->walk_cancel = g_cancellable_new();
  PickerWalkCallbackData *cb = g_new0(PickerWalkCallbackData, 1);
  cb->alive = kajo_alive_token_ref(picker->alive);
  cb->gen = picker->walk_gen;

  g_autoptr(GTask) task =
      g_task_new(NULL, picker->walk_cancel, on_workspace_walk_finished, cb);
  g_task_set_return_on_cancel(task, TRUE);
  PickerWalkTaskData *td = g_new0(PickerWalkTaskData, 1);
  td->workspace_root = g_strdup(picker->workspace_root);
  g_task_set_task_data(task, td, picker_walk_task_data_free);
  g_task_run_in_thread(task, ide_picker_walk_thread_func);
}

void
ide_picker_open_buffers(IdePicker *picker, GPtrArray *open_buffers)
{
  g_return_if_fail(picker != NULL);
  configure_picker_layout_for_mode(picker, IDE_PICKER_BUFFERS);
  gtk_label_set_text(
      GTK_LABEL(picker->header_title), "📑 SWITCH OPEN BUFFER (Space b b)");
  gtk_editable_set_text(GTK_EDITABLE(picker->search_entry), "");

  g_ptr_array_set_size(picker->all_items, 0);
  if (open_buffers != NULL) {
    for (guint i = 0; i < open_buffers->len; i++) {
      IdeBuffer *b = g_ptr_array_index(open_buffers, i);
      IdePickerItem *it = g_new0(IdePickerItem, 1);
      it->label = g_strdup(ide_buffer_get_title(b));
      it->subtitle = g_strdup(ide_buffer_get_modified(b) ? "[+]" : "");
      it->abs_path = g_strdup(ide_buffer_get_file_path(b));
      it->line_1based = 1;
      it->col_1based = 1;
      g_ptr_array_add(picker->all_items, it);
    }
  }
  gtk_widget_set_visible(picker->backdrop_box, TRUE);
  ide_picker_rebuild_list(picker);
}

void
ide_picker_open_grep(IdePicker *picker, const char *workspace_root)
{
  g_return_if_fail(picker != NULL);
  if (workspace_root != NULL) {
    ide_picker_set_workspace_root(picker, workspace_root);
  }
  configure_picker_layout_for_mode(picker, IDE_PICKER_GREP);
  gtk_label_set_text(
      GTK_LABEL(picker->header_title), "⚡ LIVE WORKSPACE RIPGREP (Space f g)");
  gtk_editable_set_text(GTK_EDITABLE(picker->search_entry), "");

  g_ptr_array_set_size(picker->all_items, 0);
  g_clear_pointer(&picker->grep_done_query, g_free);
  gtk_widget_set_visible(picker->backdrop_box, TRUE);
  ide_picker_rebuild_list(picker);
}

void
ide_picker_open_help(IdePicker *picker)
{
  g_return_if_fail(picker != NULL);
  configure_picker_layout_for_mode(picker, IDE_PICKER_HELP);
  gtk_label_set_text(
      GTK_LABEL(picker->header_title),
      "❓ HELP & KEYBOARD REFERENCE — INTERACTIVE COMMAND PALETTE (? / F1)");
  gtk_editable_set_text(GTK_EDITABLE(picker->search_entry), "");

  g_free(picker->active_category);
  picker->active_category = g_strdup("ALL");
  for (GtkWidget *c = gtk_widget_get_first_child(picker->category_bar);
       c != NULL;
       c = gtk_widget_get_next_sibling(c)) {
    const char *c_cat = g_object_get_data(G_OBJECT(c), "help-category");
    if (g_strcmp0(c_cat, "ALL") == 0)
      gtk_widget_add_css_class(c, "active");
    else
      gtk_widget_remove_css_class(c, "active");
  }

  g_ptr_array_set_size(picker->all_items, 0);
  for (gsize i = 0; kHelpCommands[i].description != NULL; i++) {
    IdePickerItem *it = g_new0(IdePickerItem, 1);
    it->category = g_strdup(kHelpCommands[i].category);
    it->title = g_strdup(kHelpCommands[i].title);
    it->label = g_strdup(kHelpCommands[i].description);
    it->subtitle = g_strdup(kHelpCommands[i].chord);
    it->cmd_action = kHelpCommands[i].action;
    g_ptr_array_add(picker->all_items, it);
  }
  gtk_widget_set_visible(picker->backdrop_box, TRUE);
  ide_picker_rebuild_list(picker);
}

void
ide_picker_close(IdePicker *picker)
{
  g_return_if_fail(picker != NULL);
  ide_picker_cancel_async_ops(picker);
  if (picker->filtered_items != NULL) {
    g_ptr_array_set_size(picker->filtered_items, 0);
  }
  if (picker->all_items != NULL) {
    g_ptr_array_set_size(picker->all_items, 0);
  }
  picker->selected_idx = -1;
  if (picker->list_box != NULL) {
    GtkWidget *child = gtk_widget_get_first_child(picker->list_box);
    while (child != NULL) {
      GtkWidget *next = gtk_widget_get_next_sibling(child);
      gtk_list_box_remove(GTK_LIST_BOX(picker->list_box), child);
      child = next;
    }
  }
  if (picker->backdrop_box != NULL) {
    gtk_widget_set_visible(picker->backdrop_box, FALSE);
  }
}

void
ide_picker_move_next(IdePicker *picker)
{
  g_return_if_fail(picker != NULL);
  if (picker->filtered_items->len == 0) return;
  gint next = picker->selected_idx + 1;
  if (next >= (gint)picker->filtered_items->len) next = 0;
  ide_picker_select_index(picker, next);
}

void
ide_picker_move_prev(IdePicker *picker)
{
  g_return_if_fail(picker != NULL);
  if (picker->filtered_items->len == 0) return;
  gint prev = picker->selected_idx - 1;
  if (prev < 0) prev = (gint)picker->filtered_items->len - 1;
  ide_picker_select_index(picker, prev);
}

void
ide_picker_page_down(IdePicker *picker)
{
  g_return_if_fail(picker != NULL);
  ide_picker_select_index(picker, picker->selected_idx + 10);
}

void
ide_picker_page_up(IdePicker *picker)
{
  g_return_if_fail(picker != NULL);
  ide_picker_select_index(picker, picker->selected_idx - 10);
}

void
ide_picker_append_input(IdePicker *picker, const char *ch)
{
  g_return_if_fail(picker != NULL);
  const char *cur = gtk_editable_get_text(GTK_EDITABLE(picker->search_entry));
  g_autofree char *next = g_strconcat(cur ? cur : "", ch ? ch : "", NULL);
  gtk_editable_set_text(GTK_EDITABLE(picker->search_entry), next);
  ide_picker_rebuild_list(picker);
}

void
ide_picker_backspace(IdePicker *picker)
{
  g_return_if_fail(picker != NULL);
  const char *cur = gtk_editable_get_text(GTK_EDITABLE(picker->search_entry));
  if (cur == NULL || cur[0] == '\0') {
    return;
  }
  glong chars = g_utf8_strlen(cur, -1);
  if (chars <= 1) {
    gtk_editable_set_text(GTK_EDITABLE(picker->search_entry), "");
  } else {
    const char *end = g_utf8_offset_to_pointer(cur, chars - 1);
    g_autofree char *trimmed = g_strndup(cur, (gsize)(end - cur));
    gtk_editable_set_text(GTK_EDITABLE(picker->search_entry), trimmed);
  }
  ide_picker_rebuild_list(picker);
}

void
ide_picker_confirm(IdePicker *picker)
{
  g_return_if_fail(picker != NULL);
  if (picker->selected_idx < 0 ||
      (guint)picker->selected_idx >= picker->filtered_items->len) {
    ide_picker_close(picker);
    return;
  }

  const IdePickerItem *it =
      g_ptr_array_index(picker->filtered_items, picker->selected_idx);
  IdePickerMode mode = picker->mode;
  g_autofree char *abs_path = g_strdup(it->abs_path);
  guint line = it->line_1based;
  guint col = it->col_1based;
  IdeActionType cmd = it->cmd_action;

  ide_picker_close(picker);

  if (mode == IDE_PICKER_HELP) {
    if (picker->command_cb != NULL) {
      picker->command_cb(
          cmd != IDE_ACTION_NONE ? cmd : IDE_ACTION_HELP_CANCEL,
          picker->cb_data);
    }
    return;
  }

  if (abs_path != NULL && picker->open_file_cb != NULL) {
    picker->open_file_cb(abs_path, line, col, picker->cb_data);
  }
}

/* Internal test accessors (not part of public ide_picker.h API). */
guint
ide_picker_get_item_count_for_test(const IdePicker *picker)
{
  g_return_val_if_fail(picker != NULL, 0);
  return picker->all_items ? picker->all_items->len : 0;
}

guint
ide_picker_get_filtered_count_for_test(const IdePicker *picker)
{
  g_return_val_if_fail(picker != NULL, 0);
  return picker->filtered_items ? picker->filtered_items->len : 0;
}

guint64
ide_picker_get_preview_read_count_for_test(const IdePicker *picker)
{
  g_return_val_if_fail(picker != NULL, 0);
  return picker->preview_read_count;
}

char *
ide_picker_dup_preview_text_for_test(const IdePicker *picker)
{
  g_return_val_if_fail(picker != NULL, NULL);
  if (picker->preview_buf == NULL) {
    return NULL;
  }
  GtkTextIter start, end;
  gtk_text_buffer_get_bounds(GTK_TEXT_BUFFER(picker->preview_buf), &start, &end);
  return gtk_text_buffer_get_text(
      GTK_TEXT_BUFFER(picker->preview_buf), &start, &end, FALSE);
}

gboolean
ide_picker_is_walk_in_flight_for_test(const IdePicker *picker)
{
  g_return_val_if_fail(picker != NULL, FALSE);
  return picker->walk_cancel != NULL;
}
