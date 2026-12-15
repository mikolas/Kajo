#define _GNU_SOURCE
#include <glib.h>
#include <glib/gstdio.h>
#include <gio/gio.h>
#include <gtk/gtk.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/widgets/widget.h"
#include "../src/widgets/cpu_mem_private.h"
#include "../src/hardware/hw_caps.h"
#include "../src/hardware/hw_caps_private.h"

extern const ShellWidgetClass cpu_mem_widget_class;

const KajoShellCfg *
shell_app_get_config(ShellApp *self G_GNUC_UNUSED)
{
    return NULL;
}

gboolean
shell_app_is_panel_active(const ShellApp *self G_GNUC_UNUSED)
{
    return TRUE;
}

gboolean
shell_app_is_session_active(const ShellApp *self G_GNUC_UNUSED)
{
    return TRUE;
}

/* --- Legacy O(N^2) reference comparator from original cpu-mem.c --- */

static void
legacy_sort_top_procs(CpuMemProcCandidate *entries, gint n_entries)
{
    for (gint i = 0; i < n_entries - 1; i++) {
        for (gint j = i + 1; j < n_entries; j++) {
            gboolean swap = FALSE;
            if (entries[j].cpu_pct > entries[i].cpu_pct + 0.01) {
                swap = TRUE;
            } else if (ABS(entries[j].cpu_pct - entries[i].cpu_pct) <= 0.01) {
                if (entries[j].mem_pages > entries[i].mem_pages)
                    swap = TRUE;
            }
            if (swap) {
                CpuMemProcCandidate tmp = entries[i];
                entries[i] = entries[j];
                entries[j] = tmp;
            }
        }
    }
}

static void
assert_top_procs_match_legacy(const CpuMemProcCandidate *input, gint n)
{
    CpuMemProcCandidate *legacy = NULL;
    if (n > 0) {
        legacy = g_memdup2(input, (gsize)n * sizeof(CpuMemProcCandidate));
        legacy_sort_top_procs(legacy, n);
    }

    CpuMemProcCandidate top[CPU_MEM_TOP_PROCS];
    memset(top, 0, sizeof(top));
    gint top_count = 0;

    for (gint i = 0; i < n; i++)
        cpu_mem_top_procs_insert(top, &top_count, CPU_MEM_TOP_PROCS, &input[i]);

    gint expected_count = n < CPU_MEM_TOP_PROCS ? n : CPU_MEM_TOP_PROCS;
    g_assert_cmpint(top_count, ==, expected_count);

    for (gint i = 0; i < expected_count; i++) {
        g_assert_cmpfloat_with_epsilon(top[i].cpu_pct, legacy[i].cpu_pct, 0.01);
        g_assert_cmpuint(top[i].mem_pages, ==, legacy[i].mem_pages);

        /* When not an exact (cpu_pct, mem_pages) tie with another entry, PID and name must match exactly */
        gboolean is_exact_tie = FALSE;
        for (gint k = 0; k < n; k++) {
            if (input[k].pid != legacy[i].pid &&
                ABS(input[k].cpu_pct - legacy[i].cpu_pct) <= 0.01 &&
                input[k].mem_pages == legacy[i].mem_pages) {
                is_exact_tie = TRUE;
                break;
            }
        }
        if (!is_exact_tie) {
            g_assert_cmpint(top[i].pid, ==, legacy[i].pid);
            g_assert_cmpstr(top[i].name, ==, legacy[i].name);
        }
    }

    g_free(legacy);
}

