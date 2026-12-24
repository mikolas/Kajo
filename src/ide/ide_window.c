#include "ide_window_private.h"
#include "ide_editor_ops.h"

enum {
  PROP_0,
  PROP_WORKSPACE_DIR,
  PROP_RESTORE_SESSION,
  N_PROPS
};

G_DEFINE_TYPE(KajoIdeWindow, kajo_ide_window, GTK_TYPE_WINDOW)

static void jump_entry_free(gpointer data) {
  IdeJumpEntry *e = data;
  if (!e) return;
  g_free(e->path);
  g_free(e);
}

IdeBuffer *ide_window_get_active_buffer(KajoIdeWindow *self) {
  if (!self || !self->buffers || self->buffers->len == 0) return NULL;
  if (self->active_buf_idx >= self->buffers->len)
    self->active_buf_idx = self->buffers->len - 1;
  return g_ptr_array_index(self->buffers, self->active_buf_idx);
}

void ide_window_get_cursor_line_col(KajoIdeWindow *self,
                                    guint         *out_line,
                                    guint         *out_col) {
  if (out_line) *out_line = 1;
  if (out_col) *out_col = 1;
  IdeBuffer *buf = ide_window_get_active_buffer(self);
  if (!buf) return;
  GtkTextBuffer *tbuf = GTK_TEXT_BUFFER(ide_buffer_get_source_buffer(buf));
  GtkTextIter iter;
  gtk_text_buffer_get_iter_at_mark(tbuf, &iter, gtk_text_buffer_get_insert(tbuf));
  if (out_line) *out_line = (guint)gtk_text_iter_get_line(&iter) + 1;
  if (out_col) *out_col = (guint)gtk_text_iter_get_line_offset(&iter) + 1;
}

void ide_window_record_jumplist_here(KajoIdeWindow *self) {
  IdeBuffer *buf = ide_window_get_active_buffer(self);
  if (!buf || !ide_buffer_get_file_path(buf)) return;
  guint line = 1, col = 1;
  ide_window_get_cursor_line_col(self, &line, &col);

  if (self->jumplist->len > 0 && self->jumplist_idx >= 0 &&
      self->jumplist_idx < (int)self->jumplist->len) {
    IdeJumpEntry *cur = g_ptr_array_index(self->jumplist, self->jumplist_idx);
    if (g_strcmp0(cur->path, ide_buffer_get_file_path(buf)) == 0 &&
        cur->line_1based == line) {
      return;
    }
  }

  IdeJumpEntry *e = g_new0(IdeJumpEntry, 1);
  e->path = g_strdup(ide_buffer_get_file_path(buf));
  e->line_1based = line;
  e->col_1based = col;
  g_ptr_array_add(self->jumplist, e);
  self->jumplist_idx = (int)self->jumplist->len - 1;
}

void ide_window_sync_markdown_views(KajoIdeWindow *self) {
  g_clear_handle_id(&self->md_sync_timer_id, g_source_remove);
  IdeBuffer *buf = ide_window_get_active_buffer(self);
  if (!buf) return;
  gboolean split_vis = gtk_widget_get_visible(self->md_split_container);
  gboolean drawer_vis =
      gtk_revealer_get_reveal_child(GTK_REVEALER(self->drawer_revealer)) &&
      g_strcmp0(gtk_stack_get_visible_child_name(GTK_STACK(self->drawer_stack)),
                "markdown") == 0;
  if (!split_vis && !drawer_vis) return;

  const char *doc_path = ide_buffer_get_file_path(buf);
  const char *title = ide_buffer_get_title(buf);
  gboolean is_md = ide_markdown_is_markdown_path(doc_path ? doc_path : title) ||
                   doc_path == NULL;
  if (!is_md) {
    /* Keep the currently rendered Markdown document pinned when the user
     * navigates into a source file (e.g. clicking a code link inside a spec). */
    if (split_vis && !ide_markdown_view_get_doc_path(self->md_split_view)) {
      ide_markdown_view_show_notice(
          self->md_split_view,
          "Open a Markdown (.md) file to render preview. Non-Markdown buffers are not parsed as Markdown.");
    }
    if (drawer_vis && !ide_markdown_view_get_doc_path(self->md_drawer_view)) {
      ide_markdown_view_show_notice(
          self->md_drawer_view,
          "Open a Markdown (.md) file to render preview. Non-Markdown buffers are not parsed as Markdown.");
    }
    return;
  }

  ide_markdown_view_set_context(
      self->md_split_view, doc_path, self->workspace_root);
  ide_markdown_view_set_context(
      self->md_drawer_view, doc_path, self->workspace_root);

  g_autofree char *text = ide_buffer_get_text(buf);
  if (split_vis) ide_markdown_view_render(self->md_split_view, text);
  if (drawer_vis) ide_markdown_view_render(self->md_drawer_view, text);
}

static gboolean on_md_sync_debounced(gpointer user_data) {
  KajoIdeWindow *self = user_data;
  self->md_sync_timer_id = 0;
  ide_window_sync_markdown_views(self);
  return G_SOURCE_REMOVE;
}

void ide_window_schedule_markdown_sync(KajoIdeWindow *self) {
  if (!self) return;
  gboolean split_vis = self->md_split_container &&
                       gtk_widget_get_visible(self->md_split_container);
  gboolean drawer_vis =
      self->drawer_revealer && self->drawer_stack &&
      gtk_revealer_get_reveal_child(GTK_REVEALER(self->drawer_revealer)) &&
      g_strcmp0(gtk_stack_get_visible_child_name(GTK_STACK(self->drawer_stack)),
                "markdown") == 0;
  if (!split_vis && !drawer_vis) return;
  g_clear_handle_id(&self->md_sync_timer_id, g_source_remove);
  self->md_sync_timer_id = g_timeout_add(180, on_md_sync_debounced, self);
}

static void apply_ide_editor_font_css(KajoIdeWindow *self) {
  if (!self) return;
  GdkDisplay *display = gdk_display_get_default();
  if (!self->editor_font_provider) {
    self->editor_font_provider = gtk_css_provider_new();
    if (display) {
      gtk_style_context_add_provider_for_display(
          display,
          GTK_STYLE_PROVIDER(self->editor_font_provider),
          GTK_STYLE_PROVIDER_PRIORITY_USER + 10);
    }
  }
  const char *fam = (self->active_font_family && *self->active_font_family)
      ? self->active_font_family : "Fira Code";
  int px = CLAMP(self->active_font_size_px, 9, 28);
  g_autofree char *css = g_strdup_printf(
      "window.shell-ide-window .ide-source-view,\n"
      "window.shell-ide-window .ide-source-view text {\n"
      "    font-family: \"%s\", \"Fira Code\", \"FiraCode Nerd Font\", monospace;\n"
      "    font-size: %dpx;\n"
      "}\n",
      fam, px);
  gtk_css_provider_load_from_string(self->editor_font_provider, css);
}

void ide_window_apply_config(KajoIdeWindow *self) {
  if (!self) return;
  g_autoptr(KajoIdeCfgRef) cfg = kajo_config_store_acquire_ide(NULL);
  if (!cfg) return;

  g_free(self->active_scheme_id);
  self->active_scheme_id = g_strdup(
      (cfg->color_scheme && *cfg->color_scheme)
          ? cfg->color_scheme
          : "kajo-metro-dark");

  g_free(self->active_font_family);
  self->active_font_family = g_strdup(
      (cfg->font_family && *cfg->font_family)
          ? cfg->font_family
          : "Fira Code");

  self->active_font_size_px = CLAMP(cfg->font_size_px, 9, 28);
  self->config_minimap_enabled = cfg->show_minimap;
  self->config_hot_exit = cfg->hot_exit;
  self->config_draft_autosave_ms = CLAMP(cfg->draft_autosave_ms, 0, 300000);
  if (!self->config_hot_exit || self->config_draft_autosave_ms <= 0) {
    g_clear_handle_id(&self->draft_autosave_timer_id, g_source_remove);
  }

  apply_ide_editor_font_css(self);

  if (self->source_view) {
    gtk_source_view_set_tab_width(
        GTK_SOURCE_VIEW(self->source_view),
        (guint)CLAMP(cfg->tab_width, 2, 8));
    gtk_source_view_set_highlight_current_line(
        GTK_SOURCE_VIEW(self->source_view), cfg->highlight_current_line);
    gtk_text_view_set_wrap_mode(
        GTK_TEXT_VIEW(self->source_view),
        cfg->word_wrap ? GTK_WRAP_WORD_CHAR : GTK_WRAP_NONE);
    gtk_source_view_set_show_right_margin(
        GTK_SOURCE_VIEW(self->source_view), cfg->show_margin_guide);
    gtk_source_view_set_right_margin_position(GTK_SOURCE_VIEW(self->source_view), 100);
    gtk_source_view_set_insert_spaces_instead_of_tabs(
        GTK_SOURCE_VIEW(self->source_view), cfg->insert_spaces);
  }

  if (self->gutter_renderer) {
    int gutter_pt = MAX(8, (self->active_font_size_px - 2) * 3 / 4);
    g_autofree char *font_stack = shell_ide_font_stack(self->active_font_family);
    kajo_ide_gutter_renderer_set_font(self->gutter_renderer, font_stack, gutter_pt);
    kajo_ide_gutter_renderer_set_relative_numbers(
        self->gutter_renderer, cfg->relative_line_numbers);
    gtk_widget_set_visible(GTK_WIDGET(self->gutter_renderer),
                           cfg->show_line_numbers);
  }

  /* Apply user key remappings from ide.toml [keys.<state>] */
  if (self->fsm) {
    ide_fsm_clear_remaps(self->fsm);
    if (cfg->key_remaps) {
      for (guint i = 0; i < cfg->key_remaps->len; i++) {
        const KajoIdeKeyRemap *rm = g_ptr_array_index(cfg->key_remaps, i);
        if (!rm || !rm->state || !rm->key || !rm->action) continue;
        IdeState st = ide_state_from_name(rm->state);
        IdeActionType act = ide_action_type_from_name(rm->action);
        if (st < IDE_STATE_COUNT && rm->key[0] != '\0' && act != IDE_ACTION_NONE) {
          ide_fsm_set_remap(self->fsm, st, rm->key, act);
        }
      }
    }
  }

  if (self->source_map && self->md_split_container &&
      !gtk_widget_get_visible(self->md_split_container)) {
    self->map_pane_state.user_visible = self->config_minimap_enabled;
    gboolean in_compact =
        self->resp_ctrl &&
        (kajo_responsive_get_tier(self->resp_ctrl) <= KAJO_COL_M);
    kajo_responsive_pane_sync(&self->map_pane_state,
                              self->source_map,
                              in_compact || !self->config_minimap_enabled);
  }

  if (self->buffers) {
    for (guint i = 0; i < self->buffers->len; i++) {
      IdeBuffer *b = g_ptr_array_index(self->buffers, i);
      ide_buffer_set_style_scheme(b, self->active_scheme_id);
    }
  }

  if (self->strip_view) {
    ide_strip_view_apply_editor_settings(self->strip_view,
                                         self->active_font_family,
                                         self->active_font_size_px,
                                         CLAMP(cfg->tab_width, 2, 8),
                                         cfg->insert_spaces,
                                         cfg->word_wrap,
                                         cfg->show_margin_guide,
                                         cfg->highlight_current_line,
                                         cfg->show_line_numbers,
                                         cfg->relative_line_numbers,
                                         cfg->strip_magnetic_follow);
    if (!self->initial_config_applied && cfg->start_in_strip_mode) {
      ide_window_set_strip_mode(self, TRUE);
    }
  }
  self->initial_config_applied = TRUE;

  if (self->source_view) gtk_widget_queue_draw(self->source_view);
}

