#include "../settings_common.h"
#include "../settings_pages.h"
#include "../../common/kajo_search_db.h"
#include "../../config/kajo_config_store.h"

#include <gio/gio.h>
#include <string.h>

typedef struct _SettingsPageSearch {
    GtkBox parent_instance;

    GtkWidget *toggle_daemon;
    GtkWidget *btn_reindex;
    GtkWidget *warn_banner;
    GtkWidget *warn_label;

    GtkWidget *roots_list;
    GtkWidget *app_roots_box;
    GtkWidget *app_roots_list;
    GtkWidget *btn_add_root;

    GtkWidget *excludes_list;
    GtkWidget *entry_add_exclude;
    GtkWidget *sw_sid_stil;

    /* Draft state (for explicit Save & Apply / Revert) */
    gboolean   draft_enabled;
    gboolean   draft_sid_stil;
    gint       draft_max_watches;
    GPtrArray *draft_roots;
    GPtrArray *draft_excludes;

    /* Saved baseline */
    gboolean   saved_enabled;
    gboolean   saved_sid_stil;
    gint       saved_max_watches;
    GPtrArray *saved_roots;
    GPtrArray *saved_excludes;

    /* Live status snapshot */
    KajoIndexStatus *last_status;
    GCancellable    *status_cancel;
    GCancellable    *action_cancel;
    GCancellable    *dlg_cancel;
    guint            scan_poll_id;
    gboolean         syncing_ui;
} SettingsPageSearch;

typedef struct _SettingsPageSearchClass {
    GtkBoxClass parent_class;
} SettingsPageSearchClass;

G_DEFINE_TYPE(SettingsPageSearch, settings_page_search, GTK_TYPE_BOX)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(SettingsPageSearch, g_object_unref)

static void refresh_lists_and_dirty(SettingsPageSearch *self);
static void refresh_live_status_async(SettingsPageSearch *self);

static GPtrArray *
copy_str_array(const GPtrArray *src)
{
    GPtrArray *out = g_ptr_array_new_with_free_func(g_free);
    if (!src)
        return out;
    for (guint i = 0; i < src->len; i++) {
        const char *s = g_ptr_array_index(src, i);
        if (s && *s)
            g_ptr_array_add(out, g_strdup(s));
    }
    return out;
}

static gboolean
str_arrays_equal(const GPtrArray *a, const GPtrArray *b)
{
    guint na = a ? a->len : 0;
    guint nb = b ? b->len : 0;
    if (na != nb)
        return FALSE;
    for (guint i = 0; i < na; i++) {
        if (g_strcmp0(g_ptr_array_index(a, i), g_ptr_array_index(b, i)) != 0)
            return FALSE;
    }
    return TRUE;
}

static gboolean
str_array_has(const GPtrArray *arr, const char *val)
{
    if (!arr || !val)
        return FALSE;
    for (guint i = 0; i < arr->len; i++) {
        if (g_strcmp0(g_ptr_array_index(arr, i), val) == 0)
            return TRUE;
    }
    return FALSE;
}

static void
clear_listbox(GtkWidget *listbox)
{
    if (!listbox)
        return;
    GtkWidget *ch;
    while ((ch = gtk_widget_get_first_child(listbox)) != NULL)
        gtk_list_box_remove(GTK_LIST_BOX(listbox), ch);
}

