#include "mod_window_private.h"
#include "mod_library_model.h"
#include "mod_index_enrich.h"
#include "../common/kajo_match.h"
#include "../common/kajo_search_db.h"

/* =========================================================================
 * KajoModLibNode: GObject wrapper for Explorer tree & flat content models
 * ========================================================================= */

#define KAJO_TYPE_MOD_LIB_NODE (kajo_mod_lib_node_get_type())
G_DECLARE_FINAL_TYPE(KajoModLibNode, kajo_mod_lib_node, KAJO, MOD_LIB_NODE, GObject)

struct _KajoModLibNode {
    GObject              parent_instance;
    KajoModLibEntryKind  kind;
    gchar               *name;
    gchar               *path;
    gchar               *archive_member;
    KajoModEngineKind    engine;
    KajoModNfo          *nfo;
    gchar               *meta_subtitle;
    gchar               *rel_subpath;
    GListStore          *children; /* Container-only children for left tree */
    gboolean             loaded;
    gboolean             loading;
    gboolean             is_root;
};

G_DEFINE_TYPE(KajoModLibNode, kajo_mod_lib_node, G_TYPE_OBJECT)

static void
kajo_mod_lib_node_finalize(GObject *obj)
{
    KajoModLibNode *self = KAJO_MOD_LIB_NODE(obj);
    g_free(self->name);
    g_free(self->path);
    g_free(self->archive_member);
    g_free(self->meta_subtitle);
    g_free(self->rel_subpath);
    if (self->nfo)
        kajo_mod_nfo_unref(self->nfo);
    g_clear_object(&self->children);
    G_OBJECT_CLASS(kajo_mod_lib_node_parent_class)->finalize(obj);
}

static void
kajo_mod_lib_node_class_init(KajoModLibNodeClass *klass)
{
    GObjectClass *oc = G_OBJECT_CLASS(klass);
    oc->finalize = kajo_mod_lib_node_finalize;
}

static void
kajo_mod_lib_node_init(KajoModLibNode *self G_GNUC_UNUSED)
{
}

static KajoModLibNode *
lib_node_new_from_entry(const KajoModLibEntry *e)
{
    KajoModLibNode *n = g_object_new(KAJO_TYPE_MOD_LIB_NODE, NULL);
    n->kind           = e->kind;
    n->name           = g_strdup(e->name);
    n->path           = g_strdup(e->path);
    n->archive_member = g_strdup(e->archive_member);
    n->engine         = e->engine;
    n->nfo            = kajo_mod_nfo_ref(e->nfo);
    return n;
}

static KajoModLibNode *
lib_node_new_root(const gchar *dir_path)
{
    g_autofree gchar *base = g_path_get_basename(dir_path);
    KajoModLibNode *n = g_object_new(KAJO_TYPE_MOD_LIB_NODE, NULL);
    n->kind    = KAJO_MOD_LIB_DIR;
    n->name    = g_strdup((base && *base && g_strcmp0(base, "/") != 0) ? base : dir_path);
    n->path    = g_strdup(dir_path);
    n->engine  = KAJO_MOD_ENGINE_NONE;
    n->is_root = TRUE;
    return n;
}

/* =========================================================================
 * KajoModLibraryView: 2-Pane Windows-Explorer UI (Folders | Flat Contents)
 * ========================================================================= */

typedef enum {
    LIB_ENG_ALL = 0,
    LIB_ENG_UADE,
    LIB_ENG_SID,
    LIB_ENG_GME,
    LIB_ENG_MPT,
} KajoModLibEngineFilter;

typedef struct {
    gchar               *path;
    KajoModLibEntryKind  kind;
} ModNavHistEntry;

static void
mod_nav_hist_entry_free(gpointer data)
{
    ModNavHistEntry *e = (ModNavHistEntry *)data;
    if (!e) return;
    g_free(e->path);
    g_free(e);
}

struct _KajoModLibraryView {
    GtkWidget             *pane_vbox;
    GtkWidget             *roots_flow;
    GtkWidget             *list_stack;
    GtkWidget             *explorer_paned;
    GtkWidget             *tree_pane;
    GtkWidget             *lbl_tree_count;
    GtkWidget             *tree_list;
    GtkWidget             *right_pane;
    GtkWidget             *btn_tree_toggle;
    GtkWidget             *btn_nav_back;
    GtkWidget             *btn_nav_fwd;
    GtkWidget             *btn_nav_up;
    GtkWidget             *crumb_box;
    GtkWidget             *btn_play_all;
    GtkWidget             *btn_add_all;
    GtkWidget             *btn_eng[5];
    GtkWidget             *entry_search;
    GtkWidget             *btn_scope_folder;
    GtkWidget             *btn_scope_all;
    GtkWidget             *badge_lazy;
    GtkWidget             *content_list;
    GtkWidget             *lbl_content_empty;

    /* Left Folder & Archive Tree Model */
    GListStore            *tree_root_store;
    GtkTreeListModel      *tree_model;
    GtkSingleSelection    *tree_selection;
    GCancellable          *tree_cancellable;
    guint                  tree_pending;
    gboolean               syncing_tree_selection;

    /* Right Flat Content Model */
    GListStore            *content_store;
    GtkCustomFilter       *content_filter;
    GtkFilterListModel    *content_filter_model;
    GtkSingleSelection    *content_selection;
    GCancellable          *content_cancellable;
    guint64                content_gen;
    gboolean               content_pending;

    KajoModLibEngineFilter  eng_filter;
    gboolean                search_all_roots;
    gboolean                suppress_scope_cb;
    guint                   all_roots_debounce_id;
    guint64                 all_roots_gen;
    GCancellable           *all_roots_cancellable;
    GCancellable           *index_sync_cancel;
    guint                   index_poll_id;
    gboolean                index_daemon_online;
    gboolean                index_daemon_scanning;
    gboolean                index_was_scanning;
    gint64                  index_files_count;
    gchar                  *search_low;
    gchar                  *selected_path;
    KajoModLibEntryKind     selected_kind;
    GPtrArray              *loaded_root_paths;
    GPtrArray              *nav_history;
    int                     nav_history_pos;
    gboolean                nav_from_history;
    KajoResponsivePaneState tree_pane_state;
    int                     eff_w;
};

static const gchar *
badge_for_lib_node(const KajoModLibNode *node)
{
    if (!node) return "";
    if (node->kind == KAJO_MOD_LIB_DIR)     return "FOLDER";
    if (node->kind == KAJO_MOD_LIB_ARCHIVE) return "ARCHIVE";
    switch (node->engine) {
    case KAJO_MOD_ENGINE_UADE:      return "UADE";
    case KAJO_MOD_ENGINE_SIDPLAYFP: return "SID";
    case KAJO_MOD_ENGINE_GME:       return "GME";
    case KAJO_MOD_ENGINE_OPENMPT:   return "MPT";
    case KAJO_MOD_ENGINE_XMP:       return "XMP";
    default:                        return "";
    }
}

static gboolean
engine_matches_filter(KajoModEngineKind kind, KajoModLibEngineFilter filter)
{
    switch (filter) {
    case LIB_ENG_ALL:  return TRUE;
    case LIB_ENG_UADE: return kind == KAJO_MOD_ENGINE_UADE;
    case LIB_ENG_SID:  return kind == KAJO_MOD_ENGINE_SIDPLAYFP;
    case LIB_ENG_GME:  return kind == KAJO_MOD_ENGINE_GME;
    case LIB_ENG_MPT:  return kind == KAJO_MOD_ENGINE_OPENMPT || kind == KAJO_MOD_ENGINE_XMP;
    default:           return TRUE;
    }
}

static gboolean
node_text_matches(const KajoModLibNode *node, const gchar *q_fold)
{
    if (!q_fold || !*q_fold)
        return TRUE;
    const gchar *fields[4] = {
        node->name, node->path, node->archive_member, node->meta_subtitle
    };
    return kajo_match_folded_fields(q_fold, fields, 4, KAJO_MATCH_SUBSTRING).matched;
}

static void
update_lazy_badge(KajoModLibraryView *lv)
{
    if (!lv || !GTK_IS_LABEL(lv->badge_lazy))
        return;
    if (lv->search_all_roots) {
        if (lv->index_daemon_scanning || lv->content_pending) {
            gtk_label_set_text(GTK_LABEL(lv->badge_lazy),
                               lv->index_daemon_scanning ? "INDEXING..." : "SEARCHING...");
            gtk_widget_add_css_class(lv->badge_lazy, "scanning");
        } else if (!lv->index_daemon_online) {
            gtk_label_set_text(GTK_LABEL(lv->badge_lazy), "OFFLINE");
            gtk_widget_remove_css_class(lv->badge_lazy, "scanning");
        } else {
            gtk_label_set_text(GTK_LABEL(lv->badge_lazy), "INDEXED");
            gtk_widget_remove_css_class(lv->badge_lazy, "scanning");
        }
        return;
    }
    gboolean busy = (lv->tree_pending > 0 || lv->content_pending);
    if (busy) {
        gtk_label_set_text(GTK_LABEL(lv->badge_lazy), "SCANNING...");
        gtk_widget_add_css_class(lv->badge_lazy, "scanning");
    } else {
        gtk_label_set_text(GTK_LABEL(lv->badge_lazy), "LAZY FS");
        gtk_widget_remove_css_class(lv->badge_lazy, "scanning");
    }
}

/* =========================================================================
 * Right-Pane Filter & Breadcrumbs
 * ========================================================================= */

static gboolean
content_filter_match_cb(gpointer item, gpointer user_data)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(user_data);
    if (!self || !self->lib_view || !KAJO_IS_MOD_LIB_NODE(item))
        return TRUE;

    KajoModLibraryView *lv = self->lib_view;
    KajoModLibNode *node = KAJO_MOD_LIB_NODE(item);

    if (lv->search_all_roots)
        return engine_matches_filter(node->engine, lv->eng_filter);

    if (node->kind == KAJO_MOD_LIB_DIR || node->kind == KAJO_MOD_LIB_ARCHIVE) {
        return (!lv->search_low || !*lv->search_low) || node_text_matches(node, lv->search_low);
    }

    return engine_matches_filter(node->engine, lv->eng_filter) &&
           node_text_matches(node, lv->search_low);
}

static void select_container(KajoModWindow       *self,
                             const gchar         *path,
                             KajoModLibEntryKind  kind,
                             gboolean             sync_tree);

static void
on_crumb_clicked(GtkButton *btn, gpointer user_data)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(user_data);
    const gchar *path = g_object_get_data(G_OBJECT(btn), "crumb-path");
    KajoModLibEntryKind kind = (KajoModLibEntryKind)GPOINTER_TO_INT(
        g_object_get_data(G_OBJECT(btn), "crumb-kind"));
    if (path && *path)
        select_container(self, path, kind, TRUE);
}

static const gchar *
find_matching_root_prefix(const GPtrArray *roots, const gchar *path)
{
    if (!roots || !path) return NULL;
    const gchar *best = NULL;
    gsize best_len = 0;
    for (guint i = 0; i < roots->len; i++) {
        const gchar *r = g_ptr_array_index(roots, i);
        if (!r || !*r) continue;
        gsize len = strlen(r);
        if (g_strcmp0(path, r) == 0 ||
            (g_str_has_prefix(path, r) && (path[len] == '/' || (len == 1 && r[0] == '/')))) {
            if (len > best_len) {
                best = r;
                best_len = len;
            }
        }
    }
    return best;
}

static void
append_crumb_button(KajoModWindow       *self,
                    const gchar         *label,
                    const gchar         *path,
                    KajoModLibEntryKind  kind,
                    gboolean             is_current,
                    gboolean             prepend_sep)
{
    KajoModLibraryView *lv = self->lib_view;
    if (prepend_sep) {
        GtkWidget *sep = gtk_label_new("▸");
        gtk_widget_add_css_class(sep, "mod-crumb-sep");
        gtk_widget_set_valign(sep, GTK_ALIGN_CENTER);
        gtk_box_append(GTK_BOX(lv->crumb_box), sep);
    }

    GtkWidget *btn = gtk_button_new_with_label(label);
    gtk_widget_add_css_class(btn, "mod-crumb-btn");
    if (is_current)
        gtk_widget_add_css_class(btn, "current");
    gtk_widget_set_tooltip_text(btn, path);
    gtk_widget_set_valign(btn, GTK_ALIGN_CENTER);
    g_object_set_data_full(G_OBJECT(btn), "crumb-path", g_strdup(path), g_free);
    g_object_set_data(G_OBJECT(btn), "crumb-kind", GINT_TO_POINTER((int)kind));
    g_signal_connect(btn, "clicked", G_CALLBACK(on_crumb_clicked), self);
    gtk_box_append(GTK_BOX(lv->crumb_box), btn);
}

