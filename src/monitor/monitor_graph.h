#ifndef KAJO_MONITOR_GRAPH_H
#define KAJO_MONITOR_GRAPH_H

#include <gtk/gtk.h>
#include "monitor_sys.h"

G_BEGIN_DECLS

#define MONITOR_GRAPH_MAX_SERIES 3

typedef struct {
    const MonitorRing *ring;
    double r, g, b;
    double fill_alpha; /* 0 = line only */
    double line_width;
} MonitorGraphSeries;

typedef void (*MonitorGraphHoverFunc)(int sample_idx, gpointer user_data);

typedef struct _MonitorGraph MonitorGraph;

MonitorGraph *monitor_graph_new(int width_req, int height_req, int grid_y, int grid_x);
void          monitor_graph_free(MonitorGraph *g);
GtkWidget    *monitor_graph_get_widget(MonitorGraph *g);

void monitor_graph_set_max(MonitorGraph *g, double max_val);
void monitor_graph_set_auto_max(MonitorGraph *g, double min_ceiling);
void monitor_graph_set_series(MonitorGraph             *g,
                              int                       n_series,
                              const MonitorGraphSeries *series);
void monitor_graph_set_hover_cb(MonitorGraph         *g,
                                MonitorGraphHoverFunc cb,
                                gpointer              user_data);
void monitor_graph_queue_draw(MonitorGraph *g);

G_END_DECLS

#endif /* KAJO_MONITOR_GRAPH_H */