typedef struct {
  int delta_or_zero;
  int out_px;
} IdeZoomCtx;

static void mutate_ide_zoom(KajoIdeCfg *draft, gpointer user_data) {
  IdeZoomCtx *ctx = (IdeZoomCtx *)user_data;
  if (ctx->delta_or_zero == 0) {
    draft->font_size_px = 13;
  } else {
    draft->font_size_px = CLAMP(draft->font_size_px + ctx->delta_or_zero, 10, 24);
  }
  ctx->out_px = draft->font_size_px;
}

static void mutate_ide_rel_lines(KajoIdeCfg *draft, gpointer user_data) {
  gboolean *out_val = (gboolean *)user_data;
  draft->relative_line_numbers = !draft->relative_line_numbers;
  *out_val = draft->relative_line_numbers;
}

void ide_window_toggle_relative_lines(KajoIdeWindow *self) {
  if (!self) return;
  gboolean next_rel = FALSE;
  kajo_config_store_update_ide(NULL, mutate_ide_rel_lines, &next_rel, NULL);
  ide_window_apply_config(self);
  ide_window_show_toast(self, next_rel ? "# Line Numbers: RELATIVE" : "# Line Numbers: ABSOLUTE");
}

void ide_window_on_gutter_bp_toggled(IdeBuffer *buf G_GNUC_UNUSED,
                                     guint      line_1based G_GNUC_UNUSED,
                                     gboolean   enabled G_GNUC_UNUSED,
                                     gpointer   user_data) {
  KajoIdeWindow *self = KAJO_IDE_WINDOW(user_data);
  if (self && self->dap) ide_dap_view_breakpoints_changed(self->dap);
}

void ide_window_on_gutter_cond_bp_requested(IdeBuffer *buf G_GNUC_UNUSED,
                                            guint      line_1based,
                                            gpointer   user_data) {
  ide_window_open_cond_bp_bar(KAJO_IDE_WINDOW(user_data), line_1based);
}

GtkWidget *ide_window_get_active_source_view(KajoIdeWindow *self) {
  if (!self) return NULL;
  if (self->strip_view && ide_strip_view_is_active(self->strip_view)) {
    GtkWidget *d0 = ide_strip_view_get_d0_source_view(self->strip_view);
    if (d0) return d0;
  }
  return self->source_view;
}

void ide_window_set_strip_mode(KajoIdeWindow *self, gboolean enabled) {
  if (!self || !self->strip_view || !self->workspace_stack) return;
  gboolean cur = ide_strip_view_is_active(self->strip_view);
  if (cur == enabled) return;

  ide_strip_view_set_active(self->strip_view, enabled);
  gtk_stack_set_visible_child_name(GTK_STACK(self->workspace_stack),
                                   enabled ? "strip" : "classic");
  if (self->tab_ribbon_box)
    gtk_widget_set_visible(self->tab_ribbon_box, !enabled);
  if (self->btn_hdr_strip) {
    if (enabled)
      gtk_widget_add_css_class(self->btn_hdr_strip, "active");
    else
      gtk_widget_remove_css_class(self->btn_hdr_strip, "active");
  }

  if (enabled) {
    IdeBuffer *buf = ide_window_get_active_buffer(self);
    guint line = 1, col = 1;
    ide_window_get_cursor_line_col(self, &line, &col);
    if (buf) ide_strip_view_bind_buffer(self->strip_view, buf, line, FALSE);
    GtkWidget *d0 = ide_strip_view_get_d0_source_view(self->strip_view);
    if (d0) gtk_widget_grab_focus(d0);
  } else {
    if (self->source_view) gtk_widget_grab_focus(self->source_view);
  }
  ide_window_update_status_bar_and_hud(self);
}

void ide_window_toggle_strip_mode(KajoIdeWindow *self) {
  if (!self || !self->strip_view) return;
  ide_window_set_strip_mode(self, !ide_strip_view_is_active(self->strip_view));
}

static void on_external_buffer_change(IdeBuffer *buf,
                                      gboolean   reloaded_cleanly,
                                      gpointer   user_data);

static IdeBuffer *on_strip_open_buffer(const char *abs_path,
                                       guint       line_1based,
                                       gboolean    focus_buffer,
                                       gpointer    user_data) {
  KajoIdeWindow *self = KAJO_IDE_WINDOW(user_data);
  if (!self || !abs_path || !*abs_path) return NULL;
  for (guint i = 0; i < self->buffers->len; i++) {
    IdeBuffer *b = g_ptr_array_index(self->buffers, i);
    if (g_strcmp0(ide_buffer_get_file_path(b), abs_path) == 0) {
      if (focus_buffer) {
        self->active_buf_idx = i;
        ide_window_bind_active_buffer_to_view(self);
        if (line_1based > 0) ide_window_move_cursor_to_line_col(self, line_1based, 1);
      }
      return b;
    }
  }
  IdeBuffer *nbuf = ide_buffer_new(abs_path);
  if (!ide_buffer_load_from_disk(nbuf, NULL)) {
    ide_buffer_free(nbuf);
    return NULL;
  }
  if (self->active_scheme_id)
    ide_buffer_set_style_scheme(nbuf, self->active_scheme_id);
  ide_buffer_set_external_change_callback(nbuf, on_external_buffer_change, self);
  ide_lsp_manager_notify_open(self->lsp, nbuf);
  g_ptr_array_add(self->buffers, nbuf);
  if (focus_buffer) {
    self->active_buf_idx = self->buffers->len - 1;
    ide_window_bind_active_buffer_to_view(self);
    if (line_1based > 0) ide_window_move_cursor_to_line_col(self, line_1based, 1);
  }
  return nbuf;
}

static GPtrArray *on_strip_get_buffers(gpointer user_data) {
  KajoIdeWindow *self = KAJO_IDE_WINDOW(user_data);
  return self ? self->buffers : NULL;
}

static void on_strip_status(const char *msg, gpointer user_data) {
  ide_window_show_toast(KAJO_IDE_WINDOW(user_data), msg);
}

static void on_strip_exit_mode(gpointer user_data) {
  ide_window_set_strip_mode(KAJO_IDE_WINDOW(user_data), FALSE);
}

void ide_window_zoom_editor_font(KajoIdeWindow *self, int delta_or_zero) {
  if (!self) return;
  IdeZoomCtx ctx = { delta_or_zero, 13 };
  kajo_config_store_update_ide(NULL, mutate_ide_zoom, &ctx, NULL);

  ide_window_apply_config(self);
  g_autofree char *msg = g_strdup_printf("🔍 Editor Font: %dpx", ctx.out_px);
  ide_window_show_toast(self, msg);
}

static void on_ide_config_changed(KajoConfigStore *store G_GNUC_UNUSED,
                                  KajoConfigDomain changed_domains G_GNUC_UNUSED,
                                  gpointer         user_data) {
  ide_window_apply_config(KAJO_IDE_WINDOW(user_data));
}

static gboolean on_leader_timeout_cb(gpointer user_data) {
  KajoIdeWindow *self = user_data;
  self->leader_timer_id = 0;
  if (self->fsm && ide_fsm_expire_leader(self->fsm)) {
    ide_window_update_status_bar_and_hud(self);
  }
  return G_SOURCE_REMOVE;
}

static void on_buffer_mark_set(GtkTextBuffer     *tbuf,
                               const GtkTextIter *location,
                               GtkTextMark       *mark,
                               gpointer           user_data) {
  (void)location;
  KajoIdeWindow *self = user_data;
  if (!self || !tbuf) return;
  if (mark == gtk_text_buffer_get_insert(tbuf) ||
      mark == gtk_text_buffer_get_selection_bound(tbuf)) {
    /* A hover card is tied to the symbol it was requested for; moving the
     * cursor away dismisses it. Completion/rename/code-action survive because
     * their own edits move the cursor. */
    if (self->lsp && ide_fsm_get_state(self->fsm) == IDE_STATE_HOVER)
      ide_lsp_manager_cancel_popover(self->lsp);
    ide_window_update_status_bar_and_hud(self);
  }
}

static void on_buffer_text_changed_for_autosave(GtkTextBuffer *tbuf G_GNUC_UNUSED,
                                                gpointer       user_data) {
  KajoIdeWindow *self = KAJO_IDE_WINDOW(user_data);
  if (!self) return;
  if (self->config_hot_exit && self->config_draft_autosave_ms > 0) {
    ide_window_schedule_draft_autosave(self);
  }
}

static void on_buffer_modified_changed(GtkTextBuffer *tbuf G_GNUC_UNUSED,
                                       gpointer       user_data) {
  KajoIdeWindow *self = KAJO_IDE_WINDOW(user_data);
  if (!self) return;
  ide_window_rebuild_tab_ribbon(self);
  ide_window_update_status_bar_and_hud(self);
}

static void on_buffer_diffs_updated(IdeBuffer *buf, gpointer user_data) {
  KajoIdeWindow *self = KAJO_IDE_WINDOW(user_data);
  if (!self || buf != ide_window_get_active_buffer(self)) return;
  if (self->gutter_renderer)
    gtk_widget_queue_draw(GTK_WIDGET(self->gutter_renderer));
  GtkWidget *av = ide_window_get_active_source_view(self);
  if (av) gtk_widget_queue_draw(av);
}

void ide_window_bind_active_buffer_to_view(KajoIdeWindow *self) {
  IdeBuffer *buf = ide_window_get_active_buffer(self);
  if (!buf) return;

  if (self->active_scheme_id && *self->active_scheme_id)
    ide_buffer_set_style_scheme(buf, self->active_scheme_id);
  ide_buffer_flush_highlight(buf);
  ide_buffer_set_diff_updated_callback(buf, on_buffer_diffs_updated, self);

  GtkSourceBuffer *sbuf = ide_buffer_get_source_buffer(buf);
  g_signal_handlers_disconnect_by_func(
      sbuf, G_CALLBACK(on_buffer_mark_set), self);
  g_signal_handlers_disconnect_by_func(
      sbuf, G_CALLBACK(on_buffer_text_changed_for_autosave), self);
  g_signal_handlers_disconnect_by_func(
      sbuf, G_CALLBACK(on_buffer_modified_changed), self);
  g_signal_connect(
      sbuf, "mark-set", G_CALLBACK(on_buffer_mark_set), self);
  g_signal_connect(
      sbuf, "changed", G_CALLBACK(on_buffer_text_changed_for_autosave), self);
  g_signal_connect(
      sbuf, "modified-changed", G_CALLBACK(on_buffer_modified_changed), self);

  gtk_text_view_set_buffer(GTK_TEXT_VIEW(self->source_view),
                           GTK_TEXT_BUFFER(sbuf));
  kajo_ide_gutter_renderer_set_buffer(self->gutter_renderer, buf);
  ide_lsp_manager_notify_open(self->lsp, buf);

  ide_window_rebuild_tab_ribbon(self);
  ide_window_sync_conflict_bar(self);
  ide_window_refresh_find_bar_matches(self);
  ide_window_sync_markdown_views(self);
  if (self->strip_view && ide_strip_view_is_active(self->strip_view)) {
    guint line = 1, col = 1;
    ide_window_get_cursor_line_col(self, &line, &col);
    ide_strip_view_bind_buffer(self->strip_view, buf, line, FALSE);
  }
  ide_window_update_status_bar_and_hud(self);
  GtkWidget *active_view = ide_window_get_active_source_view(self);
  if (active_view) {
    gtk_widget_grab_focus(active_view);
    gtk_widget_queue_draw(active_view);
  }
}