static void
rebuild_breadcrumbs(KajoModWindow *self)
{
    KajoModLibraryView *lv = self->lib_view;
    if (!lv || !lv->crumb_box) return;

    GtkWidget *child = NULL;
    while ((child = gtk_widget_get_first_child(lv->crumb_box)) != NULL) {
        gtk_box_remove(GTK_BOX(lv->crumb_box), child);
    }

    if (!lv->selected_path || *lv->selected_path == '\0')
        return;

    const gchar *root = find_matching_root_prefix(lv->loaded_root_paths, lv->selected_path);
    if (!root) {
        g_autofree gchar *base = g_path_get_basename(lv->selected_path);
        append_crumb_button(self,
                            (base && *base) ? base : lv->selected_path,
                            lv->selected_path,
                            lv->selected_kind,
                            TRUE,
                            FALSE);
        return;
    }

    g_autofree gchar *root_base = g_path_get_basename(root);
    const gchar *root_label = (root_base && *root_base && g_strcmp0(root_base, "/") != 0)
                            ? root_base : root;
    const gchar *rest = lv->selected_path + strlen(root);
    while (*rest == '/') rest++;

    append_crumb_button(self, root_label, root, KAJO_MOD_LIB_DIR, *rest == '\0', FALSE);
    if (*rest == '\0')
        return;

    g_auto(GStrv) parts = g_strsplit(rest, "/", -1);
    GString *accum = g_string_new(root);
    for (int i = 0; parts && parts[i] != NULL; i++) {
        if (parts[i][0] == '\0') continue;
        gboolean is_last = (parts[i + 1] == NULL);
        if (accum->len == 0 || accum->str[accum->len - 1] != '/')
            g_string_append_c(accum, '/');
        g_string_append(accum, parts[i]);
        KajoModLibEntryKind seg_kind = (is_last && lv->selected_kind == KAJO_MOD_LIB_ARCHIVE)
                                     ? KAJO_MOD_LIB_ARCHIVE
                                     : KAJO_MOD_LIB_DIR;
        append_crumb_button(self, parts[i], accum->str, seg_kind, is_last, TRUE);
    }
    g_string_free(accum, TRUE);
}

/* =========================================================================
 * Async Loaders: Left Container Tree & Right Flat Content List
 * ========================================================================= */

typedef struct {
    GWeakRef            win_ref;
    GWeakRef            node_ref;
    gchar              *path;
    KajoModLibEntryKind kind;
    guint64             gen;
} ExplorerLoadCtx;

static void
explorer_load_ctx_free(gpointer data)
{
    ExplorerLoadCtx *ctx = (ExplorerLoadCtx *)data;
    if (!ctx) return;
    g_weak_ref_clear(&ctx->win_ref);
    g_weak_ref_clear(&ctx->node_ref);
    g_free(ctx->path);
    g_free(ctx);
}

static void
tree_load_task_thread(GTask        *task,
                      gpointer      source_object G_GNUC_UNUSED,
                      gpointer      task_data,
                      GCancellable *cancellable)
{
    ExplorerLoadCtx *ctx = (ExplorerLoadCtx *)task_data;
    GError *err = NULL;
    GPtrArray *entries = kajo_mod_library_list_containers(ctx->path, cancellable, &err);
    if (!entries) {
        g_task_return_error(task, err);
        return;
    }
    g_task_return_pointer(task, entries, (GDestroyNotify)g_ptr_array_unref);
}

static void
on_tree_load_done(GObject      *source_object G_GNUC_UNUSED,
                  GAsyncResult *res,
                  gpointer      user_data G_GNUC_UNUSED)
{
    GTask *task = G_TASK(res);
    ExplorerLoadCtx *ctx = (ExplorerLoadCtx *)g_task_get_task_data(task);
    g_autoptr(GError) err = NULL;
    g_autoptr(GPtrArray) entries = g_task_propagate_pointer(task, &err);

    if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        return;

    g_autoptr(KajoModWindow) self = ctx ? g_weak_ref_get(&ctx->win_ref) : NULL;
    g_autoptr(KajoModLibNode) node = ctx ? g_weak_ref_get(&ctx->node_ref) : NULL;
    if (!self || !self->lib_view || !node || !node->children)
        return;

    KajoModLibraryView *lv = self->lib_view;
    if (lv->tree_pending > 0)
        lv->tree_pending--;
    update_lazy_badge(lv);

    node->loading = FALSE;
    node->loaded  = TRUE;

    guint old_n = g_list_model_get_n_items(G_LIST_MODEL(node->children));
    if (!err && entries && entries->len > 0) {
        guint n = entries->len;
        g_autofree gpointer *arr = g_new0(gpointer, n);
        for (guint i = 0; i < n; i++) {
            const KajoModLibEntry *e = g_ptr_array_index(entries, i);
            arr[i] = lib_node_new_from_entry(e);
        }
        g_list_store_splice(node->children, 0, old_n, arr, n);
        for (guint i = 0; i < n; i++)
            g_object_unref(arr[i]);
    } else if (old_n > 0) {
        g_list_store_splice(node->children, 0, old_n, NULL, 0);
    }
}

static GListModel *
tree_create_child_model_cb(gpointer item, gpointer user_data)
{
    KajoModLibNode *node = KAJO_MOD_LIB_NODE(item);
    /* Left tree shows directories + archives; only directories expand further */
    if (!node || node->kind != KAJO_MOD_LIB_DIR)
        return NULL;

    if (!node->children)
        node->children = g_list_store_new(KAJO_TYPE_MOD_LIB_NODE);

    GWeakRef *win_wr = (GWeakRef *)user_data;
    g_autoptr(KajoModWindow) self = win_wr ? g_weak_ref_get(win_wr) : NULL;
    if (self && self->lib_view && !node->loaded && !node->loading && node->path) {
        node->loading = TRUE;
        self->lib_view->tree_pending++;
        update_lazy_badge(self->lib_view);

        ExplorerLoadCtx *ctx = g_new0(ExplorerLoadCtx, 1);
        g_weak_ref_init(&ctx->win_ref, self);
        g_weak_ref_init(&ctx->node_ref, node);
        ctx->kind = KAJO_MOD_LIB_DIR;
        ctx->path = g_strdup(node->path);

        g_autoptr(GTask) task = g_task_new(NULL, self->lib_view->tree_cancellable,
                                           on_tree_load_done, NULL);
        g_task_set_task_data(task, ctx, explorer_load_ctx_free);
        g_task_run_in_thread(task, tree_load_task_thread);
    }

    return g_object_ref(G_LIST_MODEL(node->children));
}

static void
content_load_task_thread(GTask        *task,
                         gpointer      source_object G_GNUC_UNUSED,
                         gpointer      task_data,
                         GCancellable *cancellable)
{
    ExplorerLoadCtx *ctx = (ExplorerLoadCtx *)task_data;
    GError *err = NULL;
    GPtrArray *entries = (ctx->kind == KAJO_MOD_LIB_ARCHIVE)
                       ? kajo_mod_library_list_archive(ctx->path, cancellable, &err)
                       : kajo_mod_library_list_dir(ctx->path, cancellable, &err);
    if (!entries) {
        g_task_return_error(task, err);
        return;
    }
    g_task_return_pointer(task, entries, (GDestroyNotify)g_ptr_array_unref);
}

static void
update_content_empty_hint(KajoModLibraryView *lv, const gchar *custom_msg)
{
    if (!lv || !GTK_IS_LABEL(lv->lbl_content_empty))
        return;
    if (custom_msg) {
        gtk_label_set_text(GTK_LABEL(lv->lbl_content_empty), custom_msg);
        gtk_widget_set_visible(lv->lbl_content_empty, TRUE);
        return;
    }
    guint n_vis = lv->content_filter_model
                ? g_list_model_get_n_items(G_LIST_MODEL(lv->content_filter_model))
                : 0;
    if (n_vis == 0 && !lv->content_pending && (lv->selected_path || lv->search_all_roots)) {
        const gchar *msg = lv->search_all_roots
            ? "No indexed tracks match across pinned roots."
            : "No playable files or folders match the current filter.";
        gtk_label_set_text(GTK_LABEL(lv->lbl_content_empty), msg);
        gtk_widget_set_visible(lv->lbl_content_empty, TRUE);
    } else {
        gtk_widget_set_visible(lv->lbl_content_empty, FALSE);
    }
}

static void
on_content_load_done(GObject      *source_object G_GNUC_UNUSED,
                     GAsyncResult *res,
                     gpointer      user_data G_GNUC_UNUSED)
{
    GTask *task = G_TASK(res);
    ExplorerLoadCtx *ctx = (ExplorerLoadCtx *)g_task_get_task_data(task);
    g_autoptr(GError) err = NULL;
    g_autoptr(GPtrArray) entries = g_task_propagate_pointer(task, &err);

    if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        return;

    g_autoptr(KajoModWindow) self = ctx ? g_weak_ref_get(&ctx->win_ref) : NULL;
    if (!self || !self->lib_view || ctx->gen != self->lib_view->content_gen)
        return;

    KajoModLibraryView *lv = self->lib_view;
    lv->content_pending = FALSE;
    update_lazy_badge(lv);

    guint old_n = g_list_model_get_n_items(G_LIST_MODEL(lv->content_store));
    if (err) {
        g_list_store_splice(lv->content_store, 0, old_n, NULL, 0);
        update_content_empty_hint(lv, err->message ? err->message : "Unable to read folder");
        return;
    }

    if (!entries || entries->len == 0) {
        g_list_store_splice(lv->content_store, 0, old_n, NULL, 0);
        update_content_empty_hint(lv, "Empty folder / no supported tracks");
        return;
    }

    guint n = entries->len;
    g_autofree gpointer *arr = g_new0(gpointer, n);
    for (guint i = 0; i < n; i++) {
        const KajoModLibEntry *e = g_ptr_array_index(entries, i);
        arr[i] = lib_node_new_from_entry(e);
    }
    g_list_store_splice(lv->content_store, 0, old_n, arr, n);
    for (guint i = 0; i < n; i++)
        g_object_unref(arr[i]);

    update_content_empty_hint(lv, NULL);
}

static void
sync_tree_selection_to_path(KajoModWindow *self, const gchar *path)
{
    KajoModLibraryView *lv = self ? self->lib_view : NULL;
    if (!lv || !lv->tree_selection || !path)
        return;

    lv->syncing_tree_selection = TRUE;
    guint n = g_list_model_get_n_items(G_LIST_MODEL(lv->tree_selection));
    for (guint i = 0; i < n; i++) {
        g_autoptr(GtkTreeListRow) trow = GTK_TREE_LIST_ROW(
            g_list_model_get_item(G_LIST_MODEL(lv->tree_selection), i));
        if (!trow) continue;
        g_autoptr(KajoModLibNode) node = KAJO_MOD_LIB_NODE(gtk_tree_list_row_get_item(trow));
        if (node && g_strcmp0(node->path, path) == 0) {
            if (node->kind == KAJO_MOD_LIB_DIR)
                gtk_tree_list_row_set_expanded(trow, TRUE);
            gtk_single_selection_set_selected(lv->tree_selection, i);
            gtk_list_view_scroll_to(GTK_LIST_VIEW(lv->tree_list),
                                    i, GTK_LIST_SCROLL_SELECT, NULL);
            break;
        }
    }
    lv->syncing_tree_selection = FALSE;
}

static gboolean
compute_parent_container(KajoModLibraryView  *lv,
                         gchar              **out_parent,
                         KajoModLibEntryKind *out_kind)
{
    if (out_parent) *out_parent = NULL;
    if (out_kind)   *out_kind = KAJO_MOD_LIB_DIR;
    if (!lv || !lv->selected_path || *lv->selected_path == '\0')
        return FALSE;

    const gchar *root = find_matching_root_prefix(lv->loaded_root_paths, lv->selected_path);
    if (!root)
        return FALSE;
    if (lv->selected_kind != KAJO_MOD_LIB_ARCHIVE && g_strcmp0(lv->selected_path, root) == 0)
        return FALSE;

    gchar *parent = g_path_get_dirname(lv->selected_path);
    if (!parent || g_strcmp0(parent, ".") == 0 || g_strcmp0(parent, lv->selected_path) == 0) {
        g_free(parent);
        return FALSE;
    }
    gsize rlen = strlen(root);
    if (g_strcmp0(parent, root) != 0 &&
        !(g_str_has_prefix(parent, root) && (parent[rlen] == '/' || (rlen == 1 && root[0] == '/')))) {
        g_free(parent);
        return FALSE;
    }
    if (out_parent) *out_parent = parent;
    else g_free(parent);
    if (out_kind) *out_kind = KAJO_MOD_LIB_DIR;
    return TRUE;
}

static void
sync_explorer_nav_buttons(KajoModWindow *self)
{
    KajoModLibraryView *lv = self ? self->lib_view : NULL;
    if (!lv) return;

    gboolean can_back = (lv->nav_history && lv->nav_history_pos > 0);
    gboolean can_fwd  = (lv->nav_history && lv->nav_history_pos >= 0 &&
                         lv->nav_history_pos + 1 < (int)lv->nav_history->len);
    gboolean can_up   = compute_parent_container(lv, NULL, NULL);

    if (lv->btn_nav_back) gtk_widget_set_sensitive(lv->btn_nav_back, can_back);
    if (lv->btn_nav_fwd)  gtk_widget_set_sensitive(lv->btn_nav_fwd, can_fwd);
    if (lv->btn_nav_up)   gtk_widget_set_sensitive(lv->btn_nav_up, can_up);
}

