#ifndef KAJO_IDE_LSP_H
#define KAJO_IDE_LSP_H

#include "ide_buffer.h"
#include "ide_lsp_client.h"
#include "ide_lsp_servers.h"
#include <gtk/gtk.h>
#include <json-glib/json-glib.h>

G_BEGIN_DECLS

/* One LSP TextEdit: replaces [start, end) (0-based line, UTF-16 character). */
typedef struct {
  guint line_start;
  guint char_start;
  guint line_end;
  guint char_end;
  char *new_text;
} IdeLspTextEdit;

typedef struct {
  char *label;
  char *detail;
  char *insert_text;
  char *documentation;
  char *filter_text;
  char *sort_text;
  char  kind_badge[4];      /* "ƒ", "v", "T", "k", "m", "c" */
  gboolean has_edit;        /* server supplied textEdit (replaces `edit`) */
  IdeLspTextEdit edit;
  GPtrArray *extra_edits;   /* IdeLspTextEdit*: additionalTextEdits (auto-imports) */
  gint   score;             /* client-side fuzzy score against the typed prefix */
} IdeCompletionItem;

typedef struct _IdeLspManager IdeLspManager;

typedef void (*IdeLspJumpCb)(const char *abs_path,
                             guint       line_1based,
                             guint       col_1based,
                             gpointer    user_data);

/* `server_name` is shown in the status bar; `active` means "ready". */
typedef void (*IdeLspStatusCb)(const char *server_name,
                               gboolean    active,
                               gpointer    user_data);

/* Diagnostics of `buf` changed (buffer may be redrawn / counters refreshed). */
typedef void (*IdeLspDiagnosticsCb)(IdeBuffer *buf, gpointer user_data);

/* Which popover the manager currently shows; drives the modal FSM state. */
typedef enum {
  IDE_LSP_UI_CLOSED = 0,
  IDE_LSP_UI_HOVER,
  IDE_LSP_UI_COMPLETION,
  IDE_LSP_UI_CODE_ACTION,
  IDE_LSP_UI_RENAME,
  IDE_LSP_UI_REFERENCES,
  IDE_LSP_UI_SIGNATURE,
  IDE_LSP_UI_CALL_HIERARCHY,
} IdeLspUiState;

typedef void (*IdeLspUiStateCb)(IdeLspUiState state, gpointer user_data);

/* Short user-facing messages (rename results, "no definition found", ...). */
typedef void (*IdeLspMessageCb)(const char *message, gpointer user_data);

/* Pure helpers (also used by tests). Framing lives in ide_lsp_client.h. */
const char *ide_lsp_detect_server_for_file(const char  *file_path,
                                           const char **out_server_id);

/* Applies LSP text edits to a UTF-8 string (edits may be in any order; they must
 * not overlap). Returns a newly allocated string, or NULL if an edit is out of
 * range. */
char          *ide_lsp_apply_edits_to_string(const char *text, const GPtrArray *edits);
void           ide_lsp_buffer_apply_edits(GtkTextBuffer *tbuf, const GPtrArray *edits);
IdeLspTextEdit *ide_lsp_text_edit_new(guint line_start, guint char_start,
                                      guint line_end, guint char_end,
                                      const char *new_text);
void           ide_lsp_text_edit_free(gpointer data);
/* Parses a JSON TextEdit array into IdeLspTextEdit*; NULL-safe. */
GPtrArray     *ide_lsp_parse_text_edits(JsonNode *edits_node);
/* Removes LSP snippet syntax ($1, ${2:text}, $0) from `snippet`. */
char          *ide_lsp_strip_snippet(const char *snippet);
/* Flattens hover `contents` (MarkupContent / MarkedString / array) to markdown. */
char          *ide_lsp_hover_to_markdown(JsonNode *contents);

/* Parsed Location / LocationLink entry (textDocument/references). */
typedef struct {
  char  *path;
  guint  line_1based;
  guint  col_1based;
  char  *preview; /* optional trimmed line from disk/open buffer */
} IdeLspLocation;

void           ide_lsp_location_free(gpointer data);
GPtrArray     *ide_lsp_parse_locations(JsonNode *result); /* IdeLspLocation* */

