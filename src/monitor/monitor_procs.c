#include "monitor_window_private.h"
#include "../common/kajo_match.h"
#include <signal.h>
#include <stdlib.h>
#include <string.h>

/* --- GObject Row Model for GtkColumnView --- */

#define KAJO_TYPE_MON_PROC_ROW (kajo_mon_proc_row_get_type())
G_DECLARE_FINAL_TYPE(KajoMonProcRow, kajo_mon_proc_row, KAJO, MON_PROC_ROW, GObject)

struct _KajoMonProcRow {
    GObject parent_instance;
    gboolean is_group;
    gboolean is_child;
    gboolean expanded;
    int      child_count;
    pid_t    pid;
    pid_t    ppid;
    char     state;
    int      threads;
    int      nice_val;
    double   cpu_pct;
    guint64  rss_kb;
    double   disk_mb_s;
    double   gpu_pct;
    char    *name;
    char    *user;
    char    *unit;
    char    *cmd;
};

G_DEFINE_TYPE(KajoMonProcRow, kajo_mon_proc_row, G_TYPE_OBJECT)

static void
kajo_mon_proc_row_finalize(GObject *obj)
{
    KajoMonProcRow *r = KAJO_MON_PROC_ROW(obj);
    g_free(r->name);
    g_free(r->user);
    g_free(r->unit);
    g_free(r->cmd);
    G_OBJECT_CLASS(kajo_mon_proc_row_parent_class)->finalize(obj);
}

static void
kajo_mon_proc_row_class_init(KajoMonProcRowClass *klass)
{
    G_OBJECT_CLASS(klass)->finalize = kajo_mon_proc_row_finalize;
}

static void
kajo_mon_proc_row_init(KajoMonProcRow *r G_GNUC_UNUSED)
{
}

static const char *
heat_class_cpu(double cpu)
{
    if (cpu >= 45.0) return "mon-heat-3";
    if (cpu >= 15.0) return "mon-heat-2";
    if (cpu >= 3.0)  return "mon-heat-1";
    return "mon-heat-0";
}

static const char *
heat_class_mem(guint64 rss_kb)
{
    double mb = (double)rss_kb / 1024.0;
    if (mb >= 1400.0) return "mon-heat-3";
    if (mb >= 650.0)  return "mon-heat-2";
    if (mb >= 200.0)  return "mon-heat-1";
    return "mon-heat-0";
}

static void
clear_heat_classes(GtkWidget *w)
{
    gtk_widget_remove_css_class(w, "mon-heat-0");
    gtk_widget_remove_css_class(w, "mon-heat-1");
    gtk_widget_remove_css_class(w, "mon-heat-2");
    gtk_widget_remove_css_class(w, "mon-heat-3");
}

static void
apply_group_cell_class(GtkWidget *lbl, gboolean is_group)
{
    if (is_group)
        gtk_widget_add_css_class(lbl, "mon-group-cell");
    else
        gtk_widget_remove_css_class(lbl, "mon-group-cell");
}

static char *
format_group_display_name(const char *unit, const GPtrArray *kids)
{
    if (!unit || !unit[0])
        return g_strdup("App");

    /* Transient systemd-run scopes: show the heaviest/primary child process name */
    if (g_str_has_prefix(unit, "run-p") && kids && kids->len > 0) {
        const KajoMonProcRow *best = g_ptr_array_index(kids, 0);
        for (guint i = 1; i < kids->len; i++) {
            const KajoMonProcRow *c = g_ptr_array_index(kids, i);
            if (c->rss_kb > best->rss_kb)
                best = c;
        }
        if (best && best->name && best->name[0])
            return g_strdup(best->name);
    }

    char *work = g_strdup(unit);
    if (g_str_has_prefix(work, "app-")) {
        char *rest = g_strdup(work + 4);
        g_free(work);
        work = rest;
    }

    /* Strip .scope / .service */
    char *dot_ext = g_strrstr(work, ".scope");
    if (!dot_ext)
        dot_ext = g_strrstr(work, ".service");
    if (dot_ext)
        *dot_ext = '\0';

    /* Strip trailing -<pid> suffix from app-foo-1234 */
    char *last_dash = strrchr(work, '-');
    if (last_dash && last_dash[1] != '\0') {
        gboolean all_digits = TRUE;
        for (const char *p = last_dash + 1; *p; p++) {
            if (!g_ascii_isdigit(*p)) {
                all_digits = FALSE;
                break;
            }
        }
        if (all_digits)
            *last_dash = '\0';
    }

    /* Strip reverse-DNS prefix (e.g. org.chromium.Chromium -> Chromium) */
    char *last_dot = strrchr(work, '.');
    if (last_dot && last_dot[1] != '\0') {
        char *short_name = g_strdup(last_dot + 1);
        g_free(work);
        work = short_name;
    }

    return work;
}

static char *
format_mem_kb(guint64 kb)
{
    double mb = (double)kb / 1024.0;
    if (mb >= 1024.0)
        return g_strdup_printf("%.2f G", mb / 1024.0);
    return g_strdup_printf("%.0f M", mb);
}

static gboolean
row_matches_filter(KajoMonitorWindow *win, const MonitorProc *mp)
{
    if (win->scope == MON_SCOPE_USER && mp->uid != win->my_uid)
        return FALSE;
    if (!win->search_folded || !win->search_folded[0])
        return TRUE;

    char pid_buf[24];
    g_snprintf(pid_buf, sizeof(pid_buf), "%d", (int)mp->pid);
    const char *fields[] = { mp->name, pid_buf, mp->user, mp->unit, mp->cmd };
    KajoMatchResult mr = kajo_match_folded_fields(win->search_folded, fields,
                                                  G_N_ELEMENTS(fields), KAJO_MATCH_SUBSTRING);
    return mr.matched;
}

static int
cmp_rows(const void *a, const void *b, gpointer user_data)
{
    KajoMonitorWindow *win = user_data;
    const KajoMonProcRow *ra = *(const KajoMonProcRow *const *)a;
    const KajoMonProcRow *rb = *(const KajoMonProcRow *const *)b;
    int d = 0;
    switch (win->sort_col) {
    case MON_SORT_NAME:  d = g_ascii_strcasecmp(ra->name ? ra->name : "", rb->name ? rb->name : ""); break;
    case MON_SORT_PID:   d = (ra->pid > rb->pid) - (ra->pid < rb->pid); break;
    case MON_SORT_STATE: d = (ra->state > rb->state) - (ra->state < rb->state); break;
    case MON_SORT_CPU:   d = (ra->cpu_pct > rb->cpu_pct) - (ra->cpu_pct < rb->cpu_pct); break;
    case MON_SORT_MEM:   d = (ra->rss_kb > rb->rss_kb) - (ra->rss_kb < rb->rss_kb); break;
    case MON_SORT_DISK:  d = (ra->disk_mb_s > rb->disk_mb_s) - (ra->disk_mb_s < rb->disk_mb_s); break;
    case MON_SORT_GPU:   d = (ra->gpu_pct > rb->gpu_pct) - (ra->gpu_pct < rb->gpu_pct); break;
    case MON_SORT_USER:  d = g_ascii_strcasecmp(ra->user ? ra->user : "", rb->user ? rb->user : ""); break;
    }
    if (d == 0)
        d = (ra->pid > rb->pid) - (ra->pid < rb->pid);
    return win->sort_desc ? -d : d;
}