static void
sync_scope_ui_state(KajoModLibraryView *lv, gboolean is_all)
{
    if (!lv) return;
    lv->search_all_roots = is_all;
    lv->suppress_scope_cb = TRUE;
    if (lv->btn_scope_folder && GTK_IS_TOGGLE_BUTTON(lv->btn_scope_folder)) {
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(lv->btn_scope_folder), !is_all);
        if (!is_all) gtk_widget_add_css_class(lv->btn_scope_folder, "active");
        else         gtk_widget_remove_css_class(lv->btn_scope_folder, "active");
    }
    if (lv->btn_scope_all && GTK_IS_TOGGLE_BUTTON(lv->btn_scope_all)) {
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(lv->btn_scope_all), is_all);
        if (is_all) gtk_widget_add_css_class(lv->btn_scope_all, "active");
        else        gtk_widget_remove_css_class(lv->btn_scope_all, "active");
    }
    lv->suppress_scope_cb = FALSE;
    if (lv->entry_search && GTK_IS_SEARCH_ENTRY(lv->entry_search)) {
        gtk_search_entry_set_placeholder_text(
            GTK_SEARCH_ENTRY(lv->entry_search),
            is_all ? "Search all roots (Ctrl+Shift+F)..." : "Filter folder (Ctrl+F)...");
    }
}

static void
select_container(KajoModWindow       *self,
                 const gchar         *path,
                 KajoModLibEntryKind  kind,
                 gboolean             sync_tree)
{
    if (!self || !self->lib_view || !path || *path == '\0')
        return;

    KajoModLibraryView *lv = self->lib_view;
    if (lv->search_all_roots) {
        g_clear_handle_id(&lv->all_roots_debounce_id, g_source_remove);
        if (lv->all_roots_cancellable) {
            g_cancellable_cancel(lv->all_roots_cancellable);
            g_clear_object(&lv->all_roots_cancellable);
        }
        lv->all_roots_gen++;
        sync_scope_ui_state(lv, FALSE);
    }
    if (lv->content_cancellable) {
        g_cancellable_cancel(lv->content_cancellable);
        g_clear_object(&lv->content_cancellable);
    }
    lv->content_cancellable = g_cancellable_new();
    lv->content_gen++;
    lv->content_pending = TRUE;

    if (!lv->nav_from_history && lv->nav_history) {
        gboolean same_top = FALSE;
        if (lv->nav_history_pos >= 0 && lv->nav_history_pos < (int)lv->nav_history->len) {
            const ModNavHistEntry *top = g_ptr_array_index(lv->nav_history, (guint)lv->nav_history_pos);
            same_top = (top && top->kind == kind && g_strcmp0(top->path, path) == 0);
        }
        if (!same_top) {
            if (lv->nav_history_pos + 1 < (int)lv->nav_history->len)
                g_ptr_array_set_size(lv->nav_history, (guint)(lv->nav_history_pos + 1));
            ModNavHistEntry *he = g_new0(ModNavHistEntry, 1);
            he->path = g_strdup(path);
            he->kind = kind;
            g_ptr_array_add(lv->nav_history, he);
            lv->nav_history_pos = (int)lv->nav_history->len - 1;
        }
    }

    if (lv->selected_path != path) {
        g_free(lv->selected_path);
        lv->selected_path = g_strdup(path);
    }
    lv->selected_kind = kind;

    rebuild_breadcrumbs(self);
    sync_explorer_nav_buttons(self);
    update_lazy_badge(lv);
    gtk_widget_set_visible(lv->lbl_content_empty, FALSE);

    guint old_n = g_list_model_get_n_items(G_LIST_MODEL(lv->content_store));
    if (old_n > 0)
        g_list_store_splice(lv->content_store, 0, old_n, NULL, 0);

    if (sync_tree)
        sync_tree_selection_to_path(self, path);

    ExplorerLoadCtx *ctx = g_new0(ExplorerLoadCtx, 1);
    g_weak_ref_init(&ctx->win_ref, self);
    ctx->kind = kind;
    ctx->path = g_strdup(path);
    ctx->gen  = lv->content_gen;

    g_autoptr(GTask) task = g_task_new(NULL, lv->content_cancellable,
                                       on_content_load_done, NULL);
    g_task_set_task_data(task, ctx, explorer_load_ctx_free);
    g_task_run_in_thread(task, content_load_task_thread);
}

/* =========================================================================
 * Left Tree Selection & Activation
 * ========================================================================= */

static void
on_tree_selection_changed(GtkSingleSelection *sel,
                          GParamSpec         *pspec G_GNUC_UNUSED,
                          gpointer            user_data)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(user_data);
    if (!self || !self->lib_view || self->lib_view->syncing_tree_selection)
        return;

    GtkTreeListRow *trow = GTK_TREE_LIST_ROW(gtk_single_selection_get_selected_item(sel));
    if (!trow) return;
    g_autoptr(KajoModLibNode) node = KAJO_MOD_LIB_NODE(gtk_tree_list_row_get_item(trow));
    if (node && node->path)
        select_container(self, node->path, node->kind, FALSE);
}

static void
on_tree_list_activate(GtkListView *view G_GNUC_UNUSED, guint pos, gpointer user_data)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(user_data);
    if (!self || !self->lib_view || !self->lib_view->tree_selection)
        return;

    g_autoptr(GtkTreeListRow) trow = GTK_TREE_LIST_ROW(
        g_list_model_get_item(G_LIST_MODEL(self->lib_view->tree_selection), pos));
    if (!trow) return;
    g_autoptr(KajoModLibNode) node = KAJO_MOD_LIB_NODE(gtk_tree_list_row_get_item(trow));
    if (!node || !node->path) return;

    if (node->kind == KAJO_MOD_LIB_DIR)
        gtk_tree_list_row_set_expanded(trow, !gtk_tree_list_row_get_expanded(trow));
    select_container(self, node->path, node->kind, FALSE);
}

/* =========================================================================
 * Right Pane Track & Container Actions
 * ========================================================================= */

static void
trigger_node_open(KajoModWindow *self, KajoModLibNode *node, KajoModOpenMode mode)
{
    if (!self || !node) return;

    if (node->kind == KAJO_MOD_LIB_FILE) {
        mod_window_open_library_file(self, node->path, node->engine, mode);
    } else if (node->kind == KAJO_MOD_LIB_ARCHIVE_MEMBER) {
        mod_window_open_archive_member(self, node->path, node->archive_member,
                                       node->engine, node->nfo, mode);
    } else if (node->path && *node->path) {
        const char *paths[1] = { node->path };
        kajo_mod_window_open_paths_mode(self, paths, 1, mode);
    }
}

static KajoModLibNode *
get_bound_content_node(GtkWidget *btn)
{
    GtkWidget *row_box = btn ? gtk_widget_get_ancestor(btn, GTK_TYPE_BOX) : NULL;
    /* btn -> hbox (mod-exp-row); find parent box carrying bound-node */
    while (row_box) {
        KajoModLibNode *n = g_object_get_data(G_OBJECT(row_box), "bound-node");
        if (n) return n;
        row_box = gtk_widget_get_parent(row_box);
        if (row_box && !GTK_IS_BOX(row_box))
            row_box = NULL;
    }
    return NULL;
}

static void
on_content_row_play_clicked(GtkButton *btn, gpointer user_data)
{
    trigger_node_open(KAJO_MOD_WINDOW(user_data),
                      get_bound_content_node(GTK_WIDGET(btn)),
                      KAJO_MOD_OPEN_APPEND_PLAY);
}

static void
on_content_row_add_clicked(GtkButton *btn, gpointer user_data)
{
    trigger_node_open(KAJO_MOD_WINDOW(user_data),
                      get_bound_content_node(GTK_WIDGET(btn)),
                      KAJO_MOD_OPEN_ENQUEUE);
}

static void
on_content_list_activate(GtkListView *lv G_GNUC_UNUSED, guint pos, gpointer user_data)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(user_data);
    if (!self || !self->lib_view || !self->lib_view->content_selection) return;

    g_autoptr(KajoModLibNode) node = KAJO_MOD_LIB_NODE(
        g_list_model_get_item(G_LIST_MODEL(self->lib_view->content_selection), pos));
    if (!node) return;

    if (node->kind == KAJO_MOD_LIB_DIR || node->kind == KAJO_MOD_LIB_ARCHIVE) {
        select_container(self, node->path, node->kind, TRUE);
    } else {
        trigger_node_open(self, node, KAJO_MOD_OPEN_APPEND_PLAY);
    }
}

static void
on_play_all_clicked(GtkButton *b G_GNUC_UNUSED, gpointer user_data)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(user_data);
    if (!self || !self->lib_view || !self->lib_view->selected_path) return;
    const char *paths[1] = { self->lib_view->selected_path };
    kajo_mod_window_open_paths_mode(self, paths, 1, KAJO_MOD_OPEN_APPEND_PLAY);
}

static void
on_add_all_clicked(GtkButton *b G_GNUC_UNUSED, gpointer user_data)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(user_data);
    if (!self || !self->lib_view || !self->lib_view->selected_path) return;
    const char *paths[1] = { self->lib_view->selected_path };
    kajo_mod_window_open_paths_mode(self, paths, 1, KAJO_MOD_OPEN_ENQUEUE);
}

/* =========================================================================
 * Factories: Left Folder-Only Tree & Right Flat Content List
 * ========================================================================= */

typedef struct {
    GtkWidget *expander;
    GtkWidget *img_icon;
    GtkWidget *lbl_name;
} TreeRowWidgets;

