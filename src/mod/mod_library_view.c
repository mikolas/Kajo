#include "mod_window_private.h"
#include "mod_library_model.h"

/* =========================================================================
 * KajoModLibNode: GObject wrapper for GtkTreeListModel rows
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
    GListStore          *children;
    gboolean             loaded;
    gboolean             loading;
    gboolean             is_placeholder;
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

static KajoModLibNode *
lib_node_new_placeholder(const gchar *label)
{
    KajoModLibNode *n = g_object_new(KAJO_TYPE_MOD_LIB_NODE, NULL);
    n->kind           = KAJO_MOD_LIB_FILE;
    n->name           = g_strdup(label ? label : "Scanning...");
    n->engine         = KAJO_MOD_ENGINE_NONE;
    n->is_placeholder = TRUE;
    return n;
}

/* =========================================================================
 * KajoModLibraryView: Private state attached to KajoModWindow
 * ========================================================================= */

typedef enum {
    LIB_ENG_ALL = 0,
    LIB_ENG_UADE,
    LIB_ENG_SID,
    LIB_ENG_GME,
    LIB_ENG_MPT,
} KajoModLibEngineFilter;

struct _KajoModLibraryView {
    GtkWidget             *pane_vbox;
    GtkWidget             *roots_flow;
    GtkWidget             *btn_eng[5];
    GtkWidget             *entry_search;
    GtkWidget             *badge_lazy;
    GtkWidget             *list_stack;
    GtkWidget             *list_view;
    GListStore            *root_store;
    GtkTreeListModel      *tree_model;
    GtkCustomFilter       *filter;
    GtkFilterListModel    *filter_model;
    GtkSingleSelection    *selection;
    GCancellable          *cancellable;
    guint                  pending_loads;
    KajoModLibEngineFilter eng_filter;
    gchar                 *search_low;
    GPtrArray             *loaded_root_paths; /* Last applied root path list */
};

static const gchar *
badge_for_lib_node(const KajoModLibNode *node)
{
    if (!node || node->is_placeholder) return "";
    if (node->kind == KAJO_MOD_LIB_ARCHIVE) return "ARCHIVE";
    if (node->kind == KAJO_MOD_LIB_DIR)     return "";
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
node_text_matches(const KajoModLibNode *node, const gchar *q_low)
{
    if (!q_low || !*q_low)
        return TRUE;
    const gchar *fields[3] = { node->name, node->path, node->archive_member };
    for (int i = 0; i < 3; i++) {
        if (!fields[i] || !*fields[i]) continue;
        g_autofree gchar *low = g_ascii_strdown(fields[i], -1);
        if (strstr(low, q_low) != NULL)
            return TRUE;
    }
    return FALSE;
}

static gboolean
lib_filter_match_cb(gpointer item, gpointer user_data)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(user_data);
    if (!self || !self->lib_view || !GTK_IS_TREE_LIST_ROW(item))
        return TRUE;

    KajoModLibraryView *lv = self->lib_view;
    if (lv->eng_filter == LIB_ENG_ALL && (!lv->search_low || !*lv->search_low))
        return TRUE;

    g_autoptr(KajoModLibNode) node = KAJO_MOD_LIB_NODE(gtk_tree_list_row_get_item(GTK_TREE_LIST_ROW(item)));
    if (!node)
        return TRUE;
    if (node->is_placeholder || node->is_root)
        return TRUE;

    if (node->kind == KAJO_MOD_LIB_DIR || node->kind == KAJO_MOD_LIB_ARCHIVE) {
        if (!lv->search_low || !*lv->search_low)
            return TRUE;
        if (node_text_matches(node, lv->search_low))
            return TRUE;
        /* Keep un-loaded containers and loaded containers with matching children visible */
        if (!node->loaded || !node->children)
            return TRUE;
        guint n = g_list_model_get_n_items(G_LIST_MODEL(node->children));
        for (guint i = 0; i < n; i++) {
            g_autoptr(KajoModLibNode) ch = g_list_model_get_item(G_LIST_MODEL(node->children), i);
            if (ch && (ch->kind == KAJO_MOD_LIB_DIR || ch->kind == KAJO_MOD_LIB_ARCHIVE ||
                       (engine_matches_filter(ch->engine, lv->eng_filter) &&
                        node_text_matches(ch, lv->search_low)))) {
                return TRUE;
            }
        }
        return FALSE;
    }

    return engine_matches_filter(node->engine, lv->eng_filter) &&
           node_text_matches(node, lv->search_low);
}

