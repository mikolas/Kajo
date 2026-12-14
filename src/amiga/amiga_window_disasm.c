#include "amiga_hunk_disasm.h"
#include "amiga_window_private.h"

#include <glib/gstdio.h>
#include <stdio.h>
#include <string.h>

typedef struct {
  GWeakRef          weak;
  char             *elf_path;
  char             *exe_path;
  char             *objdump_bin;
  char             *display_path;
  bool              is_elf;
  AmigaSymbolTable *symbols_snapshot;
  AmigaHunkInfo    *hunk_info;
  char             *elf_text;
  GPtrArray        *sec_texts; /* char* per hunk section (may contain NULL) */
  GPtrArray        *rows;      /* AmigaDisasmRow* parsed on worker thread */
  char             *err_msg;
} OfflineDisasmJob;

static void
offline_disasm_job_free(OfflineDisasmJob *job)
{
  if (!job) return;
  g_weak_ref_clear(&job->weak);
  g_free(job->elf_path);
  g_free(job->exe_path);
  g_free(job->objdump_bin);
  g_free(job->display_path);
  g_clear_pointer(&job->symbols_snapshot, amiga_symbols_free);
  g_clear_pointer(&job->hunk_info, amiga_hunk_info_free);
  g_free(job->elf_text);
  g_clear_pointer(&job->sec_texts, g_ptr_array_unref);
  g_clear_pointer(&job->rows, g_ptr_array_unref);
  g_free(job->err_msg);
  g_free(job);
}

static char *
resolve_rel_to_project(KajoAmigaWindow *self, const char *path)
{
  if (!path || !path[0]) return NULL;
  if (g_path_is_absolute(path)) return g_strdup(path);
  const char *root = (self->project && self->project->root_dir) ? self->project->root_dir : ".";
  return g_build_filename(root, path, NULL);
}

static bool
file_starts_with_elf_magic(const char *path)
{
  if (!path || !g_file_test(path, G_FILE_TEST_IS_REGULAR)) return false;
  FILE *fp = fopen(path, "rb");
  if (!fp) return false;
  uint8_t mag[4] = {0};
  size_t n = fread(mag, 1, 4, fp);
  fclose(fp);
  return n == 4 && mag[0] == 0x7Fu && mag[1] == 'E' && mag[2] == 'L' && mag[3] == 'F';
}

static char *
run_objdump_sync_in_worker(const char *const *argv,
                           GCancellable      *cancellable,
                           GError           **error)
{
  g_autoptr(GSubprocess) proc = g_subprocess_newv(
      argv, G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_MERGE, error);
  if (!proc) return NULL;
  g_autofree char *out = NULL;
  if (!g_subprocess_communicate_utf8(proc, NULL, cancellable, &out, NULL, error)) {
    return NULL;
  }
  return g_steal_pointer(&out);
}