static void
update_telemetry(SettingsPageSearch *self)
{
    GtkWidget *page = GTK_WIDGET(self);
    const KajoIndexStatus *st = self->last_status;

    if (st && st->online) {
        settings_page_set_counter(page, 0, "DAEMON",
                                  st->scanning ? "INDEXING..." : "ONLINE",
                                  st->scanning ? "warn" : "success");
        g_autofree char *fstr = g_strdup_printf("%" G_GINT64_FORMAT " FILES", st->files_count);
        g_autofree char *astr = g_strdup_printf("%" G_GINT64_FORMAT " ENTRIES", st->app_entries_count);
        g_autofree char *wstr = g_strdup_printf("%d / %d", st->watches_used, st->max_watches);
        settings_page_set_counter(page, 1, "FILES INDEXED", fstr, "accent");
        settings_page_set_counter(page, 2, "DOMAIN ENTRIES", astr, NULL);
        settings_page_set_counter(page, 3, "WATCHES", wstr,
                                  st->watch_limit_reached ? "warn" : NULL);
        if (self->warn_banner) {
            gtk_widget_set_visible(self->warn_banner, st->watch_limit_reached);
            if (st->watch_limit_reached && self->warn_label) {
                g_autofree char *msg = g_strdup_printf(
                    "⚠ inotify watch limit reached (%d / %d). Add exclusions or split large build trees.",
                    st->watches_used, st->max_watches);
                gtk_label_set_text(GTK_LABEL(self->warn_label), msg);
            }
        }
        toggle_card_set_subtitle(
            self->toggle_daemon,
            "kajo-indexd online • Real-time inotify + SQLite WAL/FTS5 (files only)");
    } else {
        settings_page_set_counter(page, 0, "DAEMON",
                                  self->draft_enabled ? "OFFLINE" : "DISABLED",
                                  self->draft_enabled ? "warn" : NULL);
        settings_page_set_counter(page, 1, "FILES INDEXED", "—", NULL);
        settings_page_set_counter(page, 2, "DOMAIN ENTRIES", "—", NULL);
        settings_page_set_counter(page, 3, "WATCHES", "—", NULL);
        if (self->warn_banner)
            gtk_widget_set_visible(self->warn_banner, FALSE);
        toggle_card_set_subtitle(
            self->toggle_daemon,
            self->draft_enabled
                ? "Daemon offline (starts via systemctl --user start kajo-indexd)"
                : "File indexer disabled in search.toml");
    }

    settings_page_set_nav_badge(page, "search",
                                (st && st->online) ? "LIVE" : (self->draft_enabled ? "IDX" : "OFF"),
                                (st && st->online) ? "success" : NULL);
}

static gboolean
search_page_is_dirty(const SettingsPageSearch *self)
{
    if (self->draft_enabled != self->saved_enabled) return TRUE;
    if (self->draft_sid_stil != self->saved_sid_stil) return TRUE;
    if (self->draft_max_watches != self->saved_max_watches) return TRUE;
    if (!str_arrays_equal(self->draft_roots, self->saved_roots)) return TRUE;
    if (!str_arrays_equal(self->draft_excludes, self->saved_excludes)) return TRUE;
    return FALSE;
}

static void
on_remove_root_clicked(GtkButton *btn, gpointer user_data)
{
    SettingsPageSearch *self = user_data;
    const char *val = g_object_get_data(G_OBJECT(btn), "root-val");
    if (!val || !self->draft_roots)
        return;
    for (guint i = 0; i < self->draft_roots->len; i++) {
        if (g_strcmp0(g_ptr_array_index(self->draft_roots, i), val) == 0) {
            g_ptr_array_remove_index(self->draft_roots, i);
            break;
        }
    }
    refresh_lists_and_dirty(self);
}

static void
on_remove_exclude_clicked(GtkButton *btn, gpointer user_data)
{
    SettingsPageSearch *self = user_data;
    const char *val = g_object_get_data(G_OBJECT(btn), "exclude-val");
    if (!val || !self->draft_excludes)
        return;
    for (guint i = 0; i < self->draft_excludes->len; i++) {
        if (g_strcmp0(g_ptr_array_index(self->draft_excludes, i), val) == 0) {
            g_ptr_array_remove_index(self->draft_excludes, i);
            break;
        }
    }
    refresh_lists_and_dirty(self);
}

