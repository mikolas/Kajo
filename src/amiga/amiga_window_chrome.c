#include "amiga_window_private.h"
#include "../compositor/compositor.h"

static GtkWidget *
make_amiga_icon_content(const char *icon_name, const char *label_text, GtkWidget **out_lbl)
{
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
  gtk_widget_set_halign(box, GTK_ALIGN_CENTER);
  gtk_widget_set_valign(box, GTK_ALIGN_CENTER);
  GtkWidget *img = gtk_image_new_from_icon_name(icon_name);
  gtk_image_set_pixel_size(GTK_IMAGE(img), 14);
  gtk_widget_set_valign(img, GTK_ALIGN_CENTER);
  gtk_box_append(GTK_BOX(box), img);
  GtkWidget *lbl = NULL;
  if (label_text && label_text[0]) {
    lbl = gtk_label_new(label_text);
    gtk_widget_set_valign(lbl, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(lbl, "kajo-btn-label");
    gtk_box_append(GTK_BOX(box), lbl);
  }
  if (out_lbl) *out_lbl = lbl;
  return box;
}

static GtkWidget *
make_amiga_icon_btn(const char *icon_name, const char *label_text, const char *tooltip)
{
  GtkWidget *btn = gtk_button_new();
  gtk_widget_set_valign(btn, GTK_ALIGN_CENTER);
  if (tooltip) gtk_widget_set_tooltip_text(btn, tooltip);
  GtkWidget *lbl = NULL;
  gtk_button_set_child(GTK_BUTTON(btn), make_amiga_icon_content(icon_name, label_text, &lbl));
  if (lbl) g_object_set_data(G_OBJECT(btn), "btn-lbl", lbl);
  return btn;
}

static GtkWidget *
make_amiga_icon_toggle(const char *icon_name, const char *label_text)
{
  GtkWidget *tb = gtk_toggle_button_new();
  gtk_widget_set_valign(tb, GTK_ALIGN_CENTER);
  GtkWidget *lbl = NULL;
  gtk_button_set_child(GTK_BUTTON(tb), make_amiga_icon_content(icon_name, label_text, &lbl));
  if (lbl) g_object_set_data(G_OBJECT(tb), "btn-lbl", lbl);
  return tb;
}

static void on_hdr_build_clicked(GtkButton *b G_GNUC_UNUSED, gpointer ud) { amiga_window_trigger_build(KAJO_AMIGA_WINDOW(ud)); }
static void on_hdr_run_clicked(GtkButton *b G_GNUC_UNUSED, gpointer ud) { amiga_window_debug_run_free(KAJO_AMIGA_WINDOW(ud)); }
static void on_hdr_debug_clicked(GtkButton *b G_GNUC_UNUSED, gpointer ud) { amiga_window_debug_start_or_continue(KAJO_AMIGA_WINDOW(ud)); }
static void on_hdr_step_over_clicked(GtkButton *b G_GNUC_UNUSED, gpointer ud) { amiga_window_debug_step_over(KAJO_AMIGA_WINDOW(ud)); }
static void on_hdr_step_into_clicked(GtkButton *b G_GNUC_UNUSED, gpointer ud) { amiga_window_debug_step_into(KAJO_AMIGA_WINDOW(ud)); }
static void on_hdr_step_out_clicked(GtkButton *b G_GNUC_UNUSED, gpointer ud) { amiga_window_debug_step_out(KAJO_AMIGA_WINDOW(ud)); }
static void on_hdr_restart_clicked(GtkButton *b G_GNUC_UNUSED, gpointer ud) { amiga_window_debug_restart(KAJO_AMIGA_WINDOW(ud)); }
static void on_hdr_snapshot_clicked(GtkButton *b G_GNUC_UNUSED, gpointer ud) { amiga_window_debug_snapshot_now(KAJO_AMIGA_WINDOW(ud)); }
static void on_hdr_stop_clicked(GtkButton *b G_GNUC_UNUSED, gpointer ud) { amiga_window_debug_stop(KAJO_AMIGA_WINDOW(ud)); }
static void on_hdr_attach_detach_clicked(GtkButton *b G_GNUC_UNUSED, gpointer ud) { amiga_window_debug_stop(KAJO_AMIGA_WINDOW(ud)); }

static void
on_ov_toggle_sidebar(GtkButton *b G_GNUC_UNUSED, gpointer ud)
{
  KajoAmigaWindow *self = KAJO_AMIGA_WINDOW(ud);
  if (self->btn_tog_left) {
    gtk_toggle_button_set_active(
        GTK_TOGGLE_BUTTON(self->btn_tog_left),
        !gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(self->btn_tog_left)));
  }
}

