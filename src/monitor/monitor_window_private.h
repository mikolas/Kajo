#ifndef KAJO_MONITOR_WINDOW_PRIVATE_H
#define KAJO_MONITOR_WINDOW_PRIVATE_H

#include "monitor_window.h"
#include "monitor_sys.h"
#include "monitor_graph.h"
#include "../common/kajo_chrome.h"
#include "../common/alive_token.h"

G_BEGIN_DECLS

typedef enum {
    MON_TAB_PROCESSES = 0,
    MON_TAB_PERFORMANCE,
} MonitorTab;

typedef enum {
    MON_SCOPE_APPS = 0,
    MON_SCOPE_USER,
    MON_SCOPE_ALL,
} MonitorScope;

typedef enum {
    MON_LAYOUT_TREE = 0,
    MON_LAYOUT_FLAT,
} MonitorLayout;

typedef enum {
    MON_SORT_NAME = 0,
    MON_SORT_PID,
    MON_SORT_STATE,
    MON_SORT_CPU,
    MON_SORT_MEM,
    MON_SORT_DISK,
    MON_SORT_GPU,
    MON_SORT_USER,
} MonitorSortCol;

typedef enum {
    MON_METRIC_CPU = 0,
    MON_METRIC_MEM,
    MON_METRIC_GPU,
    MON_METRIC_DISK,
    MON_METRIC_NET,
    MON_METRIC_THERM,
    MON_METRIC_COUNT,
} MonitorMetricId;

/* Shared history rings owned by KajoMonitorWindow. */
typedef struct {
    MonitorRing cpu_total;
    MonitorRing cpu_kernel;
    MonitorRing core_pct[MONITOR_MAX_CORES];
    MonitorRing mem_pct;
    MonitorRing gpu_busy;
    MonitorRing disk_read;
    MonitorRing disk_write;
    MonitorRing temp_peak;
    MonitorRing temp_secondary;
    MonitorRing temp_third;
    GHashTable *net_rings;   /* char* ifname -> MonitorNetRingPair* */
    GHashTable *proc_rings;  /* GINT_TO_POINTER(pid) -> MonitorProcRingPair* */
} MonitorHistory;

typedef struct {
    MonitorRing rx;
    MonitorRing tx;
} MonitorNetRingPair;

typedef struct {
    MonitorRing cpu;
    MonitorRing mem_mb;
} MonitorProcRingPair;

struct _KajoMonitorWindow {
    GtkApplicationWindow parent_instance;

    gboolean disposed;
    KajoAliveToken *alive;
    KajoResponsiveController *resp;
    KajoColTier tier;
    int         win_width;

    /* Sampling */
    MonitorCollector *collector; /* Owned by main thread when !sample_in_flight */
    MonitorSnapshot  *last_snap;
    MonitorHistory   *hist;
    GCancellable     *cancellable;
    guint             timer_id;
    guint             rate_ms;
    gboolean          paused;
    gboolean          mapped;
    gboolean          sample_in_flight;
    gboolean          sample_pending;
    gboolean          did_warmup_sample;
    guint             warmup_timer_id;
    guint             toast_timer_id;
    gboolean          want_open_inspector;
    uid_t             my_uid;

    /* Header & Shell */
    GtkWidget  *title_lbl;
    GtkWidget  *rail_toggle_btn;
    GtkWidget  *hdr_summary_lbl;
    GtkWidget  *tab_procs_btn;
    GtkWidget  *tab_perf_btn;
    GtkWidget  *pause_btn;
    GtkWidget  *rate_dropdown;
    GtkWidget  *overflow_btn;
    GtkWidget  *overflow_menu_box;
    GtkWidget  *overflow_rate_dd;
    GtkWidget  *float_btn;
    GtkWidget  *stack;
    MonitorTab  active_tab;
    gboolean    suppress_rate_signal;

    /* Status bar */
    GtkWidget *sb_live_badge;
    GtkWidget *sb_uptime_lbl;
    GtkWidget *sb_load_lbl;
    GtkWidget *sb_toast_lbl;
    GtkWidget *sb_counts_lbl;
    GtkWidget *sb_pwr_lbl;