static void
refresh_lists_and_dirty(SettingsPageSearch *self)
{
    clear_listbox(self->roots_list);
    if (!self->draft_roots || self->draft_roots->len == 0) {
        gtk_list_box_append(GTK_LIST_BOX(self->roots_list),
                            create_empty_state_label("No user folders configured. Click + ADD FOLDER."));
    } else {
        for (guint i = 0; i < self->draft_roots->len; i++) {
            const char *path = g_ptr_array_index(self->draft_roots, i);
            GtkWidget *rem = create_action_button("✕", "root-val", path,
                                                  G_CALLBACK(on_remove_root_clicked), self);
            gtk_widget_add_css_class(rem, "kajo-btn-danger");
            GtkWidget *row = create_simple_item_row(
                "folder-symbolic", path, "User-watched folder (inotify)", rem);
            gtk_list_box_append(GTK_LIST_BOX(self->roots_list), row);
        }
    }

    clear_listbox(self->excludes_list);
    if (!self->draft_excludes || self->draft_excludes->len == 0) {
        gtk_list_box_append(GTK_LIST_BOX(self->excludes_list),
                            create_empty_state_label("Built-in exclusions active (.git, builddir, node_modules, .cache)."));
    } else {
        for (guint i = 0; i < self->draft_excludes->len; i++) {
            const char *pat = g_ptr_array_index(self->draft_excludes, i);
            GtkWidget *rem = create_action_button("✕", "exclude-val", pat,
                                                  G_CALLBACK(on_remove_exclude_clicked), self);
            gtk_widget_add_css_class(rem, "kajo-btn-danger");
            GtkWidget *row = create_simple_item_row(
                "action-unavailable-symbolic", pat, "Excluded glob / directory", rem);
            gtk_list_box_append(GTK_LIST_BOX(self->excludes_list), row);
        }
    }

    /* Read-only app-registered roots (e.g. KAJO-MOD) reported by kajo-indexd */
    clear_listbox(self->app_roots_list);
    guint app_count = 0;
    if (self->last_status && self->last_status->roots) {
        for (guint i = 0; i < self->last_status->roots->len; i++) {
            const KajoIndexRootInfo *ri = g_ptr_array_index(self->last_status->roots, i);
            if (!ri->source || g_strcmp0(ri->source, "user") == 0)
                continue;
            g_autofree char *src_up = g_ascii_strup(ri->source, -1);
            GtkWidget *badge = gtk_label_new(src_up);
            gtk_widget_add_css_class(badge, "kajo-badge");
            gtk_widget_add_css_class(badge, "accent");
            gtk_widget_set_valign(badge, GTK_ALIGN_CENTER);
            GtkWidget *row = create_simple_item_row(
                "audio-x-generic-symbolic", ri->path, "Registered by Kajo application domain", badge);
            gtk_list_box_append(GTK_LIST_BOX(self->app_roots_list), row);
            app_count++;
        }
    }
    if (self->app_roots_box)
        gtk_widget_set_visible(self->app_roots_box, app_count > 0);

    update_telemetry(self);
    settings_page_set_dirty(GTK_WIDGET(self), search_page_is_dirty(self));
}

/* Async Status Poll Thread */
static void
status_task_thread(GTask *task, gpointer src G_GNUC_UNUSED, gpointer task_data G_GNUC_UNUSED,
                   GCancellable *cancel G_GNUC_UNUSED)
{
    KajoIndexStatus *st = kajo_index_client_get_status(NULL);
    g_task_return_pointer(task, st, (GDestroyNotify)kajo_index_status_free);
}

static void
search_weak_ref_free(gpointer p)
{
    GWeakRef *wr = (GWeakRef *)p;
    if (!wr) return;
    g_weak_ref_clear(wr);
    g_free(wr);
}

static gboolean
on_scan_poll_timeout(gpointer user_data)
{
    GWeakRef *wr = (GWeakRef *)user_data;
    g_autoptr(SettingsPageSearch) self = wr ? g_weak_ref_get(wr) : NULL;
    if (!self)
        return G_SOURCE_REMOVE;
    self->scan_poll_id = 0;
    if (gtk_widget_get_mapped(GTK_WIDGET(self)))
        refresh_live_status_async(self);
    return G_SOURCE_REMOVE;
}

static void
on_status_task_done(GObject *src G_GNUC_UNUSED, GAsyncResult *res, gpointer user_data)
{
    GWeakRef *wr = user_data;
    g_autoptr(GError) err = NULL;
    KajoIndexStatus *st = g_task_propagate_pointer(G_TASK(res), &err);
    g_autoptr(SettingsPageSearch) self = g_weak_ref_get(wr);
    search_weak_ref_free(wr);

    if (!self || g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        g_clear_pointer(&st, kajo_index_status_free);
        return;
    }

    g_clear_pointer(&self->last_status, kajo_index_status_free);
    self->last_status = st;
    refresh_lists_and_dirty(self);

    if (st && st->online && st->scanning && gtk_widget_get_mapped(GTK_WIDGET(self))) {
        if (self->scan_poll_id == 0) {
            GWeakRef *pwr = g_new0(GWeakRef, 1);
            g_weak_ref_init(pwr, self);
            self->scan_poll_id = g_timeout_add_full(
                G_PRIORITY_DEFAULT, 2000, on_scan_poll_timeout, pwr, search_weak_ref_free);
        }
    } else {
        g_clear_handle_id(&self->scan_poll_id, g_source_remove);
    }
}

static void
refresh_live_status_async(SettingsPageSearch *self)
{
    if (self->status_cancel) {
        g_cancellable_cancel(self->status_cancel);
        g_clear_object(&self->status_cancel);
    }
    self->status_cancel = g_cancellable_new();
    GWeakRef *wr = g_new0(GWeakRef, 1);
    g_weak_ref_init(wr, self);
    g_autoptr(GTask) task = g_task_new(NULL, self->status_cancel, on_status_task_done, wr);
    g_task_run_in_thread(task, status_task_thread);
}

