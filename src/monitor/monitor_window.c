#include "monitor_window_private.h"
#include "../compositor/compositor.h"
#include <unistd.h>

G_DEFINE_TYPE(KajoMonitorWindow, kajo_monitor_window, GTK_TYPE_APPLICATION_WINDOW)

static const KajoShortcutEntry MONITOR_SHORTCUTS[] = {
    { "Navigation", "1 / 2",         "Switch between Processes and Performance" },
    { "Navigation", "Ctrl+B",        "Toggle Performance metric rail" },
    { "Navigation", "Ctrl+I",        "Toggle Process Inspector drawer" },
    { "Processes",  "Ctrl+F / /",    "Filter processes by name, PID, user, unit" },
    { "Processes",  "Delete",        "Send SIGTERM (with inline confirm)" },
    { "Processes",  "Shift+Delete",  "Send SIGKILL (with inline confirm)" },
    { "Sampling",   "Space",         "Pause / resume telemetry sampling" },
    { "General",    "Esc",           "Cancel confirm, close inspector, or clear filter" },
    { "General",    "F1 / ?",        "Show keyboard shortcuts" },
    { "General",    "Ctrl+Q",        "Quit Kajo Monitor" },
};

static gboolean
clear_toast_cb(gpointer user_data)
{
    KajoMonitorWindow *win = user_data;
    win->toast_timer_id = 0;
    if (!win->disposed && win->sb_toast_lbl)
        gtk_label_set_text(GTK_LABEL(win->sb_toast_lbl), "");
    return G_SOURCE_REMOVE;
}

void
monitor_window_show_toast(KajoMonitorWindow *win, const char *msg)
{
    if (!win || win->disposed || !win->sb_toast_lbl)
        return;
    if (win->toast_timer_id > 0) {
        g_source_remove(win->toast_timer_id);
        win->toast_timer_id = 0;
    }
    gtk_label_set_text(GTK_LABEL(win->sb_toast_lbl), msg ? msg : "");
    if (msg && *msg)
        win->toast_timer_id = g_timeout_add_seconds(3, clear_toast_cb, win);
}

static void
update_live_badge(KajoMonitorWindow *win)
{
    if (!win || win->disposed || !win->sb_live_badge)
        return;
    if (win->paused) {
        gtk_label_set_text(GTK_LABEL(win->sb_live_badge), "PAUSED");
        gtk_widget_remove_css_class(win->sb_live_badge, "mon-live");
        gtk_widget_add_css_class(win->sb_live_badge, "mon-paused");
        gtk_button_set_label(GTK_BUTTON(win->pause_btn),
                             win->tier <= KAJO_COL_M ? "▶" : "▶ RESUME");
    } else {
        g_autofree char *txt = g_strdup_printf("LIVE • %.1fs", (double)win->rate_ms / 1000.0);
        gtk_label_set_text(GTK_LABEL(win->sb_live_badge), txt);
        gtk_widget_remove_css_class(win->sb_live_badge, "mon-paused");
        gtk_widget_add_css_class(win->sb_live_badge, "mon-live");
        gtk_button_set_label(GTK_BUTTON(win->pause_btn),
                             win->tier <= KAJO_COL_M ? "⏸" : "⏸ PAUSE");
    }
}

