#include "files_window_private.h"
#include "files_diskimage.h"
#include "files_network.h"
#include "../config.h"
#include <glib/gstdio.h>
#include <errno.h>

G_DEFINE_TYPE(KajoFilesWindow, kajo_files_window, GTK_TYPE_APPLICATION_WINDOW)

static void
mutate_files_prefs(KajoFilesCfg *draft, gpointer user_data)
{
    KajoFilesWindow *self = (KajoFilesWindow *)user_data;
    draft->view_mode          = (KajoFilesViewMode)self->view_mode;
    draft->sort_field         = (KajoFilesSortField)self->sort_field;
    draft->sort_ascending     = self->sort_ascending;
    draft->sort_folders_first = self->sort_folders_first;
    draft->show_hidden        = self->show_hidden;
    draft->show_inspector     = self->inspector_visible;
}

void
files_window_save_prefs(KajoFilesWindow *self)
{
    if (!self) return;
    kajo_config_store_update_files(NULL, mutate_files_prefs, self, NULL);
}

static void
files_window_load_prefs(KajoFilesWindow *self)
{
    if (!self) return;
    g_autoptr(KajoFilesCfgRef) cfg = kajo_config_store_acquire_files(NULL);
    if (!cfg) return;

    self->view_mode          = (KajoFileViewMode)cfg->view_mode;
    self->sort_field         = (KajoFileSortField)cfg->sort_field;
    self->sort_ascending     = cfg->sort_ascending;
    self->sort_folders_first = cfg->sort_folders_first;
    self->show_hidden        = cfg->show_hidden;
    self->inspector_visible  = cfg->show_inspector;
}

/* ─── Status Bar & Capacity Helpers ─── */

void
files_window_set_status_message(KajoFilesWindow *self, const char *msg, gboolean is_error)
{
    if (!self || !self->status_left_label) return;
    gtk_label_set_text(GTK_LABEL(self->status_left_label), msg ? msg : "");
    if (is_error)
        gtk_widget_add_css_class(self->status_left_label, "files-status-error");
    else
        gtk_widget_remove_css_class(self->status_left_label, "files-status-error");
}

static gboolean
on_op_pulse_timeout(gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    if (!self || self->active_ops_count == 0 || !self->op_progress_bar) {
        if (self)
            self->op_pulse_timer_id = 0;
        return G_SOURCE_REMOVE;
    }
    gtk_progress_bar_pulse(GTK_PROGRESS_BAR(self->op_progress_bar));
    return G_SOURCE_CONTINUE;
}

static void
files_window_stop_op_pulse(KajoFilesWindow *self)
{
    if (!self) return;
    if (self->op_pulse_timer_id > 0) {
        g_source_remove(self->op_pulse_timer_id);
        self->op_pulse_timer_id = 0;
    }
}

static void
files_window_sync_status_bar_layout(KajoFilesWindow *self)
{
    if (!self) return;
    gboolean has_ops = (self->active_ops_count > 0);
    if (self->op_progress_bar)
        gtk_widget_set_visible(self->op_progress_bar, has_ops);
    if (self->op_progress_detail_label) {
        const char *detail = self->is_narrow ? self->op_detail_narrow : self->op_detail_wide;
        gboolean show_detail = has_ops && detail && detail[0] != '\0';
        if (show_detail)
            gtk_label_set_text(GTK_LABEL(self->op_progress_detail_label), detail);
        gtk_widget_set_visible(self->op_progress_detail_label, show_detail);
    }
    if (self->btn_cancel_op) {
        gtk_button_set_label(GTK_BUTTON(self->btn_cancel_op),
                             self->is_narrow ? "✕" : "✕ CANCEL");
        gtk_widget_set_visible(self->btn_cancel_op, has_ops);
    }
    if (self->fs_usage_bar)
        gtk_widget_set_visible(self->fs_usage_bar, self->has_fs_usage && self->col_tier >= KAJO_COL_L && !has_ops);
    if (self->status_right_label)
        gtk_widget_set_visible(self->status_right_label, !has_ops);
}

static void
files_window_apply_capacity_bar(KajoFilesWindow *self)
{
    if (!self || self->disposing || !self->status_right_label)
        return;

    gboolean is_network = files_window_is_virtual_network(self);
    gboolean is_archive = files_window_is_read_only_archive(self);
    gboolean is_recent  = files_window_is_virtual_recent(self);
    gboolean is_trash   = files_window_is_virtual_trash(self);

    if (self->fs_info_valid && self->fs_total_bytes > 0 &&
        !is_network && !is_archive && !is_recent && !is_trash) {
        g_autofree char *free_s = kajo_files_format_size(self->fs_free_bytes, FALSE);
        g_autofree char *tot_s = kajo_files_format_size(self->fs_total_bytes, FALSE);
        g_autofree char *right = g_strdup_printf("FREE: %s / %s", free_s, tot_s);
        gtk_label_set_text(GTK_LABEL(self->status_right_label), right);

        guint64 used_b = (self->fs_total_bytes > self->fs_free_bytes)
            ? (self->fs_total_bytes - self->fs_free_bytes) : 0;
        double frac = (double)used_b / (double)self->fs_total_bytes;
        if (self->fs_usage_bar)
            gtk_level_bar_set_value(GTK_LEVEL_BAR(self->fs_usage_bar), CLAMP(frac, 0.0, 1.0));
        self->has_fs_usage = TRUE;
        files_window_sync_status_bar_layout(self);
        return;
    }

    const char *lbl = "GVFS VIRTUAL FS";
    if (is_archive)      lbl = "READ-ONLY ARCHIVE";
    else if (is_network) lbl = "NETWORK DISCOVERY";
    else if (is_recent)  lbl = "RECENT FILES";
    else if (is_trash)   lbl = "TRASH";

    gtk_label_set_text(GTK_LABEL(self->status_right_label), lbl);
    self->has_fs_usage = FALSE;
    files_window_sync_status_bar_layout(self);
}

typedef struct {
    GWeakRef ref;
    guint64  gen;
} WindowGenCtx;

static void
on_fs_info_ready(GObject *source, GAsyncResult *res, gpointer user_data)
{
    WindowGenCtx *ctx = user_data;
    g_autoptr(KajoFilesWindow) self = g_weak_ref_get(&ctx->ref);
    guint64 gen = ctx->gen;
    g_weak_ref_clear(&ctx->ref);
    g_free(ctx);

    g_autoptr(GError) error = NULL;
    g_autoptr(GFileInfo) fs_info = g_file_query_filesystem_info_finish(G_FILE(source), res, &error);
    if (!self || self->disposing || gen != self->fs_info_gen)
        return;

    if (fs_info && g_file_info_has_attribute(fs_info, G_FILE_ATTRIBUTE_FILESYSTEM_SIZE)) {
        guint64 total_b = g_file_info_get_attribute_uint64(fs_info, G_FILE_ATTRIBUTE_FILESYSTEM_SIZE);
        guint64 free_b = g_file_info_get_attribute_uint64(fs_info, G_FILE_ATTRIBUTE_FILESYSTEM_FREE);
        if (total_b > 0) {
            self->fs_total_bytes = total_b;
            self->fs_free_bytes = free_b;
            self->fs_info_valid = TRUE;
            files_window_apply_capacity_bar(self);
            return;
        }
    }

    self->fs_info_valid = FALSE;
    self->fs_total_bytes = 0;
    self->fs_free_bytes = 0;
    files_window_apply_capacity_bar(self);
}

static void
files_window_refresh_fs_info_async(KajoFilesWindow *self)
{
    if (!self || self->disposing)
        return;

    if (self->fs_info_cancel) {
        g_cancellable_cancel(self->fs_info_cancel);
        g_clear_object(&self->fs_info_cancel);
    }
    guint64 gen = ++self->fs_info_gen;
    self->fs_info_valid = FALSE;
    self->fs_total_bytes = 0;
    self->fs_free_bytes = 0;

    gboolean is_virtual = !self->current_dir ||
                          files_window_is_read_only_archive(self) ||
                          files_window_is_virtual_network(self) ||
                          files_window_is_virtual_recent(self) ||
                          files_window_is_virtual_trash(self);
    if (is_virtual) {
        files_window_apply_capacity_bar(self);
        return;
    }

    self->fs_info_cancel = g_cancellable_new();
    WindowGenCtx *ctx = g_new0(WindowGenCtx, 1);
    g_weak_ref_init(&ctx->ref, self);
    ctx->gen = gen;
    g_file_query_filesystem_info_async(
        self->current_dir,
        G_FILE_ATTRIBUTE_FILESYSTEM_SIZE "," G_FILE_ATTRIBUTE_FILESYSTEM_FREE,
        G_PRIORITY_LOW,
        self->fs_info_cancel,
        on_fs_info_ready,
        ctx
    );
}

void
files_window_update_status_and_capacity_bar(KajoFilesWindow *self)
{
    if (!self || self->disposing) return;

    guint total_vis = self->visible_items ? self->visible_items->len : 0;
    guint dirs = 0, files = 0;
    gboolean is_network = files_window_is_virtual_network(self);

    for (guint i = 0; i < total_vis; i++) {
        KajoFileItem *it = g_ptr_array_index(self->visible_items, i);
        if (kajo_file_item_is_dir(it) || kajo_file_item_is_mountable(it))
            dirs++;
        else
            files++;
    }

    if (self->active_ops_count == 0) {
        g_autoptr(GPtrArray) sel_items = files_window_get_selected_items(self);
        if (sel_items && sel_items->len > 1) {
            guint64 sel_bytes = 0;
            for (guint i = 0; i < sel_items->len; i++) {
                KajoFileItem *it = g_ptr_array_index(sel_items, i);
                if (!kajo_file_item_is_dir(it) && !kajo_file_item_is_mountable(it))
                    sel_bytes += kajo_file_item_get_size(it);
            }
            g_autofree char *sel_sz = kajo_files_format_size(sel_bytes, FALSE);
            g_autofree char *left = g_strdup_printf(
                "%u ITEMS (%u FOLDERS, %u FILES)  |  SELECTED: %u ITEMS (%s)",
                total_vis, dirs, files,
                sel_items->len,
                sel_sz
            );
            files_window_set_status_message(self, left, FALSE);
        } else if (self->selected_item) {
            g_autofree char *sel_sz = kajo_file_item_format_subtitle(self->selected_item);
            g_autofree char *left = is_network
                ? g_strdup_printf(
                    "%u NETWORK LOCATION(S)  |  SELECTED: %s (%s)",
                    total_vis,
                    kajo_file_item_get_display_name(self->selected_item),
                    sel_sz)
                : g_strdup_printf(
                    "%u ITEMS (%u FOLDERS, %u FILES)  |  SELECTED: %s (%s)",
                    total_vis, dirs, files,
                    kajo_file_item_get_display_name(self->selected_item),
                    sel_sz);
            files_window_set_status_message(self, left, FALSE);
        } else {
            g_autofree char *left = is_network
                ? g_strdup_printf("%u NETWORK LOCATION(S)", total_vis)
                : g_strdup_printf("%u ITEMS (%u FOLDERS, %u FILES)", total_vis, dirs, files);
            files_window_set_status_message(self, left, FALSE);
        }
    }

    files_window_apply_capacity_bar(self);
}