static void
offline_disasm_worker(GTask        *task,
                      gpointer      source_object G_GNUC_UNUSED,
                      gpointer      task_data,
                      GCancellable *cancellable)
{
  OfflineDisasmJob *job = task_data;
  GError *err = NULL;

  if (job->exe_path && g_file_test(job->exe_path, G_FILE_TEST_IS_REGULAR)) {
    g_autoptr(GError) herr = NULL;
    if (!amiga_hunk_inspect(job->exe_path, &job->hunk_info, &herr) && !job->is_elf) {
      job->err_msg = g_strdup(herr ? herr->message : "Failed to parse Hunk binary");
    }
  }

  if (g_cancellable_set_error_if_cancelled(cancellable, &err)) {
    g_task_return_error(task, err);
    return;
  }

  if (job->is_elf && job->elf_path) {
    if (!job->objdump_bin || !job->objdump_bin[0]) {
      job->err_msg = g_strdup("m68k-amiga-elf-objdump not found in toolchain");
    } else {
      const char *argv[] = { job->objdump_bin, "--disassemble", "-l", job->elf_path, NULL };
      g_autoptr(GError) oerr = NULL;
      job->elf_text = run_objdump_sync_in_worker(argv, cancellable, &oerr);
      if (oerr) {
        if (g_error_matches(oerr, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
          g_task_return_error(task, g_steal_pointer(&oerr));
          return;
        }
        job->err_msg = g_strdup(oerr->message);
      }
    }
  } else if (job->hunk_info && job->hunk_info->sections) {
    job->sec_texts = g_ptr_array_new_with_free_func(g_free);
    for (guint i = 0; i < job->hunk_info->sections->len; i++) {
      if (g_cancellable_set_error_if_cancelled(cancellable, &err)) {
        g_task_return_error(task, err);
        return;
      }
      const AmigaHunkSection *sec = g_ptr_array_index(job->hunk_info->sections, i);
      char *sec_out = NULL;
      if (sec->kind == AMIGA_HUNK_KIND_CODE && sec->data && sec->data_len > 0 &&
          job->objdump_bin && job->objdump_bin[0]) {
        g_autofree char *tmp_path = NULL;
        g_autoptr(GError) terr = NULL;
        int fd = g_file_open_tmp("kajo-hunk-XXXXXX.bin", &tmp_path, &terr);
        if (fd >= 0) {
          g_close(fd, NULL);
          if (g_file_set_contents(tmp_path, (const char *)sec->data, (gssize)sec->data_len, &terr)) {
            const char *argv[] = {
              job->objdump_bin, "-D", "-b", "binary", "-m", "m68k:68000", tmp_path, NULL
            };
            g_autoptr(GError) oerr = NULL;
            sec_out = run_objdump_sync_in_worker(argv, cancellable, &oerr);
            if (oerr && g_error_matches(oerr, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
              g_unlink(tmp_path);
              g_task_return_error(task, g_steal_pointer(&oerr));
              return;
            }
          }
          g_unlink(tmp_path);
        }
      }
      g_ptr_array_add(job->sec_texts, sec_out);
    }
    if (!job->objdump_bin || !job->objdump_bin[0]) {
      job->err_msg = g_strdup("m68k-amiga-elf-objdump missing — showing Hunk metadata + DATA only");
    }
  }

  if (g_cancellable_set_error_if_cancelled(cancellable, &err)) {
    g_task_return_error(task, err);
    return;
  }

  if (job->is_elf && job->elf_text && job->elf_text[0]) {
    amiga_disasm_parse_objdump_elf_cancellable(
        job->elf_text, job->hunk_info, job->symbols_snapshot, cancellable, &job->rows);
    g_clear_pointer(&job->elf_text, g_free);
  } else if (job->hunk_info) {
    const char *const *arr = job->sec_texts ? (const char *const *)job->sec_texts->pdata : NULL;
    guint narr = job->sec_texts ? job->sec_texts->len : 0u;
    amiga_disasm_parse_objdump_hunk_cancellable(
        job->hunk_info, arr, narr, job->symbols_snapshot, cancellable, &job->rows);
    g_clear_pointer(&job->sec_texts, g_ptr_array_unref);
  }

  if (g_cancellable_set_error_if_cancelled(cancellable, &err)) {
    g_clear_pointer(&job->rows, g_ptr_array_unref);
    g_task_return_error(task, err);
    return;
  }

  g_task_return_boolean(task, TRUE);
}

static void
append_info_header(GPtrArray *rows, const char *text)
{
  AmigaDisasmRow *r = g_new0(AmigaDisasmRow, 1);
  r->is_header = true;
  r->header_text = g_strdup(text);
  g_ptr_array_add(rows, r);
}

static void
on_offline_disasm_done(GObject      *src G_GNUC_UNUSED,
                       GAsyncResult *res,
                       gpointer      ud)
{
  OfflineDisasmJob *job = ud;
  g_autoptr(GError) err = NULL;
  g_task_propagate_boolean(G_TASK(res), &err);
  g_autoptr(KajoAmigaWindow) self = g_weak_ref_get(&job->weak);
  if (!self || (err && g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED))) {
    return;
  }

  bool is_live = (self->session_state == AMIGA_SESSION_RUNNING ||
                  self->session_state == AMIGA_SESSION_PAUSED ||
                  self->session_state == AMIGA_SESSION_ATTACH);
  if (is_live || !self->disasm_view) {
    return;
  }

  g_autoptr(GPtrArray) rows = g_steal_pointer(&job->rows);
  if (!rows) {
    rows = g_ptr_array_new_with_free_func((GDestroyNotify)amiga_disasm_row_free);
  }
  if (job->err_msg && job->err_msg[0]) {
    append_info_header(rows, job->err_msg);
  } else if (err) {
    append_info_header(rows, err->message);
  } else if (rows->len == 0) {
    append_info_header(rows, "No disassemblable sections found");
  }

  amiga_disasm_view_set_offline_mode(self->disasm_view, true, job->display_path);
  amiga_disasm_view_set_rows(self->disasm_view, rows, UINT32_MAX, self->bp_addrs);
}

void
amiga_window_load_offline_disasm(KajoAmigaWindow *self, const char *explicit_path)
{
  if (!self || !self->disasm_view) return;
  if (explicit_path && explicit_path[0] && g_strcmp0(self->offline_disasm_path, explicit_path) != 0) {
    g_free(self->offline_disasm_path);
    self->offline_disasm_path = g_strdup(explicit_path);
  }
  const char *chosen = (explicit_path && explicit_path[0]) ? explicit_path : self->offline_disasm_path;

  g_autofree char *elf_abs = NULL;
  g_autofree char *exe_abs = NULL;
  bool prefer_elf = false;

  if (chosen && chosen[0]) {
    if (file_starts_with_elf_magic(chosen)) {
      prefer_elf = true;
      elf_abs = g_strdup(chosen);
      if (g_str_has_suffix(chosen, ".elf")) {
        g_autofree char *stem = g_strndup(chosen, strlen(chosen) - 4u);
        g_autofree char *cand = g_strconcat(stem, ".exe", NULL);
        if (g_file_test(cand, G_FILE_TEST_IS_REGULAR)) exe_abs = g_steal_pointer(&cand);
      }
    } else {
      prefer_elf = false;
      exe_abs = g_strdup(chosen);
    }
  } else if (self->project) {
    const AmigaTarget *t = amiga_window_get_selected_target(self);
    if (t) {
      g_autofree char *elf_rel = (t->elf_path && t->elf_path[0])
                                     ? g_strdup(t->elf_path)
                                     : g_strdup_printf("out/%s.elf", t->name);
      g_autofree char *exe_rel = (t->exe_path && t->exe_path[0])
                                     ? g_strdup(t->exe_path)
                                     : g_strdup_printf("out/%s.exe", t->name);
      g_autofree char *cand_elf = resolve_rel_to_project(self, elf_rel);
      g_autofree char *cand_exe = resolve_rel_to_project(self, exe_rel);
      if (cand_elf && g_file_test(cand_elf, G_FILE_TEST_IS_REGULAR)) elf_abs = g_steal_pointer(&cand_elf);
      if (cand_exe && g_file_test(cand_exe, G_FILE_TEST_IS_REGULAR)) exe_abs = g_steal_pointer(&cand_exe);
      prefer_elf = (elf_abs != NULL);
    }
  }

  if (!elf_abs && !exe_abs) {
    g_autoptr(GPtrArray) empty = g_ptr_array_new_with_free_func((GDestroyNotify)amiga_disasm_row_free);
    append_info_header(empty, "No built .elf or Hunk .exe found — run 🔨 BUILD (Ctrl+B) or click 📂 OPEN HUNK…");
    amiga_disasm_view_set_offline_mode(self->disasm_view, true, NULL);
    amiga_disasm_view_set_rows(self->disasm_view, empty, UINT32_MAX, self->bp_addrs);
    return;
  }

  if (self->disasm_cancel) {
    g_cancellable_cancel(self->disasm_cancel);
    g_clear_object(&self->disasm_cancel);
  }
  self->disasm_cancel = g_cancellable_new();

  OfflineDisasmJob *job = g_new0(OfflineDisasmJob, 1);
  g_weak_ref_init(&job->weak, self);
  job->elf_path = g_steal_pointer(&elf_abs);
  job->exe_path = g_steal_pointer(&exe_abs);
  job->is_elf = prefer_elf;
  job->display_path = g_strdup(prefer_elf ? job->elf_path : job->exe_path);
  job->symbols_snapshot = self->symbols ? amiga_symbols_clone(self->symbols) : NULL;
  if (self->toolchain && self->toolchain->m68k_elf_objdump && self->toolchain->m68k_elf_objdump[0]) {
    job->objdump_bin = g_strdup(self->toolchain->m68k_elf_objdump);
  } else {
    job->objdump_bin = g_find_program_in_path("m68k-amiga-elf-objdump");
  }

  GTask *task = g_task_new(NULL, self->disasm_cancel, on_offline_disasm_done, job);
  g_task_set_task_data(task, job, (GDestroyNotify)offline_disasm_job_free);
  g_task_run_in_thread(task, offline_disasm_worker);
  g_object_unref(task);
}

static void
on_open_hunk_dialog_done(GObject *src, GAsyncResult *res, gpointer ud)
{
  GWeakRef *weak = ud;
  g_autoptr(GError) err = NULL;
  g_autoptr(GFile) f = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(src), res, &err);
  g_autoptr(KajoAmigaWindow) self = g_weak_ref_get(weak);
  g_weak_ref_clear(weak);
  g_free(weak);
  if (!self || !f || (err && g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED))) return;
  g_autofree char *p = g_file_get_path(f);
  if (p) amiga_window_load_offline_disasm(self, p);
}

