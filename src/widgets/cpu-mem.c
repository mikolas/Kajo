#define _GNU_SOURCE
#include <gtk/gtk.h>
#include <gio/gio.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <ctype.h>
#include <unistd.h>
#include <sys/statvfs.h>
#include <mntent.h>
#include "widget.h"
#include "cpu_mem_private.h"
#include "../common/alive_token.h"
#include "../common/spawn_detached.h"
#include "../compositor/compositor.h"
#include "../hardware/hw_caps.h"

#define CPU_MEM_INTERVAL_SECONDS 2
#define MAX_CORES 128
#define TOP_PROCS CPU_MEM_TOP_PROCS

static guint cpu_mem_test_worker_delay_us = 0;

typedef struct {
    guint64 total;
    guint64 idle;
} CpuSample;

typedef struct {
    gchar   name[64];
    double  cpu_pct;
    guint64 mem_kb;
} ProcInfo;

typedef struct {
    gchar  *mount_dir;
    gchar  *dev_name;
    double  used_gb;
    double  total_gb;
    int     pct;
} CpuMemDiskInfo;

typedef struct {
    gchar     *mount_dir;
    gchar     *dev_name;
    GtkWidget *box;
    GtkWidget *label;
    GtkWidget *bar;
} DiskRowItem;

typedef struct {
    GtkWidget *box;
    GtkWidget *name_label;
    GtkWidget *bar;
    GtkWidget *pct_label;
} CoreItem;

typedef struct {
    ShellWidget base;
    GtkWidget  *button;
    GtkWidget  *popover;
    GtkWidget  *panel_label;
    GtkWidget  *icon_img;
    /* Popover widgets */
    GtkWidget  *cpu_overall_label;
    GtkWidget  *cpu_power_sublabel;
    GtkWidget  *cores_grid;
    GtkWidget  *mem_label;
    GtkWidget  *mem_bar;
    GtkWidget  *disks_box;
    GtkWidget  *net_label;
    GtkWidget  *top_procs_box;
    GtkWidget  *temp_label;
    GtkWidget  *fan_label;
    GtkWidget  *power_label;
    GtkWidget  *status_badge;
    GtkWidget  *power_badge;
    /* Async lifecycle & single-flight coalescing */
    GCancellable   *cancellable;
    KajoAliveToken *alive;
    gboolean        enabled;
    gboolean        sample_in_flight;
    gboolean        sample_pending;
    gboolean        sample_pending_detailed;
    /* State */
    guint       timer_id;
    gboolean    panel_active;
    gboolean    popover_mapped;
    CpuSample   prev_overall;
    CpuSample   prev_cores[MAX_CORES];
    gint        num_cores;
    gboolean    has_prev;
    guint64     last_dt;
    guint64     prev_rx_bytes;
    guint64     prev_tx_bytes;
    gint64      prev_net_time;
    GHashTable *proc_table;
    /* Cached sysfs paths (owned by main thread when idle, transferred to worker in flight) */
    gboolean    freq_probed;
    GPtrArray  *freq_paths;
    gboolean    fan_probed;
    gchar      *fan_path;
    /* Reused popover row widgets */
    CoreItem    core_items[MAX_CORES];
    GtkWidget  *top_proc_labels[TOP_PROCS];
    GPtrArray  *disk_rows;
} CpuMemWidget;

typedef struct {
    gboolean    include_details;
    CpuSample   prev_overall;
    CpuSample   prev_cores[MAX_CORES];
    gboolean    has_prev;
    guint64     prev_rx_bytes;
    guint64     prev_tx_bytes;
    gint64      prev_net_time;
    /* Transferred ownership when include_details == TRUE */
    GHashTable *proc_table;
    gboolean    freq_probed;
    GPtrArray  *freq_paths;
    gboolean    fan_probed;
    gchar      *fan_path;
} CpuMemRequest;

typedef struct {
    gboolean    include_details;
    /* CPU */
    gboolean    cpu_ok;
    int         overall_pct;
    double      core_pcts[MAX_CORES];
    gint        num_cores;
    CpuSample   cur_overall;
    CpuSample   cur_cores[MAX_CORES];
    guint64     last_dt;
    /* Memory */
    gboolean    mem_ok;
    double      mem_used_gb;
    double      mem_total_gb;
    int         mem_pct;
    /* Details (populated when include_details == TRUE) */
    gboolean    freq_ok;
    double      max_ghz;
    double      avg_ghz;
    gboolean    freq_probed;
    GPtrArray  *freq_paths;
    GPtrArray  *disks;
    gboolean    net_ok;
    gboolean    net_has_speed;
    double      rx_speed;
    double      tx_speed;
    guint64     total_rx;
    guint64     total_tx;
    gint64      net_time;
    ProcInfo    procs[TOP_PROCS];
    gint        proc_count;
    GHashTable *proc_table;
    gboolean    temp_ok;
    double      temp_c;
    gboolean    fan_ok;
    int         fan_rpm;
    gboolean    fan_probed;
    gchar      *fan_path;
    gboolean    power_ok;
    double      power_watts;
} CpuMemSnapshot;

static void cpu_mem_dispatch_sample(CpuMemWidget *cm, gboolean include_details);

static void
cpu_mem_disk_info_free(gpointer data)
{
    CpuMemDiskInfo *info = data;
    if (!info)
        return;
    g_free(info->mount_dir);
    g_free(info->dev_name);
    g_free(info);
}

static void
disk_row_item_free(gpointer data)
{
    DiskRowItem *item = data;
    if (!item)
        return;
    g_free(item->mount_dir);
    g_free(item->dev_name);
    g_free(item);
}

static void
cpu_mem_request_free(CpuMemRequest *req)
{
    if (!req)
        return;
    g_clear_pointer(&req->proc_table, g_hash_table_destroy);
    g_clear_pointer(&req->freq_paths, g_ptr_array_unref);
    g_clear_pointer(&req->fan_path, g_free);
    g_free(req);
}

static void
cpu_mem_snapshot_free(CpuMemSnapshot *snap)
{
    if (!snap)
        return;
    g_clear_pointer(&snap->freq_paths, g_ptr_array_unref);
    g_clear_pointer(&snap->disks, g_ptr_array_unref);
    g_clear_pointer(&snap->proc_table, g_hash_table_destroy);
    g_clear_pointer(&snap->fan_path, g_free);
    g_free(snap);
}

/* --- O(N) Top-5 Process Insertion --- */

static gboolean
proc_candidate_ranks_before(const CpuMemProcCandidate *a,
                            const CpuMemProcCandidate *b)
{
    if (a->cpu_pct > b->cpu_pct + 0.01)
        return TRUE;
    if (ABS(a->cpu_pct - b->cpu_pct) <= 0.01)
        return a->mem_pages > b->mem_pages;
    return FALSE;
}

void
cpu_mem_top_procs_insert(CpuMemProcCandidate       *top,
                         gint                      *top_count,
                         gint                       max_count,
                         const CpuMemProcCandidate *cand)
{
    if (!top || !top_count || !cand || max_count <= 0)
        return;

    gint count = *top_count;
    gint pos = count;
    for (gint i = 0; i < count; i++) {
        if (proc_candidate_ranks_before(cand, &top[i])) {
            pos = i;
            break;
        }
    }

    if (pos >= max_count)
        return;

    gint new_count = count < max_count ? count + 1 : max_count;
    if (pos < new_count - 1) {
        memmove(&top[pos + 1], &top[pos],
                (size_t)(new_count - 1 - pos) * sizeof(CpuMemProcCandidate));
    }
    top[pos] = *cand;
    *top_count = new_count;
}