static void
record_history(KajoMonitorWindow *win, const MonitorSnapshot *snap)
{
    monitor_ring_push(&win->hist->cpu_total, snap->cpu_total_pct);
    monitor_ring_push(&win->hist->cpu_kernel, snap->cpu_kernel_pct);
    for (int i = 0; i < snap->num_cores && i < MONITOR_MAX_CORES; i++)
        monitor_ring_push(&win->hist->core_pct[i], snap->core_pct[i]);
    monitor_ring_push(&win->hist->mem_pct, snap->mem_pct);
    monitor_ring_push(&win->hist->gpu_busy, snap->gpu.has_busy ? snap->gpu.busy_pct : 0.0);
    monitor_ring_push(&win->hist->disk_read, snap->disk_read_mb_s);
    monitor_ring_push(&win->hist->disk_write, snap->disk_write_mb_s);

    double t1 = 0.0, t2 = 0.0, t3 = 0.0;
    if (snap->sensors->len > 0)
        t1 = ((const MonitorSensor *)g_ptr_array_index(snap->sensors, 0))->temp_c;
    if (snap->sensors->len > 1)
        t2 = ((const MonitorSensor *)g_ptr_array_index(snap->sensors, 1))->temp_c;
    if (snap->sensors->len > 2)
        t3 = ((const MonitorSensor *)g_ptr_array_index(snap->sensors, 2))->temp_c;
    for (guint i = 0; i < snap->sensors->len; i++) {
        double v = ((const MonitorSensor *)g_ptr_array_index(snap->sensors, i))->temp_c;
        if (v > t1)
            t1 = v;
    }
    monitor_ring_push(&win->hist->temp_peak, t1);
    monitor_ring_push(&win->hist->temp_secondary, t2);
    monitor_ring_push(&win->hist->temp_third, t3);

    for (guint i = 0; i < snap->nets->len; i++) {
        const MonitorNetIf *ni = g_ptr_array_index(snap->nets, i);
        MonitorNetRingPair *rp = g_hash_table_lookup(win->hist->net_rings, ni->name);
        if (!rp) {
            rp = g_new0(MonitorNetRingPair, 1);
            monitor_ring_init(&rp->rx, 0.0, FALSE);
            monitor_ring_init(&rp->tx, 0.0, FALSE);
            g_hash_table_insert(win->hist->net_rings, g_strdup(ni->name), rp);
        }
        monitor_ring_push(&rp->rx, ni->rx_mb_s);
        monitor_ring_push(&rp->tx, ni->tx_mb_s);
    }

    if (snap->procs->len > 0) {
        for (guint i = 0; i < snap->procs->len; i++) {
            const MonitorProc *mp = g_ptr_array_index(snap->procs, i);
            if (mp->pid == win->sel_pid || (win->inspector_open && mp->cpu_pct > 0.1)) {
                MonitorProcRingPair *pr = g_hash_table_lookup(win->hist->proc_rings,
                                                              GINT_TO_POINTER((int)mp->pid));
                if (!pr) {
                    pr = g_new0(MonitorProcRingPair, 1);
                    monitor_ring_init(&pr->cpu, 0.0, FALSE);
                    monitor_ring_init(&pr->mem_mb, 0.0, FALSE);
                    g_hash_table_insert(win->hist->proc_rings, GINT_TO_POINTER((int)mp->pid), pr);
                }
                monitor_ring_push(&pr->cpu, mp->cpu_pct);
                monitor_ring_push(&pr->mem_mb, (double)mp->rss_kb / 1024.0);
            }
        }
    }
}

static void
update_chrome_telemetry(KajoMonitorWindow *win, const MonitorSnapshot *snap)
{
    g_autofree char *sum = g_strdup_printf("CPU %.0f%% • RAM %.1fG",
                                           snap->cpu_total_pct, snap->mem_used_gb);
    gtk_label_set_text(GTK_LABEL(win->hdr_summary_lbl), sum);

    long up = (long)snap->uptime_sec;
    g_autofree char *up_s = g_strdup_printf("UP %02ld:%02ld:%02ld",
                                            up / 3600, (up % 3600) / 60, up % 60);
    gtk_label_set_text(GTK_LABEL(win->sb_uptime_lbl), up_s);

    g_autofree char *ld_s = g_strdup_printf("LOAD %.2f %.2f %.2f",
                                            snap->load1, snap->load5, snap->load15);
    gtk_label_set_text(GTK_LABEL(win->sb_load_lbl), ld_s);

    if (snap->proc_count > 0) {
        g_autofree char *cnt_s = g_strdup_printf("%d PROCS • %d THR",
                                                 snap->proc_count, snap->thread_count);
        gtk_label_set_text(GTK_LABEL(win->sb_counts_lbl), cnt_s);
    }

    double peak_t = monitor_ring_last(&win->hist->temp_peak);
    if (snap->has_pkg_watts && peak_t > 0.0) {
        g_autofree char *pt = g_strdup_printf("%.1fW • %.0f°C", snap->pkg_watts, peak_t);
        gtk_label_set_text(GTK_LABEL(win->sb_pwr_lbl), pt);
    } else if (peak_t > 0.0) {
        g_autofree char *pt = g_strdup_printf("%.0f°C", peak_t);
        gtk_label_set_text(GTK_LABEL(win->sb_pwr_lbl), pt);
    } else {
        gtk_label_set_text(GTK_LABEL(win->sb_pwr_lbl), "—");
    }
}

typedef struct {
    MonitorCollector *col;
    gboolean          include_procs;
} SampleTaskData;

static void
sample_worker(GTask        *task,
              gpointer      src G_GNUC_UNUSED,
              gpointer      task_data,
              GCancellable *cancellable)
{
    SampleTaskData *td = task_data;
    if (g_cancellable_is_cancelled(cancellable)) {
        g_task_return_boolean(task, FALSE);
        return;
    }
    MonitorSnapshot *snap = monitor_collector_sample(td->col, td->include_procs);
    g_task_return_pointer(task, snap, (GDestroyNotify)monitor_snapshot_free);
}