static gboolean ide_window_has_any_modified_buffer(KajoIdeWindow *self) {
  if (!self || !self->buffers) return FALSE;
  for (guint i = 0; i < self->buffers->len; i++) {
    IdeBuffer *b = g_ptr_array_index(self->buffers, i);
    if (b && ide_buffer_get_modified(b)) return TRUE;
  }
  return FALSE;
}

static gboolean ide_window_has_persistable_session(KajoIdeWindow *self) {
  if (!self || !self->buffers) return FALSE;
  for (guint i = 0; i < self->buffers->len; i++) {
    IdeBuffer *b = g_ptr_array_index(self->buffers, i);
    if (!b) continue;
    if (ide_buffer_get_file_path(b) != NULL || ide_buffer_get_modified(b))
      return TRUE;
  }
  return FALSE;
}

static void get_buffer_cursor_line_col(IdeBuffer *buf, guint *out_line, guint *out_col) {
  if (out_line) *out_line = 1;
  if (out_col) *out_col = 1;
  if (!buf) return;
  GtkTextBuffer *tbuf = GTK_TEXT_BUFFER(ide_buffer_get_source_buffer(buf));
  if (!tbuf) return;
  GtkTextIter iter;
  gtk_text_buffer_get_iter_at_mark(tbuf, &iter, gtk_text_buffer_get_insert(tbuf));
  if (out_line) *out_line = (guint)gtk_text_iter_get_line(&iter) + 1;
  if (out_col) *out_col = (guint)gtk_text_iter_get_line_offset(&iter) + 1;
}

static void set_buffer_cursor_line_col(IdeBuffer *buf, guint line_1based, guint col_1based) {
  if (!buf) return;
  GtkTextBuffer *tbuf = GTK_TEXT_BUFFER(ide_buffer_get_source_buffer(buf));
  if (!tbuf) return;
  GtkTextIter iter;
  int max_line = MAX(0, gtk_text_buffer_get_line_count(tbuf) - 1);
  int line0 = line_1based > 0 ? CLAMP((int)line_1based - 1, 0, max_line) : 0;
  int col0 = col_1based > 0 ? (int)col_1based - 1 : 0;
  gtk_text_buffer_get_iter_at_line_offset(tbuf, &iter, line0, 0);
  if (col0 > 0) {
    GtkTextIter line_end = iter;
    if (!gtk_text_iter_ends_line(&line_end))
      gtk_text_iter_forward_to_line_end(&line_end);
    int max_col = gtk_text_iter_get_line_offset(&line_end);
    gtk_text_iter_set_line_offset(&iter, MIN(col0, max_col));
  }
  gtk_text_buffer_place_cursor(tbuf, &iter);
}

void ide_window_checkpoint_session_now(KajoIdeWindow *self) {
  if (!self || !self->workspace_root || !self->buffers) return;
  if (!ide_window_has_persistable_session(self)) {
    ide_session_clear(self->workspace_root);
    return;
  }

  g_autoptr(GPtrArray) tabs = g_ptr_array_new_with_free_func(ide_session_tab_free);
  for (guint i = 0; i < self->buffers->len; i++) {
    IdeBuffer *b = g_ptr_array_index(self->buffers, i);
    if (!b) continue;
    IdeSessionTab *t = ide_session_tab_new();
    t->id = g_strdup_printf("tab-%u", i);
    const char *fp = ide_buffer_get_file_path(b);
    t->file_path = fp ? g_strdup(fp) : NULL;
    t->title = g_strdup(ide_buffer_get_title(b));
    get_buffer_cursor_line_col(b, &t->line_1based, &t->col_1based);
    t->modified = ide_buffer_get_modified(b);
    if (t->modified) {
      t->draft_text = ide_buffer_get_text(b);
      if (fp) {
        const char *base = ide_buffer_get_disk_baseline(b);
        if (base) t->baseline_sha256 = ide_session_compute_sha256(base);
      }
    }
    g_ptr_array_add(tabs, t);
  }

  ide_session_save(self->workspace_root, tabs, self->active_buf_idx, NULL);
}

static gboolean on_draft_autosave_timer(gpointer user_data) {
  KajoIdeWindow *self = KAJO_IDE_WINDOW(user_data);
  self->draft_autosave_timer_id = 0;
  if (self->config_hot_exit) {
    ide_window_checkpoint_session_now(self);
  }
  return G_SOURCE_REMOVE;
}

void ide_window_schedule_draft_autosave(KajoIdeWindow *self) {
  if (!self || !self->config_hot_exit || self->config_draft_autosave_ms <= 0)
    return;
  g_clear_handle_id(&self->draft_autosave_timer_id, g_source_remove);
  self->draft_autosave_timer_id = g_timeout_add(
      (guint)self->config_draft_autosave_ms, on_draft_autosave_timer, self);
}

void ide_window_on_buffers_saved_or_cleaned(KajoIdeWindow *self) {
  if (!self) return;
  if (!ide_window_has_any_modified_buffer(self)) {
    ide_window_hide_recovery_bar(self);
    if (self->config_hot_exit && ide_window_has_persistable_session(self)) {
      ide_window_checkpoint_session_now(self);
    } else {
      ide_session_clear(self->workspace_root);
    }
  } else if (self->config_hot_exit) {
    ide_window_checkpoint_session_now(self);
  }
}

void ide_window_force_close_buffer_at(KajoIdeWindow *self, guint idx) {
  if (!self || !self->buffers) return;
  if (self->buffers->len <= 1) {
    IdeBuffer *only = g_ptr_array_index(self->buffers, 0);
    if (ide_buffer_get_file_path(only) != NULL ||
        ide_buffer_get_modified(only)) {
      GtkSourceBuffer *old_sb = ide_buffer_get_source_buffer(only);
      if (old_sb)
        g_signal_handlers_disconnect_by_data(old_sb, self);
      IdeBuffer *fresh = ide_buffer_new(NULL);
      if (self->active_scheme_id)
        ide_buffer_set_style_scheme(fresh, self->active_scheme_id);
      if (self->strip_view) ide_strip_view_notify_buffer_closed(self->strip_view, only);
      g_ptr_array_remove_index(self->buffers, 0);
      g_ptr_array_add(self->buffers, fresh);
      self->active_buf_idx = 0;
      ide_window_bind_active_buffer_to_view(self);
      ide_window_on_buffers_saved_or_cleaned(self);
    }
    return;
  }
  if (idx < self->buffers->len) {
    IdeBuffer *closing = g_ptr_array_index(self->buffers, idx);
    GtkSourceBuffer *old_sb = closing ? ide_buffer_get_source_buffer(closing) : NULL;
    if (old_sb)
      g_signal_handlers_disconnect_by_data(old_sb, self);
    if (self->strip_view) ide_strip_view_notify_buffer_closed(self->strip_view, closing);
    g_ptr_array_remove_index(self->buffers, idx);
    if (self->active_buf_idx >= self->buffers->len)
      self->active_buf_idx = self->buffers->len - 1;
    else if (idx < self->active_buf_idx && self->active_buf_idx > 0)
      self->active_buf_idx--;
    ide_window_bind_active_buffer_to_view(self);
    ide_window_on_buffers_saved_or_cleaned(self);
  }
}

void ide_window_close_buffer_at(KajoIdeWindow *self, guint idx) {
  if (!self || !self->buffers || idx >= self->buffers->len) return;
  IdeBuffer *target = g_ptr_array_index(self->buffers, idx);
  if (target && ide_buffer_get_modified(target)) {
    ide_window_show_confirm_single(self, idx);
    return;
  }
  ide_window_force_close_buffer_at(self, idx);
}

typedef struct {
  GWeakRef              win_ref;
  IdeBuffer            *buf;
  IdeSaveAsContinuation cont;
  guint                 target_idx;
} SaveAsAsyncCtx;

static void save_as_async_ctx_free(SaveAsAsyncCtx *ctx) {
  if (!ctx) return;
  g_weak_ref_clear(&ctx->win_ref);
  g_free(ctx);
}

static gboolean find_buffer_index(KajoIdeWindow *self, IdeBuffer *buf, guint *out_idx) {
  if (!self || !self->buffers || !buf) return FALSE;
  for (guint i = 0; i < self->buffers->len; i++) {
    if (g_ptr_array_index(self->buffers, i) == buf) {
      if (out_idx) *out_idx = i;
      return TRUE;
    }
  }
  return FALSE;
}

static void continue_save_all_unnamed_or_finish(KajoIdeWindow        *self,
                                                IdeSaveAsContinuation cont) {
  if (!self || !self->buffers) return;
  for (guint i = 0; i < self->buffers->len; i++) {
    IdeBuffer *b = g_ptr_array_index(self->buffers, i);
    if (b && ide_buffer_get_modified(b) && ide_buffer_get_file_path(b) == NULL) {
      self->active_buf_idx = i;
      ide_window_bind_active_buffer_to_view(self);
      ide_window_save_buffer_as_async(self, b, cont, i);
      return;
    }
  }

  /* All dirty buffers have now been saved cleanly. */
  ide_tree_refresh(self->tree);
  ide_window_sync_conflict_bar(self);
  ide_window_rebuild_tab_ribbon(self);
  ide_window_on_buffers_saved_or_cleaned(self);

  if (cont == IDE_SAVE_AS_CONT_SAVE_ALL_AND_CLOSE_WINDOW) {
    ide_session_clear(self->workspace_root);
    self->allow_close_now = TRUE;
    gtk_window_close(GTK_WINDOW(self));
  } else if (cont == IDE_SAVE_AS_CONT_SAVE_ALL_AND_CLEAR_RECOVERY) {
    ide_window_hide_recovery_bar(self);
    ide_window_show_toast(self, "✓ Saved all recovered drafts");
  } else {
    ide_window_show_toast(self, "✓ Saved all open buffers");
  }
}