void
amiga_window_act_open_hunk(KajoAmigaWindow *self)
{
  if (!self) return;
  g_autoptr(GtkFileDialog) dlg = gtk_file_dialog_new();
  gtk_file_dialog_set_title(dlg, "Open Amiga Hunk / ELF Binary");

  g_autoptr(GListStore) filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
  g_autoptr(GtkFileFilter) f_bin = gtk_file_filter_new();
  gtk_file_filter_set_name(f_bin, "Amiga Hunk & ELF Binaries (*.exe, *.elf, *.hunk)");
  gtk_file_filter_add_pattern(f_bin, "*.exe");
  gtk_file_filter_add_pattern(f_bin, "*.elf");
  gtk_file_filter_add_pattern(f_bin, "*.hunk");
  g_list_store_append(filters, f_bin);
  g_autoptr(GtkFileFilter) f_all = gtk_file_filter_new();
  gtk_file_filter_set_name(f_all, "All Files");
  gtk_file_filter_add_pattern(f_all, "*");
  g_list_store_append(filters, f_all);
  gtk_file_dialog_set_filters(dlg, G_LIST_MODEL(filters));

  if (self->project && self->project->root_dir) {
    g_autofree char *out_d = g_build_filename(self->project->root_dir, "out", NULL);
    const char *init_dir = g_file_test(out_d, G_FILE_TEST_IS_DIR) ? out_d : self->project->root_dir;
    g_autoptr(GFile) folder = g_file_new_for_path(init_dir);
    gtk_file_dialog_set_initial_folder(dlg, folder);
  }

  GWeakRef *weak = g_new0(GWeakRef, 1);
  g_weak_ref_init(weak, self);
  gtk_file_dialog_open(dlg, GTK_WINDOW(self), NULL, on_open_hunk_dialog_done, weak);
}