static void
sync_action_buttons(KajoMonitorWindow *win)
{
    gboolean has_sel = (win->sel_pid > 0 || (win->sel_group_unit && win->sel_group_unit[0]));
    gtk_widget_set_sensitive(win->btn_inspect, win->sel_pid > 0);
    gtk_widget_set_sensitive(win->btn_term, has_sel);
    gtk_widget_set_sensitive(win->btn_kill, has_sel);
}

static void
update_inspector(KajoMonitorWindow *win, const MonitorSnapshot *snap)
{
    if (!win->inspector_open || win->disposed)
        return;

    gtk_widget_set_visible(win->inspector, TRUE);
    const MonitorProc *mp = NULL;
    if (snap && win->sel_pid > 0) {
        for (guint i = 0; i < snap->procs->len; i++) {
            const MonitorProc *cand = g_ptr_array_index(snap->procs, i);
            if (cand->pid == win->sel_pid) {
                mp = cand;
                break;
            }
        }
    }

    if (!mp) {
        gtk_label_set_text(GTK_LABEL(win->insp_title), "SELECT A PROCESS");
        return;
    }

    g_autofree char *t = g_strdup_printf("%s (%d)", mp->name, (int)mp->pid);
    gtk_label_set_text(GTK_LABEL(win->insp_title), t);

    g_autofree char *cs = g_strdup_printf("CPU: %.1f%%", mp->cpu_pct);
    gtk_label_set_text(GTK_LABEL(win->insp_cpu_lbl), cs);

    g_autofree char *ms = format_mem_kb(mp->rss_kb);
    g_autofree char *ml = g_strdup_printf("RSS: %s", ms);
    gtk_label_set_text(GTK_LABEL(win->insp_mem_lbl), ml);

    g_autofree char *pp = g_strdup_printf("%d / %d", (int)mp->pid, (int)mp->ppid);
    gtk_label_set_text(GTK_LABEL(win->insp_pid_lbl), pp);
    gtk_label_set_text(GTK_LABEL(win->insp_user_lbl), mp->user ? mp->user : "—");

    g_autofree char *st = g_strdup_printf("%c • %d thr", mp->state, mp->threads);
    gtk_label_set_text(GTK_LABEL(win->insp_state_lbl), st);
    gtk_label_set_text(GTK_LABEL(win->insp_unit_lbl), mp->unit ? mp->unit : "—");
    gtk_label_set_text(GTK_LABEL(win->insp_cmd_lbl), mp->cmd ? mp->cmd : mp->name);

    g_autofree char *ns = g_strdup_printf("%d", mp->nice_val);
    gtk_label_set_text(GTK_LABEL(win->insp_nice_lbl), ns);
    win->suppress_nice_signal = TRUE;
    gtk_range_set_value(GTK_RANGE(win->insp_nice_scale), (double)mp->nice_val);
    win->suppress_nice_signal = FALSE;

    /* On-demand deep inspection when selected PID changes */
    if (win->insp_detail_pid != mp->pid) {
        win->insp_detail_pid = mp->pid;
        MonitorProcDetail *det = monitor_collector_inspect_pid("/proc", mp->pid);
        if (det) {
            g_autofree char *rss_s = format_mem_kb(mp->rss_kb);
            g_autofree char *pss_s = format_mem_kb(det->pss_kb);
            g_autofree char *rp = g_strdup_printf("%s / %s", rss_s, pss_s);
            gtk_label_set_text(GTK_LABEL(win->insp_rss_lbl), rp);

            g_autofree char *sw = format_mem_kb(det->swap_kb);
            gtk_label_set_text(GTK_LABEL(win->insp_swap_lbl), sw);

            if (det->fd_count >= 0) {
                g_autofree char *fd = g_strdup_printf("%d", det->fd_count);
                gtk_label_set_text(GTK_LABEL(win->insp_fds_lbl), fd);
            } else {
                gtk_label_set_text(GTK_LABEL(win->insp_fds_lbl), "N/A");
            }
            gtk_label_set_text(GTK_LABEL(win->insp_exe_lbl), det->exe ? det->exe : "N/A");
            if (det->cmdline && det->cmdline[0])
                gtk_label_set_text(GTK_LABEL(win->insp_cmd_lbl), det->cmdline);
            monitor_proc_detail_free(det);
        } else {
            gtk_label_set_text(GTK_LABEL(win->insp_rss_lbl), ms);
            gtk_label_set_text(GTK_LABEL(win->insp_swap_lbl), "N/A");
            gtk_label_set_text(GTK_LABEL(win->insp_fds_lbl), "N/A");
            gtk_label_set_text(GTK_LABEL(win->insp_exe_lbl), "N/A");
        }
    }

    MonitorProcRingPair *pr = g_hash_table_lookup(win->hist->proc_rings,
                                                  GINT_TO_POINTER((int)mp->pid));
    if (pr) {
        MonitorGraphSeries s[2] = {
            { &pr->cpu, 0.0, 0.847, 0.941, 0.18, 1.5 },
            { &pr->mem_mb, 0.0, 0.471, 0.831, 0.0, 1.2 },
        };
        monitor_graph_set_series(win->insp_graph, 2, s);
        monitor_graph_queue_draw(win->insp_graph);
    } else {
        monitor_graph_set_series(win->insp_graph, 0, NULL);
        monitor_graph_queue_draw(win->insp_graph);
    }
}

static KajoMonProcRow *
make_row_from_proc(const MonitorProc *mp, gboolean is_child)
{
    KajoMonProcRow *r = g_object_new(KAJO_TYPE_MON_PROC_ROW, NULL);
    r->is_group = FALSE;
    r->is_child = is_child;
    r->pid = mp->pid;
    r->ppid = mp->ppid;
    r->state = mp->state;
    r->threads = mp->threads;
    r->nice_val = mp->nice_val;
    r->cpu_pct = mp->cpu_pct;
    r->rss_kb = mp->rss_kb;
    r->disk_mb_s = mp->disk_mb_s;
    r->gpu_pct = mp->gpu_pct;
    r->name = g_strdup(mp->name);
    r->user = g_strdup(mp->user);
    r->unit = g_strdup(mp->unit);
    r->cmd = g_strdup(mp->cmd);
    return r;
}