/* Async Reindex Thread */
static void
reindex_task_thread(GTask *task, gpointer src G_GNUC_UNUSED, gpointer task_data G_GNUC_UNUSED,
                    GCancellable *cancel G_GNUC_UNUSED)
{
    GError *err = NULL;
    gboolean ok = kajo_index_client_trigger_reindex(NULL, &err);
    if (!ok) {
        if (err)
            g_task_return_error(task, err);
        else
            g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_FAILED, "Reindex failed");
        return;
    }
    g_task_return_boolean(task, TRUE);
}

static void
on_reindex_done(GObject *src G_GNUC_UNUSED, GAsyncResult *res, gpointer user_data)
{
    GWeakRef *wr = user_data;
    g_autoptr(GError) err = NULL;
    gboolean ok = g_task_propagate_boolean(G_TASK(res), &err);
    g_autoptr(SettingsPageSearch) self = g_weak_ref_get(wr);
    g_weak_ref_clear(wr);
    g_free(wr);

    if (!self || g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        return;

    if (self->btn_reindex)
        gtk_widget_set_sensitive(self->btn_reindex, TRUE);

    if (!ok) {
        settings_page_set_live_status(GTK_WIDGET(self), "REINDEX FAILED",
                                      err ? err->message : "kajo-indexd unavailable");
    } else {
        settings_page_set_live_status(GTK_WIDGET(self), "REINDEXED",
                                      "kajo-indexd reconciled all roots cleanly");
        refresh_live_status_async(self);
    }
}

static void
on_reindex_clicked(GtkButton *btn, gpointer user_data)
{
    SettingsPageSearch *self = user_data;
    gtk_widget_set_sensitive(GTK_WIDGET(btn), FALSE);
    settings_page_set_live_status(GTK_WIDGET(self), "INDEXING...",
                                  "Reconciling watched directories...");
    if (self->action_cancel) {
        g_cancellable_cancel(self->action_cancel);
        g_clear_object(&self->action_cancel);
    }
    self->action_cancel = g_cancellable_new();
    GWeakRef *wr = g_new0(GWeakRef, 1);
    g_weak_ref_init(wr, self);
    g_autoptr(GTask) task = g_task_new(NULL, self->action_cancel, on_reindex_done, wr);
    g_task_run_in_thread(task, reindex_task_thread);
}

static void
on_daemon_toggled(GtkToggleButton *tb, gpointer user_data)
{
    SettingsPageSearch *self = user_data;
    if (self->syncing_ui)
        return;
    self->draft_enabled = gtk_toggle_button_get_active(tb);
    refresh_lists_and_dirty(self);
}

static void
on_sid_stil_toggled(GObject *obj, GParamSpec *pspec G_GNUC_UNUSED, gpointer user_data)
{
    SettingsPageSearch *self = user_data;
    if (self->syncing_ui)
        return;
    self->draft_sid_stil = gtk_switch_get_active(GTK_SWITCH(obj));
    refresh_lists_and_dirty(self);
}

static void
on_add_exclude_activate(GtkEntry *entry, gpointer user_data)
{
    SettingsPageSearch *self = user_data;
    const char *raw = gtk_editable_get_text(GTK_EDITABLE(entry));
    g_autofree char *pat = g_strstrip(g_strdup(raw ? raw : ""));
    if (!pat[0])
        return;
    if (!str_array_has(self->draft_excludes, pat))
        g_ptr_array_add(self->draft_excludes, g_steal_pointer(&pat));
    gtk_editable_set_text(GTK_EDITABLE(entry), "");
    refresh_lists_and_dirty(self);
}

static void
on_add_folder_selected(GObject *source, GAsyncResult *res, gpointer user_data)
{
    GWeakRef *wr = user_data;
    g_autoptr(GError) err = NULL;
    g_autoptr(GFile) folder = gtk_file_dialog_select_folder_finish(GTK_FILE_DIALOG(source), res, &err);
    g_autoptr(SettingsPageSearch) self = g_weak_ref_get(wr);
    g_weak_ref_clear(wr);
    g_free(wr);

    if (!self || !folder || g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        return;

    g_autofree char *path = g_file_get_path(folder);
    if (path && *path && !str_array_has(self->draft_roots, path)) {
        g_ptr_array_add(self->draft_roots, g_steal_pointer(&path));
        refresh_lists_and_dirty(self);
    }
}

static void
on_add_folder_clicked(GtkButton *btn, gpointer user_data)
{
    SettingsPageSearch *self = user_data;
    if (self->dlg_cancel) {
        g_cancellable_cancel(self->dlg_cancel);
        g_clear_object(&self->dlg_cancel);
    }
    self->dlg_cancel = g_cancellable_new();

    g_autoptr(GtkFileDialog) dlg = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dlg, "Add Indexed Folder");
    gtk_file_dialog_set_modal(dlg, TRUE);

    GtkRoot *root = gtk_widget_get_root(GTK_WIDGET(btn));
    GtkWindow *win = (root && GTK_IS_WINDOW(root)) ? GTK_WINDOW(root) : NULL;

    GWeakRef *wr = g_new0(GWeakRef, 1);
    g_weak_ref_init(wr, self);
    gtk_file_dialog_select_folder(dlg, win, self->dlg_cancel, on_add_folder_selected, wr);
}

typedef struct {
    gboolean   enabled;
    gboolean   sid_stil;
    gint       max_watches;
    GPtrArray *roots;
    GPtrArray *excludes;
} SaveSearchCtx;

static void
mutate_save_search(KajoSearchCfg *cfg, gpointer user_data)
{
    SaveSearchCtx *ctx = user_data;
    cfg->enabled        = ctx->enabled;
    cfg->index_sid_stil = ctx->sid_stil;
    cfg->max_watches    = ctx->max_watches;
    g_clear_pointer(&cfg->roots, g_ptr_array_unref);
    g_clear_pointer(&cfg->exclude_patterns, g_ptr_array_unref);
    cfg->roots            = copy_str_array(ctx->roots);
    cfg->exclude_patterns = copy_str_array(ctx->excludes);
}

static void
on_systemctl_finished(GObject *src, GAsyncResult *res, gpointer user_data)
{
    GWeakRef *wr = user_data;
    g_subprocess_wait_finish(G_SUBPROCESS(src), res, NULL);
    g_autoptr(SettingsPageSearch) self = g_weak_ref_get(wr);
    g_weak_ref_clear(wr);
    g_free(wr);
    if (self)
        refresh_live_status_async(self);
}

static void
on_reload_after_save_done(GObject *src G_GNUC_UNUSED, GAsyncResult *res, gpointer user_data)
{
    GWeakRef *wr = user_data;
    g_task_propagate_boolean(G_TASK(res), NULL);
    g_autoptr(SettingsPageSearch) self = g_weak_ref_get(wr);
    g_weak_ref_clear(wr);
    g_free(wr);
    if (self)
        refresh_live_status_async(self);
}

static void
reload_daemon_thread(GTask *task, gpointer src G_GNUC_UNUSED, gpointer td G_GNUC_UNUSED,
                     GCancellable *c G_GNUC_UNUSED)
{
    kajo_index_client_reload_config(NULL);
    g_task_return_boolean(task, TRUE);
}

static void
action_save_search(gpointer user_data)
{
    SettingsPageSearch *self = user_data;
    if (!self || self->syncing_ui)
        return;

    SaveSearchCtx ctx = {
        .enabled     = self->draft_enabled,
        .sid_stil    = self->draft_sid_stil,
        .max_watches = self->draft_max_watches,
        .roots       = self->draft_roots,
        .excludes    = self->draft_excludes,
    };

    g_autoptr(GError) err = NULL;
    if (!kajo_config_store_update_search(NULL, mutate_save_search, &ctx, &err)) {
        settings_page_set_dirty(GTK_WIDGET(self), TRUE);
        settings_page_set_live_status(GTK_WIDGET(self), "SAVE FAILED",
                                      err ? err->message : "Failed to save search.toml");
        return;
    }

    gboolean daemon_state_changed = (self->saved_enabled != self->draft_enabled);
    self->saved_enabled     = self->draft_enabled;
    self->saved_sid_stil    = self->draft_sid_stil;
    self->saved_max_watches = self->draft_max_watches;
    g_clear_pointer(&self->saved_roots, g_ptr_array_unref);
    g_clear_pointer(&self->saved_excludes, g_ptr_array_unref);
    self->saved_roots    = copy_str_array(self->draft_roots);
    self->saved_excludes = copy_str_array(self->draft_excludes);

    settings_page_set_dirty(GTK_WIDGET(self), FALSE);
    settings_page_set_live_status(GTK_WIDGET(self), "SAVED",
                                  "Updated search.toml • Applying to kajo-indexd");

    if (self->action_cancel) {
        g_cancellable_cancel(self->action_cancel);
        g_clear_object(&self->action_cancel);
    }
    self->action_cancel = g_cancellable_new();

    if (daemon_state_changed) {
        const char *argv[] = {
            "systemctl", "--user", self->saved_enabled ? "enable" : "disable",
            "--now", "kajo-indexd.service", NULL
        };
        g_autoptr(GSubprocess) proc = g_subprocess_newv(
            argv, G_SUBPROCESS_FLAGS_STDOUT_SILENCE | G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL);
        if (proc) {
            GWeakRef *wr = g_new0(GWeakRef, 1);
            g_weak_ref_init(wr, self);
            g_subprocess_wait_async(proc, self->action_cancel, on_systemctl_finished, wr);
        }
    } else if (self->saved_enabled) {
        GWeakRef *wr = g_new0(GWeakRef, 1);
        g_weak_ref_init(wr, self);
        g_autoptr(GTask) task = g_task_new(NULL, self->action_cancel, on_reload_after_save_done, wr);
        g_task_run_in_thread(task, reload_daemon_thread);
    } else {
        refresh_live_status_async(self);
    }
}

static void
action_revert_search(gpointer user_data)
{
    SettingsPageSearch *self = user_data;
    if (!self)
        return;

    self->syncing_ui = TRUE;
    self->draft_enabled     = self->saved_enabled;
    self->draft_sid_stil    = self->saved_sid_stil;
    self->draft_max_watches = self->saved_max_watches;
    g_clear_pointer(&self->draft_roots, g_ptr_array_unref);
    g_clear_pointer(&self->draft_excludes, g_ptr_array_unref);
    self->draft_roots    = copy_str_array(self->saved_roots);
    self->draft_excludes = copy_str_array(self->saved_excludes);

    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(self->toggle_daemon), self->draft_enabled);
    gtk_switch_set_active(GTK_SWITCH(self->sw_sid_stil), self->draft_sid_stil);
    self->syncing_ui = FALSE;

    refresh_lists_and_dirty(self);
}