static void on_file_dialog_save_done(GObject      *source,
                                     GAsyncResult *res,
                                     gpointer      user_data) {
  SaveAsAsyncCtx *ctx = user_data;
  g_autoptr(KajoIdeWindow) self = g_weak_ref_get(&ctx->win_ref);
  g_autoptr(GError) err = NULL;
  g_autoptr(GFile) file =
      gtk_file_dialog_save_finish(GTK_FILE_DIALOG(source), res, &err);

  if (!self) {
    save_as_async_ctx_free(ctx);
    return;
  }

  if (!file) {
    if (err && !g_error_matches(err, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED) &&
        !g_error_matches(err, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_CANCELLED)) {
      g_autofree char *msg = g_strdup_printf("✖ Save failed: %s", err->message);
      ide_window_show_toast(self, msg);
    } else {
      ide_window_show_toast(self, "Save cancelled");
    }
    save_as_async_ctx_free(ctx);
    return;
  }

  guint cur_idx = 0;
  if (!find_buffer_index(self, ctx->buf, &cur_idx)) {
    save_as_async_ctx_free(ctx);
    return;
  }

  g_autofree char *path = g_file_get_path(file);
  if (!path || !*path) {
    ide_window_show_toast(self, "✖ Save As requires a local file path");
    save_as_async_ctx_free(ctx);
    return;
  }

  g_autoptr(GError) save_err = NULL;
  if (!ide_buffer_save_as(ctx->buf, path, &save_err)) {
    g_autofree char *msg = g_strdup_printf(
        "✖ Failed to save: %s", save_err ? save_err->message : "unknown error");
    ide_window_show_toast(self, msg);
    save_as_async_ctx_free(ctx);
    return;
  }

  ide_lsp_manager_notify_open(self->lsp, ctx->buf);
  ide_lsp_manager_notify_save(self->lsp, ctx->buf);
  if (self->strip_view) ide_strip_view_notify_buffer_saved(self->strip_view, ctx->buf);
  ide_tree_refresh(self->tree);
  ide_window_sync_conflict_bar(self);
  ide_window_rebuild_tab_ribbon(self);
  ide_window_update_status_bar_and_hud(self);

  IdeSaveAsContinuation cont = ctx->cont;
  save_as_async_ctx_free(ctx);

  if (cont == IDE_SAVE_AS_CONT_CLOSE_BUFFER) {
    ide_window_force_close_buffer_at(self, cur_idx);
    ide_window_show_toast(self, "✓ Saved and closed buffer");
  } else if (cont == IDE_SAVE_AS_CONT_SAVE_ALL ||
             cont == IDE_SAVE_AS_CONT_SAVE_ALL_AND_CLOSE_WINDOW ||
             cont == IDE_SAVE_AS_CONT_SAVE_ALL_AND_CLEAR_RECOVERY) {
    continue_save_all_unnamed_or_finish(self, cont);
  } else {
    ide_window_on_buffers_saved_or_cleaned(self);
    ide_window_show_toast(self, "✓ Saved file atomically");
  }
}

void ide_window_save_buffer_as_async(KajoIdeWindow        *self,
                                     IdeBuffer            *buf,
                                     IdeSaveAsContinuation cont,
                                     guint                 target_idx) {
  if (!self || !buf) return;
  g_autoptr(GtkFileDialog) dlg = gtk_file_dialog_new();
  gtk_file_dialog_set_title(dlg, "Save Buffer As");
  gtk_file_dialog_set_initial_name(dlg, "untitled.txt");
  if (self->workspace_root && g_file_test(self->workspace_root, G_FILE_TEST_IS_DIR)) {
    g_autoptr(GFile) init_dir = g_file_new_for_path(self->workspace_root);
    gtk_file_dialog_set_initial_folder(dlg, init_dir);
  }

  SaveAsAsyncCtx *ctx = g_new0(SaveAsAsyncCtx, 1);
  g_weak_ref_init(&ctx->win_ref, self);
  ctx->buf = buf;
  ctx->cont = cont;
  ctx->target_idx = target_idx;

  gtk_file_dialog_save(dlg, GTK_WINDOW(self), NULL, on_file_dialog_save_done, ctx);
}

void ide_window_save_all_buffers(KajoIdeWindow *self, gboolean close_after) {
  if (!self || !self->buffers) return;
  for (guint i = 0; i < self->buffers->len; i++) {
    IdeBuffer *b = g_ptr_array_index(self->buffers, i);
    if (!b || !ide_buffer_get_modified(b)) continue;
    if (ide_buffer_get_file_path(b) != NULL) {
      g_autoptr(GError) err = NULL;
      if (ide_buffer_save(b, &err)) {
        ide_lsp_manager_notify_save(self->lsp, b);
        if (self->strip_view) ide_strip_view_notify_buffer_saved(self->strip_view, b);
      } else {
        g_autofree char *msg = g_strdup_printf(
            "✖ Failed to save %s: %s",
            ide_buffer_get_title(b),
            err ? err->message : "unknown error");
        ide_window_show_toast(self, msg);
        return;
      }
    }
  }

  IdeSaveAsContinuation cont = close_after
      ? IDE_SAVE_AS_CONT_SAVE_ALL_AND_CLOSE_WINDOW
      : IDE_SAVE_AS_CONT_SAVE_ALL;
  continue_save_all_unnamed_or_finish(self, cont);
}

void ide_window_recovery_save_all(KajoIdeWindow *self) {
  if (!self || !self->buffers) return;
  for (guint i = 0; i < self->buffers->len; i++) {
    IdeBuffer *b = g_ptr_array_index(self->buffers, i);
    if (!b || !ide_buffer_get_modified(b)) continue;
    if (ide_buffer_get_file_path(b) != NULL) {
      g_autoptr(GError) err = NULL;
      if (ide_buffer_save(b, &err)) {
        ide_lsp_manager_notify_save(self->lsp, b);
        if (self->strip_view) ide_strip_view_notify_buffer_saved(self->strip_view, b);
      } else {
        g_autofree char *msg = g_strdup_printf(
            "✖ Failed to save %s: %s",
            ide_buffer_get_title(b),
            err ? err->message : "unknown error");
        ide_window_show_toast(self, msg);
        return;
      }
    }
  }
  continue_save_all_unnamed_or_finish(self, IDE_SAVE_AS_CONT_SAVE_ALL_AND_CLEAR_RECOVERY);
}

void ide_window_recovery_review_next(KajoIdeWindow *self) {
  if (!self || !self->buffers || self->buffers->len == 0) return;
  guint len = self->buffers->len;
  for (guint offset = 1; offset <= len; offset++) {
    guint idx = (self->active_buf_idx + offset) % len;
    IdeBuffer *b = g_ptr_array_index(self->buffers, idx);
    if (b && ide_buffer_get_modified(b)) {
      self->active_buf_idx = idx;
      ide_window_bind_active_buffer_to_view(self);
      g_autofree char *msg = g_strdup_printf("Reviewing draft: %s", ide_buffer_get_title(b));
      ide_window_show_toast(self, msg);
      return;
    }
  }
  ide_window_hide_recovery_bar(self);
}

void ide_window_recovery_discard_drafts(KajoIdeWindow *self) {
  if (!self || !self->buffers) return;
  for (int i = (int)self->buffers->len - 1; i >= 0; i--) {
    IdeBuffer *b = g_ptr_array_index(self->buffers, (guint)i);
    if (!b || !ide_buffer_get_modified(b)) continue;
    if (ide_buffer_get_file_path(b) != NULL && ide_buffer_load_from_disk(b, NULL)) {
      ide_buffer_clear_collision(b);
      ide_buffer_set_modified(b, FALSE);
    } else {
      ide_window_force_close_buffer_at(self, (guint)i);
    }
  }
  ide_session_clear(self->workspace_root);
  ide_window_hide_recovery_bar(self);
  ide_window_sync_conflict_bar(self);
  ide_window_rebuild_tab_ribbon(self);
  ide_window_update_status_bar_and_hud(self);
  ide_window_show_toast(self, "✕ Discarded recovered drafts");
}

void ide_window_confirm_action_save(KajoIdeWindow *self) {
  if (!self) return;
  gboolean is_win = self->confirm_is_window_close;
  guint idx = self->confirm_target_buf_idx;
  ide_window_hide_confirm_overlay(self);

  if (is_win) {
    ide_window_save_all_buffers(self, TRUE);
    return;
  }

  if (!self->buffers || idx >= self->buffers->len) return;
  IdeBuffer *buf = g_ptr_array_index(self->buffers, idx);
  if (!buf) return;

  if (ide_buffer_get_file_path(buf) == NULL) {
    ide_window_save_buffer_as_async(self, buf, IDE_SAVE_AS_CONT_CLOSE_BUFFER, idx);
    return;
  }

  g_autoptr(GError) err = NULL;
  if (ide_buffer_save(buf, &err)) {
    ide_lsp_manager_notify_save(self->lsp, buf);
    if (self->strip_view) ide_strip_view_notify_buffer_saved(self->strip_view, buf);
    ide_tree_refresh(self->tree);
    ide_window_force_close_buffer_at(self, idx);
    ide_window_show_toast(self, "✓ Saved and closed buffer");
  } else {
    g_autofree char *msg = g_strdup_printf(
        "✖ Failed to save: %s", err ? err->message : "unknown error");
    ide_window_show_toast(self, msg);
  }
}

void ide_window_confirm_action_discard(KajoIdeWindow *self) {
  if (!self) return;
  gboolean is_win = self->confirm_is_window_close;
  guint idx = self->confirm_target_buf_idx;
  ide_window_hide_confirm_overlay(self);

  if (is_win) {
    ide_session_clear(self->workspace_root);
    self->allow_close_now = TRUE;
    gtk_window_close(GTK_WINDOW(self));
  } else {
    ide_window_force_close_buffer_at(self, idx);
  }
}

void ide_window_confirm_action_cancel(KajoIdeWindow *self) {
  ide_window_hide_confirm_overlay(self);
}

void ide_window_move_cursor_to_line_col(KajoIdeWindow *self,
                                        guint          line_1based,
                                        guint          col_1based) {
  IdeBuffer *buf = ide_window_get_active_buffer(self);
  if (!buf) return;
  GtkTextBuffer *tbuf = GTK_TEXT_BUFFER(ide_buffer_get_source_buffer(buf));
  GtkTextIter iter;
  int max_line = MAX(0, gtk_text_buffer_get_line_count(tbuf) - 1);
  int line0 = line_1based > 0 ? CLAMP((int)line_1based - 1, 0, max_line) : 0;
  int col0 = col_1based > 0 ? (int)col_1based - 1 : 0;
  gtk_text_buffer_get_iter_at_line_offset(tbuf, &iter, line0, 0);
  if (col0 > 0) {
    GtkTextIter line_end = iter;
    if (!gtk_text_iter_ends_line(&line_end))
      gtk_text_iter_forward_to_line_end(&line_end);
    int max_col = gtk_text_iter_get_line_offset(&line_end);
    gtk_text_iter_set_line_offset(&iter, MIN(col0, max_col));
  }
  gtk_text_buffer_place_cursor(tbuf, &iter);
  gtk_text_view_scroll_to_iter(GTK_TEXT_VIEW(self->source_view),
                               &iter,
                               0.15,
                               FALSE,
                               0.0,
                               0.5);
  ide_window_update_status_bar_and_hud(self);
}

static void on_external_buffer_change(IdeBuffer *buf,
                                      gboolean   reloaded_cleanly,
                                      gpointer   user_data) {
  KajoIdeWindow *self = user_data;
  if (reloaded_cleanly) {
    g_autofree char *msg =
        g_strdup_printf("↻ Hot-reloaded %s from disk", ide_buffer_get_title(buf));
    ide_window_show_toast(self, msg);
  } else {
    g_autofree char *msg = g_strdup_printf(
        "⚠ Disk conflict on %s (unsaved edits preserved)",
        ide_buffer_get_title(buf));
    ide_window_show_toast(self, msg);
  }
  ide_window_rebuild_tab_ribbon(self);
  ide_window_sync_conflict_bar(self);
  if (buf == ide_window_get_active_buffer(self)) {
    ide_window_sync_markdown_views(self);
  }
  ide_window_update_status_bar_and_hud(self);
}