void
files_window_begin_op(KajoFilesWindow *self, const char *status_msg)
{
    if (!self || self->disposing) return;
    self->active_ops_count++;
    g_clear_pointer(&self->op_detail_wide, g_free);
    g_clear_pointer(&self->op_detail_narrow, g_free);
    g_clear_pointer(&self->op_last_source_dir_uri, g_free);
    if (self->op_progress_bar) {
        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(self->op_progress_bar), 0.0);
        gtk_progress_bar_set_pulse_step(GTK_PROGRESS_BAR(self->op_progress_bar), 0.14);
        if (self->op_pulse_timer_id == 0)
            self->op_pulse_timer_id = g_timeout_add(120, on_op_pulse_timeout, self);
    }
    if (self->btn_cancel_op)
        gtk_widget_set_sensitive(self->btn_cancel_op, TRUE);
    files_window_sync_status_bar_layout(self);
    if (status_msg)
        files_window_set_status_message(self, status_msg, FALSE);
}

void
files_window_cancel_active_ops(KajoFilesWindow *self)
{
    if (!self) return;
    if (self->ops_cancel) {
        g_cancellable_cancel(self->ops_cancel);
        g_clear_object(&self->ops_cancel);
    }
    self->ops_cancel = g_cancellable_new();
    /* The counter is NOT reset: every cancelled operation still reports back (with
     * G_IO_ERROR_CANCELLED) and decrements it then, so a newly started operation can
     * never be miscounted by a late completion of a cancelled one. */
    if (self->btn_cancel_op)
        gtk_widget_set_sensitive(self->btn_cancel_op, FALSE);
    files_window_set_status_message(self, "Cancelling…", FALSE);
}

static void
on_btn_cancel_op_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    files_window_cancel_active_ops(KAJO_FILES_WINDOW(user_data));
}

/* File-operation callbacks run after a worker thread finishes, possibly after
 * the window was closed. They receive a heap GWeakRef (never a raw window
 * pointer) so a destroyed window is detected instead of dereferenced. */
gpointer
files_window_op_weak_new(KajoFilesWindow *self)
{
    GWeakRef *ref = g_new0(GWeakRef, 1);
    g_weak_ref_init(ref, self);
    return ref;
}

void
files_window_op_weak_free(gpointer data)
{
    GWeakRef *ref = data;
    if (!ref) return;
    g_weak_ref_clear(ref);
    g_free(ref);
}

static void
notify_open_windows_for_dir_uri(KajoFilesWindow *origin, const char *dir_uri)
{
    if (!origin || !dir_uri || dir_uri[0] == '\0')
        return;
    GtkApplication *app = gtk_window_get_application(GTK_WINDOW(origin));
    if (!app) {
        if (origin->current_dir) {
            g_autofree char *cur = g_file_get_uri(origin->current_dir);
            if (cur && g_strcmp0(cur, dir_uri) == 0)
                files_window_schedule_soft_reload(origin);
        }
        return;
    }

    for (GList *l = gtk_application_get_windows(app); l != NULL; l = l->next) {
        if (!KAJO_IS_FILES_WINDOW(l->data))
            continue;
        KajoFilesWindow *win = KAJO_FILES_WINDOW(l->data);
        if (!win->current_dir)
            continue;
        g_autofree char *win_uri = g_file_get_uri(win->current_dir);
        if (win_uri && g_strcmp0(win_uri, dir_uri) == 0)
            files_window_schedule_soft_reload(win);
    }
}

void
files_window_on_file_op_progress(const KajoFileOpProgress *progress, gpointer user_data)
{
    GWeakRef *ref = user_data;
    g_autoptr(KajoFilesWindow) self = ref ? g_weak_ref_get(ref) : NULL;
    if (!self || !progress || self->active_ops_count == 0)
        return;

    const char *verb = progress->is_move ? "MOVING" : "COPYING";
    const char *name = (progress->current_name && progress->current_name[0] != '\0')
        ? progress->current_name : "items";

    g_autofree char *left = (progress->item_total > 1)
        ? g_strdup_printf("%s %u/%u — %s", verb, progress->item_index, progress->item_total, name)
        : g_strdup_printf("%s %s", verb, name);
    files_window_set_status_message(self, left, FALSE);

    g_clear_pointer(&self->op_detail_wide, g_free);
    g_clear_pointer(&self->op_detail_narrow, g_free);

    if (progress->bytes_total > 0) {
        double frac = CLAMP((double)progress->bytes_done / (double)progress->bytes_total, 0.0, 1.0);
        guint pct = (guint)lround(frac * 100.0);
        g_autofree char *done_s = kajo_files_format_size(progress->bytes_done, FALSE);
        g_autofree char *tot_s  = kajo_files_format_size(progress->bytes_total, FALSE);
        self->op_detail_wide   = g_strdup_printf("%s / %s • %u%%", done_s, tot_s, pct);
        self->op_detail_narrow = g_strdup_printf("%u%%", pct);

        files_window_stop_op_pulse(self);
        if (self->op_progress_bar)
            gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(self->op_progress_bar), frac);
    } else if (progress->item_total > 0) {
        guint done_items = progress->item_finished
            ? progress->item_index
            : (progress->item_index > 0 ? progress->item_index - 1 : 0);
        double frac = CLAMP((double)done_items / (double)progress->item_total, 0.0, 1.0);
        guint pct = (guint)lround(frac * 100.0);
        if (progress->bytes_done > 0) {
            g_autofree char *done_s = kajo_files_format_size(progress->bytes_done, FALSE);
            self->op_detail_wide   = g_strdup_printf("%s • %u/%u", done_s, progress->item_index, progress->item_total);
            self->op_detail_narrow = g_strdup_printf("%u/%u", progress->item_index, progress->item_total);
        } else if (progress->item_total > 1) {
            self->op_detail_wide   = g_strdup_printf("%u / %u (%u%%)", done_items, progress->item_total, pct);
            self->op_detail_narrow = g_strdup_printf("%u%%", pct);
        }

        if (progress->item_total > 1) {
            files_window_stop_op_pulse(self);
            if (self->op_progress_bar)
                gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(self->op_progress_bar), frac);
        }
    }

    files_window_sync_status_bar_layout(self);

    /* Refresh both source and destination windows live as each top-level item finishes */
    if (progress->is_move && progress->source_dir_uri &&
        g_strcmp0(self->op_last_source_dir_uri, progress->source_dir_uri) != 0) {
        g_free(self->op_last_source_dir_uri);
        self->op_last_source_dir_uri = g_strdup(progress->source_dir_uri);
    }
    if (progress->item_finished) {
        if (progress->dest_dir_uri)
            notify_open_windows_for_dir_uri(self, progress->dest_dir_uri);
        if (progress->is_move && progress->source_dir_uri &&
            g_strcmp0(progress->source_dir_uri, progress->dest_dir_uri) != 0) {
            notify_open_windows_for_dir_uri(self, progress->source_dir_uri);
        }
    }
}

void
files_window_on_file_op_completed(gboolean success, const char *message, GError *error, gpointer user_data)
{
    GWeakRef *ref = user_data;
    KajoFilesWindow *self = g_weak_ref_get(ref);
    g_weak_ref_clear(ref);
    g_free(ref);
    if (!self) return;

    g_autofree char *last_src_dir = g_steal_pointer(&self->op_last_source_dir_uri);

    if (self->active_ops_count > 0)
        self->active_ops_count--;
    if (self->active_ops_count == 0) {
        files_window_stop_op_pulse(self);
        g_clear_pointer(&self->op_detail_wide, g_free);
        g_clear_pointer(&self->op_detail_narrow, g_free);
        if (self->op_progress_bar)
            gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(self->op_progress_bar), 0.0);
    }
    files_window_sync_status_bar_layout(self);

    if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        files_window_set_status_message(
            self, "Operation cancelled - items already processed stay changed", FALSE);
        files_window_reload_directory(self);
        if (last_src_dir)
            notify_open_windows_for_dir_uri(self, last_src_dir);
        if (self->sidebar)
            kajo_files_sidebar_refresh(self->sidebar);
        g_object_unref(self);
        return;
    }

    if (!success) {
        files_window_set_status_message(self, error ? error->message : "Operation failed", TRUE);
    } else if (message) {
        files_window_set_status_message(self, message, FALSE);
    }

    files_window_reload_directory(self);
    if (last_src_dir)
        notify_open_windows_for_dir_uri(self, last_src_dir);
    if (self->sidebar)
        kajo_files_sidebar_refresh(self->sidebar);
    g_object_unref(self);
}

/* ─── Contextual Banners (Connect Server / Trash / Inline Prompts) ─── */

static void
on_connect_submit_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    g_autofree char *uri = g_strdup(gtk_editable_get_text(GTK_EDITABLE(self->connect_entry)));
    gtk_revealer_set_reveal_child(GTK_REVEALER(self->connect_banner_revealer), FALSE);
    if (uri) {
        g_strstrip(uri);
        if (uri[0] != '\0')
            kajo_files_window_navigate_uri(self, uri);
    }
}

void
on_connect_cancel_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    gtk_revealer_set_reveal_child(GTK_REVEALER(self->connect_banner_revealer), FALSE);
}

static void
build_connect_banner(KajoFilesWindow *self)
{
    GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_add_css_class(card, "files-prompt-bar");
    gtk_widget_add_css_class(card, "files-context-banner");

    GtkWidget *lbl = gtk_label_new("CONNECT TO SERVER (smb://, sftp://, ftp://, davs://, mtp://, onedrive://)");
    gtk_widget_add_css_class(lbl, "heading");
    gtk_widget_set_halign(lbl, GTK_ALIGN_START);
    gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
    gtk_widget_set_hexpand(lbl, TRUE);
    gtk_label_set_wrap(GTK_LABEL(lbl), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(lbl), PANGO_WRAP_WORD_CHAR);
    gtk_box_append(GTK_BOX(card), lbl);

    self->connect_controls_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    self->connect_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(self->connect_entry), "smb://server.local/share or sftp://user@host/path");
    gtk_editable_set_width_chars(GTK_EDITABLE(self->connect_entry), 8);
    gtk_widget_set_hexpand(self->connect_entry, TRUE);
    g_signal_connect(self->connect_entry, "activate", G_CALLBACK(on_connect_submit_clicked), self);

    GtkWidget *actions_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_halign(actions_box, GTK_ALIGN_END);
    gtk_widget_set_valign(actions_box, GTK_ALIGN_CENTER);

    GtkWidget *btn_ok = gtk_button_new_with_label("CONNECT");
    gtk_widget_add_css_class(btn_ok, "kajo-btn-primary");
    g_signal_connect(btn_ok, "clicked", G_CALLBACK(on_connect_submit_clicked), self);

    GtkWidget *btn_cancel = gtk_button_new_with_label("CANCEL");
    gtk_widget_add_css_class(btn_cancel, "flat");
    g_signal_connect(btn_cancel, "clicked", G_CALLBACK(on_connect_cancel_clicked), self);

    gtk_box_append(GTK_BOX(actions_box), btn_ok);
    gtk_box_append(GTK_BOX(actions_box), btn_cancel);

    gtk_box_append(GTK_BOX(self->connect_controls_box), self->connect_entry);
    gtk_box_append(GTK_BOX(self->connect_controls_box), actions_box);
    gtk_box_append(GTK_BOX(card), self->connect_controls_box);

    gtk_revealer_set_child(GTK_REVEALER(self->connect_banner_revealer), card);
}

void
on_trash_restore_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    g_autoptr(GPtrArray) sel_items = files_window_get_selected_items(self);
    if (!sel_items || sel_items->len == 0) {
        files_window_set_status_message(self, "Select an item in Trash to restore", TRUE);
        return;
    }
    files_window_begin_op(self, "Restoring from Trash...");
    kajo_files_op_restore_from_trash_async(sel_items, self->ops_cancel, files_window_on_file_op_completed, files_window_op_weak_new(self));
}