static void
on_tree_factory_setup(GtkSignalListItemFactory *factory G_GNUC_UNUSED,
                      GtkListItem              *item,
                      gpointer                  user_data G_GNUC_UNUSED)
{
    GtkWidget *exp = gtk_tree_expander_new();
    gtk_widget_set_hexpand(exp, TRUE);

    GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
    gtk_widget_add_css_class(hbox, "mod-exp-tree-row");
    gtk_widget_set_valign(hbox, GTK_ALIGN_CENTER);

    GtkWidget *icon = gtk_image_new_from_icon_name("folder-symbolic");
    gtk_image_set_pixel_size(GTK_IMAGE(icon), 14);
    gtk_widget_add_css_class(icon, "mod-lib-icon");
    gtk_widget_set_valign(icon, GTK_ALIGN_CENTER);

    GtkWidget *name = gtk_label_new("");
    gtk_widget_add_css_class(name, "mod-exp-tree-name");
    gtk_label_set_xalign(GTK_LABEL(name), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand(name, TRUE);
    gtk_widget_set_valign(name, GTK_ALIGN_CENTER);

    gtk_box_append(GTK_BOX(hbox), icon);
    gtk_box_append(GTK_BOX(hbox), name);
    gtk_tree_expander_set_child(GTK_TREE_EXPANDER(exp), hbox);
    gtk_list_item_set_child(item, exp);

    TreeRowWidgets *rw = g_new0(TreeRowWidgets, 1);
    rw->expander = exp;
    rw->img_icon = icon;
    rw->lbl_name = name;
    g_object_set_data_full(G_OBJECT(item), "tree-rw", rw, g_free);
}

static void
on_tree_factory_bind(GtkSignalListItemFactory *factory G_GNUC_UNUSED,
                     GtkListItem              *item,
                     gpointer                  user_data G_GNUC_UNUSED)
{
    TreeRowWidgets *rw = g_object_get_data(G_OBJECT(item), "tree-rw");
    GtkTreeListRow *trow = GTK_TREE_LIST_ROW(gtk_list_item_get_item(item));
    if (!rw || !trow) return;

    gtk_tree_expander_set_list_row(GTK_TREE_EXPANDER(rw->expander), trow);
    g_autoptr(KajoModLibNode) node = KAJO_MOD_LIB_NODE(gtk_tree_list_row_get_item(trow));
    if (!node) return;

    gtk_image_set_from_icon_name(GTK_IMAGE(rw->img_icon),
                                 (node->kind == KAJO_MOD_LIB_ARCHIVE)
                                     ? "package-x-generic-symbolic"
                                     : "folder-symbolic");
    gtk_label_set_text(GTK_LABEL(rw->lbl_name), node->name ? node->name : "");
}

static void
on_tree_factory_unbind(GtkSignalListItemFactory *factory G_GNUC_UNUSED,
                       GtkListItem              *item,
                       gpointer                  user_data G_GNUC_UNUSED)
{
    TreeRowWidgets *rw = g_object_get_data(G_OBJECT(item), "tree-rw");
    if (rw) gtk_tree_expander_set_list_row(GTK_TREE_EXPANDER(rw->expander), NULL);
}

typedef struct {
    GtkWidget *hbox;
    GtkWidget *img_icon;
    GtkWidget *vbox_text;
    GtkWidget *lbl_name;
    GtkWidget *lbl_sub;
    GtkWidget *lbl_badge;
    GtkWidget *btn_play;
    GtkWidget *btn_add;
} ContentRowWidgets;

static void
on_content_factory_setup(GtkSignalListItemFactory *factory G_GNUC_UNUSED,
                         GtkListItem              *item,
                         gpointer                  user_data)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(user_data);

    GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_add_css_class(hbox, "mod-exp-row");
    gtk_widget_set_hexpand(hbox, TRUE);
    gtk_widget_set_valign(hbox, GTK_ALIGN_CENTER);

    GtkWidget *icon = gtk_image_new_from_icon_name("audio-x-generic-symbolic");
    gtk_image_set_pixel_size(GTK_IMAGE(icon), 14);
    gtk_widget_add_css_class(icon, "mod-lib-icon");
    gtk_widget_set_valign(icon, GTK_ALIGN_CENTER);

    GtkWidget *vbox_text = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
    gtk_widget_set_hexpand(vbox_text, TRUE);
    gtk_widget_set_valign(vbox_text, GTK_ALIGN_CENTER);

    GtkWidget *name = gtk_label_new("");
    gtk_widget_add_css_class(name, "mod-lib-name");
    gtk_label_set_xalign(GTK_LABEL(name), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand(name, TRUE);
    gtk_widget_set_valign(name, GTK_ALIGN_CENTER);

    GtkWidget *sub = gtk_label_new("");
    gtk_widget_add_css_class(sub, "mod-pl-meta");
    gtk_label_set_xalign(GTK_LABEL(sub), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(sub), PANGO_ELLIPSIZE_MIDDLE);
    gtk_widget_set_hexpand(sub, TRUE);
    gtk_widget_set_valign(sub, GTK_ALIGN_CENTER);
    gtk_widget_set_visible(sub, FALSE);

    gtk_box_append(GTK_BOX(vbox_text), name);
    gtk_box_append(GTK_BOX(vbox_text), sub);

    GtkWidget *badge = gtk_label_new("");
    gtk_widget_add_css_class(badge, "mod-lib-badge");
    gtk_widget_set_valign(badge, GTK_ALIGN_CENTER);

    GtkWidget *btn_play = gtk_button_new_with_label("▶");
    gtk_widget_add_css_class(btn_play, "mod-mini-act");
    gtk_widget_set_tooltip_text(btn_play, "Append & Play");
    gtk_widget_set_valign(btn_play, GTK_ALIGN_CENTER);
    g_signal_connect(btn_play, "clicked", G_CALLBACK(on_content_row_play_clicked), self);

    GtkWidget *btn_add = gtk_button_new_with_label("+");
    gtk_widget_add_css_class(btn_add, "mod-mini-act");
    gtk_widget_set_tooltip_text(btn_add, "Enqueue without interrupting playback");
    gtk_widget_set_valign(btn_add, GTK_ALIGN_CENTER);
    g_signal_connect(btn_add, "clicked", G_CALLBACK(on_content_row_add_clicked), self);

    gtk_box_append(GTK_BOX(hbox), icon);
    gtk_box_append(GTK_BOX(hbox), vbox_text);
    gtk_box_append(GTK_BOX(hbox), badge);
    gtk_box_append(GTK_BOX(hbox), btn_play);
    gtk_box_append(GTK_BOX(hbox), btn_add);
    gtk_list_item_set_child(item, hbox);

    ContentRowWidgets *rw = g_new0(ContentRowWidgets, 1);
    rw->hbox      = hbox;
    rw->img_icon  = icon;
    rw->vbox_text = vbox_text;
    rw->lbl_name  = name;
    rw->lbl_sub   = sub;
    rw->lbl_badge = badge;
    rw->btn_play  = btn_play;
    rw->btn_add   = btn_add;
    g_object_set_data_full(G_OBJECT(item), "content-rw", rw, g_free);
}

static void
on_content_factory_bind(GtkSignalListItemFactory *factory G_GNUC_UNUSED,
                        GtkListItem              *item,
                        gpointer                  user_data G_GNUC_UNUSED)
{
    ContentRowWidgets *rw = g_object_get_data(G_OBJECT(item), "content-rw");
    KajoModLibNode *node = KAJO_MOD_LIB_NODE(gtk_list_item_get_item(item));
    if (!rw || !node) return;

    g_object_set_data_full(G_OBJECT(rw->hbox), "bound-node",
                           g_object_ref(node), g_object_unref);

    const gchar *icon_name = "audio-x-generic-symbolic";
    if (node->kind == KAJO_MOD_LIB_DIR)          icon_name = "folder-symbolic";
    else if (node->kind == KAJO_MOD_LIB_ARCHIVE) icon_name = "package-x-generic-symbolic";
    gtk_image_set_from_icon_name(GTK_IMAGE(rw->img_icon), icon_name);
    gtk_label_set_text(GTK_LABEL(rw->lbl_name), node->name ? node->name : "");

    g_autoptr(GString) sub_str = g_string_new("");
    if (node->meta_subtitle && *node->meta_subtitle)
        g_string_append(sub_str, node->meta_subtitle);
    if (node->rel_subpath && *node->rel_subpath) {
        if (sub_str->len > 0) g_string_append(sub_str, "  •  ");
        g_string_append(sub_str, node->rel_subpath);
    }
    gtk_label_set_text(GTK_LABEL(rw->lbl_sub), sub_str->str);
    gtk_widget_set_visible(rw->lbl_sub, sub_str->len > 0);

    const gchar *bdg = badge_for_lib_node(node);
    gtk_label_set_text(GTK_LABEL(rw->lbl_badge), bdg);
    gtk_widget_set_visible(rw->lbl_badge, bdg[0] != '\0');
    gtk_widget_remove_css_class(rw->lbl_badge, "archive");
    gtk_widget_remove_css_class(rw->lbl_badge, "folder");
    if (node->kind == KAJO_MOD_LIB_ARCHIVE)
        gtk_widget_add_css_class(rw->lbl_badge, "archive");
    else if (node->kind == KAJO_MOD_LIB_DIR)
        gtk_widget_add_css_class(rw->lbl_badge, "folder");

    const gchar *play_tip = (node->kind == KAJO_MOD_LIB_DIR || node->kind == KAJO_MOD_LIB_ARCHIVE)
                          ? "Append all tracks & Play" : "Append & Play";
    const gchar *add_tip = (node->kind == KAJO_MOD_LIB_DIR || node->kind == KAJO_MOD_LIB_ARCHIVE)
                         ? "Enqueue all tracks" : "Enqueue without interrupting playback";
    gtk_widget_set_tooltip_text(rw->btn_play, play_tip);
    gtk_widget_set_tooltip_text(rw->btn_add, add_tip);
}

static void
on_content_factory_unbind(GtkSignalListItemFactory *factory G_GNUC_UNUSED,
                          GtkListItem              *item,
                          gpointer                  user_data G_GNUC_UNUSED)
{
    ContentRowWidgets *rw = g_object_get_data(G_OBJECT(item), "content-rw");
    if (rw) g_object_set_data(G_OBJECT(rw->hbox), "bound-node", NULL);
}

/* =========================================================================
 * Pinned Roots Persistence & UI Strip
 * ========================================================================= */

typedef struct {
    gchar *path;
} RootMutateCtx;

static void
mutate_add_library_root(KajoModCfg *draft, gpointer user_data)
{
    RootMutateCtx *ctx = (RootMutateCtx *)user_data;
    if (!draft || !ctx || !ctx->path || !*ctx->path) return;
    if (!draft->library_roots)
        draft->library_roots = g_ptr_array_new_with_free_func(g_free);
    for (guint i = 0; i < draft->library_roots->len; i++) {
        if (g_strcmp0(g_ptr_array_index(draft->library_roots, i), ctx->path) == 0)
            return;
    }
    g_ptr_array_add(draft->library_roots, g_strdup(ctx->path));
}

static void
mutate_remove_library_root(KajoModCfg *draft, gpointer user_data)
{
    RootMutateCtx *ctx = (RootMutateCtx *)user_data;
    if (!draft || !draft->library_roots || !ctx || !ctx->path) return;
    for (guint i = 0; i < draft->library_roots->len; i++) {
        if (g_strcmp0(g_ptr_array_index(draft->library_roots, i), ctx->path) == 0) {
            g_ptr_array_remove_index(draft->library_roots, i);
            break;
        }
    }
}

static void
on_add_root_finish(GObject *source, GAsyncResult *res, gpointer user_data)
{
    GWeakRef *wr = (GWeakRef *)user_data;
    g_autoptr(GError) err = NULL;
    g_autoptr(GFile) folder = gtk_file_dialog_select_folder_finish(GTK_FILE_DIALOG(source), res, &err);
    g_autoptr(KajoModWindow) self = g_weak_ref_get(wr);
    mod_window_weak_ref_free(wr);
    if (!self || !folder || err) return;

    g_autofree gchar *p = g_file_get_path(folder);
    if (!p || !*p) return;

    mod_window_remember_browse_dir(self, p);
    RootMutateCtx ctx = { .path = p };
    g_autoptr(GError) m_err = NULL;
    if (!kajo_config_store_update_mod(NULL, mutate_add_library_root, &ctx, &m_err)) {
        mod_window_set_status(self, m_err ? m_err->message : "Failed to save library root");
        return;
    }
    mod_library_view_refresh_roots(self);
    select_container(self, p, KAJO_MOD_LIB_DIR, TRUE);
    mod_window_set_status(self, p);
}

static void
on_add_root_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(user_data);
    g_autoptr(GtkFileDialog) dlg = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dlg, "Pin Music Library Root Folder");
    if (self->last_browse_dir && g_file_test(self->last_browse_dir, G_FILE_TEST_IS_DIR)) {
        g_autoptr(GFile) init_dir = g_file_new_for_path(self->last_browse_dir);
        gtk_file_dialog_set_initial_folder(dlg, init_dir);
    }
    gtk_file_dialog_select_folder(dlg, GTK_WINDOW(self), NULL, on_add_root_finish,
                                  mod_window_weak_ref_new(self));
}

static void
on_unpin_root_clicked(GtkButton *btn, gpointer user_data)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(user_data);
    const gchar *root_path = g_object_get_data(G_OBJECT(btn), "root-path");
    if (!self || !root_path) return;

    RootMutateCtx ctx = { .path = (gchar *)root_path };
    g_autoptr(GError) err = NULL;
    kajo_config_store_update_mod(NULL, mutate_remove_library_root, &ctx, &err);
}

static void
on_focus_root_clicked(GtkButton *btn, gpointer user_data)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(user_data);
    const gchar *root_path = g_object_get_data(G_OBJECT(btn), "root-path");
    if (root_path && *root_path)
        select_container(self, root_path, KAJO_MOD_LIB_DIR, TRUE);
}

static gboolean
string_ptr_arrays_equal(const GPtrArray *a, const GPtrArray *b)
{
    guint na = a ? a->len : 0;
    guint nb = b ? b->len : 0;
    if (na != nb) return FALSE;
    for (guint i = 0; i < na; i++) {
        if (g_strcmp0(g_ptr_array_index(a, i), g_ptr_array_index(b, i)) != 0)
            return FALSE;
    }
    return TRUE;
}

static gboolean
ptr_array_has_str(const GPtrArray *arr, const gchar *s)
{
    if (!arr || !s) return FALSE;
    for (guint i = 0; i < arr->len; i++) {
        if (g_strcmp0(g_ptr_array_index(arr, i), s) == 0)
            return TRUE;
    }
    return FALSE;
}

static void schedule_index_sync_pass(KajoModWindow *self);
static guint schedule_index_poll_for_win(KajoModWindow *self, guint delay_ms);

static void
on_status_probe_done(GObject      *source G_GNUC_UNUSED,
                     GAsyncResult *res,
                     gpointer      user_data)
{
    GWeakRef *wr = (GWeakRef *)user_data;
    g_autoptr(GError) err = NULL;
    g_autoptr(KajoIndexStatus) st = g_task_propagate_pointer(G_TASK(res), &err);
    g_autoptr(KajoModWindow) self = (!g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED) && wr)
        ? g_weak_ref_get(wr) : NULL;
    mod_window_weak_ref_free(wr);
    if (!self || !self->lib_view)
        return;

    KajoModLibraryView *lv = self->lib_view;
    if (st) {
        lv->index_daemon_online   = st->online;
        lv->index_daemon_scanning = st->scanning;
        lv->index_files_count     = st->files_count;
    }
    update_lazy_badge(lv);

    if (st && st->online && st->scanning) {
        lv->index_was_scanning = TRUE;
        if (lv->index_poll_id == 0) {
            /* Poll periodically until initial Modland/HVSC walk completes */
            schedule_index_poll_for_win(self, 3000);
        }
    } else if (st && st->online && !st->scanning && lv->index_was_scanning) {
        lv->index_was_scanning = FALSE;
        g_clear_handle_id(&lv->index_poll_id, g_source_remove);
        /* Enrich any .sid / archives committed in the final walk chunk */
        schedule_index_sync_pass(self);
    } else {
        lv->index_was_scanning = FALSE;
        g_clear_handle_id(&lv->index_poll_id, g_source_remove);
    }
}

static void
status_probe_thread(GTask        *task,
                    gpointer      src G_GNUC_UNUSED,
                    gpointer      td G_GNUC_UNUSED,
                    GCancellable *cancel G_GNUC_UNUSED)
{
    KajoIndexStatus *st = kajo_index_client_get_status(NULL);
    g_task_return_pointer(task, st, (GDestroyNotify)kajo_index_status_free);
}

static void
on_index_sync_done(GObject      *source G_GNUC_UNUSED,
                   GAsyncResult *res,
                   gpointer      user_data)
{
    GWeakRef *wr = (GWeakRef *)user_data;
    (void)kajo_mod_index_sync_roots_finish(res, NULL);
    g_autoptr(KajoModWindow) self = wr ? g_weak_ref_get(wr) : NULL;
    mod_window_weak_ref_free(wr);
    if (!self || !self->lib_view)
        return;

    KajoModLibraryView *lv = self->lib_view;
    g_autoptr(GTask) task = g_task_new(NULL, lv->index_sync_cancel,
                                       on_status_probe_done,
                                       mod_window_weak_ref_new(self));
    g_task_run_in_thread(task, status_probe_thread);
}

