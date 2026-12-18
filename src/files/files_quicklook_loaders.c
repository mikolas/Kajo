#include "files_quicklook_private.h"
#include "files_ops.h"
#include "../common/pdf_render.h"
#include <cairo.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <string.h>

/* ─── Async Quick Look Content Loaders ─── */

typedef struct {
    char *type_desc;
    char *size_str;
} QuickLookImageTaskData;

static void
quicklook_image_task_data_free(gpointer data)
{
    QuickLookImageTaskData *d = data;
    if (!d)
        return;
    g_free(d->type_desc);
    g_free(d->size_str);
    g_free(d);
}

static void
ql_image_decode_thread_cb(GTask *task,
                          gpointer source_object,
                          gpointer task_data G_GNUC_UNUSED,
                          GCancellable *cancellable)
{
    GFile *file = G_FILE(source_object);
    GError *err = NULL;

    if (g_cancellable_set_error_if_cancelled(cancellable, &err)) {
        g_task_return_error(task, err);
        return;
    }

    GdkTexture *tex = gdk_texture_new_from_file(file, &err);
    if (!tex) {
        g_task_return_error(
            task,
            err ? err : g_error_new_literal(G_IO_ERROR, G_IO_ERROR_FAILED, "Image decode failed")
        );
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
on_ql_image_ready(GObject *source G_GNUC_UNUSED,
                  GAsyncResult *res,
                  gpointer user_data)
{
    KajoQlGenCtx *ctx = user_data;
    KajoQuickLook *self = kajo_alive_token_get(ctx->alive);
    guint64 gen = ctx->gen;
    kajo_ql_gen_ctx_free(ctx);

    g_autoptr(GError) error = NULL;
    g_autoptr(GdkTexture) tex = g_task_propagate_pointer(G_TASK(res), &error);
    if (!self || gen != self->preview_gen ||
        g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED) ||
        !self->ql_picture || !self->ql_img_info_lbl)
        return;

    const QuickLookImageTaskData *meta = g_task_get_task_data(G_TASK(res));
    const char *type_desc = (meta && meta->type_desc) ? meta->type_desc : "Image";
    const char *size_str = (meta && meta->size_str) ? meta->size_str : "";

    if (tex) {
        gtk_picture_set_paintable(GTK_PICTURE(self->ql_picture), GDK_PAINTABLE(tex));
        g_autofree char *dim = g_strdup_printf(
            "%d × %d px  •  %s  •  %s",
            gdk_texture_get_width(tex),
            gdk_texture_get_height(tex),
            type_desc,
            size_str
        );
        gtk_label_set_text(GTK_LABEL(self->ql_img_info_lbl), dim);
    } else {
        gtk_picture_set_paintable(GTK_PICTURE(self->ql_picture), NULL);
        gtk_label_set_text(GTK_LABEL(self->ql_img_info_lbl), type_desc);
    }
}

static void
on_text_bytes_ready(GObject *source, GAsyncResult *res, gpointer user_data)
{
    KajoQlGenCtx *ctx = user_data;
    KajoQuickLook *self = kajo_alive_token_get(ctx->alive);
    guint64 gen = ctx->gen;
    kajo_ql_gen_ctx_free(ctx);

    g_autoptr(GError) error = NULL;
    g_autoptr(GBytes) bytes = g_input_stream_read_bytes_finish(G_INPUT_STREAM(source), res, &error);
    g_input_stream_close_async(G_INPUT_STREAM(source), G_PRIORITY_DEFAULT, NULL, NULL, NULL);

    if (!self || gen != self->preview_gen || !self->ql_text_buf)
        return;

    if (error) {
        if (!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
            gtk_text_buffer_set_text(self->ql_text_buf, error->message, -1);
        }
        return;
    }

    gsize len = 0;
    const char *raw = bytes ? g_bytes_get_data(bytes, &len) : "";
    if (!raw || len == 0) {
        gtk_text_buffer_set_text(self->ql_text_buf, "/* Empty file (0 bytes) */", -1);
        return;
    }

    g_autofree char *valid_utf8 = g_utf8_make_valid(raw, (gssize)len);
    gtk_text_buffer_set_text(self->ql_text_buf, valid_utf8, -1);
}

static void
on_text_open_ready(GObject *source, GAsyncResult *res, gpointer user_data)
{
    KajoQlGenCtx *ctx = user_data;
    KajoQuickLook *self = kajo_alive_token_get(ctx->alive);
    guint64 gen = ctx->gen;
    kajo_ql_gen_ctx_free(ctx);

    g_autoptr(GError) error = NULL;
    g_autoptr(GFileInputStream) stream = g_file_read_finish(G_FILE(source), res, &error);

    if (!self || gen != self->preview_gen) {
        if (stream)
            g_input_stream_close_async(G_INPUT_STREAM(stream), G_PRIORITY_DEFAULT, NULL, NULL, NULL);
        return;
    }

    if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        if (stream)
            g_input_stream_close_async(G_INPUT_STREAM(stream), G_PRIORITY_DEFAULT, NULL, NULL, NULL);
        return;
    }

    if (!stream) {
        if (self->ql_text_buf)
            gtk_text_buffer_set_text(self->ql_text_buf, error ? error->message : "Unable to read file", -1);
        return;
    }

    g_input_stream_read_bytes_async(
        G_INPUT_STREAM(stream),
        QUICKLOOK_MAX_TEXT_BYTES,
        G_PRIORITY_DEFAULT,
        self->preview_cancel,
        on_text_bytes_ready,
        kajo_ql_gen_ctx_new(self->alive, gen)
    );
}

