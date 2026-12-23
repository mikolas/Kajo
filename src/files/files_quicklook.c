#include "files_quicklook_private.h"
#include "files_ops.h"
#include "../common/kajo_widget_detach.h"
#include "../common/pdf_render.h"
#include <archive.h>
#include <archive_entry.h>
#include <cairo.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <math.h>
#include <string.h>

static void on_ql_mpv_state_changed(const KajoMpvState *st,
                                    KajoMpvDirtyFlags dirty,
                                    gpointer user_data);

static void
reset_media_controls(KajoQuickLook *self)
{
    if (!self)
        return;

    self->ql_media_ui_initialized = FALSE;
    self->ql_last_playing = FALSE;
    self->ql_last_pos_sec = -1;
    self->ql_last_dur_sec = -1;
    self->ql_last_seek_frac = -1.0;

    if (self->ql_media_play_btn)
        gtk_button_set_label(GTK_BUTTON(self->ql_media_play_btn), "▶");

    if (self->ql_media_seek_scale) {
        self->ql_updating_seek = TRUE;
        gtk_range_set_value(GTK_RANGE(self->ql_media_seek_scale), 0.0);
        self->ql_updating_seek = FALSE;
    }

    if (self->ql_media_time_lbl)
        gtk_label_set_text(GTK_LABEL(self->ql_media_time_lbl), "00:00 / 00:00");
}

void
kajo_ql_cancel_media_idle_teardown(KajoQuickLook *self)
{
    if (self && self->media_idle_teardown_id > 0) {
        g_source_remove(self->media_idle_teardown_id);
        self->media_idle_teardown_id = 0;
    }
}

static void
teardown_quicklook_mpv(KajoQuickLook *self)
{
    if (!self)
        return;

    kajo_ql_cancel_media_idle_teardown(self);

    if (self->ql_mpv) {
        kajo_player_mpv_stop(self->ql_mpv);
        g_clear_pointer(&self->ql_mpv, kajo_player_mpv_free);
    }

    if (self->ql_gl_area) {
        if (self->ql_media_page &&
            gtk_widget_get_parent(self->ql_gl_area) == self->ql_media_page) {
            gtk_box_remove(GTK_BOX(self->ql_media_page), self->ql_gl_area);
        }
        self->ql_gl_area = NULL;
    }

    reset_media_controls(self);
}

static gboolean
on_media_idle_teardown_timeout(gpointer user_data)
{
    KajoQuickLook *self = user_data;
    self->media_idle_teardown_id = 0;
    teardown_quicklook_mpv(self);
    return G_SOURCE_REMOVE;
}

void
kajo_ql_schedule_media_idle_teardown(KajoQuickLook *self)
{
    if (!self || (!self->ql_mpv && !self->ql_gl_area))
        return;

    if (self->media_idle_teardown_id == 0) {
        self->media_idle_teardown_id = g_timeout_add_seconds(
            QUICKLOOK_MEDIA_IDLE_TEARDOWN_SEC,
            on_media_idle_teardown_timeout,
            self
        );
    }
}

gboolean
kajo_ql_ensure_mpv(KajoQuickLook *self)
{
    if (!self || !self->ql_media_page)
        return FALSE;

    if (!self->ql_gl_area) {
        self->ql_gl_area = gtk_gl_area_new();
        gtk_widget_set_hexpand(self->ql_gl_area, TRUE);
        gtk_widget_set_vexpand(self->ql_gl_area, TRUE);
        gtk_box_prepend(GTK_BOX(self->ql_media_page), self->ql_gl_area);
    }

    if (!self->ql_mpv) {
        self->ql_mpv = kajo_player_mpv_new(
            GTK_GL_AREA(self->ql_gl_area),
            on_ql_mpv_state_changed,
            self
        );
    }

    return self->ql_mpv != NULL;
}

void
kajo_ql_stop_media_playback(KajoQuickLook *self)
{
    if (self && self->ql_mpv)
        kajo_player_mpv_stop(self->ql_mpv);
}

void
kajo_ql_clear_preview_state(KajoQuickLook *self)
{
    if (!self)
        return;

    if (self->ql_picture)
        gtk_picture_set_paintable(GTK_PICTURE(self->ql_picture), NULL);
    if (self->ql_img_info_lbl)
        gtk_label_set_text(GTK_LABEL(self->ql_img_info_lbl), "");
    if (self->ql_pdf_picture)
        gtk_picture_set_paintable(GTK_PICTURE(self->ql_pdf_picture), NULL);
    if (self->ql_text_buf)
        gtk_text_buffer_set_text(self->ql_text_buf, "", 0);
    if (self->ql_folder_list) {
        GtkWidget *child;
        while ((child = gtk_widget_get_first_child(self->ql_folder_list)) != NULL) {
            gtk_box_remove(GTK_BOX(self->ql_folder_list), child);
        }
    }
    if (self->pdf_page_cancel) {
        g_cancellable_cancel(self->pdf_page_cancel);
        g_clear_object(&self->pdf_page_cancel);
    }
    self->pdf_page_gen++;
    g_clear_object(&self->pdf_doc);
    self->pdf_page_idx = 0;
    self->pdf_n_pages = 0;
}

static char *
format_ql_media_time(gint64 usec)
{
    if (usec < 0) usec = 0;
    gint64 total_sec = usec / 1000000;
    gint64 mins = total_sec / 60;
    gint64 secs = total_sec % 60;
    return g_strdup_printf("%02" G_GINT64_FORMAT ":%02" G_GINT64_FORMAT, mins, secs);
}