static void
test_top_procs_selection_parity(void)
{
    /* 1. Empty (0 processes) */
    assert_top_procs_match_legacy(NULL, 0);

    /* 2. Small process counts (1 and 3) */
    CpuMemProcCandidate small1[1] = {
        { .pid = 10, .cpu_pct = 5.5, .mem_pages = 100, .name = "solo" },
    };
    assert_top_procs_match_legacy(small1, 1);

    CpuMemProcCandidate small3[3] = {
        { .pid = 1, .cpu_pct = 1.0, .mem_pages = 500, .name = "low" },
        { .pid = 2, .cpu_pct = 12.5, .mem_pages = 200, .name = "high" },
        { .pid = 3, .cpu_pct = 4.2, .mem_pages = 900, .name = "mid" },
    };
    assert_top_procs_match_legacy(small3, 3);

    /* 3. Zero-delta first tick: all cpu_pct == 0.0, ranked strictly by mem_pages */
    CpuMemProcCandidate zero_delta[8] = {
        { .pid = 101, .cpu_pct = 0.0, .mem_pages = 100, .name = "p1" },
        { .pid = 102, .cpu_pct = 0.0, .mem_pages = 900, .name = "p2" },
        { .pid = 103, .cpu_pct = 0.0, .mem_pages = 400, .name = "p3" },
        { .pid = 104, .cpu_pct = 0.0, .mem_pages = 1200, .name = "p4" },
        { .pid = 105, .cpu_pct = 0.0, .mem_pages = 900, .name = "p5" },
        { .pid = 106, .cpu_pct = 0.0, .mem_pages = 50, .name = "p6" },
        { .pid = 107, .cpu_pct = 0.0, .mem_pages = 750, .name = "p7" },
        { .pid = 108, .cpu_pct = 0.0, .mem_pages = 1500, .name = "p8" },
    };
    assert_top_procs_match_legacy(zero_delta, 8);

    /* 4. Ties within 0.01 CPU% tolerance broken by mem_pages descending */
    CpuMemProcCandidate ties[7] = {
        { .pid = 201, .cpu_pct = 10.000, .mem_pages = 300, .name = "tie-a" },
        { .pid = 202, .cpu_pct = 10.008, .mem_pages = 800, .name = "tie-b" },
        { .pid = 203, .cpu_pct = 10.004, .mem_pages = 800, .name = "tie-c" },
        { .pid = 204, .cpu_pct = 10.009, .mem_pages = 100, .name = "tie-d" },
        { .pid = 205, .cpu_pct = 25.000, .mem_pages = 50,  .name = "top-cpu" },
        { .pid = 206, .cpu_pct = 10.001, .mem_pages = 950, .name = "tie-e" },
        { .pid = 207, .cpu_pct = 1.500,  .mem_pages = 9999, .name = "low-cpu" },
    };
    assert_top_procs_match_legacy(ties, 7);

    /* 5. 500 synthetic processes */
    const gint n_many = 500;
    CpuMemProcCandidate *many = g_new0(CpuMemProcCandidate, n_many);
    GRand *rng = g_rand_new_with_seed(0xC0FFEE42);
    for (gint i = 0; i < n_many; i++) {
        many[i].pid = 1000 + i;
        /* Mix of distinct CPU percentages and clustered 0.0% idle processes */
        if (i % 5 == 0)
            many[i].cpu_pct = g_rand_double_range(rng, 0.0, 45.0);
        else
            many[i].cpu_pct = 0.0;
        many[i].mem_pages = (guint64)g_rand_int_range(rng, 10, 500000);
        g_snprintf(many[i].name, sizeof(many[i].name), "proc-%d", i);
    }
    assert_top_procs_match_legacy(many, n_many);
    g_rand_free(rng);
    g_free(many);
}

/* --- Helpers for synthetic sysfs trees --- */

static void
write_text_file(const gchar *path, const gchar *content)
{
    g_autofree gchar *dir = g_path_get_dirname(path);
    g_assert_cmpint(g_mkdir_with_parents(dir, 0755), ==, 0);
    g_autoptr(GError) err = NULL;
    g_assert_true(g_file_set_contents(path, content, -1, &err));
    g_assert_no_error(err);
}

static void
remove_tree_recursive(const gchar *path)
{
    GDir *dir = g_dir_open(path, 0, NULL);
    if (dir) {
        const gchar *name;
        while ((name = g_dir_read_name(dir)) != NULL) {
            g_autofree gchar *child = g_build_filename(path, name, NULL);
            if (g_file_test(child, G_FILE_TEST_IS_DIR))
                remove_tree_recursive(child);
            else
                g_unlink(child);
        }
        g_dir_close(dir);
        g_rmdir(path);
    } else {
        g_unlink(path);
    }
}