void
monitor_procs_update(KajoMonitorWindow *win, const MonitorSnapshot *snap)
{
    if (!win || win->disposed || !snap || !win->proc_store)
        return;

    g_autoptr(GPtrArray) top_rows = g_ptr_array_new_with_free_func(g_object_unref);
    g_autoptr(GHashTable) group_kids = g_hash_table_new_full(
        g_str_hash, g_str_equal, g_free, (GDestroyNotify)g_ptr_array_unref);

    gboolean use_groups = (win->scope == MON_SCOPE_APPS && win->layout == MON_LAYOUT_TREE);
    gboolean force_expand = (win->search_folded && win->search_folded[0]);

    for (guint i = 0; i < snap->procs->len; i++) {
        const MonitorProc *mp = g_ptr_array_index(snap->procs, i);
        if (win->scope == MON_SCOPE_APPS && mp->uid != win->my_uid)
            continue;
        if (!row_matches_filter(win, mp))
            continue;

        if (use_groups && mp->unit && mp->unit[0]) {
            GPtrArray *kids = g_hash_table_lookup(group_kids, mp->unit);
            if (!kids) {
                kids = g_ptr_array_new_with_free_func(g_object_unref);
                g_hash_table_insert(group_kids, g_strdup(mp->unit), kids);
            }
            g_ptr_array_add(kids, make_row_from_proc(mp, TRUE));
        } else {
            g_ptr_array_add(top_rows, make_row_from_proc(mp, FALSE));
        }
    }

    if (use_groups) {
        GHashTableIter it;
        gpointer k, v;
        g_hash_table_iter_init(&it, group_kids);
        while (g_hash_table_iter_next(&it, &k, &v)) {
            const char *unit = k;
            GPtrArray *kids = v;
            if (kids->len == 1) {
                KajoMonProcRow *only = g_ptr_array_index(kids, 0);
                only->is_child = FALSE;
                g_ptr_array_add(top_rows, g_object_ref(only));
                continue;
            }
            KajoMonProcRow *grp = g_object_new(KAJO_TYPE_MON_PROC_ROW, NULL);
            grp->is_group = TRUE;
            grp->child_count = (int)kids->len;
            grp->expanded = force_expand || g_hash_table_contains(win->expanded_groups, unit);
            grp->name = format_group_display_name(unit, kids);
            grp->unit = g_strdup(unit);
            grp->state = 'S';
            for (guint j = 0; j < kids->len; j++) {
                const KajoMonProcRow *c = g_ptr_array_index(kids, j);
                grp->cpu_pct += c->cpu_pct;
                grp->rss_kb += c->rss_kb;
                grp->disk_mb_s += c->disk_mb_s;
                grp->gpu_pct += c->gpu_pct;
                if (c->state == 'R')
                    grp->state = 'R';
                if (!grp->user && c->user)
                    grp->user = g_strdup(c->user);
            }
            g_ptr_array_add(top_rows, grp);
        }
    }

    g_ptr_array_sort_with_data(top_rows, cmp_rows, win);

    g_autoptr(GPtrArray) final_rows = g_ptr_array_new();
    for (guint i = 0; i < top_rows->len; i++) {
        KajoMonProcRow *r = g_ptr_array_index(top_rows, i);
        g_ptr_array_add(final_rows, r);
        if (r->is_group && r->expanded) {
            GPtrArray *kids = g_hash_table_lookup(group_kids, r->unit);
            if (kids) {
                g_ptr_array_sort_with_data(kids, cmp_rows, win);
                for (guint j = 0; j < kids->len; j++)
                    g_ptr_array_add(final_rows, g_ptr_array_index(kids, j));
            }
        }
    }

    win->suppress_sel_signal = TRUE;
    guint old_len = g_list_model_get_n_items(G_LIST_MODEL(win->proc_store));
    g_list_store_splice(win->proc_store, 0, old_len, final_rows->pdata, final_rows->len);

    guint sel_idx = GTK_INVALID_LIST_POSITION;
    for (guint i = 0; i < final_rows->len; i++) {
        KajoMonProcRow *r = g_ptr_array_index(final_rows, i);
        if (win->sel_pid > 0 && !r->is_group && r->pid == win->sel_pid) {
            sel_idx = i;
            break;
        }
        if (win->sel_group_unit && r->is_group &&
            g_strcmp0(r->unit, win->sel_group_unit) == 0) {
            sel_idx = i;
            break;
        }
    }
    if (sel_idx != GTK_INVALID_LIST_POSITION)
        gtk_single_selection_set_selected(win->proc_sel, sel_idx);
    win->suppress_sel_signal = FALSE;

    sync_action_buttons(win);
    update_inspector(win, snap);
}

/* --- Column Factories --- */

static void
setup_label_cell(GtkListItemFactory *f G_GNUC_UNUSED, GtkListItem *item, gpointer user_data)
{
    gboolean right = GPOINTER_TO_INT(user_data);
    GtkWidget *lbl = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(lbl), right ? 1.0f : 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand(lbl, TRUE);
    gtk_widget_set_vexpand(lbl, TRUE);
    gtk_widget_set_halign(lbl, GTK_ALIGN_FILL);
    gtk_widget_set_valign(lbl, GTK_ALIGN_FILL);
    gtk_widget_add_css_class(lbl, "mon-cell");
    gtk_list_item_set_child(item, lbl);
}

static void
bind_name_cell(GtkListItemFactory *f G_GNUC_UNUSED, GtkListItem *item, gpointer user_data G_GNUC_UNUSED)
{
    KajoMonProcRow *r = gtk_list_item_get_item(item);
    GtkWidget *lbl = gtk_list_item_get_child(item);
    gtk_widget_remove_css_class(lbl, "mon-row-group");
    apply_group_cell_class(lbl, r->is_group);
    if (r->is_group) {
        g_autofree char *txt = g_strdup_printf("%s %s (%d)",
                                               r->expanded ? "▾" : "▸", r->name, r->child_count);
        gtk_label_set_text(GTK_LABEL(lbl), txt);
        gtk_widget_add_css_class(lbl, "mon-row-group");
        gtk_widget_set_margin_start(lbl, 0);
    } else if (r->is_child) {
        g_autofree char *txt = g_strdup_printf("  %s", r->name);
        gtk_label_set_text(GTK_LABEL(lbl), txt);
        gtk_widget_set_margin_start(lbl, 0);
    } else {
        gtk_label_set_text(GTK_LABEL(lbl), r->name);
        gtk_widget_set_margin_start(lbl, 0);
    }
}

static void
bind_pid_cell(GtkListItemFactory *f G_GNUC_UNUSED, GtkListItem *item, gpointer user_data G_GNUC_UNUSED)
{
    KajoMonProcRow *r = gtk_list_item_get_item(item);
    GtkWidget *lbl = gtk_list_item_get_child(item);
    apply_group_cell_class(lbl, r->is_group);
    if (r->is_group) {
        gtk_label_set_text(GTK_LABEL(lbl), "scope");
    } else {
        char buf[24];
        g_snprintf(buf, sizeof(buf), "%d", (int)r->pid);
        gtk_label_set_text(GTK_LABEL(lbl), buf);
    }
}

static void
bind_state_cell(GtkListItemFactory *f G_GNUC_UNUSED, GtkListItem *item, gpointer user_data G_GNUC_UNUSED)
{
    KajoMonProcRow *r = gtk_list_item_get_item(item);
    GtkWidget *lbl = gtk_list_item_get_child(item);
    apply_group_cell_class(lbl, r->is_group);
    gtk_widget_remove_css_class(lbl, "mon-stat-R");
    gtk_widget_remove_css_class(lbl, "mon-stat-T");
    gtk_widget_remove_css_class(lbl, "mon-stat-S");
    if (r->state == 'R')
        gtk_widget_add_css_class(lbl, "mon-stat-R");
    else if (r->state == 'T' || r->state == 'Z' || r->state == 'D')
        gtk_widget_add_css_class(lbl, "mon-stat-T");
    else
        gtk_widget_add_css_class(lbl, "mon-stat-S");
    char buf[4] = { r->state, '\0' };
    gtk_label_set_text(GTK_LABEL(lbl), buf);
}

