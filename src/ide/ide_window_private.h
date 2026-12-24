#ifndef KAJO_IDE_WINDOW_PRIVATE_H
#define KAJO_IDE_WINDOW_PRIVATE_H

/* Internal to src/ide/: the KajoIdeWindow instance struct and helpers shared
 * between ide_window.c, ide_window_ui.c, and ide_actions.c. Not a public API. */

#include "ide_window.h"
#include "../common/kajo_chrome.h"
#include "../compositor/compositor.h"
#include "../config.h"
#include "../theme.h"
#include "ide_agent_ipc.h"
#include "ide_buffer.h"
#include "ide_dap.h"
#include "ide_fsm.h"
#include "ide_gutter.h"
#include "ide_lsp.h"
#include "ide_markdown.h"
#include "ide_picker.h"
#include "ide_search.h"
#include "ide_session.h"
#include "ide_strip_view.h"
#include "ide_tree.h"
#include <gdk/gdkkeysyms.h>
#include <gtksourceview/gtksource.h>
#include <string.h>

G_BEGIN_DECLS

typedef struct {
  char *path;
  guint line_1based;
  guint col_1based;
} IdeJumpEntry;

typedef enum {
  IDE_SAVE_AS_CONT_NONE = 0,
  IDE_SAVE_AS_CONT_CLOSE_BUFFER,
  IDE_SAVE_AS_CONT_SAVE_ALL,
  IDE_SAVE_AS_CONT_SAVE_ALL_AND_CLOSE_WINDOW,
  IDE_SAVE_AS_CONT_SAVE_ALL_AND_CLEAR_RECOVERY,
} IdeSaveAsContinuation;

struct _KajoIdeWindow {
  GtkWindow parent_instance;

  char            *workspace_root;
  IdeFsm          *fsm;
  GPtrArray       *buffers; /* IdeBuffer* */
  guint            active_buf_idx;

  /* Subsystems */
  IdeTree         *tree;
  IdePicker       *picker;
  IdeSearchDrawer *search_drawer;
  IdeLspManager   *lsp;
  IdeDapView      *dap;
  IdeAgentIpc     *agent_ipc;
  IdeMarkdownView *md_split_view;
  IdeMarkdownView *md_drawer_view;
  IdeStripView    *strip_view;

  /* Top Chrome & Tab Ribbon */
  KajoResponsiveController *resp_ctrl;
  KajoResponsivePaneState   tree_pane_state;
  KajoResponsivePaneState   map_pane_state;
  GtkWidget       *hdr_title_lbl;
  GtkWidget       *btn_hdr_tree;
  GtkWidget       *btn_hdr_map;
  GtkWidget       *btn_hdr_md;
  GtkWidget       *btn_hdr_strip;
  GtkWidget       *btn_hdr_find;
  GtkWidget       *btn_hdr_help;
  GtkWidget       *btn_hdr_build;
  GtkWidget       *btn_hdr_overflow;
  GtkWidget       *btn_hdr_float;
  GtkWidget       *btn_hdr_close;
  GtkWidget       *hdr_breadcrumb;
  GtkWidget       *ws_badge;
  GtkWidget       *agent_hdr_badge;
  GtkWidget       *tab_ribbon_box;
  GtkWidget       *status_bar;

  /* Main Editor Stage & Resizable GtkPaned Splitters */
  GtkWidget       *vertical_paned;
  GtkWidget       *tree_paned;
  GtkWidget       *workspace_stack;
  GtkWidget       *editor_md_paned;
  GtkWidget       *tree_container;
  GtkWidget       *source_scroll;
  GtkWidget       *source_view;
  GtkWidget       *source_map;
  KajoIdeGutterRenderer *gutter_renderer;
  GtkWidget       *md_split_container;

  /* Overlays & Inline Conflict Bar */
  GtkWidget       *chord_hud_box;
  GtkWidget       *chord_hud_title;
  GtkWidget       *chord_hud_grid;
  GtkWidget       *toast_banner;
  GtkWidget       *toast_label;
  guint            toast_timer_id;
  GtkWidget       *conflict_bar;
  GtkWidget       *conflict_label;
  GtkWidget       *recovery_bar;
  GtkWidget       *recovery_label;
  GtkWidget       *confirm_overlay;
  GtkWidget       *confirm_title;
  GtkWidget       *confirm_body;
  GtkWidget       *confirm_list_box;
  GtkWidget       *confirm_btn_save;
  GtkWidget       *confirm_btn_discard;
  GtkWidget       *confirm_btn_cancel;
  GtkWidget       *confirm_hint_label;
  gboolean         confirm_is_window_close;
  guint            confirm_target_buf_idx;
  GtkWidget       *cond_bp_bar;
  GtkWidget       *cond_bp_label;
  GtkWidget       *cond_bp_entry;
  guint            cond_bp_line;
  guint            md_sync_timer_id;

  /* Bottom Contextual Drawer */
  GtkWidget       *drawer_revealer;
  GtkWidget       *drawer_stack;
  GtkWidget       *drawer_tab_agent;
  GtkWidget       *drawer_tab_dap;
  GtkWidget       *drawer_tab_search;
  GtkWidget       *drawer_tab_md;

  /* Bottom Status Bar */
  GtkWidget       *mode_pill;
  GtkWidget       *chord_badge;
  GtkWidget       *file_status_label;
  GtkWidget       *agent_status_badge;
  GtkWidget       *diag_status_label;
  GtkWidget       *lsp_status_badge;
  GtkWidget       *cursor_pos_label;

  /* Right-click code menu */
  gboolean         code_menu_built;
  GActionGroup    *code_actions;

