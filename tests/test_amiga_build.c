#include "../src/amiga/amiga_build.h"

#include <glib.h>
#include <glib/gstdio.h>
#include <string.h>
#include <sys/stat.h>
#include <utime.h>

static void
rm_rf(const char *path)
{
  if (!path || !g_file_test(path, G_FILE_TEST_EXISTS)) {
    return;
  }
  if (g_file_test(path, G_FILE_TEST_IS_DIR)) {
    GDir *d = g_dir_open(path, 0, NULL);
    if (d) {
      const char *name;
      while ((name = g_dir_read_name(d)) != NULL) {
        g_autofree char *child = g_build_filename(path, name, NULL);
        rm_rf(child);
      }
      g_dir_close(d);
    }
    g_rmdir(path);
  } else {
    g_unlink(path);
  }
}

static void
test_depfile_and_mtime_rebuild(void)
{
  const char *dep =
      "build/main.o: src/main.c \\\n"
      "  include/custom.h include/exec/types.h \\\n"
      "  include/my\\ header.h\n";

  g_autoptr(GPtrArray) deps = NULL;
  g_assert_true(amiga_build_parse_depfile(dep, &deps));
  g_assert_cmpuint(deps->len, ==, 4);
  g_assert_cmpstr((const char *)g_ptr_array_index(deps, 0), ==, "src/main.c");
  g_assert_cmpstr((const char *)g_ptr_array_index(deps, 1), ==, "include/custom.h");
  g_assert_cmpstr((const char *)g_ptr_array_index(deps, 3), ==, "include/my header.h");

  g_autoptr(GError) err = NULL;
  g_autofree char *tmp = g_dir_make_tmp("kajo-amiga-mtime-XXXXXX", &err);
  g_assert_no_error(err);

  g_autofree char *src = g_build_filename(tmp, "main.c", NULL);
  g_autofree char *obj = g_build_filename(tmp, "main.o", NULL);
  g_assert_true(g_file_set_contents(src, "int x;\n", -1, &err));

  /* Missing output triggers rebuild */
  const char *inputs[] = { src };
  g_assert_true(amiga_build_needs_rebuild(obj, inputs, 1));

  /* Output newer than input skips rebuild */
  g_assert_true(g_file_set_contents(obj, "OBJ", -1, &err));
  struct utimbuf ut_src = { .actime = 1700000000, .modtime = 1700000000 };
  struct utimbuf ut_obj = { .actime = 1700000100, .modtime = 1700000100 };
  g_assert_cmpint(utime(src, &ut_src), ==, 0);
  g_assert_cmpint(utime(obj, &ut_obj), ==, 0);
  g_assert_false(amiga_build_needs_rebuild(obj, inputs, 1));

  /* Touched input triggers rebuild */
  struct utimbuf ut_src_new = { .actime = 1700000200, .modtime = 1700000200 };
  g_assert_cmpint(utime(src, &ut_src_new), ==, 0);
  g_assert_true(amiga_build_needs_rebuild(obj, inputs, 1));

  rm_rf(tmp);
}