static void
on_folder_preview_enum_ready(GPtrArray *items, GError *error, gpointer user_data)
{
    KajoQlGenCtx *ctx = user_data;
    KajoQuickLook *self = kajo_alive_token_get(ctx->alive);
    guint64 gen = ctx->gen;
    kajo_ql_gen_ctx_free(ctx);

    if (!self || gen != self->preview_gen) {
        if (items)
            g_ptr_array_unref(items);
        return;
    }
    if (error) {
        if (items)
            g_ptr_array_unref(items);
        if (!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED) && self->ql_folder_summary_lbl)
            gtk_label_set_text(GTK_LABEL(self->ql_folder_summary_lbl), error->message);
        return;
    }

    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(self->ql_folder_list)) != NULL) {
        gtk_box_remove(GTK_BOX(self->ql_folder_list), child);
    }

    guint total = items ? items->len : 0;
    guint dirs = 0, files = 0;
    guint64 total_bytes = 0;

    for (guint i = 0; i < total; i++) {
        KajoFileItem *it = g_ptr_array_index(items, i);
        if (kajo_file_item_is_dir(it))
            dirs++;
        else {
            files++;
            total_bytes += kajo_file_item_get_size(it);
        }
    }

    g_autofree char *size_str = kajo_files_format_size(total_bytes, FALSE);
    g_autofree char *sum = g_strdup_printf(
        "FOLDER CONTENTS: %u ITEMS (%u FOLDERS, %u FILES — %s)",
        total, dirs, files, size_str
    );
    gtk_label_set_text(GTK_LABEL(self->ql_folder_summary_lbl), sum);

    guint limit = MIN(total, 50U);
    for (guint i = 0; i < limit; i++) {
        KajoFileItem *it = g_ptr_array_index(items, i);
        GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
        gtk_widget_add_css_class(row, "widget-row-card");

        GIcon *gicon = kajo_file_item_get_gicon(it);
        GtkWidget *ic = gicon
            ? gtk_image_new_from_gicon(gicon)
            : gtk_image_new_from_icon_name(kajo_file_item_get_icon_name(it));
        gtk_image_set_pixel_size(GTK_IMAGE(ic), 16);

        GtkWidget *nm = gtk_label_new(kajo_file_item_get_display_name(it));
        gtk_widget_set_halign(nm, GTK_ALIGN_START);
        gtk_widget_set_hexpand(nm, TRUE);
        gtk_label_set_ellipsize(GTK_LABEL(nm), PANGO_ELLIPSIZE_END);

        g_autofree char *sz = kajo_file_item_format_subtitle(it);
        GtkWidget *sz_lbl = gtk_label_new(sz);
        gtk_widget_add_css_class(sz_lbl, "shell-popover-subtitle");

        gtk_box_append(GTK_BOX(row), ic);
        gtk_box_append(GTK_BOX(row), nm);
        gtk_box_append(GTK_BOX(row), sz_lbl);
        gtk_box_append(GTK_BOX(self->ql_folder_list), row);
    }

    if (items)
        g_ptr_array_unref(items);
}