static void
on_trash_empty_completed(gboolean success, const char *message, GError *error, gpointer user_data)
{
    GWeakRef *ref = user_data;
    KajoFilesWindow *self = g_weak_ref_get(ref);
    if (self) {
        self->emptying_trash = FALSE;
        if (self->trash_empty_btn) {
            gboolean has_items = (self->all_items && self->all_items->len > 0);
            gtk_widget_set_sensitive(self->trash_empty_btn, has_items);
        }
        g_object_unref(self);
    }
    files_window_on_file_op_completed(success, message, error, user_data);
}

static void
on_trash_empty_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    if (!self || self->emptying_trash)
        return;
    self->emptying_trash = TRUE;
    if (self->trash_empty_btn)
        gtk_widget_set_sensitive(self->trash_empty_btn, FALSE);
    files_window_begin_op(self, "Emptying Trash...");
    self->op_last_source_dir_uri = g_strdup("trash:///");
    kajo_files_op_empty_trash_async(self->ops_cancel, on_trash_empty_completed, files_window_op_weak_new(self));
}

static void
build_trash_banner(KajoFilesWindow *self)
{
    self->trash_banner_card = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_add_css_class(self->trash_banner_card, "files-trash-bar");
    gtk_widget_add_css_class(self->trash_banner_card, "files-context-banner");

    self->trash_summary_lbl = gtk_label_new("TRASH // RECYCLE BIN");
    gtk_widget_add_css_class(self->trash_summary_lbl, "heading");
    gtk_widget_set_hexpand(self->trash_summary_lbl, TRUE);
    gtk_widget_set_halign(self->trash_summary_lbl, GTK_ALIGN_FILL);
    gtk_label_set_xalign(GTK_LABEL(self->trash_summary_lbl), 0.0f);
    gtk_widget_set_valign(self->trash_summary_lbl, GTK_ALIGN_CENTER);
    gtk_label_set_ellipsize(GTK_LABEL(self->trash_summary_lbl), PANGO_ELLIPSIZE_END);

    GtkWidget *actions_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_halign(actions_box, GTK_ALIGN_END);
    gtk_widget_set_valign(actions_box, GTK_ALIGN_CENTER);

    GtkWidget *btn_restore = gtk_button_new_with_label("↺ RESTORE SELECTED");
    gtk_widget_add_css_class(btn_restore, "flat");
    gtk_widget_add_css_class(btn_restore, "kajo-tool-btn");
    g_signal_connect(btn_restore, "clicked", G_CALLBACK(on_trash_restore_clicked), self);

    self->trash_empty_btn = gtk_button_new_with_label("EMPTY TRASH");
    gtk_widget_add_css_class(self->trash_empty_btn, "flat");
    gtk_widget_add_css_class(self->trash_empty_btn, "kajo-btn-danger");
    g_signal_connect(self->trash_empty_btn, "clicked", G_CALLBACK(on_trash_empty_clicked), self);

    gtk_box_append(GTK_BOX(actions_box), btn_restore);
    gtk_box_append(GTK_BOX(actions_box), self->trash_empty_btn);

    gtk_box_append(GTK_BOX(self->trash_banner_card), self->trash_summary_lbl);
    gtk_box_append(GTK_BOX(self->trash_banner_card), actions_box);

    gtk_revealer_set_child(GTK_REVEALER(self->trash_banner_revealer), self->trash_banner_card);
}

gboolean
files_window_is_read_only_archive(const KajoFilesWindow *self)
{
    if (!self || !self->current_dir)
        return FALSE;
    g_autofree char *uri = g_file_get_uri(self->current_dir);
    return kajo_files_parse_archive_uri(uri, NULL, NULL);
}

gboolean
files_window_is_virtual_network(const KajoFilesWindow *self)
{
    if (!self || !self->current_dir)
        return FALSE;
    return g_file_has_uri_scheme(self->current_dir, "network");
}

gboolean
files_window_is_virtual_recent(const KajoFilesWindow *self)
{
    if (!self || !self->current_dir)
        return FALSE;
    return g_file_has_uri_scheme(self->current_dir, "recent");
}

gboolean
files_window_is_virtual_trash(const KajoFilesWindow *self)
{
    if (!self || !self->current_dir)
        return FALSE;
    return g_file_has_uri_scheme(self->current_dir, "trash");
}

gboolean
files_window_is_read_only_location(const KajoFilesWindow *self)
{
    return files_window_is_read_only_archive(self) ||
           files_window_is_virtual_network(self) ||
           files_window_is_virtual_recent(self) ||
           files_window_is_virtual_trash(self);
}

void
files_window_set_image_for_item(GtkImage *img, const KajoFileItem *item)
{
    if (!img || !item)
        return;
    GIcon *gicon = kajo_file_item_get_gicon(item);
    if (gicon)
        gtk_image_set_from_gicon(img, gicon);
    else
        gtk_image_set_from_icon_name(img, kajo_file_item_get_icon_name(item));
}

/* A nested archive was extracted into the preview cache; walk the recorded origins back to the
 * archive that really lives in the user's file system and return its parent folder. */
static GFile *
files_window_real_host_parent(KajoFilesWindow *self, const char *arch_path)
{
    g_autofree char *cur = g_strdup(arch_path);
    for (int depth = 0; depth < 16 && cur; depth++) {
        const char *origin_uri = self->nested_archive_origin
            ? g_hash_table_lookup(self->nested_archive_origin, cur) : NULL;
        if (!origin_uri)
            break;
        g_autofree char *outer_arch = NULL;
        if (!kajo_files_parse_archive_uri(origin_uri, &outer_arch, NULL))
            break;
        g_free(cur);
        cur = g_steal_pointer(&outer_arch);
    }
    g_autoptr(GFile) f = cur ? g_file_new_for_path(cur) : NULL;
    return f ? g_file_get_parent(f) : NULL;
}

static void
on_archive_extract_all_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    if (!self || !self->current_dir)
        return;

    g_autofree char *uri = g_file_get_uri(self->current_dir);
    g_autofree char *arch_path = NULL;
    if (!uri || !kajo_files_parse_archive_uri(uri, &arch_path, NULL))
        return;

    g_autoptr(GFile) arch_file = g_file_new_for_path(arch_path);
    g_autoptr(GFile) host_parent = files_window_real_host_parent(self, arch_path);
    if (!arch_file || !host_parent)
        return;

    files_window_begin_op(self, "Extracting archive...");
    kajo_files_op_extract_archive_async(
        arch_file,
        host_parent,
        self->ops_cancel,
        files_window_on_file_op_completed,
        files_window_op_weak_new(self)
    );
}

static void
on_archive_exit_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    if (!self || !self->current_dir)
        return;

    g_autofree char *uri = g_file_get_uri(self->current_dir);
    g_autofree char *arch_path = NULL;
    if (!uri || !kajo_files_parse_archive_uri(uri, &arch_path, NULL))
        return;

    /* Exit from a nested archive returns to the folder of the outer archive it was opened from. */
    const char *origin_uri = self->nested_archive_origin
        ? g_hash_table_lookup(self->nested_archive_origin, arch_path) : NULL;
    if (origin_uri) {
        g_autofree char *origin_copy = g_strdup(origin_uri);
        kajo_files_window_navigate_uri(self, origin_copy);
        return;
    }

    g_autoptr(GFile) arch_file = g_file_new_for_path(arch_path);
    g_autoptr(GFile) host_parent = arch_file ? g_file_get_parent(arch_file) : NULL;
    if (host_parent) {
        g_autofree char *parent_uri = g_file_get_uri(host_parent);
        if (parent_uri)
            kajo_files_window_navigate_uri(self, parent_uri);
    }
}

static void
build_archive_banner(KajoFilesWindow *self)
{
    self->archive_banner_card = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_add_css_class(self->archive_banner_card, "files-prompt-bar");
    gtk_widget_add_css_class(self->archive_banner_card, "files-context-banner");
    gtk_widget_set_valign(self->archive_banner_card, GTK_ALIGN_CENTER);

    self->archive_summary_lbl = gtk_label_new("ARCHIVE VIEW (READ-ONLY)");
    gtk_widget_add_css_class(self->archive_summary_lbl, "heading");
    gtk_widget_set_hexpand(self->archive_summary_lbl, TRUE);
    gtk_label_set_xalign(GTK_LABEL(self->archive_summary_lbl), 0.0f);
    gtk_widget_set_valign(self->archive_summary_lbl, GTK_ALIGN_CENTER);
    gtk_label_set_ellipsize(GTK_LABEL(self->archive_summary_lbl), PANGO_ELLIPSIZE_END);

    GtkWidget *actions_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_halign(actions_box, GTK_ALIGN_END);
    gtk_widget_set_valign(actions_box, GTK_ALIGN_CENTER);

    GtkWidget *btn_extract_all = gtk_button_new_with_label("EXTRACT ALL");
    gtk_widget_add_css_class(btn_extract_all, "kajo-btn-primary");
    gtk_widget_set_valign(btn_extract_all, GTK_ALIGN_CENTER);
    g_signal_connect(btn_extract_all, "clicked", G_CALLBACK(on_archive_extract_all_clicked), self);

    GtkWidget *btn_exit = gtk_button_new_with_label("↩ EXIT");
    gtk_widget_add_css_class(btn_exit, "flat");
    gtk_widget_add_css_class(btn_exit, "kajo-tool-btn");
    gtk_widget_set_valign(btn_exit, GTK_ALIGN_CENTER);
    g_signal_connect(btn_exit, "clicked", G_CALLBACK(on_archive_exit_clicked), self);

    gtk_box_append(GTK_BOX(actions_box), btn_extract_all);
    gtk_box_append(GTK_BOX(actions_box), btn_exit);

    gtk_box_append(GTK_BOX(self->archive_banner_card), self->archive_summary_lbl);
    gtk_box_append(GTK_BOX(self->archive_banner_card), actions_box);

    gtk_revealer_set_child(GTK_REVEALER(self->archive_banner_revealer), self->archive_banner_card);
}

static void
on_prompt_submit_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    InlinePromptKind kind = self->active_prompt;
    self->active_prompt = PROMPT_NONE;
    gtk_revealer_set_reveal_child(GTK_REVEALER(self->prompt_banner_revealer), FALSE);

    const char *text = gtk_editable_get_text(GTK_EDITABLE(self->prompt_entry));

    if (kind == PROMPT_MKDIR && self->current_dir) {
        files_window_begin_op(self, "Creating folder...");
        kajo_files_op_mkdir_async(self->current_dir, text, self->ops_cancel, files_window_on_file_op_completed, files_window_op_weak_new(self));
    } else if (kind == PROMPT_NEW_FILE && self->current_dir) {
        files_window_begin_op(self, "Creating file...");
        kajo_files_op_create_file_async(self->current_dir, text, self->ops_cancel, files_window_on_file_op_completed, files_window_op_weak_new(self));
    } else if (kind == PROMPT_RENAME && self->selected_item) {
        files_window_begin_op(self, "Renaming...");
        kajo_files_op_rename_async(kajo_file_item_get_file(self->selected_item), text, self->ops_cancel, files_window_on_file_op_completed, files_window_op_weak_new(self));
    } else if (kind == PROMPT_DELETE_PERM) {
        g_autoptr(GPtrArray) sel_items = files_window_get_selected_items(self);
        if (sel_items && sel_items->len > 0) {
            files_window_begin_op(self, "Deleting permanently...");
            kajo_files_op_delete_permanent_async(sel_items, self->ops_cancel, files_window_on_file_op_completed, files_window_op_weak_new(self));
        }
    } else if (kind == PROMPT_COMPRESS && self->current_dir) {
        g_autoptr(GPtrArray) sel_items = files_window_get_selected_items(self);
        if (sel_items && sel_items->len > 0) {
            files_window_begin_op(self, "Compressing to archive...");
            kajo_files_op_compress_async(sel_items, self->current_dir, text, self->ops_cancel, files_window_on_file_op_completed, files_window_op_weak_new(self));
        }
    }
}