static void
schedule_index_sync_pass(KajoModWindow *self)
{
    if (!self || !self->lib_view)
        return;
    KajoModLibraryView *lv = self->lib_view;
    if (!lv->loaded_root_paths || lv->loaded_root_paths->len == 0)
        return;

    g_autoptr(KajoSearchCfgRef) scfg = kajo_config_store_acquire_search(NULL);
    if (scfg && !scfg->enabled)
        return;

    if (lv->index_sync_cancel) {
        g_cancellable_cancel(lv->index_sync_cancel);
        g_clear_object(&lv->index_sync_cancel);
    }
    lv->index_sync_cancel = g_cancellable_new();

    g_autoptr(KajoModCfgRef) cfg = kajo_config_store_acquire_mod(NULL);
    gboolean index_stil = scfg ? scfg->index_sid_stil : FALSE;
    const gchar *hvsc = (cfg && cfg->hvsc_path) ? cfg->hvsc_path : NULL;
    g_autofree GStrv roots_v = g_new0(char *, lv->loaded_root_paths->len + 1);
    for (guint i = 0; i < lv->loaded_root_paths->len; i++)
        roots_v[i] = g_ptr_array_index(lv->loaded_root_paths, i);

    kajo_mod_index_sync_roots_async(
        (const char *const *)roots_v, hvsc, index_stil, lv->index_sync_cancel,
        on_index_sync_done, mod_window_weak_ref_new(self));
}

void
mod_library_view_refresh_roots(KajoModWindow *self)
{
    if (!self || !self->lib_view) return;
    KajoModLibraryView *lv = self->lib_view;

    g_autoptr(KajoModCfgRef) cfg = kajo_config_store_acquire_mod(NULL);
    g_autoptr(GPtrArray) desired = g_ptr_array_new_with_free_func(g_free);

    if (cfg && cfg->library_roots) {
        for (guint i = 0; i < cfg->library_roots->len; i++) {
            const gchar *rp = g_ptr_array_index(cfg->library_roots, i);
            if (rp && *rp && !ptr_array_has_str(desired, rp))
                g_ptr_array_add(desired, g_strdup(rp));
        }
    }
    gboolean has_extra_hvsc = FALSE;
    if (cfg && cfg->hvsc_path && *cfg->hvsc_path &&
        g_file_test(cfg->hvsc_path, G_FILE_TEST_IS_DIR) &&
        !ptr_array_has_str(desired, cfg->hvsc_path)) {
        g_ptr_array_add(desired, g_strdup(cfg->hvsc_path));
        has_extra_hvsc = TRUE;
    }

    GtkWidget *child = NULL;
    while ((child = gtk_widget_get_first_child(lv->roots_flow)) != NULL) {
        gtk_flow_box_remove(GTK_FLOW_BOX(lv->roots_flow), child);
    }

    for (guint i = 0; i < desired->len; i++) {
        const gchar *rp = g_ptr_array_index(desired, i);
        gboolean is_hvsc_auto = (has_extra_hvsc && i == desired->len - 1);
        g_autofree gchar *base = g_path_get_basename(rp);

        GtkWidget *chip_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
        gtk_widget_add_css_class(chip_box, "mod-root-chip");
        gtk_widget_set_halign(chip_box, GTK_ALIGN_START);
        gtk_widget_set_valign(chip_box, GTK_ALIGN_CENTER);

        g_autofree gchar *lbl_txt = g_strdup_printf(
            is_hvsc_auto ? "★ HVSC:%s" : "★ %s",
            (base && *base && g_strcmp0(base, "/") != 0) ? base : rp);
        GtkWidget *btn_focus = gtk_button_new_with_label(lbl_txt);
        gtk_widget_add_css_class(btn_focus, "mod-root-chip-btn");
        gtk_widget_set_tooltip_text(btn_focus, rp);
        gtk_widget_set_valign(btn_focus, GTK_ALIGN_CENTER);
        g_object_set_data_full(G_OBJECT(btn_focus), "root-path", g_strdup(rp), g_free);
        g_signal_connect(btn_focus, "clicked", G_CALLBACK(on_focus_root_clicked), self);
        gtk_box_append(GTK_BOX(chip_box), btn_focus);

        if (!is_hvsc_auto) {
            GtkWidget *btn_unpin = gtk_button_new_with_label("×");
            gtk_widget_add_css_class(btn_unpin, "mod-root-unpin");
            gtk_widget_set_tooltip_text(btn_unpin, "Unpin root");
            gtk_widget_set_valign(btn_unpin, GTK_ALIGN_CENTER);
            g_object_set_data_full(G_OBJECT(btn_unpin), "root-path", g_strdup(rp), g_free);
            g_signal_connect(btn_unpin, "clicked", G_CALLBACK(on_unpin_root_clicked), self);
            gtk_box_append(GTK_BOX(chip_box), btn_unpin);
        }
        gtk_flow_box_insert(GTK_FLOW_BOX(lv->roots_flow), chip_box, -1);
    }

    GtkWidget *btn_add_root = gtk_button_new_with_label("+ ROOT");
    gtk_widget_add_css_class(btn_add_root, "mod-root-chip");
    gtk_widget_add_css_class(btn_add_root, "add-root");
    gtk_widget_set_tooltip_text(btn_add_root, "Pin a local music folder into mod.toml");
    gtk_widget_set_halign(btn_add_root, GTK_ALIGN_START);
    gtk_widget_set_valign(btn_add_root, GTK_ALIGN_CENTER);
    g_signal_connect(btn_add_root, "clicked", G_CALLBACK(on_add_root_clicked), self);
    gtk_flow_box_insert(GTK_FLOW_BOX(lv->roots_flow), btn_add_root, -1);

    g_autofree gchar *cnt_txt = g_strdup_printf("%u ROOT%s", desired->len, desired->len == 1 ? "" : "S");
    mod_label_set_text_if_changed(lv->lbl_tree_count, cnt_txt);

    if (!string_ptr_arrays_equal(lv->loaded_root_paths, desired)) {
        g_ptr_array_unref(lv->loaded_root_paths);
        lv->loaded_root_paths = g_ptr_array_ref(desired);

        if (lv->tree_cancellable) {
            g_cancellable_cancel(lv->tree_cancellable);
            g_clear_object(&lv->tree_cancellable);
        }
        lv->tree_cancellable = g_cancellable_new();
        lv->tree_pending = 0;

        g_list_store_remove_all(lv->tree_root_store);
        for (guint i = 0; i < desired->len; i++) {
            const gchar *rp = g_ptr_array_index(desired, i);
            g_autoptr(KajoModLibNode) rn = lib_node_new_root(rp);
            g_list_store_append(lv->tree_root_store, rn);
        }

        if (desired->len == 0) {
            g_clear_pointer(&lv->selected_path, g_free);
            g_list_store_remove_all(lv->content_store);
            rebuild_breadcrumbs(self);
            sync_explorer_nav_buttons(self);
        } else {
            const gchar *keep_root = find_matching_root_prefix(desired, lv->selected_path);
            if (!keep_root) {
                const gchar *first = g_ptr_array_index(desired, 0);
                select_container(self, first, KAJO_MOD_LIB_DIR, TRUE);
            } else {
                rebuild_breadcrumbs(self);
                sync_explorer_nav_buttons(self);
            }
        }
    }

    gtk_stack_set_visible_child_name(GTK_STACK(lv->list_stack),
                                     desired->len > 0 ? "explorer" : "empty");

    g_clear_handle_id(&lv->index_poll_id, g_source_remove);
    if (desired->len > 0) {
        schedule_index_sync_pass(self);
    } else if (lv->index_sync_cancel) {
        g_cancellable_cancel(lv->index_sync_cancel);
        g_clear_object(&lv->index_sync_cancel);
    }
}

/* =========================================================================
 * Responsive Tree Toggle, Navigation History, Engine Pills & Search
 * ========================================================================= */

void
mod_library_view_apply_tier(KajoModWindow *self, KajoColTier tier, int eff_w)
{
    if (!self || !self->lib_view) return;
    KajoModLibraryView *lv = self->lib_view;
    lv->eff_w = eff_w;

    gboolean is_s = (tier == KAJO_COL_S);
    gboolean tree_vis = kajo_responsive_pane_sync(&lv->tree_pane_state, lv->tree_pane, is_s);

    gtk_widget_set_visible(lv->btn_tree_toggle, is_s);
    if (is_s && tree_vis)
        gtk_widget_add_css_class(lv->btn_tree_toggle, "active");
    else
        gtk_widget_remove_css_class(lv->btn_tree_toggle, "active");

    if (lv->btn_nav_fwd)
        gtk_widget_set_visible(lv->btn_nav_fwd, !is_s);
    gboolean is_compact = (tier < KAJO_COL_L);
    if (lv->btn_scope_folder && GTK_IS_BUTTON(lv->btn_scope_folder))
        gtk_button_set_label(GTK_BUTTON(lv->btn_scope_folder), is_compact ? "DIR" : "FOLDER");
    if (lv->btn_scope_all && GTK_IS_BUTTON(lv->btn_scope_all))
        gtk_button_set_label(GTK_BUTTON(lv->btn_scope_all), is_compact ? "ALL" : "ALL ROOTS");
    if (lv->entry_search && GTK_IS_EDITABLE(lv->entry_search)) {
        gtk_editable_set_width_chars(GTK_EDITABLE(lv->entry_search), is_compact ? 4 : 6);
        gtk_editable_set_max_width_chars(GTK_EDITABLE(lv->entry_search), is_compact ? 10 : 20);
    }
    if (lv->badge_lazy)
        gtk_widget_set_visible(lv->badge_lazy, tier >= KAJO_COL_L);
}

void
mod_library_view_apply_width(KajoModWindow *self, int eff_w)
{
    mod_library_view_apply_tier(self, kajo_col_tier_for_width(eff_w), eff_w);
}

void
mod_library_view_toggle_tree(KajoModWindow *self)
{
    if (!self || !self->lib_view) return;
    KajoModLibraryView *lv = self->lib_view;
    gboolean vis = kajo_responsive_pane_toggle(
        &lv->tree_pane_state, lv->tree_pane, self->col_tier == KAJO_COL_S
    );
    if (self->col_tier == KAJO_COL_S && vis)
        gtk_widget_add_css_class(lv->btn_tree_toggle, "active");
    else
        gtk_widget_remove_css_class(lv->btn_tree_toggle, "active");
}

static KajoModEngineKind
engine_kind_from_search_result(const KajoSearchResult *r)
{
    if (!r) return KAJO_MOD_ENGINE_NONE;
    if (r->tags && *r->tags) {
        if (g_str_has_prefix(r->tags, "UADE"))     return KAJO_MOD_ENGINE_UADE;
        if (g_str_has_prefix(r->tags, "SID"))      return KAJO_MOD_ENGINE_SIDPLAYFP;
        if (g_str_has_prefix(r->tags, "GME"))      return KAJO_MOD_ENGINE_GME;
        if (g_str_has_prefix(r->tags, "MPT"))      return KAJO_MOD_ENGINE_OPENMPT;
        if (g_str_has_prefix(r->tags, "XMP"))      return KAJO_MOD_ENGINE_XMP;
    }
    if (r->uri && g_str_has_prefix(r->uri, "archive://")) {
        const char *hash = strchr(r->uri + 10, '#');
        if (hash && hash[1] != '\0')
            return kajo_mod_probe_filename(hash + 1, NULL);
    }
    const char *probe = (r->path && *r->path) ? r->path : r->uri;
    return probe ? kajo_mod_probe_filename(probe, NULL) : KAJO_MOD_ENGINE_NONE;
}

static gboolean
path_under_roots(const char *path, const GPtrArray *roots)
{
    if (!path || !*path) return FALSE;
    if (!roots || roots->len == 0) return TRUE;
    for (guint i = 0; i < roots->len; i++) {
        const char *rp = g_ptr_array_index(roots, i);
        if (!rp || !*rp) continue;
        gsize rl = strlen(rp);
        if (strncmp(path, rp, rl) == 0 &&
            (path[rl] == '\0' || path[rl] == '/' || (rl == 1 && rp[0] == '/'))) {
            return TRUE;
        }
    }
    return FALSE;
}

static KajoModLibNode *
lib_node_new_from_search_result(const KajoSearchResult *r)
{
    KajoModLibNode *n = g_object_new(KAJO_TYPE_MOD_LIB_NODE, NULL);
    if (r->uri && g_str_has_prefix(r->uri, "archive://")) {
        const char *hash = strchr(r->uri + 10, '#');
        if (hash && hash[1] != '\0') {
            n->kind = KAJO_MOD_LIB_ARCHIVE_MEMBER;
            n->path = g_strndup(r->uri + 10, (gsize)(hash - (r->uri + 10)));
            n->archive_member = g_strdup(hash + 1);
            n->name = (r->title && *r->title)
                ? g_strdup(r->title)
                : g_path_get_basename(n->archive_member);
        }
    }
    if (!n->path) {
        n->kind = KAJO_MOD_LIB_FILE;
        n->path = g_strdup((r->path && *r->path) ? r->path : (r->uri ? r->uri : ""));
        n->name = (r->title && *r->title)
            ? g_strdup(r->title)
            : g_path_get_basename(n->path);
    }
    n->engine = engine_kind_from_search_result(r);

    g_autofree gchar *arch_base = (n->kind == KAJO_MOD_LIB_ARCHIVE_MEMBER && n->path)
        ? g_path_get_basename(n->path) : NULL;
    if (r->subtitle && *r->subtitle &&
        !(arch_base && g_strcmp0(r->subtitle, arch_base) == 0)) {
        n->meta_subtitle = g_strdup(r->subtitle);
    }

    if (n->path && *n->path) {
        g_autofree gchar *dir = g_path_get_dirname(n->path);
        const char *rel = NULL;
        if (r->root_path && *r->root_path) {
            gsize rl = strlen(r->root_path);
            if (strncmp(dir, r->root_path, rl) == 0 &&
                (dir[rl] == '\0' || dir[rl] == '/')) {
                rel = dir + rl;
                if (*rel == '/') rel++;
            }
        }
        if (n->kind == KAJO_MOD_LIB_ARCHIVE_MEMBER && arch_base) {
            n->rel_subpath = (rel && *rel)
                ? g_strdup_printf("%s/%s", rel, arch_base)
                : g_strdup(arch_base);
        } else if (rel && *rel) {
            n->rel_subpath = g_strdup(rel);
        } else if (dir && g_strcmp0(dir, ".") != 0) {
            n->rel_subpath = g_strdup(dir);
        }
    }
    return n;
}