static gboolean
on_warmup_tick(gpointer user_data)
{
    KajoMonitorWindow *win = user_data;
    win->warmup_timer_id = 0;
    if (!win->disposed && win->mapped && !win->paused)
        monitor_window_request_sample(win);
    return G_SOURCE_REMOVE;
}

static void
on_sample_done(GObject *src G_GNUC_UNUSED, GAsyncResult *res, gpointer user_data)
{
    KajoAliveToken *tok = user_data;
    KajoMonitorWindow *win = kajo_alive_token_get(tok);
    if (!win || win->disposed) {
        kajo_alive_token_unref(tok);
        return;
    }

    win->sample_in_flight = FALSE;
    MonitorSnapshot *snap = g_task_propagate_pointer(G_TASK(res), NULL);
    if (snap) {
        g_clear_pointer(&win->last_snap, monitor_snapshot_free);
        win->last_snap = snap;
        record_history(win, snap);
        update_chrome_telemetry(win, snap);
        if (win->active_tab == MON_TAB_PROCESSES)
            monitor_procs_update(win, snap);
        else
            monitor_perf_update(win, snap);

        if (win->want_open_inspector && snap->procs->len > 0) {
            win->want_open_inspector = FALSE;
            monitor_procs_open_inspector(win);
        }

        if (!win->did_warmup_sample && win->mapped && !win->paused && win->warmup_timer_id == 0) {
            win->did_warmup_sample = TRUE;
            win->warmup_timer_id = g_timeout_add(180, on_warmup_tick, win);
        }
    }

    if (win->sample_pending && win->mapped && !win->paused && !win->disposed) {
        win->sample_pending = FALSE;
        monitor_window_request_sample(win);
    }
    kajo_alive_token_unref(tok);
}

void
monitor_window_request_sample(KajoMonitorWindow *win)
{
    if (!win || win->disposed || !win->collector || !win->cancellable)
        return;
    if (win->sample_in_flight) {
        win->sample_pending = TRUE;
        return;
    }

    SampleTaskData *td = g_new0(SampleTaskData, 1);
    td->col = win->collector;
    td->include_procs = TRUE;

    win->sample_in_flight = TRUE;
    GTask *task = g_task_new(NULL, win->cancellable, on_sample_done,
                             kajo_alive_token_ref(win->alive));
    g_task_set_task_data(task, td, g_free);
    g_task_run_in_thread(task, sample_worker);
    g_object_unref(task);
}

static gboolean
on_sample_tick(gpointer user_data)
{
    KajoMonitorWindow *win = user_data;
    if (win->disposed || !win->mapped || win->paused) {
        win->timer_id = 0;
        return G_SOURCE_REMOVE;
    }
    monitor_window_request_sample(win);
    return G_SOURCE_CONTINUE;
}

static void
sync_timer(KajoMonitorWindow *win, gboolean sample_now)
{
    if (win->timer_id > 0) {
        g_source_remove(win->timer_id);
        win->timer_id = 0;
    }
    if (!win->disposed && win->mapped && !win->paused) {
        win->timer_id = g_timeout_add(win->rate_ms, on_sample_tick, win);
        if (sample_now)
            monitor_window_request_sample(win);
    }
}

static void
apply_tab(KajoMonitorWindow *win, MonitorTab tab)
{
    win->active_tab = tab;
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(win->tab_procs_btn), tab == MON_TAB_PROCESSES);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(win->tab_perf_btn), tab == MON_TAB_PERFORMANCE);
    if (tab == MON_TAB_PROCESSES) {
        gtk_widget_add_css_class(win->tab_procs_btn, "active");
        gtk_widget_remove_css_class(win->tab_perf_btn, "active");
    } else {
        gtk_widget_remove_css_class(win->tab_procs_btn, "active");
        gtk_widget_add_css_class(win->tab_perf_btn, "active");
    }
    gtk_stack_set_visible_child_name(GTK_STACK(win->stack),
                                     tab == MON_TAB_PROCESSES ? "processes" : "performance");
    if (win->last_snap) {
        if (tab == MON_TAB_PROCESSES)
            monitor_procs_update(win, win->last_snap);
        else
            monitor_perf_update(win, win->last_snap);
    }
}

static void
on_tab_toggled(GtkToggleButton *btn, gpointer user_data)
{
    KajoMonitorWindow *win = user_data;
    if (!gtk_toggle_button_get_active(btn))
        return;
    MonitorTab target = (btn == GTK_TOGGLE_BUTTON(win->tab_perf_btn))
        ? MON_TAB_PERFORMANCE : MON_TAB_PROCESSES;
    if (target != win->active_tab)
        apply_tab(win, target);
}