    /* Processes tab */
    GtkWidget       *procs_root;
    GtkWidget       *proc_search;
    GtkWidget       *scope_grp;
    GtkWidget       *layout_grp;
    GtkWidget       *scope_btns[3];
    GtkWidget       *layout_btns[2];
    GtkWidget       *btn_inspect;
    GtkWidget       *btn_term;
    GtkWidget       *btn_kill;
    GtkWidget       *confirm_banner;
    GtkWidget       *confirm_lbl;
    GtkWidget       *proc_col_view;
    GListStore      *proc_store;
    GtkSingleSelection *proc_sel;
    GtkColumnViewColumn *col_name;
    GtkColumnViewColumn *col_pid;
    GtkColumnViewColumn *col_state;
    GtkColumnViewColumn *col_cpu;
    GtkColumnViewColumn *col_mem;
    GtkColumnViewColumn *col_disk;
    GtkColumnViewColumn *col_gpu;
    GtkColumnViewColumn *col_user;

    MonitorScope     scope;
    MonitorLayout    layout;
    MonitorSortCol   sort_col;
    gboolean         sort_desc;
    char            *search_folded;
    GHashTable      *expanded_groups; /* char* unit -> GINT_TO_POINTER(1) */
    gboolean         suppress_sel_signal;
    pid_t            sel_pid;
    char            *sel_group_unit;
    int              pending_signal;
    pid_t            pending_pid;
    char            *pending_unit;

    /* Process Inspector Drawer */
    GtkWidget       *inspector;
    gboolean         inspector_open;
    GtkWidget       *insp_title;
    MonitorGraph    *insp_graph;
    GtkWidget       *insp_cpu_lbl;
    GtkWidget       *insp_mem_lbl;
    GtkWidget       *insp_pid_lbl;
    GtkWidget       *insp_user_lbl;
    GtkWidget       *insp_state_lbl;
    GtkWidget       *insp_rss_lbl;
    GtkWidget       *insp_swap_lbl;
    GtkWidget       *insp_fds_lbl;
    GtkWidget       *insp_unit_lbl;
    GtkWidget       *insp_exe_lbl;
    GtkWidget       *insp_cmd_lbl;
    GtkWidget       *insp_nice_lbl;
    GtkWidget       *insp_nice_scale;
    gboolean         suppress_nice_signal;
    pid_t            insp_detail_pid;

    /* Performance tab */
    GtkWidget       *perf_root;
    GtkWidget       *perf_rail_scroll;
    GtkWidget       *perf_rail;
    gboolean         perf_rail_visible;
    MonitorMetricId  active_metric;
    gboolean         cpu_logical_view;
    char            *selected_net_if;

    GtkWidget       *tile_btns[MON_METRIC_COUNT];
    MonitorGraph    *tile_graphs[MON_METRIC_COUNT];
    GtkWidget       *tile_vals[MON_METRIC_COUNT];
    GtkWidget       *tile_subs[MON_METRIC_COUNT];

    GtkWidget       *perf_detail_stack;
    GtkWidget       *pd_hover_lbl;

    /* CPU detail */
    GtkWidget       *cpu_model_lbl;
    GtkWidget       *cpu_btn_overall;
    GtkWidget       *cpu_btn_logical;
    GtkWidget       *cpu_view_stack;
    MonitorGraph    *cpu_main_graph;
    GtkWidget       *cpu_leg_lbl;
    GtkWidget       *cpu_hover_lbl;
    GtkWidget       *cpu_core_grid;
    GtkWidget       *cpu_lp_grid;
    int              cpu_core_widgets_n;
    GtkWidget       *cpu_core_id_lbls[MONITOR_MAX_CORES];
    GtkWidget       *cpu_core_val_lbls[MONITOR_MAX_CORES];
    GtkWidget       *cpu_core_bars[MONITOR_MAX_CORES];
    MonitorGraph    *cpu_lp_graphs[MONITOR_MAX_CORES];
    GtkWidget       *cpu_lp_lbls[MONITOR_MAX_CORES];
    GtkWidget       *cpu_stat_util;
    GtkWidget       *cpu_stat_util_sub;
    GtkWidget       *cpu_stat_clk;
    GtkWidget       *cpu_stat_clk_sub;
    GtkWidget       *cpu_stat_temp;
    GtkWidget       *cpu_stat_temp_sub;
    GtkWidget       *cpu_stat_procs;
    GtkWidget       *cpu_stat_procs_sub;