static void
test_diagnostics_and_stage_dh0(void)
{
  AmigaBuildDiag d = {0};

  /* GCC error */
  g_assert_true(amiga_build_parse_diagnostic(
      "src/main.c:42:13: error: expected ';' before '}' token", &d));
  g_assert_cmpstr(d.file, ==, "src/main.c");
  g_assert_cmpuint(d.line, ==, 42);
  g_assert_cmpuint(d.col, ==, 13);
  g_assert_cmpint(d.severity, ==, AMIGA_DIAG_ERROR);
  g_free(d.file);
  g_free(d.message);
  memset(&d, 0, sizeof(d));

  /* GCC warning without column */
  g_assert_true(amiga_build_parse_diagnostic(
      "src/copper.c:10: warning: unused variable 'i'", &d));
  g_assert_cmpstr(d.file, ==, "src/copper.c");
  g_assert_cmpuint(d.line, ==, 10);
  g_assert_cmpint(d.severity, ==, AMIGA_DIAG_WARNING);
  g_free(d.file);
  g_free(d.message);
  memset(&d, 0, sizeof(d));

  /* vasmm68k_mot error */
  g_assert_true(amiga_build_parse_diagnostic(
      "error 2 in line 17 of \"src/irq.s\": unknown mnemonic <badop>", &d));
  g_assert_cmpstr(d.file, ==, "src/irq.s");
  g_assert_cmpuint(d.line, ==, 17);
  g_assert_cmpint(d.severity, ==, AMIGA_DIAG_ERROR);
  g_free(d.file);
  g_free(d.message);

  /* Stage DH0 */
  g_autoptr(GError) err = NULL;
  g_autofree char *tmp = g_dir_make_tmp("kajo-amiga-dh0-XXXXXX", &err);
  g_assert_no_error(err);

  g_autofree char *proj_dir = g_build_filename(tmp, "proj", NULL);
  g_autofree char *dh0_dir = g_build_filename(tmp, "dh0", NULL);
  g_mkdir_with_parents(proj_dir, 0755);

  g_autofree char *exe = g_build_filename(proj_dir, "demo.exe", NULL);
  g_assert_true(g_file_set_contents(exe, "HUNK", -1, &err));

  AmigaProject *proj = amiga_project_new();
  proj->root_dir = g_strdup(proj_dir);
  AmigaTarget *t = amiga_target_new("demo");
  t->kind = AMIGA_TARGET_EXE_DH0;
  t->startup_sequence = g_strdup("c/demo.exe\n");
  g_ptr_array_add(proj->targets, t);

  g_assert_true(amiga_build_stage_dh0(proj, t, exe, dh0_dir, &err));
  g_assert_no_error(err);

  g_autofree char *st_exe = g_build_filename(dh0_dir, "demo.exe", NULL);
  g_autofree char *st_seq = g_build_filename(dh0_dir, "s", "startup-sequence", NULL);
  g_assert_true(g_file_test(st_exe, G_FILE_TEST_EXISTS));
  g_assert_true(g_file_test(st_seq, G_FILE_TEST_EXISTS));

  amiga_project_free(proj);
  rm_rf(tmp);
}

static void
on_build_done(GObject *src G_GNUC_UNUSED, GAsyncResult *res, gpointer user_data)
{
  GAsyncResult **out = user_data;
  *out = g_object_ref(res);
}