static void
action_reset_search_defaults(gpointer user_data)
{
    SettingsPageSearch *self = user_data;
    if (!self)
        return;

    g_autoptr(KajoSearchCfg) def = kajo_search_cfg_new_default();
    self->syncing_ui = TRUE;
    self->draft_enabled     = def->enabled;
    self->draft_sid_stil    = def->index_sid_stil;
    self->draft_max_watches = def->max_watches;
    g_clear_pointer(&self->draft_roots, g_ptr_array_unref);
    g_clear_pointer(&self->draft_excludes, g_ptr_array_unref);
    self->draft_roots    = copy_str_array(def->roots);
    self->draft_excludes = copy_str_array(def->exclude_patterns);

    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(self->toggle_daemon), self->draft_enabled);
    gtk_switch_set_active(GTK_SWITCH(self->sw_sid_stil), self->draft_sid_stil);
    self->syncing_ui = FALSE;

    refresh_lists_and_dirty(self);
}

static void
on_page_mapped(GtkWidget *w, gpointer ud G_GNUC_UNUSED)
{
    refresh_live_status_async((SettingsPageSearch *)w);
}

static void
on_page_unmapped(GtkWidget *w, gpointer ud G_GNUC_UNUSED)
{
    SettingsPageSearch *self = (SettingsPageSearch *)w;
    g_clear_handle_id(&self->scan_poll_id, g_source_remove);
    if (self->status_cancel) {
        g_cancellable_cancel(self->status_cancel);
        g_clear_object(&self->status_cancel);
    }
}