static void
bind_cpu_cell(GtkListItemFactory *f G_GNUC_UNUSED, GtkListItem *item, gpointer user_data G_GNUC_UNUSED)
{
    KajoMonProcRow *r = gtk_list_item_get_item(item);
    GtkWidget *lbl = gtk_list_item_get_child(item);
    apply_group_cell_class(lbl, r->is_group);
    char buf[24];
    g_snprintf(buf, sizeof(buf), "%.1f%%", r->cpu_pct);
    gtk_label_set_text(GTK_LABEL(lbl), buf);
    clear_heat_classes(lbl);
    gtk_widget_add_css_class(lbl, heat_class_cpu(r->cpu_pct));
}

static void
bind_mem_cell(GtkListItemFactory *f G_GNUC_UNUSED, GtkListItem *item, gpointer user_data G_GNUC_UNUSED)
{
    KajoMonProcRow *r = gtk_list_item_get_item(item);
    GtkWidget *lbl = gtk_list_item_get_child(item);
    apply_group_cell_class(lbl, r->is_group);
    g_autofree char *s = format_mem_kb(r->rss_kb);
    gtk_label_set_text(GTK_LABEL(lbl), s);
    clear_heat_classes(lbl);
    gtk_widget_add_css_class(lbl, heat_class_mem(r->rss_kb));
}

static void
bind_disk_cell(GtkListItemFactory *f G_GNUC_UNUSED, GtkListItem *item, gpointer user_data G_GNUC_UNUSED)
{
    KajoMonProcRow *r = gtk_list_item_get_item(item);
    GtkWidget *lbl = gtk_list_item_get_child(item);
    apply_group_cell_class(lbl, r->is_group);
    if (r->disk_mb_s >= 0.05) {
        g_autofree char *s = g_strdup_printf("%.1f M/s", r->disk_mb_s);
        gtk_label_set_text(GTK_LABEL(lbl), s);
    } else {
        gtk_label_set_text(GTK_LABEL(lbl), "—");
    }
}

static void
bind_gpu_cell(GtkListItemFactory *f G_GNUC_UNUSED, GtkListItem *item, gpointer user_data G_GNUC_UNUSED)
{
    KajoMonProcRow *r = gtk_list_item_get_item(item);
    GtkWidget *lbl = gtk_list_item_get_child(item);
    apply_group_cell_class(lbl, r->is_group);
    if (r->gpu_pct >= 0.1) {
        g_autofree char *s = g_strdup_printf("%.1f%%", r->gpu_pct);
        gtk_label_set_text(GTK_LABEL(lbl), s);
    } else {
        gtk_label_set_text(GTK_LABEL(lbl), "—");
    }
}

static void
bind_user_cell(GtkListItemFactory *f G_GNUC_UNUSED, GtkListItem *item, gpointer user_data G_GNUC_UNUSED)
{
    KajoMonProcRow *r = gtk_list_item_get_item(item);
    GtkWidget *lbl = gtk_list_item_get_child(item);
    apply_group_cell_class(lbl, r->is_group);
    gtk_label_set_text(GTK_LABEL(lbl), r->user ? r->user : "—");
}

static int
noop_sort_cmp(gconstpointer a G_GNUC_UNUSED, gconstpointer b G_GNUC_UNUSED, gpointer d G_GNUC_UNUSED)
{
    return 0;
}

static GtkColumnViewColumn *
make_col(const char *title, GCallback bind_cb, gboolean right, int fixed_w, gboolean expand,
         MonitorSortCol sort_col)
{
    GtkListItemFactory *fac = gtk_signal_list_item_factory_new();
    g_signal_connect(fac, "setup", G_CALLBACK(setup_label_cell), GINT_TO_POINTER(right));
    g_signal_connect(fac, "bind", bind_cb, NULL);
    GtkColumnViewColumn *col = gtk_column_view_column_new(title, fac);
    gtk_column_view_column_set_expand(col, expand);
    if (fixed_w > 0)
        gtk_column_view_column_set_fixed_width(col, fixed_w);
    GtkSorter *dummy = GTK_SORTER(gtk_custom_sorter_new(noop_sort_cmp, NULL, NULL));
    gtk_column_view_column_set_sorter(col, dummy);
    g_object_unref(dummy);
    g_object_set_data(G_OBJECT(col), "sort-col", GINT_TO_POINTER(sort_col));
    return col;
}

/* --- Callbacks --- */

static void
on_sel_changed(GObject *obj G_GNUC_UNUSED, GParamSpec *pspec G_GNUC_UNUSED, gpointer user_data)
{
    KajoMonitorWindow *win = user_data;
    if (win->suppress_sel_signal)
        return;

    KajoMonProcRow *r = gtk_single_selection_get_selected_item(win->proc_sel);
    g_clear_pointer(&win->sel_group_unit, g_free);
    win->sel_pid = 0;
    if (r) {
        if (r->is_group) {
            win->sel_group_unit = g_strdup(r->unit);
        } else {
            win->sel_pid = r->pid;
        }
    }
    sync_action_buttons(win);
    update_inspector(win, win->last_snap);
}

static void
on_row_activate(GtkColumnView *cv G_GNUC_UNUSED, guint pos, gpointer user_data)
{
    KajoMonitorWindow *win = user_data;
    KajoMonProcRow *r = g_list_model_get_item(G_LIST_MODEL(win->proc_store), pos);
    if (!r)
        return;

    if (r->is_group && r->unit) {
        if (g_hash_table_contains(win->expanded_groups, r->unit))
            g_hash_table_remove(win->expanded_groups, r->unit);
        else
            g_hash_table_add(win->expanded_groups, g_strdup(r->unit));
        if (win->last_snap)
            monitor_procs_update(win, win->last_snap);
    } else if (!r->is_group) {
        win->sel_pid = r->pid;
        win->inspector_open = TRUE;
        monitor_procs_apply_tier(win, win->tier);
        update_inspector(win, win->last_snap);
    }
    g_object_unref(r);
}

static void
on_search_changed(GtkSearchEntry *entry, gpointer user_data)
{
    KajoMonitorWindow *win = user_data;
    const char *txt = gtk_editable_get_text(GTK_EDITABLE(entry));
    g_free(win->search_folded);
    win->search_folded = (txt && *txt) ? kajo_match_fold(txt) : NULL;
    if (win->last_snap)
        monitor_procs_update(win, win->last_snap);
}

static void
on_scope_toggled(GtkToggleButton *btn, gpointer user_data)
{
    KajoMonitorWindow *win = user_data;
    if (!gtk_toggle_button_get_active(btn))
        return;
    for (int i = 0; i < 3; i++) {
        if (GTK_TOGGLE_BUTTON(win->scope_btns[i]) == btn)
            win->scope = (MonitorScope)i;
    }
    if (win->last_snap)
        monitor_procs_update(win, win->last_snap);
}

static void
on_layout_toggled(GtkToggleButton *btn, gpointer user_data)
{
    KajoMonitorWindow *win = user_data;
    if (!gtk_toggle_button_get_active(btn))
        return;
    win->layout = (btn == GTK_TOGGLE_BUTTON(win->layout_btns[1]))
        ? MON_LAYOUT_FLAT : MON_LAYOUT_TREE;
    if (win->last_snap)
        monitor_procs_update(win, win->last_snap);
}