static void
test_async_external_build_success_fail_and_cancel(void)
{
  g_autoptr(GError) err = NULL;
  g_autofree char *tmp = g_dir_make_tmp("kajo-amiga-async-XXXXXX", &err);
  g_assert_no_error(err);

  /* 1. Passing external build command with {target} expansion & DH0 staging */
  AmigaProject *proj = amiga_project_new();
  proj->root_dir = g_strdup(tmp);
  proj->build_mode = AMIGA_BUILD_EXTERNAL;
  proj->pre_build_cmd = g_strdup("printf PRE > pre.txt");
  proj->build_cmd = g_strdup("mkdir -p build && printf HUNK > build/{target}.exe && echo built {file_stem}");
  proj->post_build_cmd = g_strdup("printf POST > post.txt");

  AmigaTarget *t = amiga_target_new("out");
  t->kind = AMIGA_TARGET_EXE_DH0;
  t->exe_path = g_strdup("build/out.exe");
  g_ptr_array_add(proj->targets, t);

  g_autofree char *stage = g_build_filename(tmp, "stage", NULL);
  GAsyncResult *res = NULL;
  amiga_build_run_async(proj, t, NULL, stage, NULL, on_build_done, &res);
  while (res == NULL) {
    g_main_context_iteration(NULL, TRUE);
  }
  AmigaBuildResult *br = amiga_build_run_finish(res, &err);
  g_clear_object(&res);
  g_assert_no_error(err);
  g_assert_nonnull(br);
  g_assert_true(br->success);
  g_assert_nonnull(strstr(br->log_text, "built out"));
  g_autofree char *pre_f = g_build_filename(tmp, "pre.txt", NULL);
  g_autofree char *post_f = g_build_filename(tmp, "post.txt", NULL);
  g_autofree char *dh0_exe = g_build_filename(stage, "dh0", "out.exe", NULL);
  g_assert_true(g_file_test(pre_f, G_FILE_TEST_EXISTS));
  g_assert_true(g_file_test(post_f, G_FILE_TEST_EXISTS));
  g_assert_true(g_file_test(dh0_exe, G_FILE_TEST_EXISTS));
  amiga_build_result_free(br);
  g_clear_pointer(&proj->pre_build_cmd, g_free);
  g_clear_pointer(&proj->post_build_cmd, g_free);

  /* 2. Failing external build command emits diagnostic */
  g_free(proj->build_cmd);
  proj->build_cmd = g_strdup("echo 'src/bad.c:9:2: error: undefined symbol' >&2; exit 2");
  amiga_build_run_async(proj, t, NULL, tmp, NULL, on_build_done, &res);
  while (res == NULL) {
    g_main_context_iteration(NULL, TRUE);
  }
  br = amiga_build_run_finish(res, &err);
  g_clear_object(&res);
  g_assert_no_error(err);
  g_assert_nonnull(br);
  g_assert_false(br->success);
  g_assert_cmpuint(br->diagnostics->len, >=, 1);
  AmigaBuildDiag *d0 = g_ptr_array_index(br->diagnostics, 0);
  g_assert_cmpstr(d0->file, ==, "src/bad.c");
  g_assert_cmpuint(d0->line, ==, 9);
  amiga_build_result_free(br);

  /* 3. Native build DAG planning checks: single_asm, flat_bin (elf2bin) & split C/ASM includes */
  proj->build_mode = AMIGA_BUILD_NATIVE;
  g_autofree char *src_dir = g_build_filename(tmp, "src", NULL);
  g_mkdir_with_parents(src_dir, 0755);
  g_autofree char *main_s = g_build_filename(src_dir, "main.s", NULL);
  g_autofree char *sub_c = g_build_filename(src_dir, "sub.c", NULL);
  g_assert_true(g_file_set_contents(main_s, "\trts\n", -1, &err));
  g_assert_true(g_file_set_contents(sub_c, "int f(void){return 0;}\n", -1, &err));
  g_ptr_array_add(t->sources, g_strdup("src/main.s"));
  t->toolchain = AMIGA_TOOLCHAIN_SINGLE_ASM;

  g_autofree char *fake_vasm = g_build_filename(tmp, "vasmm68k_mot", NULL);
  g_assert_true(g_file_set_contents(fake_vasm, "#!/bin/sh\nexit 0\n", -1, &err));
  g_chmod(fake_vasm, 0755);

  const char *extra_bins[] = { tmp, NULL };
  AmigaToolchainStatus *tc = amiga_project_probe_toolchain_ex(extra_bins, "/c/sys_inc", "/asm/ndk_i");
  g_autoptr(GPtrArray) steps = NULL;
  g_assert_true(amiga_build_plan_steps(proj, t, tc, tmp, &steps, &err));
  g_assert_no_error(err);
  g_assert_cmpuint(steps->len, >=, 1);
  AmigaBuildStep *s0 = g_ptr_array_index(steps, 0);
  g_assert_cmpstr(s0->out_artifact, ==, "build/out.exe");
  g_clear_pointer(&steps, g_ptr_array_unref);

  t->kind = AMIGA_TARGET_FLAT_BIN;
  t->toolchain = AMIGA_TOOLCHAIN_ELF2BIN;
  t->entry_symbol = g_strdup("_start");
  t->load_addr = 0x10000u;
  t->bin_path = g_strdup("out/part.bin");
  g_ptr_array_add(t->sources, g_strdup("src/sub.c"));
  g_assert_true(amiga_build_plan_steps(proj, t, tc, tmp, &steps, &err));
  g_assert_no_error(err);
  g_assert_cmpuint(steps->len, ==, 4); /* assemble main.s + compile sub.c + ld + objcopy */
  AmigaBuildStep *asm_st = g_ptr_array_index(steps, 0);
  AmigaBuildStep *c_st = g_ptr_array_index(steps, 1);
  bool asm_has_asm = false, asm_has_c = false, c_has_c = false, c_has_asm = false;
  for (guint i = 0; i < asm_st->argv->len; i++) {
    const char *a = g_ptr_array_index(asm_st->argv, i);
    if (g_strcmp0(a, "-I/asm/ndk_i") == 0) asm_has_asm = true;
    if (g_strcmp0(a, "-I/c/sys_inc") == 0) asm_has_c = true;
  }
  for (guint i = 0; i < c_st->argv->len; i++) {
    const char *a = g_ptr_array_index(c_st->argv, i);
    if (g_strcmp0(a, "-I/c/sys_inc") == 0) c_has_c = true;
    if (g_strcmp0(a, "-I/asm/ndk_i") == 0) c_has_asm = true;
  }
  g_assert_true(asm_has_asm);
  g_assert_false(asm_has_c);
  g_assert_true(c_has_c);
  g_assert_false(c_has_asm);
  AmigaBuildStep *last = g_ptr_array_index(steps, 3);
  g_assert_cmpstr(last->out_artifact, ==, "out/part.bin");
  amiga_toolchain_status_free(tc);

  /* 4. Pre-cancelled async call returns G_IO_ERROR_CANCELLED */
  proj->build_mode = AMIGA_BUILD_EXTERNAL;
  g_free(proj->build_cmd);
  proj->build_cmd = g_strdup("sleep 10");
  g_autoptr(GCancellable) cancel = g_cancellable_new();
  g_cancellable_cancel(cancel);
  amiga_build_run_async(proj, t, NULL, tmp, cancel, on_build_done, &res);
  while (res == NULL) {
    g_main_context_iteration(NULL, TRUE);
  }
  br = amiga_build_run_finish(res, &err);
  g_clear_object(&res);
  g_assert_null(br);
  g_assert_error(err, G_IO_ERROR, G_IO_ERROR_CANCELLED);
  g_clear_error(&err);

  amiga_project_free(proj);
  rm_rf(tmp);
}