static void
on_ql_mpv_state_changed(const KajoMpvState *st,
                        KajoMpvDirtyFlags dirty,
                        gpointer user_data)
{
    KajoQuickLook *self = user_data;
    if (!self || !st) return;

    gboolean init = !self->ql_media_ui_initialized;

    if (self->ql_media_play_btn &&
        (init || ((dirty & KAJO_MPV_DIRTY_PLAYBACK) && st->playing != self->ql_last_playing))) {
        self->ql_last_playing = st->playing;
        gtk_button_set_label(GTK_BUTTON(self->ql_media_play_btn), st->playing ? "⏸" : "▶");
    }

    if (dirty & (KAJO_MPV_DIRTY_POSITION | KAJO_MPV_DIRTY_PLAYBACK) || init) {
        if (self->ql_media_seek_scale) {
            double frac = (st->duration_usec > 0)
                ? CLAMP((double)st->position_usec / (double)st->duration_usec, 0.0, 1.0)
                : 0.0;
            if (init || fabs(frac - self->ql_last_seek_frac) > 1e-4) {
                self->ql_last_seek_frac = frac;
                self->ql_updating_seek = TRUE;
                gtk_range_set_value(GTK_RANGE(self->ql_media_seek_scale), frac);
                self->ql_updating_seek = FALSE;
            }
        }

        if (self->ql_media_time_lbl) {
            gint64 pos_sec = MAX(0, st->position_usec) / G_USEC_PER_SEC;
            gint64 dur_sec = MAX(0, st->duration_usec) / G_USEC_PER_SEC;
            if (init || pos_sec != self->ql_last_pos_sec || dur_sec != self->ql_last_dur_sec) {
                self->ql_last_pos_sec = pos_sec;
                self->ql_last_dur_sec = dur_sec;
                g_autofree char *pos_s = format_ql_media_time(st->position_usec);
                g_autofree char *dur_s = format_ql_media_time(st->duration_usec);
                g_autofree char *lbl = g_strdup_printf("%s / %s", pos_s, dur_s);
                gtk_label_set_text(GTK_LABEL(self->ql_media_time_lbl), lbl);
            }
        }
    }

    self->ql_media_ui_initialized = TRUE;
}

static void
on_ql_media_play_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoQuickLook *self = user_data;
    if (!self || !self->ql_mpv) return;
    kajo_player_mpv_set_playing(self->ql_mpv, !kajo_player_mpv_get_playing(self->ql_mpv));
}

static void
on_ql_media_seek_value_changed(GtkRange *range, gpointer user_data)
{
    KajoQuickLook *self = user_data;
    if (!self || !self->ql_mpv || self->ql_updating_seek)
        return;

    gint64 dur = kajo_player_mpv_get_duration_usec(self->ql_mpv);
    if (dur > 0) {
        double frac = CLAMP(gtk_range_get_value(range), 0.0, 1.0);
        self->ql_last_seek_frac = frac;
        kajo_player_mpv_seek_absolute_usec(self->ql_mpv, (gint64)(frac * (double)dur));
    }
}


static void
ql_pdf_page_render_thread_cb(GTask *task,
                             gpointer source_object,
                             gpointer task_data,
                             GCancellable *cancellable)
{
    PopplerDocument *doc = POPPLER_DOCUMENT(source_object);
    int page_idx = GPOINTER_TO_INT(task_data);
    GError *err = NULL;

    if (g_cancellable_set_error_if_cancelled(cancellable, &err)) {
        g_task_return_error(task, err);
        return;
    }

    GdkTexture *tex = kajo_pdf_render_page_texture(doc, page_idx, 720);
    if (!tex) {
        g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_FAILED, "PDF page render failed");
        return;
    }
    if (g_cancellable_set_error_if_cancelled(cancellable, &err)) {
        g_object_unref(tex);
        g_task_return_error(task, err);
        return;
    }
    g_task_return_pointer(task, tex, g_object_unref);
}

static void
on_ql_pdf_page_ready(GObject *source G_GNUC_UNUSED,
                     GAsyncResult *res,
                     gpointer user_data)
{
    KajoQlGenCtx *ctx = user_data;
    KajoQuickLook *self = kajo_alive_token_get(ctx->alive);
    guint64 gen = ctx->gen;
    kajo_ql_gen_ctx_free(ctx);

    g_autoptr(GError) error = NULL;
    g_autoptr(GdkTexture) tex = g_task_propagate_pointer(G_TASK(res), &error);
    if (!self || gen != self->pdf_page_gen || !tex ||
        g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        return;

    if (self->ql_pdf_picture)
        gtk_picture_set_paintable(GTK_PICTURE(self->ql_pdf_picture), GDK_PAINTABLE(tex));
}

void
kajo_ql_update_pdf_page(KajoQuickLook *self)
{
    if (!self || !self->pdf_doc) return;

    if (self->pdf_page_cancel) {
        g_cancellable_cancel(self->pdf_page_cancel);
        g_clear_object(&self->pdf_page_cancel);
    }
    self->pdf_page_cancel = g_cancellable_new();
    guint64 gen = ++self->pdf_page_gen;

    g_autofree char *pg_txt = g_strdup_printf(
        "PDF DOCUMENT  •  PAGE %d / %d",
        self->pdf_page_idx + 1,
        self->pdf_n_pages
    );
    gtk_label_set_text(GTK_LABEL(self->ql_pdf_page_lbl), pg_txt);
    gtk_widget_set_sensitive(self->ql_pdf_prev_btn, self->pdf_page_idx > 0);
    gtk_widget_set_sensitive(self->ql_pdf_next_btn, self->pdf_page_idx + 1 < self->pdf_n_pages);

    g_autoptr(GTask) task = g_task_new(self->pdf_doc, self->pdf_page_cancel, on_ql_pdf_page_ready,
                                       kajo_ql_gen_ctx_new(self->alive, gen));
    g_task_set_task_data(task, GINT_TO_POINTER(self->pdf_page_idx), NULL);
    g_task_run_in_thread(task, ql_pdf_page_render_thread_cb);
}

static void
on_pdf_prev_page_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoQuickLook *self = user_data;
    if (self->pdf_doc && self->pdf_page_idx > 0) {
        self->pdf_page_idx--;
        kajo_ql_update_pdf_page(self);
    }
}

static void
on_pdf_next_page_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoQuickLook *self = user_data;
    if (self->pdf_doc && self->pdf_page_idx + 1 < self->pdf_n_pages) {
        self->pdf_page_idx++;
        kajo_ql_update_pdf_page(self);
    }
}

/* ─── Archive Inspection (libarchive, Async GTask) ─── */

typedef struct {
    char *pathname;
    guint64 size;
    gboolean is_dir;
} ArchivePreviewEntry;

static void
archive_preview_entry_free(gpointer data)
{
    ArchivePreviewEntry *e = data;
    if (!e) return;
    g_free(e->pathname);
    g_free(e);
}

typedef struct {
    GPtrArray *entries; /* ArchivePreviewEntry* (up to 60) */
    guint total_entries;
    guint64 total_uncompressed;
} ArchivePreviewData;

static void
archive_preview_data_free(gpointer data)
{
    ArchivePreviewData *d = data;
    if (!d) return;
    if (d->entries)
        g_ptr_array_unref(d->entries);
    g_free(d);
}