static void
populate_quicklook_info_card(KajoQuickLook *self, KajoFileItem *item)
{
    const char *disp = kajo_file_item_get_display_name(item);
    const char *ctype = kajo_file_item_get_content_type(item);
    gboolean is_dir = kajo_file_item_is_dir(item);
    g_autofree char *sz_str = kajo_file_item_format_subtitle(item);
    g_autofree char *mtime_str = kajo_files_format_mtime(kajo_file_item_get_mtime(item));

    gtk_stack_set_visible_child_name(GTK_STACK(self->ql_stack), "info");
    GIcon *ql_gicon = kajo_file_item_get_gicon(item);
    if (ql_gicon)
        gtk_image_set_from_gicon(GTK_IMAGE(self->ql_info_icon), ql_gicon);
    else
        gtk_image_set_from_icon_name(GTK_IMAGE(self->ql_info_icon), kajo_file_item_get_icon_name(item));

    g_autofree char *perms = kajo_files_format_permissions(
        kajo_file_item_get_unix_mode(item),
        is_dir,
        kajo_file_item_is_symlink(item)
    );
    const char *orig_path = kajo_file_item_get_trash_orig_path(item);
    const char *sym_target = kajo_file_item_get_symlink_target(item);

    g_autofree char *details = g_strdup_printf(
        "NAME:         %s\n"
        "TYPE:         %s (%s)\n"
        "EXACT SIZE:   %" G_GUINT64_FORMAT " bytes (%s)\n"
        "MODIFIED:     %s\n"
        "PERMISSIONS:  %s\n"
        "URI:          %s%s%s%s%s",
        disp,
        kajo_file_item_get_type_description(item),
        ctype,
        kajo_file_item_get_size(item),
        sz_str,
        mtime_str,
        perms,
        kajo_file_item_get_uri(item),
        sym_target ? "\nSYMLINK TO:   " : "",
        sym_target ? sym_target : "",
        orig_path ? "\nTRASH ORIGIN: " : "",
        orig_path ? orig_path : ""
    );
    gtk_label_set_text(GTK_LABEL(self->ql_info_details_lbl), details);
}

typedef struct {
    PopplerDocument *doc;
    int              n_pages;
    GdkTexture      *first_page_tex;
} QlPdfOpenResult;

static void
ql_pdf_open_result_free(gpointer data)
{
    QlPdfOpenResult *r = data;
    if (!r) return;
    g_clear_object(&r->doc);
    g_clear_object(&r->first_page_tex);
    g_free(r);
}

static void
ql_pdf_open_thread_cb(GTask *task,
                      gpointer source_object,
                      gpointer task_data G_GNUC_UNUSED,
                      GCancellable *cancellable)
{
    GFile *file = G_FILE(source_object);
    GError *err = NULL;

    if (g_cancellable_set_error_if_cancelled(cancellable, &err)) {
        g_task_return_error(task, err);
        return;
    }

    PopplerDocument *doc = poppler_document_new_from_gfile(file, NULL, cancellable, &err);
    if (!doc) {
        g_task_return_error(task, err ? err : g_error_new_literal(G_IO_ERROR, G_IO_ERROR_FAILED, "PDF open failed"));
        return;
    }

    int n_pages = poppler_document_get_n_pages(doc);
    GdkTexture *tex = (n_pages > 0) ? kajo_pdf_render_page_texture(doc, 0, 720) : NULL;

    if (g_cancellable_set_error_if_cancelled(cancellable, &err)) {
        g_clear_object(&tex);
        g_object_unref(doc);
        g_task_return_error(task, err);
        return;
    }

    QlPdfOpenResult *out = g_new0(QlPdfOpenResult, 1);
    out->doc = doc;
    out->n_pages = n_pages;
    out->first_page_tex = tex;
    g_task_return_pointer(task, out, ql_pdf_open_result_free);
}

static void
on_ql_pdf_open_ready(GObject *source G_GNUC_UNUSED,
                     GAsyncResult *res,
                     gpointer user_data)
{
    KajoQlGenCtx *ctx = user_data;
    KajoQuickLook *self = kajo_alive_token_get(ctx->alive);
    guint64 gen = ctx->gen;
    kajo_ql_gen_ctx_free(ctx);

    g_autoptr(GError) error = NULL;
    QlPdfOpenResult *out = g_task_propagate_pointer(G_TASK(res), &error);
    if (!self || gen != self->preview_gen ||
        g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        ql_pdf_open_result_free(out);
        return;
    }

    if (!out || !out->doc) {
        ql_pdf_open_result_free(out);
        if (self->current_item)
            populate_quicklook_info_card(self, self->current_item);
        return;
    }

    g_clear_object(&self->pdf_doc);
    self->pdf_doc = g_steal_pointer(&out->doc);
    self->pdf_n_pages = out->n_pages;
    self->pdf_page_idx = 0;

    if (self->ql_pdf_picture && out->first_page_tex)
        gtk_picture_set_paintable(GTK_PICTURE(self->ql_pdf_picture), GDK_PAINTABLE(out->first_page_tex));

    g_autofree char *pg_txt = g_strdup_printf(
        "PDF DOCUMENT  •  PAGE %d / %d",
        self->pdf_n_pages > 0 ? 1 : 0,
        self->pdf_n_pages
    );
    if (self->ql_pdf_page_lbl)
        gtk_label_set_text(GTK_LABEL(self->ql_pdf_page_lbl), pg_txt);
    if (self->ql_pdf_prev_btn)
        gtk_widget_set_sensitive(self->ql_pdf_prev_btn, FALSE);
    if (self->ql_pdf_next_btn)
        gtk_widget_set_sensitive(self->ql_pdf_next_btn, self->pdf_n_pages > 1);

    ql_pdf_open_result_free(out);
}