/* --- Cached Sysfs Discovery Helpers --- */

gboolean
cpu_mem_read_freq_cached(const gchar *sysfs_root,
                         gboolean    *io_probed,
                         GPtrArray  **io_paths,
                         double      *out_max_ghz,
                         double      *out_avg_ghz)
{
    const gchar *root = sysfs_root ? sysfs_root : "/sys";

    if (!*io_probed) {
        g_clear_pointer(io_paths, g_ptr_array_unref);
        *io_paths = g_ptr_array_new_with_free_func(g_free);

        g_autofree gchar *cpufreq_dir = g_build_filename(
            root, "devices", "system", "cpu", "cpufreq", NULL);
        GDir *dir = g_dir_open(cpufreq_dir, 0, NULL);
        if (dir) {
            const gchar *entry;
            while ((entry = g_dir_read_name(dir)) != NULL) {
                if (!g_str_has_prefix(entry, "policy"))
                    continue;
                gchar *freq_path = g_build_filename(cpufreq_dir, entry, "scaling_cur_freq", NULL);
                if (g_file_test(freq_path, G_FILE_TEST_IS_REGULAR)) {
                    g_ptr_array_add(*io_paths, freq_path);
                } else {
                    g_free(freq_path);
                }
            }
            g_dir_close(dir);
        }
        *io_probed = TRUE;
    }

    if (!*io_paths || (*io_paths)->len == 0)
        return FALSE;

    double max_khz = 0.0;
    double total_khz = 0.0;
    int valid_count = 0;
    int readable_count = 0;

    for (guint i = 0; i < (*io_paths)->len; i++) {
        const gchar *path = g_ptr_array_index(*io_paths, i);
        g_autofree gchar *contents = NULL;
        if (g_file_get_contents(path, &contents, NULL, NULL)) {
            readable_count++;
            double khz = g_ascii_strtod(contents, NULL);
            if (khz > 0.0) {
                if (khz > max_khz)
                    max_khz = khz;
                total_khz += khz;
                valid_count++;
            }
        }
    }

    if (readable_count == 0) {
        /* Cached paths disappeared (suspend/hotplug) — re-probe once next tick */
        g_clear_pointer(io_paths, g_ptr_array_unref);
        *io_probed = FALSE;
        return FALSE;
    }

    if (valid_count > 0 && max_khz > 0.0) {
        *out_max_ghz = max_khz / 1000000.0;
        *out_avg_ghz = (total_khz / (double)valid_count) / 1000000.0;
        return TRUE;
    }
    return FALSE;
}

gboolean
cpu_mem_read_fan_rpm_cached(const gchar *sysfs_root,
                            gboolean    *io_probed,
                            gchar      **io_path,
                            int         *out_rpm)
{
    const gchar *root = sysfs_root ? sysfs_root : "/sys";

    if (!*io_probed) {
        g_clear_pointer(io_path, g_free);
        g_autofree gchar *hwmon_root = g_build_filename(root, "class", "hwmon", NULL);
        GDir *dir = g_dir_open(hwmon_root, 0, NULL);
        g_autofree gchar *zero_rpm_candidate = NULL;
        gboolean found_active = FALSE;
        int active_rpm = 0;

        if (dir) {
            const gchar *entry;
            while (!found_active && (entry = g_dir_read_name(dir)) != NULL) {
                if (!g_str_has_prefix(entry, "hwmon"))
                    continue;
                for (int f = 1; f <= 4; f++) {
                    g_autofree gchar *fan_file = g_strdup_printf("fan%d_input", f);
                    g_autofree gchar *fan_path = g_build_filename(hwmon_root, entry, fan_file, NULL);
                    g_autofree gchar *contents = NULL;
                    if (g_file_get_contents(fan_path, &contents, NULL, NULL)) {
                        int rpm = atoi(contents);
                        if (rpm > 0) {
                            *io_path = g_steal_pointer(&fan_path);
                            active_rpm = rpm;
                            found_active = TRUE;
                            break;
                        }
                        if (!zero_rpm_candidate)
                            zero_rpm_candidate = g_steal_pointer(&fan_path);
                    }
                }
            }
            g_dir_close(dir);
        }

        *io_probed = TRUE;
        if (found_active) {
            *out_rpm = active_rpm;
            return TRUE;
        }
        if (zero_rpm_candidate)
            *io_path = g_steal_pointer(&zero_rpm_candidate);
        return FALSE;
    }

    if (!*io_path)
        return FALSE;

    g_autofree gchar *contents = NULL;
    if (!g_file_get_contents(*io_path, &contents, NULL, NULL)) {
        /* Cached sensor disappeared (suspend/hotplug) — re-probe once next tick */
        g_clear_pointer(io_path, g_free);
        *io_probed = FALSE;
        return FALSE;
    }

    int rpm = atoi(contents);
    if (rpm > 0) {
        *out_rpm = rpm;
        return TRUE;
    }
    return FALSE;
}

/* --- Worker-thread samplers (zero GTK calls) --- */

static gboolean
cpu_mem_sample_cpu(const CpuMemRequest *req, CpuMemSnapshot *snap)
{
    FILE *fp = fopen("/proc/stat", "r");
    if (!fp)
        return FALSE;

    char line[256];
    gint core_idx = 0;
    gboolean first = TRUE;

    CpuSample cur_overall = {0};
    CpuSample cur_cores[MAX_CORES] = {{0}};

    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, "cpu", 3) != 0)
            break;

        guint64 user = 0, nice = 0, system = 0, idle = 0;
        guint64 iowait = 0, irq = 0, softirq = 0, steal = 0;
        if (first) {
            sscanf(line, "cpu %lu %lu %lu %lu %lu %lu %lu %lu",
                   &user, &nice, &system, &idle, &iowait, &irq, &softirq, &steal);
            cur_overall.idle = idle + iowait;
            cur_overall.total = user + nice + system + idle + iowait + irq + softirq + steal;
            first = FALSE;
        } else {
            if (core_idx >= MAX_CORES)
                continue;
            sscanf(line, "cpu%*d %lu %lu %lu %lu %lu %lu %lu %lu",
                   &user, &nice, &system, &idle, &iowait, &irq, &softirq, &steal);
            cur_cores[core_idx].idle = idle + iowait;
            cur_cores[core_idx].total = user + nice + system + idle + iowait + irq + softirq + steal;
            core_idx++;
        }
    }
    fclose(fp);

    snap->cur_overall = cur_overall;
    memcpy(snap->cur_cores, cur_cores, sizeof(cur_cores));
    snap->num_cores = core_idx;

    if (!req->has_prev) {
        snap->overall_pct = 0;
        snap->last_dt = 0;
        for (gint i = 0; i < core_idx; i++)
            snap->core_pcts[i] = 0.0;
        return TRUE;
    }

    guint64 dt = cur_overall.total >= req->prev_overall.total
        ? (cur_overall.total - req->prev_overall.total) : 0;
    guint64 di = cur_overall.idle >= req->prev_overall.idle
        ? (cur_overall.idle - req->prev_overall.idle) : 0;
    guint64 dactive = (di <= dt) ? (dt - di) : 0;
    snap->overall_pct = dt > 0 ? CLAMP((int)(100 * dactive / dt), 0, 100) : 0;
    snap->last_dt = dt;

    for (gint i = 0; i < core_idx; i++) {
        guint64 cdt = cur_cores[i].total >= req->prev_cores[i].total
            ? (cur_cores[i].total - req->prev_cores[i].total) : 0;
        guint64 cdi = cur_cores[i].idle >= req->prev_cores[i].idle
            ? (cur_cores[i].idle - req->prev_cores[i].idle) : 0;
        guint64 cactive = (cdi <= cdt) ? (cdt - cdi) : 0;
        snap->core_pcts[i] = cdt > 0 ? CLAMP(100.0 * (double)cactive / (double)cdt, 0.0, 100.0) : 0.0;
    }

    return TRUE;
}

