#include <gtk/gtk.h>
#include <gio/gio.h>

#include "../src/viewer/viewer_window.h"
#include "../src/viewer/viewer_image.h"
#include "../src/viewer/viewer_pdf.h"
#include "../src/viewer/viewer_markdown.h"
#include "../src/viewer/viewer_sidebar.h"

#include "../src/ide/ide_window.h"
#include "../src/ide/ide_strip_view.h"
#include "../src/ide/ide_tree.h"
#include "../src/ide/ide_picker.h"
#include "../src/ide/ide_search.h"
#include "../src/ide/ide_dap.h"
#include "../src/ide/ide_markdown.h"

#include "../src/player/player_window.h"
#include "../src/player/player_queue.h"
#include "../src/player/player_mpv.h"

#include "../src/files/files_window.h"
#include "../src/files/files_chooser.h"
#include "../src/files/files_sidebar.h"
#include "../src/files/files_quicklook.h"

static void
drain_main_context(void)
{
    for (int i = 0; i < 32 && g_main_context_iteration(NULL, FALSE); i++) {
        /* drain pending idle/timeout sources */
    }
}

static void
dispose_twice_and_unref(GtkWidget *win)
{
    g_assert_nonnull(win);
    g_object_ref_sink(win);
    gtk_widget_realize(win);
    drain_main_context();

    /* First dispose: Phase 1 (detach) + Phase 2 (dispose_template / parent dispose). */
    g_object_run_dispose(G_OBJECT(win));
    drain_main_context();

    /* Second dispose: must be a clean, idempotent no-op. */
    g_object_run_dispose(G_OBJECT(win));
    drain_main_context();

    /* Final unref: triggers Phase 3 (finalize) to free detached subviews. */
    g_object_unref(win);
    drain_main_context();
}

/* ─── Callback spies to verify detached subviews never invoke callbacks ─── */

typedef struct {
    int calls;
} SpyCounter;

static void
spy_void_cb(gpointer user_data)
{
    SpyCounter *c = user_data;
    if (c) c->calls++;
}

static void
spy_queue_selected(const KajoMediaTrack *track G_GNUC_UNUSED,
                   int index G_GNUC_UNUSED,
                   int total G_GNUC_UNUSED,
                   gpointer user_data)
{
    SpyCounter *c = user_data;
    if (c) c->calls++;
}

static void
spy_sidebar_nav(const char *uri G_GNUC_UNUSED, gpointer user_data)
{
    SpyCounter *c = user_data;
    if (c) c->calls++;
}

static void
spy_tree_open(const char *abs_path G_GNUC_UNUSED, gpointer user_data)
{
    SpyCounter *c = user_data;
    if (c) c->calls++;
}

/* ─── Window Lifecycle Tests ─── */

static void
test_viewer_window_lifecycle(void)
{
    const char *modes[] = { "image", "pdf", "md" };
    for (size_t i = 0; i < G_N_ELEMENTS(modes); i++) {
        KajoViewerWindow *win = kajo_viewer_window_new(NULL);
        kajo_viewer_window_open_preview_mode(win, modes[i]);
        dispose_twice_and_unref(GTK_WIDGET(win));
    }
}

static void
test_ide_window_lifecycle(void)
{
    for (int cycle = 0; cycle < 2; cycle++) {
        KajoIdeWindow *win = kajo_ide_window_new(NULL, "/tmp");
        dispose_twice_and_unref(GTK_WIDGET(win));
    }
}

static void
test_player_window_lifecycle(void)
{
    for (int cycle = 0; cycle < 2; cycle++) {
        KajoPlayerWindow *win = kajo_player_window_new(NULL);
        dispose_twice_and_unref(GTK_WIDGET(win));
    }
}

static void
test_files_window_lifecycle(void)
{
    for (int cycle = 0; cycle < 2; cycle++) {
        GtkWidget *win = kajo_files_window_new(NULL, "/tmp");
        dispose_twice_and_unref(win);
    }
}

static void
test_files_chooser_lifecycle(void)
{
    for (int cycle = 0; cycle < 2; cycle++) {
        GtkWidget *win = kajo_files_chooser_new_preview(NULL, "/tmp");
        dispose_twice_and_unref(win);
    }
}

/* ─── Direct Subview Detach & Idempotency Tests ─── */

