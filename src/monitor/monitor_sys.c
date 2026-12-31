#define _GNU_SOURCE
#include "monitor_sys.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <ifaddrs.h>
#include <mntent.h>
#include <net/if.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/statvfs.h>
#include <unistd.h>

/* --- Ring Buffer --- */

void
monitor_ring_init(MonitorRing *r, double fill_val, gboolean prefill)
{
    if (!r)
        return;
    memset(r, 0, sizeof(*r));
    if (prefill) {
        for (int i = 0; i < MONITOR_RING_CAP; i++)
            r->data[i] = fill_val;
        r->count = MONITOR_RING_CAP;
    }
}

void
monitor_ring_push(MonitorRing *r, double val)
{
    if (!r)
        return;
    r->data[r->head] = val;
    r->head = (r->head + 1) % MONITOR_RING_CAP;
    if (r->count < MONITOR_RING_CAP)
        r->count++;
}

double
monitor_ring_get(const MonitorRing *r, int idx)
{
    if (!r || idx < 0 || idx >= r->count)
        return 0.0;
    int start = (r->count == MONITOR_RING_CAP) ? r->head : 0;
    return r->data[(start + idx) % MONITOR_RING_CAP];
}

double
monitor_ring_last(const MonitorRing *r)
{
    if (!r || r->count == 0)
        return 0.0;
    int pos = (r->head + MONITOR_RING_CAP - 1) % MONITOR_RING_CAP;
    return r->data[pos];
}

int
monitor_ring_count(const MonitorRing *r)
{
    return r ? r->count : 0;
}

/* --- Free Helpers --- */

static void
monitor_proc_free(gpointer p)
{
    MonitorProc *mp = p;
    if (!mp)
        return;
    g_free(mp->user);
    g_free(mp->name);
    g_free(mp->cmd);
    g_free(mp->unit);
    g_free(mp);
}

static void
monitor_disk_free(gpointer p)
{
    MonitorDisk *d = p;
    if (!d)
        return;
    g_free(d->dev_name);
    g_free(d->mount_dir);
    g_free(d->fs_type);
    g_free(d);
}

static void
monitor_net_free(gpointer p)
{
    MonitorNetIf *n = p;
    if (!n)
        return;
    g_free(n->name);
    g_free(n->ip_addr);
    g_free(n);
}

static void
monitor_sensor_free(gpointer p)
{
    MonitorSensor *s = p;
    if (!s)
        return;
    g_free(s->label);
    g_free(s);
}

static void
monitor_fan_free(gpointer p)
{
    MonitorFan *f = p;
    if (!f)
        return;
    g_free(f->label);
    g_free(f);
}

void
monitor_snapshot_free(MonitorSnapshot *snap)
{
    if (!snap)
        return;
    g_free(snap->cpu_model);
    g_free(snap->governor);
    g_free(snap->disk_device_label);
    g_free(snap->gpu.name);
    g_free(snap->bat_status);
    g_clear_pointer(&snap->disks, g_ptr_array_unref);
    g_clear_pointer(&snap->nets, g_ptr_array_unref);
    g_clear_pointer(&snap->sensors, g_ptr_array_unref);
    g_clear_pointer(&snap->fans, g_ptr_array_unref);
    g_clear_pointer(&snap->procs, g_ptr_array_unref);
    g_free(snap);
}

void
monitor_proc_detail_free(MonitorProcDetail *detail)
{
    if (!detail)
        return;
    g_free(detail->exe);
    g_free(detail->cwd);
    g_free(detail->cmdline);
    g_free(detail->unit);
    g_free(detail);
}

/* --- Collector Internal State --- */

typedef struct {
    guint64 total;
    guint64 idle;
    guint64 kernel;
} CpuTick;

typedef struct {
    guint64 cpu_ticks;
    guint64 io_read;
    guint64 io_write;
} PrevProcSample;

typedef struct {
    guint64 rx;
    guint64 tx;
} PrevNetSample;

struct _MonitorCollector {
    char *proc_root;
    char *sys_root;

    long page_kb;
    long clk_tck;

    gint64 prev_mono_us;

    /* CPU state */
    gboolean has_prev_cpu;
    CpuTick  prev_overall;
    CpuTick  prev_cores[MONITOR_MAX_CORES];
    int      num_cores;
    char    *cpu_model;

    /* Diskstats state */
    gboolean has_prev_disk;
    guint64  prev_disk_read_sec;
    guint64  prev_disk_write_sec;
    guint64  prev_disk_io_ms;

    /* Net state */
    GHashTable *prev_net; /* char* -> PrevNetSample* */

    /* Process state */
    GHashTable *prev_procs; /* GINT_TO_POINTER(pid) -> PrevProcSample* */
    GHashTable *uid_cache;  /* GUINT_TO_POINTER(uid) -> char* */

    /* RAPL energy state */
    gboolean has_prev_rapl;
    guint64  prev_rapl_uj;
    char    *rapl_path;
    gboolean rapl_probed;
};

static char *
read_small_file(const char *path)
{
    char *buf = NULL;
    gsize len = 0;
    if (!g_file_get_contents(path, &buf, &len, NULL))
        return NULL;
    g_strstrip(buf);
    return buf;
}

static gboolean
read_u64_file(const char *path, guint64 *out)
{
    g_autofree char *s = read_small_file(path);
    if (!s || !s[0])
        return FALSE;
    char *end = NULL;
    errno = 0;
    unsigned long long v = strtoull(s, &end, 10);
    if (errno != 0 || end == s)
        return FALSE;
    *out = (guint64)v;
    return TRUE;
}