static void
archive_preview_thread_cb(GTask *task,
                          gpointer source_object,
                          gpointer task_data G_GNUC_UNUSED,
                          GCancellable *cancellable)
{
    GFile *file = G_FILE(source_object);
    g_autofree char *local_path = g_file_get_path(file);
    if (!local_path) {
        g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "Archive requires local path");
        return;
    }

    struct archive *a = archive_read_new();
    archive_read_support_filter_all(a);
    archive_read_support_format_all(a);

    if (archive_read_open_filename(a, local_path, 16384) != ARCHIVE_OK) {
        const char *err_s = archive_error_string(a);
        GError *err = g_error_new_literal(G_IO_ERROR, G_IO_ERROR_FAILED, err_s ? err_s : "Unable to open archive");
        archive_read_free(a);
        g_task_return_error(task, err);
        return;
    }

    ArchivePreviewData *res = g_new0(ArchivePreviewData, 1);
    res->entries = g_ptr_array_new_with_free_func(archive_preview_entry_free);

    struct archive_entry *entry = NULL;
    while (!g_cancellable_is_cancelled(cancellable)) {
        int r = archive_read_next_header(a, &entry);
        if (r == ARCHIVE_EOF)
            break;
        if (r < ARCHIVE_OK && r != ARCHIVE_WARN)
            break;

        const char *raw_path = archive_entry_pathname_utf8(entry);
        if (!raw_path || raw_path[0] == '\0')
            raw_path = archive_entry_pathname(entry);
        g_autofree char *valid_path = raw_path ? g_utf8_make_valid(raw_path, -1) : NULL;
        la_int64_t sz = archive_entry_size(entry);
        mode_t ftype = archive_entry_filetype(entry);
        gboolean is_dir = (ftype == AE_IFDIR) || (valid_path && g_str_has_suffix(valid_path, "/"));

        res->total_entries++;
        if (sz > 0)
            res->total_uncompressed += (guint64)sz;

        if (res->total_entries <= 60 && valid_path) {
            ArchivePreviewEntry *ae = g_new0(ArchivePreviewEntry, 1);
            ae->pathname = g_steal_pointer(&valid_path);
            ae->size = (guint64)MAX(0, sz);
            ae->is_dir = is_dir;
            g_ptr_array_add(res->entries, ae);
        }

        archive_read_data_skip(a);
    }

    archive_read_free(a);

    GError *cancel_err = NULL;
    if (g_cancellable_set_error_if_cancelled(cancellable, &cancel_err)) {
        archive_preview_data_free(res);
        g_task_return_error(task, cancel_err);
        return;
    }

    g_task_return_pointer(task, res, archive_preview_data_free);
}

static void
on_archive_preview_ready(GObject *source G_GNUC_UNUSED,
                         GAsyncResult *res,
                         gpointer user_data)
{
    KajoQlGenCtx *ctx = user_data;
    KajoQuickLook *self = kajo_alive_token_get(ctx->alive);
    guint64 gen = ctx->gen;
    kajo_ql_gen_ctx_free(ctx);

    g_autoptr(GError) error = NULL;
    ArchivePreviewData *data = g_task_propagate_pointer(G_TASK(res), &error);
    if (!self || gen != self->preview_gen) {
        archive_preview_data_free(data);
        return;
    }
    if (!data) {
        if (!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED) && self->ql_folder_summary_lbl) {
            gtk_label_set_text(GTK_LABEL(self->ql_folder_summary_lbl), error ? error->message : "Failed to inspect archive");
        }
        return;
    }

    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(self->ql_folder_list)) != NULL) {
        gtk_box_remove(GTK_BOX(self->ql_folder_list), child);
    }

    for (guint i = 0; i < data->entries->len; i++) {
        ArchivePreviewEntry *ae = g_ptr_array_index(data->entries, i);
        GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
        gtk_widget_add_css_class(row, "widget-row-card");
        gtk_widget_set_valign(row, GTK_ALIGN_CENTER);

        GtkWidget *ic = gtk_image_new_from_icon_name(ae->is_dir ? "folder" : "text-x-generic");
        gtk_image_set_pixel_size(GTK_IMAGE(ic), 16);
        gtk_widget_set_valign(ic, GTK_ALIGN_CENTER);

        GtkWidget *nm = gtk_label_new(ae->pathname);
        gtk_widget_set_halign(nm, GTK_ALIGN_START);
        gtk_widget_set_valign(nm, GTK_ALIGN_CENTER);
        gtk_widget_set_hexpand(nm, TRUE);
        gtk_label_set_ellipsize(GTK_LABEL(nm), PANGO_ELLIPSIZE_MIDDLE);

        g_autofree char *sz_str = kajo_files_format_size(ae->size, ae->is_dir);
        GtkWidget *sz_lbl = gtk_label_new(sz_str);
        gtk_widget_add_css_class(sz_lbl, "shell-popover-subtitle");
        gtk_widget_set_valign(sz_lbl, GTK_ALIGN_CENTER);

        gtk_box_append(GTK_BOX(row), ic);
        gtk_box_append(GTK_BOX(row), nm);
        gtk_box_append(GTK_BOX(row), sz_lbl);
        gtk_box_append(GTK_BOX(self->ql_folder_list), row);
    }

    g_autofree char *uncomp_str = kajo_files_format_size(data->total_uncompressed, FALSE);
    g_autofree char *sum = g_strdup_printf(
        "ARCHIVE CONTENTS: %u ENTRIES (UNCOMPRESSED: %s)",
        data->total_entries, uncomp_str
    );
    gtk_label_set_text(GTK_LABEL(self->ql_folder_summary_lbl), sum);
    archive_preview_data_free(data);
}

gboolean
kajo_ql_populate_archive_preview(KajoQuickLook *self, GFile *file)
{
    g_autofree char *local_path = g_file_get_path(file);
    if (!local_path) return FALSE;

    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(self->ql_folder_list)) != NULL) {
        gtk_box_remove(GTK_BOX(self->ql_folder_list), child);
    }
    gtk_label_set_text(GTK_LABEL(self->ql_folder_summary_lbl), "Scanning archive...");
    gtk_stack_set_visible_child_name(GTK_STACK(self->ql_stack), "folder");

    g_autoptr(GTask) task = g_task_new(file, self->preview_cancel, on_archive_preview_ready,
                                       kajo_ql_gen_ctx_new(self->alive, self->preview_gen));
    g_task_run_in_thread(task, archive_preview_thread_cb);
    return TRUE;
}