static void
on_col_sorter_changed(GtkSorter *sorter, GtkSorterChange change G_GNUC_UNUSED, gpointer user_data)
{
    KajoMonitorWindow *win = user_data;
    if (win->disposed || !GTK_IS_COLUMN_VIEW_SORTER(sorter))
        return;
    GtkColumnViewColumn *pcol = gtk_column_view_sorter_get_primary_sort_column(
        GTK_COLUMN_VIEW_SORTER(sorter));
    if (!pcol)
        return;
    GtkSortType order = gtk_column_view_sorter_get_primary_sort_order(
        GTK_COLUMN_VIEW_SORTER(sorter));
    win->sort_col = (MonitorSortCol)GPOINTER_TO_INT(g_object_get_data(G_OBJECT(pcol), "sort-col"));
    win->sort_desc = (order == GTK_SORT_DESCENDING);
    if (win->last_snap)
        monitor_procs_update(win, win->last_snap);
}

static void
on_inspect_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    monitor_procs_toggle_inspector(user_data);
}

static void
on_term_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    monitor_procs_prompt_signal(user_data, SIGTERM);
}

static void
on_kill_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    monitor_procs_prompt_signal(user_data, SIGKILL);
}

static void
on_confirm_cancel(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoMonitorWindow *win = user_data;
    win->pending_signal = 0;
    win->pending_pid = 0;
    g_clear_pointer(&win->pending_unit, g_free);
    gtk_widget_set_visible(win->confirm_banner, FALSE);
}

static void
on_confirm_do(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoMonitorWindow *win = user_data;
    int sig = win->pending_signal;
    const char *sig_name = (sig == SIGKILL) ? "SIGKILL" : "SIGTERM";
    int ok_cnt = 0;
    g_autoptr(GError) err = NULL;

    if (win->pending_pid > 0) {
        if (monitor_send_signal(win->pending_pid, sig, &err)) {
            ok_cnt = 1;
            g_autofree char *msg = g_strdup_printf("SENT %s TO PID %d", sig_name, (int)win->pending_pid);
            monitor_window_show_toast(win, msg);
        } else {
            monitor_window_show_toast(win, err ? err->message : "Signal failed");
        }
    } else if (win->pending_unit && win->last_snap) {
        for (guint i = 0; i < win->last_snap->procs->len; i++) {
            const MonitorProc *mp = g_ptr_array_index(win->last_snap->procs, i);
            if (g_strcmp0(mp->unit, win->pending_unit) == 0 && mp->uid == win->my_uid) {
                if (monitor_send_signal(mp->pid, sig, NULL))
                    ok_cnt++;
            }
        }
        g_autofree char *msg = g_strdup_printf("SENT %s TO %d PROC(S) IN %s",
                                               sig_name, ok_cnt, win->pending_unit);
        monitor_window_show_toast(win, msg);
    }

    on_confirm_cancel(NULL, win);
    if (ok_cnt > 0)
        monitor_window_request_sample(win);
}

static void
on_insp_close(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoMonitorWindow *win = user_data;
    win->inspector_open = FALSE;
    gtk_widget_set_visible(win->inspector, FALSE);
    monitor_procs_apply_tier(win, win->tier);
}

static void
send_direct_signal(KajoMonitorWindow *win, int sig, const char *label)
{
    if (win->sel_pid <= 0)
        return;
    g_autoptr(GError) err = NULL;
    if (monitor_send_signal(win->sel_pid, sig, &err)) {
        g_autofree char *msg = g_strdup_printf("SENT %s TO PID %d", label, (int)win->sel_pid);
        monitor_window_show_toast(win, msg);
        monitor_window_request_sample(win);
    } else {
        monitor_window_show_toast(win, err ? err->message : "Signal failed");
    }
}

static void on_insp_stop(GtkButton *b G_GNUC_UNUSED, gpointer d) { send_direct_signal(d, SIGSTOP, "SIGSTOP"); }
static void on_insp_cont(GtkButton *b G_GNUC_UNUSED, gpointer d) { send_direct_signal(d, SIGCONT, "SIGCONT"); }

static void
on_nice_changed(GtkRange *range, gpointer user_data)
{
    KajoMonitorWindow *win = user_data;
    if (win->suppress_nice_signal || win->sel_pid <= 0)
        return;
    int val = (int)gtk_range_get_value(range);
    g_autoptr(GError) err = NULL;
    if (monitor_set_nice(win->sel_pid, val, &err)) {
        g_autofree char *ns = g_strdup_printf("%d", val);
        gtk_label_set_text(GTK_LABEL(win->insp_nice_lbl), ns);
        g_autofree char *msg = g_strdup_printf("NICE %d → PID %d", val, (int)win->sel_pid);
        monitor_window_show_toast(win, msg);
    } else {
        monitor_window_show_toast(win, err ? err->message : "Failed to set nice");
    }
}