static const char *
lookup_user(MonitorCollector *col, uid_t uid)
{
    gpointer key = GUINT_TO_POINTER((guint)uid);
    const char *cached = g_hash_table_lookup(col->uid_cache, key);
    if (cached)
        return cached;

    char buf[1024];
    struct passwd pw;
    struct passwd *res = NULL;
    char *name = NULL;
    if (getpwuid_r(uid, &pw, buf, sizeof(buf), &res) == 0 && res && res->pw_name)
        name = g_strdup(res->pw_name);
    else
        name = g_strdup_printf("%u", (guint)uid);

    g_hash_table_insert(col->uid_cache, key, name);
    return name;
}

char *
monitor_parse_cgroup_unit(const char *cgroup_text)
{
    if (!cgroup_text || !*cgroup_text)
        return NULL;

    g_auto(GStrv) lines = g_strsplit(cgroup_text, "\n", -1);
    for (int i = 0; lines[i]; i++) {
        const char *colon = strrchr(lines[i], ':');
        const char *path = colon ? (colon + 1) : lines[i];
        g_autofree char *clean = g_strstrip(g_strdup(path));
        if (!clean || !clean[0])
            continue;

        g_auto(GStrv) parts = g_strsplit(clean, "/", -1);
        for (int j = g_strv_length(parts) - 1; j >= 0; j--) {
            const char *seg = parts[j];
            if (!seg || !seg[0])
                continue;
            if (g_str_has_suffix(seg, ".scope") || g_str_has_suffix(seg, ".service"))
                return g_strdup(seg);
        }
    }
    return NULL;
}

static char *
read_cmdline_clean(const char *path)
{
    g_autofree char *raw = NULL;
    gsize len = 0;
    if (!g_file_get_contents(path, &raw, &len, NULL) || len == 0)
        return NULL;
    for (gsize i = 0; i < len; i++) {
        if (raw[i] == '\0')
            raw[i] = ' ';
    }
    char *res = g_strstrip(g_strndup(raw, len));
    if (!res || !res[0]) {
        g_free(res);
        return NULL;
    }
    return res;
}

/* --- Sub-samplers --- */

static void
sample_cpu(MonitorCollector *col, MonitorSnapshot *snap, guint64 *out_delta_total)
{
    *out_delta_total = 0;
    g_autofree char *stat_path = g_build_filename(col->proc_root, "stat", NULL);
    g_autofree char *text = NULL;
    if (!g_file_get_contents(stat_path, &text, NULL, NULL))
        return;

    CpuTick cur_overall = { 0 };
    CpuTick cur_cores[MONITOR_MAX_CORES];
    memset(cur_cores, 0, sizeof(cur_cores));
    int cores_seen = 0;

    g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
    for (int i = 0; lines[i]; i++) {
        const char *ln = lines[i];
        if (!g_str_has_prefix(ln, "cpu"))
            continue;

        guint64 user = 0, nice = 0, sys = 0, idle = 0, iowait = 0;
        guint64 irq = 0, softirq = 0, steal = 0;
        const char *sp = strchr(ln, ' ');
        if (!sp)
            continue;
        int n = sscanf(sp, " %llu %llu %llu %llu %llu %llu %llu %llu",
                       (unsigned long long *)&user, (unsigned long long *)&nice,
                       (unsigned long long *)&sys, (unsigned long long *)&idle,
                       (unsigned long long *)&iowait, (unsigned long long *)&irq,
                       (unsigned long long *)&softirq, (unsigned long long *)&steal);
        if (n < 4)
            continue;

        CpuTick tk;
        tk.idle = idle + iowait;
        tk.kernel = sys + irq + softirq;
        tk.total = user + nice + sys + idle + iowait + irq + softirq + steal;

        if (ln[3] == ' ') {
            cur_overall = tk;
        } else if (isdigit((unsigned char)ln[3])) {
            int idx = atoi(ln + 3);
            if (idx >= 0 && idx < MONITOR_MAX_CORES) {
                cur_cores[idx] = tk;
                if (idx + 1 > cores_seen)
                    cores_seen = idx + 1;
            }
        }
    }

    snap->num_cores = cores_seen > 0 ? cores_seen : col->num_cores;
    col->num_cores = snap->num_cores;

    if (col->has_prev_cpu) {
        guint64 dt = cur_overall.total - col->prev_overall.total;
        guint64 di = cur_overall.idle - col->prev_overall.idle;
        guint64 dk = cur_overall.kernel - col->prev_overall.kernel;
        *out_delta_total = dt;
        if (dt > 0) {
            snap->cpu_total_pct = CLAMP((double)(dt - di) * 100.0 / (double)dt, 0.0, 100.0);
            snap->cpu_kernel_pct = CLAMP((double)dk * 100.0 / (double)dt, 0.0, 100.0);
        }
        for (int i = 0; i < snap->num_cores; i++) {
            guint64 cdt = cur_cores[i].total - col->prev_cores[i].total;
            guint64 cdi = cur_cores[i].idle - col->prev_cores[i].idle;
            if (cdt > 0)
                snap->core_pct[i] = CLAMP((double)(cdt - cdi) * 100.0 / (double)cdt, 0.0, 100.0);
        }
    }

    col->prev_overall = cur_overall;
    memcpy(col->prev_cores, cur_cores, sizeof(cur_cores));
    col->has_prev_cpu = TRUE;

    /* CPU frequencies */
    double sum_ghz = 0.0, max_ghz = 0.0;
    int freq_n = 0;
    for (int i = 0; i < snap->num_cores; i++) {
        g_autofree char *fp = g_strdup_printf(
            "%s/devices/system/cpu/cpu%d/cpufreq/scaling_cur_freq", col->sys_root, i);
        guint64 khz = 0;
        if (read_u64_file(fp, &khz) && khz > 0) {
            double ghz = (double)khz / 1000000.0;
            snap->core_ghz[i] = ghz;
            sum_ghz += ghz;
            if (ghz > max_ghz)
                max_ghz = ghz;
            freq_n++;
        }
    }
    if (freq_n > 0) {
        snap->avg_ghz = sum_ghz / (double)freq_n;
        snap->max_ghz = max_ghz;
    }

    if (!col->cpu_model) {
        g_autofree char *ci_path = g_build_filename(col->proc_root, "cpuinfo", NULL);
        g_autofree char *ci = NULL;
        if (g_file_get_contents(ci_path, &ci, NULL, NULL)) {
            g_auto(GStrv) cl = g_strsplit(ci, "\n", -1);
            for (int i = 0; cl[i]; i++) {
                if (g_str_has_prefix(cl[i], "model name")) {
                    const char *colon = strchr(cl[i], ':');
                    if (colon) {
                        col->cpu_model = g_strstrip(g_strdup(colon + 1));
                        break;
                    }
                }
            }
        }
    }
    snap->cpu_model = g_strdup(col->cpu_model ? col->cpu_model : "CPU");

    g_autofree char *gov_path = g_strdup_printf(
        "%s/devices/system/cpu/cpu0/cpufreq/scaling_governor", col->sys_root);
    snap->governor = read_small_file(gov_path);
}