    /* Memory detail */
    GtkWidget       *mem_sub_lbl;
    GtkWidget       *mem_badge_lbl;
    GtkWidget       *mem_comp_area;
    GtkWidget       *mem_comp_lbl;
    MonitorGraph    *mem_main_graph;
    GtkWidget       *mem_hover_lbl;
    GtkWidget       *mem_stat_used;
    GtkWidget       *mem_stat_used_sub;
    GtkWidget       *mem_stat_avail;
    GtkWidget       *mem_stat_avail_sub;
    GtkWidget       *mem_stat_zram;
    GtkWidget       *mem_stat_zram_sub;
    GtkWidget       *mem_stat_cache;
    GtkWidget       *mem_stat_cache_sub;

    /* GPU detail */
    GtkWidget       *gpu_sub_lbl;
    GtkWidget       *gpu_badge_lbl;
    MonitorGraph    *gpu_main_graph;
    GtkWidget       *gpu_hover_lbl;
    GtkWidget       *gpu_stat_busy;
    GtkWidget       *gpu_stat_busy_sub;
    GtkWidget       *gpu_stat_vram;
    GtkWidget       *gpu_stat_vram_sub;
    GtkWidget       *gpu_stat_clk;
    GtkWidget       *gpu_stat_clk_sub;
    GtkWidget       *gpu_stat_temp;
    GtkWidget       *gpu_stat_temp_sub;

    /* Disk detail */
    GtkWidget       *disk_sub_lbl;
    GtkWidget       *disk_badge_lbl;
    MonitorGraph    *disk_main_graph;
    GtkWidget       *disk_leg_lbl;
    GtkWidget       *disk_hover_lbl;
    GtkWidget       *disk_mounts_box;

    /* Network detail */
    GtkWidget       *net_sub_lbl;
    GtkWidget       *net_if_box;
    MonitorGraph    *net_main_graph;
    GtkWidget       *net_leg_lbl;
    GtkWidget       *net_hover_lbl;
    GtkWidget       *net_stat_if;
    GtkWidget       *net_stat_if_sub;
    GtkWidget       *net_stat_status;
    GtkWidget       *net_stat_status_sub;
    GtkWidget       *net_stat_ip;
    GtkWidget       *net_stat_ip_sub;
    GtkWidget       *net_stat_rate;
    GtkWidget       *net_stat_rate_sub;

    /* Thermals & Power detail */
    GtkWidget       *therm_badge_lbl;
    MonitorGraph    *therm_main_graph;
    GtkWidget       *therm_leg_lbl;
    GtkWidget       *therm_hover_lbl;
    GtkWidget       *therm_fans_box;
    GtkWidget       *therm_stat_pkg;
    GtkWidget       *therm_stat_pkg_sub;
    GtkWidget       *therm_stat_bat;
    GtkWidget       *therm_stat_bat_sub;
    GtkWidget       *therm_stat_rate;
    GtkWidget       *therm_stat_rate_sub;
    GtkWidget       *therm_stat_peak;
    GtkWidget       *therm_stat_peak_sub;
};

/* Shared helpers in monitor_window.c */
void monitor_window_show_toast(KajoMonitorWindow *win, const char *msg);
void monitor_window_request_sample(KajoMonitorWindow *win);

/* monitor_procs.c */
GtkWidget *monitor_procs_build(KajoMonitorWindow *win);
void       monitor_procs_update(KajoMonitorWindow *win, const MonitorSnapshot *snap);
void       monitor_procs_apply_tier(KajoMonitorWindow *win, KajoColTier tier);
void       monitor_procs_focus_search(KajoMonitorWindow *win);
void       monitor_procs_open_inspector(KajoMonitorWindow *win);
void       monitor_procs_toggle_inspector(KajoMonitorWindow *win);
void       monitor_procs_prompt_signal(KajoMonitorWindow *win, int sig);
gboolean   monitor_procs_handle_escape(KajoMonitorWindow *win);
void       monitor_procs_dispose(KajoMonitorWindow *win);

/* monitor_perf.c */
GtkWidget *monitor_perf_build(KajoMonitorWindow *win);
void       monitor_perf_set_metric(KajoMonitorWindow *win, const char *metric);
void       monitor_perf_update(KajoMonitorWindow *win, const MonitorSnapshot *snap);
void       monitor_perf_apply_tier(KajoMonitorWindow *win, KajoColTier tier);
void       monitor_perf_toggle_rail(KajoMonitorWindow *win);
void       monitor_perf_dispose(KajoMonitorWindow *win);

G_END_DECLS

#endif /* KAJO_MONITOR_WINDOW_PRIVATE_H */