static void
populate_quicklook_modal_file(KajoQuickLook *self, KajoFileItem *item, GFile *file)
{
    const char *name = kajo_file_item_get_name(item);
    const char *ctype = kajo_file_item_get_content_type(item);
    gboolean is_dir = kajo_file_item_is_dir(item);
    gboolean is_media = (!is_dir && ctype &&
                         (g_str_has_prefix(ctype, "video/") || g_str_has_prefix(ctype, "audio/")));
    g_autofree char *sz_str = kajo_files_format_size(kajo_file_item_get_size(item), is_dir);

    /* 2. PDF Document Preview (Async Poppler off main thread) */
    if ((ctype && g_strcmp0(ctype, "application/pdf") == 0) ||
        (name && g_str_has_suffix(name, ".pdf"))) {
        gtk_stack_set_visible_child_name(GTK_STACK(self->ql_stack), "pdf");
        if (self->ql_pdf_page_lbl)
            gtk_label_set_text(GTK_LABEL(self->ql_pdf_page_lbl), "Loading PDF...");
        if (self->ql_pdf_prev_btn)
            gtk_widget_set_sensitive(self->ql_pdf_prev_btn, FALSE);
        if (self->ql_pdf_next_btn)
            gtk_widget_set_sensitive(self->ql_pdf_next_btn, FALSE);

        g_autoptr(GTask) task = g_task_new(file, self->preview_cancel, on_ql_pdf_open_ready,
                                           kajo_ql_gen_ctx_new(self->alive, self->preview_gen));
        g_task_run_in_thread(task, ql_pdf_open_thread_cb);
        return;
    }

    /* 3. Image Preview (single async off-thread decode) */
    if (ctype && g_str_has_prefix(ctype, "image/")) {
        gtk_stack_set_visible_child_name(GTK_STACK(self->ql_stack), "image");
        gtk_label_set_text(GTK_LABEL(self->ql_img_info_lbl), "Loading image...");

        QuickLookImageTaskData *meta = g_new0(QuickLookImageTaskData, 1);
        meta->type_desc = g_strdup(kajo_file_item_get_type_description(item));
        meta->size_str = g_strdup(sz_str);

        g_autoptr(GTask) task = g_task_new(file, self->preview_cancel, on_ql_image_ready,
                                           kajo_ql_gen_ctx_new(self->alive, self->preview_gen));
        g_task_set_task_data(task, meta, quicklook_image_task_data_free);
        g_task_run_in_thread(task, ql_image_decode_thread_cb);
        return;
    }

    /* 4. Audio & Video Preview (lazy libmpv + GtkGLArea) */
    if (is_media) {
        kajo_ql_cancel_media_idle_teardown(self);
        gtk_stack_set_visible_child_name(GTK_STACK(self->ql_stack), "media");
        if (kajo_ql_ensure_mpv(self)) {
            kajo_player_mpv_load_file(self->ql_mpv, file);
        }
        return;
    }

    /* 5. Archive Preview (libarchive) */
    if (kajo_files_is_archive(ctype, name) && kajo_ql_populate_archive_preview(self, file)) {
        return;
    }

    /* 6. Text / Code Preview */
    if (kajo_files_is_text_or_code(ctype, name)) {
        gtk_stack_set_visible_child_name(GTK_STACK(self->ql_stack), "text");
        gtk_text_buffer_set_text(self->ql_text_buf, "Loading preview...", -1);
        g_file_read_async(file, G_PRIORITY_DEFAULT, self->preview_cancel, on_text_open_ready,
                          kajo_ql_gen_ctx_new(self->alive, self->preview_gen));
        return;
    }

    /* 7. Fallback: Rich Metadata Card */
    populate_quicklook_info_card(self, item);
}