static GtkWidget *
add_insp_kv(GtkWidget *box, const char *key, GtkWidget **out_val)
{
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_valign(row, GTK_ALIGN_CENTER);
    GtkWidget *k = gtk_label_new(key);
    gtk_label_set_xalign(GTK_LABEL(k), 0.0f);
    gtk_widget_set_valign(k, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(k, "mon-insp-k");

    GtkWidget *v = gtk_label_new("—");
    gtk_label_set_xalign(GTK_LABEL(v), 1.0f);
    gtk_label_set_ellipsize(GTK_LABEL(v), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_max_width_chars(GTK_LABEL(v), 22);
    gtk_widget_set_hexpand(v, TRUE);
    gtk_widget_set_valign(v, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(v, "mon-insp-v");

    gtk_box_append(GTK_BOX(row), k);
    gtk_box_append(GTK_BOX(row), v);
    gtk_box_append(GTK_BOX(box), row);
    *out_val = v;
    return row;
}

static GtkWidget *
build_inspector(KajoMonitorWindow *win)
{
    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_min_content_width(GTK_SCROLLED_WINDOW(scroll), 288);
    gtk_scrolled_window_set_max_content_width(GTK_SCROLLED_WINDOW(scroll), 288);
    gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(scroll), FALSE);
    gtk_widget_set_hexpand(scroll, FALSE);
    gtk_widget_set_halign(scroll, GTK_ALIGN_END);
    gtk_widget_set_size_request(scroll, 288, -1);
    gtk_widget_add_css_class(scroll, "mon-inspector");
    gtk_widget_set_visible(scroll, FALSE);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), vbox);

    GtkWidget *hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_valign(hdr, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(hdr, "mon-insp-hdr");
    win->insp_title = gtk_label_new("PROCESS INSPECTOR");
    gtk_label_set_xalign(GTK_LABEL(win->insp_title), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(win->insp_title), PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand(win->insp_title, TRUE);
    gtk_widget_set_valign(win->insp_title, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(win->insp_title, "mon-insp-title");

    GtkWidget *close_btn = gtk_button_new_with_label("✕");
    gtk_widget_set_focus_on_click(close_btn, FALSE);
    gtk_widget_add_css_class(close_btn, "kajo-close-btn");
    g_signal_connect(close_btn, "clicked", G_CALLBACK(on_insp_close), win);

    gtk_box_append(GTK_BOX(hdr), win->insp_title);
    gtk_box_append(GTK_BOX(hdr), close_btn);
    gtk_box_append(GTK_BOX(vbox), hdr);

    /* Sparkline section */
    GtkWidget *s1 = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_add_css_class(s1, "mon-insp-sec");
    win->insp_graph = monitor_graph_new(-1, 64, 2, 0);
    monitor_graph_set_max(win->insp_graph, 100.0);
    GtkWidget *leg = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    win->insp_cpu_lbl = gtk_label_new("CPU: 0.0%");
    gtk_widget_set_hexpand(win->insp_cpu_lbl, TRUE);
    gtk_label_set_xalign(GTK_LABEL(win->insp_cpu_lbl), 0.0f);
    gtk_widget_add_css_class(win->insp_cpu_lbl, "mon-sb-accent");
    win->insp_mem_lbl = gtk_label_new("RSS: 0 M");
    gtk_label_set_xalign(GTK_LABEL(win->insp_mem_lbl), 1.0f);
    gtk_widget_add_css_class(win->insp_mem_lbl, "mon-sb-muted");
    gtk_box_append(GTK_BOX(leg), win->insp_cpu_lbl);
    gtk_box_append(GTK_BOX(leg), win->insp_mem_lbl);
    gtk_box_append(GTK_BOX(s1), monitor_graph_get_widget(win->insp_graph));
    gtk_box_append(GTK_BOX(s1), leg);
    gtk_box_append(GTK_BOX(vbox), s1);

    /* Details KV */
    GtkWidget *s2 = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_add_css_class(s2, "mon-insp-sec");
    add_insp_kv(s2, "PID / PPID", &win->insp_pid_lbl);
    add_insp_kv(s2, "User", &win->insp_user_lbl);
    add_insp_kv(s2, "State", &win->insp_state_lbl);
    add_insp_kv(s2, "RSS / PSS", &win->insp_rss_lbl);
    add_insp_kv(s2, "Swap", &win->insp_swap_lbl);
    add_insp_kv(s2, "Open FDs", &win->insp_fds_lbl);
    add_insp_kv(s2, "Unit", &win->insp_unit_lbl);
    add_insp_kv(s2, "Exe", &win->insp_exe_lbl);
    gtk_box_append(GTK_BOX(vbox), s2);

    /* Cmdline */
    GtkWidget *s3 = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_add_css_class(s3, "mon-insp-sec");
    GtkWidget *cl_h = gtk_label_new("COMMAND LINE");
    gtk_label_set_xalign(GTK_LABEL(cl_h), 0.0f);
    gtk_widget_add_css_class(cl_h, "mon-insp-sec-lbl");
    win->insp_cmd_lbl = gtk_label_new("—");
    gtk_label_set_xalign(GTK_LABEL(win->insp_cmd_lbl), 0.0f);
    gtk_label_set_wrap(GTK_LABEL(win->insp_cmd_lbl), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(win->insp_cmd_lbl), PANGO_WRAP_CHAR);
    gtk_label_set_max_width_chars(GTK_LABEL(win->insp_cmd_lbl), 32);
    gtk_label_set_selectable(GTK_LABEL(win->insp_cmd_lbl), TRUE);
    gtk_widget_add_css_class(win->insp_cmd_lbl, "mon-insp-cmd");
    gtk_box_append(GTK_BOX(s3), cl_h);
    gtk_box_append(GTK_BOX(s3), win->insp_cmd_lbl);
    gtk_box_append(GTK_BOX(vbox), s3);

    /* Nice */
    GtkWidget *s4 = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_add_css_class(s4, "mon-insp-sec");
    GtkWidget *nr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *nh = gtk_label_new("NICE PRIORITY");
    gtk_label_set_xalign(GTK_LABEL(nh), 0.0f);
    gtk_widget_set_hexpand(nh, TRUE);
    gtk_widget_add_css_class(nh, "mon-insp-sec-lbl");
    win->insp_nice_lbl = gtk_label_new("0");
    gtk_box_append(GTK_BOX(nr), nh);
    gtk_box_append(GTK_BOX(nr), win->insp_nice_lbl);
    win->insp_nice_scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, -20.0, 19.0, 1.0);
    gtk_scale_set_draw_value(GTK_SCALE(win->insp_nice_scale), FALSE);
    g_signal_connect(win->insp_nice_scale, "value-changed", G_CALLBACK(on_nice_changed), win);
    gtk_box_append(GTK_BOX(s4), nr);
    gtk_box_append(GTK_BOX(s4), win->insp_nice_scale);
    gtk_box_append(GTK_BOX(vbox), s4);

    /* Signals */
    GtkWidget *s5 = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
    gtk_widget_add_css_class(s5, "mon-insp-sec");
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(grid), 5);
    gtk_grid_set_row_spacing(GTK_GRID(grid), 5);
    gtk_grid_set_column_homogeneous(GTK_GRID(grid), TRUE);

    GtkWidget *b_stop = gtk_button_new_with_label("SIGSTOP");
    GtkWidget *b_cont = gtk_button_new_with_label("SIGCONT");
    GtkWidget *b_term = gtk_button_new_with_label("SIGTERM");
    GtkWidget *b_kill = gtk_button_new_with_label("SIGKILL");
    gtk_widget_add_css_class(b_stop, "kajo-tool-btn");
    gtk_widget_add_css_class(b_stop, "compact");
    gtk_widget_add_css_class(b_cont, "kajo-tool-btn");
    gtk_widget_add_css_class(b_cont, "compact");
    gtk_widget_add_css_class(b_term, "kajo-tool-btn");
    gtk_widget_add_css_class(b_term, "compact");
    gtk_widget_add_css_class(b_kill, "kajo-btn-danger");
    gtk_widget_add_css_class(b_kill, "compact");
    g_signal_connect(b_stop, "clicked", G_CALLBACK(on_insp_stop), win);
    g_signal_connect(b_cont, "clicked", G_CALLBACK(on_insp_cont), win);
    g_signal_connect(b_term, "clicked", G_CALLBACK(on_term_clicked), win);
    g_signal_connect(b_kill, "clicked", G_CALLBACK(on_kill_clicked), win);
    gtk_grid_attach(GTK_GRID(grid), b_stop, 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), b_cont, 1, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), b_term, 0, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), b_kill, 1, 1, 1, 1);
    gtk_box_append(GTK_BOX(s5), grid);
    gtk_box_append(GTK_BOX(vbox), s5);

    return scroll;
}