void kajo_ide_window_open_path(KajoIdeWindow *self,
                               const char    *path,
                               guint          line_1based,
                               guint          col_1based) {
  if (!self || !path || !*path) return;

  ide_window_record_jumplist_here(self);

  /* Check if already open */
  for (guint i = 0; i < self->buffers->len; i++) {
    IdeBuffer *existing = g_ptr_array_index(self->buffers, i);
    if (g_strcmp0(ide_buffer_get_file_path(existing), path) == 0) {
      self->active_buf_idx = i;
      ide_window_bind_active_buffer_to_view(self);
      ide_window_move_cursor_to_line_col(self, line_1based, col_1based);
      return;
    }
  }

  IdeBuffer *nbuf = ide_buffer_new(path);
  ide_buffer_load_from_disk(nbuf, NULL);
  ide_buffer_set_external_change_callback(nbuf, on_external_buffer_change, self);

  /* Replace initial empty [No Name] buffer if unmodified */
  if (self->buffers->len == 1) {
    IdeBuffer *first = g_ptr_array_index(self->buffers, 0);
    if (ide_buffer_get_file_path(first) == NULL &&
        !ide_buffer_get_modified(first)) {
      if (self->strip_view) ide_strip_view_notify_buffer_closed(self->strip_view, first);
      g_ptr_array_remove_index(self->buffers, 0);
    }
  }

  g_ptr_array_add(self->buffers, nbuf);
  self->active_buf_idx = self->buffers->len - 1;
  ide_window_bind_active_buffer_to_view(self);
  ide_window_move_cursor_to_line_col(self, line_1based, col_1based);
}

static GPtrArray *on_dap_breakpoints(gpointer user_data);
static void on_dap_frame(const char *path, guint line_1based, gpointer user_data);

static void ide_window_set_workspace_root(KajoIdeWindow *self,
                                          const char    *path) {
  if (!self || !path || !*path) return;
  char *copy = g_strdup(path);
  g_free(self->workspace_root);
  self->workspace_root = copy;
  if (self->tree) ide_tree_set_workspace_root(self->tree, self->workspace_root);
  if (self->search_drawer)
    ide_search_drawer_set_workspace_root(self->search_drawer, self->workspace_root);
  if (self->lsp)
    ide_lsp_manager_set_workspace_root(self->lsp, self->workspace_root);
  if (self->picker)
    ide_picker_set_workspace_root(self->picker, self->workspace_root);
  if (self->dap)
    ide_dap_view_set_context(self->dap, self->workspace_root,
                             on_dap_breakpoints, on_dap_frame, NULL, self);
  if (self->strip_view)
    ide_strip_view_set_workspace_root(self->strip_view, self->workspace_root);
  ide_window_update_status_bar_and_hud(self);
}

static void apply_restored_draft_to_buffer(IdeBuffer           *buf,
                                           const IdeSessionTab *draft,
                                           gboolean             disk_loaded) {
  if (!buf || !draft || !draft->modified || draft->draft_text == NULL) return;
  if (draft->file_path != NULL) {
    if (!disk_loaded) {
      ide_buffer_set_collision(buf, TRUE);
    } else if (draft->baseline_sha256 && *draft->baseline_sha256) {
      const char *cur_base = ide_buffer_get_disk_baseline(buf);
      g_autofree char *cur_sha = ide_session_compute_sha256(cur_base);
      if (g_strcmp0(cur_sha, draft->baseline_sha256) != 0) {
        ide_buffer_set_collision(buf, TRUE);
      }
    }
  }
  ide_buffer_set_text(buf, draft->draft_text);
  ide_buffer_set_modified(buf, TRUE);
  set_buffer_cursor_line_col(buf, draft->line_1based, draft->col_1based);
}

static void ide_window_restore_session(KajoIdeWindow *self) {
  if (!self || !self->config_hot_exit || !self->workspace_root) return;
  IdeSessionState *state = ide_session_load(self->workspace_root, NULL);
  if (!state || !state->tabs || state->tabs->len == 0) {
    ide_session_state_free(state);
    return;
  }

  for (guint i = 0; i < self->buffers->len; i++) {
    IdeBuffer *old_b = g_ptr_array_index(self->buffers, i);
    if (!old_b) continue;
    ide_buffer_set_diff_updated_callback(old_b, NULL, NULL);
    ide_buffer_set_external_change_callback(old_b, NULL, NULL);
    GtkSourceBuffer *old_sb = ide_buffer_get_source_buffer(old_b);
    if (old_sb) g_signal_handlers_disconnect_by_data(old_sb, self);
  }
  g_ptr_array_set_size(self->buffers, 0);
  guint restored_drafts = 0;
  g_autoptr(GString) draft_names = g_string_new("");

  for (guint i = 0; i < state->tabs->len; i++) {
    IdeSessionTab *t = g_ptr_array_index(state->tabs, i);
    if (!t) continue;
    /* Skip non-existent clean files that have no draft */
    if (t->file_path && !t->modified && !g_file_test(t->file_path, G_FILE_TEST_IS_REGULAR)) {
      continue;
    }

    IdeBuffer *nbuf = ide_buffer_new(t->file_path);
    gboolean loaded = FALSE;
    if (t->file_path) {
      loaded = ide_buffer_load_from_disk(nbuf, NULL);
    }
    if (self->active_scheme_id)
      ide_buffer_set_style_scheme(nbuf, self->active_scheme_id);
    ide_buffer_set_external_change_callback(nbuf, on_external_buffer_change, self);

    if (t->modified && t->draft_text != NULL) {
      apply_restored_draft_to_buffer(nbuf, t, loaded);
      if (draft_names->len > 0) g_string_append(draft_names, ", ");
      g_string_append(draft_names, ide_buffer_get_title(nbuf));
      restored_drafts++;
    } else {
      set_buffer_cursor_line_col(nbuf, t->line_1based, t->col_1based);
    }

    g_ptr_array_add(self->buffers, nbuf);
  }

  if (self->buffers->len == 0) {
    IdeBuffer *init_buf = ide_buffer_new(NULL);
    if (self->active_scheme_id)
      ide_buffer_set_style_scheme(init_buf, self->active_scheme_id);
    g_ptr_array_add(self->buffers, init_buf);
    self->active_buf_idx = 0;
  } else {
    self->active_buf_idx = MIN(state->active_index, self->buffers->len - 1);
  }

  ide_window_bind_active_buffer_to_view(self);
  IdeBuffer *active = ide_window_get_active_buffer(self);
  if (active) {
    guint ln = 1, col = 1;
    get_buffer_cursor_line_col(active, &ln, &col);
    ide_window_move_cursor_to_line_col(self, ln, col);
  }

  if (restored_drafts > 0) {
    ide_window_show_recovery_bar(self, restored_drafts, draft_names->str);
  }

  ide_session_state_free(state);
}

void kajo_ide_window_open_files(KajoIdeWindow *self,
                                GFile        **files,
                                int            n_files) {
  if (!self || !files || n_files <= 0) return;
  guint matched_drafts = 0;
  g_autoptr(GString) draft_names = g_string_new("");

  for (int i = 0; i < n_files; i++) {
    g_autofree char *path = g_file_get_path(files[i]);
    if (!path) continue;
    if (g_file_test(path, G_FILE_TEST_IS_DIR)) {
      ide_window_set_workspace_root(self, path);
    } else {
      kajo_ide_window_open_path(self, path, 1, 1);
      if (self->config_hot_exit) {
        IdeSessionTab *draft =
            ide_session_find_draft_for_file(self->workspace_root, path);
        if (draft) {
          IdeBuffer *abuf = ide_window_get_active_buffer(self);
          if (abuf && g_strcmp0(ide_buffer_get_file_path(abuf), path) == 0) {
            gboolean exists = g_file_test(path, G_FILE_TEST_IS_REGULAR);
            apply_restored_draft_to_buffer(abuf, draft, exists);
            ide_window_move_cursor_to_line_col(self, draft->line_1based, draft->col_1based);
            ide_window_sync_conflict_bar(self);
            ide_window_rebuild_tab_ribbon(self);
            ide_window_update_status_bar_and_hud(self);
            if (draft_names->len > 0) g_string_append(draft_names, ", ");
            g_string_append(draft_names, ide_buffer_get_title(abuf));
            matched_drafts++;
          }
          ide_session_tab_free(draft);
        }
      }
    }
  }

  if (matched_drafts > 0) {
    ide_window_show_recovery_bar(self, matched_drafts, draft_names->str);
  }
}

/* ─── Key Translation & Capture-Phase FSM Dispatcher ─── */

static char *translate_gdk_key_to_fsm(guint keyval, GdkModifierType state) {
  return ide_editor_translate_gdk_key(keyval, state);
}

