#ifndef KAJO_MONITOR_WINDOW_H
#define KAJO_MONITOR_WINDOW_H

#include <gtk/gtk.h>

G_BEGIN_DECLS

#define KAJO_TYPE_MONITOR_WINDOW (kajo_monitor_window_get_type())
G_DECLARE_FINAL_TYPE(KajoMonitorWindow, kajo_monitor_window, KAJO, MONITOR_WINDOW, GtkApplicationWindow)

KajoMonitorWindow *kajo_monitor_window_new(GtkApplication *app);

void kajo_monitor_window_set_tab(KajoMonitorWindow *win, const char *tab);
void kajo_monitor_window_set_metric(KajoMonitorWindow *win, const char *metric);
void kajo_monitor_window_open_inspector(KajoMonitorWindow *win);
void kajo_monitor_window_set_simulated_column_width(KajoMonitorWindow *win, int width_px);

G_END_DECLS

#endif /* KAJO_MONITOR_WINDOW_H */
