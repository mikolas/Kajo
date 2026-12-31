#include "monitor_window_private.h"
#include <math.h>
#include <string.h>

static void
draw_mem_comp(GtkDrawingArea *area G_GNUC_UNUSED,
              cairo_t        *cr,
              int             w,
              int             h,
              gpointer        user_data)
{
    KajoMonitorWindow *win = user_data;
    cairo_set_source_rgb(cr, 0.063, 0.063, 0.063);
    cairo_rectangle(cr, 0, 0, w, h);
    cairo_fill(cr);

    const MonitorSnapshot *s = win->last_snap;
    if (!s || s->mem_total_gb <= 0.01)
        return;

    /* Mutually exclusive segments summing <= mem_total_gb (never double-count
     * non-reclaimable page cache/shmem or ZRAM compressed pages already inside used). */
    double total = s->mem_total_gb;
    double zram_gb = CLAMP(s->zram_used_gb, 0.0, s->mem_used_gb);
    double active_gb = MAX(0.0, s->mem_used_gb - zram_gb);
    double reclaim_cache_gb = CLAMP(s->mem_cache_gb, 0.0, s->mem_available_gb);
    double reclaim_buf_gb = CLAMP(s->mem_buffers_gb, 0.0,
                                  MAX(0.0, s->mem_available_gb - reclaim_cache_gb));

    double x = 0.0;
    struct { double gb; double r, g, b; } segs[] = {
        { active_gb,        0.000, 0.471, 0.831 }, /* @metro-accent */
        { zram_gb,          1.000, 0.549, 0.000 }, /* @metro-warning */
        { reclaim_cache_gb, 0.000, 0.847, 0.941 }, /* @metro-telemetry */
        { reclaim_buf_gb,   0.451, 0.788, 0.569 }, /* @metro-success-text */
    };
    for (gsize i = 0; i < G_N_ELEMENTS(segs); i++) {
        double sw = (segs[i].gb / total) * (double)w;
        if (sw <= 0.5)
            continue;
        if (x + sw > (double)w)
            sw = (double)w - x;
        cairo_set_source_rgb(cr, segs[i].r, segs[i].g, segs[i].b);
        cairo_rectangle(cr, x, 0, MAX(1.0, sw - 1.0), h);
        cairo_fill(cr);
        x += sw;
    }
}

static GtkWidget *
make_stat_card(const char *key, gboolean accent_val, GtkWidget **out_val, GtkWidget **out_sub)
{
    GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_add_css_class(card, "mon-stat-card");
    GtkWidget *k = gtk_label_new(key);
    gtk_label_set_xalign(GTK_LABEL(k), 0.0f);
    gtk_widget_add_css_class(k, "mon-stat-k");
    GtkWidget *v = gtk_label_new("—");
    gtk_label_set_xalign(GTK_LABEL(v), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(v), PANGO_ELLIPSIZE_END);
    gtk_widget_add_css_class(v, "mon-stat-v");
    if (accent_val)
        gtk_widget_add_css_class(v, "mon-accent-val");
    GtkWidget *s = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(s), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(s), PANGO_ELLIPSIZE_END);
    gtk_widget_add_css_class(s, "mon-stat-s");
    gtk_box_append(GTK_BOX(card), k);
    gtk_box_append(GTK_BOX(card), v);
    gtk_box_append(GTK_BOX(card), s);
    *out_val = v;
    if (out_sub)
        *out_sub = s;
    return card;
}

static GtkWidget *
make_chart_box(const char *legend_default, MonitorGraph **out_g, GtkWidget **out_leg,
               GtkWidget **out_hover, int height, gboolean vexpand)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_add_css_class(box, "mon-chart-box");
    gtk_widget_set_vexpand(box, vexpand);

    GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_valign(top, GTK_ALIGN_CENTER);
    GtkWidget *leg = gtk_label_new(legend_default);
    gtk_label_set_xalign(GTK_LABEL(leg), 0.0f);
    gtk_widget_set_hexpand(leg, TRUE);
    gtk_widget_add_css_class(leg, "mon-chart-leg");
    GtkWidget *hov = gtk_label_new("60s");
    gtk_label_set_xalign(GTK_LABEL(hov), 1.0f);
    gtk_widget_add_css_class(hov, "mon-chart-leg");
    gtk_box_append(GTK_BOX(top), leg);
    gtk_box_append(GTK_BOX(top), hov);

    MonitorGraph *g = monitor_graph_new(-1, height, 4, 6);
    gtk_widget_set_vexpand(monitor_graph_get_widget(g), vexpand);
    gtk_widget_set_hexpand(monitor_graph_get_widget(g), TRUE);
    gtk_box_append(GTK_BOX(box), top);
    gtk_box_append(GTK_BOX(box), monitor_graph_get_widget(g));

    *out_g = g;
    if (out_leg) *out_leg = leg;
    if (out_hover) *out_hover = hov;
    return box;
}

static void
on_cpu_hover(int idx, gpointer user_data)
{
    KajoMonitorWindow *win = user_data;
    int n = monitor_ring_count(&win->hist->cpu_total);
    if (idx < 0 || idx < MONITOR_RING_CAP - n) {
        gtk_label_set_text(GTK_LABEL(win->cpu_hover_lbl), "60s");
        return;
    }
    int ri = idx - (MONITOR_RING_CAP - n);
    g_autofree char *s = g_strdup_printf("T-%ds  TOT %.1f%%  KERN %.1f%%",
                                         n - 1 - ri,
                                         monitor_ring_get(&win->hist->cpu_total, ri),
                                         monitor_ring_get(&win->hist->cpu_kernel, ri));
    gtk_label_set_text(GTK_LABEL(win->cpu_hover_lbl), s);
}

static void
on_mem_hover(int idx, gpointer user_data)
{
    KajoMonitorWindow *win = user_data;
    int n = monitor_ring_count(&win->hist->mem_pct);
    if (idx < 0 || idx < MONITOR_RING_CAP - n) {
        gtk_label_set_text(GTK_LABEL(win->mem_hover_lbl), "60s");
        return;
    }
    int ri = idx - (MONITOR_RING_CAP - n);
    g_autofree char *s = g_strdup_printf("T-%ds  USED %.1f%%",
                                         n - 1 - ri, monitor_ring_get(&win->hist->mem_pct, ri));
    gtk_label_set_text(GTK_LABEL(win->mem_hover_lbl), s);
}

static void
on_disk_hover(int idx, gpointer user_data)
{
    KajoMonitorWindow *win = user_data;
    int n = monitor_ring_count(&win->hist->disk_read);
    if (idx < 0 || idx < MONITOR_RING_CAP - n) {
        gtk_label_set_text(GTK_LABEL(win->disk_hover_lbl), "60s");
        return;
    }
    int ri = idx - (MONITOR_RING_CAP - n);
    g_autofree char *s = g_strdup_printf("T-%ds  R %.1f  W %.1f MB/s",
                                         n - 1 - ri,
                                         monitor_ring_get(&win->hist->disk_read, ri),
                                         monitor_ring_get(&win->hist->disk_write, ri));
    gtk_label_set_text(GTK_LABEL(win->disk_hover_lbl), s);
}

static void
on_net_hover(int idx, gpointer user_data)
{
    KajoMonitorWindow *win = user_data;
    if (!win->selected_net_if)
        return;
    MonitorNetRingPair *rp = g_hash_table_lookup(win->hist->net_rings, win->selected_net_if);
    if (!rp)
        return;
    int n = monitor_ring_count(&rp->rx);
    if (idx < 0 || idx < MONITOR_RING_CAP - n) {
        gtk_label_set_text(GTK_LABEL(win->net_hover_lbl), "60s");
        return;
    }
    int ri = idx - (MONITOR_RING_CAP - n);
    g_autofree char *s = g_strdup_printf("T-%ds  RX %.2f  TX %.2f MB/s",
                                         n - 1 - ri,
                                         monitor_ring_get(&rp->rx, ri),
                                         monitor_ring_get(&rp->tx, ri));
    gtk_label_set_text(GTK_LABEL(win->net_hover_lbl), s);
}