/* ─── Action Callbacks ─── */

static void
on_btn_quicklook_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoQuickLook *self = user_data;
    kajo_quicklook_toggle(self);
}

static void
on_btn_open_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoQuickLook *self = user_data;
    if (self->current_item && self->action_cb) {
        kajo_quicklook_hide(self);
        self->action_cb(KAJO_QL_ACTION_OPEN_DEFAULT, self->current_item, self->user_data);
    }
}

static void
on_btn_terminal_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoQuickLook *self = user_data;
    if (self->action_cb)
        self->action_cb(KAJO_QL_ACTION_OPEN_TERMINAL, self->current_item, self->user_data);
}

static void
on_btn_rename_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoQuickLook *self = user_data;
    if (self->current_item && self->action_cb)
        self->action_cb(KAJO_QL_ACTION_RENAME, self->current_item, self->user_data);
}

static void
on_btn_trash_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoQuickLook *self = user_data;
    if (self->current_item && self->action_cb)
        self->action_cb(KAJO_QL_ACTION_TRASH, self->current_item, self->user_data);
}

static void
on_btn_exec_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoQuickLook *self = user_data;
    if (self->current_item && self->action_cb)
        self->action_cb(KAJO_QL_ACTION_TOGGLE_EXEC, self->current_item, self->user_data);
}

static void
on_ql_close_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoQuickLook *self = user_data;
    kajo_quicklook_hide(self);
}

static void
on_ql_prev_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoQuickLook *self = user_data;
    if (self->action_cb)
        self->action_cb(KAJO_QL_ACTION_PREV_ITEM, self->current_item, self->user_data);
}

static void
on_ql_next_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoQuickLook *self = user_data;
    if (self->action_cb)
        self->action_cb(KAJO_QL_ACTION_NEXT_ITEM, self->current_item, self->user_data);
}

/* ─── Compact Inspector UI Construction ─── */