static gboolean
cpu_mem_sample_mem(double *out_used_gb, double *out_total_gb, int *out_pct)
{
    FILE *fp = fopen("/proc/meminfo", "r");
    if (!fp)
        return FALSE;

    char line[256];
    guint64 mem_total = 0, mem_available = 0;

    while (fgets(line, sizeof(line), fp)) {
        if (sscanf(line, "MemTotal: %lu kB", &mem_total) == 1)
            continue;
        if (sscanf(line, "MemAvailable: %lu kB", &mem_available) == 1)
            continue;
    }
    fclose(fp);

    if (mem_total == 0)
        return FALSE;

    guint64 used = mem_total > mem_available ? (mem_total - mem_available) : 0;
    *out_used_gb = (double)used / (1024.0 * 1024.0);
    *out_total_gb = (double)mem_total / (1024.0 * 1024.0);
    *out_pct = (int)(100 * used / mem_total);
    return TRUE;
}

static GPtrArray *
cpu_mem_sample_disks(GCancellable *cancellable)
{
    GPtrArray *disks = g_ptr_array_new_with_free_func(cpu_mem_disk_info_free);

    FILE *fp = setmntent("/proc/mounts", "r");
    if (!fp)
        return disks;

    struct mntent mnt_buf;
    char str_buf[4096];
    struct mntent *entry;
    GHashTable *seen_devs = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);

    while ((entry = getmntent_r(fp, &mnt_buf, str_buf, sizeof(str_buf))) != NULL) {
        if (cancellable && g_cancellable_is_cancelled(cancellable))
            break;

        if (!g_str_has_prefix(entry->mnt_fsname, "/dev/"))
            continue;
        if (g_strcmp0(entry->mnt_type, "tmpfs") == 0 ||
            g_strcmp0(entry->mnt_type, "devtmpfs") == 0 ||
            g_strcmp0(entry->mnt_type, "squashfs") == 0 ||
            g_strcmp0(entry->mnt_type, "overlay") == 0)
            continue;

        if (g_hash_table_contains(seen_devs, entry->mnt_fsname))
            continue;
        g_hash_table_add(seen_devs, g_strdup(entry->mnt_fsname));

        struct statvfs st;
        if (statvfs(entry->mnt_dir, &st) == 0 && st.f_blocks > 0) {
            uint64_t total = (uint64_t)st.f_blocks * st.f_frsize;
            uint64_t free_bytes = (uint64_t)st.f_bavail * st.f_frsize;
            uint64_t used = total > free_bytes ? (total - free_bytes) : 0;

            const char *dev_name = strrchr(entry->mnt_fsname, '/');
            dev_name = dev_name ? dev_name + 1 : entry->mnt_fsname;

            CpuMemDiskInfo *info = g_new0(CpuMemDiskInfo, 1);
            info->mount_dir = g_strdup(entry->mnt_dir);
            info->dev_name = g_strdup(dev_name);
            info->used_gb = (double)used / (1024.0 * 1024.0 * 1024.0);
            info->total_gb = (double)total / (1024.0 * 1024.0 * 1024.0);
            info->pct = total > 0 ? (int)(100 * used / total) : 0;
            g_ptr_array_add(disks, info);
        }
    }

    endmntent(fp);
    g_hash_table_destroy(seen_devs);
    return disks;
}

static void
cpu_mem_sample_network(const CpuMemRequest *req, CpuMemSnapshot *snap)
{
    FILE *fp = fopen("/proc/net/dev", "r");
    if (!fp)
        return;

    char line[256];
    guint64 total_rx = 0, total_tx = 0;

    if (!fgets(line, sizeof(line), fp) || !fgets(line, sizeof(line), fp)) {
        fclose(fp);
        return;
    }

    while (fgets(line, sizeof(line), fp)) {
        gchar *colon = strchr(line, ':');
        if (!colon)
            continue;
        *colon = '\0';
        gchar *iface = g_strstrip(line);
        if (g_strcmp0(iface, "lo") == 0)
            continue;

        guint64 rx = 0, tx = 0;
        guint64 dummy = 0;
        if (sscanf(colon + 1, "%lu %lu %lu %lu %lu %lu %lu %lu %lu",
                   &rx, &dummy, &dummy, &dummy, &dummy, &dummy, &dummy, &dummy, &tx) >= 9) {
            total_rx += rx;
            total_tx += tx;
        }
    }
    fclose(fp);

    gint64 now = g_get_monotonic_time();
    snap->net_ok = TRUE;
    snap->total_rx = total_rx;
    snap->total_tx = total_tx;
    snap->net_time = now;

    if (req->prev_net_time > 0 && req->prev_rx_bytes <= total_rx && req->prev_tx_bytes <= total_tx) {
        double dt = (double)(now - req->prev_net_time) / 1000000.0;
        if (dt > 0.1) {
            snap->net_has_speed = TRUE;
            snap->rx_speed = (double)(total_rx - req->prev_rx_bytes) / dt;
            snap->tx_speed = (double)(total_tx - req->prev_tx_bytes) / dt;
        }
    }
}

static gboolean
cpu_mem_sample_temp(double *out_temp)
{
    g_autofree gchar *contents = NULL;
    if (!g_file_get_contents("/sys/class/thermal/thermal_zone0/temp", &contents, NULL, NULL))
        return FALSE;
    *out_temp = atoi(contents) / 1000.0;
    return TRUE;
}

static gboolean
cpu_mem_sample_power(double *out_watts)
{
    double watts = shell_hw_caps_read_rapl_watts();
    if (watts > 0.01) {
        *out_watts = watts;
        return TRUE;
    }
    return FALSE;
}