void
on_prompt_cancel_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    self->active_prompt = PROMPT_NONE;
    gtk_revealer_set_reveal_child(GTK_REVEALER(self->prompt_banner_revealer), FALSE);
}

static void
build_prompt_banner(KajoFilesWindow *self)
{
    GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_add_css_class(card, "files-prompt-bar");
    gtk_widget_add_css_class(card, "files-context-banner");

    self->prompt_title_lbl = gtk_label_new("ACTION:");
    gtk_widget_add_css_class(self->prompt_title_lbl, "heading");
    gtk_widget_set_halign(self->prompt_title_lbl, GTK_ALIGN_START);
    gtk_label_set_xalign(GTK_LABEL(self->prompt_title_lbl), 0.0f);
    gtk_widget_set_hexpand(self->prompt_title_lbl, TRUE);
    gtk_label_set_wrap(GTK_LABEL(self->prompt_title_lbl), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(self->prompt_title_lbl), PANGO_WRAP_WORD_CHAR);

    self->prompt_controls_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);

    self->prompt_entry = gtk_entry_new();
    gtk_editable_set_width_chars(GTK_EDITABLE(self->prompt_entry), 8);
    gtk_widget_set_hexpand(self->prompt_entry, TRUE);
    g_signal_connect(self->prompt_entry, "activate", G_CALLBACK(on_prompt_submit_clicked), self);

    GtkWidget *actions_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_halign(actions_box, GTK_ALIGN_END);
    gtk_widget_set_valign(actions_box, GTK_ALIGN_CENTER);

    self->prompt_submit_btn = gtk_button_new_with_label("CONFIRM");
    gtk_widget_add_css_class(self->prompt_submit_btn, "kajo-btn-primary");
    g_signal_connect(self->prompt_submit_btn, "clicked", G_CALLBACK(on_prompt_submit_clicked), self);

    GtkWidget *btn_cancel = gtk_button_new_with_label("CANCEL");
    gtk_widget_add_css_class(btn_cancel, "flat");
    gtk_widget_add_css_class(btn_cancel, "kajo-tool-btn");
    g_signal_connect(btn_cancel, "clicked", G_CALLBACK(on_prompt_cancel_clicked), self);

    gtk_box_append(GTK_BOX(actions_box), self->prompt_submit_btn);
    gtk_box_append(GTK_BOX(actions_box), btn_cancel);

    gtk_box_append(GTK_BOX(self->prompt_controls_box), self->prompt_entry);
    gtk_box_append(GTK_BOX(self->prompt_controls_box), actions_box);

    gtk_box_append(GTK_BOX(card), self->prompt_title_lbl);
    gtk_box_append(GTK_BOX(card), self->prompt_controls_box);

    gtk_revealer_set_child(GTK_REVEALER(self->prompt_banner_revealer), card);
}

void
files_window_show_inline_prompt(KajoFilesWindow *self, InlinePromptKind kind)
{
    if (!self || self->disposing) return;
    gboolean is_archive = files_window_is_read_only_archive(self);
    gboolean is_network = files_window_is_virtual_network(self);
    gboolean is_recent  = files_window_is_virtual_recent(self);
    gboolean is_trash   = files_window_is_virtual_trash(self);
    if ((is_archive || is_network || is_recent) &&
        (kind == PROMPT_MKDIR || kind == PROMPT_NEW_FILE ||
         kind == PROMPT_RENAME || kind == PROMPT_DELETE_PERM ||
         kind == PROMPT_COMPRESS)) {
        files_window_set_status_message(
            self,
            is_archive ? "Archive view is read-only"
                       : (is_network ? "Network view is read-only" : "Recent Files view is read-only"),
            TRUE);
        return;
    }
    if (is_trash &&
        (kind == PROMPT_MKDIR || kind == PROMPT_NEW_FILE ||
         kind == PROMPT_RENAME || kind == PROMPT_COMPRESS)) {
        files_window_set_status_message(self, "Cannot create, rename, or compress items inside Trash", TRUE);
        return;
    }
    self->active_prompt = kind;

    if (kind == PROMPT_MKDIR) {
        gtk_label_set_text(GTK_LABEL(self->prompt_title_lbl), "NEW FOLDER NAME:");
        gtk_widget_set_visible(self->prompt_entry, TRUE);
        gtk_editable_set_text(GTK_EDITABLE(self->prompt_entry), "New Folder");
        gtk_button_set_label(GTK_BUTTON(self->prompt_submit_btn), "CREATE");
        gtk_revealer_set_reveal_child(GTK_REVEALER(self->prompt_banner_revealer), TRUE);
        gtk_widget_grab_focus(self->prompt_entry);
        gtk_editable_select_region(GTK_EDITABLE(self->prompt_entry), 0, -1);
    } else if (kind == PROMPT_NEW_FILE) {
        gtk_label_set_text(GTK_LABEL(self->prompt_title_lbl), "NEW FILE NAME:");
        gtk_widget_set_visible(self->prompt_entry, TRUE);
        gtk_editable_set_text(GTK_EDITABLE(self->prompt_entry), "untitled.txt");
        gtk_button_set_label(GTK_BUTTON(self->prompt_submit_btn), "CREATE");
        gtk_revealer_set_reveal_child(GTK_REVEALER(self->prompt_banner_revealer), TRUE);
        gtk_widget_grab_focus(self->prompt_entry);
        gtk_editable_select_region(GTK_EDITABLE(self->prompt_entry), 0, 8);
    } else if (kind == PROMPT_RENAME && self->selected_item) {
        g_autoptr(GPtrArray) sel_items = files_window_get_selected_items(self);
        if (sel_items && sel_items->len > 1) {
            self->active_prompt = PROMPT_NONE;
            files_window_set_status_message(self, "Select a single item to rename", TRUE);
            return;
        }
        gtk_label_set_text(GTK_LABEL(self->prompt_title_lbl), "RENAME TO:");
        gtk_widget_set_visible(self->prompt_entry, TRUE);
        gtk_editable_set_text(GTK_EDITABLE(self->prompt_entry), kajo_file_item_get_display_name(self->selected_item));
        gtk_button_set_label(GTK_BUTTON(self->prompt_submit_btn), "RENAME");
        gtk_revealer_set_reveal_child(GTK_REVEALER(self->prompt_banner_revealer), TRUE);
        gtk_widget_grab_focus(self->prompt_entry);
        gtk_editable_select_region(GTK_EDITABLE(self->prompt_entry), 0, -1);
    } else if (kind == PROMPT_DELETE_PERM) {
        g_autoptr(GPtrArray) sel_items = files_window_get_selected_items(self);
        if (!sel_items || sel_items->len == 0)
            return;
        g_autofree char *msg = NULL;
        if (sel_items->len > 1) {
            msg = g_strdup_printf(
                "PERMANENTLY DELETE %u SELECTED ITEMS? (CANNOT BE UNDONE)",
                sel_items->len
            );
        } else {
            KajoFileItem *first = g_ptr_array_index(sel_items, 0);
            msg = g_strdup_printf(
                "PERMANENTLY DELETE '%s'? (CANNOT BE UNDONE)",
                kajo_file_item_get_display_name(first)
            );
        }
        gtk_label_set_text(GTK_LABEL(self->prompt_title_lbl), msg);
        gtk_widget_set_visible(self->prompt_entry, FALSE);
        gtk_button_set_label(GTK_BUTTON(self->prompt_submit_btn), "DELETE PERMANENTLY");
        gtk_revealer_set_reveal_child(GTK_REVEALER(self->prompt_banner_revealer), TRUE);
    } else if (kind == PROMPT_COMPRESS) {
        g_autoptr(GPtrArray) sel_items = files_window_get_selected_items(self);
        if (!sel_items || sel_items->len == 0) {
            self->active_prompt = PROMPT_NONE;
            files_window_set_status_message(self, "Select one or more items to compress", TRUE);
            return;
        }

        g_autofree char *stem = NULL;
        if (sel_items->len == 1) {
            KajoFileItem *first = g_ptr_array_index(sel_items, 0);
            const char *nm = kajo_file_item_get_display_name(first);
            const char *dot = (!kajo_file_item_is_dir(first) && nm) ? strrchr(nm, '.') : NULL;
            if (dot && dot != nm)
                stem = g_strndup(nm, (gsize)(dot - nm));
            else if (nm && nm[0] != '\0')
                stem = g_strdup(nm);
        } else if (self->current_dir) {
            stem = g_file_get_basename(self->current_dir);
        }
        if (!stem || stem[0] == '\0' || g_strcmp0(stem, "/") == 0) {
            g_free(stem);
            stem = g_strdup("archive");
        }

        g_autofree char *default_arch = g_strdup_printf("%s.zip", stem);
        gtk_label_set_text(GTK_LABEL(self->prompt_title_lbl), "COMPRESS TO ARCHIVE (.zip, .tar.zst, .tar.gz, .tar.xz):");
        gtk_widget_set_visible(self->prompt_entry, TRUE);
        gtk_editable_set_text(GTK_EDITABLE(self->prompt_entry), default_arch);
        gtk_button_set_label(GTK_BUTTON(self->prompt_submit_btn), "COMPRESS");
        gtk_revealer_set_reveal_child(GTK_REVEALER(self->prompt_banner_revealer), TRUE);
        gtk_widget_grab_focus(self->prompt_entry);
        gtk_editable_select_region(GTK_EDITABLE(self->prompt_entry), 0, (int)g_utf8_strlen(stem, -1));
    }
}

/* ─── Item Activation, Disk Images & Archive Entry Open ─── */

typedef struct {
    GWeakRef ref;
    char    *image_path;
    gboolean fallback_to_archive;
} DiskImageCtx;

static void
on_disk_image_mounted(const char *mount_path, GError *error, gpointer user_data)
{
    DiskImageCtx *dctx = user_data;
    KajoFilesWindow *self = g_weak_ref_get(&dctx->ref);
    g_autofree char *image_path = g_steal_pointer(&dctx->image_path);
    gboolean fallback = dctx->fallback_to_archive;
    g_weak_ref_clear(&dctx->ref);
    g_free(dctx);
    if (!self)
        return;

    if (self->active_ops_count > 0)
        self->active_ops_count--;
    files_window_sync_status_bar_layout(self);

    if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        files_window_set_status_message(self, "Disk image mount cancelled", FALSE);
    } else if (mount_path) {
        g_autoptr(GFile) mount_dir = g_file_new_for_path(mount_path);
        g_autofree char *uri = g_file_get_uri(mount_dir);
        files_window_set_status_message(self, "Disk image mounted (eject it in the sidebar when done)", FALSE);
        if (self->sidebar)
            kajo_files_sidebar_refresh(self->sidebar);
        if (uri)
            kajo_files_window_navigate_uri(self, uri);
    } else {
        g_autofree char *arch_uri = fallback ? kajo_files_build_archive_uri(image_path, "") : NULL;
        if (arch_uri) {
            g_autofree char *msg = g_strdup_printf("Could not mount (%s) - browsing as archive instead",
                                                   error ? error->message : "unknown error");
            kajo_files_window_navigate_uri(self, arch_uri);
            files_window_set_status_message(self, msg, TRUE);
        } else {
            g_autofree char *msg = g_strdup_printf("Could not mount disk image: %s",
                                                   error ? error->message : "unknown error");
            files_window_set_status_message(self, msg, TRUE);
        }
    }
    g_object_unref(self);
}