static GtkWidget *
create_meta_row(const char *key, GtkWidget **out_val_lbl)
{
    GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *k_lbl = gtk_label_new(key);
    gtk_widget_add_css_class(k_lbl, "files-meta-key");
    gtk_widget_set_halign(k_lbl, GTK_ALIGN_START);
    gtk_widget_set_size_request(k_lbl, 64, -1);

    GtkWidget *v_lbl = gtk_label_new("--");
    gtk_widget_add_css_class(v_lbl, "files-meta-val");
    gtk_widget_set_halign(v_lbl, GTK_ALIGN_START);
    gtk_widget_set_hexpand(v_lbl, TRUE);
    gtk_label_set_ellipsize(GTK_LABEL(v_lbl), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_selectable(GTK_LABEL(v_lbl), TRUE);

    gtk_box_append(GTK_BOX(hbox), k_lbl);
    gtk_box_append(GTK_BOX(hbox), v_lbl);

    if (out_val_lbl)
        *out_val_lbl = v_lbl;
    return hbox;
}

static void
build_inspector_ui(KajoQuickLook *self)
{
    if (!self->inspector_box) return;

    GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(card, "shell-popover-card");
    gtk_widget_set_vexpand(card, TRUE);

    /* Header */
    GtkWidget *hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_add_css_class(hdr, "shell-popover-header");
    GtkWidget *hdr_lbl = gtk_label_new("INSPECTOR");
    gtk_widget_add_css_class(hdr_lbl, "heading");
    self->insp_type_badge = gtk_label_new("ITEM");
    gtk_widget_add_css_class(self->insp_type_badge, "shell-popover-badge");
    gtk_widget_set_hexpand(self->insp_type_badge, TRUE);
    gtk_widget_set_halign(self->insp_type_badge, GTK_ALIGN_END);
    gtk_label_set_ellipsize(GTK_LABEL(self->insp_type_badge), PANGO_ELLIPSIZE_END);
    gtk_box_append(GTK_BOX(hdr), hdr_lbl);
    gtk_box_append(GTK_BOX(hdr), self->insp_type_badge);
    gtk_box_append(GTK_BOX(card), hdr);

    /* Body */
    GtkWidget *body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_add_css_class(body, "shell-popover-body");
    gtk_widget_set_vexpand(body, TRUE);

    /* Compact Thumbnail Box */
    GtkWidget *thumb_frame = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(thumb_frame, "files-inspector-thumb");
    gtk_widget_set_size_request(thumb_frame, -1, 96);

    self->insp_preview_stack = gtk_stack_new();
    gtk_widget_set_vexpand(self->insp_preview_stack, TRUE);

    self->insp_icon = gtk_image_new_from_icon_name("folder");
    gtk_image_set_pixel_size(GTK_IMAGE(self->insp_icon), 48);
    gtk_widget_set_halign(self->insp_icon, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(self->insp_icon, GTK_ALIGN_CENTER);

    self->insp_picture = gtk_picture_new();
    gtk_picture_set_content_fit(GTK_PICTURE(self->insp_picture), GTK_CONTENT_FIT_CONTAIN);

    gtk_stack_add_named(GTK_STACK(self->insp_preview_stack), self->insp_icon, "icon");
    gtk_stack_add_named(GTK_STACK(self->insp_preview_stack), self->insp_picture, "image");
    gtk_box_append(GTK_BOX(thumb_frame), self->insp_preview_stack);
    gtk_box_append(GTK_BOX(body), thumb_frame);

    /* Item Title */
    self->insp_title_lbl = gtk_label_new("No Item Selected");
    gtk_widget_add_css_class(self->insp_title_lbl, "row-title");
    gtk_widget_set_halign(self->insp_title_lbl, GTK_ALIGN_START);
    gtk_label_set_wrap(GTK_LABEL(self->insp_title_lbl), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(self->insp_title_lbl), PANGO_WRAP_WORD_CHAR);
    gtk_box_append(GTK_BOX(body), self->insp_title_lbl);

    /* Metadata Grid */
    GtkWidget *meta_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
    gtk_widget_add_css_class(meta_box, "section-card");
    gtk_box_append(GTK_BOX(meta_box), create_meta_row("SIZE:", &self->insp_size_lbl));
    gtk_box_append(GTK_BOX(meta_box), create_meta_row("MOD:", &self->insp_mtime_lbl));
    gtk_box_append(GTK_BOX(meta_box), create_meta_row("PERMS:", &self->insp_perms_lbl));
    gtk_box_append(GTK_BOX(meta_box), create_meta_row("MIME:", &self->insp_mime_lbl));
    gtk_box_append(GTK_BOX(meta_box), create_meta_row("PATH:", &self->insp_extra_lbl));
    gtk_box_append(GTK_BOX(body), meta_box);

    /* Action Buttons */
    GtkWidget *actions_vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_valign(actions_vbox, GTK_ALIGN_END);
    gtk_widget_set_vexpand(actions_vbox, TRUE);

    self->insp_btn_quicklook = gtk_button_new_with_label("👁 QUICK LOOK (SPACE)");
    gtk_widget_add_css_class(self->insp_btn_quicklook, "files-accent-btn");
    g_signal_connect(self->insp_btn_quicklook, "clicked", G_CALLBACK(on_btn_quicklook_clicked), self);

    self->insp_btn_open = gtk_button_new_with_label("↗ OPEN DEFAULT APP");
    gtk_widget_add_css_class(self->insp_btn_open, "flat");
    g_signal_connect(self->insp_btn_open, "clicked", G_CALLBACK(on_btn_open_clicked), self);

    self->insp_btn_exec = gtk_button_new_with_label("☐ EXECUTABLE (+X)");
    gtk_widget_add_css_class(self->insp_btn_exec, "flat");
    gtk_widget_set_visible(self->insp_btn_exec, FALSE);
    g_signal_connect(self->insp_btn_exec, "clicked", G_CALLBACK(on_btn_exec_clicked), self);

    GtkWidget *btn_term = gtk_button_new_with_label(">_ OPEN TERMINAL");
    gtk_widget_add_css_class(btn_term, "flat");
    g_signal_connect(btn_term, "clicked", G_CALLBACK(on_btn_terminal_clicked), self);

    self->insp_btn_rename = gtk_button_new_with_label("✏ RENAME (F2)");
    gtk_widget_add_css_class(self->insp_btn_rename, "flat");
    gtk_widget_add_css_class(self->insp_btn_rename, "kajo-tool-btn");
    g_signal_connect(self->insp_btn_rename, "clicked", G_CALLBACK(on_btn_rename_clicked), self);

    self->insp_btn_trash = gtk_button_new_with_label("MOVE TO TRASH");
    gtk_widget_add_css_class(self->insp_btn_trash, "flat");
    gtk_widget_add_css_class(self->insp_btn_trash, "kajo-btn-danger");
    g_signal_connect(self->insp_btn_trash, "clicked", G_CALLBACK(on_btn_trash_clicked), self);

    gtk_box_append(GTK_BOX(actions_vbox), self->insp_btn_quicklook);
    gtk_box_append(GTK_BOX(actions_vbox), self->insp_btn_open);
    gtk_box_append(GTK_BOX(actions_vbox), self->insp_btn_exec);
    gtk_box_append(GTK_BOX(actions_vbox), btn_term);
    gtk_box_append(GTK_BOX(actions_vbox), self->insp_btn_rename);
    gtk_box_append(GTK_BOX(actions_vbox), self->insp_btn_trash);

    gtk_box_append(GTK_BOX(body), actions_vbox);
    gtk_box_append(GTK_BOX(card), body);

    gtk_box_append(GTK_BOX(self->inspector_box), card);
}

/* ─── Quick Look Modal Overlay Construction ─── */

void
kajo_ql_update_layout(KajoQuickLook *self)
{
    if (!self || !self->ql_card)
        return;

    int win_w = 0;
    int win_h = 0;
    GtkNative *native = self->overlay ? gtk_widget_get_native(GTK_WIDGET(self->overlay)) : NULL;
    GdkSurface *surface = native ? gtk_native_get_surface(native) : NULL;
    if (surface) {
        win_w = gdk_surface_get_width(surface);
        win_h = gdk_surface_get_height(surface);
    }
    if (win_w <= 0 && self->overlay)
        win_w = gtk_widget_get_width(GTK_WIDGET(self->overlay));
    if (win_h <= 0 && self->overlay)
        win_h = gtk_widget_get_height(GTK_WIDGET(self->overlay));

    if (win_w <= 0) win_w = 800;
    if (win_h <= 0) win_h = 540;

    int margin_x = (win_w < 640) ? 16 : 32;
    int margin_y = (win_h < 520) ? 16 : 32;
    int card_w = CLAMP(win_w - margin_x * 2, 260, 800);
    int card_h = CLAMP(win_h - margin_y * 2, 240, 540);
    gtk_widget_set_size_request(self->ql_card, card_w, card_h);

    gboolean compact = (card_w < 580);
    if (compact != self->ql_compact) {
        self->ql_compact = compact;
        if (self->ql_btn_prev)
            gtk_button_set_label(GTK_BUTTON(self->ql_btn_prev), compact ? "←" : "← PREV ITEM");
        if (self->ql_btn_next)
            gtk_button_set_label(GTK_BUTTON(self->ql_btn_next), compact ? "→" : "NEXT ITEM →");
        if (self->ql_btn_open)
            gtk_button_set_label(GTK_BUTTON(self->ql_btn_open), compact ? "↗ OPEN" : "↗ OPEN IN DEFAULT APP (⏎)");
        if (self->ql_footer_mtime_lbl)
            gtk_widget_set_visible(self->ql_footer_mtime_lbl, !compact);
        if (self->ql_pdf_prev_btn)
            gtk_button_set_label(GTK_BUTTON(self->ql_pdf_prev_btn), compact ? "‹ PREV" : "‹ PREV PAGE");
        if (self->ql_pdf_next_btn)
            gtk_button_set_label(GTK_BUTTON(self->ql_pdf_next_btn), compact ? "NEXT ›" : "NEXT PAGE ›");
    }
}

static void
on_ql_surface_size_changed(GdkSurface *surface G_GNUC_UNUSED,
                           GParamSpec *pspec G_GNUC_UNUSED,
                           gpointer user_data)
{
    kajo_ql_update_layout(user_data);
}

void
kajo_ql_ensure_surface_watch(KajoQuickLook *self)
{
    if (!self || !self->overlay)
        return;

    GtkNative *native = gtk_widget_get_native(GTK_WIDGET(self->overlay));
    GdkSurface *surface = native ? gtk_native_get_surface(native) : NULL;
    if (!surface)
        return;

    g_autoptr(GdkSurface) prev = g_weak_ref_get(&self->ql_surface_ref);
    if (prev == surface)
        return;

    if (prev) {
        if (self->ql_surf_w_id > 0)
            g_signal_handler_disconnect(prev, self->ql_surf_w_id);
        if (self->ql_surf_h_id > 0)
            g_signal_handler_disconnect(prev, self->ql_surf_h_id);
        self->ql_surf_w_id = 0;
        self->ql_surf_h_id = 0;
    }

    g_weak_ref_set(&self->ql_surface_ref, surface);
    self->ql_surf_w_id = g_signal_connect(surface, "notify::width", G_CALLBACK(on_ql_surface_size_changed), self);
    self->ql_surf_h_id = g_signal_connect(surface, "notify::height", G_CALLBACK(on_ql_surface_size_changed), self);
}

static void
on_ql_backdrop_realize(GtkWidget *widget G_GNUC_UNUSED, gpointer user_data)
{
    KajoQuickLook *self = user_data;
    kajo_ql_ensure_surface_watch(self);
    kajo_ql_update_layout(self);
}

static void
build_quicklook_overlay_ui(KajoQuickLook *self)
{
    if (!self->overlay) return;

    self->ql_backdrop = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(self->ql_backdrop, "files-quicklook-backdrop");
    gtk_widget_set_hexpand(self->ql_backdrop, TRUE);
    gtk_widget_set_vexpand(self->ql_backdrop, TRUE);
    gtk_widget_set_visible(self->ql_backdrop, FALSE);
    g_signal_connect(self->ql_backdrop, "realize", G_CALLBACK(on_ql_backdrop_realize), self);

    self->ql_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(self->ql_card, "shell-popover-card");
    gtk_widget_add_css_class(self->ql_card, "files-quicklook-card");
    gtk_widget_set_halign(self->ql_card, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(self->ql_card, GTK_ALIGN_CENTER);
    gtk_widget_set_vexpand(self->ql_card, TRUE);

    /* Zone 1: Header */
    GtkWidget *hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_add_css_class(hdr, "shell-popover-header");

    self->ql_title_lbl = gtk_label_new("QUICK LOOK");
    gtk_widget_add_css_class(self->ql_title_lbl, "heading");
    gtk_widget_set_halign(self->ql_title_lbl, GTK_ALIGN_FILL);
    gtk_label_set_xalign(GTK_LABEL(self->ql_title_lbl), 0.0f);
    gtk_widget_set_hexpand(self->ql_title_lbl, TRUE);
    gtk_label_set_ellipsize(GTK_LABEL(self->ql_title_lbl), PANGO_ELLIPSIZE_MIDDLE);

    self->ql_badge_lbl = gtk_label_new("");
    gtk_widget_add_css_class(self->ql_badge_lbl, "shell-popover-badge");
    gtk_widget_set_halign(self->ql_badge_lbl, GTK_ALIGN_END);
    gtk_label_set_ellipsize(GTK_LABEL(self->ql_badge_lbl), PANGO_ELLIPSIZE_END);

    GtkWidget *btn_close = gtk_button_new_with_label("✕");
    gtk_widget_add_css_class(btn_close, "kajo-close-btn");
    g_signal_connect(btn_close, "clicked", G_CALLBACK(on_ql_close_clicked), self);

    gtk_box_append(GTK_BOX(hdr), self->ql_title_lbl);
    gtk_box_append(GTK_BOX(hdr), self->ql_badge_lbl);
    gtk_box_append(GTK_BOX(hdr), btn_close);
    gtk_box_append(GTK_BOX(self->ql_card), hdr);

    /* Zone 2: Body Stack */
    self->ql_stack = gtk_stack_new();
    gtk_stack_set_hhomogeneous(GTK_STACK(self->ql_stack), FALSE);
    gtk_stack_set_transition_type(GTK_STACK(self->ql_stack), GTK_STACK_TRANSITION_TYPE_CROSSFADE);
    gtk_widget_set_hexpand(self->ql_stack, TRUE);
    gtk_widget_set_vexpand(self->ql_stack, TRUE);

    /* Page A: Image Preview */
    GtkWidget *img_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_add_css_class(img_page, "shell-popover-body");
    self->ql_picture = gtk_picture_new();
    gtk_picture_set_content_fit(GTK_PICTURE(self->ql_picture), GTK_CONTENT_FIT_CONTAIN);
    gtk_widget_set_hexpand(self->ql_picture, TRUE);
    gtk_widget_set_vexpand(self->ql_picture, TRUE);
    self->ql_img_info_lbl = gtk_label_new("");
    gtk_widget_add_css_class(self->ql_img_info_lbl, "shell-popover-subtitle");
    gtk_widget_set_halign(self->ql_img_info_lbl, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(img_page), self->ql_picture);
    gtk_box_append(GTK_BOX(img_page), self->ql_img_info_lbl);
    gtk_stack_add_named(GTK_STACK(self->ql_stack), img_page, "image");

    /* Page B: PDF Document Preview (Poppler) */
    GtkWidget *pdf_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_add_css_class(pdf_page, "shell-popover-body");
    self->ql_pdf_picture = gtk_picture_new();
    gtk_picture_set_content_fit(GTK_PICTURE(self->ql_pdf_picture), GTK_CONTENT_FIT_CONTAIN);
    gtk_widget_set_hexpand(self->ql_pdf_picture, TRUE);
    gtk_widget_set_vexpand(self->ql_pdf_picture, TRUE);

    GtkWidget *pdf_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_halign(pdf_bar, GTK_ALIGN_CENTER);
    self->ql_pdf_prev_btn = gtk_button_new_with_label("‹ PREV PAGE");
    gtk_widget_add_css_class(self->ql_pdf_prev_btn, "flat");
    g_signal_connect(self->ql_pdf_prev_btn, "clicked", G_CALLBACK(on_pdf_prev_page_clicked), self);

    self->ql_pdf_page_lbl = gtk_label_new("PAGE 1 / 1");
    gtk_widget_add_css_class(self->ql_pdf_page_lbl, "shell-popover-badge");
    gtk_label_set_ellipsize(GTK_LABEL(self->ql_pdf_page_lbl), PANGO_ELLIPSIZE_END);

    self->ql_pdf_next_btn = gtk_button_new_with_label("NEXT PAGE ›");
    gtk_widget_add_css_class(self->ql_pdf_next_btn, "flat");
    g_signal_connect(self->ql_pdf_next_btn, "clicked", G_CALLBACK(on_pdf_next_page_clicked), self);

    gtk_box_append(GTK_BOX(pdf_bar), self->ql_pdf_prev_btn);
    gtk_box_append(GTK_BOX(pdf_bar), self->ql_pdf_page_lbl);
    gtk_box_append(GTK_BOX(pdf_bar), self->ql_pdf_next_btn);

    gtk_box_append(GTK_BOX(pdf_page), self->ql_pdf_picture);
    gtk_box_append(GTK_BOX(pdf_page), pdf_bar);
    gtk_stack_add_named(GTK_STACK(self->ql_stack), pdf_page, "pdf");

    /* Page C: Audio / Video Preview (libmpv + GtkGLArea, initialized lazily) */
    self->ql_media_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(self->ql_media_page, "shell-popover-body");

    GtkWidget *media_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(media_bar, "shell-popover-header");
    gtk_widget_set_valign(media_bar, GTK_ALIGN_CENTER);

    self->ql_media_play_btn = gtk_button_new_with_label("▶");
    gtk_widget_add_css_class(self->ql_media_play_btn, "flat");
    gtk_widget_add_css_class(self->ql_media_play_btn, "kajo-tool-btn");
    gtk_widget_set_valign(self->ql_media_play_btn, GTK_ALIGN_CENTER);
    g_signal_connect(self->ql_media_play_btn, "clicked", G_CALLBACK(on_ql_media_play_clicked), self);

    self->ql_media_seek_scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0.0, 1.0, 0.005);
    gtk_scale_set_draw_value(GTK_SCALE(self->ql_media_seek_scale), FALSE);
    gtk_widget_set_hexpand(self->ql_media_seek_scale, TRUE);
    gtk_widget_set_valign(self->ql_media_seek_scale, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(self->ql_media_seek_scale, "player-seek-scale");
    g_signal_connect(self->ql_media_seek_scale, "value-changed", G_CALLBACK(on_ql_media_seek_value_changed), self);

    self->ql_media_time_lbl = gtk_label_new("00:00 / 00:00");
    gtk_widget_add_css_class(self->ql_media_time_lbl, "shell-popover-badge");
    gtk_widget_set_valign(self->ql_media_time_lbl, GTK_ALIGN_CENTER);

    gtk_box_append(GTK_BOX(media_bar), self->ql_media_play_btn);
    gtk_box_append(GTK_BOX(media_bar), self->ql_media_seek_scale);
    gtk_box_append(GTK_BOX(media_bar), self->ql_media_time_lbl);
    gtk_box_append(GTK_BOX(self->ql_media_page), media_bar);

    gtk_stack_add_named(GTK_STACK(self->ql_stack), self->ql_media_page, "media");

    /* Page D: Text / Code Preview */
    GtkWidget *text_scroll = gtk_scrolled_window_new();
    gtk_widget_set_hexpand(text_scroll, TRUE);
    gtk_widget_set_vexpand(text_scroll, TRUE);
    self->ql_text_view = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(self->ql_text_view), FALSE);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(self->ql_text_view), FALSE);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(self->ql_text_view), TRUE);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(self->ql_text_view), 14);
    gtk_text_view_set_right_margin(GTK_TEXT_VIEW(self->ql_text_view), 14);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(self->ql_text_view), 12);
    gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(self->ql_text_view), 12);
    gtk_widget_add_css_class(self->ql_text_view, "files-quicklook-textview");
    self->ql_text_buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(self->ql_text_view));
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(text_scroll), self->ql_text_view);
    gtk_stack_add_named(GTK_STACK(self->ql_stack), text_scroll, "text");

    /* Page E: Directory / Archive Contents Preview */
    GtkWidget *folder_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_add_css_class(folder_page, "shell-popover-body");
    self->ql_folder_summary_lbl = gtk_label_new("Loading contents...");
    gtk_widget_add_css_class(self->ql_folder_summary_lbl, "heading");
    gtk_widget_set_halign(self->ql_folder_summary_lbl, GTK_ALIGN_FILL);
    gtk_label_set_xalign(GTK_LABEL(self->ql_folder_summary_lbl), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(self->ql_folder_summary_lbl), PANGO_ELLIPSIZE_END);
    GtkWidget *folder_scroll = gtk_scrolled_window_new();
    gtk_widget_set_vexpand(folder_scroll, TRUE);
    self->ql_folder_list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(folder_scroll), self->ql_folder_list);
    gtk_box_append(GTK_BOX(folder_page), self->ql_folder_summary_lbl);
    gtk_box_append(GTK_BOX(folder_page), folder_scroll);
    gtk_stack_add_named(GTK_STACK(self->ql_stack), folder_page, "folder");

    /* Page F: Binary Metadata Preview */
    GtkWidget *info_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 16);
    gtk_widget_add_css_class(info_page, "shell-popover-body");
    gtk_widget_set_valign(info_page, GTK_ALIGN_CENTER);
    gtk_widget_set_halign(info_page, GTK_ALIGN_CENTER);
    self->ql_info_icon = gtk_image_new_from_icon_name("text-x-generic");
    gtk_image_set_pixel_size(GTK_IMAGE(self->ql_info_icon), 80);
    self->ql_info_details_lbl = gtk_label_new("");
    gtk_widget_add_css_class(self->ql_info_details_lbl, "files-quicklook-meta");
    gtk_label_set_selectable(GTK_LABEL(self->ql_info_details_lbl), TRUE);
    gtk_label_set_wrap(GTK_LABEL(self->ql_info_details_lbl), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(self->ql_info_details_lbl), PANGO_WRAP_WORD_CHAR);
    gtk_box_append(GTK_BOX(info_page), self->ql_info_icon);
    gtk_box_append(GTK_BOX(info_page), self->ql_info_details_lbl);
    gtk_stack_add_named(GTK_STACK(self->ql_stack), info_page, "info");

    gtk_box_append(GTK_BOX(self->ql_card), self->ql_stack);

    /* Zone 3: Footer */
    GtkWidget *ftr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(ftr, "shell-popover-footer");

    self->ql_btn_prev = gtk_button_new_with_label("← PREV ITEM");
    gtk_widget_add_css_class(self->ql_btn_prev, "flat");
    gtk_widget_set_tooltip_text(self->ql_btn_prev, "Previous Item");
    g_signal_connect(self->ql_btn_prev, "clicked", G_CALLBACK(on_ql_prev_clicked), self);

    self->ql_btn_next = gtk_button_new_with_label("NEXT ITEM →");
    gtk_widget_add_css_class(self->ql_btn_next, "flat");
    gtk_widget_set_tooltip_text(self->ql_btn_next, "Next Item");
    g_signal_connect(self->ql_btn_next, "clicked", G_CALLBACK(on_ql_next_clicked), self);

    self->ql_footer_mtime_lbl = gtk_label_new("");
    gtk_widget_add_css_class(self->ql_footer_mtime_lbl, "shell-popover-subtitle");
    gtk_widget_set_hexpand(self->ql_footer_mtime_lbl, TRUE);
    gtk_widget_set_halign(self->ql_footer_mtime_lbl, GTK_ALIGN_CENTER);
    gtk_label_set_ellipsize(GTK_LABEL(self->ql_footer_mtime_lbl), PANGO_ELLIPSIZE_END);

    self->ql_btn_open = gtk_button_new_with_label("↗ OPEN IN DEFAULT APP (⏎)");
    gtk_widget_add_css_class(self->ql_btn_open, "files-accent-btn");
    gtk_widget_set_halign(self->ql_btn_open, GTK_ALIGN_END);
    gtk_widget_set_tooltip_text(self->ql_btn_open, "Open in Default Application (Enter)");
    g_signal_connect(self->ql_btn_open, "clicked", G_CALLBACK(on_btn_open_clicked), self);

    gtk_box_append(GTK_BOX(ftr), self->ql_btn_prev);
    gtk_box_append(GTK_BOX(ftr), self->ql_btn_next);
    gtk_box_append(GTK_BOX(ftr), self->ql_footer_mtime_lbl);
    gtk_box_append(GTK_BOX(ftr), self->ql_btn_open);

    gtk_box_append(GTK_BOX(self->ql_card), ftr);
    gtk_box_append(GTK_BOX(self->ql_backdrop), self->ql_card);

    gtk_overlay_add_overlay(self->overlay, self->ql_backdrop);
}