static void
test_manifest_mtime_invalidates_objects_and_adds_shared_sources(void)
{
  g_autoptr(GError) err = NULL;
  g_autofree char *tmp = g_dir_make_tmp("kajo-amiga-manifest-XXXXXX", &err);
  g_assert_no_error(err);

  g_autofree char *src_dir = g_build_filename(tmp, "src", NULL);
  g_autofree char *sup_dir = g_build_filename(tmp, "support", NULL);
  g_autofree char *obj_dir = g_build_filename(tmp, "obj", NULL);
  g_mkdir_with_parents(src_dir, 0755);
  g_mkdir_with_parents(sup_dir, 0755);
  g_mkdir_with_parents(obj_dir, 0755);

  g_autofree char *main_s = g_build_filename(src_dir, "main.s", NULL);
  g_autofree char *disk_s = g_build_filename(sup_dir, "disk.asm", NULL);
  g_autofree char *manifest = g_build_filename(tmp, "kajo-amiga.toml", NULL);
  g_assert_true(g_file_set_contents(main_s, "\trts\n", -1, &err));
  g_assert_true(g_file_set_contents(disk_s, "\trts\n", -1, &err));

  const char *toml_v1 =
      "[project]\n"
      "name = \"Demo\"\n"
      "build_mode = \"native\"\n"
      "\n"
      "[[target]]\n"
      "name = \"demo\"\n"
      "kind = \"exe_dh0\"\n"
      "toolchain = \"elf2hunk\"\n"
      "sources = [\"src/main.s\"]\n";
  g_assert_true(g_file_set_contents(manifest, toml_v1, -1, &err));

  AmigaProject *p1 = amiga_project_load_dir(tmp, &err);
  g_assert_no_error(err);
  g_assert_nonnull(p1);
  AmigaTarget *t1 = g_ptr_array_index(p1->targets, 0);

  /* Plan once to discover the exact object path, then create a fresh .o newer than src & manifest */
  g_autoptr(GPtrArray) steps1 = NULL;
  g_assert_true(amiga_build_plan_steps(p1, t1, NULL, tmp, &steps1, &err));
  g_assert_no_error(err);
  AmigaBuildStep *c1 = g_ptr_array_index(steps1, 0);
  g_assert_false(c1->skipped_up_to_date);
  g_autofree char *main_obj = g_build_filename(tmp, c1->out_artifact, NULL);
  g_assert_true(g_file_set_contents(main_obj, "OBJ", -1, &err));

  struct utimbuf ut_old = { .actime = 1700000000, .modtime = 1700000000 };
  struct utimbuf ut_obj = { .actime = 1700000100, .modtime = 1700000100 };
  g_assert_cmpint(utime(main_s, &ut_old), ==, 0);
  g_assert_cmpint(utime(manifest, &ut_old), ==, 0);
  g_assert_cmpint(utime(main_obj, &ut_obj), ==, 0);

  g_clear_pointer(&steps1, g_ptr_array_unref);
  g_assert_true(amiga_build_plan_steps(p1, t1, NULL, tmp, &steps1, &err));
  c1 = g_ptr_array_index(steps1, 0);
  g_assert_true(c1->skipped_up_to_date);
  amiga_project_free(p1);

  /* Update kajo-amiga.toml on disk with newer mtime, adding shared_sources + post_build_cmd + 2nd target */
  const char *toml_v2 =
      "[project]\n"
      "name = \"Demo\"\n"
      "build_mode = \"native\"\n"
      "shared_sources = [\"support/disk.asm\"]\n"
      "post_build_cmd = \"echo post-hook\"\n"
      "\n"
      "[[target]]\n"
      "name = \"demo\"\n"
      "kind = \"exe_dh0\"\n"
      "toolchain = \"elf2hunk\"\n"
      "sources = [\"src/main.s\"]\n"
      "\n"
      "[[target]]\n"
      "name = \"loader\"\n"
      "kind = \"flat_bin\"\n"
      "toolchain = \"vasm_bin\"\n"
      "sources = [\"support/disk.asm\"]\n";
  g_assert_true(g_file_set_contents(manifest, toml_v2, -1, &err));
  struct utimbuf ut_new = { .actime = 1700000200, .modtime = 1700000200 };
  g_assert_cmpint(utime(manifest, &ut_new), ==, 0);

  AmigaProject *p2 = amiga_project_load_dir(tmp, &err);
  g_assert_no_error(err);
  g_assert_nonnull(p2);
  g_assert_cmpuint(p2->targets->len, ==, 2);
  g_assert_cmpuint(p2->shared_sources->len, ==, 1);

  AmigaTarget *t2 = g_ptr_array_index(p2->targets, 0);
  g_autoptr(GPtrArray) steps2 = NULL;
  g_assert_true(amiga_build_plan_steps(p2, t2, NULL, tmp, &steps2, &err));
  g_assert_no_error(err);

  bool saw_disk_compile = false;
  bool saw_main_dirty = false;
  bool saw_disk_in_link = false;
  bool saw_post_hook = false;
  for (guint i = 0; i < steps2->len; i++) {
    AmigaBuildStep *st = g_ptr_array_index(steps2, i);
    if (g_strcmp0(st->label, "support/disk.asm") == 0) {
      saw_disk_compile = true;
      g_assert_false(st->skipped_up_to_date);
    }
    if (g_strcmp0(st->label, "src/main.s") == 0) {
      /* Must be marked dirty because kajo-amiga.toml is newer than main.o */
      saw_main_dirty = !st->skipped_up_to_date;
    }
    if (g_strcmp0(st->label, "Link ELF") == 0) {
      for (guint a = 0; a < st->argv->len; a++) {
        const char *arg = g_ptr_array_index(st->argv, a);
        if (strstr(arg, "disk.o") != NULL) saw_disk_in_link = true;
      }
    }
    if (g_strcmp0(st->label, "Post-build hook") == 0) {
      saw_post_hook = true;
    }
  }
  g_assert_true(saw_disk_compile);
  g_assert_true(saw_main_dirty);
  g_assert_true(saw_disk_in_link);
  g_assert_true(saw_post_hook);

  amiga_project_free(p2);
  rm_rf(tmp);
}