void
files_window_open_disk_image(KajoFilesWindow *self, GFile *image, gboolean fallback_to_archive)
{
    g_autofree char *path = image ? g_file_get_path(image) : NULL;
    if (!self || !path)
        return;
    files_window_begin_op(self, "Mounting disk image...");
    DiskImageCtx *dctx = g_new0(DiskImageCtx, 1);
    g_weak_ref_init(&dctx->ref, self);
    dctx->image_path = g_steal_pointer(&path);
    dctx->fallback_to_archive = fallback_to_archive;
    kajo_files_diskimage_mount_async(image, self->ops_cancel, on_disk_image_mounted, dctx);
}

typedef struct {
    GWeakRef ref;
    char    *outer_dir_uri; /* archive:// folder the activated entry was listed in */
} ArchiveOpenCtx;

static void
on_archive_entry_open_ready(GFile *temp_file, GError *error, gpointer user_data)
{
    ArchiveOpenCtx *octx = user_data;
    KajoFilesWindow *self = g_weak_ref_get(&octx->ref);
    g_autofree char *outer_dir_uri = g_steal_pointer(&octx->outer_dir_uri);
    g_weak_ref_clear(&octx->ref);
    g_free(octx);
    if (!self)
        return;

    if (self->active_ops_count > 0)
        self->active_ops_count--;
    files_window_sync_status_bar_layout(self);

    if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        files_window_set_status_message(self, "Archive entry extraction cancelled", FALSE);
        g_object_unref(self);
        return;
    }

    if (!temp_file) {
        files_window_set_status_message(self, error ? error->message : "Failed to extract archive entry", TRUE);
        g_object_unref(self);
        return;
    }

    g_autofree char *temp_path = g_file_get_path(temp_file);
    g_autofree char *base = g_file_get_basename(temp_file);
    g_autofree char *guessed_ct = base ? g_content_type_guess(base, NULL, 0, NULL) : NULL;
    const char *ctype = (guessed_ct && guessed_ct[0] != '\0') ? guessed_ct : "application/octet-stream";

    if (temp_path && kajo_files_is_archive(ctype, base)) {
        g_autofree char *nested_arch_uri = kajo_files_build_archive_uri(temp_path, "");
        if (nested_arch_uri) {
            if (self->nested_archive_origin && outer_dir_uri)
                g_hash_table_insert(self->nested_archive_origin, g_strdup(temp_path), g_strdup(outer_dir_uri));
            kajo_files_window_navigate_uri(self, nested_arch_uri);
            g_object_unref(self);
            return;
        }
    }

    g_autoptr(KajoFileItem) temp_item = kajo_file_item_new_manual(
        temp_file,
        base ? base : "entry",
        base ? base : "entry",
        ctype,
        0, 0, 0644,
        FALSE, FALSE
    );
    kajo_files_open_item_default(temp_item, GTK_WINDOW(self));
    files_window_set_status_message(self, "Opened extracted archive entry", FALSE);
    g_object_unref(self);
}

void
files_window_activate_file_item(KajoFilesWindow *self, KajoFileItem *item)
{
    if (!self || !item) return;

    /* Check if we are in Trash — if so, Quick Look instead of navigating into trashed folder */
    if (self->current_dir) {
        g_autofree char *scheme = g_file_get_uri_scheme(self->current_dir);
        if (g_strcmp0(scheme, "trash") == 0) {
            kajo_quicklook_show(self->quicklook);
            return;
        }
    }

    const char *target_uri = kajo_file_item_get_target_uri(item);
    const char *item_uri = kajo_file_item_get_uri(item);
    if (kajo_file_item_is_dir(item) || kajo_file_item_is_mountable(item)) {
        const char *dest = target_uri ? target_uri : item_uri;
        kajo_files_window_navigate_uri(self, dest);
        return;
    }

    /* If activating a file entry inside archive://, extract on-demand to temp and open */
    if (item_uri && kajo_files_parse_archive_uri(item_uri, NULL, NULL)) {
        files_window_begin_op(self, "Extracting archive entry...");
        ArchiveOpenCtx *octx = g_new0(ArchiveOpenCtx, 1);
        g_weak_ref_init(&octx->ref, self);
        octx->outer_dir_uri = self->current_dir ? g_file_get_uri(self->current_dir) : NULL;
        kajo_files_op_extract_entry_to_temp_async(
            item_uri,
            self->ops_cancel,
            on_archive_entry_open_ready,
            octx
        );
        return;
    }

    /* If activating a supported archive file on a local/FUSE path, browse inside archive:// */
    GFile *file = kajo_file_item_get_file(item);
    g_autofree char *local_path = file ? g_file_get_path(file) : NULL;
    const char *ctype = kajo_file_item_get_content_type(item);
    const char *name = kajo_file_item_get_name(item);
    /* Open browses archives, ISOs included, as archive:// (no privileges needed). Disk images
     * libarchive cannot read (.img/.raw) are mounted; "Open With" offers mounting an ISO. */
    if (local_path && kajo_files_is_archive(ctype, name)) {
        g_autofree char *arch_uri = kajo_files_build_archive_uri(local_path, "");
        if (arch_uri) {
            kajo_files_window_navigate_uri(self, arch_uri);
            return;
        }
    }
    if (local_path && kajo_files_is_disk_image(ctype, name)) {
        files_window_open_disk_image(self, file, FALSE);
        return;
    }

    kajo_files_open_item_default(item, GTK_WINDOW(self));
}

static void
on_view_item_activated(GtkWidget *view G_GNUC_UNUSED,
                       guint position,
                       gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    if (!self || !self->visible_items || position >= self->visible_items->len)
        return;

    KajoFileItem *item = g_ptr_array_index(self->visible_items, position);
    if (item)
        files_window_activate_file_item(self, item);
}

/* ─── Directory Enumeration & Live GFileMonitor ─── */

static void files_window_start_enumeration(KajoFilesWindow *self, gboolean cancel_in_flight);

static gboolean
on_dir_monitor_debounce_timeout(gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    self->monitor_debounce_id = 0;
    if (self->monitor_change_debounce_id > 0) {
        g_source_remove(self->monitor_change_debounce_id);
        self->monitor_change_debounce_id = 0;
    }
    files_window_start_enumeration(self, FALSE);
    return G_SOURCE_REMOVE;
}

static gboolean
on_dir_monitor_change_timeout(gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    self->monitor_change_debounce_id = 0;
    files_window_start_enumeration(self, FALSE);
    return G_SOURCE_REMOVE;
}

void
files_window_schedule_soft_reload(KajoFilesWindow *self)
{
    if (!self || !self->current_dir)
        return;
    if (self->enum_in_flight && self->enum_target_dir &&
        g_file_equal(self->enum_target_dir, self->current_dir)) {
        /* Let the in-flight enumeration finish and render, then coalesce one follow-up. */
        self->reload_pending = TRUE;
        return;
    }
    if (self->monitor_debounce_id == 0) {
        self->monitor_debounce_id = g_timeout_add(250, on_dir_monitor_debounce_timeout, self);
    }
}

static void
on_dir_monitor_changed(GFileMonitor *monitor G_GNUC_UNUSED,
                       GFile *file G_GNUC_UNUSED,
                       GFile *other_file G_GNUC_UNUSED,
                       GFileMonitorEvent event_type,
                       gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    if (event_type == G_FILE_MONITOR_EVENT_CREATED ||
        event_type == G_FILE_MONITOR_EVENT_DELETED ||
        event_type == G_FILE_MONITOR_EVENT_RENAMED ||
        event_type == G_FILE_MONITOR_EVENT_MOVED_IN ||
        event_type == G_FILE_MONITOR_EVENT_MOVED_OUT ||
        event_type == G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT) {
        files_window_schedule_soft_reload(self);
    } else if (event_type == G_FILE_MONITOR_EVENT_CHANGED) {
        /* Update growing file sizes during large copies/moves without spamming reloads. */
        if (self->monitor_debounce_id == 0 && self->monitor_change_debounce_id == 0) {
            self->monitor_change_debounce_id = g_timeout_add(1000, on_dir_monitor_change_timeout, self);
        }
    }
}

static void
on_directory_enumerated(GPtrArray *items, GError *error, gpointer user_data)
{
    WindowGenCtx *ctx = user_data;
    g_autoptr(KajoFilesWindow) self = g_weak_ref_get(&ctx->ref);
    guint64 gen = ctx->gen;
    g_weak_ref_clear(&ctx->ref);
    g_free(ctx);
    if (!self || self->disposing || gen != self->enum_gen) {
        if (items)
            g_ptr_array_unref(items);
        return;
    }

    if (error) {
        if (items)
            g_ptr_array_unref(items);
        if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
            return;

        self->enum_in_flight = FALSE;
        g_clear_object(&self->enum_target_dir);

        if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_MOUNTED) && self->current_dir) {
            g_autofree char *cur_uri = g_file_get_uri(self->current_dir);
            if (cur_uri && g_strcmp0(self->last_mount_attempt_uri, cur_uri) != 0) {
                g_free(self->last_mount_attempt_uri);
                self->last_mount_attempt_uri = g_strdup(cur_uri);
                files_window_set_status_message(self, "Mounting remote / encrypted volume...", FALSE);
                kajo_files_sidebar_mount_uri(self->sidebar, self->current_dir);
                return;
            }
        }

        files_window_set_status_message(self, error->message, TRUE);
        gtk_label_set_text(GTK_LABEL(self->empty_label), error->message);
        gtk_stack_set_visible_child_name(self->view_stack, "empty");
        return;
    }

    self->enum_in_flight = FALSE;
    g_clear_object(&self->enum_target_dir);
    g_clear_pointer(&self->last_mount_attempt_uri, g_free);

    gboolean is_network = files_window_is_virtual_network(self);
    gtk_label_set_text(
        GTK_LABEL(self->empty_label),
        is_network
            ? "NO NETWORK SERVERS FOUND — USE '+ CONNECT TO SERVER' TO ADD SMB / SFTP / WEBDAV"
            : "DIRECTORY IS EMPTY"
    );

    if (self->all_items)
        g_ptr_array_unref(self->all_items);
    self->all_items = items ? items : g_ptr_array_new_with_free_func(g_object_unref);

    if (self->current_dir) {
        g_autofree char *scheme = g_file_get_uri_scheme(self->current_dir);
        g_autofree char *dir_uri = g_file_get_uri(self->current_dir);
        g_autofree char *arch_path = NULL;
        g_autofree char *inner_path = NULL;
        gboolean is_trash = (g_strcmp0(scheme, "trash") == 0);
        gboolean is_archive = (dir_uri && kajo_files_parse_archive_uri(dir_uri, &arch_path, &inner_path));

        if (dir_uri && kajo_files_network_is_remote_uri(dir_uri))
            kajo_files_network_record_server(dir_uri, NULL);

        gtk_revealer_set_reveal_child(GTK_REVEALER(self->trash_banner_revealer), is_trash);
        if (is_trash) {
            g_autofree char *t_lbl = g_strdup_printf("TRASH // %u ITEM(S)", self->all_items->len);
            gtk_label_set_text(GTK_LABEL(self->trash_summary_lbl), t_lbl);
            if (self->trash_empty_btn)
                gtk_widget_set_sensitive(self->trash_empty_btn, self->all_items->len > 0 && !self->emptying_trash);
        }

        gtk_revealer_set_reveal_child(GTK_REVEALER(self->archive_banner_revealer), is_archive);
        if (is_archive) {
            g_autofree char *arch_base = g_path_get_basename(arch_path);
            g_autofree char *a_lbl = (inner_path && inner_path[0] != '\0')
                ? g_strdup_printf("ARCHIVE VIEW (READ-ONLY) — %s / %s", arch_base ? arch_base : arch_path, inner_path)
                : g_strdup_printf("ARCHIVE VIEW (READ-ONLY) — %s", arch_base ? arch_base : arch_path);
            gtk_label_set_text(GTK_LABEL(self->archive_summary_lbl), a_lbl);
        }
    }

    files_window_rebuild_filtered_view(self);

    if (self->reload_pending) {
        self->reload_pending = FALSE;
        files_window_schedule_soft_reload(self);
    }
}