static void
on_metric_clicked(GtkToggleButton *btn, gpointer user_data)
{
    KajoMonitorWindow *win = user_data;
    if (!gtk_toggle_button_get_active(btn))
        return;
    static const char *names[MON_METRIC_COUNT] = { "cpu", "mem", "gpu", "disk", "net", "therm" };
    for (int i = 0; i < MON_METRIC_COUNT; i++) {
        if (GTK_TOGGLE_BUTTON(win->tile_btns[i]) == btn) {
            win->active_metric = (MonitorMetricId)i;
            gtk_stack_set_visible_child_name(GTK_STACK(win->perf_detail_stack), names[i]);
            break;
        }
    }
    if (win->last_snap)
        monitor_perf_update(win, win->last_snap);
}

static void
on_cpu_subview_toggled(GtkToggleButton *btn, gpointer user_data)
{
    KajoMonitorWindow *win = user_data;
    if (!gtk_toggle_button_get_active(btn))
        return;
    win->cpu_logical_view = (btn == GTK_TOGGLE_BUTTON(win->cpu_btn_logical));
    gtk_stack_set_visible_child_name(GTK_STACK(win->cpu_view_stack),
                                     win->cpu_logical_view ? "logical" : "overall");
    if (win->last_snap)
        monitor_perf_update(win, win->last_snap);
}

static void
on_net_if_clicked(GtkButton *btn, gpointer user_data)
{
    KajoMonitorWindow *win = user_data;
    const char *name = g_object_get_data(G_OBJECT(btn), "ifname");
    if (!name)
        return;
    g_free(win->selected_net_if);
    win->selected_net_if = g_strdup(name);
    if (win->last_snap)
        monitor_perf_update(win, win->last_snap);
}

static void
ensure_core_widgets(KajoMonitorWindow *win, int n_cores)
{
    int want = CLAMP(n_cores, 0, MONITOR_MAX_CORES);
    if (want <= win->cpu_core_widgets_n)
        return;

    int cols = 4;
    for (int i = win->cpu_core_widgets_n; i < want; i++) {
        /* Overall heat bar cell (2-label row matching mockup) */
        GtkWidget *cell = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        gtk_widget_add_css_class(cell, "mon-core-cell");
        GtkWidget *top_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
        gtk_widget_set_valign(top_row, GTK_ALIGN_CENTER);
        GtkWidget *id_lbl = gtk_label_new("");
        gtk_label_set_xalign(GTK_LABEL(id_lbl), 0.0f);
        gtk_widget_add_css_class(id_lbl, "mon-core-id");
        GtkWidget *val_lbl = gtk_label_new("");
        gtk_label_set_xalign(GTK_LABEL(val_lbl), 1.0f);
        gtk_widget_set_hexpand(val_lbl, TRUE);
        gtk_widget_add_css_class(val_lbl, "mon-core-val");
        gtk_box_append(GTK_BOX(top_row), id_lbl);
        gtk_box_append(GTK_BOX(top_row), val_lbl);

        GtkWidget *bar = gtk_level_bar_new_for_interval(0.0, 100.0);
        gtk_widget_add_css_class(bar, "mon-core-bar");
        gtk_box_append(GTK_BOX(cell), top_row);
        gtk_box_append(GTK_BOX(cell), bar);
        gtk_grid_attach(GTK_GRID(win->cpu_core_grid), cell, i % cols, i / cols, 1, 1);
        win->cpu_core_id_lbls[i] = id_lbl;
        win->cpu_core_val_lbls[i] = val_lbl;
        win->cpu_core_bars[i] = bar;

        /* Logical processor mini graph cell */
        GtkWidget *lp = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
        gtk_widget_add_css_class(lp, "mon-core-cell");
        GtkWidget *ll = gtk_label_new("");
        gtk_label_set_xalign(GTK_LABEL(ll), 0.0f);
        gtk_widget_add_css_class(ll, "mon-core-lbl");
        MonitorGraph *lg = monitor_graph_new(-1, 44, 2, 0);
        monitor_graph_set_max(lg, 100.0);
        MonitorGraphSeries s = { &win->hist->core_pct[i], 0.0, 0.847, 0.941, 0.16, 1.2 };
        monitor_graph_set_series(lg, 1, &s);
        gtk_box_append(GTK_BOX(lp), ll);
        gtk_box_append(GTK_BOX(lp), monitor_graph_get_widget(lg));
        gtk_grid_attach(GTK_GRID(win->cpu_lp_grid), lp, i % cols, i / cols, 1, 1);
        win->cpu_lp_lbls[i] = ll;
        win->cpu_lp_graphs[i] = lg;
    }
    win->cpu_core_widgets_n = want;
}

static void
clear_box_children(GtkWidget *box)
{
    GtkWidget *ch;
    while ((ch = gtk_widget_get_first_child(box)) != NULL)
        gtk_box_remove(GTK_BOX(box), ch);
}

static GtkWidget *
make_page_header(const char *title, const char *subtitle, GtkWidget **out_sub,
                 GtkWidget *right_widget)
{
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_valign(row, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(row, "mon-pd-header");

    GtkWidget *lv = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_hexpand(lv, TRUE);
    GtkWidget *tl = gtk_label_new(title);
    gtk_label_set_xalign(GTK_LABEL(tl), 0.0f);
    gtk_widget_add_css_class(tl, "mon-pd-title");
    GtkWidget *sl = gtk_label_new(subtitle);
    gtk_label_set_xalign(GTK_LABEL(sl), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(sl), PANGO_ELLIPSIZE_END);
    gtk_widget_add_css_class(sl, "mon-pd-sub");
    gtk_box_append(GTK_BOX(lv), tl);
    gtk_box_append(GTK_BOX(lv), sl);
    gtk_box_append(GTK_BOX(row), lv);
    if (right_widget) {
        gtk_widget_set_valign(right_widget, GTK_ALIGN_CENTER);
        gtk_box_append(GTK_BOX(row), right_widget);
    }
    if (out_sub) *out_sub = sl;
    return row;
}

static GtkWidget *
make_stat_grid(GtkWidget *c1, GtkWidget *c2, GtkWidget *c3, GtkWidget *c4)
{
    GtkWidget *g = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(g), 8);
    gtk_grid_set_row_spacing(GTK_GRID(g), 8);
    gtk_grid_set_column_homogeneous(GTK_GRID(g), TRUE);
    gtk_grid_attach(GTK_GRID(g), c1, 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(g), c2, 1, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(g), c3, 2, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(g), c4, 3, 0, 1, 1);
    return g;
}