static void
sample_memory(MonitorCollector *col, MonitorSnapshot *snap)
{
    g_autofree char *path = g_build_filename(col->proc_root, "meminfo", NULL);
    g_autofree char *text = NULL;
    if (!g_file_get_contents(path, &text, NULL, NULL))
        return;

    guint64 total_kb = 0, avail_kb = 0, buffers_kb = 0, cached_kb = 0;
    guint64 sreclaim_kb = 0, swap_total_kb = 0, swap_free_kb = 0;

    g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
    for (int i = 0; lines[i]; i++) {
        unsigned long long v = 0;
        if (sscanf(lines[i], "MemTotal: %llu", &v) == 1) total_kb = v;
        else if (sscanf(lines[i], "MemAvailable: %llu", &v) == 1) avail_kb = v;
        else if (sscanf(lines[i], "Buffers: %llu", &v) == 1) buffers_kb = v;
        else if (sscanf(lines[i], "Cached: %llu", &v) == 1) cached_kb = v;
        else if (sscanf(lines[i], "SReclaimable: %llu", &v) == 1) sreclaim_kb = v;
        else if (sscanf(lines[i], "SwapTotal: %llu", &v) == 1) swap_total_kb = v;
        else if (sscanf(lines[i], "SwapFree: %llu", &v) == 1) swap_free_kb = v;
    }

    const double kb_to_gb = 1.0 / (1024.0 * 1024.0);
    guint64 used_kb = total_kb > avail_kb ? (total_kb - avail_kb) : 0;
    guint64 cache_kb = cached_kb + sreclaim_kb;
    guint64 active_kb = used_kb;

    snap->mem_total_gb = (double)total_kb * kb_to_gb;
    snap->mem_available_gb = (double)avail_kb * kb_to_gb;
    snap->mem_used_gb = (double)used_kb * kb_to_gb;
    snap->mem_buffers_gb = (double)buffers_kb * kb_to_gb;
    snap->mem_cache_gb = (double)cache_kb * kb_to_gb;
    snap->mem_active_gb = (double)active_kb * kb_to_gb;
    snap->swap_total_gb = (double)swap_total_kb * kb_to_gb;
    snap->swap_used_gb = (double)(swap_total_kb > swap_free_kb ? swap_total_kb - swap_free_kb : 0) * kb_to_gb;
    if (total_kb > 0)
        snap->mem_pct = CLAMP((double)used_kb * 100.0 / (double)total_kb, 0.0, 100.0);

    /* ZRAM stats if present */
    g_autofree char *zpath = g_build_filename(col->sys_root, "block", "zram0", "mm_stat", NULL);
    g_autofree char *ztxt = read_small_file(zpath);
    if (ztxt) {
        unsigned long long orig_b = 0, compr_b = 0;
        if (sscanf(ztxt, "%llu %llu", &orig_b, &compr_b) == 2) {
            const double b_to_gb = 1.0 / (1024.0 * 1024.0 * 1024.0);
            snap->zram_orig_gb = (double)orig_b * b_to_gb;
            snap->zram_used_gb = (double)compr_b * b_to_gb;
        }
    }
}

static gboolean
is_whole_disk_name(const char *name)
{
    if (!name || !name[0])
        return FALSE;
    if (g_str_has_prefix(name, "nvme") && strchr(name, 'p') == NULL)
        return TRUE;
    if (g_str_has_prefix(name, "sd") && strlen(name) == 3 && isalpha((unsigned char)name[2]))
        return TRUE;
    if (g_str_has_prefix(name, "vd") && strlen(name) == 3 && isalpha((unsigned char)name[2]))
        return TRUE;
    return FALSE;
}