static void
on_pause_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoMonitorWindow *win = user_data;
    win->paused = !win->paused;
    update_live_badge(win);
    sync_timer(win, !win->paused);
    monitor_window_show_toast(win, win->paused ? "SAMPLING PAUSED" : "SAMPLING RESUMED");
}

static void
set_rate_ms(KajoMonitorWindow *win, guint sel_idx)
{
    static const guint rates[] = { 1000, 2000, 5000 };
    if (sel_idx >= G_N_ELEMENTS(rates))
        return;
    win->rate_ms = rates[sel_idx];

    win->suppress_rate_signal = TRUE;
    if (win->rate_dropdown)
        gtk_drop_down_set_selected(GTK_DROP_DOWN(win->rate_dropdown), sel_idx);
    if (win->overflow_rate_dd)
        gtk_drop_down_set_selected(GTK_DROP_DOWN(win->overflow_rate_dd), sel_idx);
    win->suppress_rate_signal = FALSE;

    update_live_badge(win);
    sync_timer(win, FALSE);
}

static void
on_rate_changed(GObject *obj, GParamSpec *pspec G_GNUC_UNUSED, gpointer user_data)
{
    KajoMonitorWindow *win = user_data;
    if (win->suppress_rate_signal)
        return;
    set_rate_ms(win, gtk_drop_down_get_selected(GTK_DROP_DOWN(obj)));
}

static void
on_rail_toggle_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoMonitorWindow *win = user_data;
    if (win->active_tab != MON_TAB_PERFORMANCE)
        apply_tab(win, MON_TAB_PERFORMANCE);
    monitor_perf_toggle_rail(win);
}

static void
on_float_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data G_GNUC_UNUSED)
{
    niri_toggle_window_floating();
}

static void
on_overflow_insp_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoMonitorWindow *win = user_data;
    apply_tab(win, MON_TAB_PROCESSES);
    monitor_procs_toggle_inspector(win);
}

static void
on_overflow_shortcuts_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoMonitorWindow *win = user_data;
    kajo_chrome_show_shortcuts_dialog(GTK_WINDOW(win), "KAJO MONITOR",
                                      MONITOR_SHORTCUTS, G_N_ELEMENTS(MONITOR_SHORTCUTS));
}

static void
on_responsive_tier(KajoColTier tier, int width, gpointer user_data)
{
    KajoMonitorWindow *win = user_data;
    if (win->disposed)
        return;
    win->tier = tier;
    win->win_width = width;
    gtk_widget_set_visible(win->hdr_summary_lbl, tier >= KAJO_COL_L);
    gtk_widget_set_visible(win->rail_toggle_btn, tier <= KAJO_COL_M);
    gtk_widget_set_visible(win->rate_dropdown, tier >= KAJO_COL_M);
    gtk_widget_set_visible(win->overflow_btn, tier == KAJO_COL_S);
    gtk_widget_set_visible(win->sb_uptime_lbl, tier >= KAJO_COL_M);
    gtk_widget_set_visible(win->sb_load_lbl, tier >= KAJO_COL_L);
    gtk_widget_set_visible(win->sb_pwr_lbl, tier >= KAJO_COL_M);
    update_live_badge(win);
    monitor_procs_apply_tier(win, tier);
    monitor_perf_apply_tier(win, tier);
}

static gboolean
on_key_pressed(GtkEventControllerKey *ctrl G_GNUC_UNUSED,
               guint                  keyval,
               guint                  keycode G_GNUC_UNUSED,
               GdkModifierType        state,
               gpointer               user_data)
{
    KajoMonitorWindow *win = user_data;
    gboolean has_ctrl = (state & GDK_CONTROL_MASK) != 0;
    gboolean has_shift = (state & GDK_SHIFT_MASK) != 0;
    gboolean typing = kajo_chrome_is_text_input_focused(GTK_WINDOW(win));

    if (has_ctrl && (keyval == GDK_KEY_q || keyval == GDK_KEY_Q)) {
        gtk_window_close(GTK_WINDOW(win));
        return TRUE;
    }
    if (has_ctrl && (keyval == GDK_KEY_f || keyval == GDK_KEY_F)) {
        apply_tab(win, MON_TAB_PROCESSES);
        monitor_procs_focus_search(win);
        return TRUE;
    }
    if (has_ctrl && (keyval == GDK_KEY_b || keyval == GDK_KEY_B)) {
        apply_tab(win, MON_TAB_PERFORMANCE);
        monitor_perf_toggle_rail(win);
        return TRUE;
    }
    if (has_ctrl && (keyval == GDK_KEY_i || keyval == GDK_KEY_I)) {
        apply_tab(win, MON_TAB_PROCESSES);
        monitor_procs_toggle_inspector(win);
        return TRUE;
    }
    if (keyval == GDK_KEY_F1 || (!typing && keyval == GDK_KEY_question)) {
        kajo_chrome_show_shortcuts_dialog(GTK_WINDOW(win), "KAJO MONITOR",
                                          MONITOR_SHORTCUTS, G_N_ELEMENTS(MONITOR_SHORTCUTS));
        return TRUE;
    }
    if (keyval == GDK_KEY_Escape) {
        if (monitor_procs_handle_escape(win))
            return TRUE;
        return FALSE;
    }
    if (typing)
        return FALSE;

    if (keyval == GDK_KEY_slash) {
        apply_tab(win, MON_TAB_PROCESSES);
        monitor_procs_focus_search(win);
        return TRUE;
    }
    if (keyval == GDK_KEY_1) {
        apply_tab(win, MON_TAB_PROCESSES);
        return TRUE;
    }
    if (keyval == GDK_KEY_2) {
        apply_tab(win, MON_TAB_PERFORMANCE);
        return TRUE;
    }
    if (keyval == GDK_KEY_space) {
        on_pause_clicked(NULL, win);
        return TRUE;
    }
    if (win->active_tab == MON_TAB_PROCESSES && keyval == GDK_KEY_Delete) {
        monitor_procs_prompt_signal(win, has_shift ? SIGKILL : SIGTERM);
        return TRUE;
    }
    return FALSE;
}

