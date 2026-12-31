#ifndef KAJO_MONITOR_SYS_H
#define KAJO_MONITOR_SYS_H

#include <glib.h>
#include <gio/gio.h>
#include <sys/types.h>

G_BEGIN_DECLS

#define MONITOR_RING_CAP   60
#define MONITOR_MAX_CORES  128

/* Fixed-size circular buffer for rolling 60-sample telemetry graphs. */
typedef struct {
    double data[MONITOR_RING_CAP];
    int    head;   /* Next write index */
    int    count;  /* Number of valid samples [0..MONITOR_RING_CAP] */
} MonitorRing;

void   monitor_ring_init(MonitorRing *r, double fill_val, gboolean prefill);
void   monitor_ring_push(MonitorRing *r, double val);
double monitor_ring_get(const MonitorRing *r, int idx); /* 0 = oldest, count-1 = newest */
double monitor_ring_last(const MonitorRing *r);
int    monitor_ring_count(const MonitorRing *r);

typedef struct {
    pid_t   pid;
    pid_t   ppid;
    uid_t   uid;
    char   *user;
    char   *name;
    char   *cmd;
    char   *unit;          /* systemd *.scope / *.service basename, or NULL */
    char    state;         /* 'R','S','D','T','Z',... */
    int     threads;
    int     nice_val;
    double  cpu_pct;       /* 0..100 normalized across total cores or per-core? 0..100 * 1 core */
    guint64 rss_kb;
    double  disk_mb_s;
    double  gpu_pct;
    guint64 io_read_bytes;
    guint64 io_write_bytes;
} MonitorProc;

typedef struct {
    pid_t   pid;
    char   *exe;
    char   *cwd;
    char   *cmdline;
    char   *unit;
    guint64 pss_kb;
    guint64 swap_kb;
    int     fd_count;
    guint64 io_read_bytes;
    guint64 io_write_bytes;
} MonitorProcDetail;

typedef struct {
    char  *dev_name;
    char  *mount_dir;
    char  *fs_type;
    double used_gb;
    double total_gb;
    int    pct;
} MonitorDisk;

typedef struct {
    char    *name;
    char    *ip_addr;
    gboolean up;
    double   rx_mb_s;
    double   tx_mb_s;
    guint64  rx_bytes;
    guint64  tx_bytes;
} MonitorNetIf;

typedef struct {
    char  *label;
    double temp_c;
} MonitorSensor;

typedef struct {
    char *label;
    int   rpm;
} MonitorFan;

typedef struct {
    gboolean available;
    char    *name;
    gboolean has_busy;
    double   busy_pct;
    gboolean has_vram;
    double   vram_used_gb;
    double   vram_total_gb;
    gboolean has_clock;
    int      clock_mhz;
    gboolean has_temp;
    double   temp_c;
} MonitorGpu;

typedef struct {
    gint64 monotonic_us;

    /* CPU */
    int      num_cores;
    double   cpu_total_pct;
    double   cpu_kernel_pct;
    double   core_pct[MONITOR_MAX_CORES];
    double   core_ghz[MONITOR_MAX_CORES];
    double   avg_ghz;
    double   max_ghz;
    char    *cpu_model;
    char    *governor;

    /* Memory & ZRAM/Swap */
    double   mem_total_gb;
    double   mem_used_gb;
    double   mem_active_gb;
    double   mem_cache_gb;
    double   mem_buffers_gb;
    double   mem_available_gb;
    double   swap_total_gb;
    double   swap_used_gb;
    double   zram_used_gb;
    double   zram_orig_gb;
    double   mem_pct;

    /* Disk I/O & mounts */
    double     disk_read_mb_s;
    double     disk_write_mb_s;
    double     disk_active_pct;
    char      *disk_device_label;
    GPtrArray *disks; /* MonitorDisk* */

    /* Network */
    GPtrArray *nets;  /* MonitorNetIf* */

    /* GPU */
    MonitorGpu gpu;

    /* Thermals & Power */
    GPtrArray *sensors; /* MonitorSensor* */
    GPtrArray *fans;    /* MonitorFan* */
    gboolean   has_pkg_watts;
    double     pkg_watts;
    gboolean   has_battery;
    int        bat_pct;
    double     bat_watts;
    char      *bat_status;

    /* Host */
    double uptime_sec;
    double load1;
    double load5;
    double load15;
    int    proc_count;
    int    thread_count;

    /* Processes (empty when include_procs == FALSE) */
    GPtrArray *procs; /* MonitorProc* */
} MonitorSnapshot;

void monitor_snapshot_free(MonitorSnapshot *snap);
void monitor_proc_detail_free(MonitorProcDetail *detail);

typedef struct _MonitorCollector MonitorCollector;

MonitorCollector *monitor_collector_new(void);
MonitorCollector *monitor_collector_new_with_roots(const char *proc_root,
                                                   const char *sys_root);
void              monitor_collector_free(MonitorCollector *col);

/* Thread-safe as long as only one thread calls sample() on a given collector at a time. */
MonitorSnapshot *monitor_collector_sample(MonitorCollector *col, gboolean include_procs);

/* On-demand deep inspection for a single PID (reads exe, cwd, cmdline, smaps_rollup, fd, io). */
MonitorProcDetail *monitor_collector_inspect_pid(const char *proc_root, pid_t pid);

/* Pure helper: extract systemd *.scope / *.service unit name from /proc/<pid>/cgroup text. */
char *monitor_parse_cgroup_unit(const char *cgroup_text);

/* Process control helpers. */
gboolean monitor_send_signal(pid_t pid, int sig, GError **error);
gboolean monitor_set_nice(pid_t pid, int nice_val, GError **error);

G_END_DECLS

#endif /* KAJO_MONITOR_SYS_H */