GtkWidget *
monitor_procs_build(KajoMonitorWindow *win)
{
    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

    /* Ribbon */
    GtkWidget *rib = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_valign(rib, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(rib, "kajo-ribbon");

    win->proc_search = gtk_search_entry_new();
    gtk_widget_set_size_request(win->proc_search, 160, -1);
    gtk_widget_set_valign(win->proc_search, GTK_ALIGN_CENTER);
    gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(win->proc_search), "Filter name, PID…");
    gtk_widget_add_css_class(win->proc_search, "kajo-search-entry");
    g_signal_connect(win->proc_search, "search-changed", G_CALLBACK(on_search_changed), win);
    gtk_box_append(GTK_BOX(rib), win->proc_search);

    /* Scope segmented group */
    GtkWidget *scope_grp = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    win->scope_grp = scope_grp;
    gtk_widget_set_valign(scope_grp, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(scope_grp, "kajo-seg-group");
    const char *scopes[3] = { "APPS", "USER", "ALL" };
    for (int i = 0; i < 3; i++) {
        GtkWidget *b = gtk_toggle_button_new_with_label(scopes[i]);
        gtk_widget_set_focus_on_click(b, FALSE);
        gtk_widget_add_css_class(b, "kajo-seg-btn");
        if (i > 0)
            gtk_toggle_button_set_group(GTK_TOGGLE_BUTTON(b),
                                        GTK_TOGGLE_BUTTON(win->scope_btns[0]));
        else
            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(b), TRUE);
        g_signal_connect(b, "toggled", G_CALLBACK(on_scope_toggled), win);
        win->scope_btns[i] = b;
        gtk_box_append(GTK_BOX(scope_grp), b);
    }
    gtk_box_append(GTK_BOX(rib), scope_grp);

    /* Layout segmented group */
    GtkWidget *layout_grp = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    win->layout_grp = layout_grp;
    gtk_widget_set_valign(layout_grp, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(layout_grp, "kajo-seg-group");
    const char *layouts[2] = { "TREE", "FLAT" };
    for (int i = 0; i < 2; i++) {
        GtkWidget *b = gtk_toggle_button_new_with_label(layouts[i]);
        gtk_widget_set_focus_on_click(b, FALSE);
        gtk_widget_add_css_class(b, "kajo-seg-btn");
        if (i > 0)
            gtk_toggle_button_set_group(GTK_TOGGLE_BUTTON(b),
                                        GTK_TOGGLE_BUTTON(win->layout_btns[0]));
        else
            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(b), TRUE);
        g_signal_connect(b, "toggled", G_CALLBACK(on_layout_toggled), win);
        win->layout_btns[i] = b;
        gtk_box_append(GTK_BOX(layout_grp), b);
    }
    gtk_box_append(GTK_BOX(rib), layout_grp);

    /* Quick sort strip (clean alternative to custom ColumnView header overrides) */
    GtkWidget *sort_sp = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(sort_sp, TRUE);
    gtk_box_append(GTK_BOX(rib), sort_sp);

    win->btn_inspect = gtk_button_new_with_label("INSPECT");
    gtk_widget_set_valign(win->btn_inspect, GTK_ALIGN_CENTER);
    gtk_widget_set_focus_on_click(win->btn_inspect, FALSE);
    gtk_widget_set_sensitive(win->btn_inspect, FALSE);
    gtk_widget_add_css_class(win->btn_inspect, "kajo-tool-btn");
    gtk_widget_add_css_class(win->btn_inspect, "compact");
    g_signal_connect(win->btn_inspect, "clicked", G_CALLBACK(on_inspect_clicked), win);

    win->btn_term = gtk_button_new_with_label("TERM");
    gtk_widget_set_valign(win->btn_term, GTK_ALIGN_CENTER);
    gtk_widget_set_focus_on_click(win->btn_term, FALSE);
    gtk_widget_set_sensitive(win->btn_term, FALSE);
    gtk_widget_add_css_class(win->btn_term, "kajo-tool-btn");
    gtk_widget_add_css_class(win->btn_term, "compact");
    g_signal_connect(win->btn_term, "clicked", G_CALLBACK(on_term_clicked), win);

    win->btn_kill = gtk_button_new_with_label("KILL");
    gtk_widget_set_valign(win->btn_kill, GTK_ALIGN_CENTER);
    gtk_widget_set_focus_on_click(win->btn_kill, FALSE);
    gtk_widget_set_sensitive(win->btn_kill, FALSE);
    gtk_widget_add_css_class(win->btn_kill, "kajo-btn-danger");
    gtk_widget_add_css_class(win->btn_kill, "compact");
    g_signal_connect(win->btn_kill, "clicked", G_CALLBACK(on_kill_clicked), win);

    gtk_box_append(GTK_BOX(rib), win->btn_inspect);
    gtk_box_append(GTK_BOX(rib), win->btn_term);
    gtk_box_append(GTK_BOX(rib), win->btn_kill);
    gtk_box_append(GTK_BOX(root), rib);

    /* Inline confirm banner */
    win->confirm_banner = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_valign(win->confirm_banner, GTK_ALIGN_CENTER);
    gtk_widget_set_visible(win->confirm_banner, FALSE);
    gtk_widget_add_css_class(win->confirm_banner, "kajo-inline-banner");
    gtk_widget_add_css_class(win->confirm_banner, "urgent");

    win->confirm_lbl = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(win->confirm_lbl), 0.0f);
    gtk_widget_set_hexpand(win->confirm_lbl, TRUE);
    gtk_widget_set_valign(win->confirm_lbl, GTK_ALIGN_CENTER);

    GtkWidget *b_cancel = gtk_button_new_with_label("CANCEL");
    gtk_widget_add_css_class(b_cancel, "kajo-tool-btn");
    gtk_widget_add_css_class(b_cancel, "compact");
    g_signal_connect(b_cancel, "clicked", G_CALLBACK(on_confirm_cancel), win);

    GtkWidget *b_ok = gtk_button_new_with_label("CONFIRM");
    gtk_widget_add_css_class(b_ok, "kajo-btn-danger");
    gtk_widget_add_css_class(b_ok, "compact");
    g_signal_connect(b_ok, "clicked", G_CALLBACK(on_confirm_do), win);

    gtk_box_append(GTK_BOX(win->confirm_banner), win->confirm_lbl);
    gtk_box_append(GTK_BOX(win->confirm_banner), b_cancel);
    gtk_box_append(GTK_BOX(win->confirm_banner), b_ok);
    gtk_box_append(GTK_BOX(root), win->confirm_banner);

    /* Body: Sort bar + ColumnView + Inspector */
    GtkWidget *body = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_vexpand(body, TRUE);

    GtkWidget *tbl_col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_hexpand(tbl_col, TRUE);
    gtk_widget_set_vexpand(tbl_col, TRUE);

    win->proc_store = g_list_store_new(KAJO_TYPE_MON_PROC_ROW);
    win->proc_sel = gtk_single_selection_new(G_LIST_MODEL(g_object_ref(win->proc_store)));
    gtk_single_selection_set_autoselect(win->proc_sel, FALSE);
    gtk_single_selection_set_can_unselect(win->proc_sel, TRUE);
    g_signal_connect(win->proc_sel, "notify::selected-item", G_CALLBACK(on_sel_changed), win);

    win->proc_col_view = gtk_column_view_new(GTK_SELECTION_MODEL(win->proc_sel));
    gtk_column_view_set_show_row_separators(GTK_COLUMN_VIEW(win->proc_col_view), TRUE);
    gtk_column_view_set_show_column_separators(GTK_COLUMN_VIEW(win->proc_col_view), TRUE);
    gtk_widget_add_css_class(win->proc_col_view, "mon-proc-table");
    g_signal_connect(win->proc_col_view, "activate", G_CALLBACK(on_row_activate), win);

    win->col_name  = make_col("NAME",     G_CALLBACK(bind_name_cell),  FALSE, 220, TRUE,  MON_SORT_NAME);
    win->col_pid   = make_col("PID",      G_CALLBACK(bind_pid_cell),   TRUE,  92,  FALSE, MON_SORT_PID);
    win->col_state = make_col("ST",       G_CALLBACK(bind_state_cell), FALSE, 44,  FALSE, MON_SORT_STATE);
    win->col_cpu   = make_col("CPU %",    G_CALLBACK(bind_cpu_cell),   TRUE,  78,  FALSE, MON_SORT_CPU);
    win->col_mem   = make_col("MEMORY",   G_CALLBACK(bind_mem_cell),   TRUE,  90,  FALSE, MON_SORT_MEM);
    win->col_disk  = make_col("DISK R/W", G_CALLBACK(bind_disk_cell),  TRUE,  90,  FALSE, MON_SORT_DISK);
    win->col_gpu   = make_col("GPU %",    G_CALLBACK(bind_gpu_cell),   TRUE,  66,  FALSE, MON_SORT_GPU);
    win->col_user  = make_col("USER",     G_CALLBACK(bind_user_cell),  FALSE, 88,  FALSE, MON_SORT_USER);

    gtk_column_view_append_column(GTK_COLUMN_VIEW(win->proc_col_view), win->col_name);
    gtk_column_view_append_column(GTK_COLUMN_VIEW(win->proc_col_view), win->col_pid);
    gtk_column_view_append_column(GTK_COLUMN_VIEW(win->proc_col_view), win->col_state);
    gtk_column_view_append_column(GTK_COLUMN_VIEW(win->proc_col_view), win->col_cpu);
    gtk_column_view_append_column(GTK_COLUMN_VIEW(win->proc_col_view), win->col_mem);
    gtk_column_view_append_column(GTK_COLUMN_VIEW(win->proc_col_view), win->col_disk);
    gtk_column_view_append_column(GTK_COLUMN_VIEW(win->proc_col_view), win->col_gpu);
    gtk_column_view_append_column(GTK_COLUMN_VIEW(win->proc_col_view), win->col_user);

    gtk_column_view_sort_by_column(GTK_COLUMN_VIEW(win->proc_col_view),
                                   win->col_cpu, GTK_SORT_DESCENDING);
    GtkSorter *cv_sorter = gtk_column_view_get_sorter(GTK_COLUMN_VIEW(win->proc_col_view));
    if (cv_sorter)
        g_signal_connect(cv_sorter, "changed", G_CALLBACK(on_col_sorter_changed), win);

    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_widget_set_vexpand(scroll, TRUE);
    gtk_widget_set_hexpand(scroll, TRUE);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), win->proc_col_view);
    gtk_box_append(GTK_BOX(tbl_col), scroll);

    win->inspector = build_inspector(win);

    gtk_box_append(GTK_BOX(body), tbl_col);
    gtk_box_append(GTK_BOX(body), win->inspector);
    gtk_box_append(GTK_BOX(root), body);

    return root;
}