static void
test_cached_sysfs_freq_and_fan_discovery(void)
{
    g_autofree gchar *root = g_dir_make_tmp("kajo-cpu-mem-sysfs-XXXXXX", NULL);
    g_assert_nonnull(root);

    /* 1. cpufreq discovery, caching, and fallback re-probe on disappear */
    g_autofree gchar *p0 = g_build_filename(root, "devices/system/cpu/cpufreq/policy0/scaling_cur_freq", NULL);
    g_autofree gchar *p1 = g_build_filename(root, "devices/system/cpu/cpufreq/policy1/scaling_cur_freq", NULL);
    g_autofree gchar *p2 = g_build_filename(root, "devices/system/cpu/cpufreq/policy2/scaling_cur_freq", NULL);
    write_text_file(p0, "3200000\n");
    write_text_file(p1, "2400000\n");

    gboolean freq_probed = FALSE;
    GPtrArray *freq_paths = NULL;
    double max_ghz = 0.0, avg_ghz = 0.0;

    g_assert_true(cpu_mem_read_freq_cached(root, &freq_probed, &freq_paths, &max_ghz, &avg_ghz));
    g_assert_true(freq_probed);
    g_assert_nonnull(freq_paths);
    g_assert_cmpuint(freq_paths->len, ==, 2);
    g_assert_cmpfloat_with_epsilon(max_ghz, 3.2, 1e-6);
    g_assert_cmpfloat_with_epsilon(avg_ghz, 2.8, 1e-6);

    /* Adding policy2 while cached must NOT re-scan the directory */
    write_text_file(p2, "5000000\n");
    g_assert_true(cpu_mem_read_freq_cached(root, &freq_probed, &freq_paths, &max_ghz, &avg_ghz));
    g_assert_cmpuint(freq_paths->len, ==, 2);
    g_assert_cmpfloat_with_epsilon(max_ghz, 3.2, 1e-6);

    /* Remove cached policy0 and policy1 -> read fails and clears cache */
    g_assert_cmpint(g_unlink(p0), ==, 0);
    g_assert_cmpint(g_unlink(p1), ==, 0);
    g_assert_false(cpu_mem_read_freq_cached(root, &freq_probed, &freq_paths, &max_ghz, &avg_ghz));
    g_assert_false(freq_probed);
    g_assert_null(freq_paths);

    /* Next tick re-probes once and discovers policy2 */
    g_assert_true(cpu_mem_read_freq_cached(root, &freq_probed, &freq_paths, &max_ghz, &avg_ghz));
    g_assert_true(freq_probed);
    g_assert_nonnull(freq_paths);
    g_assert_cmpuint(freq_paths->len, ==, 1);
    g_assert_cmpfloat_with_epsilon(max_ghz, 5.0, 1e-6);
    g_clear_pointer(&freq_paths, g_ptr_array_unref);

    /* 2. hwmon fan discovery, caching, and fallback re-probe on disappear */
    g_autofree gchar *f0 = g_build_filename(root, "class/hwmon/hwmon0/fan2_input", NULL);
    g_autofree gchar *f1 = g_build_filename(root, "class/hwmon/hwmon1/fan1_input", NULL);
    write_text_file(f0, "2100\n");

    gboolean fan_probed = FALSE;
    gchar *fan_path = NULL;
    int rpm = 0;

    g_assert_true(cpu_mem_read_fan_rpm_cached(root, &fan_probed, &fan_path, &rpm));
    g_assert_true(fan_probed);
    g_assert_cmpstr(fan_path, ==, f0);
    g_assert_cmpint(rpm, ==, 2100);

    /* Value update on cached path works without re-probe */
    write_text_file(f0, "2450\n");
    g_assert_true(cpu_mem_read_fan_rpm_cached(root, &fan_probed, &fan_path, &rpm));
    g_assert_cmpint(rpm, ==, 2450);

    /* Sensor disappears -> clears cache, then next tick re-probes and finds hwmon1 */
    g_assert_cmpint(g_unlink(f0), ==, 0);
    write_text_file(f1, "1800\n");
    g_assert_false(cpu_mem_read_fan_rpm_cached(root, &fan_probed, &fan_path, &rpm));
    g_assert_false(fan_probed);
    g_assert_null(fan_path);

    g_assert_true(cpu_mem_read_fan_rpm_cached(root, &fan_probed, &fan_path, &rpm));
    g_assert_true(fan_probed);
    g_assert_cmpstr(fan_path, ==, f1);
    g_assert_cmpint(rpm, ==, 1800);
    g_clear_pointer(&fan_path, g_free);

    remove_tree_recursive(root);
}