static void
sample_disks(MonitorCollector *col, MonitorSnapshot *snap, double dt_sec)
{
    g_autofree char *ds_path = g_build_filename(col->proc_root, "diskstats", NULL);
    g_autofree char *text = NULL;
    if (g_file_get_contents(ds_path, &text, NULL, NULL)) {
        guint64 rd_sec = 0, wr_sec = 0, io_ms = 0;
        g_autofree char *primary = NULL;
        g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
        for (int i = 0; lines[i]; i++) {
            char name[64] = { 0 };
            unsigned long long d_rd_ops = 0, d_rd_m = 0, d_rd_sec = 0, d_rd_ms = 0;
            unsigned long long d_wr_ops = 0, d_wr_m = 0, d_wr_sec = 0, d_wr_ms = 0;
            unsigned long long d_in_flight = 0, d_io_ms = 0;
            int n = sscanf(lines[i], " %*u %*u %63s %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu",
                           name, &d_rd_ops, &d_rd_m, &d_rd_sec, &d_rd_ms,
                           &d_wr_ops, &d_wr_m, &d_wr_sec, &d_wr_ms,
                           &d_in_flight, &d_io_ms);
            if (n >= 11 && is_whole_disk_name(name)) {
                rd_sec += d_rd_sec;
                wr_sec += d_wr_sec;
                io_ms += d_io_ms;
                if (!primary)
                    primary = g_strdup(name);
            }
        }
        snap->disk_device_label = primary ? g_steal_pointer(&primary) : g_strdup("Block I/O");

        if (col->has_prev_disk && dt_sec > 0.05) {
            guint64 dr = rd_sec >= col->prev_disk_read_sec ? (rd_sec - col->prev_disk_read_sec) : 0;
            guint64 dw = wr_sec >= col->prev_disk_write_sec ? (wr_sec - col->prev_disk_write_sec) : 0;
            guint64 dm = io_ms >= col->prev_disk_io_ms ? (io_ms - col->prev_disk_io_ms) : 0;
            snap->disk_read_mb_s = ((double)dr * 512.0) / (1024.0 * 1024.0) / dt_sec;
            snap->disk_write_mb_s = ((double)dw * 512.0) / (1024.0 * 1024.0) / dt_sec;
            snap->disk_active_pct = CLAMP((double)dm / (dt_sec * 10.0), 0.0, 100.0);
        }
        col->prev_disk_read_sec = rd_sec;
        col->prev_disk_write_sec = wr_sec;
        col->prev_disk_io_ms = io_ms;
        col->has_prev_disk = TRUE;
    }

    /* Mounted filesystems (only on real /proc) */
    if (g_strcmp0(col->proc_root, "/proc") != 0)
        return;

    FILE *fp = setmntent("/proc/mounts", "r");
    if (!fp)
        return;

    g_autoptr(GHashTable) seen_dev = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    struct mntent *ent;
    while ((ent = getmntent(fp)) != NULL) {
        if (!g_str_has_prefix(ent->mnt_fsname, "/dev/"))
            continue;
        if (g_str_has_prefix(ent->mnt_fsname, "/dev/loop"))
            continue;
        if (g_strcmp0(ent->mnt_type, "squashfs") == 0)
            continue;

        g_autofree char *dev_base = g_path_get_basename(ent->mnt_fsname);
        MonitorDisk *existing = g_hash_table_lookup(seen_dev, dev_base);
        if (existing) {
            /* Keep the shortest mount path (e.g. "/" over bind-mounted subdirs) */
            if (strlen(ent->mnt_dir) < strlen(existing->mount_dir)) {
                g_free(existing->mount_dir);
                existing->mount_dir = g_strdup(ent->mnt_dir);
            }
            continue;
        }

        struct statvfs sv;
        if (statvfs(ent->mnt_dir, &sv) != 0 || sv.f_blocks == 0)
            continue;

        MonitorDisk *d = g_new0(MonitorDisk, 1);
        d->dev_name = g_steal_pointer(&dev_base);
        d->mount_dir = g_strdup(ent->mnt_dir);
        d->fs_type = g_strdup(ent->mnt_type);
        double total = (double)sv.f_blocks * (double)sv.f_frsize;
        double avail = (double)sv.f_bavail * (double)sv.f_frsize;
        double used = total > avail ? (total - avail) : 0.0;
        const double b_to_gb = 1.0 / (1024.0 * 1024.0 * 1024.0);
        d->total_gb = total * b_to_gb;
        d->used_gb = used * b_to_gb;
        d->pct = total > 0.0 ? (int)CLAMP((used * 100.0 / total) + 0.5, 0.0, 100.0) : 0;
        g_hash_table_insert(seen_dev, g_strdup(d->dev_name), d);
        g_ptr_array_add(snap->disks, d);
    }
    endmntent(fp);
}

static void
sample_network(MonitorCollector *col, MonitorSnapshot *snap, double dt_sec)
{
    g_autoptr(GHashTable) ips = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    g_autoptr(GHashTable) up_map = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);

    if (g_strcmp0(col->proc_root, "/proc") == 0) {
        struct ifaddrs *ifaddr = NULL;
        if (getifaddrs(&ifaddr) == 0) {
            for (struct ifaddrs *ifa = ifaddr; ifa; ifa = ifa->ifa_next) {
                if (!ifa->ifa_name)
                    continue;
                if (ifa->ifa_flags & IFF_UP)
                    g_hash_table_insert(up_map, g_strdup(ifa->ifa_name), GINT_TO_POINTER(1));
                if (ifa->ifa_addr && ifa->ifa_addr->sa_family == AF_INET) {
                    char addr[INET_ADDRSTRLEN] = { 0 };
                    struct sockaddr_in *sa = (struct sockaddr_in *)ifa->ifa_addr;
                    if (inet_ntop(AF_INET, &sa->sin_addr, addr, sizeof(addr)))
                        g_hash_table_replace(ips, g_strdup(ifa->ifa_name), g_strdup(addr));
                }
            }
            freeifaddrs(ifaddr);
        }
    }

    g_autofree char *path = g_build_filename(col->proc_root, "net", "dev", NULL);
    g_autofree char *text = NULL;
    if (!g_file_get_contents(path, &text, NULL, NULL))
        return;

    g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
    for (int i = 2; lines[i]; i++) {
        const char *colon = strchr(lines[i], ':');
        if (!colon)
            continue;
        g_autofree char *name = g_strstrip(g_strndup(lines[i], (gsize)(colon - lines[i])));
        if (!name || !name[0] || g_strcmp0(name, "lo") == 0)
            continue;

        unsigned long long rx = 0, tx = 0;
        int n = sscanf(colon + 1, " %llu %*u %*u %*u %*u %*u %*u %*u %llu", &rx, &tx);
        if (n != 2)
            continue;

        MonitorNetIf *ni = g_new0(MonitorNetIf, 1);
        ni->name = g_strdup(name);
        ni->rx_bytes = rx;
        ni->tx_bytes = tx;
        ni->up = g_hash_table_contains(up_map, name);
        const char *ip = g_hash_table_lookup(ips, name);
        ni->ip_addr = g_strdup(ip ? ip : "—");

        PrevNetSample *prev = g_hash_table_lookup(col->prev_net, name);
        if (prev && dt_sec > 0.05) {
            guint64 dr = rx >= prev->rx ? (rx - prev->rx) : 0;
            guint64 dt = tx >= prev->tx ? (tx - prev->tx) : 0;
            ni->rx_mb_s = (double)dr / (1024.0 * 1024.0) / dt_sec;
            ni->tx_mb_s = (double)dt / (1024.0 * 1024.0) / dt_sec;
        } else {
            prev = g_new0(PrevNetSample, 1);
            g_hash_table_insert(col->prev_net, g_strdup(name), prev);
        }
        prev->rx = rx;
        prev->tx = tx;
        g_ptr_array_add(snap->nets, ni);
    }
}