static void
settings_page_search_dispose(GObject *obj)
{
    SettingsPageSearch *self = (SettingsPageSearch *)obj;
    g_clear_handle_id(&self->scan_poll_id, g_source_remove);
    if (self->status_cancel) {
        g_cancellable_cancel(self->status_cancel);
        g_clear_object(&self->status_cancel);
    }
    if (self->action_cancel) {
        g_cancellable_cancel(self->action_cancel);
        g_clear_object(&self->action_cancel);
    }
    if (self->dlg_cancel) {
        g_cancellable_cancel(self->dlg_cancel);
        g_clear_object(&self->dlg_cancel);
    }
    G_OBJECT_CLASS(settings_page_search_parent_class)->dispose(obj);
}

static void
settings_page_search_finalize(GObject *obj)
{
    SettingsPageSearch *self = (SettingsPageSearch *)obj;
    g_clear_pointer(&self->draft_roots, g_ptr_array_unref);
    g_clear_pointer(&self->draft_excludes, g_ptr_array_unref);
    g_clear_pointer(&self->saved_roots, g_ptr_array_unref);
    g_clear_pointer(&self->saved_excludes, g_ptr_array_unref);
    g_clear_pointer(&self->last_status, kajo_index_status_free);
    G_OBJECT_CLASS(settings_page_search_parent_class)->finalize(obj);
}