static gboolean on_window_key_pressed(GtkEventControllerKey *controller,
                                      guint                  keyval,
                                      guint                  keycode,
                                      GdkModifierType        state,
                                      gpointer               user_data) {
  (void)controller;
  (void)keycode;
  KajoIdeWindow *self = user_data;

  /* Keyboard-first handling when the close-guard confirmation overlay is open */
  if (self->confirm_overlay && gtk_widget_get_visible(self->confirm_overlay)) {
    if (keyval == GDK_KEY_Return || keyval == GDK_KEY_KP_Enter ||
        keyval == GDK_KEY_s || keyval == GDK_KEY_S) {
      ide_window_confirm_action_save(self);
      return TRUE;
    }
    if (keyval == GDK_KEY_d || keyval == GDK_KEY_D) {
      ide_window_confirm_action_discard(self);
      return TRUE;
    }
    if (keyval == GDK_KEY_Escape || keyval == GDK_KEY_c || keyval == GDK_KEY_C) {
      ide_window_confirm_action_cancel(self);
      return TRUE;
    }
    return TRUE;
  }

  /* Global Suite Chrome Shortcuts (Ctrl+Q / Ctrl+, / Ctrl+B / Ctrl+F) */
  if ((state & (GDK_CONTROL_MASK | GDK_ALT_MASK)) == GDK_CONTROL_MASK) {
    gboolean shift = (state & GDK_SHIFT_MASK) != 0;
    if (!shift && (keyval == GDK_KEY_q || keyval == GDK_KEY_Q)) {
      gtk_window_close(GTK_WINDOW(self));
      return TRUE;
    }
    if (!shift && keyval == GDK_KEY_comma) {
      kajo_chrome_open_settings("ide");
      return TRUE;
    }
    if (!shift && (keyval == GDK_KEY_b || keyval == GDK_KEY_B)) {
      IdeAction act = { .type = IDE_ACTION_TOGGLE_FILE_TREE };
      ide_window_dispatch_action(self, &act);
      return TRUE;
    }
    if (keyval == GDK_KEY_f || keyval == GDK_KEY_F) {
      if (shift) {
        ide_fsm_set_state(self->fsm, IDE_STATE_PICKER);
        ide_picker_open_grep(self->picker, self->workspace_root);
        ide_window_update_status_bar_and_hud(self);
      } else {
        ide_window_open_find_bar(self);
      }
      return TRUE;
    }
  }

  /* Live Editor Font Zoom (Ctrl++ / Ctrl+=, Ctrl+-, Ctrl+0) */
  if ((state & GDK_CONTROL_MASK) != 0) {
    if (keyval == GDK_KEY_plus || keyval == GDK_KEY_equal ||
        keyval == GDK_KEY_KP_Add) {
      ide_window_zoom_editor_font(self, +1);
      return TRUE;
    }
    if (keyval == GDK_KEY_minus || keyval == GDK_KEY_KP_Subtract) {
      ide_window_zoom_editor_font(self, -1);
      return TRUE;
    }
    if (keyval == GDK_KEY_0 || keyval == GDK_KEY_KP_0) {
      ide_window_zoom_editor_font(self, 0);
      return TRUE;
    }
  }

  /* F1 toggles Help Viewer & Command Palette from any mode */
  if (keyval == GDK_KEY_F1 &&
      (state & (GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SHIFT_MASK)) == 0) {
    IdeAction act = { .type = IDE_ACTION_HELP_TOGGLE };
    ide_window_dispatch_action(self, &act);
    return TRUE;
  }

  /* Allow DAP REPL, DAP Watch, and Conditional Breakpoint GtkEntries to receive
   * direct text input & Enter activation without being intercepted by the FSM. */
  GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(self));
  GtkWidget *repl_entry = self->dap ? ide_dap_view_get_repl_entry(self->dap) : NULL;
  GtkWidget *watch_entry = self->dap ? ide_dap_view_get_watch_entry(self->dap) : NULL;
  GtkWidget *strip_filter = self->strip_view ? ide_strip_view_get_filter_entry(self->strip_view) : NULL;
  GtkWidget *strip_ov = self->strip_view ? ide_strip_view_get_overview_entry(self->strip_view) : NULL;
  gboolean in_cond_bp = (focus && self->cond_bp_entry &&
                         (focus == self->cond_bp_entry ||
                          gtk_widget_is_ancestor(focus, self->cond_bp_entry)));
  gboolean in_find_entry = (focus && self->find_entry &&
                            (focus == self->find_entry ||
                             gtk_widget_is_ancestor(focus, self->find_entry)));
  gboolean in_strip_entry = (focus &&
                             ((strip_filter &&
                               (focus == strip_filter || gtk_widget_is_ancestor(focus, strip_filter))) ||
                              (strip_ov &&
                               (focus == strip_ov || gtk_widget_is_ancestor(focus, strip_ov)))));
  gboolean in_dap_entry = (focus &&
                           ((repl_entry &&
                             (focus == repl_entry || gtk_widget_is_ancestor(focus, repl_entry))) ||
                            (watch_entry &&
                             (focus == watch_entry || gtk_widget_is_ancestor(focus, watch_entry)))));
  if (in_find_entry) {
    if (keyval == GDK_KEY_Escape) {
      ide_window_close_find_bar(self);
      return TRUE;
    }
    if (keyval == GDK_KEY_Return || keyval == GDK_KEY_KP_Enter) {
      ide_window_find_step(self, (state & GDK_SHIFT_MASK) == 0, FALSE);
      return TRUE;
    }
    return FALSE;
  }
  if (in_cond_bp) {
    if (keyval == GDK_KEY_Escape) {
      ide_window_close_cond_bp_bar(self);
      return TRUE;
    }
    return FALSE;
  }
  if (in_strip_entry) {
    if (keyval == GDK_KEY_Escape) {
      if (strip_ov && (focus == strip_ov || gtk_widget_is_ancestor(focus, strip_ov)) &&
          ide_strip_view_is_overview(self->strip_view)) {
        ide_strip_view_toggle_overview(self->strip_view);
      }
      GtkWidget *av = ide_window_get_active_source_view(self);
      if (av) gtk_widget_grab_focus(av);
      return TRUE;
    }
    return FALSE;
  }
  if (in_dap_entry) {
    if (keyval == GDK_KEY_Escape) {
      ide_fsm_set_state(self->fsm, IDE_STATE_NORMAL);
      GtkWidget *av = ide_window_get_active_source_view(self);
      if (av) gtk_widget_grab_focus(av);
      ide_window_update_status_bar_and_hud(self);
      return TRUE;
    }
    return FALSE;
  }

  /* In Code Strip Overview, Escape closes Overview cleanly */
  if (self->strip_view && ide_strip_view_is_active(self->strip_view) &&
      ide_strip_view_is_overview(self->strip_view) && keyval == GDK_KEY_Escape) {
    ide_strip_view_toggle_overview(self->strip_view);
    GtkWidget *av = ide_window_get_active_source_view(self);
    if (av) gtk_widget_grab_focus(av);
    return TRUE;
  }

  /* In Code Strip mode, Alt+Left surfaces back -1 depth via Ancestor Spine */
  if (self->strip_view && ide_strip_view_is_active(self->strip_view) &&
      (state & GDK_ALT_MASK) != 0 && keyval == GDK_KEY_Left) {
    ide_strip_view_surface_one(self->strip_view);
    return TRUE;
  }

  /* In HELP mode, 'q' only closes Help when the search query is empty;
   * if the user has already typed a filter query, 'q' appends to the filter. */
  if (ide_fsm_get_state(self->fsm) == IDE_STATE_HELP &&
      ide_picker_has_query(self->picker) &&
      (keyval == GDK_KEY_q || keyval == GDK_KEY_Q) &&
      (state & (GDK_CONTROL_MASK | GDK_ALT_MASK)) == 0) {
    ide_picker_append_input(self->picker, keyval == GDK_KEY_Q ? "Q" : "q");
    ide_window_update_status_bar_and_hud(self);
    return TRUE;
  }

  g_autofree char *key_str = translate_gdk_key_to_fsm(keyval, state);
  if (!key_str) return FALSE;

  IdeAction act = ide_fsm_handle_key(self->fsm, key_str);
  g_clear_handle_id(&self->leader_timer_id, g_source_remove);
  if (ide_fsm_get_state(self->fsm) == IDE_STATE_LEADER) {
    self->leader_timer_id = g_timeout_add(
        ide_fsm_get_leader_timeout_ms(self->fsm), on_leader_timeout_cb, self);
  }
  ide_window_dispatch_action(self, &act);
  return TRUE;
}

/* ─── Subsystem Callbacks ─── */

static void on_tree_open_file(const char *abs_path, gpointer user_data) {
  KajoIdeWindow *self = user_data;
  kajo_ide_window_open_path(self, abs_path, 1, 1);
  ide_fsm_set_state(self->fsm, IDE_STATE_NORMAL);
  ide_window_update_status_bar_and_hud(self);
}

static void on_picker_open_file(const char *abs_path,
                                guint       line_1based,
                                guint       col_1based,
                                gpointer    user_data) {
  KajoIdeWindow *self = user_data;
  kajo_ide_window_open_path(self, abs_path, line_1based, col_1based);
  ide_fsm_set_state(self->fsm, IDE_STATE_NORMAL);
  ide_window_update_status_bar_and_hud(self);
}

static void on_picker_command(IdeActionType action, gpointer user_data) {
  KajoIdeWindow *self = user_data;
  if (action == IDE_ACTION_PICKER_OPEN_FILES ||
      action == IDE_ACTION_PICKER_OPEN_BUFFERS ||
      action == IDE_ACTION_PICKER_OPEN_GREP) {
    ide_fsm_set_state(self->fsm, IDE_STATE_PICKER);
  } else if (action == IDE_ACTION_SEARCH_OPEN) {
    ide_fsm_set_state(self->fsm, IDE_STATE_SEARCH);
  } else if (action == IDE_ACTION_REPLACE_OPEN ||
             action == IDE_ACTION_PROJECT_REPLACE_OPEN) {
    ide_fsm_set_state(self->fsm, IDE_STATE_DRAWER);
    ide_fsm_set_drawer_editable(self->fsm, TRUE);
  } else if (action == IDE_ACTION_DAP_TOGGLE_VIEW ||
             action == IDE_ACTION_AGENT_REVIEW_OPEN) {
    ide_fsm_set_state(self->fsm, IDE_STATE_DRAWER);
    ide_fsm_set_drawer_editable(self->fsm, FALSE);
  } else if (action == IDE_ACTION_TOGGLE_DRAWER) {
    gboolean open = gtk_revealer_get_reveal_child(GTK_REVEALER(self->drawer_revealer));
    ide_fsm_set_state(self->fsm, open ? IDE_STATE_NORMAL : IDE_STATE_DRAWER);
  } else if (action == IDE_ACTION_TOGGLE_FILE_TREE) {
    gboolean vis = gtk_widget_get_visible(self->tree_container);
    ide_fsm_set_state(self->fsm, vis ? IDE_STATE_NORMAL : IDE_STATE_TREE);
  } else if (action == IDE_ACTION_PANE_FOCUS_TREE) {
    ide_fsm_set_state(self->fsm, IDE_STATE_TREE);
  } else if (action == IDE_ACTION_PANE_FOCUS_DRAWER) {
    ide_fsm_set_state(self->fsm, IDE_STATE_DRAWER);
  } else if (action == IDE_ACTION_TREE_CREATE_FILE ||
             action == IDE_ACTION_TREE_CREATE_DIR) {
    gtk_widget_set_visible(self->tree_container, TRUE);
    ide_fsm_set_state(self->fsm, IDE_STATE_TREE);
    ide_fsm_set_tree_editable(self->fsm, TRUE);
  } else {
    ide_fsm_set_state(self->fsm, IDE_STATE_NORMAL);
  }
  IdeAction act = { .type = action };
  ide_window_dispatch_action(self, &act);
}

static void on_lsp_diagnostics(IdeBuffer *buf, gpointer user_data) {
  KajoIdeWindow *self = user_data;
  (void)buf;
  if (self->source_view) gtk_widget_queue_draw(self->source_view);
  ide_window_update_status_bar_and_hud(self);
}

static void on_lsp_message(const char *message, gpointer user_data) {
  KajoIdeWindow *self = user_data;
  ide_window_show_toast(self, message);
}

/* Popover visibility drives the modal state so Esc / q / Enter reach the right
 * handler, and the editor returns to NORMAL / INSERT when the popover closes. */
static void on_lsp_ui_state(IdeLspUiState state, gpointer user_data) {
  KajoIdeWindow *self = user_data;
  IdeState cur = ide_fsm_get_state(self->fsm);
  switch (state) {
    case IDE_LSP_UI_HOVER:
      ide_fsm_set_state(self->fsm, IDE_STATE_HOVER);
      break;
    case IDE_LSP_UI_COMPLETION:
      ide_fsm_set_state(self->fsm, IDE_STATE_COMPLETION);
      break;
    case IDE_LSP_UI_CODE_ACTION:
    case IDE_LSP_UI_REFERENCES:
    case IDE_LSP_UI_SIGNATURE:
    case IDE_LSP_UI_CALL_HIERARCHY:
      ide_fsm_set_state(self->fsm, IDE_STATE_CODE_ACTION);
      break;
    case IDE_LSP_UI_RENAME:
      ide_fsm_set_state(self->fsm, IDE_STATE_RENAME);
      break;
    case IDE_LSP_UI_CLOSED:
      if (cur == IDE_STATE_COMPLETION) {
        IdeState prev = ide_fsm_get_previous_state(self->fsm);
        ide_fsm_set_state(self->fsm,
                          (prev == IDE_STATE_NORMAL) ? IDE_STATE_NORMAL : IDE_STATE_INSERT);
      } else if (cur == IDE_STATE_HOVER || cur == IDE_STATE_CODE_ACTION ||
                 cur == IDE_STATE_RENAME) {
        ide_fsm_set_state(self->fsm, IDE_STATE_NORMAL);
      }
      break;
  }
  ide_window_update_status_bar_and_hud(self);
}