static void
on_ov_toggle_drawer(GtkButton *b G_GNUC_UNUSED, gpointer ud)
{
  KajoAmigaWindow *self = KAJO_AMIGA_WINDOW(ud);
  if (self->btn_tog_bottom) {
    gtk_toggle_button_set_active(
        GTK_TOGGLE_BUTTON(self->btn_tog_bottom),
        !gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(self->btn_tog_bottom)));
  }
}

static void
on_ov_toggle_inspector(GtkButton *b G_GNUC_UNUSED, gpointer ud)
{
  KajoAmigaWindow *self = KAJO_AMIGA_WINDOW(ud);
  if (self->btn_tog_right && gtk_widget_get_visible(self->btn_tog_right)) {
    gtk_toggle_button_set_active(
        GTK_TOGGLE_BUTTON(self->btn_tog_right),
        !gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(self->btn_tog_right)));
  }
}

static void
on_ov_search(GtkButton *b G_GNUC_UNUSED, gpointer ud)
{
  KajoAmigaWindow *self = KAJO_AMIGA_WINDOW(ud);
  if (self->narrow_mode && self->btn_half_panes[0])
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(self->btn_half_panes[0]), TRUE);
  if (self->sidebar_box) gtk_widget_set_visible(self->sidebar_box, TRUE);
  if (self->btn_sb_search) gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(self->btn_sb_search), TRUE);
  if (self->search_entry) {
    gtk_widget_grab_focus(self->search_entry);
    gtk_editable_select_region(GTK_EDITABLE(self->search_entry), 0, -1);
  }
}

static void on_ov_shortcuts(GtkButton *b G_GNUC_UNUSED, gpointer ud) { amiga_window_chrome_show_shortcuts(KAJO_AMIGA_WINDOW(ud)); }
static void on_ov_settings(GtkButton *b G_GNUC_UNUSED, gpointer ud) { amiga_window_act_settings(KAJO_AMIGA_WINDOW(ud)); }

static void
on_hdr_resume_pause_clicked(GtkButton *b G_GNUC_UNUSED, gpointer ud)
{
  KajoAmigaWindow *self = KAJO_AMIGA_WINDOW(ud);
  if (self->rsp && amiga_rsp_client_get_state(self->rsp) == AMIGA_RSP_RUNNING) {
    amiga_window_debug_pause(self);
  } else {
    amiga_window_debug_start_or_continue(self);
  }
}

static void
on_layout_toggle_clicked(GtkToggleButton *tb, gpointer ud)
{
  KajoAmigaWindow *self = KAJO_AMIGA_WINDOW(ud);
  if (self->updating_layout_toggles) return;
  bool act = gtk_toggle_button_get_active(tb);
  if (GTK_WIDGET(tb) == self->btn_tog_left) {
    self->user_sidebar_open = act;
    gtk_widget_set_visible(self->sidebar_box, act);
  } else if (GTK_WIDGET(tb) == self->btn_tog_bottom) {
    self->user_drawer_open = act;
    gtk_widget_set_visible(self->drawer_box, act);
  } else if (GTK_WIDGET(tb) == self->btn_tog_right) {
    self->user_inspector_open = act;
    gtk_widget_set_visible(self->inspector_box, act);
  }
}

static void
on_sb_tab_toggled(GtkToggleButton *tb, gpointer ud)
{
  KajoAmigaWindow *self = KAJO_AMIGA_WINDOW(ud);
  if (!gtk_toggle_button_get_active(tb)) return;
  const char *pg = g_object_get_data(G_OBJECT(tb), "sb-page");
  if (pg) gtk_stack_set_visible_child_name(GTK_STACK(self->sidebar_stack), pg);
}

static void
on_half_pane_toggled(GtkToggleButton *tb, gpointer ud)
{
  KajoAmigaWindow *self = KAJO_AMIGA_WINDOW(ud);
  if (!gtk_toggle_button_get_active(tb)) return;
  self->active_half_pane = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(tb), "half-idx"));
  amiga_window_apply_half_screen_visibility(self);
}

static void
on_status_cycles_clicked(GtkButton *b G_GNUC_UNUSED, gpointer ud)
{
  KajoAmigaWindow *self = KAJO_AMIGA_WINDOW(ud);
  self->show_cycle_gutter = !self->show_cycle_gutter;
  amiga_window_sync_cycle_gutter(self);
  amiga_window_show_toast(self, self->show_cycle_gutter ? "68k cycle gutter ON" : "68k cycle gutter OFF");
}

