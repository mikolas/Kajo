#include "amiga_window_private.h"

#include <string.h>

static bool
is_manifest_basename(const char *base)
{
  return base && (g_strcmp0(base, "kajo-amiga.toml") == 0 ||
                  g_strcmp0(base, ".kajo-amiga.toml") == 0);
}

static bool
query_project_manifest_stamp(const char *root_dir,
                             guint64    *out_mtime_sec,
                             guint32    *out_mtime_usec,
                             goffset    *out_size)
{
  if (!root_dir || !root_dir[0]) return false;

  g_autofree char *primary = g_build_filename(root_dir, "kajo-amiga.toml", NULL);
  g_autofree char *alias = g_build_filename(root_dir, ".kajo-amiga.toml", NULL);
  const char *path = g_file_test(primary, G_FILE_TEST_IS_REGULAR) ? primary
                   : g_file_test(alias, G_FILE_TEST_IS_REGULAR) ? alias : NULL;
  if (!path) return false;

  g_autoptr(GFile) f = g_file_new_for_path(path);
  g_autoptr(GFileInfo) info = g_file_query_info(
      f,
      G_FILE_ATTRIBUTE_TIME_MODIFIED "," G_FILE_ATTRIBUTE_TIME_MODIFIED_USEC ","
      G_FILE_ATTRIBUTE_STANDARD_SIZE,
      G_FILE_QUERY_INFO_NONE, NULL, NULL);
  if (!info) return false;

  if (out_mtime_sec) {
    *out_mtime_sec = g_file_info_get_attribute_uint64(info, G_FILE_ATTRIBUTE_TIME_MODIFIED);
  }
  if (out_mtime_usec) {
    *out_mtime_usec = g_file_info_get_attribute_uint32(info, G_FILE_ATTRIBUTE_TIME_MODIFIED_USEC);
  }
  if (out_size) {
    *out_size = g_file_info_get_size(info);
  }
  return true;
}

void
amiga_window_record_manifest_stamp(KajoAmigaWindow *self)
{
  if (!self) return;
  self->manifest_stamp_valid = false;
  if (!self->project || !self->project->root_dir) return;

  guint64 sec = 0;
  guint32 usec = 0;
  goffset sz = 0;
  if (query_project_manifest_stamp(self->project->root_dir, &sec, &usec, &sz)) {
    self->manifest_mtime_sec = sec;
    self->manifest_mtime_usec = usec;
    self->manifest_size = sz;
    self->manifest_stamp_valid = true;
  }
}

bool
amiga_window_manifest_changed_on_disk(KajoAmigaWindow *self)
{
  if (!self || !self->project || !self->project->root_dir) return false;

  guint64 sec = 0;
  guint32 usec = 0;
  goffset sz = 0;
  bool exists = query_project_manifest_stamp(self->project->root_dir, &sec, &usec, &sz);
  if (!exists) return false;
  if (!self->manifest_stamp_valid) return true;
  return sec != self->manifest_mtime_sec ||
         usec != self->manifest_mtime_usec ||
         sz != self->manifest_size;
}

bool
amiga_window_is_project_manifest_path(KajoAmigaWindow *self, const char *path)
{
  if (!self || !self->project || !self->project->root_dir || !path || !path[0]) return false;

  g_autofree char *base = g_path_get_basename(path);
  if (!is_manifest_basename(base)) return false;

  g_autofree char *dir = g_path_get_dirname(path);
  g_autoptr(GFile) f_dir = g_file_new_for_path(dir);
  g_autoptr(GFile) f_root = g_file_new_for_path(self->project->root_dir);
  return g_file_equal(f_dir, f_root);
}