  /* Live Settings & Config Hot-Reload */
  guint            config_sub_id;
  GtkCssProvider  *editor_font_provider;
  char            *active_scheme_id;
  char            *active_font_family;
  int              active_font_size_px;
  gboolean         config_minimap_enabled;
  gboolean         config_hot_exit;
  int              config_draft_autosave_ms;
  gboolean         initial_config_applied;

  /* Hot Exit & Close Guard State */
  gboolean         restore_session_on_init;
  char            *init_workspace_dir;
  gboolean         allow_close_now;
  guint            draft_autosave_timer_id;
  guint            restored_draft_count;

  /* In-buffer search bar */
  GtkWidget       *find_bar;
  GtkWidget       *find_entry;
  GtkWidget       *find_case_btn;
  GtkWidget       *find_count_lbl;
  gboolean         find_case_sensitive;
  gboolean         find_syncing;
  GtkWidget       *inline_search_bar;
  GtkWidget       *inline_search_entry;
  GString         *search_query;
  char            *yank_register;

  /* Cross-file Jumplist */
  GPtrArray       *jumplist; /* IdeJumpEntry* */
  int              jumplist_idx;

  /* Leader timeout & Drawer state */
  guint            leader_timer_id;
  gboolean         drawer_maximized;
  int              saved_drawer_pos;
};

/* Shared helpers (defined in ide_window.c) */
IdeBuffer *ide_window_get_active_buffer(KajoIdeWindow *self);
GtkWidget *ide_window_get_active_source_view(KajoIdeWindow *self);
void       ide_window_toggle_strip_mode(KajoIdeWindow *self);
void       ide_window_set_strip_mode(KajoIdeWindow *self, gboolean enabled);
void       ide_window_record_jumplist_here(KajoIdeWindow *self);
void       ide_window_toggle_relative_lines(KajoIdeWindow *self);
void       ide_window_sync_markdown_views(KajoIdeWindow *self);
void       ide_window_schedule_markdown_sync(KajoIdeWindow *self);
void       ide_window_zoom_editor_font(KajoIdeWindow *self, int delta_or_zero);
void       ide_window_bind_active_buffer_to_view(KajoIdeWindow *self);
void       ide_window_close_buffer_at(KajoIdeWindow *self, guint idx);
void       ide_window_force_close_buffer_at(KajoIdeWindow *self, guint idx);
void       ide_window_save_buffer_as_async(KajoIdeWindow        *self,
                                           IdeBuffer            *buf,
                                           IdeSaveAsContinuation cont,
                                           guint                 target_idx);
void       ide_window_save_all_buffers(KajoIdeWindow *self, gboolean close_after);
void       ide_window_on_buffers_saved_or_cleaned(KajoIdeWindow *self);
void       ide_window_schedule_draft_autosave(KajoIdeWindow *self);
void       ide_window_checkpoint_session_now(KajoIdeWindow *self);
void       ide_window_recovery_save_all(KajoIdeWindow *self);
void       ide_window_recovery_review_next(KajoIdeWindow *self);
void       ide_window_recovery_discard_drafts(KajoIdeWindow *self);
void       ide_window_confirm_action_save(KajoIdeWindow *self);
void       ide_window_confirm_action_discard(KajoIdeWindow *self);
void       ide_window_confirm_action_cancel(KajoIdeWindow *self);
void       ide_window_apply_config(KajoIdeWindow *self);
void       ide_window_get_cursor_line_col(KajoIdeWindow *self, guint *out_line, guint *out_col);
void       ide_window_move_cursor_to_line_col(KajoIdeWindow *self, guint line_1based, guint col_1based);
void       ide_window_on_gutter_bp_toggled(IdeBuffer *buf, guint line_1based, gboolean enabled, gpointer user_data);
void       ide_window_on_gutter_cond_bp_requested(IdeBuffer *buf, guint line_1based, gpointer user_data);

/* UI construction & chrome helpers (defined in ide_window_ui.c) */
void       ide_window_build_ui(KajoIdeWindow *self);
void       ide_window_show_toast(KajoIdeWindow *self, const char *msg);
void       ide_window_sync_conflict_bar(KajoIdeWindow *self);
void       ide_window_show_recovery_bar(KajoIdeWindow *self, guint draft_count, const char *names_summary);
void       ide_window_hide_recovery_bar(KajoIdeWindow *self);
void       ide_window_show_confirm_single(KajoIdeWindow *self, guint buf_idx);
void       ide_window_show_confirm_window_close(KajoIdeWindow *self);
void       ide_window_hide_confirm_overlay(KajoIdeWindow *self);
void       ide_window_open_cond_bp_bar(KajoIdeWindow *self, guint line_1based);
void       ide_window_close_cond_bp_bar(KajoIdeWindow *self);
void       ide_window_open_find_bar(KajoIdeWindow *self);
void       ide_window_close_find_bar(KajoIdeWindow *self);
void       ide_window_find_step(KajoIdeWindow *self, gboolean forward, gboolean from_start);
void       ide_window_refresh_find_bar_matches(KajoIdeWindow *self);
void       ide_window_update_status_bar_and_hud(KajoIdeWindow *self);
void       ide_window_rebuild_tab_ribbon(KajoIdeWindow *self);

/* Defined in ide_actions.c */
void       ide_window_show_drawer_page(KajoIdeWindow *self, const char *page_name);
void       ide_window_dispatch_action(KajoIdeWindow *self, const IdeAction *act);

G_END_DECLS

#endif /* KAJO_IDE_WINDOW_PRIVATE_H */
