#ifndef KAJO_IDE_SESSION_H
#define KAJO_IDE_SESSION_H

#include <glib.h>

G_BEGIN_DECLS

typedef struct {
  char    *id;              /* Stable draft filename stem, e.g. "tab-0" */
  char    *file_path;       /* NULL for [No Name] buffers */
  char    *title;           /* Display title, e.g. "ide_window.c" or "[No Name]" */
  guint    line_1based;     /* 1-based cursor line */
  guint    col_1based;      /* 1-based cursor column */
  gboolean modified;        /* TRUE if buffer has unsaved edits */
  char    *draft_file;      /* Relative filename under drafts/, NULL when clean */
  char    *baseline_sha256; /* SHA-256 of disk baseline when dirty, NULL for unnamed */
  char    *draft_text;      /* Populated by save input and load output when modified */
} IdeSessionTab;

typedef struct {
  char      *workspace_root;
  guint      active_index;
  GPtrArray *tabs; /* IdeSessionTab* */
} IdeSessionState;

IdeSessionTab   *ide_session_tab_new(void);
void             ide_session_tab_free(gpointer data);

IdeSessionState *ide_session_state_new(const char *workspace_root);
void             ide_session_state_free(IdeSessionState *state);

/* Canonicalizes workspace_root and computes its SHA-256 hex digest. */
char            *ide_session_canonical_workspace(const char *workspace_root);
char            *ide_session_workspace_hash(const char *workspace_root);

/* Returns <XDG_STATE_HOME>/kajo/ide/sessions/<hash>. Caller frees. */
char            *ide_session_get_dir(const char *workspace_root);

/* Computes lowercase SHA-256 hex digest of UTF-8 text (empty string if NULL). */
char            *ide_session_compute_sha256(const char *text);

/* Atomically persists session.json and dirty draft files under the workspace
 * session directory, pruning stale draft files no longer referenced. */
gboolean         ide_session_save(const char       *workspace_root,
                                  const GPtrArray  *tabs,
                                  guint             active_index,
                                  GError          **error);

/* Loads session.json and any referenced draft files for workspace_root.
 * Returns NULL if no session exists or parsing fails. */
IdeSessionState *ide_session_load(const char *workspace_root, GError **error);

/* Looks up a single matching modified draft for file_path in workspace_root's
 * saved session (used when launching with explicit CLI files). Caller frees
 * the returned IdeSessionTab with ide_session_tab_free(). */
IdeSessionTab   *ide_session_find_draft_for_file(const char *workspace_root,
                                                 const char *file_path);

/* Removes all persisted session metadata and draft files for workspace_root. */
void             ide_session_clear(const char *workspace_root);

G_END_DECLS

#endif /* KAJO_IDE_SESSION_H */
