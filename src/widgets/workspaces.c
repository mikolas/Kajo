#include <gtk/gtk.h>
#include <string.h>
#include "widget.h"
#include "../common/kajo_widget_detach.h"
#include "../compositor/compositor.h"
#include "../icons.h"

#define MAX_ICONS_PER_WORKSPACE 5
#define APP_ICON_SIZE 18

typedef struct {
    ShellWidget base;
    GtkWidget *box;           /* main horizontal container */
    GtkEventController *scroll_ctrl;
    ShellCompositor *compositor;
    gchar *last_fingerprint;
} WorkspacesWidget;

static void workspaces_rebuild(WorkspacesWidget *ws);

/* --- Icon resolution --- */

/* --- Click handlers --- */

static void
on_workspace_label_clicked(GtkButton *button, gpointer user_data)
{
    WorkspacesWidget *ws = user_data;
    guint64 workspace_id = (guint64)(guintptr)g_object_get_data(G_OBJECT(button), "workspace-id");

    if (ws->compositor != NULL) {
        shell_compositor_switch_workspace(ws->compositor, workspace_id);
    }
}

static void
on_app_icon_clicked(GtkButton *button, gpointer user_data)
{
    WorkspacesWidget *ws = user_data;
    guint64 window_id = (guint64)(guintptr)g_object_get_data(G_OBJECT(button), "window-id");

    if (ws->compositor != NULL) {
        shell_compositor_focus_window(ws->compositor, window_id);
    }
}

gchar *
workspaces_format_window_tooltip(ShellCompositor *compositor, guint64 window_id)
{
    if (!compositor)
        return NULL;

    const GArray *all_windows = shell_compositor_get_windows(compositor);
    if (!all_windows)
        return NULL;

    for (guint i = 0; i < all_windows->len; i++) {
        const CompositorWindow *win = &g_array_index(all_windows, CompositorWindow, i);
        if (win->id == window_id) {
            return g_strdup_printf(
                "%s — %s",
                win->app_id ? win->app_id : "Window",
                (win->title && *win->title) ? win->title : "Untitled");
        }
    }
    return NULL;
}

static gboolean
on_app_icon_query_tooltip(GtkWidget  *widget,
                          gint        x G_GNUC_UNUSED,
                          gint        y G_GNUC_UNUSED,
                          gboolean    keyboard_mode G_GNUC_UNUSED,
                          GtkTooltip *tooltip,
                          gpointer    user_data)
{
    WorkspacesWidget *ws = user_data;
    if (!ws || !ws->compositor)
        return FALSE;

    guint64 window_id = (guint64)(guintptr)g_object_get_data(G_OBJECT(widget), "window-id");
    g_autofree gchar *win_tt = workspaces_format_window_tooltip(ws->compositor, window_id);
    if (!win_tt)
        return FALSE;

    gtk_tooltip_set_text(tooltip, win_tt);
    return TRUE;
}

/* --- Scroll handler --- */

static gboolean
on_scroll(GtkEventControllerScroll *controller,
          gdouble dx, gdouble dy,
          gpointer user_data)
{
    (void)controller;
    (void)dx;
    WorkspacesWidget *ws = user_data;

    if (ws->compositor == NULL)
        return FALSE;

    const GArray *workspaces = shell_compositor_get_workspaces(ws->compositor);
    if (workspaces == NULL || workspaces->len == 0)
        return FALSE;

    /* Find currently focused workspace index */
    gint focused_idx = -1;
    for (guint i = 0; i < workspaces->len; i++) {
        const CompositorWorkspace *workspace = &g_array_index(workspaces, CompositorWorkspace, i);
        if (workspace->is_focused) {
            focused_idx = (gint)i;
            break;
        }
    }

    if (focused_idx < 0)
        return FALSE;

    /* Scroll up = previous, scroll down = next */
    gint target_idx;
    if (dy < 0) {
        target_idx = focused_idx - 1;
    } else if (dy > 0) {
        target_idx = focused_idx + 1;
    } else {
        return FALSE;
    }

    if (target_idx < 0 || target_idx >= (gint)workspaces->len)
        return FALSE;

    const CompositorWorkspace *target = &g_array_index(workspaces, CompositorWorkspace, target_idx);
    shell_compositor_switch_workspace(ws->compositor, target->id);

    return TRUE;
}

/* --- Rebuild --- */