static void
on_window_map(GtkWidget *w G_GNUC_UNUSED, gpointer user_data)
{
    KajoMonitorWindow *win = user_data;
    win->mapped = TRUE;
    sync_timer(win, TRUE);
}

static void
on_window_unmap(GtkWidget *w G_GNUC_UNUSED, gpointer user_data)
{
    KajoMonitorWindow *win = user_data;
    win->mapped = FALSE;
    sync_timer(win, FALSE);
}

static void
kajo_monitor_window_dispose(GObject *obj)
{
    KajoMonitorWindow *win = KAJO_MONITOR_WINDOW(obj);
    if (!win->disposed) {
        win->disposed = TRUE;
        win->mapped = FALSE;
        if (win->timer_id > 0) {
            g_source_remove(win->timer_id);
            win->timer_id = 0;
        }
        if (win->warmup_timer_id > 0) {
            g_source_remove(win->warmup_timer_id);
            win->warmup_timer_id = 0;
        }
        if (win->toast_timer_id > 0) {
            g_source_remove(win->toast_timer_id);
            win->toast_timer_id = 0;
        }
        if (win->cancellable) {
            g_cancellable_cancel(win->cancellable);
            g_clear_object(&win->cancellable);
        }
        kajo_alive_token_invalidate(win->alive);
        g_clear_pointer(&win->resp, kajo_responsive_detach);
        monitor_procs_dispose(win);
        monitor_perf_dispose(win);
    }
    G_OBJECT_CLASS(kajo_monitor_window_parent_class)->dispose(obj);
}

static void
kajo_monitor_window_finalize(GObject *obj)
{
    KajoMonitorWindow *win = KAJO_MONITOR_WINDOW(obj);
    g_clear_pointer(&win->alive, kajo_alive_token_unref);
    g_clear_pointer(&win->last_snap, monitor_snapshot_free);
    g_clear_pointer(&win->collector, monitor_collector_free);
    g_clear_pointer(&win->hist->net_rings, g_hash_table_destroy);
    g_clear_pointer(&win->hist->proc_rings, g_hash_table_destroy);
    g_clear_pointer(&win->hist, g_free);
    g_clear_pointer(&win->search_folded, g_free);
    g_clear_pointer(&win->expanded_groups, g_hash_table_destroy);
    g_clear_pointer(&win->sel_group_unit, g_free);
    g_clear_pointer(&win->pending_unit, g_free);
    g_clear_pointer(&win->selected_net_if, g_free);
    G_OBJECT_CLASS(kajo_monitor_window_parent_class)->finalize(obj);
}

static void
kajo_monitor_window_class_init(KajoMonitorWindowClass *klass)
{
    GObjectClass *oc = G_OBJECT_CLASS(klass);
    oc->dispose = kajo_monitor_window_dispose;
    oc->finalize = kajo_monitor_window_finalize;
}