/* Parsed SignatureInformation entry (textDocument/signatureHelp). */
typedef struct {
  char      *label;
  char      *documentation;
  GPtrArray *param_labels; /* char* */
  gint       active_param; /* -1 if none */
} IdeLspSignatureInfo;

void           ide_lsp_signature_info_free(gpointer data);
GPtrArray     *ide_lsp_parse_signature_help(JsonNode *result,
                                            guint    *out_active_sig,
                                            gint     *out_active_param);
char          *ide_lsp_format_signature_pango(const IdeLspSignatureInfo *sig,
                                              gint                       active_param);

/* Parsed CallHierarchyIncomingCall / CallHierarchyOutgoingCall entry. */
typedef struct {
  char     *name;
  char     *detail;
  char     *path;
  guint     line_1based;
  guint     col_1based;
  char      kind_badge[4];
  gboolean  outgoing;
} IdeLspCallEntry;

void           ide_lsp_call_entry_free(gpointer data);
GPtrArray     *ide_lsp_parse_call_hierarchy(JsonNode *result, gboolean outgoing);

/* Manager: owns one client per (server, project root). */
IdeLspManager *ide_lsp_manager_new(const char    *workspace_root,
                                   IdeLspJumpCb   jump_cb,
                                   IdeLspStatusCb status_cb,
                                   gpointer       user_data);
void           ide_lsp_manager_free(IdeLspManager *lsp);
void           ide_lsp_manager_set_workspace_root(IdeLspManager *lsp,
                                                  const char    *workspace_root);
void           ide_lsp_manager_set_callbacks(IdeLspManager      *lsp,
                                             IdeLspDiagnosticsCb diagnostics_cb,
                                             IdeLspMessageCb     message_cb,
                                             IdeLspUiStateCb     ui_state_cb,
                                             gpointer            user_data);

void           ide_lsp_manager_notify_open(IdeLspManager *lsp, IdeBuffer *buf);
void           ide_lsp_manager_notify_change(IdeLspManager *lsp, IdeBuffer *buf);
void           ide_lsp_manager_notify_save(IdeLspManager *lsp, IdeBuffer *buf);
void           ide_lsp_manager_notify_close(IdeLspManager *lsp, IdeBuffer *buf);

/* workspace/executeCommand on the server attached to `file_path` (used by the Java
 * debugger to talk to jdtls). `arguments` is a JSON array (ownership transferred,
 * may be NULL). `result` is borrowed during the callback; on failure it is NULL
 * and `error` is set. Returns FALSE (callback not invoked) when no ready server
 * handles the file. */
typedef void (*IdeLspCommandCb)(JsonNode *result, const char *error, gpointer user_data);
gboolean       ide_lsp_manager_execute_command(IdeLspManager *lsp,
                                               const char    *file_path,
                                               const char    *command,
                                               JsonNode      *arguments,
                                               IdeLspCommandCb cb,
                                               gpointer       user_data);

/* Raw non-UI async LSP request on the ready server attached to `buf`.
 * `params` ownership is transferred (and unreffed cleanly if returning FALSE).
 * `result` is borrowed during the callback; on error `result` is NULL and
 * `error` is set. Returns FALSE (without invoking `cb`) when no ready server
 * handles `buf`. */
typedef void (*IdeLspRawCb)(JsonNode *result, const char *error, gpointer user_data);
gboolean       ide_lsp_manager_request_raw(IdeLspManager *lsp,
                                           IdeBuffer     *buf,
                                           const char    *method,
                                           JsonNode      *params,
                                           IdeLspRawCb    cb,
                                           gpointer       user_data);

/* TRUE when a language server is attached to `buf` (starting or ready). */
gboolean       ide_lsp_manager_has_server(IdeLspManager *lsp, IdeBuffer *buf);
/* TRUE when the server for `buf` finished initialization. */
gboolean       ide_lsp_manager_is_ready(IdeLspManager *lsp, IdeBuffer *buf);

void           ide_lsp_manager_request_hover(IdeLspManager *lsp,
                                             GtkWidget     *anchor_view,
                                             IdeBuffer     *buf,
                                             guint          line_1based,
                                             guint          col_1based);

void           ide_lsp_manager_request_completion(IdeLspManager *lsp,
                                                  GtkWidget     *anchor_view,
                                                  IdeBuffer     *buf,
                                                  guint          line_1based,
                                                  guint          col_1based);