static void
sample_gpu(MonitorCollector *col, MonitorSnapshot *snap)
{
    g_autofree char *drm_dir = g_build_filename(col->sys_root, "class", "drm", NULL);
    GDir *dir = g_dir_open(drm_dir, 0, NULL);
    if (!dir)
        return;

    const char *ent;
    while ((ent = g_dir_read_name(dir)) != NULL) {
        if (!g_str_has_prefix(ent, "card") || strchr(ent, '-') != NULL)
            continue;
        g_autofree char *dev = g_build_filename(drm_dir, ent, "device", NULL);

        g_autofree char *busy_path = g_build_filename(dev, "gpu_busy_percent", NULL);
        guint64 val = 0;
        if (read_u64_file(busy_path, &val)) {
            snap->gpu.available = TRUE;
            snap->gpu.has_busy = TRUE;
            snap->gpu.busy_pct = CLAMP((double)val, 0.0, 100.0);
        }

        g_autofree char *vram_used_p = g_build_filename(dev, "mem_info_vram_used", NULL);
        g_autofree char *vram_tot_p = g_build_filename(dev, "mem_info_vram_total", NULL);
        guint64 vu = 0, vt = 0;
        if (read_u64_file(vram_used_p, &vu) && read_u64_file(vram_tot_p, &vt) && vt > 0) {
            const double b_to_gb = 1.0 / (1024.0 * 1024.0 * 1024.0);
            snap->gpu.available = TRUE;
            snap->gpu.has_vram = TRUE;
            snap->gpu.vram_used_gb = (double)vu * b_to_gb;
            snap->gpu.vram_total_gb = (double)vt * b_to_gb;
        }

        g_autofree char *clk_intel = g_build_filename(drm_dir, ent, "gt_cur_freq_mhz", NULL);
        if (read_u64_file(clk_intel, &val) && val > 0) {
            snap->gpu.available = TRUE;
            snap->gpu.has_clock = TRUE;
            snap->gpu.clock_mhz = (int)val;
        }

        if (snap->gpu.available) {
            g_autofree char *uevent_p = g_build_filename(dev, "uevent", NULL);
            g_autofree char *ue = NULL;
            if (g_file_get_contents(uevent_p, &ue, NULL, NULL)) {
                g_auto(GStrv) lines = g_strsplit(ue, "\n", -1);
                for (int i = 0; lines[i]; i++) {
                    if (g_str_has_prefix(lines[i], "DRIVER=")) {
                        snap->gpu.name = g_strdup_printf("GPU (%s)", lines[i] + 7);
                        break;
                    }
                }
            }
            if (!snap->gpu.name)
                snap->gpu.name = g_strdup(ent);
            break;
        }
    }
    g_dir_close(dir);
}