typedef struct {
    GPtrArray *hits;
    gboolean   daemon_online;
    gboolean   daemon_scanning;
    gint64     files_count;
} AllRootsQueryOutcome;

static void
all_roots_query_outcome_free(gpointer data)
{
    AllRootsQueryOutcome *out = (AllRootsQueryOutcome *)data;
    if (!out) return;
    g_clear_pointer(&out->hits, g_ptr_array_unref);
    g_free(out);
}

typedef struct {
    GWeakRef   win_ref;
    guint64    gen;
    gchar     *query_text;
    GPtrArray *roots_copy;
} AllRootsQueryCtx;

static void
all_roots_query_ctx_free(gpointer data)
{
    AllRootsQueryCtx *ctx = (AllRootsQueryCtx *)data;
    if (!ctx) return;
    g_weak_ref_clear(&ctx->win_ref);
    g_free(ctx->query_text);
    g_clear_pointer(&ctx->roots_copy, g_ptr_array_unref);
    g_free(ctx);
}

static void dispatch_all_roots_query_now(KajoModWindow *self, const char *q_text);

static gboolean
on_index_poll_timeout(gpointer user_data)
{
    GWeakRef *wr = (GWeakRef *)user_data;
    g_autoptr(KajoModWindow) self = wr ? g_weak_ref_get(wr) : NULL;
    if (!self || !self->lib_view)
        return G_SOURCE_REMOVE;

    KajoModLibraryView *lv = self->lib_view;
    lv->index_poll_id = 0;

    schedule_index_sync_pass(self);

    if (lv->search_all_roots && lv->entry_search) {
        g_autofree gchar *q = g_strdup(gtk_editable_get_text(GTK_EDITABLE(lv->entry_search)));
        g_strstrip(q);
        if (q[0] != '\0')
            dispatch_all_roots_query_now(self, q);
    }
    return G_SOURCE_REMOVE;
}

static guint
schedule_index_poll_for_win(KajoModWindow *self, guint delay_ms)
{
    if (!self || !self->lib_view)
        return 0;
    KajoModLibraryView *lv = self->lib_view;
    if (lv->index_poll_id == 0) {
        lv->index_poll_id = g_timeout_add_full(
            G_PRIORITY_DEFAULT, delay_ms, on_index_poll_timeout,
            mod_window_weak_ref_new(self), (GDestroyNotify)mod_window_weak_ref_free);
    }
    return lv->index_poll_id;
}

static void
all_roots_query_thread(GTask        *task,
                       gpointer      source G_GNUC_UNUSED,
                       gpointer      task_data,
                       GCancellable *cancellable G_GNUC_UNUSED)
{
    AllRootsQueryCtx *ctx = (AllRootsQueryCtx *)task_data;
    g_autoptr(KajoIndexStatus) st = kajo_index_client_get_status(NULL);
    const char *single_prefix = (ctx->roots_copy && ctx->roots_copy->len == 1)
        ? g_ptr_array_index(ctx->roots_copy, 0) : NULL;

    GError *err = NULL;
    KajoSearchQuery q = {
        .domain        = "mod",
        .root_prefix   = single_prefix,
        .query         = ctx->query_text,
        .include_dirs  = FALSE,
        .include_files = TRUE,
        .limit         = 150,
    };
    g_autoptr(GPtrArray) raw = kajo_search_db_query(NULL, &q, &err);
    if (err) {
        g_task_return_error(task, err);
        return;
    }

    GPtrArray *filtered = g_ptr_array_new_with_free_func(kajo_search_result_free);
    if (raw) {
        for (guint i = 0; i < raw->len; i++) {
            KajoSearchResult *r = g_ptr_array_index(raw, i);
            if (!r) continue;
            const char *chk_path = (r->path && *r->path) ? r->path : r->uri;
            if (g_str_has_prefix(chk_path ? chk_path : "", "archive://")) {
                const char *hash = strchr(chk_path + 10, '#');
                g_autofree char *arch = hash
                    ? g_strndup(chk_path + 10, (gsize)(hash - (chk_path + 10)))
                    : g_strdup(chk_path + 10);
                if (!path_under_roots(arch, ctx->roots_copy))
                    continue;
            } else if (!path_under_roots(chk_path, ctx->roots_copy)) {
                continue;
            }
            if (engine_kind_from_search_result(r) == KAJO_MOD_ENGINE_NONE)
                continue;
            g_ptr_array_index(raw, i) = NULL;
            g_ptr_array_add(filtered, r);
        }
    }

    AllRootsQueryOutcome *out = g_new0(AllRootsQueryOutcome, 1);
    out->hits            = filtered;
    out->daemon_online   = (st && st->online);
    out->daemon_scanning = (st && st->scanning);
    out->files_count     = st ? st->files_count : 0;
    g_task_return_pointer(task, out, all_roots_query_outcome_free);
}

static void
on_all_roots_query_done(GObject      *source G_GNUC_UNUSED,
                        GAsyncResult *res,
                        gpointer      user_data G_GNUC_UNUSED)
{
    GTask *task = G_TASK(res);
    AllRootsQueryCtx *ctx = (AllRootsQueryCtx *)g_task_get_task_data(task);
    g_autoptr(GError) err = NULL;
    AllRootsQueryOutcome *out = g_task_propagate_pointer(task, &err);

    if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        all_roots_query_outcome_free(out);
        return;
    }

    g_autoptr(KajoModWindow) self = ctx ? g_weak_ref_get(&ctx->win_ref) : NULL;
    if (!self || !self->lib_view || !self->lib_view->search_all_roots ||
        ctx->gen != self->lib_view->all_roots_gen) {
        all_roots_query_outcome_free(out);
        return;
    }

    KajoModLibraryView *lv = self->lib_view;
    lv->content_pending = FALSE;
    if (out) {
        lv->index_daemon_online   = out->daemon_online;
        lv->index_daemon_scanning = out->daemon_scanning;
        lv->index_files_count     = out->files_count;
    }
    update_lazy_badge(lv);

    guint old_n = g_list_model_get_n_items(G_LIST_MODEL(lv->content_store));
    if (err) {
        g_list_store_splice(lv->content_store, 0, old_n, NULL, 0);
        update_content_empty_hint(lv, err->message ? err->message : "Search query failed");
        all_roots_query_outcome_free(out);
        return;
    }

    GPtrArray *hits = out ? out->hits : NULL;
    if (!hits || hits->len == 0) {
        g_list_store_splice(lv->content_store, 0, old_n, NULL, 0);
        if (out && !out->daemon_online) {
            update_content_empty_hint(
                lv,
                "Search indexer (kajo-indexd) is offline — enable it in Kajo Settings → Search.");
        } else if (out && out->daemon_scanning) {
            g_autofree gchar *msg = g_strdup_printf(
                "Indexing library roots in background (%" G_GINT64_FORMAT " files indexed)…",
                out->files_count);
            update_content_empty_hint(lv, msg);
            schedule_index_poll_for_win(self, 2000);
        } else if (out && out->files_count == 0) {
            update_content_empty_hint(
                lv,
                "Search index is empty — check roots or Rebuild Index in Kajo Settings → Search.");
        } else {
            update_content_empty_hint(lv, NULL);
        }
        all_roots_query_outcome_free(out);
        return;
    }

    guint n = hits->len;
    g_autofree gpointer *arr = g_new0(gpointer, n);
    for (guint i = 0; i < n; i++) {
        const KajoSearchResult *r = g_ptr_array_index(hits, i);
        arr[i] = lib_node_new_from_search_result(r);
    }
    g_list_store_splice(lv->content_store, 0, old_n, arr, n);
    for (guint i = 0; i < n; i++)
        g_object_unref(arr[i]);
    update_content_empty_hint(lv, NULL);
    if (out && out->daemon_scanning)
        schedule_index_poll_for_win(self, 2000);
    all_roots_query_outcome_free(out);
}

static void
dispatch_all_roots_query_now(KajoModWindow *self, const char *q_text)
{
    if (!self || !self->lib_view) return;
    KajoModLibraryView *lv = self->lib_view;

    if (lv->all_roots_cancellable) {
        g_cancellable_cancel(lv->all_roots_cancellable);
        g_clear_object(&lv->all_roots_cancellable);
    }
    lv->all_roots_cancellable = g_cancellable_new();
    lv->all_roots_gen++;
    lv->content_pending = TRUE;
    update_lazy_badge(lv);
    gtk_widget_set_visible(lv->lbl_content_empty, FALSE);

    AllRootsQueryCtx *ctx = g_new0(AllRootsQueryCtx, 1);
    g_weak_ref_init(&ctx->win_ref, self);
    ctx->gen = lv->all_roots_gen;
    ctx->query_text = g_strdup(q_text);
    ctx->roots_copy = g_ptr_array_new_with_free_func(g_free);
    if (lv->loaded_root_paths) {
        for (guint i = 0; i < lv->loaded_root_paths->len; i++) {
            const char *rp = g_ptr_array_index(lv->loaded_root_paths, i);
            if (rp && *rp)
                g_ptr_array_add(ctx->roots_copy, g_strdup(rp));
        }
    }

    g_autoptr(GTask) task = g_task_new(NULL, lv->all_roots_cancellable,
                                       on_all_roots_query_done, NULL);
    g_task_set_task_data(task, ctx, all_roots_query_ctx_free);
    g_task_run_in_thread(task, all_roots_query_thread);
}

typedef struct {
    GWeakRef win_ref;
} AllRootsDebounceCtx;

static void
all_roots_debounce_ctx_free(gpointer data)
{
    AllRootsDebounceCtx *ctx = (AllRootsDebounceCtx *)data;
    if (!ctx) return;
    g_weak_ref_clear(&ctx->win_ref);
    g_free(ctx);
}

static gboolean
on_all_roots_debounce_fire(gpointer user_data)
{
    AllRootsDebounceCtx *ctx = (AllRootsDebounceCtx *)user_data;
    g_autoptr(KajoModWindow) self = ctx ? g_weak_ref_get(&ctx->win_ref) : NULL;
    if (!self || !self->lib_view)
        return G_SOURCE_REMOVE;

    KajoModLibraryView *lv = self->lib_view;
    lv->all_roots_debounce_id = 0;
    if (!lv->search_all_roots || !lv->entry_search)
        return G_SOURCE_REMOVE;

    g_autofree gchar *q = g_strdup(gtk_editable_get_text(GTK_EDITABLE(lv->entry_search)));
    g_strstrip(q);
    if (q[0] != '\0')
        dispatch_all_roots_query_now(self, q);
    return G_SOURCE_REMOVE;
}

static void
schedule_all_roots_query(KajoModWindow *self, gboolean immediate)
{
    if (!self || !self->lib_view) return;
    KajoModLibraryView *lv = self->lib_view;

    g_clear_handle_id(&lv->all_roots_debounce_id, g_source_remove);
    if (lv->all_roots_cancellable) {
        g_cancellable_cancel(lv->all_roots_cancellable);
        g_clear_object(&lv->all_roots_cancellable);
    }

    const gchar *raw = lv->entry_search
        ? gtk_editable_get_text(GTK_EDITABLE(lv->entry_search))
        : "";
    g_autofree gchar *q = g_strdup(raw ? raw : "");
    g_strstrip(q);

    if (q[0] == '\0') {
        lv->all_roots_gen++;
        lv->content_pending = FALSE;
        update_lazy_badge(lv);
        guint old_n = g_list_model_get_n_items(G_LIST_MODEL(lv->content_store));
        if (old_n > 0)
            g_list_store_splice(lv->content_store, 0, old_n, NULL, 0);
        update_content_empty_hint(
            lv,
            "Type to search across all pinned roots (ext:, artist:, chip:)");
        return;
    }

    if (immediate) {
        dispatch_all_roots_query_now(self, q);
    } else {
        AllRootsDebounceCtx *dctx = g_new0(AllRootsDebounceCtx, 1);
        g_weak_ref_init(&dctx->win_ref, self);
        lv->all_roots_debounce_id = g_timeout_add_full(
            G_PRIORITY_DEFAULT, 60, on_all_roots_debounce_fire, dctx,
            all_roots_debounce_ctx_free);
    }
}