static void on_lsp_status_changed(const char *server_name,
                                  gboolean    active,
                                  gpointer    user_data) {
  KajoIdeWindow *self = user_data;
  g_autofree char *lbl =
      g_strdup_printf("LSP: %s%s",
                      server_name ? server_name : "none",
                      active ? " ●" : "");
  gtk_label_set_text(GTK_LABEL(self->lsp_status_badge), lbl);
  /* Gallery: ready server = green success badge; otherwise the muted pill. */
  if (active)
    gtk_widget_add_css_class(self->lsp_status_badge, "success");
  else
    gtk_widget_remove_css_class(self->lsp_status_badge, "success");
}

static void on_agent_reload_cb(const char *path,
                               const char *old_snapshot_opt,
                               gpointer    user_data) {
  KajoIdeWindow *self = user_data;
  if (!path || !*path) return;
  for (guint i = 0; i < self->buffers->len; i++) {
    IdeBuffer *b = g_ptr_array_index(self->buffers, i);
    if (g_strcmp0(ide_buffer_get_file_path(b), path) == 0) {
      if (old_snapshot_opt) ide_buffer_record_agent_snapshot(b);
      else ide_buffer_accept_agent_changes(b);
      ide_buffer_load_from_disk(b, NULL);
    }
  }
  ide_window_rebuild_tab_ribbon(self);
  ide_window_sync_markdown_views(self);
  gtk_widget_queue_draw(self->source_view);
}

static void on_agent_status_cb(const char *badge_text,
                               const char *toast_msg,
                               guint       pending_tx_count,
                               gpointer    user_data) {
  KajoIdeWindow *self = user_data;
  if (badge_text && *badge_text) {
    gtk_label_set_text(GTK_LABEL(self->agent_hdr_badge), badge_text);
    gtk_widget_set_visible(self->agent_hdr_badge, TRUE);
    if (self->agent_status_badge) {
      gtk_label_set_text(GTK_LABEL(self->agent_status_badge), badge_text);
      gtk_widget_set_visible(self->agent_status_badge, TRUE);
    }
  } else if (pending_tx_count > 0) {
    g_autofree char *txt =
        g_strdup_printf("🤖 AGENT: %u HUNKS", pending_tx_count);
    gtk_label_set_text(GTK_LABEL(self->agent_hdr_badge), txt);
    gtk_widget_set_visible(self->agent_hdr_badge, TRUE);
    if (self->agent_status_badge) {
      gtk_label_set_text(GTK_LABEL(self->agent_status_badge), txt);
      gtk_widget_set_visible(self->agent_status_badge, TRUE);
    }
  } else {
    gtk_widget_set_visible(self->agent_hdr_badge, FALSE);
    if (self->agent_status_badge)
      gtk_widget_set_visible(self->agent_status_badge, FALSE);
  }
  if (toast_msg && *toast_msg) ide_window_show_toast(self, toast_msg);
}

/* Open buffers' breakpoints for the debug adapter (setBreakpoints). */
static GPtrArray *on_dap_breakpoints(gpointer user_data) {
  KajoIdeWindow *self = KAJO_IDE_WINDOW(user_data);
  GPtrArray *sets = g_ptr_array_new_with_free_func(ide_dap_breakpoint_set_free);
  for (guint i = 0; i < self->buffers->len; i++) {
    IdeBuffer *b = g_ptr_array_index(self->buffers, i);
    const char *path = ide_buffer_get_file_path(b);
    if (!path) continue;
    GArray *lines = ide_buffer_get_breakpoints(b);
    if (!lines) continue;
    IdeDapBreakpointSet *bs = g_new0(IdeDapBreakpointSet, 1);
    bs->path = g_strdup(path);
    bs->lines = lines;
    bs->conditions = g_ptr_array_new_with_free_func(g_free);
    for (guint k = 0; k < lines->len; k++) {
      guint line_1based = g_array_index(lines, guint, k);
      const char *cond = ide_buffer_get_breakpoint_condition(b, line_1based);
      g_ptr_array_add(bs->conditions, g_strdup(cond ? cond : ""));
    }
    g_ptr_array_add(sets, bs);
  }
  return sets;
}

/* Execution marker: show the stopped frame, clear the marker everywhere else. */
static void on_dap_frame(const char *path, guint line_1based, gpointer user_data) {
  KajoIdeWindow *self = KAJO_IDE_WINDOW(user_data);
  for (guint i = 0; i < self->buffers->len; i++)
    ide_buffer_set_dap_pc_line(g_ptr_array_index(self->buffers, i), 0);
  if (path) {
    kajo_ide_window_open_path(self, path, line_1based, 1);
    for (guint i = 0; i < self->buffers->len; i++) {
      IdeBuffer *b = g_ptr_array_index(self->buffers, i);
      const char *bp = ide_buffer_get_file_path(b);
      if (bp && g_strcmp0(bp, path) == 0) ide_buffer_set_dap_pc_line(b, line_1based);
    }
  }
  if (self->source_view) gtk_widget_queue_draw(self->source_view);
}

/* The Java debugger drives jdtls through workspace/executeCommand. */
static gboolean on_dap_java_exec(const char *file_path, const char *command, JsonNode *arguments,
                                 IdeJavaExecCb cb, gpointer cb_data, gpointer user_data) {
  KajoIdeWindow *self = KAJO_IDE_WINDOW(user_data);
  return ide_lsp_manager_execute_command(self->lsp, file_path, command, arguments, cb, cb_data);
}

static void on_dap_action_cb(const char *action, gpointer user_data) {
  KajoIdeWindow *self = KAJO_IDE_WINDOW(user_data);
  if (!self || !action) return;
  IdeAction act = { .type = IDE_ACTION_NONE };
  if (g_strcmp0(action, "continue") == 0)
    act.type = IDE_ACTION_DAP_CONTINUE;
  else if (g_strcmp0(action, "pause") == 0)
    act.type = IDE_ACTION_DAP_PAUSE;
  else if (g_strcmp0(action, "step_over") == 0 || g_strcmp0(action, "step-over") == 0)
    act.type = IDE_ACTION_DAP_STEP_OVER;
  else if (g_strcmp0(action, "step_into") == 0 || g_strcmp0(action, "step-into") == 0)
    act.type = IDE_ACTION_DAP_STEP_INTO;
  else if (g_strcmp0(action, "step_out") == 0 || g_strcmp0(action, "step-out") == 0)
    act.type = IDE_ACTION_DAP_STEP_OUT;
  else if (g_strcmp0(action, "stop") == 0)
    act.type = IDE_ACTION_DAP_STOP;
  if (act.type != IDE_ACTION_NONE)
    ide_window_dispatch_action(self, &act);
}

static void on_markdown_node_jump(guint line_1based, gpointer user_data) {
  KajoIdeWindow *self = user_data;
  ide_window_move_cursor_to_line_col(self, line_1based, 1);
}

static void on_markdown_checklist_edit(const char *new_full_text,
                                       gpointer    user_data) {
  KajoIdeWindow *self = user_data;
  IdeBuffer *buf = ide_window_get_active_buffer(self);
  if (!buf || !new_full_text) return;
  guint saved_line = 1, saved_col = 1;
  ide_window_get_cursor_line_col(self, &saved_line, &saved_col);
  ide_buffer_set_text(buf, new_full_text);
  ide_window_move_cursor_to_line_col(self, saved_line, saved_col);
  ide_window_rebuild_tab_ribbon(self);
}

/* ─── Lifecycle ─── */

static void kajo_ide_window_dispose(GObject *object) {
  KajoIdeWindow *self = KAJO_IDE_WINDOW(object);

  /* Phase 1: cancel timers, disconnect subscriptions, and detach all plain-C
   * subviews while GTK4 child widgets are still alive. */
  g_clear_handle_id(&self->leader_timer_id, g_source_remove);
  g_clear_handle_id(&self->toast_timer_id, g_source_remove);
  g_clear_handle_id(&self->md_sync_timer_id, g_source_remove);
  g_clear_handle_id(&self->draft_autosave_timer_id, g_source_remove);
  if (self->config_sub_id != 0) {
    kajo_config_store_unsubscribe(NULL, self->config_sub_id);
    self->config_sub_id = 0;
  }
  if (self->editor_font_provider) {
    GdkDisplay *display = gdk_display_get_default();
    if (display) {
      gtk_style_context_remove_provider_for_display(
          display, GTK_STYLE_PROVIDER(self->editor_font_provider));
    }
    g_clear_object(&self->editor_font_provider);
  }
  if (self->gutter_renderer) {
    kajo_ide_gutter_renderer_set_breakpoint_callback(self->gutter_renderer, NULL, NULL);
    kajo_ide_gutter_renderer_set_conditional_bp_callback(self->gutter_renderer, NULL, NULL);
    self->gutter_renderer = NULL;
  }
  if (self->buffers) {
    for (guint i = 0; i < self->buffers->len; i++) {
      IdeBuffer *b = g_ptr_array_index(self->buffers, i);
      if (b) {
        ide_buffer_set_diff_updated_callback(b, NULL, NULL);
        ide_buffer_set_external_change_callback(b, NULL, NULL);
        GtkSourceBuffer *sb = ide_buffer_get_source_buffer(b);
        if (sb) g_signal_handlers_disconnect_by_data(sb, self);
      }
    }
  }
  if (self->lsp) {
    ide_lsp_manager_cancel_popover(self->lsp);
  }
  g_clear_pointer(&self->resp_ctrl, kajo_responsive_detach);
  g_clear_pointer(&self->agent_ipc, ide_agent_ipc_free);
  ide_tree_detach(self->tree);
  ide_picker_detach(self->picker);
  ide_search_drawer_detach(self->search_drawer);
  ide_dap_view_detach(self->dap);
  ide_markdown_view_detach(self->md_split_view);
  ide_markdown_view_detach(self->md_drawer_view);
  ide_strip_view_detach(self->strip_view);

  /* Phase 2: let GTK4 tear down child widgets. */
  G_OBJECT_CLASS(kajo_ide_window_parent_class)->dispose(object);
}

static void kajo_ide_window_finalize(GObject *object) {
  KajoIdeWindow *self = KAJO_IDE_WINDOW(object);

  /* Phase 3: free detached plain-C subviews after widget teardown completes. */
  g_clear_pointer(&self->active_scheme_id, g_free);
  g_clear_pointer(&self->active_font_family, g_free);
  g_clear_pointer(&self->fsm, ide_fsm_free);
  g_clear_pointer(&self->tree, ide_tree_free);
  g_clear_pointer(&self->picker, ide_picker_free);
  g_clear_pointer(&self->search_drawer, ide_search_drawer_free);
  g_clear_pointer(&self->lsp, ide_lsp_manager_free);
  g_clear_pointer(&self->dap, ide_dap_view_free);
  g_clear_pointer(&self->resp_ctrl, kajo_responsive_detach);
  g_clear_pointer(&self->agent_ipc, ide_agent_ipc_free);
  g_clear_pointer(&self->md_split_view, ide_markdown_view_free);
  g_clear_pointer(&self->md_drawer_view, ide_markdown_view_free);
  g_clear_pointer(&self->strip_view, ide_strip_view_free);
  if (self->buffers) {
    g_ptr_array_free(self->buffers, TRUE);
    self->buffers = NULL;
  }
  if (self->jumplist) {
    g_ptr_array_free(self->jumplist, TRUE);
    self->jumplist = NULL;
  }
  if (self->search_query) {
    g_string_free(self->search_query, TRUE);
    self->search_query = NULL;
  }
  g_clear_pointer(&self->yank_register, g_free);
  g_clear_pointer(&self->workspace_root, g_free);
  g_clear_pointer(&self->init_workspace_dir, g_free);

  G_OBJECT_CLASS(kajo_ide_window_parent_class)->finalize(object);
}