static void
on_status_diag_clicked(GtkButton *b G_GNUC_UNUSED, gpointer ud)
{
  KajoAmigaWindow *self = KAJO_AMIGA_WINDOW(ud);
  self->user_drawer_open = true;
  gtk_widget_set_visible(self->drawer_box, TRUE);
  if (self->btn_tog_bottom) gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(self->btn_tog_bottom), TRUE);
  amiga_window_drawer_select(self, "build");
}

static void
on_status_hunk_clicked(GtkButton *b G_GNUC_UNUSED, gpointer ud)
{
  KajoAmigaWindow *self = KAJO_AMIGA_WINDOW(ud);
  if (self->first_hunk_addr != 0) amiga_window_jump_disasm(self, self->first_hunk_addr);
}

static void
on_proj_menu_action(GSimpleAction *a, GVariant *p G_GNUC_UNUSED, gpointer ud)
{
  KajoAmigaWindow *self = KAJO_AMIGA_WINDOW(ud);
  const char *nm = g_action_get_name(G_ACTION(a));
  if (g_strcmp0(nm, "new") == 0) amiga_window_act_new_project(self);
  else if (g_strcmp0(nm, "open") == 0) amiga_window_act_open_project(self);
  else if (g_strcmp0(nm, "setup") == 0) amiga_window_open_setup_tab(self);
  else if (g_strcmp0(nm, "attach") == 0) amiga_window_act_attach(self);
  else if (g_strcmp0(nm, "welcome") == 0) amiga_window_apply_session_state(self, AMIGA_SESSION_WELCOME);
  else if (g_strcmp0(nm, "format") == 0) amiga_window_lsp_format_active(self, false);
  else if (g_strcmp0(nm, "settings") == 0) amiga_window_act_settings(self);
}

static void on_tree_file_open(const char *abs_path, gpointer ud) {
  amiga_window_open_file_at_line(KAJO_AMIGA_WINDOW(ud), abs_path, 1);
}
static void on_dropdown_changed(GObject *obj G_GNUC_UNUSED, GParamSpec *ps G_GNUC_UNUSED, gpointer ud) {
  KajoAmigaWindow *self = KAJO_AMIGA_WINDOW(ud);
  amiga_window_debug_reload_symbols(self);
  amiga_window_lsp_sync_project(self);
  amiga_window_sync_compat_badge(self);
  g_clear_pointer(&self->offline_disasm_path, g_free);
  if (self->disasm_tab_open &&
      self->session_state != AMIGA_SESSION_RUNNING &&
      self->session_state != AMIGA_SESSION_PAUSED &&
      self->session_state != AMIGA_SESSION_ATTACH) {
    amiga_window_load_offline_disasm(self, NULL);
  }
}