static void
files_window_ensure_dir_monitor(KajoFilesWindow *self, gboolean is_archive)
{
    if (is_archive || !self->current_dir) {
        if (self->dir_monitor) {
            g_file_monitor_cancel(self->dir_monitor);
            g_clear_object(&self->dir_monitor);
        }
        g_clear_object(&self->monitored_dir);
        return;
    }

    if (self->dir_monitor && self->monitored_dir &&
        g_file_equal(self->monitored_dir, self->current_dir)) {
        return; /* Keep existing monitor alive so events are not dropped across refreshes. */
    }

    if (self->dir_monitor) {
        g_file_monitor_cancel(self->dir_monitor);
        g_clear_object(&self->dir_monitor);
    }
    g_clear_object(&self->monitored_dir);

    self->dir_monitor = g_file_monitor_directory(
        self->current_dir,
        G_FILE_MONITOR_WATCH_MOVES,
        NULL,
        NULL
    );
    if (self->dir_monitor) {
        self->monitored_dir = g_object_ref(self->current_dir);
        g_signal_connect(self->dir_monitor, "changed", G_CALLBACK(on_dir_monitor_changed), self);
    }
}

static void
files_window_start_enumeration(KajoFilesWindow *self, gboolean cancel_in_flight)
{
    if (!self || !self->current_dir)
        return;

    if (!cancel_in_flight && self->enum_in_flight && self->enum_target_dir &&
        g_file_equal(self->enum_target_dir, self->current_dir)) {
        self->reload_pending = TRUE;
        return;
    }

    if (self->enum_cancel) {
        g_cancellable_cancel(self->enum_cancel);
        g_clear_object(&self->enum_cancel);
    }
    self->enum_cancel = g_cancellable_new();
    guint64 gen = ++self->enum_gen;
    self->enum_in_flight = TRUE;
    self->reload_pending = FALSE;
    g_set_object(&self->enum_target_dir, self->current_dir);

    gboolean is_archive = files_window_is_read_only_archive(self);
    gboolean is_network = files_window_is_virtual_network(self);
    gboolean read_only = files_window_is_read_only_location(self);
    files_window_ensure_dir_monitor(self, is_archive);
    files_window_refresh_fs_info_async(self);

    gtk_widget_set_sensitive(self->btn_new_folder, !read_only);
    gtk_widget_set_sensitive(self->btn_new_file, !read_only);
    gtk_widget_set_sensitive(self->btn_paste, !read_only && kajo_files_clipboard_has_files());
    if (is_network && self->active_ops_count == 0)
        files_window_set_status_message(self, "Scanning local network...", FALSE);

    WindowGenCtx *ctx = g_new0(WindowGenCtx, 1);
    g_weak_ref_init(&ctx->ref, self);
    ctx->gen = gen;
    kajo_files_enumerate_async(self->current_dir, self->enum_cancel, on_directory_enumerated, ctx);
}

void
files_window_reload_directory(KajoFilesWindow *self)
{
    if (!self || !self->current_dir)
        return;
    if (self->monitor_debounce_id > 0) {
        g_source_remove(self->monitor_debounce_id);
        self->monitor_debounce_id = 0;
    }
    if (self->monitor_change_debounce_id > 0) {
        g_source_remove(self->monitor_change_debounce_id);
        self->monitor_change_debounce_id = 0;
    }
    files_window_start_enumeration(self, TRUE);
}

void
kajo_files_window_navigate_uri(KajoFilesWindow *self, const char *uri_or_path)
{
    g_return_if_fail(KAJO_IS_FILES_WINDOW(self));

    g_autoptr(GFile) target = NULL;
    if (!uri_or_path || uri_or_path[0] == '\0') {
        target = g_file_new_for_path(g_get_home_dir());
    } else if (strstr(uri_or_path, "://") != NULL) {
        target = g_file_new_for_uri(uri_or_path);
    } else if (uri_or_path[0] == '~') {
        g_autofree char *expanded = g_build_filename(g_get_home_dir(), uri_or_path + 1, NULL);
        target = g_file_new_for_path(expanded);
    } else {
        target = g_file_new_for_commandline_arg(uri_or_path);
    }

    gboolean dir_changed = (!self->current_dir || !g_file_equal(self->current_dir, target));
    if (dir_changed) {
        g_clear_pointer(&self->last_mount_attempt_uri, g_free);
        self->autoselect_pending = TRUE; /* fresh folder: select the first entry once it loads */
        g_clear_object(&self->selected_item);
        if (self->selection_model) {
            self->suppress_selection_sync = TRUE;
            gtk_selection_model_unselect_all(GTK_SELECTION_MODEL(self->selection_model));
            self->suppress_selection_sync = FALSE;
        }
        files_window_reset_search_for_nav(self);
    }

    g_set_object(&self->current_dir, target);
    g_autofree char *canonical_uri = g_file_get_uri(target);

    if (!self->navigating_history && canonical_uri) {
        while ((int)self->history->len > self->history_pos + 1) {
            g_ptr_array_remove_index(self->history, self->history->len - 1);
        }
        g_ptr_array_add(self->history, g_strdup(canonical_uri));
        self->history_pos = (int)self->history->len - 1;
    }

    gtk_widget_set_sensitive(self->btn_back, self->history_pos > 0);
    gtk_widget_set_sensitive(self->btn_forward, self->history_pos + 1 < (int)self->history->len);

    g_autofree char *parent_uri = kajo_files_get_parent_uri(target);
    gtk_widget_set_sensitive(self->btn_up, parent_uri != NULL);

    gtk_stack_set_visible_child_name(self->location_stack, "breadcrumbs");
    files_window_rebuild_breadcrumbs(self);

    if (self->sidebar && canonical_uri)
        kajo_files_sidebar_sync_active_uri(self->sidebar, canonical_uri);

    files_window_reload_directory(self);
}

/* ─── Sidebar & QuickLook Delegate Callbacks ─── */

static void
on_sidebar_navigate(const char *uri, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    if (self->col_tier == KAJO_COL_S && self->sidebar_vbox) {
        gtk_widget_set_visible(self->sidebar_vbox, FALSE);
        self->sidebar_pane.auto_collapsed = TRUE;
        files_window_set_widget_active_class(self->btn_sidebar_toggle, FALSE);
    }
    kajo_files_window_navigate_uri(self, uri);
}

static void
on_sidebar_connect_server(gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    gboolean rev = gtk_revealer_get_reveal_child(GTK_REVEALER(self->connect_banner_revealer));
    gtk_revealer_set_reveal_child(GTK_REVEALER(self->connect_banner_revealer), !rev);
    if (!rev)
        gtk_widget_grab_focus(self->connect_entry);
}

static void
on_sidebar_status(const char *msg, gboolean is_error, gpointer user_data)
{
    files_window_set_status_message(KAJO_FILES_WINDOW(user_data), msg, is_error);
}

void
files_window_trash_selected_item(KajoFilesWindow *self)
{
    if (!self || self->disposing) return;
    if (files_window_is_read_only_archive(self) ||
        files_window_is_virtual_network(self) ||
        files_window_is_virtual_recent(self)) {
        files_window_set_status_message(self, "Cannot move items to Trash from this read-only location", TRUE);
        return;
    }

    g_autoptr(GPtrArray) sel_items = files_window_get_selected_items(self);
    if (!sel_items || sel_items->len == 0)
        return;

    if (self->current_dir) {
        g_autofree char *scheme = g_file_get_uri_scheme(self->current_dir);
        if (g_strcmp0(scheme, "trash") == 0) {
            files_window_show_inline_prompt(self, PROMPT_DELETE_PERM);
            return;
        }
    }

    files_window_begin_op(self, "Moving to Trash...");
    kajo_files_op_trash_async(sel_items, self->ops_cancel, files_window_on_file_op_completed, files_window_op_weak_new(self));
}

static void
on_quicklook_action(KajoQuickLookAction action, KajoFileItem *item, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    switch (action) {
    case KAJO_QL_ACTION_OPEN_DEFAULT:
        if (item) files_window_activate_file_item(self, item);
        break;
    case KAJO_QL_ACTION_OPEN_TERMINAL:
        if (self->current_dir) kajo_files_open_terminal_at(self->current_dir);
        break;
    case KAJO_QL_ACTION_RENAME:
        files_window_show_inline_prompt(self, PROMPT_RENAME);
        break;
    case KAJO_QL_ACTION_TRASH:
        files_window_trash_selected_item(self);
        break;
    case KAJO_QL_ACTION_TOGGLE_EXEC: {
        if (!item || kajo_file_item_is_dir(item))
            break;
        GFile *f = kajo_file_item_get_file(item);
        g_autofree char *local_path = f ? g_file_get_path(f) : NULL;
        guint32 new_mode = 0;
        g_autoptr(GError) err = NULL;
        if (kajo_files_toggle_executable(local_path, &new_mode, &err)) {
            g_autofree char *msg = g_strdup_printf(
                "Updated permissions on '%s' (%04o)",
                kajo_file_item_get_display_name(item),
                new_mode
            );
            files_window_set_status_message(self, msg, FALSE);
            files_window_reload_directory(self);
        } else {
            files_window_set_status_message(self, err ? err->message : "Failed to toggle executable bit", TRUE);
        }
        break;
    }
    case KAJO_QL_ACTION_PREV_ITEM: {
        int idx = files_window_get_selected_item_index(self);
        if (idx > 0) files_window_set_selected_item_by_index(self, idx - 1);
        break;
    }
    case KAJO_QL_ACTION_NEXT_ITEM: {
        int idx = files_window_get_selected_item_index(self);
        if (idx >= 0 && idx + 1 < (int)self->visible_items->len)
            files_window_set_selected_item_by_index(self, idx + 1);
        break;
    }
    }
}

/* ─── Canonical 4-Tier Responsive Adaptation & Overflow Menu ─── */