static GHashTable *
cpu_mem_sample_top_procs(GHashTable   *prev_table,
                         guint64       last_dt,
                         ProcInfo     *procs,
                         gint         *out_count,
                         GCancellable *cancellable)
{
    *out_count = 0;
    DIR *proc_dir = opendir("/proc");
    if (!proc_dir)
        return NULL;

    GHashTable *new_table = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_free);
    CpuMemProcCandidate top[TOP_PROCS];
    memset(top, 0, sizeof(top));
    gint top_count = 0;

    struct dirent *de;
    while ((de = readdir(proc_dir)) != NULL) {
        if (cancellable && g_cancellable_is_cancelled(cancellable))
            break;

        if (!isdigit((unsigned char)de->d_name[0]))
            continue;
        pid_t pid = atoi(de->d_name);

        gchar comm_path[64];
        snprintf(comm_path, sizeof(comm_path), "/proc/%d/comm", pid);
        g_autofree gchar *comm = NULL;
        if (!g_file_get_contents(comm_path, &comm, NULL, NULL))
            continue;
        g_strstrip(comm);

        gchar stat_path[64];
        snprintf(stat_path, sizeof(stat_path), "/proc/%d/stat", pid);
        g_autofree gchar *stat_contents = NULL;
        if (!g_file_get_contents(stat_path, &stat_contents, NULL, NULL))
            continue;

        gchar *p = strrchr(stat_contents, ')');
        if (!p || p[1] == '\0')
            continue;
        p += 2;

        guint64 utime = 0, stime = 0;
        int field = 3;
        gchar *saveptr = NULL;
        gchar *tok = strtok_r(p, " ", &saveptr);
        while (tok) {
            if (field == 14)
                utime = strtoull(tok, NULL, 10);
            if (field == 15) {
                stime = strtoull(tok, NULL, 10);
                break;
            }
            tok = strtok_r(NULL, " ", &saveptr);
            field++;
        }

        guint64 cur_proc_time = utime + stime;
        guint64 *val_copy = g_new(guint64, 1);
        *val_copy = cur_proc_time;
        g_hash_table_insert(new_table, GINT_TO_POINTER(pid), val_copy);

        double cpu_pct = 0.0;
        if (last_dt > 0 && prev_table != NULL) {
            gpointer prev_ptr = g_hash_table_lookup(prev_table, GINT_TO_POINTER(pid));
            if (prev_ptr != NULL) {
                guint64 prev_proc_time = *(guint64 *)prev_ptr;
                guint64 dproc = cur_proc_time > prev_proc_time ? (cur_proc_time - prev_proc_time) : 0;
                cpu_pct = (100.0 * (double)dproc) / (double)last_dt;
            }
        }

        gchar statm_path[64];
        snprintf(statm_path, sizeof(statm_path), "/proc/%d/statm", pid);
        g_autofree gchar *statm_contents = NULL;
        guint64 rss_pages = 0;
        if (g_file_get_contents(statm_path, &statm_contents, NULL, NULL)) {
            guint64 size_pages = 0;
            sscanf(statm_contents, "%lu %lu", &size_pages, &rss_pages);
        }

        CpuMemProcCandidate cand;
        memset(&cand, 0, sizeof(cand));
        cand.pid = pid;
        cand.cpu_pct = cpu_pct;
        cand.mem_pages = rss_pages;
        g_strlcpy(cand.name, comm, sizeof(cand.name));

        cpu_mem_top_procs_insert(top, &top_count, TOP_PROCS, &cand);
    }
    closedir(proc_dir);

    long page_size = sysconf(_SC_PAGESIZE);
    for (gint i = 0; i < top_count; i++) {
        g_strlcpy(procs[i].name, top[i].name, sizeof(procs[i].name));
        procs[i].cpu_pct = top[i].cpu_pct;
        procs[i].mem_kb = (top[i].mem_pages * (guint64)page_size) / 1024;
    }
    *out_count = top_count;
    return new_table;
}

/* --- Background GTask Worker --- */

static void
cpu_mem_sample_thread_func(GTask        *task,
                           gpointer      source_object G_GNUC_UNUSED,
                           gpointer      task_data,
                           GCancellable *cancellable)
{
    CpuMemRequest *req = task_data;

    if (cpu_mem_test_worker_delay_us > 0)
        g_usleep(cpu_mem_test_worker_delay_us);

    if (g_task_return_error_if_cancelled(task))
        return;

    CpuMemSnapshot *snap = g_new0(CpuMemSnapshot, 1);
    snap->include_details = req->include_details;

    /* Stage 1: CPU (/proc/stat) */
    snap->cpu_ok = cpu_mem_sample_cpu(req, snap);
    if (g_task_return_error_if_cancelled(task)) {
        cpu_mem_snapshot_free(snap);
        return;
    }

    /* Stage 2: Memory (/proc/meminfo) */
    snap->mem_ok = cpu_mem_sample_mem(&snap->mem_used_gb, &snap->mem_total_gb, &snap->mem_pct);
    if (g_task_return_error_if_cancelled(task)) {
        cpu_mem_snapshot_free(snap);
        return;
    }

    if (req->include_details) {
        /* Transfer cached sysfs ownership from request into snapshot */
        snap->freq_probed = req->freq_probed;
        snap->freq_paths = g_steal_pointer(&req->freq_paths);
        snap->fan_probed = req->fan_probed;
        snap->fan_path = g_steal_pointer(&req->fan_path);

        /* Stage 3: CPU Frequency (cached sysfs paths) */
        snap->freq_ok = cpu_mem_read_freq_cached(NULL, &snap->freq_probed, &snap->freq_paths,
                                                 &snap->max_ghz, &snap->avg_ghz);
        if (g_task_return_error_if_cancelled(task)) {
            cpu_mem_snapshot_free(snap);
            return;
        }

        /* Stage 4: Disks (/proc/mounts via getmntent_r + statvfs) */
        snap->disks = cpu_mem_sample_disks(cancellable);
        if (g_task_return_error_if_cancelled(task)) {
            cpu_mem_snapshot_free(snap);
            return;
        }

        /* Stage 5: Network (/proc/net/dev) */
        cpu_mem_sample_network(req, snap);
        if (g_task_return_error_if_cancelled(task)) {
            cpu_mem_snapshot_free(snap);
            return;
        }

        /* Stage 6: Top 5 processes (/proc scan with O(N) insertion) */
        GHashTable *new_table = cpu_mem_sample_top_procs(
            req->proc_table, snap->last_dt, snap->procs, &snap->proc_count, cancellable);
        if (g_task_return_error_if_cancelled(task)) {
            g_clear_pointer(&new_table, g_hash_table_destroy);
            cpu_mem_snapshot_free(snap);
            return;
        }
        if (new_table) {
            snap->proc_table = new_table;
            g_clear_pointer(&req->proc_table, g_hash_table_destroy);
        } else {
            snap->proc_table = g_steal_pointer(&req->proc_table);
        }

        /* Stage 7: Temperature */
        snap->temp_ok = cpu_mem_sample_temp(&snap->temp_c);
        if (g_task_return_error_if_cancelled(task)) {
            cpu_mem_snapshot_free(snap);
            return;
        }

        /* Stage 8: Fan RPM (cached hwmon path) */
        snap->fan_ok = cpu_mem_read_fan_rpm_cached(NULL, &snap->fan_probed, &snap->fan_path,
                                                   &snap->fan_rpm);
        if (g_task_return_error_if_cancelled(task)) {
            cpu_mem_snapshot_free(snap);
            return;
        }

        /* Stage 9: Power Draw (mutex-guarded & cached RAPL/hwmon/BAT) */
        snap->power_ok = cpu_mem_sample_power(&snap->power_watts);
        if (g_task_return_error_if_cancelled(task)) {
            cpu_mem_snapshot_free(snap);
            return;
        }
    }

    g_task_return_pointer(task, snap, (GDestroyNotify)cpu_mem_snapshot_free);
}

/* --- Main-thread UI Application (zero filesystem I/O) --- */