static GtkWidget *
build_header_left(KajoAmigaWindow *self)
{
  GtkWidget *left = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
  gtk_widget_set_valign(left, GTK_ALIGN_CENTER);
  self->hdr_title_lbl = gtk_label_new("KAJO AMIGA");
  gtk_widget_add_css_class(self->hdr_title_lbl, "kajo-header-title");
  gtk_widget_add_css_class(self->hdr_title_lbl, "settings-header-title");
  gtk_widget_set_valign(self->hdr_title_lbl, GTK_ALIGN_CENTER);

  GSimpleActionGroup *pg = g_simple_action_group_new();
  const char *pacts[] = { "new", "open", "setup", "attach", "welcome", "format", "settings" };
  for (gsize i = 0; i < G_N_ELEMENTS(pacts); i++) {
    GSimpleAction *sa = g_simple_action_new(pacts[i], NULL);
    g_signal_connect(sa, "activate", G_CALLBACK(on_proj_menu_action), self);
    g_action_map_add_action(G_ACTION_MAP(pg), G_ACTION(sa));
    g_object_unref(sa);
  }
  gtk_widget_insert_action_group(GTK_WIDGET(self), "proj", G_ACTION_GROUP(pg));
  g_object_unref(pg);

  GMenu *pmenu = g_menu_new();
  g_menu_append(pmenu, "New Project…\tCtrl+Shift+N", "proj.new");
  g_menu_append(pmenu, "Open Workspace…\tCtrl+O", "proj.open");
  g_menu_append(pmenu, "Project Setup (kajo-amiga.toml)", "proj.setup");
  g_menu_append(pmenu, "Attach Amiberry :2345\tCtrl+Shift+A", "proj.attach");
  g_menu_append(pmenu, "Format Active Buffer\tCtrl+Shift+I", "proj.format");
  g_menu_append(pmenu, "Welcome Screen", "proj.welcome");
  g_menu_append(pmenu, "Toolchain Settings…\tCtrl+,", "proj.settings");

  self->btn_proj_menu = gtk_menu_button_new();
  GtkWidget *proj_lbl = NULL;
  gtk_menu_button_set_child(GTK_MENU_BUTTON(self->btn_proj_menu),
                            make_amiga_icon_content("folder-symbolic", "PROJ", &proj_lbl));
  if (proj_lbl) g_object_set_data(G_OBJECT(self->btn_proj_menu), "btn-lbl", proj_lbl);
  gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(self->btn_proj_menu), G_MENU_MODEL(pmenu));
  gtk_widget_add_css_class(self->btn_proj_menu, "kajo-tool-btn");
  gtk_widget_add_css_class(self->btn_proj_menu, "ide-toolbar-btn");
  gtk_widget_set_valign(self->btn_proj_menu, GTK_ALIGN_CENTER);
  g_object_unref(pmenu);

  self->dd_target = gtk_drop_down_new_from_strings((const char *[]){"default", NULL});
  gtk_widget_add_css_class(self->dd_target, "amiga-header-dd");
  gtk_widget_set_tooltip_text(self->dd_target, "Active Build Target");
  g_signal_connect(self->dd_target, "notify::selected", G_CALLBACK(on_dropdown_changed), self);

  self->dd_profile = gtk_drop_down_new_from_strings((const char *[]){"A500 OCS", NULL});
  gtk_widget_add_css_class(self->dd_profile, "amiga-header-dd");
  gtk_widget_set_tooltip_text(self->dd_profile, "Amiberry Hardware Profile");
  g_signal_connect(self->dd_profile, "notify::selected", G_CALLBACK(on_dropdown_changed), self);

  self->compat_badge = gtk_label_new("");
  gtk_widget_add_css_class(self->compat_badge, "kajo-badge");
  gtk_widget_add_css_class(self->compat_badge, "amiga-compat-warn");
  gtk_widget_set_visible(self->compat_badge, FALSE);

  gtk_box_append(GTK_BOX(left), self->hdr_title_lbl);
  gtk_box_append(GTK_BOX(left), self->btn_proj_menu);
  gtk_box_append(GTK_BOX(left), self->dd_target);
  gtk_box_append(GTK_BOX(left), self->dd_profile);
  gtk_box_append(GTK_BOX(left), self->compat_badge);
  return left;
}