static gchar *
build_workspaces_fingerprint(WorkspacesWidget *ws,
                             const GArray     *workspaces,
                             const guint      *sorted_indices,
                             GArray          **ws_windows,
                             gint              icon_sz)
{
    GString *fp = g_string_sized_new(256);
    g_string_append_printf(fp, "m=%d;sz=%d;n=%u;",
                           (int)ws->base.mode, icon_sz,
                           workspaces ? workspaces->len : 0);

    if (!workspaces)
        return g_string_free(fp, FALSE);

    for (guint si = 0; si < workspaces->len; si++) {
        const CompositorWorkspace *w =
            &g_array_index(workspaces, CompositorWorkspace, sorted_indices[si]);
        GArray *wins = ws_windows[si];
        guint win_count = wins ? wins->len : 0;
        const gchar *wname = w->name ? w->name : "";

        g_string_append_printf(fp,
            "W:%" G_GUINT64_FORMAT ":%u:%d%d%d:%zu:%s:%u[",
            w->id, (guint)w->idx,
            w->is_active ? 1 : 0,
            w->is_focused ? 1 : 0,
            w->is_urgent ? 1 : 0,
            strlen(wname), wname,
            win_count);

        guint show_count = MIN(win_count, MAX_ICONS_PER_WORKSPACE);
        for (guint j = 0; j < show_count; j++) {
            const CompositorWindow *win = &g_array_index(wins, CompositorWindow, j);
            const gchar *aid = win->app_id ? win->app_id : "";
            g_string_append_printf(fp, "%" G_GUINT64_FORMAT ":%zu:%s,",
                                   win->id, strlen(aid), aid);
        }
        g_string_append_c(fp, ']');
    }

    return g_string_free(fp, FALSE);
}

static void
clear_box_children(GtkWidget *box)
{
    GtkWidget *child = gtk_widget_get_first_child(box);
    while (child != NULL) {
        GtkWidget *next = gtk_widget_get_next_sibling(child);
        gtk_box_remove(GTK_BOX(box), child);
        child = next;
    }
}