static void
cpu_mem_apply_disks(CpuMemWidget *cm, GPtrArray *disks)
{
    if (!cm->disks_box || !disks)
        return;

    gboolean same_mounts = (disks->len == cm->disk_rows->len);
    if (same_mounts) {
        for (guint i = 0; i < disks->len; i++) {
            const CpuMemDiskInfo *d = g_ptr_array_index(disks, i);
            const DiskRowItem *row = g_ptr_array_index(cm->disk_rows, i);
            if (g_strcmp0(d->mount_dir, row->mount_dir) != 0 ||
                g_strcmp0(d->dev_name, row->dev_name) != 0) {
                same_mounts = FALSE;
                break;
            }
        }
    }

    if (same_mounts) {
        for (guint i = 0; i < disks->len; i++) {
            const CpuMemDiskInfo *d = g_ptr_array_index(disks, i);
            DiskRowItem *row = g_ptr_array_index(cm->disk_rows, i);
            g_autofree gchar *label_str = g_strdup_printf(
                "%s (%s): %.1f / %.1f GB (%d%%)",
                d->mount_dir, d->dev_name, d->used_gb, d->total_gb, d->pct);
            gtk_label_set_text(GTK_LABEL(row->label), label_str);
            gtk_level_bar_set_value(GTK_LEVEL_BAR(row->bar), (double)d->pct / 100.0);
        }
        return;
    }

    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(cm->disks_box)) != NULL)
        gtk_box_remove(GTK_BOX(cm->disks_box), child);
    g_ptr_array_set_size(cm->disk_rows, 0);

    for (guint i = 0; i < disks->len; i++) {
        const CpuMemDiskInfo *d = g_ptr_array_index(disks, i);
        g_autofree gchar *label_str = g_strdup_printf(
            "%s (%s): %.1f / %.1f GB (%d%%)",
            d->mount_dir, d->dev_name, d->used_gb, d->total_gb, d->pct);

        GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
        GtkWidget *lbl = gtk_label_new(label_str);
        gtk_label_set_xalign(GTK_LABEL(lbl), 0.0);

        GtkWidget *bar = gtk_level_bar_new_for_interval(0.0, 1.0);
        gtk_level_bar_set_value(GTK_LEVEL_BAR(bar), (double)d->pct / 100.0);

        gtk_box_append(GTK_BOX(box), lbl);
        gtk_box_append(GTK_BOX(box), bar);
        gtk_box_append(GTK_BOX(cm->disks_box), box);

        DiskRowItem *row = g_new0(DiskRowItem, 1);
        row->mount_dir = g_strdup(d->mount_dir);
        row->dev_name = g_strdup(d->dev_name);
        row->box = box;
        row->label = lbl;
        row->bar = bar;
        g_ptr_array_add(cm->disk_rows, row);
    }
}

static void
cpu_mem_apply_snapshot(CpuMemWidget *cm, CpuMemSnapshot *snap)
{
    if (snap->cpu_ok) {
        cm->prev_overall = snap->cur_overall;
        memcpy(cm->prev_cores, snap->cur_cores, sizeof(cm->prev_cores));
        cm->num_cores = snap->num_cores;
        cm->has_prev = TRUE;
        cm->last_dt = snap->last_dt;
    }

    g_autofree gchar *panel_text = snap->mem_ok
        ? g_strdup_printf("CPU %d%% MEM %d%%", snap->overall_pct, snap->mem_pct)
        : g_strdup_printf("CPU %d%% MEM --", snap->overall_pct);
    gtk_label_set_text(GTK_LABEL(cm->panel_label), panel_text);
    shell_widget_apply_mode_visibility(cm->base.mode, cm->icon_img, cm->panel_label);

    if (!snap->include_details)
        return;

    /* Restore single-threaded ownership of cached sysfs paths & proc_table */
    cm->freq_probed = snap->freq_probed;
    g_clear_pointer(&cm->freq_paths, g_ptr_array_unref);
    cm->freq_paths = g_steal_pointer(&snap->freq_paths);

    cm->fan_probed = snap->fan_probed;
    g_clear_pointer(&cm->fan_path, g_free);
    cm->fan_path = g_steal_pointer(&snap->fan_path);

    g_clear_pointer(&cm->proc_table, g_hash_table_destroy);
    cm->proc_table = g_steal_pointer(&snap->proc_table);

    if (snap->net_ok) {
        cm->prev_rx_bytes = snap->total_rx;
        cm->prev_tx_bytes = snap->total_tx;
        cm->prev_net_time = snap->net_time;
    }

    /* CPU overall + frequency */
    g_autofree gchar *cpu_text = snap->freq_ok
        ? g_strdup_printf("CPU: %d%% @ %.2f GHz (%d Threads)", snap->overall_pct, snap->max_ghz, snap->num_cores)
        : g_strdup_printf("CPU: %d%% (%d Threads)", snap->overall_pct, snap->num_cores);
    gtk_label_set_text(GTK_LABEL(cm->cpu_overall_label), cpu_text);

    /* Per-core 2-column paired layout grid */
    for (gint i = 0; i < snap->num_cores && i < MAX_CORES; i++) {
        if (!cm->core_items[i].box) {
            GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
            gtk_widget_set_valign(box, GTK_ALIGN_CENTER);

            g_autofree gchar *name_str = g_strdup_printf("C%02d", i + 1);
            GtkWidget *name_lbl = gtk_label_new(name_str);
            gtk_widget_add_css_class(name_lbl, "row-subtitle");
            gtk_widget_set_size_request(name_lbl, 30, -1);
            gtk_widget_set_valign(name_lbl, GTK_ALIGN_CENTER);
            gtk_label_set_xalign(GTK_LABEL(name_lbl), 0.0);

            GtkWidget *bar = gtk_level_bar_new_for_interval(0.0, 1.0);
            gtk_widget_set_hexpand(bar, TRUE);
            gtk_widget_set_size_request(bar, 80, 6);
            gtk_widget_set_valign(bar, GTK_ALIGN_CENTER);

            GtkWidget *pct_lbl = gtk_label_new("0%");
            gtk_widget_add_css_class(pct_lbl, "row-subtitle");
            gtk_widget_set_size_request(pct_lbl, 36, -1);
            gtk_widget_set_valign(pct_lbl, GTK_ALIGN_CENTER);
            gtk_label_set_xalign(GTK_LABEL(pct_lbl), 1.0);

            gtk_box_append(GTK_BOX(box), name_lbl);
            gtk_box_append(GTK_BOX(box), bar);
            gtk_box_append(GTK_BOX(box), pct_lbl);

            cm->core_items[i].box = box;
            cm->core_items[i].name_label = name_lbl;
            cm->core_items[i].bar = bar;
            cm->core_items[i].pct_label = pct_lbl;

            gint col = i % 2;
            gint row = i / 2;
            gtk_grid_attach(GTK_GRID(cm->cores_grid), box, col, row, 1, 1);
        }

        gtk_level_bar_set_value(GTK_LEVEL_BAR(cm->core_items[i].bar),
                                CLAMP(snap->core_pcts[i] / 100.0, 0.0, 1.0));
        g_autofree gchar *pct_str = g_strdup_printf("%.0f%%", snap->core_pcts[i]);
        gtk_label_set_text(GTK_LABEL(cm->core_items[i].pct_label), pct_str);
        gtk_widget_set_visible(cm->core_items[i].box, TRUE);
    }
    for (gint i = snap->num_cores; i < MAX_CORES; i++) {
        if (cm->core_items[i].box)
            gtk_widget_set_visible(cm->core_items[i].box, FALSE);
    }

    /* Memory */
    if (snap->mem_ok) {
        g_autofree gchar *mem_text = g_strdup_printf(
            "Memory: %.1f / %.1f GB (%d%%)", snap->mem_used_gb, snap->mem_total_gb, snap->mem_pct);
        gtk_label_set_text(GTK_LABEL(cm->mem_label), mem_text);
        gtk_level_bar_set_value(GTK_LEVEL_BAR(cm->mem_bar),
                                CLAMP((double)snap->mem_pct / 100.0, 0.0, 1.0));
    }

    /* Storage (in-place reuse when mount set is unchanged) */
    cpu_mem_apply_disks(cm, snap->disks);

    /* Network */
    if (snap->net_has_speed && cm->net_label) {
        g_autofree gchar *rx_str = snap->rx_speed >= 1024 * 1024
            ? g_strdup_printf("%.1f MB/s", snap->rx_speed / (1024.0 * 1024.0))
            : g_strdup_printf("%.0f KB/s", snap->rx_speed / 1024.0);
        g_autofree gchar *tx_str = snap->tx_speed >= 1024 * 1024
            ? g_strdup_printf("%.1f MB/s", snap->tx_speed / (1024.0 * 1024.0))
            : g_strdup_printf("%.0f KB/s", snap->tx_speed / 1024.0);
        g_autofree gchar *label_str = g_strdup_printf("Network: ⬇ %s   ⬆ %s", rx_str, tx_str);
        gtk_label_set_text(GTK_LABEL(cm->net_label), label_str);
    }

    /* Top processes (update 5 pre-created labels in place) */
    for (gint i = 0; i < TOP_PROCS; i++) {
        if (!cm->top_proc_labels[i])
            continue;
        if (i < snap->proc_count) {
            g_autofree gchar *row = NULL;
            if (snap->procs[i].mem_kb > 1024 * 1024)
                row = g_strdup_printf("%-16s  CPU: %.1f%%  MEM: %.1f GB",
                                      snap->procs[i].name, snap->procs[i].cpu_pct,
                                      snap->procs[i].mem_kb / (1024.0 * 1024.0));
            else if (snap->procs[i].mem_kb > 1024)
                row = g_strdup_printf("%-16s  CPU: %.1f%%  MEM: %.0f MB",
                                      snap->procs[i].name, snap->procs[i].cpu_pct,
                                      snap->procs[i].mem_kb / 1024.0);
            else
                row = g_strdup_printf("%-16s  CPU: %.1f%%  MEM: %lu KB",
                                      snap->procs[i].name, snap->procs[i].cpu_pct,
                                      (unsigned long)snap->procs[i].mem_kb);

            gtk_label_set_text(GTK_LABEL(cm->top_proc_labels[i]), row);
            gtk_widget_set_visible(cm->top_proc_labels[i], TRUE);
        } else {
            gtk_widget_set_visible(cm->top_proc_labels[i], FALSE);
        }
    }

    /* Temperature */
    if (snap->temp_ok) {
        g_autofree gchar *temp_text = g_strdup_printf("Temp: %.1f °C", snap->temp_c);
        gtk_label_set_text(GTK_LABEL(cm->temp_label), temp_text);
        gtk_widget_set_visible(cm->temp_label, TRUE);
    } else {
        gtk_widget_set_visible(cm->temp_label, FALSE);
    }

    /* Fan RPM */
    if (snap->fan_ok) {
        g_autofree gchar *fan_text = g_strdup_printf("Fan: %d RPM", snap->fan_rpm);
        gtk_label_set_text(GTK_LABEL(cm->fan_label), fan_text);
        gtk_widget_set_visible(cm->fan_label, TRUE);
    } else {
        gtk_widget_set_visible(cm->fan_label, FALSE);
    }

    /* Power Draw */
    if (snap->power_ok) {
        g_autofree gchar *power_text = g_strdup_printf("Power Draw: %.1f W", snap->power_watts);
        gtk_label_set_text(GTK_LABEL(cm->power_label), power_text);

        g_autofree gchar *sub_power = g_strdup_printf("Power: %.1f W", snap->power_watts);
        gtk_label_set_text(GTK_LABEL(cm->cpu_power_sublabel), sub_power);

        g_autofree gchar *badge_text = g_strdup_printf("[ %.1f W ]", snap->power_watts);
        gtk_label_set_text(GTK_LABEL(cm->power_badge), badge_text);
    } else {
        gtk_label_set_text(GTK_LABEL(cm->power_label), "Power Draw: 0.0 W (AC Power)");
        gtk_label_set_text(GTK_LABEL(cm->cpu_power_sublabel), "Power: 0.0 W");
        gtk_label_set_text(GTK_LABEL(cm->power_badge), "[ 0.0 W ]");
    }
    gtk_label_set_text(GTK_LABEL(cm->status_badge), "[ LIVE ]");
    gtk_widget_set_visible(cm->power_label, TRUE);
}

