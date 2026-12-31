#include "monitor_graph.h"
#include <math.h>
#include <string.h>

struct _MonitorGraph {
    GtkWidget          *area;
    int                 grid_y;
    int                 grid_x;
    double              max_val;
    gboolean            auto_max;
    double              min_ceiling;
    int                 n_series;
    MonitorGraphSeries  series[MONITOR_GRAPH_MAX_SERIES];
    int                 hover_idx;
    MonitorGraphHoverFunc hover_cb;
    gpointer            hover_data;
};

static double
compute_max(const MonitorGraph *g)
{
    if (!g->auto_max)
        return g->max_val > 0.0 ? g->max_val : 100.0;

    double hi = g->min_ceiling > 0.0 ? g->min_ceiling : 1.0;
    for (int s = 0; s < g->n_series; s++) {
        const MonitorRing *r = g->series[s].ring;
        if (!r)
            continue;
        int n = monitor_ring_count(r);
        for (int i = 0; i < n; i++) {
            double v = monitor_ring_get(r, i);
            if (v > hi)
                hi = v;
        }
    }
    return hi * 1.15;
}

static void
on_draw(GtkDrawingArea *area G_GNUC_UNUSED,
        cairo_t        *cr,
        int             w,
        int             h,
        gpointer        user_data)
{
    MonitorGraph *g = user_data;
    if (w <= 2 || h <= 2)
        return;

    /* Crisp dark well background */
    cairo_set_source_rgb(cr, 0.063, 0.063, 0.063);
    cairo_rectangle(cr, 0, 0, w, h);
    cairo_fill(cr);

    /* Subtle grid lines */
    cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.065);
    cairo_set_line_width(cr, 1.0);
    for (int i = 1; i < g->grid_y; i++) {
        double y = floor((double)h * (double)i / (double)g->grid_y) + 0.5;
        cairo_move_to(cr, 0, y);
        cairo_line_to(cr, w, y);
    }
    for (int i = 1; i < g->grid_x; i++) {
        double x = floor((double)w * (double)i / (double)g->grid_x) + 0.5;
        cairo_move_to(cr, x, 0);
        cairo_line_to(cr, x, h);
    }
    cairo_stroke(cr);

    double max_v = compute_max(g);
    for (int s = 0; s < g->n_series; s++) {
        const MonitorGraphSeries *ser = &g->series[s];
        const MonitorRing *r = ser->ring;
        if (!r)
            continue;
        int n = monitor_ring_count(r);
        if (n < 2)
            continue;

        double step = (double)w / (double)(MONITOR_RING_CAP - 1);
        int offset = MONITOR_RING_CAP - n;

        cairo_new_path(cr);
        for (int i = 0; i < n; i++) {
            double v = CLAMP(monitor_ring_get(r, i) / max_v, 0.0, 1.0);
            double x = (double)(offset + i) * step;
            double y = (double)h - v * ((double)h - 2.0) - 1.0;
            if (i == 0)
                cairo_move_to(cr, x, y);
            else
                cairo_line_to(cr, x, y);
        }

        if (ser->fill_alpha > 0.0) {
            cairo_path_t *line_path = cairo_copy_path(cr);
            cairo_line_to(cr, (double)w, (double)h);
            cairo_line_to(cr, (double)offset * step, (double)h);
            cairo_close_path(cr);
            cairo_set_source_rgba(cr, ser->r, ser->g, ser->b, ser->fill_alpha);
            cairo_fill(cr);
            cairo_append_path(cr, line_path);
            cairo_path_destroy(line_path);
        }

        cairo_set_source_rgb(cr, ser->r, ser->g, ser->b);
        cairo_set_line_width(cr, ser->line_width > 0.0 ? ser->line_width : 1.5);
        cairo_stroke(cr);
    }

    if (g->hover_idx >= 0 && g->hover_idx < MONITOR_RING_CAP) {
        double x = floor((double)g->hover_idx * (double)w / (double)(MONITOR_RING_CAP - 1)) + 0.5;
        double dash[2] = { 3.0, 3.0 };
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.35);
        cairo_set_line_width(cr, 1.0);
        cairo_set_dash(cr, dash, 2, 0.0);
        cairo_move_to(cr, x, 0);
        cairo_line_to(cr, x, h);
        cairo_stroke(cr);
        cairo_set_dash(cr, NULL, 0, 0.0);
    }
}