/* --- Concurrent shell_hw_caps_read_rapl_watts + caching & re-probing --- */

static gpointer
rapl_worker_thread(gpointer data)
{
    gint iterations = GPOINTER_TO_INT(data);
    for (gint i = 0; i < iterations; i++) {
        gdouble w = shell_hw_caps_read_rapl_watts();
        g_assert_cmpfloat(w, >=, 0.0);
    }
    return NULL;
}

static void
test_rapl_watts_cache_and_concurrency(void)
{
    g_autofree gchar *root = g_dir_make_tmp("kajo-rapl-sysfs-XXXXXX", NULL);
    g_assert_nonnull(root);

    /* 1. Non-root / missing sensors: probe once, cache NONE, skip subsequent probes */
    shell_hw_caps_set_sysfs_root_for_test(root);
    g_assert_cmpfloat_with_epsilon(shell_hw_caps_read_rapl_watts(), 0.0, 1e-6);
    g_assert_cmpint(shell_hw_caps_get_rapl_backend_for_test(), ==, SHELL_POWER_BACKEND_NONE);
    g_assert_cmpuint(shell_hw_caps_get_rapl_probe_count_for_test(), ==, 1);

    for (int i = 0; i < 50; i++)
        g_assert_cmpfloat_with_epsilon(shell_hw_caps_read_rapl_watts(), 0.0, 1e-6);
    g_assert_cmpuint(shell_hw_caps_get_rapl_probe_count_for_test(), ==, 1);

    /* 2. HWMON discovery (skipping amdgpu) + cached steady-state reads */
    g_autofree gchar *gpu_name = g_build_filename(root, "class/hwmon/hwmon0/name", NULL);
    g_autofree gchar *gpu_pwr  = g_build_filename(root, "class/hwmon/hwmon0/power1_input", NULL);
    g_autofree gchar *cpu_name = g_build_filename(root, "class/hwmon/hwmon1/name", NULL);
    g_autofree gchar *cpu_pwr  = g_build_filename(root, "class/hwmon/hwmon1/power1_input", NULL);
    write_text_file(gpu_name, "amdgpu\n");
    write_text_file(gpu_pwr, "99000000\n");
    write_text_file(cpu_name, "k10temp\n");
    write_text_file(cpu_pwr, "15500000\n");

    shell_hw_caps_reset_rapl_cache_for_test();
    gdouble watts = shell_hw_caps_read_rapl_watts();
    g_assert_cmpfloat_with_epsilon(watts, 15.5, 1e-6);
    g_assert_cmpint(shell_hw_caps_get_rapl_backend_for_test(), ==, SHELL_POWER_BACKEND_HWMON);
    g_assert_cmpuint(shell_hw_caps_get_rapl_probe_count_for_test(), ==, 1);

    write_text_file(cpu_pwr, "22000000\n");
    g_assert_cmpfloat_with_epsilon(shell_hw_caps_read_rapl_watts(), 22.0, 1e-6);
    g_assert_cmpuint(shell_hw_caps_get_rapl_probe_count_for_test(), ==, 1);

    /* 3. Fallback re-probe when cached hwmon disappears -> discovers BAT0 */
    g_autofree gchar *bat_pwr = g_build_filename(root, "class/power_supply/BAT0/power_now", NULL);
    write_text_file(bat_pwr, "12300000\n");
    g_assert_cmpint(g_unlink(cpu_pwr), ==, 0);

    /* First read after removal detects failure and resets cache */
    g_assert_cmpfloat_with_epsilon(shell_hw_caps_read_rapl_watts(), 0.0, 1e-6);
    g_assert_cmpint(shell_hw_caps_get_rapl_backend_for_test(), ==, SHELL_POWER_BACKEND_UNKNOWN);

    /* Next read re-probes once and switches to BAT0 */
    g_assert_cmpfloat_with_epsilon(shell_hw_caps_read_rapl_watts(), 12.3, 1e-6);
    g_assert_cmpint(shell_hw_caps_get_rapl_backend_for_test(), ==, SHELL_POWER_BACKEND_BATTERY);
    g_assert_cmpuint(shell_hw_caps_get_rapl_probe_count_for_test(), ==, 2);

    /* 4. Concurrent multi-threaded calls (cpu-mem worker + battery main thread) */
    const int n_threads = 8;
    GThread *threads[8];
    for (int i = 0; i < n_threads; i++)
        threads[i] = g_thread_new("rapl-test", rapl_worker_thread, GINT_TO_POINTER(200));
    for (int i = 0; i < n_threads; i++)
        g_thread_join(threads[i]);

    shell_hw_caps_set_sysfs_root_for_test(NULL);
    remove_tree_recursive(root);
}

