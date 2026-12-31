#include <glib.h>
#include <glib/gstdio.h>
#include <gtk/gtk.h>
#include <math.h>
#include <string.h>
#include "../src/monitor/monitor_sys.h"
#include "../src/monitor/monitor_window.h"

static void
test_ring_buffer(void)
{
    MonitorRing r;
    monitor_ring_init(&r, 0.0, FALSE);
    g_assert_cmpint(monitor_ring_count(&r), ==, 0);
    g_assert_cmpfloat_with_epsilon(monitor_ring_last(&r), 0.0, 1e-6);

    for (int i = 0; i < MONITOR_RING_CAP + 15; i++)
        monitor_ring_push(&r, (double)i);

    g_assert_cmpint(monitor_ring_count(&r), ==, MONITOR_RING_CAP);
    g_assert_cmpfloat_with_epsilon(monitor_ring_get(&r, 0), 15.0, 1e-6);
    g_assert_cmpfloat_with_epsilon(monitor_ring_last(&r), (double)(MONITOR_RING_CAP + 14), 1e-6);
}

static void
test_cgroup_unit_parse(void)
{
    g_autofree char *u1 = monitor_parse_cgroup_unit(
        "0::/user.slice/user-1000.slice/user@1000.service/app.slice/app-org.kajo.Web.scope\n");
    g_assert_cmpstr(u1, ==, "app-org.kajo.Web.scope");

    g_autofree char *u2 = monitor_parse_cgroup_unit(
        "0::/user.slice/user-1000.slice/user@1000.service/kajo-comp.service\n");
    g_assert_cmpstr(u2, ==, "kajo-comp.service");

    g_autofree char *u3 = monitor_parse_cgroup_unit("0::/init.scope");
    g_assert_cmpstr(u3, ==, "init.scope");

    g_assert_null(monitor_parse_cgroup_unit(NULL));
    g_assert_null(monitor_parse_cgroup_unit(""));
    g_assert_null(monitor_parse_cgroup_unit("0::/"));
}

static void
write_file(const char *path, const char *contents)
{
    g_autofree char *dir = g_path_get_dirname(path);
    g_assert_cmpint(g_mkdir_with_parents(dir, 0755), ==, 0);
    g_assert_true(g_file_set_contents(path, contents, -1, NULL));
}