static void
set_search_scope(KajoModWindow *self, gboolean is_all)
{
    if (!self || !self->lib_view) return;
    KajoModLibraryView *lv = self->lib_view;

    gboolean changed = (lv->search_all_roots != is_all);
    g_clear_handle_id(&lv->all_roots_debounce_id, g_source_remove);
    if (lv->all_roots_cancellable) {
        g_cancellable_cancel(lv->all_roots_cancellable);
        g_clear_object(&lv->all_roots_cancellable);
    }
    lv->all_roots_gen++;

    sync_scope_ui_state(lv, is_all);
    gtk_filter_changed(GTK_FILTER(lv->content_filter), GTK_FILTER_CHANGE_DIFFERENT);

    if (is_all) {
        schedule_all_roots_query(self, TRUE);
    } else if (changed) {
        mod_library_view_reload_current(self);
    }
}

static void
on_scope_toggled(GtkToggleButton *btn, gpointer user_data)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(user_data);
    if (!self || !self->lib_view) return;
    KajoModLibraryView *lv = self->lib_view;
    if (lv->suppress_scope_cb) return;
    if (!gtk_toggle_button_get_active(btn)) return;

    gboolean is_all = (GTK_WIDGET(btn) == lv->btn_scope_all);
    set_search_scope(self, is_all);
}

void
mod_library_view_focus_search(KajoModWindow *self)
{
    if (!self || !self->lib_view || !self->lib_view->entry_search)
        return;
    gtk_widget_grab_focus(self->lib_view->entry_search);
    gtk_editable_select_region(GTK_EDITABLE(self->lib_view->entry_search), 0, -1);
}

void
mod_library_view_focus_all_roots_search(KajoModWindow *self)
{
    if (!self || !self->lib_view || !self->lib_view->entry_search)
        return;
    set_search_scope(self, TRUE);
    gtk_widget_grab_focus(self->lib_view->entry_search);
    gtk_editable_select_region(GTK_EDITABLE(self->lib_view->entry_search), 0, -1);
}

gboolean
mod_library_view_handle_escape(KajoModWindow *self)
{
    if (!self || !self->lib_view)
        return FALSE;
    KajoModLibraryView *lv = self->lib_view;

    if (lv->search_all_roots) {
        set_search_scope(self, FALSE);
        if (lv->entry_search) {
            const char *q = gtk_editable_get_text(GTK_EDITABLE(lv->entry_search));
            if (q && q[0] != '\0')
                gtk_editable_set_text(GTK_EDITABLE(lv->entry_search), "");
        }
        if (lv->content_list)
            gtk_widget_grab_focus(lv->content_list);
        return TRUE;
    }

    if (lv->entry_search) {
        const char *q = gtk_editable_get_text(GTK_EDITABLE(lv->entry_search));
        if (q && q[0] != '\0') {
            gtk_editable_set_text(GTK_EDITABLE(lv->entry_search), "");
            if (lv->content_list)
                gtk_widget_grab_focus(lv->content_list);
            return TRUE;
        }
        GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(self));
        if (focus && (focus == lv->entry_search ||
                      gtk_widget_is_ancestor(focus, lv->entry_search))) {
            if (lv->content_list)
                gtk_widget_grab_focus(lv->content_list);
            return TRUE;
        }
    }

    if (self->col_tier == KAJO_COL_S && lv->tree_pane && gtk_widget_get_visible(lv->tree_pane)) {
        mod_library_view_toggle_tree(self);
        return TRUE;
    }
    return FALSE;
}

gboolean
mod_library_view_go_back(KajoModWindow *self)
{
    KajoModLibraryView *lv = self ? self->lib_view : NULL;
    if (!lv || !lv->nav_history || lv->nav_history_pos <= 0)
        return FALSE;
    lv->nav_history_pos--;
    const ModNavHistEntry *e = g_ptr_array_index(lv->nav_history, (guint)lv->nav_history_pos);
    lv->nav_from_history = TRUE;
    select_container(self, e->path, e->kind, TRUE);
    lv->nav_from_history = FALSE;
    return TRUE;
}

gboolean
mod_library_view_go_forward(KajoModWindow *self)
{
    KajoModLibraryView *lv = self ? self->lib_view : NULL;
    if (!lv || !lv->nav_history || lv->nav_history_pos < 0 ||
        lv->nav_history_pos + 1 >= (int)lv->nav_history->len) {
        return FALSE;
    }
    lv->nav_history_pos++;
    const ModNavHistEntry *e = g_ptr_array_index(lv->nav_history, (guint)lv->nav_history_pos);
    lv->nav_from_history = TRUE;
    select_container(self, e->path, e->kind, TRUE);
    lv->nav_from_history = FALSE;
    return TRUE;
}

gboolean
mod_library_view_go_up(KajoModWindow *self)
{
    KajoModLibraryView *lv = self ? self->lib_view : NULL;
    if (!lv) return FALSE;
    g_autofree gchar *parent = NULL;
    KajoModLibEntryKind kind = KAJO_MOD_LIB_DIR;
    if (!compute_parent_container(lv, &parent, &kind) || !parent)
        return FALSE;
    select_container(self, parent, kind, TRUE);
    return TRUE;
}

void
mod_library_view_reload_current(KajoModWindow *self)
{
    KajoModLibraryView *lv = self ? self->lib_view : NULL;
    if (!lv || !lv->selected_path || *lv->selected_path == '\0')
        return;
    select_container(self, lv->selected_path, lv->selected_kind, FALSE);
}

static void
on_nav_back_clicked(GtkButton *b G_GNUC_UNUSED, gpointer user_data)
{
    mod_library_view_go_back(KAJO_MOD_WINDOW(user_data));
}

static void
on_nav_fwd_clicked(GtkButton *b G_GNUC_UNUSED, gpointer user_data)
{
    mod_library_view_go_forward(KAJO_MOD_WINDOW(user_data));
}

static void
on_nav_up_clicked(GtkButton *b G_GNUC_UNUSED, gpointer user_data)
{
    mod_library_view_go_up(KAJO_MOD_WINDOW(user_data));
}

static void
on_tree_toggle_clicked(GtkButton *b G_GNUC_UNUSED, gpointer user_data)
{
    mod_library_view_toggle_tree(KAJO_MOD_WINDOW(user_data));
}

static void
on_eng_pill_clicked(GtkButton *btn, gpointer user_data)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(user_data);
    if (!self || !self->lib_view) return;
    KajoModLibraryView *lv = self->lib_view;

    int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "eng-idx"));
    lv->eng_filter = (KajoModLibEngineFilter)idx;
    for (int i = 0; i < 5; i++) {
        if (i == idx) gtk_widget_add_css_class(lv->btn_eng[i], "active");
        else          gtk_widget_remove_css_class(lv->btn_eng[i], "active");
    }
    gtk_filter_changed(GTK_FILTER(lv->content_filter), GTK_FILTER_CHANGE_DIFFERENT);
    update_content_empty_hint(lv, NULL);
}

static void
on_lib_search_changed(GtkSearchEntry *entry, gpointer user_data)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(user_data);
    if (!self || !self->lib_view) return;
    KajoModLibraryView *lv = self->lib_view;

    const gchar *q = gtk_editable_get_text(GTK_EDITABLE(entry));
    g_free(lv->search_low);
    lv->search_low = kajo_match_fold(q);
    if (lv->search_all_roots) {
        schedule_all_roots_query(self, FALSE);
        return;
    }
    gtk_filter_changed(GTK_FILTER(lv->content_filter), GTK_FILTER_CHANGE_DIFFERENT);
    update_content_empty_hint(lv, NULL);
}

/* =========================================================================
 * Lifecycle & Explorer Builder
 * ========================================================================= */

void
mod_library_view_dispose(KajoModWindow *self)
{
    if (!self || !self->lib_view) return;
    KajoModLibraryView *lv = self->lib_view;
    g_clear_handle_id(&lv->all_roots_debounce_id, g_source_remove);
    g_clear_handle_id(&lv->index_poll_id, g_source_remove);
    if (lv->all_roots_cancellable) {
        g_cancellable_cancel(lv->all_roots_cancellable);
        g_clear_object(&lv->all_roots_cancellable);
    }
    if (lv->index_sync_cancel) {
        g_cancellable_cancel(lv->index_sync_cancel);
        g_clear_object(&lv->index_sync_cancel);
    }
    if (lv->tree_cancellable) {
        g_cancellable_cancel(lv->tree_cancellable);
        g_clear_object(&lv->tree_cancellable);
    }
    if (lv->content_cancellable) {
        g_cancellable_cancel(lv->content_cancellable);
        g_clear_object(&lv->content_cancellable);
    }
    g_clear_object(&lv->tree_selection);
    g_clear_object(&lv->tree_model);
    g_clear_object(&lv->tree_root_store);
    g_clear_object(&lv->content_selection);
    g_clear_object(&lv->content_filter_model);
    g_clear_object(&lv->content_filter);
    g_clear_object(&lv->content_store);
    g_clear_pointer(&lv->search_low, g_free);
    g_clear_pointer(&lv->selected_path, g_free);
    g_clear_pointer(&lv->loaded_root_paths, g_ptr_array_unref);
    g_clear_pointer(&lv->nav_history, g_ptr_array_unref);
    g_clear_pointer(&self->lib_view, g_free);
}