static void
on_cpu_mem_sample_done(GObject      *source_object G_GNUC_UNUSED,
                       GAsyncResult *res,
                       gpointer      user_data)
{
    g_autoptr(KajoAliveToken) tok = user_data;
    GTask *task = G_TASK(res);

    g_autoptr(GError) err = NULL;
    CpuMemSnapshot *snap = g_task_propagate_pointer(task, &err);

    GCancellable *task_cancel = g_task_get_cancellable(task);
    if ((task_cancel && g_cancellable_is_cancelled(task_cancel)) ||
        g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        cpu_mem_snapshot_free(snap);
        return;
    }

    CpuMemWidget *cm = kajo_alive_token_get(tok);
    if (!cm || !cm->enabled || task_cancel != cm->cancellable) {
        cpu_mem_snapshot_free(snap);
        return;
    }

    cm->sample_in_flight = FALSE;

    if (snap) {
        cpu_mem_apply_snapshot(cm, snap);
        cpu_mem_snapshot_free(snap);
    }

    if (cm->sample_pending) {
        gboolean next_detailed = cm->sample_pending_detailed ||
            cm->popover_mapped ||
            (cm->popover && gtk_widget_get_mapped(cm->popover));
        cm->sample_pending = FALSE;
        cm->sample_pending_detailed = FALSE;
        cpu_mem_dispatch_sample(cm, next_detailed);
    }
}

static void
cpu_mem_dispatch_sample(CpuMemWidget *cm, gboolean include_details)
{
    if (!cm || !cm->enabled || !cm->cancellable || !cm->alive)
        return;

    if (cm->sample_in_flight) {
        cm->sample_pending = TRUE;
        if (include_details)
            cm->sample_pending_detailed = TRUE;
        return;
    }

    CpuMemRequest *req = g_new0(CpuMemRequest, 1);
    req->include_details = include_details;
    req->prev_overall = cm->prev_overall;
    memcpy(req->prev_cores, cm->prev_cores, sizeof(req->prev_cores));
    req->has_prev = cm->has_prev;
    req->prev_rx_bytes = cm->prev_rx_bytes;
    req->prev_tx_bytes = cm->prev_tx_bytes;
    req->prev_net_time = cm->prev_net_time;

    if (include_details) {
        /* Transfer single-threaded ownership of proc_table & cached sysfs paths */
        req->proc_table = g_steal_pointer(&cm->proc_table);
        req->freq_probed = cm->freq_probed;
        req->freq_paths = g_steal_pointer(&cm->freq_paths);
        cm->freq_probed = FALSE;
        req->fan_probed = cm->fan_probed;
        req->fan_path = g_steal_pointer(&cm->fan_path);
        cm->fan_probed = FALSE;
    }

    cm->sample_in_flight = TRUE;
    GTask *task = g_task_new(NULL, cm->cancellable, on_cpu_mem_sample_done,
                             kajo_alive_token_ref(cm->alive));
    g_task_set_task_data(task, req, (GDestroyNotify)cpu_mem_request_free);
    g_task_run_in_thread(task, cpu_mem_sample_thread_func);
    g_object_unref(task);
}