static void
sample_thermals_and_power(MonitorCollector *col, MonitorSnapshot *snap, double dt_sec)
{
    g_autofree char *hw_dir = g_build_filename(col->sys_root, "class", "hwmon", NULL);
    GDir *dir = g_dir_open(hw_dir, 0, NULL);
    if (dir) {
        const char *ent;
        while ((ent = g_dir_read_name(dir)) != NULL) {
            g_autofree char *hpath = g_build_filename(hw_dir, ent, NULL);
            g_autofree char *npath = g_build_filename(hpath, "name", NULL);
            g_autofree char *hname = read_small_file(npath);
            if (!hname)
                continue;

            for (int idx = 1; idx <= 8; idx++) {
                g_autofree char *tp = g_strdup_printf("%s/temp%d_input", hpath, idx);
                guint64 mc = 0;
                if (read_u64_file(tp, &mc) && mc > 0 && mc < 150000) {
                    g_autofree char *lp = g_strdup_printf("%s/temp%d_label", hpath, idx);
                    g_autofree char *lbl = read_small_file(lp);
                    MonitorSensor *s = g_new0(MonitorSensor, 1);
                    s->label = lbl ? g_strdup_printf("%s (%s)", hname, lbl)
                                   : g_strdup_printf("%s #%d", hname, idx);
                    s->temp_c = (double)mc / 1000.0;
                    g_ptr_array_add(snap->sensors, s);
                    if (!snap->gpu.has_temp &&
                        (g_strcmp0(hname, "amdgpu") == 0 || g_strcmp0(hname, "i915") == 0 ||
                         g_strcmp0(hname, "xe") == 0)) {
                        snap->gpu.has_temp = TRUE;
                        snap->gpu.temp_c = s->temp_c;
                    }
                    if (snap->sensors->len >= 12)
                        break;
                }
            }

            for (int idx = 1; idx <= 4; idx++) {
                g_autofree char *fp = g_strdup_printf("%s/fan%d_input", hpath, idx);
                guint64 rpm = 0;
                if (read_u64_file(fp, &rpm)) {
                    MonitorFan *f = g_new0(MonitorFan, 1);
                    f->label = g_strdup_printf("%s FAN%d", hname, idx);
                    f->rpm = (int)rpm;
                    g_ptr_array_add(snap->fans, f);
                }
            }
        }
        g_dir_close(dir);
    }

    /* RAPL CPU package power */
    if (!col->rapl_probed) {
        col->rapl_probed = TRUE;
        const char *cands[] = {
            "class/powercap/intel-rapl/intel-rapl:0/energy_uj",
            "class/powercap/intel-rapl:0/energy_uj",
            NULL
        };
        for (int i = 0; cands[i]; i++) {
            g_autofree char *p = g_build_filename(col->sys_root, cands[i], NULL);
            guint64 tmp = 0;
            if (read_u64_file(p, &tmp)) {
                col->rapl_path = g_steal_pointer(&p);
                break;
            }
        }
    }
    if (col->rapl_path) {
        guint64 uj = 0;
        if (read_u64_file(col->rapl_path, &uj)) {
            if (col->has_prev_rapl && dt_sec > 0.05 && uj >= col->prev_rapl_uj) {
                double w = (double)(uj - col->prev_rapl_uj) / 1000000.0 / dt_sec;
                if (w >= 0.0 && w < 500.0) {
                    snap->has_pkg_watts = TRUE;
                    snap->pkg_watts = w;
                }
            }
            col->prev_rapl_uj = uj;
            col->has_prev_rapl = TRUE;
        }
    }

    /* Battery via /sys/class/power_supply/BAT* */
    g_autofree char *ps_dir = g_build_filename(col->sys_root, "class", "power_supply", NULL);
    GDir *pdir = g_dir_open(ps_dir, 0, NULL);
    if (pdir) {
        const char *ent;
        while ((ent = g_dir_read_name(pdir)) != NULL) {
            if (!g_str_has_prefix(ent, "BAT"))
                continue;
            g_autofree char *cap_p = g_build_filename(ps_dir, ent, "capacity", NULL);
            guint64 cap = 0;
            if (!read_u64_file(cap_p, &cap))
                continue;
            snap->has_battery = TRUE;
            snap->bat_pct = (int)MIN(cap, 100);
            g_autofree char *st_p = g_build_filename(ps_dir, ent, "status", NULL);
            snap->bat_status = read_small_file(st_p);
            g_autofree char *pw_p = g_build_filename(ps_dir, ent, "power_now", NULL);
            guint64 uw = 0;
            if (read_u64_file(pw_p, &uw))
                snap->bat_watts = (double)uw / 1000000.0;
            break;
        }
        g_dir_close(pdir);
    }
}

static void
sample_host(MonitorCollector *col, MonitorSnapshot *snap)
{
    g_autofree char *up_p = g_build_filename(col->proc_root, "uptime", NULL);
    g_autofree char *up_s = read_small_file(up_p);
    if (up_s)
        sscanf(up_s, "%lf", &snap->uptime_sec);

    g_autofree char *la_p = g_build_filename(col->proc_root, "loadavg", NULL);
    g_autofree char *la_s = read_small_file(la_p);
    if (la_s)
        sscanf(la_s, "%lf %lf %lf", &snap->load1, &snap->load5, &snap->load15);
}

static gboolean
parse_proc_stat(const char *stat_text,
                char       *out_comm,
                size_t      comm_sz,
                char       *out_state,
                pid_t      *out_ppid,
                int        *out_threads,
                int        *out_nice,
                guint64    *out_ticks,
                guint64    *out_rss_pages)
{
    const char *lp = strchr(stat_text, '(');
    const char *rp = strrchr(stat_text, ')');
    if (!lp || !rp || rp <= lp)
        return FALSE;

    size_t clen = (size_t)(rp - lp - 1);
    if (clen >= comm_sz)
        clen = comm_sz - 1;
    memcpy(out_comm, lp + 1, clen);
    out_comm[clen] = '\0';

    char state = 'S';
    long ppid = 0, nice_v = 0, threads = 1, rss = 0;
    unsigned long long utime = 0, stime = 0;

    /* Fields after ')':
     * 3:state 4:ppid 5:pgrp 6:session 7:tty 8:tpgid 9:flags
     * 10:minflt 11:cminflt 12:majflt 13:cmajflt 14:utime 15:stime
     * 16:cutime 17:cstime 18:priority 19:nice 20:num_threads 21:itrealvalue
     * 22:starttime 23:vsize 24:rss */
    int n = sscanf(rp + 2,
                   "%c %ld %*d %*d %*d %*d %*u "
                   "%*u %*u %*u %*u %llu %llu "
                   "%*d %*d %*d %ld %ld %*d "
                   "%*u %*u %ld",
                   &state, &ppid, &utime, &stime, &nice_v, &threads, &rss);
    if (n < 7)
        return FALSE;

    *out_state = state;
    *out_ppid = (pid_t)ppid;
    *out_threads = (int)MAX(1, threads);
    *out_nice = (int)nice_v;
    *out_ticks = utime + stime;
    *out_rss_pages = rss > 0 ? (guint64)rss : 0;
    return TRUE;
}