GtkWidget *
mod_library_view_build(KajoModWindow *self)
{
    KajoModLibraryView *lv = g_new0(KajoModLibraryView, 1);
    self->lib_view = lv;
    lv->tree_cancellable    = g_cancellable_new();
    lv->content_cancellable = g_cancellable_new();
    lv->eng_filter          = LIB_ENG_ALL;
    lv->search_low          = g_strdup("");
    lv->loaded_root_paths   = g_ptr_array_new_with_free_func(g_free);
    lv->nav_history         = g_ptr_array_new_with_free_func(mod_nav_hist_entry_free);
    lv->nav_history_pos     = -1;
    lv->eff_w               = 1070;
    kajo_responsive_pane_init(&lv->tree_pane_state, TRUE);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    lv->pane_vbox = vbox;
    gtk_widget_add_css_class(vbox, "mod-workspace-pane");
    gtk_widget_set_hexpand(vbox, TRUE);
    gtk_widget_set_vexpand(vbox, TRUE);

    /* 1. Pinned Roots Strip */
    lv->roots_flow = gtk_flow_box_new();
    gtk_widget_add_css_class(lv->roots_flow, "mod-roots-strip");
    gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(lv->roots_flow), GTK_SELECTION_NONE);
    gtk_flow_box_set_homogeneous(GTK_FLOW_BOX(lv->roots_flow), FALSE);
    gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(lv->roots_flow), 5);
    gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(lv->roots_flow), 4);
    gtk_flow_box_set_min_children_per_line(GTK_FLOW_BOX(lv->roots_flow), 1);
    gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(lv->roots_flow), 10);

    /* 2. Explorer Left Folder & Archive Tree Pane */
    lv->tree_pane = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(lv->tree_pane, "mod-exp-tree-pane");
    gtk_widget_set_size_request(lv->tree_pane, 140, -1);

    GtkWidget *tree_hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_add_css_class(tree_hdr, "mod-exp-tree-hdr");
    mod_window_append_row_label(tree_hdr, "FOLDERS & ARCHIVES", NULL, -1, 0.0f, TRUE);
    lv->lbl_tree_count = gtk_label_new("0 ROOTS");
    gtk_widget_add_css_class(lv->lbl_tree_count, "mod-pl-meta");
    gtk_widget_set_valign(lv->lbl_tree_count, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(tree_hdr), lv->lbl_tree_count);

    lv->tree_root_store = g_list_store_new(KAJO_TYPE_MOD_LIB_NODE);
    lv->tree_model = gtk_tree_list_model_new(
        G_LIST_MODEL(g_object_ref(lv->tree_root_store)),
        FALSE,
        FALSE,
        tree_create_child_model_cb,
        mod_window_weak_ref_new(self),
        mod_window_weak_ref_free);

    lv->tree_selection = gtk_single_selection_new(G_LIST_MODEL(g_object_ref(lv->tree_model)));
    gtk_single_selection_set_autoselect(lv->tree_selection, FALSE);
    gtk_single_selection_set_can_unselect(lv->tree_selection, TRUE);
    g_signal_connect(lv->tree_selection, "notify::selected",
                     G_CALLBACK(on_tree_selection_changed), self);

    GtkListItemFactory *tree_factory = gtk_signal_list_item_factory_new();
    g_signal_connect(tree_factory, "setup",  G_CALLBACK(on_tree_factory_setup),  self);
    g_signal_connect(tree_factory, "bind",   G_CALLBACK(on_tree_factory_bind),   self);
    g_signal_connect(tree_factory, "unbind", G_CALLBACK(on_tree_factory_unbind), self);

    lv->tree_list = gtk_list_view_new(GTK_SELECTION_MODEL(g_object_ref(lv->tree_selection)),
                                      tree_factory);
    gtk_widget_add_css_class(lv->tree_list, "mod-exp-tree-list");
    gtk_list_view_set_single_click_activate(GTK_LIST_VIEW(lv->tree_list), FALSE);
    g_signal_connect(lv->tree_list, "activate", G_CALLBACK(on_tree_list_activate), self);

    GtkWidget *tree_scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(tree_scroll),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(tree_scroll, TRUE);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(tree_scroll), lv->tree_list);

    gtk_box_append(GTK_BOX(lv->tree_pane), tree_hdr);
    gtk_box_append(GTK_BOX(lv->tree_pane), tree_scroll);

    /* 3. Explorer Right Pane (Breadcrumbs + Filter + Flat Content List) */
    lv->right_pane = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(lv->right_pane, "mod-exp-right-pane");
    gtk_widget_set_hexpand(lv->right_pane, TRUE);
    gtk_widget_set_vexpand(lv->right_pane, TRUE);

    GtkWidget *crumb_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_widget_add_css_class(crumb_bar, "mod-crumb-bar");

    lv->btn_tree_toggle = gtk_button_new_with_label("☰ TREE");
    gtk_widget_add_css_class(lv->btn_tree_toggle, "mod-tree-toggle");
    gtk_widget_set_tooltip_text(lv->btn_tree_toggle, "Toggle Folder Tree (Ctrl+B)");
    gtk_widget_set_valign(lv->btn_tree_toggle, GTK_ALIGN_CENTER);
    gtk_widget_set_visible(lv->btn_tree_toggle, FALSE);
    g_signal_connect(lv->btn_tree_toggle, "clicked", G_CALLBACK(on_tree_toggle_clicked), self);

    lv->btn_nav_back = mod_window_create_nav_button("←", G_CALLBACK(on_nav_back_clicked), self);
    gtk_widget_set_tooltip_text(lv->btn_nav_back, "Back (Alt+Left)");
    gtk_widget_set_sensitive(lv->btn_nav_back, FALSE);

    lv->btn_nav_fwd = mod_window_create_nav_button("→", G_CALLBACK(on_nav_fwd_clicked), self);
    gtk_widget_set_tooltip_text(lv->btn_nav_fwd, "Forward (Alt+Right)");
    gtk_widget_set_sensitive(lv->btn_nav_fwd, FALSE);

    lv->btn_nav_up = mod_window_create_nav_button("↑", G_CALLBACK(on_nav_up_clicked), self);
    gtk_widget_set_tooltip_text(lv->btn_nav_up, "Parent Folder (Alt+Up / Backspace)");
    gtk_widget_set_sensitive(lv->btn_nav_up, FALSE);

    lv->crumb_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 3);
    gtk_widget_set_valign(lv->crumb_box, GTK_ALIGN_CENTER);

    GtkWidget *crumb_scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(crumb_scroll),
                                   GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
    gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(crumb_scroll), FALSE);
    gtk_widget_set_size_request(crumb_scroll, 32, -1);
    gtk_widget_set_hexpand(crumb_scroll, TRUE);
    gtk_widget_set_valign(crumb_scroll, GTK_ALIGN_CENTER);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(crumb_scroll), lv->crumb_box);

    lv->btn_play_all = gtk_button_new_with_label("▶ PLAY ALL");
    gtk_widget_add_css_class(lv->btn_play_all, "kajo-btn-primary");
    gtk_widget_add_css_class(lv->btn_play_all, "compact");
    gtk_widget_set_valign(lv->btn_play_all, GTK_ALIGN_CENTER);
    g_signal_connect(lv->btn_play_all, "clicked", G_CALLBACK(on_play_all_clicked), self);
    lv->btn_add_all = mod_window_create_nav_button("+ ALL", G_CALLBACK(on_add_all_clicked), self);

    gtk_box_append(GTK_BOX(crumb_bar), lv->btn_tree_toggle);
    gtk_box_append(GTK_BOX(crumb_bar), lv->btn_nav_back);
    gtk_box_append(GTK_BOX(crumb_bar), lv->btn_nav_fwd);
    gtk_box_append(GTK_BOX(crumb_bar), lv->btn_nav_up);
    gtk_box_append(GTK_BOX(crumb_bar), crumb_scroll);
    gtk_box_append(GTK_BOX(crumb_bar), lv->btn_play_all);
    gtk_box_append(GTK_BOX(crumb_bar), lv->btn_add_all);

    GtkWidget *filter_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_add_css_class(filter_bar, "mod-filter-strip");

    GtkWidget *pills_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 3);
    gtk_widget_set_valign(pills_box, GTK_ALIGN_CENTER);
    static const char *const k_eng_labels[5] = { "ALL", "UADE", "SID", "GME", "MPT" };
    for (int i = 0; i < 5; i++) {
        GtkWidget *b = gtk_button_new_with_label(k_eng_labels[i]);
        gtk_widget_add_css_class(b, "mod-eng-pill");
        if (i == 0) gtk_widget_add_css_class(b, "active");
        gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
        g_object_set_data(G_OBJECT(b), "eng-idx", GINT_TO_POINTER(i));
        g_signal_connect(b, "clicked", G_CALLBACK(on_eng_pill_clicked), self);
        lv->btn_eng[i] = b;
        gtk_box_append(GTK_BOX(pills_box), b);
    }

    GtkWidget *spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(spacer, TRUE);

    lv->entry_search = gtk_search_entry_new();
    gtk_widget_add_css_class(lv->entry_search, "kajo-search-entry");
    gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(lv->entry_search), "Filter folder (Ctrl+F)...");
    gtk_editable_set_width_chars(GTK_EDITABLE(lv->entry_search), 6);
    gtk_editable_set_max_width_chars(GTK_EDITABLE(lv->entry_search), 20);
    gtk_widget_set_valign(lv->entry_search, GTK_ALIGN_CENTER);
    g_signal_connect(lv->entry_search, "search-changed", G_CALLBACK(on_lib_search_changed), self);

    GtkWidget *scope_group = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(scope_group, "kajo-seg-group");
    gtk_widget_set_valign(scope_group, GTK_ALIGN_CENTER);

    lv->btn_scope_folder = gtk_toggle_button_new_with_label("FOLDER");
    gtk_widget_add_css_class(lv->btn_scope_folder, "kajo-seg-btn");
    gtk_widget_add_css_class(lv->btn_scope_folder, "active");
    gtk_widget_set_tooltip_text(lv->btn_scope_folder, "Filter active folder (Ctrl+F)");
    gtk_widget_set_valign(lv->btn_scope_folder, GTK_ALIGN_CENTER);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(lv->btn_scope_folder), TRUE);

    lv->btn_scope_all = gtk_toggle_button_new_with_label("ALL ROOTS");
    gtk_widget_add_css_class(lv->btn_scope_all, "kajo-seg-btn");
    gtk_widget_set_tooltip_text(
        lv->btn_scope_all, "Search indexed tracks across all pinned roots (Ctrl+Shift+F)");
    gtk_widget_set_valign(lv->btn_scope_all, GTK_ALIGN_CENTER);
    gtk_toggle_button_set_group(
        GTK_TOGGLE_BUTTON(lv->btn_scope_all),
        GTK_TOGGLE_BUTTON(lv->btn_scope_folder));

    g_signal_connect(lv->btn_scope_folder, "toggled", G_CALLBACK(on_scope_toggled), self);
    g_signal_connect(lv->btn_scope_all,    "toggled", G_CALLBACK(on_scope_toggled), self);

    gtk_box_append(GTK_BOX(scope_group), lv->btn_scope_folder);
    gtk_box_append(GTK_BOX(scope_group), lv->btn_scope_all);

    lv->badge_lazy = gtk_label_new("LAZY FS");
    gtk_widget_add_css_class(lv->badge_lazy, "mod-lazy-badge");
    gtk_widget_set_tooltip_text(lv->badge_lazy,
                                "Directories and .lha/.zip archives scan lazily on selection");
    gtk_widget_set_valign(lv->badge_lazy, GTK_ALIGN_CENTER);

    gtk_box_append(GTK_BOX(filter_bar), pills_box);
    gtk_box_append(GTK_BOX(filter_bar), spacer);
    gtk_box_append(GTK_BOX(filter_bar), lv->entry_search);
    gtk_box_append(GTK_BOX(filter_bar), scope_group);
    gtk_box_append(GTK_BOX(filter_bar), lv->badge_lazy);

    lv->content_store = g_list_store_new(KAJO_TYPE_MOD_LIB_NODE);
    lv->content_filter = gtk_custom_filter_new(content_filter_match_cb, self, NULL);
    lv->content_filter_model = gtk_filter_list_model_new(
        G_LIST_MODEL(g_object_ref(lv->content_store)),
        GTK_FILTER(g_object_ref(lv->content_filter)));
    lv->content_selection = gtk_single_selection_new(
        G_LIST_MODEL(g_object_ref(lv->content_filter_model)));
    gtk_single_selection_set_autoselect(lv->content_selection, FALSE);
    gtk_single_selection_set_can_unselect(lv->content_selection, TRUE);

    GtkListItemFactory *content_factory = gtk_signal_list_item_factory_new();
    g_signal_connect(content_factory, "setup",  G_CALLBACK(on_content_factory_setup),  self);
    g_signal_connect(content_factory, "bind",   G_CALLBACK(on_content_factory_bind),   self);
    g_signal_connect(content_factory, "unbind", G_CALLBACK(on_content_factory_unbind), self);

    lv->content_list = gtk_list_view_new(GTK_SELECTION_MODEL(g_object_ref(lv->content_selection)),
                                         content_factory);
    gtk_widget_add_css_class(lv->content_list, "mod-exp-content-list");
    gtk_list_view_set_single_click_activate(GTK_LIST_VIEW(lv->content_list), FALSE);
    g_signal_connect(lv->content_list, "activate", G_CALLBACK(on_content_list_activate), self);

    GtkWidget *content_scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(content_scroll),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(content_scroll, TRUE);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(content_scroll), lv->content_list);

    lv->lbl_content_empty = gtk_label_new("");
    gtk_widget_add_css_class(lv->lbl_content_empty, "mod-empty-desc");
    gtk_widget_set_halign(lv->lbl_content_empty, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(lv->lbl_content_empty, GTK_ALIGN_CENTER);
    gtk_widget_set_visible(lv->lbl_content_empty, FALSE);

    GtkWidget *content_overlay = gtk_overlay_new();
    gtk_widget_set_vexpand(content_overlay, TRUE);
    gtk_widget_set_hexpand(content_overlay, TRUE);
    gtk_overlay_set_child(GTK_OVERLAY(content_overlay), content_scroll);
    gtk_overlay_add_overlay(GTK_OVERLAY(content_overlay), lv->lbl_content_empty);

    gtk_box_append(GTK_BOX(lv->right_pane), crumb_bar);
    gtk_box_append(GTK_BOX(lv->right_pane), filter_bar);
    gtk_box_append(GTK_BOX(lv->right_pane), content_overlay);

    /* 4. Explorer Horizontal Paned */
    lv->explorer_paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_widget_add_css_class(lv->explorer_paned, "mod-explorer-paned");
    gtk_widget_set_vexpand(lv->explorer_paned, TRUE);
    gtk_widget_set_hexpand(lv->explorer_paned, TRUE);
    gtk_paned_set_resize_start_child(GTK_PANED(lv->explorer_paned), FALSE);
    gtk_paned_set_shrink_start_child(GTK_PANED(lv->explorer_paned), TRUE);
    gtk_paned_set_resize_end_child(GTK_PANED(lv->explorer_paned), TRUE);
    gtk_paned_set_shrink_end_child(GTK_PANED(lv->explorer_paned), TRUE);
    gtk_paned_set_start_child(GTK_PANED(lv->explorer_paned), lv->tree_pane);
    gtk_paned_set_end_child(GTK_PANED(lv->explorer_paned), lv->right_pane);
    gtk_paned_set_position(GTK_PANED(lv->explorer_paned), 230);

    /* 5. Empty Roots State */
    GtkWidget *empty_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_add_css_class(empty_box, "mod-empty-state");
    gtk_widget_set_valign(empty_box, GTK_ALIGN_CENTER);
    gtk_widget_set_halign(empty_box, GTK_ALIGN_CENTER);

    GtkWidget *empty_title = gtk_label_new("NO LIBRARY FOLDERS PINNED");
    gtk_widget_add_css_class(empty_title, "mod-pane-title");
    GtkWidget *empty_desc = gtk_label_new(
        "Pin your Amiga Modland, HVSC SID, or Chiptune directories.\n"
        "Directories & .lha/.zip archives browse lazily in the Explorer tree.");
    gtk_widget_add_css_class(empty_desc, "mod-empty-desc");
    gtk_label_set_justify(GTK_LABEL(empty_desc), GTK_JUSTIFY_CENTER);
    gtk_label_set_wrap(GTK_LABEL(empty_desc), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(empty_desc), 44);
    GtkWidget *btn_empty_pin = gtk_button_new_with_label("+ PIN MUSIC FOLDER");
    gtk_widget_add_css_class(btn_empty_pin, "kajo-btn-primary");
    gtk_widget_set_halign(btn_empty_pin, GTK_ALIGN_CENTER);
    g_signal_connect(btn_empty_pin, "clicked", G_CALLBACK(on_add_root_clicked), self);

    gtk_box_append(GTK_BOX(empty_box), empty_title);
    gtk_box_append(GTK_BOX(empty_box), empty_desc);
    gtk_box_append(GTK_BOX(empty_box), btn_empty_pin);

    lv->list_stack = gtk_stack_new();
    gtk_widget_set_vexpand(lv->list_stack, TRUE);
    gtk_widget_set_hexpand(lv->list_stack, TRUE);
    gtk_stack_add_named(GTK_STACK(lv->list_stack), lv->explorer_paned, "explorer");
    gtk_stack_add_named(GTK_STACK(lv->list_stack), empty_box, "empty");

    gtk_box_append(GTK_BOX(vbox), lv->roots_flow);
    gtk_box_append(GTK_BOX(vbox), lv->list_stack);

    mod_library_view_refresh_roots(self);
    return vbox;
}