static void
workspaces_rebuild(WorkspacesWidget *ws)
{
    const GArray *workspaces = (ws->compositor != NULL)
        ? shell_compositor_get_workspaces(ws->compositor)
        : NULL;

    if (workspaces == NULL || workspaces->len == 0) {
        if (g_strcmp0(ws->last_fingerprint, "empty") == 0)
            return;
        g_free(ws->last_fingerprint);
        ws->last_fingerprint = g_strdup("empty");

        clear_box_children(ws->box);
        GtkWidget *label = gtk_label_new("\xe2\x80\x94"); /* em dash */
        gtk_box_append(GTK_BOX(ws->box), label);
        return;
    }

    /* Sort workspace indices by idx for display order */
    guint *sorted_indices = g_new(guint, workspaces->len);
    for (guint i = 0; i < workspaces->len; i++)
        sorted_indices[i] = i;

    /* Simple insertion sort by workspace idx (small array, ~3-10 items) */
    for (guint i = 1; i < workspaces->len; i++) {
        guint key = sorted_indices[i];
        const CompositorWorkspace *key_ws = &g_array_index(workspaces, CompositorWorkspace, key);
        gint j = (gint)i - 1;
        while (j >= 0) {
            const CompositorWorkspace *cmp_ws = &g_array_index(workspaces, CompositorWorkspace, sorted_indices[j]);
            if (cmp_ws->idx <= key_ws->idx) break;
            sorted_indices[j + 1] = sorted_indices[j];
            j--;
        }
        sorted_indices[j + 1] = key;
    }

    /* Fetch windows per workspace once for both fingerprinting and potential rebuild */
    GArray **ws_windows = g_new0(GArray *, workspaces->len);
    for (guint si = 0; si < workspaces->len; si++) {
        const CompositorWorkspace *workspace =
            &g_array_index(workspaces, CompositorWorkspace, sorted_indices[si]);
        ws_windows[si] = shell_compositor_get_windows_for_workspace(
            ws->compositor, workspace->id);
    }

    gint cfg_sz = shell_widget_get_icon_size((ShellWidget *)ws);
    gint icon_sz = MIN(APP_ICON_SIZE, cfg_sz);

    gchar *fp = build_workspaces_fingerprint(ws, workspaces, sorted_indices, ws_windows, icon_sz);
    if (g_strcmp0(ws->last_fingerprint, fp) == 0) {
        g_free(fp);
        for (guint si = 0; si < workspaces->len; si++) {
            if (ws_windows[si])
                g_array_free(ws_windows[si], TRUE);
        }
        g_free(ws_windows);
        g_free(sorted_indices);
        return;
    }

    g_free(ws->last_fingerprint);
    ws->last_fingerprint = fp;

    /* Remove all existing children */
    clear_box_children(ws->box);

    for (guint si = 0; si < workspaces->len; si++) {
        guint i = sorted_indices[si];
        const CompositorWorkspace *workspace = &g_array_index(workspaces, CompositorWorkspace, i);

        /* Create workspace sub-box */
        GtkWidget *workspace_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
        gtk_widget_set_valign(workspace_box, GTK_ALIGN_CENTER);
        gtk_widget_add_css_class(workspace_box, "workspace");

        if (workspace->is_active)
            gtk_widget_add_css_class(workspace_box, "active");
        if (workspace->is_focused)
            gtk_widget_add_css_class(workspace_box, "focused");
        if (workspace->is_urgent)
            gtk_widget_add_css_class(workspace_box, "urgent");

        /* App icons for windows on this workspace */
        GArray *windows = ws_windows[si];
        guint win_count = (windows != NULL) ? windows->len : 0;

        /* Workspace label button (hidden in ICON mode when window icons exist) */
        gboolean show_label = (ws->base.mode != WIDGET_MODE_ICON || win_count == 0);
        gboolean show_icons = (ws->base.mode != WIDGET_MODE_LABEL);

        if (show_label) {
            gchar *label_text;
            if (workspace->name != NULL && workspace->name[0] != '\0') {
                label_text = g_strdup(workspace->name);
            } else {
                label_text = g_strdup_printf("%u", workspace->idx);
            }

            GtkWidget *label_btn = gtk_button_new_with_label(label_text);
            g_free(label_text);
            gtk_button_set_has_frame(GTK_BUTTON(label_btn), FALSE);
            gtk_widget_set_valign(label_btn, GTK_ALIGN_CENTER);

            gchar *ws_tt = g_strdup_printf("Workspace #%u (%s)",
                                           workspace->idx,
                                           workspace->name ? workspace->name : "Active");
            gtk_widget_set_tooltip_text(label_btn, ws_tt);
            g_free(ws_tt);

            g_object_set_data(G_OBJECT(label_btn), "workspace-id",
                              (gpointer)(guintptr)workspace->id);
            g_signal_connect(label_btn, "clicked",
                             G_CALLBACK(on_workspace_label_clicked), ws);
            gtk_box_append(GTK_BOX(workspace_box), label_btn);
        }

        if (windows != NULL) {
            if (show_icons) {
                guint show_count = (win_count > MAX_ICONS_PER_WORKSPACE)
                                       ? MAX_ICONS_PER_WORKSPACE : win_count;

                for (guint j = 0; j < show_count; j++) {
                    CompositorWindow *win = &g_array_index(windows, CompositorWindow, j);

                    GtkWidget *icon = shell_icons_create_app_icon_widget(win->app_id, icon_sz);
                    gtk_widget_set_valign(icon, GTK_ALIGN_CENTER);

                    GtkWidget *icon_btn = gtk_button_new();
                    gtk_button_set_child(GTK_BUTTON(icon_btn), icon);
                    gtk_button_set_has_frame(GTK_BUTTON(icon_btn), FALSE);
                    gtk_widget_set_valign(icon_btn, GTK_ALIGN_CENTER);
                    gtk_widget_add_css_class(icon_btn, "workspace-app-icon");

                    gtk_widget_set_has_tooltip(icon_btn, TRUE);
                    g_object_set_data(G_OBJECT(icon_btn), "window-id",
                                      (gpointer)(guintptr)win->id);
                    g_signal_connect(icon_btn, "query-tooltip",
                                     G_CALLBACK(on_app_icon_query_tooltip), ws);
                    g_signal_connect(icon_btn, "clicked",
                                     G_CALLBACK(on_app_icon_clicked), ws);

                    gtk_box_append(GTK_BOX(workspace_box), icon_btn);
                }

                /* Show "+N" if more windows than max */
                if (win_count > MAX_ICONS_PER_WORKSPACE) {
                    gchar *overflow_text = g_strdup_printf("+%u",
                        win_count - MAX_ICONS_PER_WORKSPACE);
                    GtkWidget *overflow_label = gtk_label_new(overflow_text);
                    gtk_widget_set_valign(overflow_label, GTK_ALIGN_CENTER);
                    g_free(overflow_text);
                    gtk_box_append(GTK_BOX(workspace_box), overflow_label);
                }
            }

            /* Free the windows array (elements cleared automatically by g_array_set_clear_func) */
            g_array_free(windows, TRUE);
        }

        gtk_box_append(GTK_BOX(ws->box), workspace_box);
    }

    g_free(ws_windows);
    g_free(sorted_indices);
}