void           ide_lsp_manager_request_definition(IdeLspManager *lsp,
                                                  IdeBuffer     *buf,
                                                  guint          line_1based,
                                                  guint          col_1based);

void           ide_lsp_manager_request_rename(IdeLspManager *lsp,
                                              IdeBuffer     *buf,
                                              guint          line_1based,
                                              guint          col_1based,
                                              const char    *new_name);

/* textDocument/implementation (jumps like definition). */
void           ide_lsp_manager_request_implementation(IdeLspManager *lsp, IdeBuffer *buf);

/* textDocument/references (pixel-anchored popover list; confirm jumps via jump_cb). */
void           ide_lsp_manager_request_references(IdeLspManager *lsp,
                                                  GtkWidget     *anchor_view,
                                                  IdeBuffer     *buf,
                                                  guint          line_1based,
                                                  guint          col_1based);

/* textDocument/signatureHelp (pixel-anchored popover; select_next/prev cycles overloads). */
void           ide_lsp_manager_request_signature_help(IdeLspManager *lsp,
                                                      GtkWidget     *anchor_view,
                                                      IdeBuffer     *buf,
                                                      guint          line_1based,
                                                      guint          col_1based);

/* textDocument/prepareCallHierarchy + incomingCalls / outgoingCalls popover. */
void           ide_lsp_manager_request_call_hierarchy(IdeLspManager *lsp,
                                                      GtkWidget     *anchor_view,
                                                      IdeBuffer     *buf,
                                                      gboolean       outgoing);
void           ide_lsp_manager_toggle_call_hierarchy_dir(IdeLspManager *lsp);

/* Interactive rename prompt: begin -> input/backspace -> confirm | cancel_popover. */
void           ide_lsp_manager_rename_begin(IdeLspManager *lsp, GtkWidget *anchor_view, IdeBuffer *buf);
void           ide_lsp_manager_rename_input(IdeLspManager *lsp, const char *text);
void           ide_lsp_manager_rename_backspace(IdeLspManager *lsp);
gboolean       ide_lsp_manager_rename_active(IdeLspManager *lsp);
void           ide_lsp_manager_rename_confirm(IdeLspManager *lsp, IdeBuffer *buf);

/* Quick fixes / refactorings at the cursor or selection (popover list; confirm
 * with ide_lsp_manager_confirm_selection). */
void           ide_lsp_manager_request_code_actions(IdeLspManager *lsp, GtkWidget *anchor_view, IdeBuffer *buf);

/* Auto-trigger completion after a server trigger character ('.', ':' ...) was
 * typed in INSERT mode. Returns TRUE if a request was started. */
gboolean       ide_lsp_manager_maybe_trigger_completion(IdeLspManager *lsp, GtkWidget *anchor_view,
                                                        IdeBuffer *buf, const char *typed);
/* Re-run the active completion after the prefix changed. */
gboolean       ide_lsp_manager_completion_active(IdeLspManager *lsp);

/* textDocument/formatting; no-op (with a message) when unsupported. */
void           ide_lsp_manager_request_format(IdeLspManager *lsp, IdeBuffer *buf);
void           ide_lsp_manager_request_format_with_options(IdeLspManager *lsp,
                                                           IdeBuffer     *buf,
                                                           guint          tab_size,
                                                           gboolean       insert_spaces);

void           ide_lsp_manager_cancel_popover(IdeLspManager *lsp);
/* Re-anchors the open popover to the current cursor, or dismisses it when the
 * cursor scrolled out of view. Call on buffer scroll / cursor movement. */
void           ide_lsp_manager_reposition_popover(IdeLspManager *lsp, GtkWidget *anchor_view);
/* TRUE while any hover / completion / code-action / rename popover is shown. */
gboolean       ide_lsp_manager_popover_visible(IdeLspManager *lsp);
void           ide_lsp_manager_select_next(IdeLspManager *lsp);
void           ide_lsp_manager_select_prev(IdeLspManager *lsp);
gboolean       ide_lsp_manager_select_index(IdeLspManager *lsp, int idx);
void           ide_lsp_manager_confirm_selection(IdeLspManager *lsp, IdeBuffer *buf);

void           ide_completion_item_free(gpointer data);

G_END_DECLS

#endif /* KAJO_IDE_LSP_H */