static void
on_disasm_jump_source_cb(AmigaDisasmView *v G_GNUC_UNUSED,
                          const char      *file,
                          uint32_t         line,
                          gpointer         ud)
{
  KajoAmigaWindow *self = KAJO_AMIGA_WINDOW(ud);
  if (!file || line == 0) return;
  g_autofree char *resolved = NULL;
  if (g_file_test(file, G_FILE_TEST_IS_REGULAR)) {
    resolved = g_strdup(file);
  } else if (self->project && self->project->root_dir) {
    resolved = g_build_filename(self->project->root_dir, file, NULL);
  }
  if (resolved && g_file_test(resolved, G_FILE_TEST_IS_REGULAR)) {
    amiga_window_open_file_at_line(self, resolved, line);
  } else {
    g_autofree char *msg = g_strdup_printf("Source file not found: %s", file);
    amiga_window_show_toast(self, msg);
  }
}

static void
on_disasm_open_hunk_cb(AmigaDisasmView *v G_GNUC_UNUSED, gpointer ud)
{
  amiga_window_act_open_hunk(KAJO_AMIGA_WINDOW(ud));
}

static void
on_disasm_reload_offline_cb(AmigaDisasmView *v G_GNUC_UNUSED, gpointer ud)
{
  KajoAmigaWindow *self = KAJO_AMIGA_WINDOW(ud);
  amiga_window_load_offline_disasm(self, self->offline_disasm_path);
}

void
amiga_window_disasm_fill_callbacks(AmigaDisasmCallbacks *cbs)
{
  if (!cbs) return;
  cbs->jump_source = on_disasm_jump_source_cb;
  cbs->open_hunk = on_disasm_open_hunk_cb;
  cbs->reload_offline = on_disasm_reload_offline_cb;
}

void
kajo_amiga_window_open_disasm_file(KajoAmigaWindow *self, const char *file_path)
{
  g_return_if_fail(KAJO_IS_AMIGA_WINDOW(self));
  if (!file_path || !file_path[0]) return;

  g_free(self->offline_disasm_path);
  self->offline_disasm_path = g_strdup(file_path);

  if (self->session_state == AMIGA_SESSION_WELCOME) {
    self->user_sidebar_open = false;
    amiga_window_apply_session_state(self, AMIGA_SESSION_EDIT);
    g_autofree char *bn = g_path_get_basename(file_path);
    gtk_label_set_text(GTK_LABEL(self->lbl_ws_state), bn);
  }
  amiga_window_switch_center_page(self, "disasm");
}