static void
settings_page_search_class_init(SettingsPageSearchClass *klass)
{
    GObjectClass *oc = G_OBJECT_CLASS(klass);
    oc->dispose = settings_page_search_dispose;
    oc->finalize = settings_page_search_finalize;
}

static void
settings_page_search_init(SettingsPageSearch *self)
{
    gtk_orientable_set_orientation(GTK_ORIENTABLE(self), GTK_ORIENTATION_VERTICAL);
}

GtkWidget *
build_page_search(void)
{
    SettingsPageSearch *self = g_object_new(settings_page_search_get_type(), NULL);
    GtkWidget *root = GTK_WIDGET(self);
    gtk_widget_add_css_class(root, "settings-bento-canvas");
    gtk_widget_set_hexpand(root, TRUE);
    g_object_set_data(G_OBJECT(root), "is-bento-canvas", GINT_TO_POINTER(1));
    gtk_box_set_spacing(GTK_BOX(root), 10);

    g_autoptr(KajoSearchCfgRef) scfg = kajo_config_store_acquire_search(NULL);
    self->saved_enabled     = scfg ? scfg->enabled : TRUE;
    self->saved_sid_stil    = scfg ? scfg->index_sid_stil : FALSE;
    self->saved_max_watches = scfg ? scfg->max_watches : 131072;
    self->saved_roots       = copy_str_array(scfg ? scfg->roots : NULL);
    self->saved_excludes    = copy_str_array(scfg ? scfg->exclude_patterns : NULL);

    self->draft_enabled     = self->saved_enabled;
    self->draft_sid_stil    = self->saved_sid_stil;
    self->draft_max_watches = self->saved_max_watches;
    self->draft_roots       = copy_str_array(self->saved_roots);
    self->draft_excludes    = copy_str_array(self->saved_excludes);

    self->syncing_ui = TRUE;

    /* ─── Card 1: Index Daemon & Live Telemetry ─── */
    self->btn_reindex = gtk_button_new_with_label("↻ REBUILD INDEX");
    gtk_widget_add_css_class(self->btn_reindex, "kajo-tool-btn");
    gtk_widget_set_valign(self->btn_reindex, GTK_ALIGN_CENTER);
    g_signal_connect(self->btn_reindex, "clicked", G_CALLBACK(on_reindex_clicked), self);

    GtkWidget *card_daemon = create_section_card(
        SETTINGS_CARD_LEFT,
        "1. FILE INDEX DAEMON (KAJO-INDEXD)",
        "SQLITE WAL + FTS5",
        "accent",
        self->btn_reindex);

    self->toggle_daemon = create_toggle_card(
        "system-search-symbolic",
        "Enable Real-Time File Indexer (kajo-indexd)",
        "Real-time inotify filename & metadata index (~/.cache/kajo/index.db)",
        self->draft_enabled);
    g_signal_connect(self->toggle_daemon, "toggled", G_CALLBACK(on_daemon_toggled), self);
    gtk_box_append(GTK_BOX(card_daemon), self->toggle_daemon);

    self->warn_banner = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(self->warn_banner, "kajo-inline-banner");
    gtk_widget_add_css_class(self->warn_banner, "warn");
    gtk_widget_set_visible(self->warn_banner, FALSE);
    self->warn_label = gtk_label_new("");
    gtk_label_set_wrap(GTK_LABEL(self->warn_label), TRUE);
    gtk_label_set_xalign(GTK_LABEL(self->warn_label), 0.0f);
    gtk_box_append(GTK_BOX(self->warn_banner), self->warn_label);
    gtk_box_append(GTK_BOX(card_daemon), self->warn_banner);

    settings_bento_add_full(root, card_daemon);

    /* ─── Card 2 & 3 Pair: Watched Folders + Exclusions ─── */
    self->btn_add_root = gtk_button_new_with_label("+ ADD FOLDER");
    gtk_widget_add_css_class(self->btn_add_root, "kajo-tool-btn");
    gtk_widget_set_valign(self->btn_add_root, GTK_ALIGN_CENTER);
    g_signal_connect(self->btn_add_root, "clicked", G_CALLBACK(on_add_folder_clicked), self);

    GtkWidget *card_roots = create_section_card(
        SETTINGS_CARD_CENTER,
        "2. WATCHED FOLDERS (ROOTS)",
        "SCOPED INOTIFY",
        NULL,
        self->btn_add_root);

    self->roots_list = gtk_list_box_new();
    gtk_widget_add_css_class(self->roots_list, "boxed-list");
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(self->roots_list), GTK_SELECTION_NONE);
    gtk_box_append(GTK_BOX(card_roots), self->roots_list);

    self->app_roots_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_visible(self->app_roots_box, FALSE);
    GtkWidget *app_lbl = gtk_label_new("APP-REGISTERED DOMAIN ROOTS");
    gtk_widget_add_css_class(app_lbl, "kajo-find-tag");
    gtk_label_set_xalign(GTK_LABEL(app_lbl), 0.0f);
    self->app_roots_list = gtk_list_box_new();
    gtk_widget_add_css_class(self->app_roots_list, "boxed-list");
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(self->app_roots_list), GTK_SELECTION_NONE);
    gtk_box_append(GTK_BOX(self->app_roots_box), app_lbl);
    gtk_box_append(GTK_BOX(self->app_roots_box), self->app_roots_list);
    gtk_box_append(GTK_BOX(card_roots), self->app_roots_box);

    /* ─── Card 3: Exclusions & Retro Metadata ─── */
    GtkWidget *card_excl = create_section_card(
        SETTINGS_CARD_RIGHT,
        "3. EXCLUSIONS & DOMAIN METADATA OPTIONS",
        ".KAJOIGNORE SUPPORTED",
        NULL,
        NULL);

    self->sw_sid_stil = gtk_switch_new();
    gtk_switch_set_active(GTK_SWITCH(self->sw_sid_stil), self->draft_sid_stil);
    gtk_widget_set_valign(self->sw_sid_stil, GTK_ALIGN_CENTER);
    g_signal_connect(self->sw_sid_stil, "notify::active", G_CALLBACK(on_sid_stil_toggled), self);
    gtk_box_append(GTK_BOX(card_excl), create_boxed_row(
        "🎵",
        "Index HVSC STIL.txt Descriptions (SID)",
        "Include optional HVSC STIL liner notes in Kajo Mod & Launcher '/' search (off by default)",
        self->sw_sid_stil));

    GtkWidget *add_ex_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_valign(add_ex_row, GTK_ALIGN_CENTER);
    self->entry_add_exclude = gtk_entry_new();
    gtk_widget_add_css_class(self->entry_add_exclude, "kajo-entry");
    gtk_widget_set_hexpand(self->entry_add_exclude, TRUE);
    gtk_entry_set_placeholder_text(GTK_ENTRY(self->entry_add_exclude),
                                   "Add exclusion pattern (e.g. *.iso, dist) + Enter...");
    g_signal_connect(self->entry_add_exclude, "activate", G_CALLBACK(on_add_exclude_activate), self);
    gtk_box_append(GTK_BOX(add_ex_row), self->entry_add_exclude);
    gtk_box_append(GTK_BOX(card_excl), add_ex_row);

    self->excludes_list = gtk_list_box_new();
    gtk_widget_add_css_class(self->excludes_list, "boxed-list");
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(self->excludes_list), GTK_SELECTION_NONE);
    gtk_box_append(GTK_BOX(card_excl), self->excludes_list);

    GtkWidget *hint = gtk_label_new(
        "Per-folder '.kajoignore' files are also honored automatically without modifying global rules.");
    gtk_widget_add_css_class(hint, "row-subtitle");
    gtk_label_set_wrap(GTK_LABEL(hint), TRUE);
    gtk_label_set_xalign(GTK_LABEL(hint), 0.0f);
    gtk_box_append(GTK_BOX(card_excl), hint);

    settings_bento_add_pair(root, card_roots, card_excl);

    self->syncing_ui = FALSE;

    settings_page_bind_actions(root,
                               "↺ RESET DEFAULTS",
                               action_reset_search_defaults,
                               action_revert_search,
                               action_save_search,
                               self);
    g_signal_connect(root, "map",   G_CALLBACK(on_page_mapped),   NULL);
    g_signal_connect(root, "unmap", G_CALLBACK(on_page_unmapped), NULL);
    refresh_lists_and_dirty(self);

    return root;
}