static GtkWidget *
build_cpu_page(KajoMonitorWindow *win)
{
    GtkWidget *p = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(p, "mon-pd-page");

    GtkWidget *seg = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(seg, "kajo-seg-group");
    win->cpu_btn_overall = gtk_toggle_button_new_with_label("OVERALL");
    win->cpu_btn_logical = gtk_toggle_button_new_with_label("LOGICAL");
    gtk_widget_set_focus_on_click(win->cpu_btn_overall, FALSE);
    gtk_widget_set_focus_on_click(win->cpu_btn_logical, FALSE);
    gtk_widget_add_css_class(win->cpu_btn_overall, "kajo-seg-btn");
    gtk_widget_add_css_class(win->cpu_btn_logical, "kajo-seg-btn");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(win->cpu_btn_overall), TRUE);
    gtk_toggle_button_set_group(GTK_TOGGLE_BUTTON(win->cpu_btn_logical),
                                GTK_TOGGLE_BUTTON(win->cpu_btn_overall));
    g_signal_connect(win->cpu_btn_overall, "toggled", G_CALLBACK(on_cpu_subview_toggled), win);
    g_signal_connect(win->cpu_btn_logical, "toggled", G_CALLBACK(on_cpu_subview_toggled), win);
    gtk_box_append(GTK_BOX(seg), win->cpu_btn_overall);
    gtk_box_append(GTK_BOX(seg), win->cpu_btn_logical);

    gtk_box_append(GTK_BOX(p), make_page_header("CPU", "Detecting processor…", &win->cpu_model_lbl, seg));

    win->cpu_view_stack = gtk_stack_new();
    gtk_stack_set_transition_type(GTK_STACK(win->cpu_view_stack), GTK_STACK_TRANSITION_TYPE_NONE);
    gtk_widget_set_vexpand(win->cpu_view_stack, TRUE);

    GtkWidget *ov = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_vexpand(ov, TRUE);
    gtk_box_append(GTK_BOX(ov), make_chart_box("TOTAL / KERNEL", &win->cpu_main_graph,
                                               &win->cpu_leg_lbl, &win->cpu_hover_lbl, 220, TRUE));
    monitor_graph_set_max(win->cpu_main_graph, 100.0);
    monitor_graph_set_hover_cb(win->cpu_main_graph, on_cpu_hover, win);
    MonitorGraphSeries cs[2] = {
        { &win->hist->cpu_total,  0.0, 0.847, 0.941, 0.16, 1.8 },
        { &win->hist->cpu_kernel, 1.0, 0.549, 0.000, 0.12, 1.3 },
    };
    monitor_graph_set_series(win->cpu_main_graph, 2, cs);

    win->cpu_core_grid = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(win->cpu_core_grid), 6);
    gtk_grid_set_row_spacing(GTK_GRID(win->cpu_core_grid), 6);
    gtk_grid_set_column_homogeneous(GTK_GRID(win->cpu_core_grid), TRUE);
    gtk_box_append(GTK_BOX(ov), win->cpu_core_grid);
    gtk_stack_add_named(GTK_STACK(win->cpu_view_stack), ov, "overall");

    win->cpu_lp_grid = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(win->cpu_lp_grid), 6);
    gtk_grid_set_row_spacing(GTK_GRID(win->cpu_lp_grid), 6);
    gtk_grid_set_column_homogeneous(GTK_GRID(win->cpu_lp_grid), TRUE);
    gtk_stack_add_named(GTK_STACK(win->cpu_view_stack), win->cpu_lp_grid, "logical");

    gtk_box_append(GTK_BOX(p), win->cpu_view_stack);
    gtk_box_append(GTK_BOX(p), make_stat_grid(
        make_stat_card("UTILIZATION", TRUE,  &win->cpu_stat_util,  &win->cpu_stat_util_sub),
        make_stat_card("AVG CLOCK",   FALSE, &win->cpu_stat_clk,   &win->cpu_stat_clk_sub),
        make_stat_card("TEMP / PWR",  FALSE, &win->cpu_stat_temp,  &win->cpu_stat_temp_sub),
        make_stat_card("PROCS / THR", FALSE, &win->cpu_stat_procs, &win->cpu_stat_procs_sub)));
    return p;
}

static GtkWidget *
build_mem_page(KajoMonitorWindow *win)
{
    GtkWidget *p = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(p, "mon-pd-page");
    win->mem_badge_lbl = gtk_label_new("— / — GiB");
    gtk_widget_add_css_class(win->mem_badge_lbl, "kajo-badge");
    gtk_box_append(GTK_BOX(p), make_page_header("MEMORY & ZRAM", "System RAM & compressed swap",
                                                &win->mem_sub_lbl, win->mem_badge_lbl));

    GtkWidget *comp_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_add_css_class(comp_box, "mon-chart-box");
    win->mem_comp_lbl = gtk_label_new("ACTIVE • CACHE • BUFFERS • ZRAM • FREE");
    gtk_label_set_xalign(GTK_LABEL(win->mem_comp_lbl), 0.0f);
    gtk_widget_add_css_class(win->mem_comp_lbl, "mon-chart-leg");
    win->mem_comp_area = gtk_drawing_area_new();
    gtk_widget_set_size_request(win->mem_comp_area, -1, 28);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(win->mem_comp_area), draw_mem_comp, win, NULL);
    gtk_box_append(GTK_BOX(comp_box), win->mem_comp_lbl);
    gtk_box_append(GTK_BOX(comp_box), win->mem_comp_area);
    gtk_box_append(GTK_BOX(p), comp_box);

    gtk_box_append(GTK_BOX(p), make_chart_box("MEMORY UTILIZATION (%)", &win->mem_main_graph,
                                               NULL, &win->mem_hover_lbl, 220, TRUE));
    monitor_graph_set_max(win->mem_main_graph, 100.0);
    monitor_graph_set_hover_cb(win->mem_main_graph, on_mem_hover, win);
    MonitorGraphSeries ms = { &win->hist->mem_pct, 0.0, 0.471, 0.831, 0.18, 1.8 };
    monitor_graph_set_series(win->mem_main_graph, 1, &ms);

    gtk_box_append(GTK_BOX(p), make_stat_grid(
        make_stat_card("IN USE",      TRUE,  &win->mem_stat_used,  &win->mem_stat_used_sub),
        make_stat_card("AVAILABLE",   FALSE, &win->mem_stat_avail, &win->mem_stat_avail_sub),
        make_stat_card("ZRAM / SWAP", FALSE, &win->mem_stat_zram,  &win->mem_stat_zram_sub),
        make_stat_card("CACHE / BUF", FALSE, &win->mem_stat_cache, &win->mem_stat_cache_sub)));
    return p;
}

static GtkWidget *
build_gpu_page(KajoMonitorWindow *win)
{
    GtkWidget *p = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(p, "mon-pd-page");
    win->gpu_badge_lbl = gtk_label_new("GPU");
    gtk_widget_add_css_class(win->gpu_badge_lbl, "kajo-badge");
    gtk_box_append(GTK_BOX(p), make_page_header("GPU", "DRM sysfs telemetry",
                                                &win->gpu_sub_lbl, win->gpu_badge_lbl));
    gtk_box_append(GTK_BOX(p), make_chart_box("GPU BUSY (%)", &win->gpu_main_graph,
                                               NULL, &win->gpu_hover_lbl, 220, TRUE));
    monitor_graph_set_max(win->gpu_main_graph, 100.0);
    MonitorGraphSeries gs = { &win->hist->gpu_busy, 0.706, 0.0, 0.620, 0.18, 1.8 };
    monitor_graph_set_series(win->gpu_main_graph, 1, &gs);
    gtk_box_append(GTK_BOX(p), make_stat_grid(
        make_stat_card("BUSY",  TRUE,  &win->gpu_stat_busy, &win->gpu_stat_busy_sub),
        make_stat_card("VRAM",  FALSE, &win->gpu_stat_vram, &win->gpu_stat_vram_sub),
        make_stat_card("CLOCK", FALSE, &win->gpu_stat_clk,  &win->gpu_stat_clk_sub),
        make_stat_card("TEMP",  FALSE, &win->gpu_stat_temp, &win->gpu_stat_temp_sub)));
    return p;
}