static GtkWidget *
build_header_transport(KajoAmigaWindow *self)
{
  self->transport_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 3);
  gtk_widget_add_css_class(self->transport_box, "amiga-transport-cluster");
  gtk_widget_set_halign(self->transport_box, GTK_ALIGN_CENTER);
  gtk_widget_set_valign(self->transport_box, GTK_ALIGN_CENTER);
  gtk_widget_set_hexpand(self->transport_box, TRUE);

  self->offline_grp = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 3);
  self->btn_build = make_amiga_icon_btn(
      "system-run-symbolic", "BUILD", "Build Project (Ctrl+Shift+B / F7)");
  self->btn_run = make_amiga_icon_btn(
      "media-playback-start-symbolic", "RUN", "Build & Run Free in Amiberry");
  self->btn_debug = make_amiga_icon_btn(
      "applications-system-symbolic", "F5", "Start / Continue Debugger (F5)");
  gtk_widget_add_css_class(self->btn_build, "kajo-btn-primary");
  gtk_widget_add_css_class(self->btn_build, "ide-toolbar-btn");
  gtk_widget_add_css_class(self->btn_build, "accent-btn");
  gtk_widget_add_css_class(self->btn_run, "kajo-tool-btn");
  gtk_widget_add_css_class(self->btn_run, "ide-toolbar-btn");
  gtk_widget_add_css_class(self->btn_run, "run-btn");
  gtk_widget_add_css_class(self->btn_debug, "kajo-tool-btn");
  gtk_widget_add_css_class(self->btn_debug, "ide-toolbar-btn");
  g_signal_connect(self->btn_build, "clicked", G_CALLBACK(on_hdr_build_clicked), self);
  g_signal_connect(self->btn_run, "clicked", G_CALLBACK(on_hdr_run_clicked), self);
  g_signal_connect(self->btn_debug, "clicked", G_CALLBACK(on_hdr_debug_clicked), self);
  gtk_box_append(GTK_BOX(self->offline_grp), self->btn_build);
  gtk_box_append(GTK_BOX(self->offline_grp), self->btn_run);
  gtk_box_append(GTK_BOX(self->offline_grp), self->btn_debug);

  self->live_grp = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 3);
  self->lbl_state_badge = gtk_label_new("● PAUSED");
  gtk_widget_add_css_class(self->lbl_state_badge, "kajo-badge");
  gtk_widget_add_css_class(self->lbl_state_badge, "amiga-state-badge");
  self->btn_resume_pause = gtk_button_new_with_label("▶");
  self->btn_step_over = gtk_button_new_with_label("↷");
  self->btn_step_into = gtk_button_new_with_label("⤵");
  self->btn_step_out = gtk_button_new_with_label("⤴");
  self->btn_restart = gtk_button_new_with_label("↻");
  self->btn_snapshot = gtk_button_new_with_label("↻ SNAP");
  self->btn_stop = gtk_button_new_with_label("■");
  self->btn_attach_detach = gtk_button_new_with_label("DETACH");

  GtkWidget *lbtns[] = {
    self->btn_resume_pause, self->btn_step_over, self->btn_step_into,
    self->btn_step_out, self->btn_restart, self->btn_snapshot,
    self->btn_stop, self->btn_attach_detach
  };
  for (gsize i = 0; i < G_N_ELEMENTS(lbtns); i++) gtk_widget_add_css_class(lbtns[i], "ide-toolbar-btn");
  gtk_widget_add_css_class(self->btn_stop, "stop-btn");
  gtk_widget_set_tooltip_text(self->btn_step_over, "Step Over (F10)");
  gtk_widget_set_tooltip_text(self->btn_step_into, "Step Into (F11)");
  gtk_widget_set_tooltip_text(self->btn_step_out, "Step Out (F12)");
  gtk_widget_set_tooltip_text(self->btn_restart, "Restart Debug (Ctrl+Shift+F5)");
  gtk_widget_set_tooltip_text(self->btn_snapshot, "Hardware Snapshot (Safe while running)");

  g_signal_connect(self->btn_resume_pause, "clicked", G_CALLBACK(on_hdr_resume_pause_clicked), self);
  g_signal_connect(self->btn_step_over, "clicked", G_CALLBACK(on_hdr_step_over_clicked), self);
  g_signal_connect(self->btn_step_into, "clicked", G_CALLBACK(on_hdr_step_into_clicked), self);
  g_signal_connect(self->btn_step_out, "clicked", G_CALLBACK(on_hdr_step_out_clicked), self);
  g_signal_connect(self->btn_restart, "clicked", G_CALLBACK(on_hdr_restart_clicked), self);
  g_signal_connect(self->btn_snapshot, "clicked", G_CALLBACK(on_hdr_snapshot_clicked), self);
  g_signal_connect(self->btn_stop, "clicked", G_CALLBACK(on_hdr_stop_clicked), self);
  g_signal_connect(self->btn_attach_detach, "clicked", G_CALLBACK(on_hdr_attach_detach_clicked), self);

  gtk_box_append(GTK_BOX(self->live_grp), self->lbl_state_badge);
  for (gsize i = 0; i < G_N_ELEMENTS(lbtns); i++) gtk_box_append(GTK_BOX(self->live_grp), lbtns[i]);
  gtk_box_append(GTK_BOX(self->transport_box), self->offline_grp);
  gtk_box_append(GTK_BOX(self->transport_box), self->live_grp);
  return self->transport_box;
}