KajoQuickLook *
kajo_quicklook_new(GtkOverlay *parent_overlay,
                   GtkWidget *inspector_container,
                   KajoQuickLookActionCallback action_cb,
                   gpointer user_data)
{
    KajoQuickLook *self = g_new0(KajoQuickLook, 1);
    self->alive = kajo_alive_token_new(self);
    g_weak_ref_init(&self->ql_surface_ref, NULL);
    self->overlay = parent_overlay;
    self->inspector_box = inspector_container;
    self->action_cb = action_cb;
    self->user_data = user_data;

    build_inspector_ui(self);
    build_quicklook_overlay_ui(self);

    return self;
}

void
kajo_quicklook_detach(KajoQuickLook *self)
{
    if (!self) return;
    kajo_alive_token_invalidate(self->alive);
    g_clear_pointer(&self->alive, kajo_alive_token_unref);
    g_autoptr(GdkSurface) surface = g_weak_ref_get(&self->ql_surface_ref);
    if (surface) {
        if (self->ql_surf_w_id > 0) {
            g_signal_handler_disconnect(surface, self->ql_surf_w_id);
            self->ql_surf_w_id = 0;
        }
        if (self->ql_surf_h_id > 0) {
            g_signal_handler_disconnect(surface, self->ql_surf_h_id);
            self->ql_surf_h_id = 0;
        }
    }
    g_weak_ref_set(&self->ql_surface_ref, NULL);
    self->preview_gen++;
    self->pdf_page_gen++;
    self->insp_thumb_gen++;
    if (self->preview_cancel) {
        g_cancellable_cancel(self->preview_cancel);
        g_clear_object(&self->preview_cancel);
    }
    if (self->pdf_page_cancel) {
        g_cancellable_cancel(self->pdf_page_cancel);
        g_clear_object(&self->pdf_page_cancel);
    }
    if (self->insp_thumb_cancel) {
        g_cancellable_cancel(self->insp_thumb_cancel);
        g_clear_object(&self->insp_thumb_cancel);
    }
    kajo_ql_cancel_media_idle_teardown(self);
    kajo_ql_stop_media_playback(self);
    kajo_player_mpv_detach(self->ql_mpv);
    if (self->inspector_box) {
        kajo_widget_disconnect_tree_by_data(self->inspector_box, self);
    }
    if (self->ql_backdrop) {
        kajo_widget_disconnect_tree_by_data(self->ql_backdrop, self);
    }
    self->overlay = NULL;
    self->inspector_box = NULL;
    self->insp_preview_stack = NULL;
    self->insp_picture = NULL;
    self->insp_icon = NULL;
    self->insp_title_lbl = NULL;
    self->insp_type_badge = NULL;
    self->insp_size_lbl = NULL;
    self->insp_mtime_lbl = NULL;
    self->insp_perms_lbl = NULL;
    self->insp_mime_lbl = NULL;
    self->insp_extra_lbl = NULL;
    self->insp_btn_quicklook = NULL;
    self->insp_btn_open = NULL;
    self->insp_btn_exec = NULL;
    self->insp_btn_rename = NULL;
    self->insp_btn_trash = NULL;
    self->ql_backdrop = NULL;
    self->ql_card = NULL;
    self->ql_title_lbl = NULL;
    self->ql_badge_lbl = NULL;
    self->ql_stack = NULL;
    self->ql_picture = NULL;
    self->ql_img_info_lbl = NULL;
    self->ql_pdf_picture = NULL;
    self->ql_pdf_page_lbl = NULL;
    self->ql_pdf_prev_btn = NULL;
    self->ql_pdf_next_btn = NULL;
    self->ql_media_page = NULL;
    self->ql_gl_area = NULL;
    self->ql_media_play_btn = NULL;
    self->ql_media_seek_scale = NULL;
    self->ql_media_time_lbl = NULL;
    self->ql_text_view = NULL;
    self->ql_text_buf = NULL;
    self->ql_folder_summary_lbl = NULL;
    self->ql_folder_list = NULL;
    self->ql_info_icon = NULL;
    self->ql_info_details_lbl = NULL;
    self->ql_btn_prev = NULL;
    self->ql_btn_next = NULL;
    self->ql_btn_open = NULL;
    self->ql_footer_mtime_lbl = NULL;
}

void
kajo_quicklook_free(KajoQuickLook *self)
{
    if (!self) return;
    kajo_quicklook_detach(self);
    g_weak_ref_clear(&self->ql_surface_ref);
    g_clear_pointer(&self->ql_mpv, kajo_player_mpv_free);
    self->ql_gl_area = NULL;
    g_clear_object(&self->pdf_doc);
    g_clear_object(&self->current_item);
    g_clear_object(&self->current_dir);
    g_free(self);
}