static GtkWidget *
build_disk_page(KajoMonitorWindow *win)
{
    GtkWidget *p = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(p, "mon-pd-page");
    win->disk_badge_lbl = gtk_label_new("0% ACTIVE");
    gtk_widget_add_css_class(win->disk_badge_lbl, "kajo-badge");
    gtk_box_append(GTK_BOX(p), make_page_header("DISK & STORAGE", "Block I/O & mounts",
                                                &win->disk_sub_lbl, win->disk_badge_lbl));
    gtk_box_append(GTK_BOX(p), make_chart_box("READ / WRITE (MB/s)", &win->disk_main_graph,
                                               &win->disk_leg_lbl, &win->disk_hover_lbl, 220, TRUE));
    monitor_graph_set_auto_max(win->disk_main_graph, 20.0);
    monitor_graph_set_hover_cb(win->disk_main_graph, on_disk_hover, win);
    MonitorGraphSeries ds[2] = {
        { &win->hist->disk_read,  0.451, 0.788, 0.569, 0.16, 1.8 },
        { &win->hist->disk_write, 1.000, 0.549, 0.000, 0.14, 1.5 },
    };
    monitor_graph_set_series(win->disk_main_graph, 2, ds);
    win->disk_mounts_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_box_append(GTK_BOX(p), win->disk_mounts_box);
    return p;
}

static GtkWidget *
build_net_page(KajoMonitorWindow *win)
{
    GtkWidget *p = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(p, "mon-pd-page");
    win->net_if_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_box_append(GTK_BOX(p), make_page_header("NETWORK", "/proc/net/dev throughput",
                                                &win->net_sub_lbl, win->net_if_box));
    gtk_box_append(GTK_BOX(p), make_chart_box("RX / TX (MB/s)", &win->net_main_graph,
                                               &win->net_leg_lbl, &win->net_hover_lbl, 220, TRUE));
    monitor_graph_set_auto_max(win->net_main_graph, 2.0);
    monitor_graph_set_hover_cb(win->net_main_graph, on_net_hover, win);
    gtk_box_append(GTK_BOX(p), make_stat_grid(
        make_stat_card("INTERFACE", FALSE, &win->net_stat_if,     &win->net_stat_if_sub),
        make_stat_card("STATUS",    FALSE, &win->net_stat_status, &win->net_stat_status_sub),
        make_stat_card("IPV4",      FALSE, &win->net_stat_ip,     &win->net_stat_ip_sub),
        make_stat_card("RX / TX",   TRUE,  &win->net_stat_rate,   &win->net_stat_rate_sub)));
    return p;
}

static GtkWidget *
build_therm_page(KajoMonitorWindow *win)
{
    GtkWidget *p = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(p, "mon-pd-page");
    win->therm_badge_lbl = gtk_label_new("—°C");
    gtk_widget_add_css_class(win->therm_badge_lbl, "kajo-badge");
    gtk_box_append(GTK_BOX(p), make_page_header("THERMALS & POWER",
                                                "hwmon sensors, RAPL & battery",
                                                NULL, win->therm_badge_lbl));
    gtk_box_append(GTK_BOX(p), make_chart_box("TEMPERATURES (°C)", &win->therm_main_graph,
                                               &win->therm_leg_lbl, &win->therm_hover_lbl, 210, TRUE));
    monitor_graph_set_max(win->therm_main_graph, 105.0);
    MonitorGraphSeries ts[3] = {
        { &win->hist->temp_peak,      1.000, 0.420, 0.420, 0.14, 1.8 },
        { &win->hist->temp_secondary, 1.000, 0.549, 0.000, 0.0,  1.3 },
        { &win->hist->temp_third,     0.451, 0.788, 0.569, 0.0,  1.3 },
    };
    monitor_graph_set_series(win->therm_main_graph, 3, ts);
    win->therm_fans_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_box_append(GTK_BOX(p), win->therm_fans_box);
    gtk_box_append(GTK_BOX(p), make_stat_grid(
        make_stat_card("CPU PKG",  FALSE, &win->therm_stat_pkg,  &win->therm_stat_pkg_sub),
        make_stat_card("BATTERY",  FALSE, &win->therm_stat_bat,  &win->therm_stat_bat_sub),
        make_stat_card("BAT RATE", FALSE, &win->therm_stat_rate, &win->therm_stat_rate_sub),
        make_stat_card("PEAK °C",  TRUE,  &win->therm_stat_peak, &win->therm_stat_peak_sub)));
    return p;
}

GtkWidget *
monitor_perf_build(KajoMonitorWindow *win)
{
    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);

    /* Metric selector rail */
    GtkWidget *rail_scroll = gtk_scrolled_window_new();
    win->perf_rail_scroll = rail_scroll;
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(rail_scroll),
                                   GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request(rail_scroll, 228, -1);
    gtk_widget_add_css_class(rail_scroll, "mon-perf-rail");

    win->perf_rail = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    const char *tile_names[MON_METRIC_COUNT] = {
        "CPU", "MEMORY", "GPU", "DISK", "NETWORK", "THERMALS"
    };
    for (int i = 0; i < MON_METRIC_COUNT; i++) {
        GtkWidget *btn = gtk_toggle_button_new();
        gtk_widget_set_focus_on_click(btn, FALSE);
        gtk_widget_add_css_class(btn, "mon-perf-tile");
        if (i == 0)
            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(btn), TRUE);
        else
            gtk_toggle_button_set_group(GTK_TOGGLE_BUTTON(btn),
                                        GTK_TOGGLE_BUTTON(win->tile_btns[0]));
        g_signal_connect(btn, "toggled", G_CALLBACK(on_metric_clicked), win);

        GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_widget_set_valign(h, GTK_ALIGN_CENTER);

        MonitorGraph *sg = monitor_graph_new(60, 32, 2, 0);
        gtk_widget_set_valign(monitor_graph_get_widget(sg), GTK_ALIGN_CENTER);

        GtkWidget *tv = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
        gtk_widget_set_valign(tv, GTK_ALIGN_CENTER);
        gtk_widget_set_hexpand(tv, TRUE);

        GtkWidget *nm = gtk_label_new(tile_names[i]);
        gtk_label_set_xalign(GTK_LABEL(nm), 0.0f);
        gtk_widget_add_css_class(nm, "mon-tile-name");
        GtkWidget *vl = gtk_label_new("—");
        gtk_label_set_xalign(GTK_LABEL(vl), 0.0f);
        gtk_label_set_ellipsize(GTK_LABEL(vl), PANGO_ELLIPSIZE_END);
        gtk_widget_add_css_class(vl, "mon-tile-val");
        GtkWidget *sb = gtk_label_new("—");
        gtk_label_set_xalign(GTK_LABEL(sb), 0.0f);
        gtk_label_set_ellipsize(GTK_LABEL(sb), PANGO_ELLIPSIZE_END);
        gtk_widget_add_css_class(sb, "mon-tile-sub");

        gtk_box_append(GTK_BOX(tv), nm);
        gtk_box_append(GTK_BOX(tv), vl);
        gtk_box_append(GTK_BOX(tv), sb);
        gtk_box_append(GTK_BOX(h), monitor_graph_get_widget(sg));
        gtk_box_append(GTK_BOX(h), tv);
        gtk_button_set_child(GTK_BUTTON(btn), h);
        gtk_box_append(GTK_BOX(win->perf_rail), btn);

        win->tile_btns[i] = btn;
        win->tile_graphs[i] = sg;
        win->tile_vals[i] = vl;
        win->tile_subs[i] = sb;
    }

    /* Bind sparkline series */
    MonitorGraphSeries s_cpu = { &win->hist->cpu_total, 0.0, 0.847, 0.941, 0.16, 1.3 };
    monitor_graph_set_max(win->tile_graphs[MON_METRIC_CPU], 100.0);
    monitor_graph_set_series(win->tile_graphs[MON_METRIC_CPU], 1, &s_cpu);

    MonitorGraphSeries s_mem = { &win->hist->mem_pct, 0.0, 0.471, 0.831, 0.18, 1.3 };
    monitor_graph_set_max(win->tile_graphs[MON_METRIC_MEM], 100.0);
    monitor_graph_set_series(win->tile_graphs[MON_METRIC_MEM], 1, &s_mem);

    MonitorGraphSeries s_gpu = { &win->hist->gpu_busy, 0.706, 0.0, 0.620, 0.16, 1.3 };
    monitor_graph_set_max(win->tile_graphs[MON_METRIC_GPU], 100.0);
    monitor_graph_set_series(win->tile_graphs[MON_METRIC_GPU], 1, &s_gpu);

    MonitorGraphSeries s_dsk = { &win->hist->disk_read, 0.451, 0.788, 0.569, 0.16, 1.3 };
    monitor_graph_set_auto_max(win->tile_graphs[MON_METRIC_DISK], 10.0);
    monitor_graph_set_series(win->tile_graphs[MON_METRIC_DISK], 1, &s_dsk);

    monitor_graph_set_auto_max(win->tile_graphs[MON_METRIC_NET], 1.0);

    MonitorGraphSeries s_thm = { &win->hist->temp_peak, 1.0, 0.420, 0.420, 0.16, 1.3 };
    monitor_graph_set_max(win->tile_graphs[MON_METRIC_THERM], 105.0);
    monitor_graph_set_series(win->tile_graphs[MON_METRIC_THERM], 1, &s_thm);

    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(rail_scroll), win->perf_rail);

    /* Right detail stack */
    GtkWidget *det_scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(det_scroll),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_hexpand(det_scroll, TRUE);
    gtk_widget_set_vexpand(det_scroll, TRUE);

    win->perf_detail_stack = gtk_stack_new();
    gtk_stack_set_transition_type(GTK_STACK(win->perf_detail_stack), GTK_STACK_TRANSITION_TYPE_NONE);
    gtk_stack_add_named(GTK_STACK(win->perf_detail_stack), build_cpu_page(win), "cpu");
    gtk_stack_add_named(GTK_STACK(win->perf_detail_stack), build_mem_page(win), "mem");
    gtk_stack_add_named(GTK_STACK(win->perf_detail_stack), build_gpu_page(win), "gpu");
    gtk_stack_add_named(GTK_STACK(win->perf_detail_stack), build_disk_page(win), "disk");
    gtk_stack_add_named(GTK_STACK(win->perf_detail_stack), build_net_page(win), "net");
    gtk_stack_add_named(GTK_STACK(win->perf_detail_stack), build_therm_page(win), "therm");
    gtk_stack_set_visible_child_name(GTK_STACK(win->perf_detail_stack), "cpu");

    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(det_scroll), win->perf_detail_stack);

    gtk_box_append(GTK_BOX(root), rail_scroll);
    gtk_box_append(GTK_BOX(root), det_scroll);
    return root;
}