GtkWidget *
amiga_window_chrome_build_header(KajoAmigaWindow *self)
{
  GtkWidget *handle = gtk_window_handle_new();
  GtkWidget *hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_widget_add_css_class(hdr, "kajo-header-bar");
  gtk_widget_add_css_class(hdr, "settings-header-bar");
  gtk_widget_set_valign(hdr, GTK_ALIGN_CENTER);

  GtkWidget *right = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
  gtk_widget_set_valign(right, GTK_ALIGN_CENTER);
  self->layout_toggles_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
  self->btn_tog_left = gtk_toggle_button_new_with_label("◧");
  self->btn_tog_bottom = gtk_toggle_button_new_with_label("⬓");
  self->btn_tog_right = gtk_toggle_button_new_with_label("◨");
  GtkWidget *togs[3] = { self->btn_tog_left, self->btn_tog_bottom, self->btn_tog_right };
  const char *tog_tips[3] = {
    "Toggle Left Sidebar (Ctrl+B)", "Toggle Bottom Drawer", "Toggle Hardware Inspector"
  };
  for (int i = 0; i < 3; i++) {
    gtk_widget_add_css_class(togs[i], "amiga-mini-btn");
    gtk_widget_add_css_class(togs[i], "amiga-hdr-icon-btn");
    gtk_widget_set_tooltip_text(togs[i], tog_tips[i]);
    g_signal_connect(togs[i], "toggled", G_CALLBACK(on_layout_toggle_clicked), self);
    gtk_box_append(GTK_BOX(self->layout_toggles_box), togs[i]);
  }
  gtk_box_append(GTK_BOX(right), self->layout_toggles_box);

  self->btn_hdr_settings = make_amiga_icon_btn(
      "emblem-system-symbolic", NULL, "Toolchain & ROM Settings (Ctrl+,)");
  gtk_widget_add_css_class(self->btn_hdr_settings, "kajo-tool-btn");
  gtk_widget_add_css_class(self->btn_hdr_settings, "amiga-mini-btn");
  gtk_widget_add_css_class(self->btn_hdr_settings, "amiga-hdr-icon-btn");
  g_signal_connect_swapped(self->btn_hdr_settings, "clicked",
                           G_CALLBACK(amiga_window_act_settings), self);

  GtkWidget *ov_box = NULL;
  self->btn_hdr_overflow = kajo_chrome_overflow_button_new(&ov_box);
  GtkPopover *ov_pop = GTK_POPOVER(gtk_menu_button_get_popover(GTK_MENU_BUTTON(self->btn_hdr_overflow)));
  kajo_chrome_overflow_add_item(ov_box, ov_pop, "Build Project", "Ctrl+Shift+B",
                                G_CALLBACK(on_hdr_build_clicked), self);
  kajo_chrome_overflow_add_item(ov_box, ov_pop, "Run Free", "Run",
                                G_CALLBACK(on_hdr_run_clicked), self);
  kajo_chrome_overflow_add_item(ov_box, ov_pop, "Debug Start / Continue", "F5",
                                G_CALLBACK(on_hdr_debug_clicked), self);
  kajo_chrome_overflow_add_item(ov_box, ov_pop, "Toggle Left Sidebar", "Ctrl+B",
                                G_CALLBACK(on_ov_toggle_sidebar), self);
  kajo_chrome_overflow_add_item(ov_box, ov_pop, "Toggle Bottom Drawer", NULL,
                                G_CALLBACK(on_ov_toggle_drawer), self);
  kajo_chrome_overflow_add_item(ov_box, ov_pop, "Toggle Hardware Inspector", NULL,
                                G_CALLBACK(on_ov_toggle_inspector), self);
  kajo_chrome_overflow_add_item(ov_box, ov_pop, "Search Workspace", "Ctrl+F",
                                G_CALLBACK(on_ov_search), self);
  kajo_chrome_overflow_add_item(ov_box, ov_pop, "Keyboard Shortcuts", "F1",
                                G_CALLBACK(on_ov_shortcuts), self);
  kajo_chrome_overflow_add_item(ov_box, ov_pop, "Toolchain Settings…", "Ctrl+,",
                                G_CALLBACK(on_ov_settings), self);

  self->btn_hdr_float = kajo_chrome_float_button_new();
  self->btn_hdr_close = kajo_chrome_close_button_new(GTK_WINDOW(self));

  gtk_box_append(GTK_BOX(right), self->btn_hdr_settings);
  gtk_box_append(GTK_BOX(right), self->btn_hdr_overflow);
  gtk_box_append(GTK_BOX(right), self->btn_hdr_float);
  gtk_box_append(GTK_BOX(right), self->btn_hdr_close);

  gtk_box_append(GTK_BOX(hdr), build_header_left(self));
  gtk_box_append(GTK_BOX(hdr), build_header_transport(self));
  gtk_box_append(GTK_BOX(hdr), right);

  gtk_window_handle_set_child(GTK_WINDOW_HANDLE(handle), hdr);
  return handle;
}