void
monitor_procs_apply_tier(KajoMonitorWindow *win, KajoColTier tier)
{
    if (!win || !win->col_name)
        return;
    gboolean insp = win->inspector_open;
    gtk_column_view_column_set_visible(win->col_user,  tier >= KAJO_COL_XL && !insp);
    gtk_column_view_column_set_visible(win->col_gpu,   tier >= KAJO_COL_XL || (tier >= KAJO_COL_L && !insp));
    gtk_column_view_column_set_visible(win->col_disk,  tier >= KAJO_COL_XL || (tier >= KAJO_COL_L && !insp));
    gtk_column_view_column_set_visible(win->col_state, tier >= KAJO_COL_L);
    gtk_column_view_column_set_visible(win->col_pid,   tier >= KAJO_COL_M && !(tier == KAJO_COL_M && insp));
    gtk_widget_set_visible(win->btn_inspect, tier >= KAJO_COL_M);
    gtk_widget_set_size_request(win->proc_search, tier == KAJO_COL_S ? 110 : 180, -1);
    if (win->scope_grp)
        gtk_widget_set_visible(win->scope_grp, tier >= KAJO_COL_M);
    if (win->layout_grp)
        gtk_widget_set_visible(win->layout_grp, tier >= KAJO_COL_L);
}

void
monitor_procs_focus_search(KajoMonitorWindow *win)
{
    if (win && win->proc_search)
        gtk_widget_grab_focus(win->proc_search);
}

void
monitor_procs_open_inspector(KajoMonitorWindow *win)
{
    if (!win || !win->inspector)
        return;
    if (win->sel_pid <= 0 && win->last_snap && win->last_snap->procs->len > 0) {
        const MonitorProc *best = g_ptr_array_index(win->last_snap->procs, 0);
        for (guint i = 1; i < win->last_snap->procs->len; i++) {
            const MonitorProc *c = g_ptr_array_index(win->last_snap->procs, i);
            if (c->uid == win->my_uid &&
                (best->uid != win->my_uid || c->cpu_pct > best->cpu_pct ||
                 (c->cpu_pct == best->cpu_pct && c->rss_kb > best->rss_kb))) {
                best = c;
            }
        }
        win->sel_pid = best->pid;
        g_clear_pointer(&win->sel_group_unit, g_free);
    }
    win->inspector_open = TRUE;
    win->insp_detail_pid = 0;
    gtk_widget_set_visible(win->inspector, TRUE);
    monitor_procs_apply_tier(win, win->tier);
    sync_action_buttons(win);
    update_inspector(win, win->last_snap);
}

void
monitor_procs_toggle_inspector(KajoMonitorWindow *win)
{
    if (!win || !win->inspector)
        return;
    win->inspector_open = !win->inspector_open;
    gtk_widget_set_visible(win->inspector, win->inspector_open);
    monitor_procs_apply_tier(win, win->tier);
    if (win->inspector_open) {
        win->insp_detail_pid = 0;
        update_inspector(win, win->last_snap);
    }
}

void
monitor_procs_prompt_signal(KajoMonitorWindow *win, int sig)
{
    if (!win || (win->sel_pid <= 0 && !win->sel_group_unit))
        return;
    win->pending_signal = sig;
    win->pending_pid = win->sel_pid;
    g_free(win->pending_unit);
    win->pending_unit = g_strdup(win->sel_group_unit);

    const char *sname = (sig == SIGKILL) ? "SIGKILL" : "SIGTERM";
    g_autofree char *msg = win->pending_pid > 0
        ? g_strdup_printf("Send %s to PID %d?", sname, (int)win->pending_pid)
        : g_strdup_printf("Send %s to user processes in %s?", sname, win->pending_unit);
    gtk_label_set_text(GTK_LABEL(win->confirm_lbl), msg);
    gtk_widget_set_visible(win->confirm_banner, TRUE);
}

gboolean
monitor_procs_handle_escape(KajoMonitorWindow *win)
{
    if (win->confirm_banner && gtk_widget_get_visible(win->confirm_banner)) {
        on_confirm_cancel(NULL, win);
        return TRUE;
    }
    if (win->inspector_open) {
        on_insp_close(NULL, win);
        return TRUE;
    }
    if (win->search_folded && win->search_folded[0]) {
        gtk_editable_set_text(GTK_EDITABLE(win->proc_search), "");
        return TRUE;
    }
    return FALSE;
}

void
monitor_procs_dispose(KajoMonitorWindow *win)
{
    g_clear_pointer(&win->insp_graph, monitor_graph_free);
    g_clear_object(&win->proc_store);
    win->proc_sel = NULL; /* Owned by proc_col_view (transfer full) */
}