/* =========================================================================
 * Async Lazy Child Directory / Archive Loading
 * ========================================================================= */

typedef struct {
    GWeakRef            win_ref;
    GWeakRef            node_ref;
    KajoModLibEntryKind kind;
    gchar              *path;
} LibLoadTaskCtx;

static void
lib_load_task_ctx_free(gpointer data)
{
    LibLoadTaskCtx *ctx = (LibLoadTaskCtx *)data;
    if (!ctx) return;
    g_weak_ref_clear(&ctx->win_ref);
    g_weak_ref_clear(&ctx->node_ref);
    g_free(ctx->path);
    g_free(ctx);
}

static void
lib_load_task_thread(GTask        *task,
                     gpointer      source_object G_GNUC_UNUSED,
                     gpointer      task_data,
                     GCancellable *cancellable)
{
    LibLoadTaskCtx *ctx = (LibLoadTaskCtx *)task_data;
    GError *err = NULL;
    GPtrArray *entries = NULL;

    if (ctx->kind == KAJO_MOD_LIB_ARCHIVE)
        entries = kajo_mod_library_list_archive(ctx->path, cancellable, &err);
    else
        entries = kajo_mod_library_list_dir(ctx->path, cancellable, &err);

    if (!entries) {
        g_task_return_error(task, err);
        return;
    }
    g_task_return_pointer(task, entries, (GDestroyNotify)g_ptr_array_unref);
}

static void
update_lazy_badge(KajoModLibraryView *lv)
{
    if (!lv || !GTK_IS_LABEL(lv->badge_lazy))
        return;
    if (lv->pending_loads > 0) {
        gtk_label_set_text(GTK_LABEL(lv->badge_lazy), "SCANNING…");
        gtk_widget_add_css_class(lv->badge_lazy, "scanning");
    } else {
        gtk_label_set_text(GTK_LABEL(lv->badge_lazy), "⚡ LAZY FS");
        gtk_widget_remove_css_class(lv->badge_lazy, "scanning");
    }
}

static void
on_lib_load_done(GObject      *source_object G_GNUC_UNUSED,
                 GAsyncResult *res,
                 gpointer      user_data G_GNUC_UNUSED)
{
    GTask *task = G_TASK(res);
    LibLoadTaskCtx *ctx = (LibLoadTaskCtx *)g_task_get_task_data(task);
    g_autoptr(GError) err = NULL;
    g_autoptr(GPtrArray) entries = g_task_propagate_pointer(task, &err);

    if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        return;

    g_autoptr(KajoModWindow) self = ctx ? g_weak_ref_get(&ctx->win_ref) : NULL;
    g_autoptr(KajoModLibNode) node = ctx ? g_weak_ref_get(&ctx->node_ref) : NULL;
    if (!self || !self->lib_view || !node || !node->children)
        return;

    KajoModLibraryView *lv = self->lib_view;
    if (lv->pending_loads > 0)
        lv->pending_loads--;
    update_lazy_badge(lv);

    node->loading = FALSE;
    node->loaded  = TRUE;

    guint old_n = g_list_model_get_n_items(G_LIST_MODEL(node->children));
    if (err || !entries || entries->len == 0) {
        const gchar *msg = err ? "(unreadable)" : "(empty)";
        g_autoptr(KajoModLibNode) ph = lib_node_new_placeholder(msg);
        gpointer arr[1] = { ph };
        g_list_store_splice(node->children, 0, old_n, arr, 1);
    } else {
        guint n = entries->len;
        g_autofree gpointer *arr = g_new0(gpointer, n);
        for (guint i = 0; i < n; i++) {
            const KajoModLibEntry *e = g_ptr_array_index(entries, i);
            arr[i] = lib_node_new_from_entry(e);
        }
        g_list_store_splice(node->children, 0, old_n, arr, n);
        for (guint i = 0; i < n; i++)
            g_object_unref(arr[i]);
    }

    if (lv->eng_filter != LIB_ENG_ALL || (lv->search_low && *lv->search_low))
        gtk_filter_changed(GTK_FILTER(lv->filter), GTK_FILTER_CHANGE_DIFFERENT);
}