void
monitor_perf_update(KajoMonitorWindow *win, const MonitorSnapshot *s)
{
    if (!win || win->disposed || !s)
        return;

    /* Pick default net interface if unset */
    if (!win->selected_net_if && s->nets->len > 0) {
        const MonitorNetIf *first = g_ptr_array_index(s->nets, 0);
        for (guint i = 0; i < s->nets->len; i++) {
            const MonitorNetIf *ni = g_ptr_array_index(s->nets, i);
            if (ni->up) {
                first = ni;
                break;
            }
        }
        win->selected_net_if = g_strdup(first->name);
    }

    const MonitorNetIf *active_net = NULL;
    if (win->selected_net_if) {
        for (guint i = 0; i < s->nets->len; i++) {
            const MonitorNetIf *ni = g_ptr_array_index(s->nets, i);
            if (g_strcmp0(ni->name, win->selected_net_if) == 0) {
                active_net = ni;
                break;
            }
        }
    }
    if (!active_net && s->nets->len > 0)
        active_net = g_ptr_array_index(s->nets, 0);

    double peak_t = monitor_ring_last(&win->hist->temp_peak);

    /* Update rail tiles */
    g_autofree char *t0v = g_strdup_printf("%.0f%%  %.2f GHz", s->cpu_total_pct, s->avg_ghz);
    g_autofree char *t0s = s->has_pkg_watts
        ? g_strdup_printf("%.0f°C • %.1fW", peak_t, s->pkg_watts)
        : g_strdup_printf("%d cores", s->num_cores);
    gtk_label_set_text(GTK_LABEL(win->tile_vals[MON_METRIC_CPU]), t0v);
    gtk_label_set_text(GTK_LABEL(win->tile_subs[MON_METRIC_CPU]), t0s);

    g_autofree char *t1v = g_strdup_printf("%.1f / %.0f GiB", s->mem_used_gb, s->mem_total_gb);
    g_autofree char *t1s = g_strdup_printf("%.0f%% • ZRAM %.1fG", s->mem_pct, s->zram_used_gb);
    gtk_label_set_text(GTK_LABEL(win->tile_vals[MON_METRIC_MEM]), t1v);
    gtk_label_set_text(GTK_LABEL(win->tile_subs[MON_METRIC_MEM]), t1s);

    if (s->gpu.available && s->gpu.has_busy) {
        g_autofree char *gv = g_strdup_printf("%.0f%%", s->gpu.busy_pct);
        gtk_label_set_text(GTK_LABEL(win->tile_vals[MON_METRIC_GPU]), gv);
    } else if (s->gpu.available && s->gpu.has_clock) {
        g_autofree char *gv = g_strdup_printf("%d MHz", s->gpu.clock_mhz);
        gtk_label_set_text(GTK_LABEL(win->tile_vals[MON_METRIC_GPU]), gv);
    } else {
        gtk_label_set_text(GTK_LABEL(win->tile_vals[MON_METRIC_GPU]), "N/A");
    }
    if (s->gpu.has_vram) {
        g_autofree char *gs = g_strdup_printf("VRAM %.1f/%.0fG", s->gpu.vram_used_gb, s->gpu.vram_total_gb);
        gtk_label_set_text(GTK_LABEL(win->tile_subs[MON_METRIC_GPU]), gs);
    } else {
        gtk_label_set_text(GTK_LABEL(win->tile_subs[MON_METRIC_GPU]),
                           s->gpu.name ? s->gpu.name : "No sysfs counter");
    }

    g_autofree char *t3v = g_strdup_printf("%.0f%% active", s->disk_active_pct);
    g_autofree char *t3s = g_strdup_printf("R %.1f / W %.1f MB/s", s->disk_read_mb_s, s->disk_write_mb_s);
    gtk_label_set_text(GTK_LABEL(win->tile_vals[MON_METRIC_DISK]), t3v);
    gtk_label_set_text(GTK_LABEL(win->tile_subs[MON_METRIC_DISK]), t3s);

    if (active_net) {
        g_autofree char *nv = g_strdup_printf("RX %.2f MB/s", active_net->rx_mb_s);
        g_autofree char *ns = g_strdup_printf("%s • TX %.2f", active_net->name, active_net->tx_mb_s);
        gtk_label_set_text(GTK_LABEL(win->tile_vals[MON_METRIC_NET]), nv);
        gtk_label_set_text(GTK_LABEL(win->tile_subs[MON_METRIC_NET]), ns);
        MonitorNetRingPair *rp = g_hash_table_lookup(win->hist->net_rings, active_net->name);
        if (rp) {
            MonitorGraphSeries ns1 = { &rp->rx, 1.0, 0.549, 0.0, 0.16, 1.3 };
            monitor_graph_set_series(win->tile_graphs[MON_METRIC_NET], 1, &ns1);
            MonitorGraphSeries ns2[2] = {
                { &rp->rx, 1.0, 0.549, 0.0, 0.16, 1.5 },
                { &rp->tx, 0.0, 0.847, 0.941, 0.0, 1.3 },
            };
            monitor_graph_set_series(win->net_main_graph, 2, ns2);
        }
    }

    g_autofree char *t5v = s->has_pkg_watts
        ? g_strdup_printf("%.0f°C • %.1fW", peak_t, s->pkg_watts)
        : g_strdup_printf("%.0f°C", peak_t);
    g_autofree char *t5s = s->has_battery
        ? g_strdup_printf("BAT %d%%", s->bat_pct)
        : "AC / Desktop";
    gtk_label_set_text(GTK_LABEL(win->tile_vals[MON_METRIC_THERM]), t5v);
    gtk_label_set_text(GTK_LABEL(win->tile_subs[MON_METRIC_THERM]), t5s);

    for (int i = 0; i < MON_METRIC_COUNT; i++)
        monitor_graph_queue_draw(win->tile_graphs[i]);

    /* Update active detail page */
    switch (win->active_metric) {
    case MON_METRIC_CPU: {
        g_autofree char *sub = g_strdup_printf("%s • %d threads • governor: %s",
                                               s->cpu_model ? s->cpu_model : "CPU",
                                               s->num_cores,
                                               s->governor ? s->governor : "—");
        gtk_label_set_text(GTK_LABEL(win->cpu_model_lbl), sub);
        g_autofree char *leg = g_strdup_printf("TOTAL %.1f%%   KERNEL %.1f%%",
                                               s->cpu_total_pct, s->cpu_kernel_pct);
        gtk_label_set_text(GTK_LABEL(win->cpu_leg_lbl), leg);

        ensure_core_widgets(win, s->num_cores);
        for (int i = 0; i < s->num_cores && i < win->cpu_core_widgets_n; i++) {
            g_autofree char *cid = g_strdup_printf("C%d", i);
            g_autofree char *cval = g_strdup_printf("%.2f GHz • %.0f%%",
                                                    s->core_ghz[i], s->core_pct[i]);
            gtk_label_set_text(GTK_LABEL(win->cpu_core_id_lbls[i]), cid);
            gtk_label_set_text(GTK_LABEL(win->cpu_core_val_lbls[i]), cval);
            gtk_level_bar_set_value(GTK_LEVEL_BAR(win->cpu_core_bars[i]), s->core_pct[i]);
            gtk_widget_remove_css_class(win->cpu_core_bars[i], "mon-bar-med");
            gtk_widget_remove_css_class(win->cpu_core_bars[i], "mon-bar-high");
            if (s->core_pct[i] >= 75.0)
                gtk_widget_add_css_class(win->cpu_core_bars[i], "mon-bar-high");
            else if (s->core_pct[i] >= 45.0)
                gtk_widget_add_css_class(win->cpu_core_bars[i], "mon-bar-med");
            g_autofree char *ll = g_strdup_printf("CPU %d  %.0f%%", i, s->core_pct[i]);
            gtk_label_set_text(GTK_LABEL(win->cpu_lp_lbls[i]), ll);
            if (win->cpu_logical_view)
                monitor_graph_queue_draw(win->cpu_lp_graphs[i]);
        }
        if (!win->cpu_logical_view)
            monitor_graph_queue_draw(win->cpu_main_graph);

        g_autofree char *u = g_strdup_printf("%.1f%%", s->cpu_total_pct);
        g_autofree char *u_sub = g_strdup_printf("Kernel %.1f%%", s->cpu_kernel_pct);
        g_autofree char *ck = g_strdup_printf("%.2f GHz", s->avg_ghz);
        g_autofree char *ck_sub = g_strdup_printf("Max %.2f GHz", s->max_ghz);
        g_autofree char *tp = s->has_pkg_watts
            ? g_strdup_printf("%.0f°C / %.1fW", peak_t, s->pkg_watts)
            : g_strdup_printf("%.0f°C", peak_t);
        g_autofree char *pt = g_strdup_printf("%d", s->proc_count);
        g_autofree char *pt_sub = g_strdup_printf("%d threads", s->thread_count);
        gtk_label_set_text(GTK_LABEL(win->cpu_stat_util), u);
        gtk_label_set_text(GTK_LABEL(win->cpu_stat_util_sub), u_sub);
        gtk_label_set_text(GTK_LABEL(win->cpu_stat_clk), ck);
        gtk_label_set_text(GTK_LABEL(win->cpu_stat_clk_sub), ck_sub);
        gtk_label_set_text(GTK_LABEL(win->cpu_stat_temp), tp);
        gtk_label_set_text(GTK_LABEL(win->cpu_stat_temp_sub),
                           s->has_pkg_watts ? "RAPL + hwmon" : "hwmon sensor");
        gtk_label_set_text(GTK_LABEL(win->cpu_stat_procs), pt);
        gtk_label_set_text(GTK_LABEL(win->cpu_stat_procs_sub), pt_sub);
        break;
    }
    case MON_METRIC_MEM: {
        g_autofree char *mb = g_strdup_printf("%.1f / %.0f GiB (%.0f%%)",
                                              s->mem_used_gb, s->mem_total_gb, s->mem_pct);
        gtk_label_set_text(GTK_LABEL(win->mem_badge_lbl), mb);
        double zram_gb = CLAMP(s->zram_used_gb, 0.0, s->mem_used_gb);
        double active_gb = MAX(0.0, s->mem_used_gb - zram_gb);
        double reclaim_cache_gb = CLAMP(s->mem_cache_gb, 0.0, s->mem_available_gb);
        double reclaim_buf_gb = CLAMP(s->mem_buffers_gb, 0.0,
                                      MAX(0.0, s->mem_available_gb - reclaim_cache_gb));
        double free_gb = MAX(0.0, s->mem_total_gb - active_gb - zram_gb - reclaim_cache_gb - reclaim_buf_gb);
        g_autofree char *cl = g_strdup_printf(
            "ACTIVE %.1fG • ZRAM %.1fG • RECLAIM %.1fG • BUF %.1fG • FREE %.1fG",
            active_gb, zram_gb, reclaim_cache_gb, reclaim_buf_gb, free_gb);
        gtk_label_set_text(GTK_LABEL(win->mem_comp_lbl), cl);
        gtk_widget_queue_draw(win->mem_comp_area);
        monitor_graph_queue_draw(win->mem_main_graph);

        g_autofree char *u = g_strdup_printf("%.2f GiB", s->mem_used_gb);
        g_autofree char *a = g_strdup_printf("%.2f GiB", s->mem_available_gb);
        g_autofree char *z = s->zram_orig_gb > 0.01
            ? g_strdup_printf("%.2f GiB", s->zram_used_gb)
            : g_strdup_printf("%.2f / %.1fG", s->swap_used_gb, s->swap_total_gb);
        g_autofree char *z_sub = s->zram_orig_gb > 0.01
            ? g_strdup_printf("Ratio %.1f:1", s->zram_orig_gb / MAX(0.01, s->zram_used_gb))
            : g_strdup("Swap file/part");
        g_autofree char *cb = g_strdup_printf("%.2f GiB", s->mem_cache_gb);
        g_autofree char *cb_sub = g_strdup_printf("%.1fG recl • %.1fG buf",
                                                  reclaim_cache_gb, s->mem_buffers_gb);
        gtk_label_set_text(GTK_LABEL(win->mem_stat_used), u);
        gtk_label_set_text(GTK_LABEL(win->mem_stat_used_sub), "Active + slab");
        gtk_label_set_text(GTK_LABEL(win->mem_stat_avail), a);
        gtk_label_set_text(GTK_LABEL(win->mem_stat_avail_sub), "Reclaimable");
        gtk_label_set_text(GTK_LABEL(win->mem_stat_zram), z);
        gtk_label_set_text(GTK_LABEL(win->mem_stat_zram_sub), z_sub);
        gtk_label_set_text(GTK_LABEL(win->mem_stat_cache), cb);
        gtk_label_set_text(GTK_LABEL(win->mem_stat_cache_sub), cb_sub);
        break;
    }
    case MON_METRIC_GPU: {
        gtk_label_set_text(GTK_LABEL(win->gpu_sub_lbl),
                           s->gpu.available && s->gpu.name ? s->gpu.name
                                                           : "No GPU busy counter exposed on this host");
        g_autofree char *gb = s->gpu.has_busy ? g_strdup_printf("%.0f%%", s->gpu.busy_pct) : g_strdup("N/A");
        gtk_label_set_text(GTK_LABEL(win->gpu_badge_lbl), gb);
        gtk_label_set_text(GTK_LABEL(win->gpu_stat_busy), gb);
        gtk_label_set_text(GTK_LABEL(win->gpu_stat_busy_sub),
                           s->gpu.has_busy ? "DRM sysfs" : "Counter unavailable");
        g_autofree char *vr = s->gpu.has_vram
            ? g_strdup_printf("%.2f / %.1fG", s->gpu.vram_used_gb, s->gpu.vram_total_gb) : g_strdup("N/A");
        g_autofree char *ck = s->gpu.has_clock ? g_strdup_printf("%d MHz", s->gpu.clock_mhz) : g_strdup("N/A");
        g_autofree char *tm = s->gpu.has_temp ? g_strdup_printf("%.0f°C", s->gpu.temp_c) : g_strdup("N/A");
        gtk_label_set_text(GTK_LABEL(win->gpu_stat_vram), vr);
        gtk_label_set_text(GTK_LABEL(win->gpu_stat_vram_sub),
                           s->gpu.has_vram ? "Dedicated VRAM" : "Unified / N/A");
        gtk_label_set_text(GTK_LABEL(win->gpu_stat_clk), ck);
        gtk_label_set_text(GTK_LABEL(win->gpu_stat_clk_sub),
                           s->gpu.has_clock ? "Engine clock" : "Not exposed");
        gtk_label_set_text(GTK_LABEL(win->gpu_stat_temp), tm);
        gtk_label_set_text(GTK_LABEL(win->gpu_stat_temp_sub),
                           s->gpu.has_temp ? "hwmon edge" : "Not exposed");
        monitor_graph_queue_draw(win->gpu_main_graph);
        break;
    }
    case MON_METRIC_DISK: {
        gtk_label_set_text(GTK_LABEL(win->disk_sub_lbl),
                           s->disk_device_label ? s->disk_device_label : "Block I/O");
        g_autofree char *db = g_strdup_printf("%.0f%% ACTIVE", s->disk_active_pct);
        gtk_label_set_text(GTK_LABEL(win->disk_badge_lbl), db);
        g_autofree char *dl = g_strdup_printf("READ %.2f MB/s   WRITE %.2f MB/s",
                                              s->disk_read_mb_s, s->disk_write_mb_s);
        gtk_label_set_text(GTK_LABEL(win->disk_leg_lbl), dl);
        monitor_graph_queue_draw(win->disk_main_graph);

        clear_box_children(win->disk_mounts_box);
        for (guint i = 0; i < s->disks->len; i++) {
            const MonitorDisk *d = g_ptr_array_index(s->disks, i);
            GtkWidget *row = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
            gtk_widget_add_css_class(row, "mon-meter-row");
            GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
            g_autofree char *left = g_strdup_printf("%s  (%s • %s)", d->mount_dir, d->fs_type, d->dev_name);
            g_autofree char *right = g_strdup_printf("%.1f / %.1f GiB (%d%%)", d->used_gb, d->total_gb, d->pct);
            GtkWidget *ll = gtk_label_new(left);
            gtk_label_set_xalign(GTK_LABEL(ll), 0.0f);
            gtk_label_set_ellipsize(GTK_LABEL(ll), PANGO_ELLIPSIZE_END);
            gtk_widget_set_hexpand(ll, TRUE);
            GtkWidget *rl = gtk_label_new(right);
            gtk_label_set_xalign(GTK_LABEL(rl), 1.0f);
            gtk_box_append(GTK_BOX(top), ll);
            gtk_box_append(GTK_BOX(top), rl);
            GtkWidget *bar = gtk_level_bar_new_for_interval(0.0, 100.0);
            gtk_level_bar_set_value(GTK_LEVEL_BAR(bar), (double)d->pct);
            gtk_widget_add_css_class(bar, "mon-core-bar");
            if (d->pct >= 90)
                gtk_widget_add_css_class(bar, "mon-bar-high");
            else if (d->pct >= 75)
                gtk_widget_add_css_class(bar, "mon-bar-med");
            gtk_box_append(GTK_BOX(row), top);
            gtk_box_append(GTK_BOX(row), bar);
            gtk_box_append(GTK_BOX(win->disk_mounts_box), row);
        }
        break;
    }
    case MON_METRIC_NET: {
        clear_box_children(win->net_if_box);
        for (guint i = 0; i < s->nets->len; i++) {
            const MonitorNetIf *ni = g_ptr_array_index(s->nets, i);
            GtkWidget *b = gtk_button_new_with_label(ni->name);
            gtk_widget_set_focus_on_click(b, FALSE);
            gtk_widget_add_css_class(b, "kajo-tool-btn");
            gtk_widget_add_css_class(b, "compact");
            if (active_net && g_strcmp0(ni->name, active_net->name) == 0)
                gtk_widget_add_css_class(b, "active");
            g_object_set_data_full(G_OBJECT(b), "ifname", g_strdup(ni->name), g_free);
            g_signal_connect(b, "clicked", G_CALLBACK(on_net_if_clicked), win);
            gtk_box_append(GTK_BOX(win->net_if_box), b);
        }
        if (active_net) {
            gtk_label_set_text(GTK_LABEL(win->net_stat_if), active_net->name);
            gtk_label_set_text(GTK_LABEL(win->net_stat_if_sub), "Active link");
            gtk_label_set_text(GTK_LABEL(win->net_stat_status), active_net->up ? "UP" : "DOWN");
            gtk_label_set_text(GTK_LABEL(win->net_stat_status_sub),
                               active_net->up ? "Carrier online" : "Link down");
            gtk_label_set_text(GTK_LABEL(win->net_stat_ip), active_net->ip_addr ? active_net->ip_addr : "—");
            gtk_label_set_text(GTK_LABEL(win->net_stat_ip_sub),
                               active_net->ip_addr ? "Assigned IPv4" : "No address");
            g_autofree char *rt = g_strdup_printf("↓%.2f ↑%.2f MB/s",
                                                  active_net->rx_mb_s, active_net->tx_mb_s);
            gtk_label_set_text(GTK_LABEL(win->net_stat_rate), rt);
            gtk_label_set_text(GTK_LABEL(win->net_stat_rate_sub), "Current rate");
            g_autofree char *nl = g_strdup_printf("RX %.2f MB/s   TX %.2f MB/s",
                                                  active_net->rx_mb_s, active_net->tx_mb_s);
            gtk_label_set_text(GTK_LABEL(win->net_leg_lbl), nl);
            monitor_graph_queue_draw(win->net_main_graph);
        } else {
            gtk_label_set_text(GTK_LABEL(win->net_stat_if), "NONE");
            gtk_label_set_text(GTK_LABEL(win->net_stat_if_sub), "No active link");
            gtk_label_set_text(GTK_LABEL(win->net_stat_status), "OFFLINE");
            gtk_label_set_text(GTK_LABEL(win->net_stat_status_sub), "No interfaces");
            gtk_label_set_text(GTK_LABEL(win->net_stat_ip), "—");
            gtk_label_set_text(GTK_LABEL(win->net_stat_ip_sub), "No address");
            gtk_label_set_text(GTK_LABEL(win->net_stat_rate), "—");
            gtk_label_set_text(GTK_LABEL(win->net_stat_rate_sub), "No traffic");
        }
        break;
    }
    case MON_METRIC_THERM: {
        g_autofree char *tb = g_strdup_printf("%.0f°C", peak_t);
        gtk_label_set_text(GTK_LABEL(win->therm_badge_lbl), tb);
        monitor_graph_queue_draw(win->therm_main_graph);

        clear_box_children(win->therm_fans_box);
        for (guint i = 0; i < s->fans->len; i++) {
            const MonitorFan *f = g_ptr_array_index(s->fans, i);
            GtkWidget *row = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
            gtk_widget_add_css_class(row, "mon-meter-row");
            GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
            GtkWidget *ll = gtk_label_new(f->label);
            gtk_label_set_xalign(GTK_LABEL(ll), 0.0f);
            gtk_widget_set_hexpand(ll, TRUE);
            g_autofree char *rr = g_strdup_printf("%d RPM", f->rpm);
            GtkWidget *rl = gtk_label_new(rr);
            gtk_box_append(GTK_BOX(top), ll);
            gtk_box_append(GTK_BOX(top), rl);
            GtkWidget *bar = gtk_level_bar_new_for_interval(0.0, 6000.0);
            gtk_level_bar_set_value(GTK_LEVEL_BAR(bar), (double)CLAMP(f->rpm, 0, 6000));
            gtk_widget_add_css_class(bar, "mon-core-bar");
            gtk_box_append(GTK_BOX(row), top);
            gtk_box_append(GTK_BOX(row), bar);
            gtk_box_append(GTK_BOX(win->therm_fans_box), row);
        }

        g_autofree char *pw = s->has_pkg_watts ? g_strdup_printf("%.1f W", s->pkg_watts) : g_strdup("N/A");
        g_autofree char *bt = s->has_battery
            ? g_strdup_printf("%d%% (%s)", s->bat_pct, s->bat_status ? s->bat_status : "")
            : g_strdup("N/A");
        g_autofree char *br = s->has_battery && s->bat_watts > 0.01
            ? g_strdup_printf("%.1f W", s->bat_watts) : g_strdup("N/A");
        gtk_label_set_text(GTK_LABEL(win->therm_stat_pkg), pw);
        gtk_label_set_text(GTK_LABEL(win->therm_stat_pkg_sub),
                           s->has_pkg_watts ? "RAPL energy" : "Not exposed");
        gtk_label_set_text(GTK_LABEL(win->therm_stat_bat), bt);
        gtk_label_set_text(GTK_LABEL(win->therm_stat_bat_sub),
                           s->has_battery ? "Power supply" : "AC / Desktop");
        gtk_label_set_text(GTK_LABEL(win->therm_stat_rate), br);
        gtk_label_set_text(GTK_LABEL(win->therm_stat_rate_sub),
                           s->has_battery && s->bat_watts > 0.01 ? "Live draw" : "Idle / Full");
        gtk_label_set_text(GTK_LABEL(win->therm_stat_peak), tb);
        gtk_label_set_text(GTK_LABEL(win->therm_stat_peak_sub), "Highest sensor");
        break;
    }
    default:
        break;
    }
}