static void
on_motion(GtkEventControllerMotion *ctrl G_GNUC_UNUSED,
          double                    x,
          double                    y G_GNUC_UNUSED,
          gpointer                  user_data)
{
    MonitorGraph *g = user_data;
    if (!g || !g->hover_cb)
        return;
    int w = gtk_widget_get_width(g->area);
    if (w <= 1)
        return;
    int idx = (int)floor((x / (double)w) * (double)(MONITOR_RING_CAP - 1) + 0.5);
    idx = CLAMP(idx, 0, MONITOR_RING_CAP - 1);
    if (idx != g->hover_idx) {
        g->hover_idx = idx;
        g->hover_cb(idx, g->hover_data);
        gtk_widget_queue_draw(g->area);
    }
}

static void
on_leave(GtkEventControllerMotion *ctrl G_GNUC_UNUSED, gpointer user_data)
{
    MonitorGraph *g = user_data;
    if (!g)
        return;
    if (g->hover_idx != -1) {
        g->hover_idx = -1;
        if (g->hover_cb)
            g->hover_cb(-1, g->hover_data);
        gtk_widget_queue_draw(g->area);
    }
}

MonitorGraph *
monitor_graph_new(int width_req, int height_req, int grid_y, int grid_x)
{
    MonitorGraph *g = g_new0(MonitorGraph, 1);
    g->grid_y = MAX(0, grid_y);
    g->grid_x = MAX(0, grid_x);
    g->max_val = 100.0;
    g->hover_idx = -1;

    g->area = gtk_drawing_area_new();
    gtk_widget_set_size_request(g->area, width_req, height_req);
    gtk_widget_add_css_class(g->area, "mon-graph-area");
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(g->area), on_draw, g, NULL);

    GtkEventController *motion = gtk_event_controller_motion_new();
    g_signal_connect(motion, "motion", G_CALLBACK(on_motion), g);
    g_signal_connect(motion, "leave", G_CALLBACK(on_leave), g);
    gtk_widget_add_controller(g->area, motion);
    return g;
}

void
monitor_graph_free(MonitorGraph *g)
{
    g_free(g);
}

GtkWidget *
monitor_graph_get_widget(MonitorGraph *g)
{
    return g ? g->area : NULL;
}

void
monitor_graph_set_max(MonitorGraph *g, double max_val)
{
    if (!g)
        return;
    g->auto_max = FALSE;
    g->max_val = max_val > 0.0 ? max_val : 100.0;
}

void
monitor_graph_set_auto_max(MonitorGraph *g, double min_ceiling)
{
    if (!g)
        return;
    g->auto_max = TRUE;
    g->min_ceiling = min_ceiling > 0.0 ? min_ceiling : 1.0;
}

void
monitor_graph_set_series(MonitorGraph *g, int n_series, const MonitorGraphSeries *series)
{
    if (!g)
        return;
    int cnt = CLAMP(n_series, 0, MONITOR_GRAPH_MAX_SERIES);
    g->n_series = cnt;
    if (cnt > 0 && series)
        memcpy(g->series, series, (size_t)cnt * sizeof(MonitorGraphSeries));
}

void
monitor_graph_set_hover_cb(MonitorGraph *g, MonitorGraphHoverFunc cb, gpointer user_data)
{
    if (!g)
        return;
    g->hover_cb = cb;
    g->hover_data = user_data;
}

void
monitor_graph_queue_draw(MonitorGraph *g)
{
    if (g && g->area)
        gtk_widget_queue_draw(g->area);
}