static char *
run_planned_shell_step(AmigaBuildStep *step)
{
  g_assert_nonnull(step);
  g_assert_cmpint(step->kind, ==, AMIGA_STEP_SHELL_CMD);
  g_assert_cmpuint(step->argv->len, >=, 3);

  g_ptr_array_add(step->argv, NULL);
  g_autoptr(GError) err = NULL;
  g_autoptr(GSubprocessLauncher) launcher =
      g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE);
  if (step->cwd) {
    g_subprocess_launcher_set_cwd(launcher, step->cwd);
  }
  g_autoptr(GSubprocess) proc =
      g_subprocess_launcher_spawnv(launcher, (const char *const *)step->argv->pdata, &err);
  g_ptr_array_remove_index(step->argv, step->argv->len - 1);
  g_assert_no_error(err);
  g_assert_nonnull(proc);

  char *out_buf = NULL;
  g_autofree char *err_buf = NULL;
  g_assert_true(g_subprocess_communicate_utf8(proc, NULL, NULL, &out_buf, &err_buf, &err));
  g_assert_no_error(err);
  g_assert_true(g_subprocess_get_successful(proc));
  return out_buf;
}

static void
test_hook_token_shell_quoting(void)
{
  g_autoptr(GError) err = NULL;
  g_autofree char *tmp = g_dir_make_tmp("kajo-amiga-quote-XXXXXX", &err);
  g_assert_no_error(err);

  g_autofree char *canary_target = g_build_filename(tmp, "canary_target", NULL);
  g_autofree char *canary_exe = g_build_filename(tmp, "canary_exe", NULL);
  g_autofree char *canary_bin = g_build_filename(tmp, "canary_bin", NULL);
  g_autofree char *canary_cmdsub = g_build_filename(tmp, "canary_cmdsub", NULL);
  g_autofree char *canary_bt = g_build_filename(tmp, "canary_bt", NULL);

  /* 1. Unquoted tokens with ;, $(...), backticks, spaces, and single quotes in name & exe_path */
  AmigaProject *proj = amiga_project_new();
  proj->root_dir = g_strdup(tmp);
  proj->build_mode = AMIGA_BUILD_EXTERNAL;
  proj->pre_build_cmd = g_strdup("printf '%s' pre:{target}:{file_stem}:{in}");
  proj->build_cmd = g_strdup("printf '%s' build:{out}");
  proj->post_build_cmd = g_strdup("printf '%s' post:{in}:{out}");

  g_autofree char *evil_name = g_strdup_printf(
      "demo's $(touch %s) `touch %s`; touch %s",
      canary_cmdsub, canary_bt, canary_target);
  g_autofree char *evil_exe = g_strdup_printf(
      "out/my demo's.exe; touch %s", canary_exe);

  AmigaTarget *t = amiga_target_new(evil_name);
  t->kind = AMIGA_TARGET_EXE_DH0;
  t->exe_path = g_strdup(evil_exe);
  g_ptr_array_add(proj->targets, t);

  g_autoptr(GPtrArray) steps = NULL;
  g_assert_true(amiga_build_plan_steps(proj, t, NULL, NULL, &steps, &err));
  g_assert_no_error(err);
  g_assert_cmpuint(steps->len, ==, 3);

  g_autofree char *pre_out = run_planned_shell_step(g_ptr_array_index(steps, 0));
  g_autofree char *bld_out = run_planned_shell_step(g_ptr_array_index(steps, 1));
  g_autofree char *post_out = run_planned_shell_step(g_ptr_array_index(steps, 2));

  g_autofree char *exp_pre = g_strdup_printf("pre:%s:%s:", evil_name, evil_name);
  g_autofree char *exp_bld = g_strdup_printf("build:%s", evil_exe);
  g_autofree char *exp_post = g_strdup_printf("post:%s:", evil_exe);
  g_assert_cmpstr(pre_out, ==, exp_pre);
  g_assert_cmpstr(bld_out, ==, exp_bld);
  g_assert_cmpstr(post_out, ==, exp_post);

  g_assert_false(g_file_test(canary_target, G_FILE_TEST_EXISTS));
  g_assert_false(g_file_test(canary_exe, G_FILE_TEST_EXISTS));
  g_assert_false(g_file_test(canary_cmdsub, G_FILE_TEST_EXISTS));
  g_assert_false(g_file_test(canary_bt, G_FILE_TEST_EXISTS));
  g_clear_pointer(&steps, g_ptr_array_unref);

  /* 2. Already single-quoted and double-quoted templates + flat_bin bin_path */
  t->kind = AMIGA_TARGET_FLAT_BIN;
  g_autofree char *evil_bin = g_strdup_printf(
      "out/bin \"$(touch %s)\" 'x'; touch %s", canary_cmdsub, canary_bin);
  t->bin_path = g_strdup(evil_bin);

  g_free(proj->pre_build_cmd);
  proj->pre_build_cmd = g_strdup("printf '%s' '{target}'");
  g_free(proj->build_cmd);
  proj->build_cmd = g_strdup("printf '%s' \"{out}\"");
  g_free(proj->post_build_cmd);
  proj->post_build_cmd = g_strdup("printf '%s|%s' 'in:{in}' \"out:{out}\"");

  g_assert_true(amiga_build_plan_steps(proj, t, NULL, NULL, &steps, &err));
  g_assert_no_error(err);
  g_assert_cmpuint(steps->len, ==, 3);

  g_autofree char *sq_out = run_planned_shell_step(g_ptr_array_index(steps, 0));
  g_autofree char *dq_out = run_planned_shell_step(g_ptr_array_index(steps, 1));
  g_autofree char *mix_out = run_planned_shell_step(g_ptr_array_index(steps, 2));

  g_assert_cmpstr(sq_out, ==, evil_name);
  g_assert_cmpstr(dq_out, ==, evil_bin);
  g_autofree char *exp_mix = g_strdup_printf("in:%s|out:", evil_bin);
  g_assert_cmpstr(mix_out, ==, exp_mix);

  g_assert_false(g_file_test(canary_target, G_FILE_TEST_EXISTS));
  g_assert_false(g_file_test(canary_bin, G_FILE_TEST_EXISTS));
  g_assert_false(g_file_test(canary_cmdsub, G_FILE_TEST_EXISTS));
  g_assert_false(g_file_test(canary_bt, G_FILE_TEST_EXISTS));
  g_clear_pointer(&steps, g_ptr_array_unref);

  /* 3. Empty and NULL token values expand cleanly without crashing */
  g_free(t->name);
  t->name = g_strdup("");
  g_free(proj->pre_build_cmd);
  proj->pre_build_cmd = g_strdup("printf '[%s][%s]' {target} {in}");
  g_free(proj->build_cmd);
  proj->build_cmd = g_strdup("printf '[%s]' '{target}'");
  g_free(proj->post_build_cmd);
  proj->post_build_cmd = g_strdup("printf '[%s]' \"{out}\"");

  g_assert_true(amiga_build_plan_steps(proj, t, NULL, NULL, &steps, &err));
  g_assert_no_error(err);
  g_assert_cmpuint(steps->len, ==, 3);

  g_autofree char *empty_unq = run_planned_shell_step(g_ptr_array_index(steps, 0));
  g_autofree char *empty_sq = run_planned_shell_step(g_ptr_array_index(steps, 1));
  g_autofree char *empty_dq = run_planned_shell_step(g_ptr_array_index(steps, 2));
  g_assert_cmpstr(empty_unq, ==, "[][]");
  g_assert_cmpstr(empty_sq, ==, "[]");
  g_assert_cmpstr(empty_dq, ==, "[]");

  amiga_project_free(proj);
  rm_rf(tmp);
}

int
main(int argc, char **argv)
{
  g_test_init(&argc, &argv, NULL);
  g_test_add_func("/amiga/build/depfile-and-mtime-rebuild", test_depfile_and_mtime_rebuild);
  g_test_add_func("/amiga/build/diagnostics-and-stage-dh0", test_diagnostics_and_stage_dh0);
  g_test_add_func("/amiga/build/async-external-build", test_async_external_build_success_fail_and_cancel);
  g_test_add_func("/amiga/build/manifest-mtime-invalidates-objects",
                  test_manifest_mtime_invalidates_objects_and_adds_shared_sources);
  g_test_add_func("/amiga/build/hook-token-shell-quoting", test_hook_token_shell_quoting);
  return g_test_run();
}