static GListModel *
lib_create_child_model_cb(gpointer item, gpointer user_data)
{
    KajoModLibNode *node = KAJO_MOD_LIB_NODE(item);
    if (!node || node->is_placeholder ||
        (node->kind != KAJO_MOD_LIB_DIR && node->kind != KAJO_MOD_LIB_ARCHIVE)) {
        return NULL;
    }

    if (!node->children)
        node->children = g_list_store_new(KAJO_TYPE_MOD_LIB_NODE);

    GWeakRef *win_wr = (GWeakRef *)user_data;
    g_autoptr(KajoModWindow) self = win_wr ? g_weak_ref_get(win_wr) : NULL;
    if (self && self->lib_view && !node->loaded && !node->loading && node->path) {
        g_autoptr(KajoModLibNode) ph = lib_node_new_placeholder("Scanning...");
        g_list_store_append(node->children, ph);

        node->loading = TRUE;
        self->lib_view->pending_loads++;
        update_lazy_badge(self->lib_view);

        LibLoadTaskCtx *ctx = g_new0(LibLoadTaskCtx, 1);
        g_weak_ref_init(&ctx->win_ref, self);
        g_weak_ref_init(&ctx->node_ref, node);
        ctx->kind = node->kind;
        ctx->path = g_strdup(node->path);

        g_autoptr(GTask) task = g_task_new(NULL, self->lib_view->cancellable,
                                           on_lib_load_done, NULL);
        g_task_set_task_data(task, ctx, lib_load_task_ctx_free);
        g_task_run_in_thread(task, lib_load_task_thread);
    }

    return g_object_ref(G_LIST_MODEL(node->children));
}

/* =========================================================================
 * Track & Directory Actions
 * ========================================================================= */

static void
trigger_node_open(KajoModWindow *self, KajoModLibNode *node, KajoModOpenMode mode)
{
    if (!self || !node || node->is_placeholder) return;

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
get_bound_node_from_row_widget(GtkWidget *btn)
{
    GtkWidget *exp = btn ? gtk_widget_get_ancestor(btn, GTK_TYPE_TREE_EXPANDER) : NULL;
    if (!exp) return NULL;
    return g_object_get_data(G_OBJECT(exp), "bound-node");
}

static void
on_lib_row_play_clicked(GtkButton *btn, gpointer user_data)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(user_data);
    KajoModLibNode *node = get_bound_node_from_row_widget(GTK_WIDGET(btn));
    trigger_node_open(self, node, KAJO_MOD_OPEN_APPEND_PLAY);
}

static void
on_lib_row_add_clicked(GtkButton *btn, gpointer user_data)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(user_data);
    KajoModLibNode *node = get_bound_node_from_row_widget(GTK_WIDGET(btn));
    trigger_node_open(self, node, KAJO_MOD_OPEN_ENQUEUE);
}

static void
on_lib_list_activate(GtkListView *lv G_GNUC_UNUSED, guint pos, gpointer user_data)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(user_data);
    if (!self || !self->lib_view || !self->lib_view->selection) return;

    g_autoptr(GtkTreeListRow) trow = GTK_TREE_LIST_ROW(
        g_list_model_get_item(G_LIST_MODEL(self->lib_view->selection), pos));
    if (!trow) return;

    g_autoptr(KajoModLibNode) node = KAJO_MOD_LIB_NODE(gtk_tree_list_row_get_item(trow));
    if (!node || node->is_placeholder) return;

    if (node->kind == KAJO_MOD_LIB_DIR || node->kind == KAJO_MOD_LIB_ARCHIVE) {
        gtk_tree_list_row_set_expanded(trow, !gtk_tree_list_row_get_expanded(trow));
    } else {
        trigger_node_open(self, node, KAJO_MOD_OPEN_APPEND_PLAY);
    }
}

/* =========================================================================
 * GtkSignalListItemFactory (Connect signals ONCE in setup)
 * ========================================================================= */