/* --- GTK4 Widget Lifecycle, Coalescing & Main-Thread Non-Blocking Tests --- */

static void
drain_until_idle(ShellWidget *w, gint64 timeout_us)
{
    gint64 deadline = g_get_monotonic_time() + timeout_us;
    while (g_get_monotonic_time() < deadline) {
        while (g_main_context_iteration(NULL, FALSE)) {
        }
        if (!cpu_mem_widget_is_sample_in_flight(w) &&
            !cpu_mem_widget_is_sample_pending(w)) {
            break;
        }
        g_usleep(2000);
    }
}

static void
test_teardown_while_gtask_in_flight(void)
{
    if (!gtk_init_check() || !gdk_display_get_default()) {
        g_test_skip("No display available for GTK4 cpu-mem lifecycle test");
        return;
    }

    const ShellWidgetClass *cls = &cpu_mem_widget_class;
    cpu_mem_widget_set_worker_delay_us_for_test(15000);

    /* 1. Rapid enable/disable cycles on the same instance */
    ShellWidget *w = cls->create(NULL);
    g_assert_nonnull(w);
    w->klass = cls;
    w->mode = WIDGET_MODE_FULL;
    GtkWidget *btn = cls->get_widget(w);
    g_object_ref_sink(btn);

    for (int i = 0; i < 10; i++) {
        cls->enable(w);
        cpu_mem_widget_trigger_update(w, TRUE);
        if (i % 3 == 0) {
            while (g_main_context_iteration(NULL, FALSE)) {
            }
        }
        cls->disable(w);
    }
    cls->destroy(w);
    g_object_unref(btn);

    /* 2. Immediate destroy while GTask is actively running in worker thread */
    for (int i = 0; i < 8; i++) {
        ShellWidget *w2 = cls->create(NULL);
        w2->klass = cls;
        w2->mode = WIDGET_MODE_FULL;
        GtkWidget *btn2 = cls->get_widget(w2);
        g_object_ref_sink(btn2);

        cls->enable(w2);
        if (i % 2 == 0)
            cpu_mem_widget_trigger_update(w2, TRUE);
        /* Destroy directly (with and without prior disable) while worker is sleeping */
        if (i % 2 == 1)
            cls->disable(w2);
        cls->destroy(w2);
        g_object_unref(btn2);
    }

    /* Let all background workers finish and deliver callbacks to invalidated tokens */
    g_usleep(50000);
    while (g_main_context_iteration(NULL, FALSE)) {
    }

    cpu_mem_widget_set_worker_delay_us_for_test(0);
}