static void
test_viewer_subviews_detach(void)
{
    SpyCounter spy = {0};

    /* 1. ViewerImageView */
    ViewerImageView *img = viewer_image_view_new(spy_void_cb, &spy);
    GtkWidget *img_w = g_object_ref_sink(viewer_image_view_get_widget(img));
    viewer_image_view_detach(img);
    viewer_image_view_detach(img); /* idempotent */
    g_object_run_dispose(G_OBJECT(img_w));
    g_object_unref(img_w);
    viewer_image_view_free(img);

    /* 2. ViewerPdfView */
    ViewerPdfView *pdf = viewer_pdf_view_new(spy_void_cb, NULL, &spy);
    GtkWidget *pdf_w = g_object_ref_sink(viewer_pdf_view_get_widget(pdf));
    GtkAdjustment *vadj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(pdf_w));
    viewer_pdf_view_detach(pdf);
    viewer_pdf_view_detach(pdf); /* idempotent */
    int before = spy.calls;
    if (vadj) {
        gtk_adjustment_set_upper(vadj, 1000.0);
        gtk_adjustment_set_value(vadj, 250.0);
    }
    g_assert_cmpint(spy.calls, ==, before);
    g_object_run_dispose(G_OBJECT(pdf_w));
    g_object_unref(pdf_w);
    viewer_pdf_view_free(pdf);

    /* 3. ViewerMarkdownView */
    ViewerMarkdownView *md = viewer_markdown_view_new(spy_void_cb, NULL, &spy);
    GtkWidget *md_w = g_object_ref_sink(viewer_markdown_view_get_widget(md));
    viewer_markdown_view_load_text(md, "# Hello\n\n- [ ] Task 1\n", "test.md");
    viewer_markdown_view_detach(md);
    viewer_markdown_view_detach(md); /* idempotent */
    g_object_run_dispose(G_OBJECT(md_w));
    g_object_unref(md_w);
    viewer_markdown_view_free(md);

    /* 4. ViewerSidebar */
    ViewerSidebar *sb = viewer_sidebar_new(NULL, NULL, &spy);
    GtkWidget *sb_w = g_object_ref_sink(viewer_sidebar_get_widget(sb));
    viewer_sidebar_detach(sb);
    viewer_sidebar_detach(sb); /* idempotent */
    g_object_run_dispose(G_OBJECT(sb_w));
    g_object_unref(sb_w);
    viewer_sidebar_free(sb);
}

static void
test_ide_subviews_detach(void)
{
    SpyCounter spy = {0};

    /* 1. IdeStripView */
    IdeStripView *sv = ide_strip_view_new("/tmp", NULL, NULL, NULL, NULL, NULL, &spy);
    GtkWidget *sv_w = g_object_ref_sink(ide_strip_view_get_widget(sv));
    ide_strip_view_detach(sv);
    ide_strip_view_detach(sv); /* idempotent */
    /* Even if freed before widget destroy, on_root_box_destroy must NOT fire. */
    ide_strip_view_free(sv);
    g_object_run_dispose(G_OBJECT(sv_w));
    g_object_unref(sv_w);

    /* 2. IdeTree */
    IdeTree *tree = ide_tree_new("/tmp", spy_tree_open, &spy);
    GtkWidget *tree_w = g_object_ref_sink(ide_tree_get_widget(tree));
    ide_tree_detach(tree);
    ide_tree_detach(tree);
    ide_tree_free(tree);
    g_object_run_dispose(G_OBJECT(tree_w));
    g_object_unref(tree_w);

    /* 3. IdePicker */
    IdePicker *picker = ide_picker_new("/tmp", NULL, NULL, &spy);
    GtkWidget *picker_w = g_object_ref_sink(ide_picker_get_widget(picker));
    ide_picker_detach(picker);
    ide_picker_detach(picker);
    ide_picker_free(picker);
    g_object_run_dispose(G_OBJECT(picker_w));
    g_object_unref(picker_w);

    /* 4. IdeSearchDrawer */
    IdeSearchDrawer *search = ide_search_drawer_new("/tmp", NULL, NULL, &spy);
    GtkWidget *search_w = g_object_ref_sink(ide_search_drawer_get_widget(search));
    ide_search_drawer_detach(search);
    ide_search_drawer_detach(search);
    ide_search_drawer_free(search);
    g_object_run_dispose(G_OBJECT(search_w));
    g_object_unref(search_w);

    /* 5. IdeDapView */
    IdeDapView *dap = ide_dap_view_new(NULL, &spy);
    GtkWidget *dap_w = g_object_ref_sink(ide_dap_view_get_widget(dap));
    ide_dap_view_detach(dap);
    ide_dap_view_detach(dap);
    ide_dap_view_free(dap);
    g_object_run_dispose(G_OBJECT(dap_w));
    g_object_unref(dap_w);

    /* 6. IdeMarkdownView */
    IdeMarkdownView *md = ide_markdown_view_new(NULL, NULL, &spy);
    GtkWidget *md_w = g_object_ref_sink(ide_markdown_view_get_widget(md));
    ide_markdown_view_render(md, "# Test\n\n- [x] Done\n");
    ide_markdown_view_detach(md);
    ide_markdown_view_detach(md);
    ide_markdown_view_free(md);
    g_object_run_dispose(G_OBJECT(md_w));
    g_object_unref(md_w);
}