static void
sample_procs(MonitorCollector *col, MonitorSnapshot *snap, guint64 cpu_delta_total, double dt_sec)
{
    GDir *dir = g_dir_open(col->proc_root, 0, NULL);
    if (!dir)
        return;

    GHashTable *next_prev = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_free);
    int n_cores = MAX(1, snap->num_cores);
    int total_procs = 0, total_threads = 0;

    const char *ent;
    while ((ent = g_dir_read_name(dir)) != NULL) {
        if (!isdigit((unsigned char)ent[0]))
            continue;
        pid_t pid = (pid_t)atoi(ent);
        if (pid <= 0)
            continue;

        g_autofree char *pdir = g_build_filename(col->proc_root, ent, NULL);
        g_autofree char *stat_p = g_build_filename(pdir, "stat", NULL);
        g_autofree char *stat_txt = read_small_file(stat_p);
        if (!stat_txt)
            continue;

        char comm[128] = { 0 };
        char state = 'S';
        pid_t ppid = 0;
        int threads = 1, nice_val = 0;
        guint64 ticks = 0, rss_pages = 0;
        if (!parse_proc_stat(stat_txt, comm, sizeof(comm), &state, &ppid,
                             &threads, &nice_val, &ticks, &rss_pages))
            continue;

        total_procs++;
        total_threads += threads;

        /* UID from status */
        uid_t uid = 0;
        g_autofree char *status_p = g_build_filename(pdir, "status", NULL);
        g_autofree char *status_txt = NULL;
        if (g_file_get_contents(status_p, &status_txt, NULL, NULL)) {
            const char *u = strstr(status_txt, "\nUid:");
            if (u) {
                unsigned int v = 0;
                if (sscanf(u + 5, "%u", &v) == 1)
                    uid = (uid_t)v;
            }
        }

        /* Optional I/O bytes (only readable for owned processes) */
        guint64 io_r = 0, io_w = 0;
        g_autofree char *io_p = g_build_filename(pdir, "io", NULL);
        g_autofree char *io_txt = NULL;
        if (g_file_get_contents(io_p, &io_txt, NULL, NULL)) {
            const char *rb = strstr(io_txt, "read_bytes:");
            if (rb)
                sscanf(rb + 11, "%llu", (unsigned long long *)&io_r);
            const char *wb = strstr(io_txt, "write_bytes:");
            if (wb)
                sscanf(wb + 12, "%llu", (unsigned long long *)&io_w);
        }

        PrevProcSample *cur = g_new0(PrevProcSample, 1);
        cur->cpu_ticks = ticks;
        cur->io_read = io_r;
        cur->io_write = io_w;
        g_hash_table_insert(next_prev, GINT_TO_POINTER((int)pid), cur);

        double cpu_pct = 0.0, disk_mb_s = 0.0;
        PrevProcSample *prev = g_hash_table_lookup(col->prev_procs, GINT_TO_POINTER((int)pid));
        if (prev) {
            if (cpu_delta_total > 0 && ticks >= prev->cpu_ticks) {
                guint64 dt = ticks - prev->cpu_ticks;
                cpu_pct = CLAMP((double)dt * 100.0 * (double)n_cores / (double)cpu_delta_total,
                                0.0, 100.0 * (double)n_cores);
            }
            if (dt_sec > 0.05) {
                guint64 dr = io_r >= prev->io_read ? (io_r - prev->io_read) : 0;
                guint64 dw = io_w >= prev->io_write ? (io_w - prev->io_write) : 0;
                disk_mb_s = (double)(dr + dw) / (1024.0 * 1024.0) / dt_sec;
            }
        }

        g_autofree char *cg_p = g_build_filename(pdir, "cgroup", NULL);
        g_autofree char *cg_txt = read_small_file(cg_p);
        char *unit = monitor_parse_cgroup_unit(cg_txt);

        g_autofree char *cmd_p = g_build_filename(pdir, "cmdline", NULL);
        char *cmd = read_cmdline_clean(cmd_p);

        MonitorProc *mp = g_new0(MonitorProc, 1);
        mp->pid = pid;
        mp->ppid = ppid;
        mp->uid = uid;
        mp->user = g_strdup(lookup_user(col, uid));
        mp->name = g_strdup(comm[0] ? comm : "?");
        mp->cmd = cmd ? cmd : g_strdup(mp->name);
        mp->unit = unit;
        mp->state = state;
        mp->threads = threads;
        mp->nice_val = nice_val;
        mp->cpu_pct = cpu_pct;
        mp->rss_kb = rss_pages * (guint64)col->page_kb;
        mp->disk_mb_s = disk_mb_s;
        mp->io_read_bytes = io_r;
        mp->io_write_bytes = io_w;
        g_ptr_array_add(snap->procs, mp);
    }

    g_dir_close(dir);
    g_hash_table_destroy(col->prev_procs);
    col->prev_procs = next_prev;
    snap->proc_count = total_procs;
    snap->thread_count = total_threads;
}

/* --- Public API --- */

MonitorCollector *
monitor_collector_new_with_roots(const char *proc_root, const char *sys_root)
{
    MonitorCollector *col = g_new0(MonitorCollector, 1);
    col->proc_root = g_strdup(proc_root ? proc_root : "/proc");
    col->sys_root = g_strdup(sys_root ? sys_root : "/sys");
    long ps = sysconf(_SC_PAGESIZE);
    col->page_kb = ps > 0 ? ps / 1024 : 4;
    long ct = sysconf(_SC_CLK_TCK);
    col->clk_tck = ct > 0 ? ct : 100;
    col->prev_net = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    col->prev_procs = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_free);
    col->uid_cache = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_free);
    return col;
}

MonitorCollector *
monitor_collector_new(void)
{
    return monitor_collector_new_with_roots("/proc", "/sys");
}