static void
test_popover_map_coalescing_while_in_flight(void)
{
    if (!gtk_init_check() || !gdk_display_get_default()) {
        g_test_skip("No display available for GTK4 cpu-mem coalescing test");
        return;
    }

    const ShellWidgetClass *cls = &cpu_mem_widget_class;
    cpu_mem_widget_set_worker_delay_us_for_test(20000);

    ShellWidget *w = cls->create(NULL);
    w->klass = cls;
    w->mode = WIDGET_MODE_FULL;
    GtkWidget *btn = cls->get_widget(w);
    g_object_ref_sink(btn);

    /* Initial enable starts a closed-popover GTask */
    cls->enable(w);
    g_assert_true(cpu_mem_widget_is_sample_in_flight(w));
    g_assert_false(cpu_mem_widget_is_sample_pending(w));

    /* Popover maps while closed-popover GTask is still in flight */
    cpu_mem_widget_trigger_update(w, TRUE);
    g_assert_true(cpu_mem_widget_is_sample_in_flight(w));
    g_assert_true(cpu_mem_widget_is_sample_pending(w));
    g_assert_true(cpu_mem_widget_is_sample_pending_detailed(w));

    /* Let both the closed-popover task and follow-up detailed task complete */
    drain_until_idle(w, 2000000);
    g_assert_false(cpu_mem_widget_is_sample_in_flight(w));
    g_assert_false(cpu_mem_widget_is_sample_pending(w));

    /* Panel label must have been updated from placeholder */
    GtkWidget *panel_lbl = cpu_mem_widget_get_panel_label(w);
    const gchar *text = gtk_label_get_text(GTK_LABEL(panel_lbl));
    g_assert_nonnull(text);
    g_assert_cmpstr(text, !=, "CPU --% MEM --%");
    g_assert_true(g_str_has_prefix(text, "CPU "));

    cls->disable(w);
    cls->destroy(w);
    g_object_unref(btn);

    cpu_mem_widget_set_worker_delay_us_for_test(0);
}

static void
test_no_sync_io_on_main_thread(void)
{
    if (!gtk_init_check() || !gdk_display_get_default()) {
        g_test_skip("No display available for GTK4 cpu-mem non-blocking test");
        return;
    }

    const ShellWidgetClass *cls = &cpu_mem_widget_class;
    cpu_mem_widget_set_worker_delay_us_for_test(0);

    ShellWidget *w = cls->create(NULL);
    w->klass = cls;
    w->mode = WIDGET_MODE_FULL;
    GtkWidget *btn = cls->get_widget(w);
    g_object_ref_sink(btn);

    GtkWidget *panel_lbl = cpu_mem_widget_get_panel_label(w);
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(panel_lbl)), ==, "CPU --% MEM --%");

    /* Measure main-thread dispatch time of enable() */
    gint64 t0 = g_get_monotonic_time();
    cls->enable(w);
    gint64 dispatch_us = g_get_monotonic_time() - t0;

    /* Must have dispatched asynchronously without synchronously updating label */
    g_assert_true(cpu_mem_widget_is_sample_in_flight(w));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(panel_lbl)), ==, "CPU --% MEM --%");
    g_assert_cmpint(dispatch_us, <, 5000); /* generous ceiling for slow CI, typically < 100 us */

    drain_until_idle(w, 2000000);
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(panel_lbl)), !=, "CPU --% MEM --%");

    /* Measure main-thread dispatch time of a detailed (popover-open) update */
    t0 = g_get_monotonic_time();
    cpu_mem_widget_trigger_update(w, TRUE);
    gint64 detail_dispatch_us = g_get_monotonic_time() - t0;

    g_assert_true(cpu_mem_widget_is_sample_in_flight(w));
    g_assert_cmpint(detail_dispatch_us, <, 1000); /* strictly < 1 ms on GTK main thread */

    drain_until_idle(w, 2000000);

    cls->disable(w);
    cls->destroy(w);
    g_object_unref(btn);
}

int
main(int argc, char *argv[])
{
    g_setenv("GTK_A11Y", "none", FALSE);
    g_setenv("GSK_RENDERER", "cairo", FALSE);
    g_setenv("GIO_USE_VFS", "local", FALSE);
    g_setenv("GSETTINGS_BACKEND", "memory", FALSE);

    g_test_init(&argc, &argv, NULL);

    g_test_add_func("/cpu-mem/top-procs-selection-parity", test_top_procs_selection_parity);
    g_test_add_func("/cpu-mem/cached-sysfs-freq-and-fan-discovery", test_cached_sysfs_freq_and_fan_discovery);
    g_test_add_func("/cpu-mem/rapl-watts-cache-and-concurrency", test_rapl_watts_cache_and_concurrency);
    g_test_add_func("/cpu-mem/teardown-while-gtask-in-flight", test_teardown_while_gtask_in_flight);
    g_test_add_func("/cpu-mem/popover-map-coalescing-while-in-flight", test_popover_map_coalescing_while_in_flight);
    g_test_add_func("/cpu-mem/no-sync-io-on-main-thread", test_no_sync_io_on_main_thread);

    return g_test_run();
}