typedef struct {
    GtkWidget *expander;
    GtkWidget *lbl_icon;
    GtkWidget *lbl_name;
    GtkWidget *lbl_badge;
    GtkWidget *btn_play;
    GtkWidget *btn_add;
    GtkWidget *btn_dir_play;
    GtkWidget *btn_dir_add;
} LibRowWidgets;

static void
on_lib_factory_setup(GtkSignalListItemFactory *factory G_GNUC_UNUSED,
                     GtkListItem              *item,
                     gpointer                  user_data)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(user_data);
    GtkWidget *exp = gtk_tree_expander_new();
    gtk_widget_set_hexpand(exp, TRUE);

    GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_add_css_class(hbox, "mod-lib-row");
    gtk_widget_set_valign(hbox, GTK_ALIGN_CENTER);

    GtkWidget *icon = gtk_label_new("♪");
    gtk_widget_add_css_class(icon, "mod-lib-icon");
    gtk_widget_set_valign(icon, GTK_ALIGN_CENTER);

    GtkWidget *name = gtk_label_new("");
    gtk_widget_add_css_class(name, "mod-lib-name");
    gtk_label_set_xalign(GTK_LABEL(name), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand(name, TRUE);
    gtk_widget_set_valign(name, GTK_ALIGN_CENTER);

    GtkWidget *badge = gtk_label_new("");
    gtk_widget_add_css_class(badge, "mod-lib-badge");
    gtk_widget_set_valign(badge, GTK_ALIGN_CENTER);

    GtkWidget *btn_play = gtk_button_new_with_label("▶");
    gtk_widget_add_css_class(btn_play, "mod-mini-act");
    gtk_widget_set_tooltip_text(btn_play, "Append & Play");
    gtk_widget_set_valign(btn_play, GTK_ALIGN_CENTER);
    g_signal_connect(btn_play, "clicked", G_CALLBACK(on_lib_row_play_clicked), self);

    GtkWidget *btn_add = gtk_button_new_with_label("+");
    gtk_widget_add_css_class(btn_add, "mod-mini-act");
    gtk_widget_set_tooltip_text(btn_add, "Enqueue without interrupting playback");
    gtk_widget_set_valign(btn_add, GTK_ALIGN_CENTER);
    g_signal_connect(btn_add, "clicked", G_CALLBACK(on_lib_row_add_clicked), self);

    GtkWidget *btn_dir_play = gtk_button_new_with_label("▶ ALL");
    gtk_widget_add_css_class(btn_dir_play, "mod-mini-act");
    gtk_widget_set_tooltip_text(btn_dir_play, "Append all tracks & Play first");
    gtk_widget_set_valign(btn_dir_play, GTK_ALIGN_CENTER);
    g_signal_connect(btn_dir_play, "clicked", G_CALLBACK(on_lib_row_play_clicked), self);

    GtkWidget *btn_dir_add = gtk_button_new_with_label("+ ALL");
    gtk_widget_add_css_class(btn_dir_add, "mod-mini-act");
    gtk_widget_set_tooltip_text(btn_dir_add, "Enqueue all tracks");
    gtk_widget_set_valign(btn_dir_add, GTK_ALIGN_CENTER);
    g_signal_connect(btn_dir_add, "clicked", G_CALLBACK(on_lib_row_add_clicked), self);

    gtk_box_append(GTK_BOX(hbox), icon);
    gtk_box_append(GTK_BOX(hbox), name);
    gtk_box_append(GTK_BOX(hbox), badge);
    gtk_box_append(GTK_BOX(hbox), btn_play);
    gtk_box_append(GTK_BOX(hbox), btn_add);
    gtk_box_append(GTK_BOX(hbox), btn_dir_play);
    gtk_box_append(GTK_BOX(hbox), btn_dir_add);

    gtk_tree_expander_set_child(GTK_TREE_EXPANDER(exp), hbox);
    gtk_list_item_set_child(item, exp);

    LibRowWidgets *rw = g_new0(LibRowWidgets, 1);
    rw->expander     = exp;
    rw->lbl_icon     = icon;
    rw->lbl_name     = name;
    rw->lbl_badge    = badge;
    rw->btn_play     = btn_play;
    rw->btn_add      = btn_add;
    rw->btn_dir_play = btn_dir_play;
    rw->btn_dir_add  = btn_dir_add;
    g_object_set_data_full(G_OBJECT(item), "row-widgets", rw, g_free);
}