void
monitor_collector_free(MonitorCollector *col)
{
    if (!col)
        return;
    g_free(col->proc_root);
    g_free(col->sys_root);
    g_free(col->cpu_model);
    g_free(col->rapl_path);
    g_clear_pointer(&col->prev_net, g_hash_table_destroy);
    g_clear_pointer(&col->prev_procs, g_hash_table_destroy);
    g_clear_pointer(&col->uid_cache, g_hash_table_destroy);
    g_free(col);
}

MonitorSnapshot *
monitor_collector_sample(MonitorCollector *col, gboolean include_procs)
{
    g_return_val_if_fail(col != NULL, NULL);

    gint64 now_us = g_get_monotonic_time();
    double dt_sec = (col->prev_mono_us > 0 && now_us > col->prev_mono_us)
        ? (double)(now_us - col->prev_mono_us) / 1000000.0
        : 0.0;
    col->prev_mono_us = now_us;

    MonitorSnapshot *snap = g_new0(MonitorSnapshot, 1);
    snap->monotonic_us = now_us;
    snap->disks = g_ptr_array_new_with_free_func(monitor_disk_free);
    snap->nets = g_ptr_array_new_with_free_func(monitor_net_free);
    snap->sensors = g_ptr_array_new_with_free_func(monitor_sensor_free);
    snap->fans = g_ptr_array_new_with_free_func(monitor_fan_free);
    snap->procs = g_ptr_array_new_with_free_func(monitor_proc_free);

    guint64 cpu_dt = 0;
    sample_cpu(col, snap, &cpu_dt);
    sample_memory(col, snap);
    sample_disks(col, snap, dt_sec);
    sample_network(col, snap, dt_sec);
    sample_gpu(col, snap);
    sample_thermals_and_power(col, snap, dt_sec);
    sample_host(col, snap);

    if (include_procs)
        sample_procs(col, snap, cpu_dt, dt_sec);

    return snap;
}

MonitorProcDetail *
monitor_collector_inspect_pid(const char *proc_root, pid_t pid)
{
    if (pid <= 0)
        return NULL;
    const char *root = proc_root ? proc_root : "/proc";
    g_autofree char *pdir = g_strdup_printf("%s/%d", root, (int)pid);
    if (!g_file_test(pdir, G_FILE_TEST_IS_DIR))
        return NULL;

    MonitorProcDetail *d = g_new0(MonitorProcDetail, 1);
    d->pid = pid;

    g_autofree char *exe_p = g_build_filename(pdir, "exe", NULL);
    d->exe = g_file_read_link(exe_p, NULL);

    g_autofree char *cwd_p = g_build_filename(pdir, "cwd", NULL);
    d->cwd = g_file_read_link(cwd_p, NULL);

    g_autofree char *cmd_p = g_build_filename(pdir, "cmdline", NULL);
    d->cmdline = read_cmdline_clean(cmd_p);

    g_autofree char *cg_p = g_build_filename(pdir, "cgroup", NULL);
    g_autofree char *cg_txt = read_small_file(cg_p);
    d->unit = monitor_parse_cgroup_unit(cg_txt);

    g_autofree char *sm_p = g_build_filename(pdir, "smaps_rollup", NULL);
    g_autofree char *sm_txt = NULL;
    if (g_file_get_contents(sm_p, &sm_txt, NULL, NULL)) {
        const char *pss = strstr(sm_txt, "Pss:");
        if (pss)
            sscanf(pss + 4, "%llu", (unsigned long long *)&d->pss_kb);
        const char *sw = strstr(sm_txt, "Swap:");
        if (sw)
            sscanf(sw + 5, "%llu", (unsigned long long *)&d->swap_kb);
    }

    g_autofree char *fd_p = g_build_filename(pdir, "fd", NULL);
    GDir *fd_dir = g_dir_open(fd_p, 0, NULL);
    if (fd_dir) {
        int cnt = 0;
        while (g_dir_read_name(fd_dir) != NULL)
            cnt++;
        d->fd_count = cnt;
        g_dir_close(fd_dir);
    } else {
        d->fd_count = -1;
    }

    g_autofree char *io_p = g_build_filename(pdir, "io", NULL);
    g_autofree char *io_txt = NULL;
    if (g_file_get_contents(io_p, &io_txt, NULL, NULL)) {
        const char *rb = strstr(io_txt, "read_bytes:");
        if (rb)
            sscanf(rb + 11, "%llu", (unsigned long long *)&d->io_read_bytes);
        const char *wb = strstr(io_txt, "write_bytes:");
        if (wb)
            sscanf(wb + 12, "%llu", (unsigned long long *)&d->io_write_bytes);
    }

    return d;
}

gboolean
monitor_send_signal(pid_t pid, int sig, GError **error)
{
    if (pid <= 0) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Invalid PID");
        return FALSE;
    }
    if (kill(pid, sig) != 0) {
        int e = errno;
        g_set_error(error, G_IO_ERROR, g_io_error_from_errno(e),
                    "Signal %d failed for PID %d: %s", sig, (int)pid, g_strerror(e));
        return FALSE;
    }
    return TRUE;
}

gboolean
monitor_set_nice(pid_t pid, int nice_val, GError **error)
{
    if (pid <= 0) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Invalid PID");
        return FALSE;
    }
    int clamped = CLAMP(nice_val, -20, 19);
    errno = 0;
    if (setpriority(PRIO_PROCESS, (id_t)pid, clamped) != 0) {
        int e = errno;
        g_set_error(error, G_IO_ERROR, g_io_error_from_errno(e),
                    "setpriority(%d) failed for PID %d: %s", clamped, (int)pid, g_strerror(e));
        return FALSE;
    }
    return TRUE;
}
