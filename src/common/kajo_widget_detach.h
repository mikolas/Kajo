#ifndef KAJO_WIDGET_DETACH_H
#define KAJO_WIDGET_DETACH_H

#include <gtk/gtk.h>

G_BEGIN_DECLS

/* Recursively disconnect every GObject signal handler bound to `data` on
 * `root`, all of its descendant widgets, all attached GtkEventControllers, and
 * any GtkScrolledWindow adjustments in the subtree.
 *
 * Call this during Phase 1 of two-phase window dispose (while child widgets
 * are still alive, before gtk_widget_dispose_template / parent_class->dispose)
 * so plain-C subview callbacks cannot fire during GTK4 widget teardown. */
static inline void
kajo_widget_disconnect_tree_by_data(GtkWidget *root, gpointer data)
{
    if (!root || !data)
        return;

    g_signal_handlers_disconnect_by_data(root, data);

    GListModel *ctrls = gtk_widget_observe_controllers(root);
    if (ctrls) {
        guint n = g_list_model_get_n_items(ctrls);
        for (guint i = 0; i < n; i++) {
            g_autoptr(GObject) ctrl = g_list_model_get_item(ctrls, i);
            if (ctrl)
                g_signal_handlers_disconnect_by_data(ctrl, data);
        }
        g_object_unref(ctrls);
    }

    if (GTK_IS_SCROLLED_WINDOW(root)) {
        GtkAdjustment *hadj = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(root));
        if (hadj)
            g_signal_handlers_disconnect_by_data(hadj, data);
        GtkAdjustment *vadj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(root));
        if (vadj)
            g_signal_handlers_disconnect_by_data(vadj, data);
    }

    for (GtkWidget *child = gtk_widget_get_first_child(root);
         child != NULL;
         child = gtk_widget_get_next_sibling(child)) {
        kajo_widget_disconnect_tree_by_data(child, data);
    }
}

G_END_DECLS

#endif /* KAJO_WIDGET_DETACH_H */