/* --- Update Tick & Lifecycle Gating --- */

static gboolean
cpu_mem_should_poll(const CpuMemWidget *cm)
{
    if (!cm || !cm->enabled)
        return FALSE;

    if (cm->base.app && !shell_app_is_session_active(cm->base.app))
        return FALSE;

    if (cm->popover_mapped)
        return TRUE;

    return cm->panel_active &&
           (cm->base.mode == WIDGET_MODE_LABEL || cm->base.mode == WIDGET_MODE_FULL);
}

static void
cpu_mem_update(CpuMemWidget *cm)
{
    if (!cm)
        return;
    gboolean popover_open = cm->popover_mapped || (cm->popover && gtk_widget_get_mapped(cm->popover));
    cpu_mem_dispatch_sample(cm, popover_open);
}

static gboolean
cpu_mem_tick(gpointer user_data)
{
    CpuMemWidget *cm = (CpuMemWidget *)user_data;
    if (!cpu_mem_should_poll(cm)) {
        if (cm)
            cm->timer_id = 0;
        return G_SOURCE_REMOVE;
    }

    cpu_mem_update(cm);
    return G_SOURCE_CONTINUE;
}

static void
cpu_mem_sync_timer(CpuMemWidget *cm, gboolean refresh_now)
{
    if (!cm)
        return;

    if (cpu_mem_should_poll(cm)) {
        if (refresh_now || cm->timer_id == 0)
            cpu_mem_update(cm);
        if (cm->timer_id == 0) {
            cm->timer_id = g_timeout_add_seconds(CPU_MEM_INTERVAL_SECONDS, cpu_mem_tick, cm);
        }
    } else {
        if (cm->timer_id > 0) {
            g_source_remove(cm->timer_id);
            cm->timer_id = 0;
        }
        cm->sample_pending = FALSE;
        cm->sample_pending_detailed = FALSE;
    }
}

/* --- Test inspection helpers --- */

guint
cpu_mem_widget_get_timer_id(const ShellWidget *widget)
{
    const CpuMemWidget *cm = (const CpuMemWidget *)widget;
    return cm ? cm->timer_id : 0;
}

gboolean
cpu_mem_widget_is_sample_in_flight(const ShellWidget *widget)
{
    const CpuMemWidget *cm = (const CpuMemWidget *)widget;
    return cm ? cm->sample_in_flight : FALSE;
}

gboolean
cpu_mem_widget_is_sample_pending(const ShellWidget *widget)
{
    const CpuMemWidget *cm = (const CpuMemWidget *)widget;
    return cm ? cm->sample_pending : FALSE;
}

gboolean
cpu_mem_widget_is_sample_pending_detailed(const ShellWidget *widget)
{
    const CpuMemWidget *cm = (const CpuMemWidget *)widget;
    return cm ? cm->sample_pending_detailed : FALSE;
}

GtkWidget *
cpu_mem_widget_get_panel_label(const ShellWidget *widget)
{
    const CpuMemWidget *cm = (const CpuMemWidget *)widget;
    return cm ? cm->panel_label : NULL;
}

GtkWidget *
cpu_mem_widget_get_popover(const ShellWidget *widget)
{
    const CpuMemWidget *cm = (const CpuMemWidget *)widget;
    return cm ? cm->popover : NULL;
}

void
cpu_mem_widget_trigger_update(ShellWidget *widget, gboolean include_details)
{
    cpu_mem_dispatch_sample((CpuMemWidget *)widget, include_details);
}

void
cpu_mem_widget_set_worker_delay_us_for_test(guint delay_us)
{
    cpu_mem_test_worker_delay_us = delay_us;
}

/* ─── Declarative GtkPopover Template Subclass ─── */

typedef struct _ShellCpuMemPopover {
    GtkPopover parent_instance;

    GtkWidget *cpu_overall_label;
    GtkWidget *cpu_power_sublabel;
    GtkWidget *cores_grid;
    GtkWidget *mem_label;
    GtkWidget *mem_bar;
    GtkWidget *disks_box;
    GtkWidget *net_label;
    GtkWidget *top_procs_box;
    GtkWidget *temp_label;
    GtkWidget *fan_label;
    GtkWidget *power_label;
    GtkWidget *status_badge;
    GtkWidget *power_badge;
    GtkWidget *open_monitor_btn;
    gboolean   template_disposed;
} ShellCpuMemPopover;

typedef struct _ShellCpuMemPopoverClass {
    GtkPopoverClass parent_class;
} ShellCpuMemPopoverClass;

G_DEFINE_TYPE(ShellCpuMemPopover, shell_cpu_mem_popover, GTK_TYPE_POPOVER)

static void
shell_cpu_mem_popover_dispose(GObject *object)
{
    ShellCpuMemPopover *self = (ShellCpuMemPopover *)object;
    if (!self->template_disposed) {
        self->template_disposed = TRUE;
        gtk_widget_dispose_template(GTK_WIDGET(self), shell_cpu_mem_popover_get_type());
    }
    G_OBJECT_CLASS(shell_cpu_mem_popover_parent_class)->dispose(object);
}

static void
shell_cpu_mem_popover_init(ShellCpuMemPopover *self)
{
    gtk_widget_init_template(GTK_WIDGET(self));
}

static void
shell_cpu_mem_popover_class_init(ShellCpuMemPopoverClass *klass)
{
    GObjectClass *object_class = G_OBJECT_CLASS(klass);
    GtkWidgetClass *widget_class = GTK_WIDGET_CLASS(klass);

    object_class->dispose = shell_cpu_mem_popover_dispose;

    gtk_widget_class_set_template_from_resource(
        widget_class, "/org/kajo/shell/ui/cpu_mem_popover.ui");

    gtk_widget_class_bind_template_child(widget_class, ShellCpuMemPopover, cpu_overall_label);
    gtk_widget_class_bind_template_child(widget_class, ShellCpuMemPopover, cpu_power_sublabel);
    gtk_widget_class_bind_template_child(widget_class, ShellCpuMemPopover, cores_grid);
    gtk_widget_class_bind_template_child(widget_class, ShellCpuMemPopover, mem_label);
    gtk_widget_class_bind_template_child(widget_class, ShellCpuMemPopover, mem_bar);
    gtk_widget_class_bind_template_child(widget_class, ShellCpuMemPopover, disks_box);
    gtk_widget_class_bind_template_child(widget_class, ShellCpuMemPopover, net_label);
    gtk_widget_class_bind_template_child(widget_class, ShellCpuMemPopover, top_procs_box);
    gtk_widget_class_bind_template_child(widget_class, ShellCpuMemPopover, temp_label);
    gtk_widget_class_bind_template_child(widget_class, ShellCpuMemPopover, fan_label);
    gtk_widget_class_bind_template_child(widget_class, ShellCpuMemPopover, power_label);
    gtk_widget_class_bind_template_child(widget_class, ShellCpuMemPopover, status_badge);
    gtk_widget_class_bind_template_child(widget_class, ShellCpuMemPopover, power_badge);
    gtk_widget_class_bind_template_child(widget_class, ShellCpuMemPopover, open_monitor_btn);
}