static gboolean on_window_close_request(GtkWindow *win G_GNUC_UNUSED,
                                        gpointer   user_data) {
  KajoIdeWindow *self = KAJO_IDE_WINDOW(user_data);
  if (!self || self->allow_close_now) {
    return FALSE;
  }

  g_clear_handle_id(&self->draft_autosave_timer_id, g_source_remove);

  if (self->config_hot_exit) {
    ide_window_checkpoint_session_now(self);
    return FALSE;
  }

  if (ide_window_has_any_modified_buffer(self)) {
    ide_window_show_confirm_window_close(self);
    return TRUE;
  }

  ide_session_clear(self->workspace_root);
  return FALSE;
}

static void kajo_ide_window_set_property(GObject      *object,
                                         guint         prop_id,
                                         const GValue *value,
                                         GParamSpec   *pspec) {
  KajoIdeWindow *self = KAJO_IDE_WINDOW(object);
  switch (prop_id) {
    case PROP_WORKSPACE_DIR:
      g_free(self->init_workspace_dir);
      self->init_workspace_dir = g_value_dup_string(value);
      break;
    case PROP_RESTORE_SESSION:
      self->restore_session_on_init = g_value_get_boolean(value);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
      break;
  }
}

static void kajo_ide_window_constructed(GObject *object) {
  G_OBJECT_CLASS(kajo_ide_window_parent_class)->constructed(object);
  KajoIdeWindow *self = KAJO_IDE_WINDOW(object);

  if (self->init_workspace_dir && *self->init_workspace_dir &&
      g_file_test(self->init_workspace_dir, G_FILE_TEST_IS_DIR)) {
    ide_window_set_workspace_root(self, self->init_workspace_dir);
  }
  if (self->restore_session_on_init && self->config_hot_exit) {
    ide_window_restore_session(self);
  }
}

static void kajo_ide_window_class_init(KajoIdeWindowClass *klass) {
  GObjectClass *object_class = G_OBJECT_CLASS(klass);
  object_class->set_property = kajo_ide_window_set_property;
  object_class->constructed = kajo_ide_window_constructed;
  object_class->dispose = kajo_ide_window_dispose;
  object_class->finalize = kajo_ide_window_finalize;

  g_object_class_install_property(
      object_class,
      PROP_WORKSPACE_DIR,
      g_param_spec_string("workspace-dir",
                          "Workspace Directory",
                          "Initial workspace directory",
                          NULL,
                          G_PARAM_WRITABLE | G_PARAM_CONSTRUCT_ONLY));

  g_object_class_install_property(
      object_class,
      PROP_RESTORE_SESSION,
      g_param_spec_boolean("restore-session",
                           "Restore Session",
                           "Whether to restore Hot Exit session on startup",
                           TRUE,
                           G_PARAM_WRITABLE | G_PARAM_CONSTRUCT_ONLY));
}

static void init_subsystems(KajoIdeWindow *self) {
  self->tree = ide_tree_new(self->workspace_root, on_tree_open_file, self);

  self->md_split_view = ide_markdown_view_new(
      on_markdown_node_jump, on_markdown_checklist_edit, self);
  ide_markdown_view_set_open_file_cb(self->md_split_view, on_picker_open_file);

  self->lsp = ide_lsp_manager_new(
      self->workspace_root, on_picker_open_file, on_lsp_status_changed, self);
  ide_lsp_manager_set_callbacks(
      self->lsp, on_lsp_diagnostics, on_lsp_message, on_lsp_ui_state, self);

  self->strip_view = ide_strip_view_new(self->workspace_root,
                                        self->lsp,
                                        on_strip_open_buffer,
                                        on_strip_get_buffers,
                                        on_strip_status,
                                        on_strip_exit_mode,
                                        self);
  ide_strip_view_set_gutter_callbacks(self->strip_view,
                                      ide_window_on_gutter_bp_toggled,
                                      ide_window_on_gutter_cond_bp_requested,
                                      self);

  self->picker = ide_picker_new(
      self->workspace_root, on_picker_open_file, on_picker_command, self);
  self->search_drawer = ide_search_drawer_new(
      self->workspace_root, on_picker_open_file, NULL, self);
  self->dap = ide_dap_view_new(on_dap_action_cb, self);
  ide_dap_view_set_context(
      self->dap, self->workspace_root, on_dap_breakpoints, on_dap_frame, NULL, self);
  ide_dap_view_set_java_exec(self->dap, on_dap_java_exec, self);
  self->agent_ipc = ide_agent_ipc_new(
      on_picker_open_file, on_agent_reload_cb, on_agent_status_cb, self);
  self->md_drawer_view = ide_markdown_view_new(
      on_markdown_node_jump, on_markdown_checklist_edit, self);
  ide_markdown_view_set_open_file_cb(self->md_drawer_view, on_picker_open_file);
}

static void set_ide_btn_compact(GtkWidget *btn, gboolean compact) {
  if (!btn) return;
  GtkWidget *lbl = g_object_get_data(G_OBJECT(btn), "btn-lbl");
  if (lbl) gtk_widget_set_visible(lbl, !compact);
}

static void on_ide_responsive_tier_changed(KajoColTier tier,
                                           int         width G_GNUC_UNUSED,
                                           gpointer    user_data) {
  KajoIdeWindow *self = KAJO_IDE_WINDOW(user_data);
  if (!self) return;
  gboolean compact = (tier <= KAJO_COL_M);
  gboolean narrow_s = (tier == KAJO_COL_S);

  kajo_responsive_pane_sync(&self->tree_pane_state, self->tree_container, compact);
  if (!gtk_widget_get_visible(self->md_split_container)) {
    kajo_responsive_pane_sync(&self->map_pane_state,
                              self->source_map,
                              compact || !self->config_minimap_enabled);
  }

  set_ide_btn_compact(self->btn_hdr_tree, compact);
  set_ide_btn_compact(self->btn_hdr_find, compact);
  set_ide_btn_compact(self->btn_hdr_build, compact);

  if (self->btn_hdr_map)   gtk_widget_set_visible(self->btn_hdr_map, !compact);
  if (self->btn_hdr_md)    gtk_widget_set_visible(self->btn_hdr_md, !compact);
  if (self->btn_hdr_strip) gtk_widget_set_visible(self->btn_hdr_strip, !compact);
  if (self->btn_hdr_help)  gtk_widget_set_visible(self->btn_hdr_help, !compact);
  if (self->btn_hdr_find)  gtk_widget_set_visible(self->btn_hdr_find, !narrow_s);
  if (self->ws_badge)      gtk_widget_set_visible(self->ws_badge, !narrow_s);
  if (self->lsp_status_badge)  gtk_widget_set_visible(self->lsp_status_badge, !narrow_s);
  if (self->diag_status_label) gtk_widget_set_visible(self->diag_status_label, !narrow_s);

  ide_window_update_status_bar_and_hud(self);
}

void kajo_ide_window_set_simulated_column_width(KajoIdeWindow *self, int width) {
  g_return_if_fail(KAJO_IS_IDE_WINDOW(self));
  if (self->resp_ctrl) {
    kajo_responsive_set_simulated_width(self->resp_ctrl, width);
  }
}

static void kajo_ide_window_init(KajoIdeWindow *self) {
  gtk_window_set_title(GTK_WINDOW(self), "Kajo IDE");
  gtk_window_set_default_size(GTK_WINDOW(self), 1320, 840);
  kajo_chrome_window_init(GTK_WINDOW(self), "shell-ide-window");

  self->workspace_root = g_get_current_dir();
  self->fsm = ide_fsm_new();
  self->buffers = g_ptr_array_new_with_free_func((GDestroyNotify)ide_buffer_free);
  self->jumplist = g_ptr_array_new_with_free_func(jump_entry_free);
  self->jumplist_idx = -1;
  self->search_query = g_string_new("");
  self->config_minimap_enabled = TRUE;
  self->config_hot_exit = TRUE;
  self->config_draft_autosave_ms = 5000;
  self->restore_session_on_init = TRUE;

  init_subsystems(self);
  ide_window_build_ui(self);
  kajo_responsive_pane_init(&self->tree_pane_state, TRUE);
  kajo_responsive_pane_init(&self->map_pane_state, self->config_minimap_enabled);
  self->resp_ctrl = kajo_responsive_attach(GTK_WINDOW(self),
                                           KAJO_FOOTPRINT_C,
                                           on_ide_responsive_tier_changed,
                                           self);
  if (self->resp_ctrl) {
    kajo_responsive_bind_float_button(self->resp_ctrl, self->btn_hdr_float);
    kajo_responsive_bind_title_label(self->resp_ctrl,
                                     self->hdr_title_lbl,
                                     "KAJO IDE",
                                     "IDE",
                                     "IDE");
  }
  ide_agent_ipc_start_default(self->agent_ipc);

  /* Initial empty buffer */
  IdeBuffer *init_buf = ide_buffer_new(NULL);
  g_ptr_array_add(self->buffers, init_buf);
  self->active_buf_idx = 0;

  /* Apply IDE Config & Subscribe to Live ide.toml Changes */
  ide_window_apply_config(self);
  self->config_sub_id = kajo_config_store_subscribe(
      NULL, KAJO_CONFIG_DOMAIN_IDE, on_ide_config_changed, self, NULL);

  ide_window_bind_active_buffer_to_view(self);

  /* Intercept both header close button and compositor close requests */
  g_signal_connect(
      self, "close-request", G_CALLBACK(on_window_close_request), self);

  /* Capture-phase Modal FSM Key Controller */
  GtkEventController *key_ctrl = gtk_event_controller_key_new();
  gtk_event_controller_set_propagation_phase(key_ctrl, GTK_PHASE_CAPTURE);
  g_signal_connect(
      key_ctrl, "key-pressed", G_CALLBACK(on_window_key_pressed), self);
  gtk_widget_add_controller(GTK_WIDGET(self), key_ctrl);
}

KajoIdeWindow *kajo_ide_window_new_with_options(GtkApplication *app,
                                                const char     *workspace_dir,
                                                gboolean        restore_session) {
  return g_object_new(KAJO_TYPE_IDE_WINDOW,
                      "application", app,
                      "workspace-dir", workspace_dir,
                      "restore-session", restore_session,
                      NULL);
}

KajoIdeWindow *kajo_ide_window_new(GtkApplication *app,
                                   const char     *workspace_dir) {
  return kajo_ide_window_new_with_options(app, workspace_dir, TRUE);
}