GtkWidget *
amiga_window_chrome_build_sidebar(KajoAmigaWindow *self)
{
  self->sidebar_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_add_css_class(self->sidebar_box, "amiga-sidebar");

  self->sidebar_tabs_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
  gtk_widget_add_css_class(self->sidebar_tabs_bar, "amiga-sb-tabs");
  self->btn_sb_files = make_amiga_icon_toggle("folder-symbolic", "FILES");
  self->btn_sb_search = make_amiga_icon_toggle("edit-find-symbolic", "SEARCH");
  self->btn_sb_debug = make_amiga_icon_toggle("applications-system-symbolic", "DEBUG");
  gtk_toggle_button_set_group(GTK_TOGGLE_BUTTON(self->btn_sb_search), GTK_TOGGLE_BUTTON(self->btn_sb_files));
  gtk_toggle_button_set_group(GTK_TOGGLE_BUTTON(self->btn_sb_debug), GTK_TOGGLE_BUTTON(self->btn_sb_files));

  struct { GtkWidget *w; const char *pg; } sbt[3] = {
    { self->btn_sb_files, "files" },
    { self->btn_sb_search, "search" },
    { self->btn_sb_debug, "debug" },
  };
  for (int i = 0; i < 3; i++) {
    gtk_widget_add_css_class(sbt[i].w, "amiga-seg-btn");
    gtk_widget_set_hexpand(sbt[i].w, TRUE);
    g_object_set_data(G_OBJECT(sbt[i].w), "sb-page", (gpointer)sbt[i].pg);
    g_signal_connect(sbt[i].w, "toggled", G_CALLBACK(on_sb_tab_toggled), self);
    gtk_box_append(GTK_BOX(self->sidebar_tabs_bar), sbt[i].w);
  }
  gtk_box_append(GTK_BOX(self->sidebar_box), self->sidebar_tabs_bar);

  self->sidebar_stack = gtk_stack_new();
  gtk_stack_set_hhomogeneous(GTK_STACK(self->sidebar_stack), FALSE);
  gtk_stack_set_vhomogeneous(GTK_STACK(self->sidebar_stack), FALSE);
  gtk_widget_set_vexpand(self->sidebar_stack, TRUE);

  GtkWidget *files_pg = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  self->tree_slot = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_set_vexpand(self->tree_slot, TRUE);
  self->file_tree = ide_tree_new(".", on_tree_file_open, self);
  ide_tree_set_show_key_hints(self->file_tree, FALSE);
  gtk_box_append(GTK_BOX(self->tree_slot), ide_tree_get_widget(self->file_tree));
  gtk_box_append(GTK_BOX(files_pg), self->tree_slot);
  gtk_box_append(GTK_BOX(files_pg), amiga_window_outline_build_box(self));
  gtk_stack_add_named(GTK_STACK(self->sidebar_stack), files_pg, "files");
  gtk_stack_add_named(GTK_STACK(self->sidebar_stack), amiga_window_search_build_page(self), "search");

  self->debug_sidebar = amiga_debug_sidebar_new();
  AmigaDebugSidebarCallbacks scbs = {0};
  amiga_window_debug_fill_sidebar_callbacks(&scbs);
  amiga_debug_sidebar_set_callbacks(self->debug_sidebar, &scbs, self);
  gtk_stack_add_named(GTK_STACK(self->sidebar_stack), GTK_WIDGET(self->debug_sidebar), "debug");

  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(self->btn_sb_files), TRUE);
  gtk_box_append(GTK_BOX(self->sidebar_box), self->sidebar_stack);
  return self->sidebar_box;
}

GtkWidget *
amiga_window_chrome_build_half_strip(KajoAmigaWindow *self)
{
  self->half_strip_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 3);
  gtk_widget_add_css_class(self->half_strip_box, "amiga-half-strip");
  gtk_widget_set_visible(self->half_strip_box, FALSE);
  static const char *const k_half_lbl[5] = {
    "CPU", "CODE", "ASM", "CHIPS", "HEX"
  };
  for (int i = 0; i < 5; i++) {
    self->btn_half_panes[i] = gtk_toggle_button_new_with_label(k_half_lbl[i]);
    gtk_widget_add_css_class(self->btn_half_panes[i], "amiga-seg-btn");
    gtk_widget_set_hexpand(self->btn_half_panes[i], TRUE);
    if (i > 0) {
      gtk_toggle_button_set_group(GTK_TOGGLE_BUTTON(self->btn_half_panes[i]),
                                  GTK_TOGGLE_BUTTON(self->btn_half_panes[0]));
    }
    g_object_set_data(G_OBJECT(self->btn_half_panes[i]), "half-idx", GINT_TO_POINTER(i));
    g_signal_connect(self->btn_half_panes[i], "toggled", G_CALLBACK(on_half_pane_toggled), self);
    gtk_box_append(GTK_BOX(self->half_strip_box), self->btn_half_panes[i]);
  }
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(self->btn_half_panes[1]), TRUE);
  return self->half_strip_box;
}