static void
kajo_monitor_window_init(KajoMonitorWindow *win)
{
    win->alive = kajo_alive_token_new(win);
    win->collector = monitor_collector_new();
    win->cancellable = g_cancellable_new();
    win->rate_ms = 1000;
    win->my_uid = getuid();
    win->tier = KAJO_COL_L;
    win->active_tab = MON_TAB_PROCESSES;
    win->scope = MON_SCOPE_APPS;
    win->layout = MON_LAYOUT_TREE;
    win->sort_col = MON_SORT_CPU;
    win->sort_desc = TRUE;
    win->perf_rail_visible = TRUE;

    win->hist = g_new0(MonitorHistory, 1);
    monitor_ring_init(&win->hist->cpu_total, 0.0, FALSE);
    monitor_ring_init(&win->hist->cpu_kernel, 0.0, FALSE);
    for (int i = 0; i < MONITOR_MAX_CORES; i++)
        monitor_ring_init(&win->hist->core_pct[i], 0.0, FALSE);
    monitor_ring_init(&win->hist->mem_pct, 0.0, FALSE);
    monitor_ring_init(&win->hist->gpu_busy, 0.0, FALSE);
    monitor_ring_init(&win->hist->disk_read, 0.0, FALSE);
    monitor_ring_init(&win->hist->disk_write, 0.0, FALSE);
    monitor_ring_init(&win->hist->temp_peak, 0.0, FALSE);
    monitor_ring_init(&win->hist->temp_secondary, 0.0, FALSE);
    monitor_ring_init(&win->hist->temp_third, 0.0, FALSE);
    win->hist->net_rings = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    win->hist->proc_rings = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_free);
    win->expanded_groups = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);

    gtk_window_set_title(GTK_WINDOW(win), "Kajo Monitor");
    gtk_window_set_default_size(GTK_WINDOW(win), 1080, 720);
    gtk_widget_set_size_request(GTK_WIDGET(win), 460, 360);
    kajo_chrome_window_init(GTK_WINDOW(win), "shell-monitor-window");

    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_window_set_child(GTK_WINDOW(win), root);

    /* Zone 1: Header Bar */
    GtkWidget *handle = gtk_window_handle_new();
    GtkWidget *hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_valign(hdr, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(hdr, "kajo-header-bar");
    gtk_window_handle_set_child(GTK_WINDOW_HANDLE(handle), hdr);

    GtkWidget *hdr_left = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_valign(hdr_left, GTK_ALIGN_CENTER);

    win->rail_toggle_btn = gtk_button_new_with_label("☰");
    gtk_widget_set_valign(win->rail_toggle_btn, GTK_ALIGN_CENTER);
    gtk_widget_set_focus_on_click(win->rail_toggle_btn, FALSE);
    gtk_widget_add_css_class(win->rail_toggle_btn, "kajo-tool-btn");
    gtk_widget_add_css_class(win->rail_toggle_btn, "compact");
    gtk_widget_set_visible(win->rail_toggle_btn, FALSE);
    g_signal_connect(win->rail_toggle_btn, "clicked", G_CALLBACK(on_rail_toggle_clicked), win);

    win->title_lbl = gtk_label_new("KAJO MONITOR");
    gtk_widget_set_valign(win->title_lbl, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(win->title_lbl, "kajo-header-title");

    win->hdr_summary_lbl = gtk_label_new("CPU --% • RAM --G");
    gtk_widget_set_valign(win->hdr_summary_lbl, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(win->hdr_summary_lbl, "kajo-badge");
    gtk_widget_add_css_class(win->hdr_summary_lbl, "mon-summary-badge");

    gtk_box_append(GTK_BOX(hdr_left), win->rail_toggle_btn);
    gtk_box_append(GTK_BOX(hdr_left), win->title_lbl);
    gtk_box_append(GTK_BOX(hdr_left), win->hdr_summary_lbl);

    /* Center mode tabs */
    GtkWidget *tabs_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(tabs_box, TRUE);
    gtk_widget_set_halign(tabs_box, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(tabs_box, GTK_ALIGN_FILL);
    gtk_widget_add_css_class(tabs_box, "kajo-mode-tabs");

    win->tab_procs_btn = gtk_toggle_button_new_with_label("PROCESSES");
    gtk_widget_set_focus_on_click(win->tab_procs_btn, FALSE);
    gtk_widget_add_css_class(win->tab_procs_btn, "kajo-mode-tab");
    gtk_widget_add_css_class(win->tab_procs_btn, "active");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(win->tab_procs_btn), TRUE);

    win->tab_perf_btn = gtk_toggle_button_new_with_label("PERFORMANCE");
    gtk_widget_set_focus_on_click(win->tab_perf_btn, FALSE);
    gtk_widget_add_css_class(win->tab_perf_btn, "kajo-mode-tab");
    gtk_toggle_button_set_group(GTK_TOGGLE_BUTTON(win->tab_perf_btn),
                                GTK_TOGGLE_BUTTON(win->tab_procs_btn));

    g_signal_connect(win->tab_procs_btn, "toggled", G_CALLBACK(on_tab_toggled), win);
    g_signal_connect(win->tab_perf_btn, "toggled", G_CALLBACK(on_tab_toggled), win);
    gtk_box_append(GTK_BOX(tabs_box), win->tab_procs_btn);
    gtk_box_append(GTK_BOX(tabs_box), win->tab_perf_btn);

    /* Right controls */
    GtkWidget *hdr_right = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
    gtk_widget_set_valign(hdr_right, GTK_ALIGN_CENTER);

    win->pause_btn = gtk_button_new_with_label("⏸ PAUSE");
    gtk_widget_set_valign(win->pause_btn, GTK_ALIGN_CENTER);
    gtk_widget_set_focus_on_click(win->pause_btn, FALSE);
    gtk_widget_set_tooltip_text(win->pause_btn, "Pause / Resume Sampling (Space)");
    gtk_widget_add_css_class(win->pause_btn, "kajo-tool-btn");
    gtk_widget_add_css_class(win->pause_btn, "compact");
    g_signal_connect(win->pause_btn, "clicked", G_CALLBACK(on_pause_clicked), win);

    const char *const rate_labels[] = { "1s", "2s", "5s", NULL };
    win->rate_dropdown = gtk_drop_down_new_from_strings(rate_labels);
    gtk_widget_set_valign(win->rate_dropdown, GTK_ALIGN_CENTER);
    gtk_widget_set_focus_on_click(win->rate_dropdown, FALSE);
    gtk_widget_add_css_class(win->rate_dropdown, "mon-rate-dropdown");
    g_signal_connect(win->rate_dropdown, "notify::selected", G_CALLBACK(on_rate_changed), win);

    win->overflow_btn = kajo_chrome_overflow_button_new(&win->overflow_menu_box);
    gtk_widget_set_valign(win->overflow_btn, GTK_ALIGN_CENTER);
    gtk_widget_set_visible(win->overflow_btn, FALSE);
    GtkPopover *ov_pop = gtk_menu_button_get_popover(GTK_MENU_BUTTON(win->overflow_btn));
    win->overflow_rate_dd = gtk_drop_down_new_from_strings(rate_labels);
    gtk_widget_add_css_class(win->overflow_rate_dd, "mon-rate-dropdown");
    g_signal_connect(win->overflow_rate_dd, "notify::selected", G_CALLBACK(on_rate_changed), win);
    gtk_box_append(GTK_BOX(win->overflow_menu_box), win->overflow_rate_dd);
    kajo_chrome_overflow_add_item(win->overflow_menu_box, ov_pop, "Inspector", "Ctrl+I",
                                  G_CALLBACK(on_overflow_insp_clicked), win);
    kajo_chrome_overflow_add_item(win->overflow_menu_box, ov_pop, "Shortcuts", "F1",
                                  G_CALLBACK(on_overflow_shortcuts_clicked), win);

    win->float_btn = kajo_chrome_float_button_new();
    gtk_widget_set_valign(win->float_btn, GTK_ALIGN_CENTER);
    g_signal_connect(win->float_btn, "clicked", G_CALLBACK(on_float_clicked), win);

    GtkWidget *close_btn = kajo_chrome_close_button_new(GTK_WINDOW(win));
    gtk_widget_set_valign(close_btn, GTK_ALIGN_CENTER);

    gtk_box_append(GTK_BOX(hdr_right), win->pause_btn);
    gtk_box_append(GTK_BOX(hdr_right), win->rate_dropdown);
    gtk_box_append(GTK_BOX(hdr_right), win->overflow_btn);
    gtk_box_append(GTK_BOX(hdr_right), win->float_btn);
    gtk_box_append(GTK_BOX(hdr_right), close_btn);

    gtk_box_append(GTK_BOX(hdr), hdr_left);
    gtk_box_append(GTK_BOX(hdr), tabs_box);
    gtk_box_append(GTK_BOX(hdr), hdr_right);
    gtk_box_append(GTK_BOX(root), handle);

    /* Zone 2: View Stack */
    win->stack = gtk_stack_new();
    gtk_stack_set_transition_type(GTK_STACK(win->stack), GTK_STACK_TRANSITION_TYPE_NONE);
    gtk_widget_set_vexpand(win->stack, TRUE);
    gtk_widget_set_hexpand(win->stack, TRUE);

    win->procs_root = monitor_procs_build(win);
    win->perf_root = monitor_perf_build(win);
    gtk_stack_add_named(GTK_STACK(win->stack), win->procs_root, "processes");
    gtk_stack_add_named(GTK_STACK(win->stack), win->perf_root, "performance");
    gtk_stack_set_visible_child_name(GTK_STACK(win->stack), "processes");
    gtk_box_append(GTK_BOX(root), win->stack);

    /* Zone 3: Footer Status Bar */
    GtkWidget *sb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_valign(sb, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(sb, "kajo-status-bar");

    win->sb_live_badge = gtk_label_new("LIVE • 1.0s");
    gtk_widget_set_valign(win->sb_live_badge, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(win->sb_live_badge, "kajo-badge");
    gtk_widget_add_css_class(win->sb_live_badge, "mon-live");

    win->sb_uptime_lbl = gtk_label_new("UP --:--:--");
    gtk_widget_set_valign(win->sb_uptime_lbl, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(win->sb_uptime_lbl, "mon-sb-muted");

    win->sb_load_lbl = gtk_label_new("LOAD -- -- --");
    gtk_widget_set_valign(win->sb_load_lbl, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(win->sb_load_lbl, "mon-sb-muted");

    win->sb_toast_lbl = gtk_label_new("");
    gtk_widget_set_hexpand(win->sb_toast_lbl, TRUE);
    gtk_label_set_xalign(GTK_LABEL(win->sb_toast_lbl), 0.5f);
    gtk_label_set_ellipsize(GTK_LABEL(win->sb_toast_lbl), PANGO_ELLIPSIZE_END);
    gtk_widget_set_valign(win->sb_toast_lbl, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(win->sb_toast_lbl, "mon-sb-toast");

    win->sb_counts_lbl = gtk_label_new("— PROCS • — THR");
    gtk_widget_set_valign(win->sb_counts_lbl, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(win->sb_counts_lbl, "mon-sb-muted");

    win->sb_pwr_lbl = gtk_label_new("—");
    gtk_widget_set_valign(win->sb_pwr_lbl, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(win->sb_pwr_lbl, "mon-sb-accent");

    gtk_box_append(GTK_BOX(sb), win->sb_live_badge);
    gtk_box_append(GTK_BOX(sb), win->sb_uptime_lbl);
    gtk_box_append(GTK_BOX(sb), win->sb_load_lbl);
    gtk_box_append(GTK_BOX(sb), win->sb_toast_lbl);
    gtk_box_append(GTK_BOX(sb), win->sb_counts_lbl);
    gtk_box_append(GTK_BOX(sb), win->sb_pwr_lbl);
    gtk_box_append(GTK_BOX(root), sb);

    /* Responsive controller */
    win->resp = kajo_responsive_attach(GTK_WINDOW(win), KAJO_FOOTPRINT_A,
                                       on_responsive_tier, win);
    kajo_responsive_bind_float_button(win->resp, win->float_btn);
    kajo_responsive_bind_title_label(win->resp, win->title_lbl,
                                     "KAJO MONITOR", "MONITOR", "MON");

    /* Keyboard controller */
    GtkEventController *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect(keys, "key-pressed", G_CALLBACK(on_key_pressed), win);
    gtk_widget_add_controller(GTK_WIDGET(win), keys);

    g_signal_connect(win, "map", G_CALLBACK(on_window_map), win);
    g_signal_connect(win, "unmap", G_CALLBACK(on_window_unmap), win);
}

KajoMonitorWindow *
kajo_monitor_window_new(GtkApplication *app)
{
    return g_object_new(KAJO_TYPE_MONITOR_WINDOW, "application", app, NULL);
}

void
kajo_monitor_window_set_tab(KajoMonitorWindow *win, const char *tab)
{
    g_return_if_fail(KAJO_IS_MONITOR_WINDOW(win));
    if (g_strcmp0(tab, "performance") == 0 || g_strcmp0(tab, "perf") == 0)
        apply_tab(win, MON_TAB_PERFORMANCE);
    else
        apply_tab(win, MON_TAB_PROCESSES);
}

void
kajo_monitor_window_set_metric(KajoMonitorWindow *win, const char *metric)
{
    g_return_if_fail(KAJO_IS_MONITOR_WINDOW(win));
    monitor_perf_set_metric(win, metric);
}

void
kajo_monitor_window_open_inspector(KajoMonitorWindow *win)
{
    g_return_if_fail(KAJO_IS_MONITOR_WINDOW(win));
    apply_tab(win, MON_TAB_PROCESSES);
    if (win->last_snap && win->last_snap->procs->len > 0)
        monitor_procs_open_inspector(win);
    else
        win->want_open_inspector = TRUE;
}

void
kajo_monitor_window_set_simulated_column_width(KajoMonitorWindow *win, int width_px)
{
    g_return_if_fail(KAJO_IS_MONITOR_WINDOW(win));
    kajo_responsive_set_simulated_width(win->resp, width_px);
    gtk_window_set_default_size(GTK_WINDOW(win), width_px, 720);
}