/* --- Compositor callbacks --- */

static void
on_workspaces_changed(ShellCompositor *compositor, gpointer userdata)
{
    (void)compositor;
    WorkspacesWidget *ws = userdata;
    workspaces_rebuild(ws);
}

static void
on_windows_changed(ShellCompositor *compositor, gpointer userdata)
{
    (void)compositor;
    WorkspacesWidget *ws = userdata;
    workspaces_rebuild(ws);
}

/* --- Widget class methods --- */

static ShellWidget *
workspaces_create(ShellCompositor *compositor)
{
    WorkspacesWidget *ws = g_new0(WorkspacesWidget, 1);
    ws->compositor = compositor;

    ws->box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_widget_set_valign(ws->box, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(ws->box, "shell-widget");
    gtk_widget_add_css_class(ws->box, "shell-widget-workspaces");

    /* Scroll controller for workspace cycling */
    ws->scroll_ctrl = gtk_event_controller_scroll_new(
        GTK_EVENT_CONTROLLER_SCROLL_VERTICAL |
        GTK_EVENT_CONTROLLER_SCROLL_DISCRETE);
    g_signal_connect(ws->scroll_ctrl, "scroll", G_CALLBACK(on_scroll), ws);
    gtk_widget_add_controller(ws->box, ws->scroll_ctrl);

    /* Show placeholder until enabled */
    GtkWidget *label = gtk_label_new("\xe2\x80\x94");
    gtk_box_append(GTK_BOX(ws->box), label);

    return (ShellWidget *)ws;
}

static void
workspaces_destroy(ShellWidget *widget)
{
    WorkspacesWidget *ws = (WorkspacesWidget *)widget;
    if (ws) {
        if (ws->scroll_ctrl) {
            g_signal_handlers_disconnect_by_data(ws->scroll_ctrl, ws);
            if (ws->box && gtk_event_controller_get_widget(ws->scroll_ctrl) == ws->box)
                gtk_widget_remove_controller(ws->box, ws->scroll_ctrl);
            ws->scroll_ctrl = NULL;
        }
        if (ws->box) {
            kajo_widget_disconnect_tree_by_data(ws->box, ws);
            clear_box_children(ws->box);
        }
        if (ws->compositor) {
            shell_compositor_remove_callbacks(ws->compositor, ws);
        }
        g_clear_pointer(&ws->last_fingerprint, g_free);
        g_free(ws);
    }
}

static GtkWidget *
workspaces_get_widget(ShellWidget *widget)
{
    WorkspacesWidget *ws = (WorkspacesWidget *)widget;
    return ws->box;
}

static void
workspaces_enable(ShellWidget *widget)
{
    WorkspacesWidget *ws = (WorkspacesWidget *)widget;

    if (ws->compositor != NULL) {
        shell_compositor_on_workspaces_changed(ws->compositor,
                                               on_workspaces_changed, ws);
        shell_compositor_on_windows_changed(ws->compositor,
                                            on_windows_changed, ws);
        workspaces_rebuild(ws);
    }
}

static void
workspaces_disable(ShellWidget *widget)
{
    WorkspacesWidget *ws = (WorkspacesWidget *)widget;
    if (ws && ws->compositor) {
        shell_compositor_remove_callbacks(ws->compositor, ws);
    }
    if (ws) {
        g_clear_pointer(&ws->last_fingerprint, g_free);
    }
}

static void
workspaces_on_config_changed(ShellWidget *widget)
{
    WorkspacesWidget *ws = (WorkspacesWidget *)widget;
    if (!ws)
        return;
    g_clear_pointer(&ws->last_fingerprint, g_free);
    workspaces_rebuild(ws);
}

const ShellWidgetClass workspaces_widget_class = {
    .id                = "workspaces",
    .name              = "Workspaces",
    .create            = workspaces_create,
    .destroy           = workspaces_destroy,
    .get_widget        = workspaces_get_widget,
    .enable            = workspaces_enable,
    .disable           = workspaces_disable,
    .on_config_changed = workspaces_on_config_changed,
};