bool
amiga_window_reload_project_manifest(KajoAmigaWindow *self,
                                     bool             force,
                                     const char      *toast_msg)
{
  if (!self || !self->project || !self->project->root_dir) return false;

  g_clear_handle_id(&self->manifest_reload_timer_id, g_source_remove);

  if (!force && !amiga_window_manifest_changed_on_disk(self)) {
    return true;
  }

  g_autofree char *root_dir = g_strdup(self->project->root_dir);
  const AmigaTarget *cur_t = amiga_window_get_selected_target(self);
  const AmigaHwProfile *cur_p = amiga_window_get_selected_profile(self);
  g_autofree char *prev_target = (cur_t && cur_t->name) ? g_strdup(cur_t->name) : NULL;
  g_autofree char *prev_profile = (cur_p && cur_p->id) ? g_strdup(cur_p->id) : NULL;

  g_autoptr(GError) err = NULL;
  AmigaProject *reloaded = amiga_project_load_dir(root_dir, &err);
  if (!reloaded) {
    g_autofree char *msg = g_strdup_printf(
        "⚠ kajo-amiga.toml error: %s",
        (err && err->message) ? err->message : "failed to reload manifest");
    amiga_window_show_toast(self, msg);
    return false;
  }

  g_clear_pointer(&self->project, amiga_project_free);
  self->project = reloaded;
  amiga_window_record_manifest_stamp(self);

  amiga_window_populate_project_dropdowns_keep(self, prev_target, prev_profile);
  amiga_project_setup_view_bind(self->setup_view, self->project, self->toolchain);

  if (self->lbl_ws_state) {
    gtk_label_set_text(GTK_LABEL(self->lbl_ws_state),
                       self->project->name ? self->project->name : root_dir);
  }
  if (self->project->hrm_dir && self->project->hrm_dir[0]) {
    g_autofree char *abs_hrm = g_path_is_absolute(self->project->hrm_dir)
                                   ? g_strdup(self->project->hrm_dir)
                                   : g_build_filename(self->project->root_dir,
                                                      self->project->hrm_dir, NULL);
    amiga_hrm_view_set_hrm_dir(self->hrm_view, abs_hrm);
  }
  const AmigaTarget *sel_t = amiga_window_get_selected_target(self);
  if (sel_t && sel_t->bitplane_symbol && self->bpl_view) {
    amiga_bitplane_view_set_symbol_hint(self->bpl_view, sel_t->bitplane_symbol);
  }

  amiga_project_write_compile_commands(self->project, self->toolchain, NULL);
  amiga_window_debug_reload_symbols(self);
  amiga_window_lsp_sync_project(self);
  amiga_window_sync_compat_badge(self);

  amiga_window_show_toast(self, toast_msg ? toast_msg : "↻ Reloaded kajo-amiga.toml");
  return true;
}

static gboolean
on_manifest_reload_timeout(gpointer ud)
{
  KajoAmigaWindow *self = KAJO_AMIGA_WINDOW(ud);
  self->manifest_reload_timer_id = 0;
  if (amiga_window_manifest_changed_on_disk(self)) {
    amiga_window_reload_project_manifest(self, true,
                                         "↻ Reloaded kajo-amiga.toml + compile_commands.json");
  }
  return G_SOURCE_REMOVE;
}

static void
on_manifest_dir_changed(GFileMonitor     *mon G_GNUC_UNUSED,
                        GFile            *file,
                        GFile            *other_file,
                        GFileMonitorEvent ev,
                        gpointer          ud)
{
  KajoAmigaWindow *self = KAJO_AMIGA_WINDOW(ud);
  if (!self || !self->project) return;

  switch (ev) {
  case G_FILE_MONITOR_EVENT_CHANGED:
  case G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT:
  case G_FILE_MONITOR_EVENT_CREATED:
  case G_FILE_MONITOR_EVENT_MOVED_IN:
  case G_FILE_MONITOR_EVENT_RENAMED:
    break;
  default:
    return;
  }

  g_autofree char *base1 = file ? g_file_get_basename(file) : NULL;
  g_autofree char *base2 = other_file ? g_file_get_basename(other_file) : NULL;
  if (!is_manifest_basename(base1) && !is_manifest_basename(base2)) return;

  g_clear_handle_id(&self->manifest_reload_timer_id, g_source_remove);
  self->manifest_reload_timer_id = g_timeout_add(150, on_manifest_reload_timeout, self);
}

void
amiga_window_stop_manifest_monitor(KajoAmigaWindow *self)
{
  if (!self) return;
  g_clear_handle_id(&self->manifest_reload_timer_id, g_source_remove);
  if (self->manifest_monitor) {
    g_file_monitor_cancel(self->manifest_monitor);
    g_clear_object(&self->manifest_monitor);
  }
  self->manifest_stamp_valid = false;
}

void
amiga_window_start_manifest_monitor(KajoAmigaWindow *self)
{
  if (!self) return;
  amiga_window_stop_manifest_monitor(self);
  if (!self->project || !self->project->root_dir) return;

  amiga_window_record_manifest_stamp(self);

  g_autoptr(GFile) dir = g_file_new_for_path(self->project->root_dir);
  GFileMonitor *mon = g_file_monitor_directory(dir, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
  if (!mon) return;

  self->manifest_monitor = mon;
  g_signal_connect_object(mon, "changed", G_CALLBACK(on_manifest_dir_changed), self, 0);
}