void
monitor_perf_apply_tier(KajoMonitorWindow *win, KajoColTier tier)
{
    if (!win || !win->perf_root || !win->perf_rail)
        return;
    GtkWidget *rail_scroll = win->perf_rail_scroll;
    gboolean compact = (tier <= KAJO_COL_M);
    gtk_orientable_set_orientation(GTK_ORIENTABLE(win->perf_root),
                                   compact ? GTK_ORIENTATION_VERTICAL : GTK_ORIENTATION_HORIZONTAL);
    gtk_orientable_set_orientation(GTK_ORIENTABLE(win->perf_rail),
                                   compact ? GTK_ORIENTATION_HORIZONTAL : GTK_ORIENTATION_VERTICAL);
    if (rail_scroll) {
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(rail_scroll),
                                       compact ? GTK_POLICY_AUTOMATIC : GTK_POLICY_NEVER,
                                       compact ? GTK_POLICY_NEVER : GTK_POLICY_AUTOMATIC);
        gtk_widget_set_size_request(rail_scroll, compact ? -1 : 228, -1);
        gtk_widget_set_visible(rail_scroll, win->perf_rail_visible);
    }
    for (int i = 0; i < MON_METRIC_COUNT; i++) {
        gtk_widget_set_visible(monitor_graph_get_widget(win->tile_graphs[i]), !compact);
        gtk_widget_set_visible(win->tile_subs[i], !compact);
        gtk_widget_set_size_request(win->tile_btns[i], compact ? 116 : -1, -1);
    }
    if (compact)
        gtk_widget_add_css_class(win->perf_root, "mon-compact");
    else
        gtk_widget_remove_css_class(win->perf_root, "mon-compact");
}