static void
on_files_responsive_tier(KajoColTier tier, int width G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    if (!self || self->disposing)
        return;

    self->col_tier = tier;
    gboolean is_s = (tier == KAJO_COL_S);
    gboolean is_m_or_s = (tier <= KAJO_COL_M);
    self->header_compact = is_m_or_s;
    self->is_narrow = is_s;

    /* 1. Header bar (P0/P1 stay on single row; P3 folds into overflow menu on S) */
    if (self->header_bar)
        gtk_box_set_spacing(GTK_BOX(self->header_bar), is_m_or_s ? 4 : 8);
    if (self->btn_reload)
        gtk_widget_set_visible(self->btn_reload, !is_s);
    if (self->view_seg_box)
        gtk_widget_set_visible(self->view_seg_box, !is_s);
    if (self->btn_inspector)
        gtk_widget_set_visible(self->btn_inspector, !is_m_or_s);
    if (self->btn_overflow)
        gtk_widget_set_visible(self->btn_overflow, is_s);

    /* 2. Action ribbon (P4 hides at M/S; P3 folds into overflow menu at S) */
    if (self->current_uri_badge)
        gtk_widget_set_visible(self->current_uri_badge, !is_m_or_s);
    if (self->btn_new_folder)
        gtk_button_set_label(GTK_BUTTON(self->btn_new_folder), is_m_or_s ? "+ FOLDER" : "+ NEW FOLDER");
    if (self->btn_new_file)
        gtk_widget_set_visible(self->btn_new_file, !is_s);
    if (self->btn_paste)
        gtk_widget_set_visible(self->btn_paste, !is_s);
    if (self->btn_hidden)
        gtk_widget_set_visible(self->btn_hidden, !is_s);
    if (self->btn_terminal)
        gtk_widget_set_visible(self->btn_terminal, !is_s);
    files_window_update_sort_button_label(self);

    /* 3. Collapsible search bar */
    if (self->search_bar_box) {
        gtk_orientable_set_orientation(
            GTK_ORIENTABLE(self->search_bar_box),
            is_s ? GTK_ORIENTATION_VERTICAL : GTK_ORIENTATION_HORIZONTAL
        );
    }
    if (self->btn_scope_folder)
        gtk_button_set_label(GTK_BUTTON(self->btn_scope_folder), is_s ? "FOLDER" : "THIS FOLDER");
    if (self->btn_scope_recursive)
        gtk_button_set_label(GTK_BUTTON(self->btn_scope_recursive), is_s ? "SUBS" : "SUBFOLDERS");

    /* 4. Inline banners */
    GtkOrientation banner_orient = is_m_or_s ? GTK_ORIENTATION_VERTICAL : GTK_ORIENTATION_HORIZONTAL;
    if (self->connect_controls_box)
        gtk_orientable_set_orientation(GTK_ORIENTABLE(self->connect_controls_box), banner_orient);
    if (self->prompt_controls_box)
        gtk_orientable_set_orientation(GTK_ORIENTABLE(self->prompt_controls_box), banner_orient);
    if (self->trash_banner_card) {
        gtk_orientable_set_orientation(GTK_ORIENTABLE(self->trash_banner_card), banner_orient);
        gtk_box_set_spacing(GTK_BOX(self->trash_banner_card), is_m_or_s ? 8 : 12);
    }
    if (self->archive_banner_card) {
        gtk_orientable_set_orientation(GTK_ORIENTABLE(self->archive_banner_card), banner_orient);
        gtk_box_set_spacing(GTK_BOX(self->archive_banner_card), is_m_or_s ? 8 : 12);
    }
    if (self->sidebar)
        kajo_files_sidebar_set_narrow(self->sidebar, is_m_or_s);

    /* 5. List columns P3 shed (TYPE/LOCATION hidden at S, MODIFIED hidden at M & S) */
    if (self->col_btn_type)
        gtk_widget_set_visible(self->col_btn_type, !is_s);
    if (self->col_btn_modified)
        gtk_widget_set_visible(self->col_btn_modified, !is_m_or_s);

    /* 6. Auto-collapsed P2 panes (Sidebar at S, Inspector at M/S) with user-toggle memory */
    gboolean sb_vis = kajo_responsive_pane_sync(&self->sidebar_pane, self->sidebar_vbox, is_s);
    files_window_set_widget_active_class(self->btn_sidebar_toggle, sb_vis);

    gboolean insp_vis = kajo_responsive_pane_sync(&self->inspector_pane, self->inspector_vbox, is_m_or_s);
    self->inspector_visible = insp_vis;
    files_window_set_widget_active_class(self->btn_inspector, insp_vis);

    files_window_sync_status_bar_layout(self);
}

static void on_ov_reload(GtkButton *b G_GNUC_UNUSED, gpointer ud) { files_window_reload_directory(ud); }
static void on_ov_grid(GtkButton *b G_GNUC_UNUSED, gpointer ud)   { files_window_set_view_mode(ud, KAJO_VIEW_GRID); }
static void on_ov_list(GtkButton *b G_GNUC_UNUSED, gpointer ud)   { files_window_set_view_mode(ud, KAJO_VIEW_LIST); }
static void on_ov_insp(GtkButton *b G_GNUC_UNUSED, gpointer ud)   { on_btn_inspector_clicked(NULL, ud); }
static void on_ov_newfile(GtkButton *b G_GNUC_UNUSED, gpointer ud){ files_window_show_inline_prompt(ud, PROMPT_NEW_FILE); }
static void on_ov_paste(GtkButton *b G_GNUC_UNUSED, gpointer ud)  { on_btn_paste_clicked(NULL, ud); }
static void on_ov_hidden(GtkButton *b G_GNUC_UNUSED, gpointer ud) { on_btn_hidden_clicked(NULL, ud); }
static void on_ov_term(GtkButton *b G_GNUC_UNUSED, gpointer ud)   { on_btn_terminal_clicked(NULL, ud); }
static void on_ov_settings(GtkButton *b G_GNUC_UNUSED, gpointer ud G_GNUC_UNUSED) { kajo_chrome_open_settings(NULL); }
static void on_ov_shortcuts(GtkButton *b G_GNUC_UNUSED, gpointer ud) { files_window_show_shortcuts_dialog(ud); }

static void
build_overflow_menu(KajoFilesWindow *self)
{
    if (!self->overflow_menu_box || !self->overflow_popover)
        return;

    GtkWidget *box = self->overflow_menu_box;
    GtkPopover *pop = self->overflow_popover;
    kajo_chrome_overflow_add_item(box, pop, "Reload Directory", "F5", G_CALLBACK(on_ov_reload), self);
    kajo_chrome_overflow_add_item(box, pop, "Grid View", "Ctrl+1", G_CALLBACK(on_ov_grid), self);
    kajo_chrome_overflow_add_item(box, pop, "List View", "Ctrl+2", G_CALLBACK(on_ov_list), self);
    kajo_chrome_overflow_add_item(box, pop, "Toggle Inspector", "Ctrl+I", G_CALLBACK(on_ov_insp), self);
    gtk_box_append(GTK_BOX(box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    kajo_chrome_overflow_add_item(box, pop, "New File", "Ctrl+Alt+N", G_CALLBACK(on_ov_newfile), self);
    kajo_chrome_overflow_add_item(box, pop, "Paste", "Ctrl+V", G_CALLBACK(on_ov_paste), self);
    kajo_chrome_overflow_add_item(box, pop, "Toggle Hidden Files", "Ctrl+H", G_CALLBACK(on_ov_hidden), self);
    kajo_chrome_overflow_add_item(box, pop, "Open Terminal", "Ctrl+Shift+T", G_CALLBACK(on_ov_term), self);
    gtk_box_append(GTK_BOX(box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    kajo_chrome_overflow_add_item(box, pop, "Settings", "Ctrl+,", G_CALLBACK(on_ov_settings), self);
    kajo_chrome_overflow_add_item(box, pop, "Keyboard Shortcuts", "F1", G_CALLBACK(on_ov_shortcuts), self);
}

/* ─── GObject Lifecycle ─── */

static void
kajo_files_window_dispose(GObject *object)
{
    KajoFilesWindow *self = KAJO_FILES_WINDOW(object);

    /* Phase 1: cancel timers/cancellables, unparent popovers, and detach
     * plain-C subviews while GTK4 template widgets are still alive. */
    self->disposing = TRUE;
    self->pending_breadcrumb_scroll_end = FALSE;
    self->enum_gen++;
    self->search_gen++;
    self->bc_pop_gen++;
    self->fs_info_gen++;
    if (self->search_debounce_id > 0) {
        g_source_remove(self->search_debounce_id);
        self->search_debounce_id = 0;
    }
    if (self->search_cancel) {
        g_cancellable_cancel(self->search_cancel);
        g_clear_object(&self->search_cancel);
    }
    kajo_responsive_detach(self->responsive_ctrl);
    self->responsive_ctrl = NULL;
    if (self->breadcrumb_scroll) {
        GtkAdjustment *hadj = gtk_scrolled_window_get_hadjustment(self->breadcrumb_scroll);
        if (hadj)
            g_signal_handlers_disconnect_by_data(hadj, self);
    }
    if (self->monitor_debounce_id > 0) {
        g_source_remove(self->monitor_debounce_id);
        self->monitor_debounce_id = 0;
    }
    if (self->monitor_change_debounce_id > 0) {
        g_source_remove(self->monitor_change_debounce_id);
        self->monitor_change_debounce_id = 0;
    }
    files_window_stop_op_pulse(self);
    if (self->breadcrumb_scroll_idle_id > 0) {
        g_source_remove(self->breadcrumb_scroll_idle_id);
        self->breadcrumb_scroll_idle_id = 0;
    }
    if (self->enum_cancel) {
        g_cancellable_cancel(self->enum_cancel);
        g_clear_object(&self->enum_cancel);
    }
    if (self->fs_info_cancel) {
        g_cancellable_cancel(self->fs_info_cancel);
        g_clear_object(&self->fs_info_cancel);
    }
    if (self->ops_cancel) {
        g_cancellable_cancel(self->ops_cancel);
        g_clear_object(&self->ops_cancel);
    }
    if (self->bc_pop_cancel) {
        g_cancellable_cancel(self->bc_pop_cancel);
        g_clear_object(&self->bc_pop_cancel);
    }
    if (self->dir_monitor) {
        g_file_monitor_cancel(self->dir_monitor);
        g_clear_object(&self->dir_monitor);
    }
    g_clear_object(&self->monitored_dir);
    g_clear_object(&self->enum_target_dir);

    g_clear_pointer(&self->breadcrumb_popover, gtk_widget_unparent);
    g_clear_pointer(&self->context_popover, gtk_widget_unparent);
    g_clear_object(&self->ctx_ow_item);
    kajo_files_sidebar_detach(self->sidebar);
    kajo_quicklook_detach(self->quicklook);
    g_clear_pointer(&self->thumb_cache, kajo_files_thumb_cache_free);

    if (self->selection_model) {
        g_signal_handlers_disconnect_by_data(self->selection_model, self);
        g_clear_object(&self->selection_model);
    }
    g_clear_object(&self->current_dir);
    g_clear_object(&self->selected_item);
    g_clear_object(&self->visible_store);

    /* Phase 2: dispose template widgets and chain up to parent dispose. */
    if (!self->template_disposed) {
        self->template_disposed = TRUE;
        gtk_window_set_child(GTK_WINDOW(self), NULL);
        gtk_widget_dispose_template(GTK_WIDGET(self), KAJO_TYPE_FILES_WINDOW);
    }

    G_OBJECT_CLASS(kajo_files_window_parent_class)->dispose(object);

    /* Defense-in-depth: ensure no idle/timer was re-armed during Phase 2 widget teardown. */
    files_window_stop_op_pulse(self);
    if (self->breadcrumb_scroll_idle_id > 0) {
        g_source_remove(self->breadcrumb_scroll_idle_id);
        self->breadcrumb_scroll_idle_id = 0;
    }
}

static void
kajo_files_window_finalize(GObject *object)
{
    KajoFilesWindow *self = KAJO_FILES_WINDOW(object);

    files_window_stop_op_pulse(self);
    if (self->breadcrumb_scroll_idle_id > 0) {
        g_source_remove(self->breadcrumb_scroll_idle_id);
        self->breadcrumb_scroll_idle_id = 0;
    }

    /* Phase 3: free detached plain-C subviews after widget teardown completes. */
    g_clear_pointer(&self->bc_pop_target_uri, g_free);
    g_clear_pointer(&self->last_mount_attempt_uri, g_free);
    g_clear_pointer(&self->op_detail_wide, g_free);
    g_clear_pointer(&self->op_detail_narrow, g_free);
    g_clear_pointer(&self->op_last_source_dir_uri, g_free);
    g_clear_pointer(&self->nested_archive_origin, g_hash_table_destroy);
    g_clear_pointer(&self->sidebar, kajo_files_sidebar_free);
    g_clear_pointer(&self->quicklook, kajo_quicklook_free);

    if (self->all_items) {
        g_ptr_array_unref(self->all_items);
        self->all_items = NULL;
    }
    if (self->search_results) {
        g_ptr_array_unref(self->search_results);
        self->search_results = NULL;
    }
    if (self->visible_items) {
        g_ptr_array_unref(self->visible_items);
        self->visible_items = NULL;
    }
    if (self->history) {
        g_ptr_array_unref(self->history);
        self->history = NULL;
    }

    G_OBJECT_CLASS(kajo_files_window_parent_class)->finalize(object);
}

static void
kajo_files_window_class_init(KajoFilesWindowClass *klass)
{
    GObjectClass *object_class = G_OBJECT_CLASS(klass);
    GtkWidgetClass *widget_class = GTK_WIDGET_CLASS(klass);

    object_class->dispose = kajo_files_window_dispose;
    object_class->finalize = kajo_files_window_finalize;

    gtk_widget_class_set_template_from_resource(widget_class, "/org/kajo/shell/ui/files_window.ui");

    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, root_overlay);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, header_bar);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, btn_sidebar_toggle);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, title_label);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, btn_back);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, btn_forward);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, btn_up);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, btn_reload);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, location_stack);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, breadcrumb_scroll);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, breadcrumb_box);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, btn_edit_uri);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, uri_entry);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, btn_search_toggle);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, view_seg_box);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, btn_view_grid);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, btn_view_list);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, btn_inspector);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, btn_overflow);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, overflow_popover);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, overflow_menu_box);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, btn_float);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, btn_close);

    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, current_uri_badge);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, btn_new_folder);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, btn_new_file);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, btn_paste);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, btn_hidden);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, btn_sort);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, sort_popover);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, btn_sort_field_name);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, btn_sort_field_modified);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, btn_sort_field_size);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, btn_sort_field_type);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, btn_sort_asc);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, btn_sort_desc);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, btn_sort_folders_first);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, btn_terminal);

    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, search_bar_revealer);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, search_bar_box);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, search_entry);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, btn_scope_folder);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, btn_scope_recursive);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, search_count_badge);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, btn_search_close);

    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, sidebar_vbox);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, sidebar_list);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, content_vbox);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, auth_banner_revealer);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, connect_banner_revealer);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, trash_banner_revealer);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, archive_banner_revealer);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, prompt_banner_revealer);

    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, view_stack);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, grid_view);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, col_btn_name);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, col_btn_size);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, col_btn_type);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, col_btn_modified);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, details_listview);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, empty_label);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, inspector_vbox);

    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, op_progress_bar);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, status_left_label);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, op_progress_detail_label);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, btn_cancel_op);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, status_right_label);
    gtk_widget_class_bind_template_child(widget_class, KajoFilesWindow, fs_usage_bar);
}