static void
test_player_and_files_subviews_detach(void)
{
    SpyCounter spy = {0};

    /* 1. KajoPlayerQueue: detached list_box row-selected must not invoke callback */
    GtkWidget *q_lb = g_object_ref_sink(gtk_list_box_new());
    GtkWidget *q_badge = g_object_ref_sink(gtk_label_new("0"));
    KajoPlayerQueue *queue = kajo_player_queue_new(
        GTK_LIST_BOX(q_lb), q_badge, spy_queue_selected, &spy);
    g_autoptr(GFile) f1 = g_file_new_for_path("/tmp/sample_a.mp4");
    g_autoptr(GFile) f2 = g_file_new_for_path("/tmp/sample_b.mp4");
    GFile *files[2] = { f1, f2 };
    kajo_player_queue_set_files(queue, files, 2);
    kajo_player_queue_detach(queue);
    kajo_player_queue_detach(queue);
    kajo_player_queue_free(queue);
    int before_q = spy.calls;
    GtkListBoxRow *row1 = gtk_list_box_get_row_at_index(GTK_LIST_BOX(q_lb), 1);
    if (row1)
        gtk_list_box_select_row(GTK_LIST_BOX(q_lb), row1);
    g_assert_cmpint(spy.calls, ==, before_q);
    g_object_run_dispose(G_OBJECT(q_lb));
    g_object_unref(q_lb);
    g_object_unref(q_badge);

    /* 2. KajoFilesSidebar: detached list_box row-selected must not invoke callback */
    GtkWidget *sb_lb = g_object_ref_sink(gtk_list_box_new());
    GtkWidget *sb_rev = g_object_ref_sink(gtk_revealer_new());
    KajoFilesSidebar *sidebar = kajo_files_sidebar_new(
        GTK_LIST_BOX(sb_lb), sb_rev, spy_sidebar_nav, NULL, NULL, &spy);
    kajo_files_sidebar_detach(sidebar);
    kajo_files_sidebar_detach(sidebar);
    kajo_files_sidebar_free(sidebar);
    int before_sb = spy.calls;
    GtkListBoxRow *srow = gtk_list_box_get_row_at_index(GTK_LIST_BOX(sb_lb), 0);
    if (srow)
        gtk_list_box_select_row(GTK_LIST_BOX(sb_lb), srow);
    g_assert_cmpint(spy.calls, ==, before_sb);
    g_object_run_dispose(G_OBJECT(sb_lb));
    g_object_unref(sb_lb);
    g_object_run_dispose(G_OBJECT(sb_rev));
    g_object_unref(sb_rev);

    /* 3. KajoQuickLook */
    GtkWidget *ov = g_object_ref_sink(gtk_overlay_new());
    GtkWidget *insp = g_object_ref_sink(gtk_box_new(GTK_ORIENTATION_VERTICAL, 0));
    KajoQuickLook *ql = kajo_quicklook_new(GTK_OVERLAY(ov), insp, NULL, &spy);
    kajo_quicklook_detach(ql);
    kajo_quicklook_detach(ql);
    kajo_quicklook_free(ql);
    g_object_run_dispose(G_OBJECT(ov));
    g_object_unref(ov);
    g_object_run_dispose(G_OBJECT(insp));
    g_object_unref(insp);
}

int
main(int argc, char **argv)
{
    /* Avoid AT-SPI D-Bus launch warnings, GVFS daemon probe warnings under
     * isolated XDG_RUNTIME_DIR, and slow software GL in headless tests. */
    g_setenv("GTK_A11Y", "none", FALSE);
    g_setenv("GSK_RENDERER", "cairo", FALSE);
    g_setenv("GIO_USE_VFS", "local", FALSE);

    g_test_init(&argc, &argv, NULL);

    if (!gtk_init_check()) {
        g_test_skip("GTK4 display unavailable; skipping window lifecycle tests");
        return 0;
    }

    g_test_add_func("/lifecycle/window/viewer", test_viewer_window_lifecycle);
    g_test_add_func("/lifecycle/window/ide", test_ide_window_lifecycle);
    g_test_add_func("/lifecycle/window/player", test_player_window_lifecycle);
    g_test_add_func("/lifecycle/window/files", test_files_window_lifecycle);
    g_test_add_func("/lifecycle/window/files-chooser", test_files_chooser_lifecycle);

    g_test_add_func("/lifecycle/subview/viewer", test_viewer_subviews_detach);
    g_test_add_func("/lifecycle/subview/ide", test_ide_subviews_detach);
    g_test_add_func("/lifecycle/subview/player-and-files", test_player_and_files_subviews_detach);

    return g_test_run();
}