static void
on_lib_factory_bind(GtkSignalListItemFactory *factory G_GNUC_UNUSED,
                    GtkListItem              *item,
                    gpointer                  user_data G_GNUC_UNUSED)
{
    LibRowWidgets *rw = g_object_get_data(G_OBJECT(item), "row-widgets");
    GtkTreeListRow *trow = GTK_TREE_LIST_ROW(gtk_list_item_get_item(item));
    if (!rw || !trow) return;

    gtk_tree_expander_set_list_row(GTK_TREE_EXPANDER(rw->expander), trow);

    g_autoptr(KajoModLibNode) node = KAJO_MOD_LIB_NODE(gtk_tree_list_row_get_item(trow));
    if (!node) return;

    g_object_set_data_full(G_OBJECT(rw->expander), "bound-node",
                           g_object_ref(node), g_object_unref);

    const gchar *icon_txt = "♪";
    if (node->is_placeholder)               icon_txt = "…";
    else if (node->kind == KAJO_MOD_LIB_DIR) icon_txt = "📁";
    else if (node->kind == KAJO_MOD_LIB_ARCHIVE) icon_txt = "📦";

    gtk_label_set_text(GTK_LABEL(rw->lbl_icon), icon_txt);
    gtk_label_set_text(GTK_LABEL(rw->lbl_name), node->name ? node->name : "");

    const gchar *bdg = badge_for_lib_node(node);
    gtk_label_set_text(GTK_LABEL(rw->lbl_badge), bdg);
    gtk_widget_set_visible(rw->lbl_badge, bdg[0] != '\0');
    if (node->kind == KAJO_MOD_LIB_ARCHIVE)
        gtk_widget_add_css_class(rw->lbl_badge, "archive");
    else
        gtk_widget_remove_css_class(rw->lbl_badge, "archive");

    gboolean is_container = !node->is_placeholder &&
                            (node->kind == KAJO_MOD_LIB_DIR || node->kind == KAJO_MOD_LIB_ARCHIVE);
    gboolean is_track = !node->is_placeholder && !is_container;

    gtk_widget_set_visible(rw->btn_play,     is_track);
    gtk_widget_set_visible(rw->btn_add,      is_track);
    gtk_widget_set_visible(rw->btn_dir_play, is_container);
    gtk_widget_set_visible(rw->btn_dir_add,  is_container);
}