void
monitor_perf_set_metric(KajoMonitorWindow *win, const char *metric)
{
    if (!win || !metric)
        return;
    MonitorMetricId id = MON_METRIC_CPU;
    if (g_strcmp0(metric, "mem") == 0 || g_strcmp0(metric, "memory") == 0)
        id = MON_METRIC_MEM;
    else if (g_strcmp0(metric, "gpu") == 0)
        id = MON_METRIC_GPU;
    else if (g_strcmp0(metric, "disk") == 0)
        id = MON_METRIC_DISK;
    else if (g_strcmp0(metric, "net") == 0 || g_strcmp0(metric, "network") == 0)
        id = MON_METRIC_NET;
    else if (g_strcmp0(metric, "therm") == 0 || g_strcmp0(metric, "thermals") == 0)
        id = MON_METRIC_THERM;

    if (win->tile_btns[id])
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(win->tile_btns[id]), TRUE);
}

void
monitor_perf_toggle_rail(KajoMonitorWindow *win)
{
    if (!win || !win->perf_rail)
        return;
    win->perf_rail_visible = !win->perf_rail_visible;
    if (win->perf_rail_scroll)
        gtk_widget_set_visible(win->perf_rail_scroll, win->perf_rail_visible);
}

void
monitor_perf_dispose(KajoMonitorWindow *win)
{
    for (int i = 0; i < MON_METRIC_COUNT; i++)
        g_clear_pointer(&win->tile_graphs[i], monitor_graph_free);
    g_clear_pointer(&win->cpu_main_graph, monitor_graph_free);
    for (int i = 0; i < win->cpu_core_widgets_n; i++)
        g_clear_pointer(&win->cpu_lp_graphs[i], monitor_graph_free);
    g_clear_pointer(&win->mem_main_graph, monitor_graph_free);
    g_clear_pointer(&win->gpu_main_graph, monitor_graph_free);
    g_clear_pointer(&win->disk_main_graph, monitor_graph_free);
    g_clear_pointer(&win->net_main_graph, monitor_graph_free);
    g_clear_pointer(&win->therm_main_graph, monitor_graph_free);
}