static void
kajo_files_window_init(KajoFilesWindow *self)
{
    gtk_widget_init_template(GTK_WIDGET(self));

    self->history = g_ptr_array_new_with_free_func(g_free);
    self->nested_archive_origin = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    self->thumb_cache = kajo_files_thumb_cache_new(
        KAJO_FILES_THUMB_DEFAULT_BUDGET_BYTES,
        KAJO_FILES_THUMB_DEFAULT_MAX_WORKERS
    );
    self->history_pos = -1;
    self->ops_cancel = g_cancellable_new();
    self->view_mode = KAJO_VIEW_GRID;
    self->sort_field = KAJO_SORT_NAME;
    self->sort_ascending = TRUE;
    self->sort_folders_first = TRUE;
    self->show_hidden = FALSE;
    self->inspector_visible = FALSE;
    files_window_load_prefs(self);

    files_window_views_setup_models(self);

    files_window_set_widget_active_class(self->btn_view_grid, self->view_mode == KAJO_VIEW_GRID);
    files_window_set_widget_active_class(self->btn_view_list, self->view_mode == KAJO_VIEW_LIST);
    files_window_set_widget_active_class(self->btn_hidden, self->show_hidden);
    files_window_set_widget_active_class(self->btn_inspector, self->inspector_visible);
    self->col_tier = KAJO_COL_L;
    kajo_responsive_pane_init(&self->sidebar_pane, TRUE);
    kajo_responsive_pane_init(&self->inspector_pane, self->inspector_visible);
    gtk_widget_set_visible(self->inspector_vbox, self->inspector_visible);
    gtk_stack_set_visible_child_name(
        self->view_stack,
        (self->view_mode == KAJO_VIEW_GRID) ? "grid" : "list"
    );

    build_connect_banner(self);
    build_trash_banner(self);
    build_archive_banner(self);
    build_prompt_banner(self);
    build_overflow_menu(self);
    files_window_views_init_breadcrumbs(self);
    files_window_build_context_menu_popover(self);

    self->quicklook = kajo_quicklook_new(
        self->root_overlay,
        self->inspector_vbox,
        on_quicklook_action,
        self
    );

    self->sidebar = kajo_files_sidebar_new(
        self->sidebar_list,
        self->auth_banner_revealer,
        on_sidebar_navigate,
        on_sidebar_connect_server,
        on_sidebar_status,
        self
    );
    kajo_files_sidebar_set_drop_handler(self->sidebar, files_window_dnd_execute_drop, self);

    files_window_views_connect_toolbar_signals(self);
    g_signal_connect(self->btn_cancel_op, "clicked", G_CALLBACK(on_btn_cancel_op_clicked), self);

    g_signal_connect(self->grid_view, "activate", G_CALLBACK(on_view_item_activated), self);
    g_signal_connect(self->details_listview, "activate", G_CALLBACK(on_view_item_activated), self);

    /* Secondary Click (Right-Click) Controller for Context Menu */
    GtkGesture *right_click = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(right_click), GDK_BUTTON_SECONDARY);
    g_signal_connect(right_click, "pressed", G_CALLBACK(on_view_stack_right_click), self);
    gtk_widget_add_controller(GTK_WIDGET(self->view_stack), GTK_EVENT_CONTROLLER(right_click));

    GtkEventController *key_ctrl = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(key_ctrl, GTK_PHASE_CAPTURE);
    g_signal_connect(key_ctrl, "key-pressed", G_CALLBACK(files_window_on_key_pressed), self);
    gtk_widget_add_controller(GTK_WIDGET(self), key_ctrl);

    self->responsive_ctrl = kajo_responsive_attach(
        GTK_WINDOW(self), KAJO_FOOTPRINT_A, on_files_responsive_tier, self
    );
    kajo_responsive_bind_float_button(self->responsive_ctrl, self->btn_float);
    kajo_responsive_bind_title_label(self->responsive_ctrl, self->title_label, "KAJO FILES", "FILES", NULL);
    kajo_responsive_sync(self->responsive_ctrl);
}

void
kajo_files_window_set_simulated_column_width(GtkWidget *window, int col_width)
{
    g_return_if_fail(KAJO_IS_FILES_WINDOW(window));
    KajoFilesWindow *self = KAJO_FILES_WINDOW(window);
    if (self->responsive_ctrl)
        kajo_responsive_set_simulated_width(self->responsive_ctrl, col_width);
}

GPtrArray *
files_window_dnd_get_drag_files(KajoFileItem *anchor_item, gpointer user_data)
{
    KajoFilesWindow *self = KAJO_FILES_WINDOW(user_data);
    GPtrArray *out = g_ptr_array_new_with_free_func(g_object_unref);
    if (!self || self->disposing || !anchor_item)
        return out;

    const char *anchor_uri = kajo_file_item_get_uri(anchor_item);
    g_autoptr(GPtrArray) sel = files_window_get_selected_items(self);
    gboolean anchor_in_sel = FALSE;
    if (sel && anchor_uri) {
        for (guint i = 0; i < sel->len; i++) {
            KajoFileItem *it = g_ptr_array_index(sel, i);
            if (g_strcmp0(kajo_file_item_get_uri(it), anchor_uri) == 0) {
                anchor_in_sel = TRUE;
                break;
            }
        }
    }

    if (anchor_in_sel && sel && sel->len > 1) {
        for (guint i = 0; i < sel->len; i++) {
            KajoFileItem *it = g_ptr_array_index(sel, i);
            if (kajo_files_dnd_item_is_draggable(it)) {
                GFile *f = kajo_file_item_get_file(it);
                if (f)
                    g_ptr_array_add(out, g_object_ref(f));
            }
        }
    } else if (kajo_files_dnd_item_is_draggable(anchor_item)) {
        GFile *f = kajo_file_item_get_file(anchor_item);
        if (f)
            g_ptr_array_add(out, g_object_ref(f));
    }
    return out;
}

GFile *
files_window_dnd_get_current_dir(gpointer user_data)
{
    KajoFilesWindow *self = KAJO_FILES_WINDOW(user_data);
    return (self && !self->disposing && self->current_dir) ? g_object_ref(self->current_dir) : NULL;
}

gboolean
files_window_dnd_execute_drop(GPtrArray     *files,
                              GFile         *dest_dir,
                              GdkDragAction  action,
                              gpointer       user_data)
{
    KajoFilesWindow *self = KAJO_FILES_WINDOW(user_data);
    gboolean is_trash = FALSE;
    if (!self || self->disposing || !kajo_files_dnd_can_drop_files(files, dest_dir, &is_trash))
        return FALSE;

    if (is_trash) {
        files_window_begin_op(self, "Moving dropped items to Trash...");
        kajo_files_op_trash_async(files, self->ops_cancel,
                                  files_window_on_file_op_completed,
                                  files_window_op_weak_new(self));
        return TRUE;
    }

    gboolean is_move = (action == GDK_ACTION_MOVE);
    g_autofree char *dest_base = g_file_get_basename(dest_dir);
    g_autofree char *msg = g_strdup_printf("%s %u item(s) into %s...",
                                           is_move ? "Moving" : "Copying",
                                           files->len,
                                           dest_base ? dest_base : "folder");
    files_window_begin_op(self, msg);
    kajo_files_op_transfer_with_progress_async(
        files,
        dest_dir,
        is_move,
        self->ops_cancel,
        files_window_on_file_op_progress,
        files_window_op_weak_new(self),
        files_window_op_weak_free,
        files_window_on_file_op_completed,
        files_window_op_weak_new(self)
    );
    return TRUE;
}

GtkWidget *
kajo_files_window_new(GtkApplication *app, const char *initial_uri_or_path)
{
    KajoFilesWindow *win = g_object_new(
        KAJO_TYPE_FILES_WINDOW,
        "application", app,
        NULL
    );
    kajo_files_window_navigate_uri(win, initial_uri_or_path);
    return GTK_WIDGET(win);
}
