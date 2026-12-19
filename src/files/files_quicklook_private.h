#ifndef FILES_QUICKLOOK_PRIVATE_H
#define FILES_QUICKLOOK_PRIVATE_H

#include "files_quicklook.h"
#include "../common/alive_token.h"
#include "../player/player_mpv.h"
#include <poppler.h>

#define QUICKLOOK_MAX_TEXT_BYTES (64 * 1024)
#define QUICKLOOK_MEDIA_IDLE_TEARDOWN_SEC 30
#define QUICKLOOK_INSP_THUMB_BASE_PX 96

struct _KajoQuickLook {
    GtkOverlay *overlay;
    GtkWidget *inspector_box;

    KajoQuickLookActionCallback action_cb;
    gpointer user_data;

    KajoFileItem *current_item;
    GFile *current_dir;
    KajoAliveToken *alive;
    GCancellable *preview_cancel;
    guint64 preview_gen;
    GCancellable *pdf_page_cancel;
    guint64 pdf_page_gen;
    GCancellable *insp_thumb_cancel;
    guint64 insp_thumb_gen;

    /* Active PDF Document for Multi-Page Quick Look */
    PopplerDocument *pdf_doc;
    int pdf_page_idx;
    int pdf_n_pages;

    /* Right Inspector Widgets */
    GtkWidget *insp_preview_stack;
    GtkWidget *insp_picture;
    GtkWidget *insp_icon;
    GtkWidget *insp_title_lbl;
    GtkWidget *insp_type_badge;
    GtkWidget *insp_size_lbl;
    GtkWidget *insp_mtime_lbl;
    GtkWidget *insp_perms_lbl;
    GtkWidget *insp_mime_lbl;
    GtkWidget *insp_extra_lbl;
    GtkWidget *insp_btn_quicklook;
    GtkWidget *insp_btn_open;
    GtkWidget *insp_btn_exec;
    GtkWidget *insp_btn_rename;
    GtkWidget *insp_btn_trash;

    /* Quick Look Modal Overlay Widgets */
    GtkWidget *ql_backdrop;
    GtkWidget *ql_card;
    GtkWidget *ql_title_lbl;
    GtkWidget *ql_badge_lbl;
    GtkWidget *ql_stack;
    GtkWidget *ql_picture;
    GtkWidget *ql_img_info_lbl;
    GtkWidget *ql_pdf_picture;
    GtkWidget *ql_pdf_page_lbl;
    GtkWidget *ql_pdf_prev_btn;
    GtkWidget *ql_pdf_next_btn;
    KajoPlayerMpv *ql_mpv;
    GtkWidget *ql_media_page;
    GtkWidget *ql_gl_area;
    guint media_idle_teardown_id;
    GtkWidget *ql_media_play_btn;
    GtkWidget *ql_media_seek_scale;
    GtkWidget *ql_media_time_lbl;
    gboolean ql_updating_seek;
    gboolean ql_media_ui_initialized;
    gboolean ql_last_playing;
    gint64 ql_last_pos_sec;
    gint64 ql_last_dur_sec;
    double ql_last_seek_frac;
    GtkWidget *ql_text_view;
    GtkTextBuffer *ql_text_buf;
    GtkWidget *ql_folder_summary_lbl;
    GtkWidget *ql_folder_list;
    GtkWidget *ql_info_icon;
    GtkWidget *ql_info_details_lbl;
    GtkWidget *ql_btn_prev;
    GtkWidget *ql_btn_next;
    GtkWidget *ql_btn_open;
    GtkWidget *ql_footer_mtime_lbl;
    GWeakRef ql_surface_ref;
    gulong ql_surf_w_id;
    gulong ql_surf_h_id;
    gboolean ql_compact;
};

typedef struct {
    KajoAliveToken *alive;
    guint64         gen;
} KajoQlGenCtx;

static inline KajoQlGenCtx *
kajo_ql_gen_ctx_new(KajoAliveToken *alive, guint64 gen)
{
    KajoQlGenCtx *ctx = g_new0(KajoQlGenCtx, 1);
    ctx->alive = kajo_alive_token_ref(alive);
    ctx->gen = gen;
    return ctx;
}

static inline void
kajo_ql_gen_ctx_free(KajoQlGenCtx *ctx)
{
    if (!ctx) return;
    g_clear_pointer(&ctx->alive, kajo_alive_token_unref);
    g_free(ctx);
}

void kajo_ql_cancel_media_idle_teardown(KajoQuickLook *self);
void kajo_ql_schedule_media_idle_teardown(KajoQuickLook *self);
gboolean kajo_ql_ensure_mpv(KajoQuickLook *self);
void kajo_ql_stop_media_playback(KajoQuickLook *self);
void kajo_ql_clear_preview_state(KajoQuickLook *self);
void kajo_ql_update_pdf_page(KajoQuickLook *self);
gboolean kajo_ql_populate_archive_preview(KajoQuickLook *self, GFile *file);
void kajo_ql_update_layout(KajoQuickLook *self);
void kajo_ql_ensure_surface_watch(KajoQuickLook *self);

#endif /* FILES_QUICKLOOK_PRIVATE_H */