static void
test_collector_mock_procfs(void)
{
    g_autofree char *tmp = g_dir_make_tmp("kajo-mon-proc-XXXXXX", NULL);
    g_autofree char *proc = g_build_filename(tmp, "proc", NULL);
    g_autofree char *sys = g_build_filename(tmp, "sys", NULL);

    /* Sample 1 */
    write_file(g_build_filename(proc, "stat", NULL),
               "cpu  100 0 50 850 0 0 0 0 0 0\n"
               "cpu0 50 0 25 425 0 0 0 0 0 0\n"
               "cpu1 50 0 25 425 0 0 0 0 0 0\n");
    write_file(g_build_filename(proc, "meminfo", NULL),
               "MemTotal:       16777216 kB\n"
               "MemAvailable:    8388608 kB\n"
               "Buffers:          524288 kB\n"
               "Cached:          2097152 kB\n"
               "SReclaimable:          0 kB\n"
               "SwapTotal:       4194304 kB\n"
               "SwapFree:        3145728 kB\n");
    write_file(g_build_filename(proc, "uptime", NULL), "3661.5 7000.0\n");
    write_file(g_build_filename(proc, "loadavg", NULL), "0.50 0.40 0.30 1/120 42\n");
    write_file(g_build_filename(proc, "net", "dev", NULL),
               "Inter-| Receive | Transmit\n"
               " face |bytes packets errs drop fifo frame compressed multicast|bytes\n"
               "  lo: 100 1 0 0 0 0 0 0 100 1 0 0 0 0 0 0\n"
               "wlan0: 1048576 10 0 0 0 0 0 0 524288 5 0 0 0 0 0 0\n");
    write_file(g_build_filename(proc, "1234", "stat", NULL),
               "1234 (sample_app) R 1 1234 1234 0 -1 0 0 0 0 0 100 20 0 0 20 0 4 0 100 1024 4096 0\n");
    write_file(g_build_filename(proc, "1234", "status", NULL),
               "Name:\tsample_app\nUid:\t1000\t1000\t1000\t1000\n");
    write_file(g_build_filename(proc, "1234", "cgroup", NULL),
               "0::/user.slice/user-1000.slice/user@1000.service/app.slice/app-sample.scope\n");
    write_file(g_build_filename(sys, "block", "zram0", "mm_stat", NULL),
               "1073741824 536870912 0 0 0 0 0\n");
    write_file(g_build_filename(sys, "devices", "system", "cpu", "cpu0", "cpufreq", "scaling_cur_freq", NULL),
               "2400000\n");

    MonitorCollector *col = monitor_collector_new_with_roots(proc, sys);
    MonitorSnapshot *s1 = monitor_collector_sample(col, TRUE);
    g_assert_nonnull(s1);
    g_assert_cmpint(s1->num_cores, ==, 2);
    g_assert_cmpfloat_with_epsilon(s1->mem_total_gb, 16.0, 0.05);
    g_assert_cmpfloat_with_epsilon(s1->mem_pct, 50.0, 0.1);
    g_assert_cmpfloat_with_epsilon(s1->zram_used_gb, 0.5, 0.05);
    g_assert_cmpuint(s1->nets->len, ==, 1);
    g_assert_cmpuint(s1->procs->len, ==, 1);
    const MonitorProc *mp1 = g_ptr_array_index(s1->procs, 0);
    g_assert_cmpint(mp1->pid, ==, 1234);
    g_assert_cmpstr(mp1->name, ==, "sample_app");
    g_assert_cmpstr(mp1->unit, ==, "app-sample.scope");
    g_assert_cmpint(mp1->threads, ==, 4);
    g_assert_cmpfloat_with_epsilon(s1->avg_ghz, 2.4, 0.05);
    monitor_snapshot_free(s1);

    /* Wait briefly so dt_sec > 0.05 and update counters for Sample 2 */
    g_usleep(70000);
    write_file(g_build_filename(proc, "stat", NULL),
               "cpu  200 0 100 950 0 0 0 0 0 0\n"
               "cpu0 100 0 50 475 0 0 0 0 0 0\n"
               "cpu1 100 0 50 475 0 0 0 0 0 0\n");
    write_file(g_build_filename(proc, "1234", "stat", NULL),
               "1234 (sample_app) R 1 1234 1234 0 -1 0 0 0 0 0 150 30 0 0 20 0 4 0 100 1024 4096 0\n");
    write_file(g_build_filename(proc, "net", "dev", NULL),
               "Inter-| Receive | Transmit\n"
               " face |bytes packets errs drop fifo frame compressed multicast|bytes\n"
               "  lo: 100 1 0 0 0 0 0 0 100 1 0 0 0 0 0 0\n"
               "wlan0: 2097152 20 0 0 0 0 0 0 1048576 10 0 0 0 0 0 0\n");

    MonitorSnapshot *s2 = monitor_collector_sample(col, TRUE);
    g_assert_nonnull(s2);
    /* total delta = 250, idle delta = 100 => busy = 60% */
    g_assert_cmpfloat_with_epsilon(s2->cpu_total_pct, 60.0, 0.5);
    g_assert_cmpfloat_with_epsilon(s2->cpu_kernel_pct, 20.0, 0.5);
    g_assert_cmpfloat_with_epsilon(s2->core_pct[0], 60.0, 0.5);
    const MonitorNetIf *ni = g_ptr_array_index(s2->nets, 0);
    g_assert_cmpfloat(ni->rx_mb_s, >, 0.0);
    g_assert_cmpfloat(ni->tx_mb_s, >, 0.0);
    const MonitorProc *mp2 = g_ptr_array_index(s2->procs, 0);
    g_assert_cmpfloat(mp2->cpu_pct, >, 0.0);
    monitor_snapshot_free(s2);

    monitor_collector_free(col);
    /* Best-effort cleanup */
    g_spawn_sync(NULL, (char *[]){ "rm", "-rf", tmp, NULL }, NULL,
                 G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, NULL, NULL);
}

static void
test_window_lifecycle(void)
{
    if (!gtk_init_check()) {
        g_test_skip("GTK display unavailable");
        return;
    }

    g_autoptr(GtkApplication) app = gtk_application_new(
        "org.kajo.Monitor.Test", G_APPLICATION_NON_UNIQUE);
    g_assert_true(g_application_register(G_APPLICATION(app), NULL, NULL));
    KajoMonitorWindow *win = kajo_monitor_window_new(app);
    g_assert_nonnull(win);

    kajo_monitor_window_set_tab(win, "performance");
    kajo_monitor_window_set_simulated_column_width(win, 480);
    kajo_monitor_window_set_simulated_column_width(win, 720);
    kajo_monitor_window_set_simulated_column_width(win, 1080);
    kajo_monitor_window_set_simulated_column_width(win, 1440);
    kajo_monitor_window_set_tab(win, "processes");

    gtk_window_destroy(GTK_WINDOW(win));
    while (g_main_context_iteration(NULL, FALSE)) { }
}

int
main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/monitor/ring-buffer", test_ring_buffer);
    g_test_add_func("/monitor/cgroup-unit-parse", test_cgroup_unit_parse);
    g_test_add_func("/monitor/collector-mock-procfs", test_collector_mock_procfs);
    g_test_add_func("/monitor/window-lifecycle", test_window_lifecycle);
    return g_test_run();
}