static void
on_open_monitor_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    CpuMemWidget *cm = user_data;
    if (cm && cm->popover)
        gtk_popover_popdown(GTK_POPOVER(cm->popover));
    const gchar *argv[] = { "kajo-monitor", NULL };
    kajo_spawn_detached_argv(NULL, argv, NULL, NULL);
}

/* --- Widget interface --- */

static void
on_cpu_mem_popover_map(GtkWidget *widget G_GNUC_UNUSED, gpointer user_data)
{
    CpuMemWidget *cm = user_data;
    if (cm) {
        cm->popover_mapped = TRUE;
        cpu_mem_sync_timer(cm, TRUE);
    }
}

static void
on_cpu_mem_popover_unmap(GtkWidget *widget G_GNUC_UNUSED, gpointer user_data)
{
    CpuMemWidget *cm = user_data;
    if (cm) {
        cm->popover_mapped = FALSE;
        cpu_mem_sync_timer(cm, FALSE);
    }
}

static ShellWidget *
cpu_mem_create(ShellCompositor *compositor G_GNUC_UNUSED)
{
    CpuMemWidget *cm = g_new0(CpuMemWidget, 1);
    cm->alive = kajo_alive_token_new(cm);
    cm->disk_rows = g_ptr_array_new_with_free_func(disk_row_item_free);

    /* Panel button child hbox */
    cm->icon_img = gtk_image_new_from_icon_name("fl-cpu-symbolic");
    cm->panel_label = gtk_label_new("CPU --% MEM --%");
    GtkWidget *hbox = shell_widget_pack_bar_box(cm->icon_img, cm->panel_label);

    /* Menu button */
    cm->button = gtk_menu_button_new();
    gtk_menu_button_set_has_frame(GTK_MENU_BUTTON(cm->button), FALSE);
    gtk_menu_button_set_child(GTK_MENU_BUTTON(cm->button), hbox);
    gtk_widget_add_css_class(cm->button, "flat");
    gtk_widget_add_css_class(cm->button, "shell-widget");
    gtk_widget_add_css_class(cm->button, "shell-widget-cpu-mem");

    /* Instantiate Declarative Popover */
    ShellCpuMemPopover *popover = g_object_new(shell_cpu_mem_popover_get_type(), NULL);
    cm->popover = GTK_WIDGET(popover);

    cm->cpu_overall_label = popover->cpu_overall_label;
    cm->cpu_power_sublabel = popover->cpu_power_sublabel;
    cm->cores_grid = popover->cores_grid;
    cm->mem_label = popover->mem_label;
    cm->mem_bar = popover->mem_bar;
    cm->disks_box = popover->disks_box;
    cm->net_label = popover->net_label;
    cm->top_procs_box = popover->top_procs_box;
    cm->temp_label = popover->temp_label;
    cm->fan_label = popover->fan_label;
    cm->power_label = popover->power_label;
    cm->status_badge = popover->status_badge;
    cm->power_badge = popover->power_badge;
    if (popover->open_monitor_btn)
        g_signal_connect(popover->open_monitor_btn, "clicked",
                         G_CALLBACK(on_open_monitor_clicked), cm);

    /* Pre-create 5 reusable process row labels */
    for (gint i = 0; i < TOP_PROCS; i++) {
        GtkWidget *lbl = gtk_label_new("");
        gtk_label_set_xalign(GTK_LABEL(lbl), 0.0);
        gtk_widget_add_css_class(lbl, "process-row");
        gtk_widget_set_visible(lbl, FALSE);
        gtk_box_append(GTK_BOX(cm->top_procs_box), lbl);
        cm->top_proc_labels[i] = lbl;
    }

    g_signal_connect(cm->popover, "map", G_CALLBACK(on_cpu_mem_popover_map), cm);
    g_signal_connect(cm->popover, "unmap", G_CALLBACK(on_cpu_mem_popover_unmap), cm);

    gtk_menu_button_set_popover(GTK_MENU_BUTTON(cm->button), cm->popover);

    return (ShellWidget *)cm;
}

static void
cpu_mem_disable(ShellWidget *widget)
{
    CpuMemWidget *cm = (CpuMemWidget *)widget;
    if (!cm)
        return;
    cm->enabled = FALSE;
    if (cm->timer_id > 0) {
        g_source_remove(cm->timer_id);
        cm->timer_id = 0;
    }
    if (cm->cancellable) {
        g_cancellable_cancel(cm->cancellable);
        g_clear_object(&cm->cancellable);
    }
    cm->sample_in_flight = FALSE;
    cm->sample_pending = FALSE;
    cm->sample_pending_detailed = FALSE;
}

static void
cpu_mem_destroy(ShellWidget *widget)
{
    CpuMemWidget *cm = (CpuMemWidget *)widget;
    if (!cm)
        return;

    cpu_mem_disable(widget);

    if (cm->popover)
        g_signal_handlers_disconnect_by_data(cm->popover, cm);

    kajo_alive_token_invalidate(cm->alive);
    g_clear_pointer(&cm->alive, kajo_alive_token_unref);

    g_clear_pointer(&cm->proc_table, g_hash_table_destroy);
    g_clear_pointer(&cm->freq_paths, g_ptr_array_unref);
    g_clear_pointer(&cm->fan_path, g_free);
    g_clear_pointer(&cm->disk_rows, g_ptr_array_unref);

    g_free(cm);
}

static GtkWidget *
cpu_mem_get_widget(ShellWidget *widget)
{
    return ((CpuMemWidget *)widget)->button;
}

static void
cpu_mem_enable(ShellWidget *widget)
{
    CpuMemWidget *cm = (CpuMemWidget *)widget;
    if (!cm)
        return;
    if (cm->icon_img)
        gtk_image_set_pixel_size(GTK_IMAGE(cm->icon_img), shell_widget_get_icon_size(widget));
    shell_widget_apply_mode_visibility(widget->mode, cm->icon_img, cm->panel_label);

    cm->panel_active = widget->app ? shell_app_is_panel_active(widget->app) : TRUE;
    cm->popover_mapped = (cm->popover && gtk_widget_get_mapped(cm->popover));

    if (!cm->enabled) {
        cm->enabled = TRUE;
        g_clear_object(&cm->cancellable);
        cm->cancellable = g_cancellable_new();
        cm->sample_in_flight = FALSE;
        cm->sample_pending = FALSE;
        cm->sample_pending_detailed = FALSE;
    }
    cpu_mem_sync_timer(cm, TRUE);
}

static void
cpu_mem_set_active(ShellWidget *widget, gboolean active)
{
    CpuMemWidget *cm = (CpuMemWidget *)widget;
    if (!cm)
        return;

    gboolean was_active = cm->panel_active;
    cm->panel_active = active;
    shell_widget_apply_mode_visibility(widget->mode, cm->icon_img, cm->panel_label);
    cpu_mem_sync_timer(cm, active && !was_active);
}

const ShellWidgetClass cpu_mem_widget_class = {
    .id         = "cpu-mem",
    .name       = "CPU & Memory",
    .create     = cpu_mem_create,
    .destroy    = cpu_mem_destroy,
    .get_widget = cpu_mem_get_widget,
    .enable     = cpu_mem_enable,
    .disable    = cpu_mem_disable,
    .set_active = cpu_mem_set_active,
};