static void
on_ql_archive_temp_ready(GFile *temp_file, GError *error, gpointer user_data)
{
    KajoQlGenCtx *ctx = user_data;
    KajoQuickLook *self = kajo_alive_token_get(ctx->alive);
    guint64 gen = ctx->gen;
    kajo_ql_gen_ctx_free(ctx);

    if (!self || gen != self->preview_gen)
        return;

    if (error && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        return;

    if (!self->current_item)
        return;

    if (temp_file && !error) {
        populate_quicklook_modal_file(self, self->current_item, temp_file);
    } else {
        kajo_ql_stop_media_playback(self);
        kajo_ql_schedule_media_idle_teardown(self);
        populate_quicklook_info_card(self, self->current_item);
    }
}

static void
populate_quicklook_modal(KajoQuickLook *self)
{
    if (!self || !self->current_item) return;

    KajoFileItem *item = self->current_item;
    GFile *file = kajo_file_item_get_file(item);
    const char *disp = kajo_file_item_get_display_name(item);
    const char *ctype = kajo_file_item_get_content_type(item);
    gboolean is_dir = kajo_file_item_is_dir(item);
    gboolean is_media = (!is_dir && ctype &&
                         (g_str_has_prefix(ctype, "video/") || g_str_has_prefix(ctype, "audio/")));

    if (is_media) {
        kajo_ql_cancel_media_idle_teardown(self);
    } else {
        kajo_ql_stop_media_playback(self);
        kajo_ql_schedule_media_idle_teardown(self);
    }

    if (self->preview_cancel) {
        g_cancellable_cancel(self->preview_cancel);
        g_clear_object(&self->preview_cancel);
    }
    self->preview_cancel = g_cancellable_new();
    self->preview_gen++;

    kajo_ql_clear_preview_state(self);

    g_autofree char *hdr_title = g_strdup_printf("QUICK LOOK // %s", disp);
    gtk_label_set_text(GTK_LABEL(self->ql_title_lbl), hdr_title);

    g_autofree char *sz_str = kajo_files_format_size(kajo_file_item_get_size(item), is_dir);
    g_autofree char *badge = g_strdup_printf("[ %s | %s ]", ctype, sz_str);
    gtk_label_set_text(GTK_LABEL(self->ql_badge_lbl), badge);

    g_autofree char *mtime_str = kajo_files_format_mtime(kajo_file_item_get_mtime(item));
    g_autofree char *ftr_mtime = g_strdup_printf("MODIFIED: %s", mtime_str);
    gtk_label_set_text(GTK_LABEL(self->ql_footer_mtime_lbl), ftr_mtime);

    /* 1. Directory Preview */
    if (is_dir) {
        gtk_stack_set_visible_child_name(GTK_STACK(self->ql_stack), "folder");
        gtk_label_set_text(GTK_LABEL(self->ql_folder_summary_lbl), "Scanning folder...");
        kajo_files_enumerate_async(file, self->preview_cancel, on_folder_preview_enum_ready,
                                   kajo_ql_gen_ctx_new(self->alive, self->preview_gen));
        return;
    }

    /* 1b. File inside archive:// -> extract to temp cache before previewing */
    const char *item_uri = kajo_file_item_get_uri(item);
    if (item_uri && kajo_files_parse_archive_uri(item_uri, NULL, NULL)) {
        gtk_stack_set_visible_child_name(GTK_STACK(self->ql_stack), "text");
        gtk_text_buffer_set_text(self->ql_text_buf, "Extracting entry for preview...", -1);
        kajo_files_op_extract_entry_to_temp_async(
            item_uri,
            self->preview_cancel,
            on_ql_archive_temp_ready,
            kajo_ql_gen_ctx_new(self->alive, self->preview_gen)
        );
        return;
    }

    populate_quicklook_modal_file(self, item, file);
}

/* ─── Public API ─── */

static GdkTexture *
pixbuf_to_memory_texture(GdkPixbuf *pixbuf)
{
    if (!pixbuf)
        return NULL;
    if (gdk_pixbuf_get_colorspace(pixbuf) != GDK_COLORSPACE_RGB ||
        gdk_pixbuf_get_bits_per_sample(pixbuf) != 8)
        return NULL;

    int w = gdk_pixbuf_get_width(pixbuf);
    int h = gdk_pixbuf_get_height(pixbuf);
    int stride = gdk_pixbuf_get_rowstride(pixbuf);
    if (w <= 0 || h <= 0 || stride <= 0)
        return NULL;

    GdkMemoryFormat fmt = gdk_pixbuf_get_has_alpha(pixbuf)
        ? GDK_MEMORY_R8G8B8A8
        : GDK_MEMORY_R8G8B8;

    const guchar *pixels = gdk_pixbuf_read_pixels(pixbuf);
    gsize byte_len = gdk_pixbuf_get_byte_length(pixbuf);
    g_autoptr(GBytes) bytes = g_bytes_new(pixels, byte_len);
    return gdk_memory_texture_new(w, h, fmt, bytes, (gsize)stride);
}

static void
insp_image_thumb_thread_cb(GTask *task,
                           gpointer source_object,
                           gpointer task_data,
                           GCancellable *cancellable)
{
    GFile *file = G_FILE(source_object);
    int max_px = CLAMP(GPOINTER_TO_INT(task_data), QUICKLOOK_INSP_THUMB_BASE_PX, QUICKLOOK_INSP_THUMB_BASE_PX * 2);
    GError *err = NULL;

    if (g_cancellable_set_error_if_cancelled(cancellable, &err)) {
        g_task_return_error(task, err);
        return;
    }

    g_autofree char *local_path = g_file_get_path(file);
    GdkTexture *tex = NULL;

    if (local_path) {
        int src_w = 0;
        int src_h = 0;
        g_autoptr(GdkPixbuf) pb = NULL;
        g_autoptr(GError) pb_err = NULL;

        if (gdk_pixbuf_get_file_info(local_path, &src_w, &src_h) != NULL &&
            (src_w > max_px || src_h > max_px)) {
            pb = gdk_pixbuf_new_from_file_at_scale(local_path, max_px, max_px, TRUE, &pb_err);
        } else {
            pb = gdk_pixbuf_new_from_file(local_path, &pb_err);
        }

        if (pb) {
            g_autoptr(GdkPixbuf) oriented = gdk_pixbuf_apply_embedded_orientation(pb);
            tex = pixbuf_to_memory_texture(oriented ? oriented : pb);
        }
    }

    if (!tex && !g_cancellable_is_cancelled(cancellable)) {
        tex = gdk_texture_new_from_file(file, &err);
    }

    if (!tex) {
        g_task_return_error(
            task,
            err ? err : g_error_new_literal(G_IO_ERROR, G_IO_ERROR_FAILED, "Inspector thumbnail decode failed")
        );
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
on_insp_image_thumb_ready(GObject *source G_GNUC_UNUSED,
                          GAsyncResult *res,
                          gpointer user_data)
{
    KajoQlGenCtx *ctx = user_data;
    KajoQuickLook *self = kajo_alive_token_get(ctx->alive);
    guint64 gen = ctx->gen;
    kajo_ql_gen_ctx_free(ctx);

    g_autoptr(GError) error = NULL;
    g_autoptr(GdkTexture) tex = g_task_propagate_pointer(G_TASK(res), &error);
    if (!self || gen != self->insp_thumb_gen || !tex ||
        g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        return;

    if (self->insp_picture && self->insp_preview_stack) {
        gtk_picture_set_paintable(GTK_PICTURE(self->insp_picture), GDK_PAINTABLE(tex));
        gtk_stack_set_visible_child_name(GTK_STACK(self->insp_preview_stack), "image");
    }
}

static void
insp_pdf_thumb_thread_cb(GTask *task,
                         gpointer source_object,
                         gpointer task_data G_GNUC_UNUSED,
                         GCancellable *cancellable)
{
    GFile *file = G_FILE(source_object);
    GError *err = NULL;
    PopplerDocument *doc = poppler_document_new_from_gfile(file, NULL, cancellable, &err);
    if (!doc) {
        g_task_return_error(task, err ? err : g_error_new_literal(G_IO_ERROR, G_IO_ERROR_FAILED, "PDF open failed"));
        return;
    }
    GdkTexture *tex = kajo_pdf_render_page_texture(doc, 0, 160);
    g_object_unref(doc);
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
on_insp_pdf_thumb_ready(GObject *source G_GNUC_UNUSED,
                        GAsyncResult *res,
                        gpointer user_data)
{
    KajoQlGenCtx *ctx = user_data;
    KajoQuickLook *self = kajo_alive_token_get(ctx->alive);
    guint64 gen = ctx->gen;
    kajo_ql_gen_ctx_free(ctx);

    g_autoptr(GError) error = NULL;
    g_autoptr(GdkTexture) tex = g_task_propagate_pointer(G_TASK(res), &error);
    if (!self || gen != self->insp_thumb_gen || !tex ||
        g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        return;

    if (self->insp_picture && self->insp_preview_stack) {
        gtk_picture_set_paintable(GTK_PICTURE(self->insp_picture), GDK_PAINTABLE(tex));
        gtk_stack_set_visible_child_name(GTK_STACK(self->insp_preview_stack), "image");
    }
}

void
kajo_quicklook_set_item(KajoQuickLook *self, KajoFileItem *item, GFile *current_dir)
{
    g_return_if_fail(self != NULL);

    self->insp_thumb_gen++;
    if (self->insp_thumb_cancel) {
        g_cancellable_cancel(self->insp_thumb_cancel);
        g_clear_object(&self->insp_thumb_cancel);
    }

    g_set_object(&self->current_item, item);
    g_set_object(&self->current_dir, current_dir);

    if (!self->inspector_box || !self->insp_preview_stack) {
        if (kajo_quicklook_is_visible(self)) {
            if (item)
                populate_quicklook_modal(self);
            else
                kajo_quicklook_hide(self);
        }
        return;
    }

    if (self->insp_picture)
        gtk_picture_set_paintable(GTK_PICTURE(self->insp_picture), NULL);

    g_autofree char *cur_uri = current_dir ? g_file_get_uri(current_dir) : NULL;
    g_autofree char *arch_path = NULL;
    g_autofree char *inner_path = NULL;
    gboolean in_archive = cur_uri && kajo_files_parse_archive_uri(cur_uri, &arch_path, &inner_path);

    if (!item) {
        gtk_stack_set_visible_child_name(GTK_STACK(self->insp_preview_stack), "icon");
        gtk_image_set_from_icon_name(GTK_IMAGE(self->insp_icon), in_archive ? "package-x-generic" : "folder");
        gtk_label_set_text(GTK_LABEL(self->insp_type_badge), in_archive ? "ARCHIVE" : "DIRECTORY");

        if (current_dir) {
            g_autofree char *base = NULL;
            if (in_archive) {
                if (inner_path && inner_path[0] != '\0')
                    base = g_path_get_basename(inner_path);
                else if (arch_path)
                    base = g_path_get_basename(arch_path);
            } else {
                base = g_file_get_basename(current_dir);
            }
            gtk_label_set_text(GTK_LABEL(self->insp_title_lbl), base ? base : cur_uri);
            gtk_label_set_text(GTK_LABEL(self->insp_size_lbl), in_archive ? "[ ARCHIVE (READ-ONLY) ]" : "[ CURRENT VIEW ]");
            gtk_label_set_text(GTK_LABEL(self->insp_mtime_lbl), "--");
            gtk_label_set_text(GTK_LABEL(self->insp_perms_lbl), in_archive ? "dr-xr-xr-x" : "drwxr-xr-x");
            gtk_label_set_text(GTK_LABEL(self->insp_mime_lbl), "inode/directory");
            gtk_label_set_text(GTK_LABEL(self->insp_extra_lbl), cur_uri ? cur_uri : "--");
        } else {
            gtk_label_set_text(GTK_LABEL(self->insp_title_lbl), "No Item Selected");
            gtk_label_set_text(GTK_LABEL(self->insp_size_lbl), "--");
            gtk_label_set_text(GTK_LABEL(self->insp_mtime_lbl), "--");
            gtk_label_set_text(GTK_LABEL(self->insp_perms_lbl), "--");
            gtk_label_set_text(GTK_LABEL(self->insp_mime_lbl), "--");
            gtk_label_set_text(GTK_LABEL(self->insp_extra_lbl), "--");
        }

        gtk_widget_set_sensitive(self->insp_btn_quicklook, FALSE);
        gtk_widget_set_sensitive(self->insp_btn_open, FALSE);
        gtk_widget_set_visible(self->insp_btn_exec, FALSE);
        gtk_widget_set_sensitive(self->insp_btn_rename, FALSE);
        gtk_widget_set_sensitive(self->insp_btn_trash, FALSE);
        if (kajo_quicklook_is_visible(self))
            kajo_quicklook_hide(self);
        return;
    }

    gtk_widget_set_sensitive(self->insp_btn_quicklook, TRUE);
    gtk_widget_set_sensitive(self->insp_btn_open, TRUE);
    gtk_widget_set_sensitive(self->insp_btn_rename, !in_archive);
    gtk_widget_set_sensitive(self->insp_btn_trash, !in_archive);

    const char *ctype = kajo_file_item_get_content_type(item);
    const char *name = kajo_file_item_get_name(item);
    GFile *file = kajo_file_item_get_file(item);
    gboolean is_dir = kajo_file_item_is_dir(item);
    g_autofree char *local_path = file ? g_file_get_path(file) : NULL;

    if (!is_dir && local_path != NULL && !in_archive) {
        gboolean is_exec = (kajo_file_item_get_unix_mode(item) & 0111U) != 0;
        gtk_button_set_label(
            GTK_BUTTON(self->insp_btn_exec),
            is_exec ? "☑ EXECUTABLE (+X)" : "☐ EXECUTABLE (+X)"
        );
        if (is_exec)
            gtk_widget_add_css_class(self->insp_btn_exec, "active");
        else
            gtk_widget_remove_css_class(self->insp_btn_exec, "active");
        gtk_widget_set_visible(self->insp_btn_exec, TRUE);
    } else {
        gtk_widget_set_visible(self->insp_btn_exec, FALSE);
    }

    if (ctype && g_str_has_prefix(ctype, "image/") && local_path != NULL) {
        GIcon *insp_gicon = kajo_file_item_get_gicon(item);
        if (insp_gicon)
            gtk_image_set_from_gicon(GTK_IMAGE(self->insp_icon), insp_gicon);
        else
            gtk_image_set_from_icon_name(GTK_IMAGE(self->insp_icon), kajo_file_item_get_icon_name(item));
        gtk_stack_set_visible_child_name(GTK_STACK(self->insp_preview_stack), "icon");
        if (file) {
            self->insp_thumb_cancel = g_cancellable_new();
            int scale = self->insp_picture ? gtk_widget_get_scale_factor(self->insp_picture) : 1;
            int max_px = CLAMP(scale, 1, 2) * QUICKLOOK_INSP_THUMB_BASE_PX;
            g_autoptr(GTask) task = g_task_new(file, self->insp_thumb_cancel, on_insp_image_thumb_ready,
                                               kajo_ql_gen_ctx_new(self->alive, self->insp_thumb_gen));
            g_task_set_task_data(task, GINT_TO_POINTER(max_px), NULL);
            g_task_run_in_thread(task, insp_image_thumb_thread_cb);
        }
    } else if (((ctype && g_strcmp0(ctype, "application/pdf") == 0) ||
                (name && g_str_has_suffix(name, ".pdf"))) && local_path != NULL) {
        gtk_image_set_from_icon_name(GTK_IMAGE(self->insp_icon), kajo_file_item_get_icon_name(item));
        gtk_stack_set_visible_child_name(GTK_STACK(self->insp_preview_stack), "icon");
        if (file) {
            self->insp_thumb_cancel = g_cancellable_new();
            g_autoptr(GTask) task = g_task_new(file, self->insp_thumb_cancel, on_insp_pdf_thumb_ready,
                                               kajo_ql_gen_ctx_new(self->alive, self->insp_thumb_gen));
            g_task_run_in_thread(task, insp_pdf_thumb_thread_cb);
        }
    } else {
        GIcon *insp_gicon = kajo_file_item_get_gicon(item);
        if (insp_gicon)
            gtk_image_set_from_gicon(GTK_IMAGE(self->insp_icon), insp_gicon);
        else
            gtk_image_set_from_icon_name(GTK_IMAGE(self->insp_icon), kajo_file_item_get_icon_name(item));
        gtk_stack_set_visible_child_name(GTK_STACK(self->insp_preview_stack), "icon");
    }

    gtk_label_set_text(GTK_LABEL(self->insp_title_lbl), kajo_file_item_get_display_name(item));
    gtk_label_set_text(GTK_LABEL(self->insp_type_badge), kajo_file_item_get_type_description(item));

    g_autofree char *sz = kajo_file_item_format_subtitle(item);
    g_autofree char *mt = kajo_files_format_mtime(kajo_file_item_get_mtime(item));
    g_autofree char *pm = kajo_files_format_permissions(
        kajo_file_item_get_unix_mode(item),
        kajo_file_item_is_dir(item),
        kajo_file_item_is_symlink(item)
    );

    gtk_label_set_text(GTK_LABEL(self->insp_size_lbl), sz);
    gtk_label_set_text(GTK_LABEL(self->insp_mtime_lbl), mt);
    gtk_label_set_text(GTK_LABEL(self->insp_perms_lbl), pm);
    gtk_label_set_text(GTK_LABEL(self->insp_mime_lbl), ctype);

    const char *orig = kajo_file_item_get_trash_orig_path(item);
    const char *sym = kajo_file_item_get_symlink_target(item);
    if (orig)
        gtk_label_set_text(GTK_LABEL(self->insp_extra_lbl), orig);
    else if (sym)
        gtk_label_set_text(GTK_LABEL(self->insp_extra_lbl), sym);
    else
        gtk_label_set_text(GTK_LABEL(self->insp_extra_lbl), kajo_file_item_get_uri(item));

    /* If Quick Look modal is currently open, live-update it in place! */
    if (kajo_quicklook_is_visible(self)) {
        populate_quicklook_modal(self);
    }
}

void
kajo_quicklook_show(KajoQuickLook *self)
{
    if (!self || !self->current_item || !self->ql_backdrop)
        return;

    kajo_ql_ensure_surface_watch(self);
    kajo_ql_update_layout(self);
    gtk_widget_set_visible(self->ql_backdrop, TRUE);
    populate_quicklook_modal(self);
}

void
kajo_quicklook_hide(KajoQuickLook *self)
{
    if (!self || !self->ql_backdrop)
        return;

    self->preview_gen++;
    if (self->preview_cancel) {
        g_cancellable_cancel(self->preview_cancel);
        g_clear_object(&self->preview_cancel);
    }
    kajo_ql_stop_media_playback(self);
    kajo_ql_schedule_media_idle_teardown(self);
    kajo_ql_clear_preview_state(self);
    gtk_widget_set_visible(self->ql_backdrop, FALSE);
}

void
kajo_quicklook_toggle(KajoQuickLook *self)
{
    if (!self) return;
    if (kajo_quicklook_is_visible(self))
        kajo_quicklook_hide(self);
    else
        kajo_quicklook_show(self);
}

gboolean
kajo_quicklook_is_visible(const KajoQuickLook *self)
{
    return (self && self->ql_backdrop && gtk_widget_get_visible(self->ql_backdrop));
}