GtkWidget *
amiga_window_chrome_build_status_bar(KajoAmigaWindow *self)
{
  GtkWidget *sbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_add_css_class(sbar, "kajo-status-bar");
  gtk_widget_add_css_class(sbar, "amiga-status-bar");
  gtk_widget_set_valign(sbar, GTK_ALIGN_CENTER);

  self->mode_pill = gtk_label_new("NORMAL");
  gtk_widget_add_css_class(self->mode_pill, "amiga-mode-pill");
  self->lbl_ws_state = gtk_label_new("Welcome");
  gtk_label_set_xalign(GTK_LABEL(self->lbl_ws_state), 0.0f);
  gtk_label_set_ellipsize(GTK_LABEL(self->lbl_ws_state), PANGO_ELLIPSIZE_END);
  self->lbl_lsp_status = gtk_label_new("LSP: off");
  gtk_widget_add_css_class(self->lbl_lsp_status, "amiga-muted-hint");
  gtk_widget_set_hexpand(self->lbl_ws_state, TRUE);

  self->btn_sel_cycles = gtk_button_new_with_label("⏱ SEL");
  gtk_widget_add_css_class(self->btn_sel_cycles, "amiga-status-btn");
  gtk_widget_set_visible(self->btn_sel_cycles, FALSE);
  g_signal_connect(self->btn_sel_cycles, "clicked", G_CALLBACK(on_status_cycles_clicked), self);

  self->btn_diag_count = gtk_button_new_with_label("");
  gtk_widget_add_css_class(self->btn_diag_count, "amiga-status-btn");
  gtk_widget_set_visible(self->btn_diag_count, FALSE);
  g_signal_connect(self->btn_diag_count, "clicked", G_CALLBACK(on_status_diag_clicked), self);

  self->btn_hunk_status = gtk_button_new_with_label("");
  gtk_widget_add_css_class(self->btn_hunk_status, "amiga-status-btn");
  gtk_widget_set_visible(self->btn_hunk_status, FALSE);
  g_signal_connect(self->btn_hunk_status, "clicked", G_CALLBACK(on_status_hunk_clicked), self);

  self->lbl_cursor = gtk_label_new("Ln 1, Col 1");

  gtk_box_append(GTK_BOX(sbar), self->mode_pill);
  gtk_box_append(GTK_BOX(sbar), self->lbl_ws_state);
  gtk_box_append(GTK_BOX(sbar), self->lbl_lsp_status);
  gtk_box_append(GTK_BOX(sbar), self->btn_sel_cycles);
  gtk_box_append(GTK_BOX(sbar), self->btn_diag_count);
  gtk_box_append(GTK_BOX(sbar), self->btn_hunk_status);
  gtk_box_append(GTK_BOX(sbar), self->lbl_cursor);
  return sbar;
}

void
amiga_window_chrome_show_shortcuts(KajoAmigaWindow *self)
{
  static const KajoShortcutEntry k_amiga_shortcuts[] = {
    { "WINDOW", "Ctrl+Q", "Close Window" },
    { "WINDOW", "Ctrl+W", "Close Active Buffer / Window" },
    { "WINDOW", "Ctrl+,", "Toolchain & ROM Settings" },
    { "WINDOW", "Ctrl+B", "Toggle Left Sidebar" },
    { "WINDOW", "F1", "Keyboard Shortcuts Reference" },
    { "PROJECT", "Ctrl+O / Ctrl+Shift+N", "Open Workspace / New Project" },
    { "PROJECT", "Ctrl+Shift+P", "Open Project Setup (kajo-amiga.toml)" },
    { "PROJECT", "Ctrl+Shift+B / F7", "Build Active Target" },
    { "EDITOR", "Ctrl+F / Ctrl+Shift+F", "Search Workspace Files" },
    { "EDITOR", "Ctrl+G / Alt+D", "Disasm Goto / Toggle Disasm View" },
    { "EDITOR", "K", "Hardware Reference Manual Lookup" },
    { "DEBUGGER", "F5 / Shift+F5 / F6", "Start-Continue / Stop / Pause" },
    { "DEBUGGER", "F9 / F10 / F11 / F12", "Breakpoint / Over / Into / Out" },
  };
  kajo_chrome_show_shortcuts_dialog(GTK_WINDOW(self),
                                    "KAJO AMIGA",
                                    k_amiga_shortcuts,
                                    G_N_ELEMENTS(k_amiga_shortcuts));
}