static void
on_lib_factory_unbind(GtkSignalListItemFactory *factory G_GNUC_UNUSED,
                      GtkListItem              *item,
                      gpointer                  user_data G_GNUC_UNUSED)
{
    LibRowWidgets *rw = g_object_get_data(G_OBJECT(item), "row-widgets");
    if (!rw) return;
    g_object_set_data(G_OBJECT(rw->expander), "bound-node", NULL);
    gtk_tree_expander_set_list_row(GTK_TREE_EXPANDER(rw->expander), NULL);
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
focus_and_expand_root_path(KajoModWindow *self, const gchar *root_path)
{
    if (!self || !self->lib_view || !self->lib_view->selection || !root_path)
        return;

    guint n = g_list_model_get_n_items(G_LIST_MODEL(self->lib_view->selection));
    for (guint i = 0; i < n; i++) {
        g_autoptr(GtkTreeListRow) trow = GTK_TREE_LIST_ROW(
            g_list_model_get_item(G_LIST_MODEL(self->lib_view->selection), i));
        if (!trow) continue;
        g_autoptr(KajoModLibNode) node = KAJO_MOD_LIB_NODE(gtk_tree_list_row_get_item(trow));
        if (node && node->is_root && g_strcmp0(node->path, root_path) == 0) {
            gtk_tree_list_row_set_expanded(trow, TRUE);
            gtk_single_selection_set_selected(self->lib_view->selection, i);
            gtk_list_view_scroll_to(GTK_LIST_VIEW(self->lib_view->list_view),
                                    i, GTK_LIST_SCROLL_SELECT, NULL);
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
    focus_and_expand_root_path(self, p);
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
    focus_and_expand_root_path(self, root_path);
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

    /* Rebuild roots strip chips */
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

    /* Only reset expanded tree state if the set of root paths changed */
    if (!string_ptr_arrays_equal(lv->loaded_root_paths, desired)) {
        g_ptr_array_unref(lv->loaded_root_paths);
        lv->loaded_root_paths = g_ptr_array_ref(desired);

        g_list_store_remove_all(lv->root_store);
        for (guint i = 0; i < desired->len; i++) {
            const gchar *rp = g_ptr_array_index(desired, i);
            g_autoptr(KajoModLibNode) rn = lib_node_new_root(rp);
            g_list_store_append(lv->root_store, rn);
        }
    }

    gtk_stack_set_visible_child_name(GTK_STACK(lv->list_stack),
                                     desired->len > 0 ? "tree" : "empty");
}

/* =========================================================================
 * Filter Pills & Instant Search
 * ========================================================================= */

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
    gtk_filter_changed(GTK_FILTER(lv->filter), GTK_FILTER_CHANGE_DIFFERENT);
}

static void
on_lib_search_changed(GtkEditable *editable, gpointer user_data)
{
    KajoModWindow *self = KAJO_MOD_WINDOW(user_data);
    if (!self || !self->lib_view) return;
    KajoModLibraryView *lv = self->lib_view;

    const gchar *q = gtk_editable_get_text(editable);
    g_free(lv->search_low);
    lv->search_low = g_strstrip(g_ascii_strdown(q ? q : "", -1));
    gtk_filter_changed(GTK_FILTER(lv->filter), GTK_FILTER_CHANGE_DIFFERENT);
}

/* =========================================================================
 * Lifecycle & Builder
 * ========================================================================= */

void
mod_library_view_dispose(KajoModWindow *self)
{
    if (!self || !self->lib_view) return;
    KajoModLibraryView *lv = self->lib_view;
    if (lv->cancellable) {
        g_cancellable_cancel(lv->cancellable);
        g_clear_object(&lv->cancellable);
    }
    g_clear_object(&lv->selection);
    g_clear_object(&lv->filter_model);
    g_clear_object(&lv->filter);
    g_clear_object(&lv->tree_model);
    g_clear_object(&lv->root_store);
    g_clear_pointer(&lv->search_low, g_free);
    g_clear_pointer(&lv->loaded_root_paths, g_ptr_array_unref);
    g_clear_pointer(&self->lib_view, g_free);
}

GtkWidget *
mod_library_view_build(KajoModWindow *self)
{
    KajoModLibraryView *lv = g_new0(KajoModLibraryView, 1);
    self->lib_view = lv;
    lv->cancellable       = g_cancellable_new();
    lv->eng_filter        = LIB_ENG_ALL;
    lv->search_low        = g_strdup("");
    lv->loaded_root_paths = g_ptr_array_new_with_free_func(g_free);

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

    /* 2. Engine Filter Pills + Search + Lazy Badge */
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

    lv->entry_search = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(lv->entry_search), "Path / track / .lha...");
    gtk_editable_set_width_chars(GTK_EDITABLE(lv->entry_search), 10);
    gtk_editable_set_max_width_chars(GTK_EDITABLE(lv->entry_search), 22);
    gtk_widget_set_valign(lv->entry_search, GTK_ALIGN_CENTER);
    g_signal_connect(lv->entry_search, "changed", G_CALLBACK(on_lib_search_changed), self);

    lv->badge_lazy = gtk_label_new("⚡ LAZY FS");
    gtk_widget_add_css_class(lv->badge_lazy, "mod-lazy-badge");
    gtk_widget_set_tooltip_text(lv->badge_lazy,
                                "Directories and .lha/.zip archives scan lazily on expand");
    gtk_widget_set_valign(lv->badge_lazy, GTK_ALIGN_CENTER);

    gtk_box_append(GTK_BOX(filter_bar), pills_box);
    gtk_box_append(GTK_BOX(filter_bar), spacer);
    gtk_box_append(GTK_BOX(filter_bar), lv->entry_search);
    gtk_box_append(GTK_BOX(filter_bar), lv->badge_lazy);

    /* 3. Lazy Tree Model Stack */
    lv->root_store = g_list_store_new(KAJO_TYPE_MOD_LIB_NODE);
    lv->tree_model = gtk_tree_list_model_new(
        G_LIST_MODEL(g_object_ref(lv->root_store)),
        FALSE, /* passthrough: expose GtkTreeListRow */
        FALSE, /* autoexpand: strictly lazy */
        lib_create_child_model_cb,
        mod_window_weak_ref_new(self),
        mod_window_weak_ref_free);

    lv->filter = gtk_custom_filter_new(lib_filter_match_cb, self, NULL);
    lv->filter_model = gtk_filter_list_model_new(
        G_LIST_MODEL(g_object_ref(lv->tree_model)),
        GTK_FILTER(g_object_ref(lv->filter)));

    lv->selection = gtk_single_selection_new(G_LIST_MODEL(g_object_ref(lv->filter_model)));
    gtk_single_selection_set_autoselect(lv->selection, FALSE);
    gtk_single_selection_set_can_unselect(lv->selection, TRUE);

    GtkListItemFactory *factory = gtk_signal_list_item_factory_new();
    g_signal_connect(factory, "setup",  G_CALLBACK(on_lib_factory_setup),  self);
    g_signal_connect(factory, "bind",   G_CALLBACK(on_lib_factory_bind),   self);
    g_signal_connect(factory, "unbind", G_CALLBACK(on_lib_factory_unbind), self);

    lv->list_view = gtk_list_view_new(GTK_SELECTION_MODEL(g_object_ref(lv->selection)), factory);
    gtk_widget_add_css_class(lv->list_view, "mod-lib-listview");
    gtk_list_view_set_single_click_activate(GTK_LIST_VIEW(lv->list_view), FALSE);
    g_signal_connect(lv->list_view, "activate", G_CALLBACK(on_lib_list_activate), self);

    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(scroll, TRUE);
    gtk_widget_set_hexpand(scroll, TRUE);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), lv->list_view);

    /* Empty-state placeholder when no roots are pinned yet */
    GtkWidget *empty_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_add_css_class(empty_box, "mod-empty-state");
    gtk_widget_set_valign(empty_box, GTK_ALIGN_CENTER);
    gtk_widget_set_halign(empty_box, GTK_ALIGN_CENTER);

    GtkWidget *empty_title = gtk_label_new("NO LIBRARY FOLDERS PINNED");
    gtk_widget_add_css_class(empty_title, "mod-pane-title");
    GtkWidget *empty_desc = gtk_label_new(
        "Pin your Amiga Modland, HVSC SID, or Chiptune directories.\n"
        "Directories & .lha/.zip archives browse lazily with zero upfront indexing.");
    gtk_widget_add_css_class(empty_desc, "mod-empty-desc");
    gtk_label_set_justify(GTK_LABEL(empty_desc), GTK_JUSTIFY_CENTER);
    GtkWidget *btn_empty_pin = gtk_button_new_with_label("+ PIN MUSIC FOLDER");
    gtk_widget_add_css_class(btn_empty_pin, "files-nav-btn");
    gtk_widget_add_css_class(btn_empty_pin, "action-btn-primary");
    gtk_widget_set_halign(btn_empty_pin, GTK_ALIGN_CENTER);
    g_signal_connect(btn_empty_pin, "clicked", G_CALLBACK(on_add_root_clicked), self);

    gtk_box_append(GTK_BOX(empty_box), empty_title);
    gtk_box_append(GTK_BOX(empty_box), empty_desc);
    gtk_box_append(GTK_BOX(empty_box), btn_empty_pin);

    lv->list_stack = gtk_stack_new();
    gtk_widget_set_vexpand(lv->list_stack, TRUE);
    gtk_widget_set_hexpand(lv->list_stack, TRUE);
    gtk_stack_add_named(GTK_STACK(lv->list_stack), scroll, "tree");
    gtk_stack_add_named(GTK_STACK(lv->list_stack), empty_box, "empty");

    gtk_box_append(GTK_BOX(vbox), lv->roots_flow);
    gtk_box_append(GTK_BOX(vbox), filter_bar);
    gtk_box_append(GTK_BOX(vbox), lv->list_stack);

    mod_library_view_refresh_roots(self);
    return vbox;
}
