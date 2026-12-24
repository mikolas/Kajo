#include <gtk/gtk.h>
#include <gio/gio.h>
#include <glib/gstdio.h>
#include <string.h>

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
#include "../src/files/files_window_private.h"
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
pump_main_loop_ms(int ms)
{
    gint64 deadline = g_get_monotonic_time() + (gint64)ms * 1000;
    while (g_get_monotonic_time() < deadline) {
        if (!g_main_context_iteration(NULL, FALSE)) {
            g_usleep(2000);
        }
    }
}

static int
count_widgets_with_css_class(GtkWidget *root, const char *css_class)
{
    if (!root)
        return 0;
    int total = gtk_widget_has_css_class(root, css_class) ? 1 : 0;
    for (GtkWidget *c = gtk_widget_get_first_child(root); c != NULL; c = gtk_widget_get_next_sibling(c)) {
        total += count_widgets_with_css_class(c, css_class);
    }
    return total;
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
test_viewer_window_mode_switch_unloading(void)
{
    g_autofree char *md_path = g_build_filename(g_get_tmp_dir(), "kajo-test-switch-XXXXXX.md", NULL);
    int fd = g_mkstemp(md_path);
    g_assert_cmpint(fd, >=, 0);
    close(fd);
    g_assert_true(g_file_set_contents(md_path, "# First Heading\n\nBody text.\n", -1, NULL));

    KajoViewerWindow *win = kajo_viewer_window_new(NULL);
    gtk_window_set_default_size(GTK_WINDOW(win), 1000, 700);
    gtk_window_present(GTK_WINDOW(win));
    pump_main_loop_ms(80);

    /* 1. Open PDF preview -> populates PDF page slots and sidebar thumbnail cards */
    kajo_viewer_window_open_preview_mode(win, "pdf");
    pump_main_loop_ms(120);
    g_assert_cmpint(count_widgets_with_css_class(GTK_WIDGET(win), "viewer-thumb-preview"), ==, 3);

    /* 2. Switch to Image preview -> PDF page slots and sidebar thumbnail cards must be cleared */
    kajo_viewer_window_open_preview_mode(win, "image");
    pump_main_loop_ms(120);
    g_assert_cmpint(count_widgets_with_css_class(GTK_WIDGET(win), "viewer-thumb-preview"), ==, 0);

    /* 3. Open real Markdown file -> starts GFileMonitor and populates TOC headings */
    g_autoptr(GFile) md_file = g_file_new_for_path(md_path);
    kajo_viewer_window_open_file(win, md_file);
    pump_main_loop_ms(150);
    g_assert_cmpint(count_widgets_with_css_class(GTK_WIDGET(win), "viewer-toc-item"), ==, 1);

    /* 4. Switch to Image preview -> Markdown TOC headings cleared and GFileMonitor stopped */
    kajo_viewer_window_open_preview_mode(win, "image");
    pump_main_loop_ms(100);
    g_assert_cmpint(count_widgets_with_css_class(GTK_WIDGET(win), "viewer-toc-item"), ==, 0);

    /* 5. Modify the hidden Markdown file on disk -> must not trigger reload or rebuild TOC */
    g_assert_true(g_file_set_contents(md_path, "# First\n\n## Second\n", -1, NULL));
    pump_main_loop_ms(350);
    g_assert_cmpint(count_widgets_with_css_class(GTK_WIDGET(win), "viewer-toc-item"), ==, 0);

    /* 6. Switch back to Markdown preview -> image cleared cleanly */
    kajo_viewer_window_open_preview_mode(win, "md");
    pump_main_loop_ms(80);

    dispose_twice_and_unref(GTK_WIDGET(win));
    g_unlink(md_path);
}

static void
test_viewer_image_canvas_and_clear(void)
{
    GtkWidget *win = gtk_window_new();
    gtk_window_set_default_size(GTK_WINDOW(win), 640, 480);

    ViewerImageView *img = viewer_image_view_new(NULL, NULL);
    gtk_window_set_child(GTK_WINDOW(win), viewer_image_view_get_widget(img));
    gtk_window_present(GTK_WINDOW(win));
    pump_main_loop_ms(80);

    /* Create a 16x16 RGBA texture and load it into the GPU-composited canvas */
    guint8 pixels[16 * 16 * 4];
    memset(pixels, 0x80, sizeof(pixels));
    g_autoptr(GBytes) bytes = g_bytes_new(pixels, sizeof(pixels));
    g_autoptr(GdkTexture) tex = gdk_memory_texture_new(16, 16, GDK_MEMORY_R8G8B8A8, bytes, 16 * 4);

    viewer_image_view_load_texture(img, tex, "/tmp/test-gpu.png", "TEST");
    viewer_image_view_toggle_checkerboard(img);
    viewer_image_view_rotate(img, 90);
    viewer_image_view_flip(img, TRUE);
    pump_main_loop_ms(80);

    /* Exercise >= 300% zoom (GSK_SCALING_FILTER_NEAREST path) */
    viewer_image_view_set_fit_mode(img, VIEWER_FIT_ACTUAL);
    while (viewer_image_view_get_zoom(img) < 3.5)
        viewer_image_view_step_zoom(img, 1);
    pump_main_loop_ms(80);

    g_assert_true(viewer_image_view_copy_to_clipboard(img));
    g_assert_cmpstr(viewer_image_view_get_current_path(img), ==, "/tmp/test-gpu.png");
    g_assert_cmpint(viewer_image_view_get_meta(img)->width, ==, 16);
    g_assert_cmpint(viewer_image_view_get_meta(img)->height, ==, 16);

    /* Clear must drop texture, path, siblings, and metadata while keeping checkerboard pref */
    viewer_image_view_clear(img);
    pump_main_loop_ms(60);
    g_assert_null(viewer_image_view_get_current_path(img));
    g_assert_cmpint(viewer_image_view_get_sibling_count(img), ==, 0);
    g_assert_cmpint(viewer_image_view_get_sibling_index(img), ==, -1);
    g_assert_cmpint(viewer_image_view_get_meta(img)->width, ==, 0);
    g_assert_cmpint(viewer_image_view_get_meta(img)->height, ==, 0);
    g_assert_false(viewer_image_view_copy_to_clipboard(img));
    g_assert_true(viewer_image_view_get_checkerboard(img));

    viewer_image_view_detach(img);
    gtk_window_destroy(GTK_WINDOW(win));
    pump_main_loop_ms(40);
    viewer_image_view_free(img);
}

static void
test_viewer_markdown_clear_stops_monitor(void)
{
    g_autofree char *md_path = g_build_filename(g_get_tmp_dir(), "kajo-test-md-mon-XXXXXX.md", NULL);
    int fd = g_mkstemp(md_path);
    g_assert_cmpint(fd, >=, 0);
    close(fd);
    g_assert_true(g_file_set_contents(md_path, "# Initial\n\nParagraph.\n", -1, NULL));

    SpyCounter spy = {0};
    GtkWidget *win = gtk_window_new();
    gtk_window_set_default_size(GTK_WINDOW(win), 640, 480);

    ViewerMarkdownView *md = viewer_markdown_view_new(spy_void_cb, NULL, &spy);
    gtk_window_set_child(GTK_WINDOW(win), viewer_markdown_view_get_widget(md));
    gtk_window_present(GTK_WINDOW(win));
    pump_main_loop_ms(60);

    g_autoptr(GFile) file = g_file_new_for_path(md_path);
    g_assert_true(viewer_markdown_view_load_file(md, file, 0.0));

    /* Wait for initial async load */
    gint64 deadline = g_get_monotonic_time() + 2000 * 1000;
    while (g_get_monotonic_time() < deadline) {
        while (g_main_context_iteration(NULL, FALSE)) {
        }
        GArray *h = viewer_markdown_view_get_headings(md);
        if (h && h->len == 1)
            break;
        g_usleep(5000);
    }
    g_assert_true(viewer_markdown_view_has_monitor(md));
    g_assert_nonnull(viewer_markdown_view_get_headings(md));
    g_assert_cmpuint(viewer_markdown_view_get_headings(md)->len, ==, 1);

    /* While active, editing on disk live-reloads after 150 ms debounce */
    g_assert_true(g_file_set_contents(md_path, "# Updated\n\n## Second\n", -1, NULL));
    deadline = g_get_monotonic_time() + 2000 * 1000;
    while (g_get_monotonic_time() < deadline) {
        while (g_main_context_iteration(NULL, FALSE)) {
        }
        GArray *h = viewer_markdown_view_get_headings(md);
        if (h && h->len == 2)
            break;
        g_usleep(5000);
    }
    g_assert_cmpuint(viewer_markdown_view_get_headings(md)->len, ==, 2);

    /* Set user preferences before clear */
    viewer_markdown_view_set_width_mode(md, VIEWER_MD_WIDTH_NARROW);
    viewer_markdown_view_step_font(md, 20);

    /* Clear must stop GFileMonitor, free headings, and keep user preferences */
    viewer_markdown_view_clear(md);
    g_assert_false(viewer_markdown_view_has_monitor(md));
    g_assert_null(viewer_markdown_view_get_headings(md));
    g_assert_cmpint(viewer_markdown_view_get_width_mode(md), ==, VIEWER_MD_WIDTH_NARROW);
    g_assert_cmpint(viewer_markdown_view_get_font_pct(md), ==, 120);

    int calls_after_clear = spy.calls;
    g_assert_true(g_file_set_contents(md_path, "# Hidden Edit\n\n## Should Not Reload\n", -1, NULL));
    pump_main_loop_ms(400);
    g_assert_cmpint(spy.calls, ==, calls_after_clear);
    g_assert_null(viewer_markdown_view_get_headings(md));

    viewer_markdown_view_detach(md);
    gtk_window_destroy(GTK_WINDOW(win));
    pump_main_loop_ms(40);
    viewer_markdown_view_free(md);
    g_unlink(md_path);
}

static void
test_ide_window_lifecycle(void)
{
    for (int cycle = 0; cycle < 2; cycle++) {
        KajoIdeWindow *win = kajo_ide_window_new(NULL, "/tmp");
        if (cycle == 1) {
            kajo_ide_window_set_simulated_column_width(win, 710);
            drain_main_context();
            kajo_ide_window_set_simulated_column_width(win, 480);
            drain_main_context();
        }
        dispose_twice_and_unref(GTK_WIDGET(win));
    }
}

static void
test_player_window_lifecycle(void)
{
    for (int cycle = 0; cycle < 5; cycle++) {
        KajoPlayerWindow *win = kajo_player_window_new(NULL);
        if (cycle == 1) {
            kajo_player_window_set_simulated_column_width(win, 710);
            drain_main_context();
            kajo_player_window_set_simulated_column_width(win, 480);
            drain_main_context();
        } else if (cycle % 2 == 1) {
            while (g_main_context_pending(NULL))
                g_main_context_iteration(NULL, FALSE);
        }
        dispose_twice_and_unref(GTK_WIDGET(win));
    }
}

static void
test_files_window_lifecycle(void)
{
    for (int cycle = 0; cycle < 2; cycle++) {
        GtkWidget *win = kajo_files_window_new(NULL, "/tmp");
        kajo_files_window_set_simulated_column_width(win, 710);
        drain_main_context();
        kajo_files_window_set_simulated_column_width(win, 480);
        drain_main_context();
        dispose_twice_and_unref(win);
    }
}

static int
count_widgets_of_type(GtkWidget *root, GType type)
{
    if (!root)
        return 0;
    int total = g_type_is_a(G_OBJECT_TYPE(root), type) ? 1 : 0;
    for (GtkWidget *c = gtk_widget_get_first_child(root); c != NULL; c = gtk_widget_get_next_sibling(c)) {
        total += count_widgets_of_type(c, type);
    }
    return total;
}

static void
test_files_open_with_popover(void)
{
    g_autofree char *tmp_dir = g_dir_make_tmp("kajo-files-ow-XXXXXX", NULL);
    g_assert_nonnull(tmp_dir);

    const char *names[] = { "cust.turrican", "song.med", "song.fc14" };
    for (size_t i = 0; i < G_N_ELEMENTS(names); i++) {
        g_autofree char *p = g_build_filename(tmp_dir, names[i], NULL);
        g_assert_true(g_file_set_contents(p, "TESTMOD", 7, NULL));
    }

    GtkWidget *win_w = kajo_files_window_new(NULL, tmp_dir);
    KajoFilesWindow *win = KAJO_FILES_WINDOW(win_w);
    gtk_window_set_default_size(GTK_WINDOW(win), 1000, 680);
    gtk_window_present(GTK_WINDOW(win));

    gint64 deadline = g_get_monotonic_time() + 2000 * 1000;
    while (g_get_monotonic_time() < deadline) {
        drain_main_context();
        if (win->visible_items && win->visible_items->len >= 3 && win->selected_item != NULL)
            break;
        g_usleep(5000);
    }
    g_assert_nonnull(win->visible_items);
    g_assert_cmpuint(win->visible_items->len, ==, 3);
    g_assert_nonnull(win->selected_item);

    files_window_open_context_menu_for_selection(win);
    pump_main_loop_ms(150);
    g_assert_true(gtk_widget_get_visible(win->context_popover));
    g_assert_true(gtk_widget_get_visible(win->ctx_btn_open_with));

    g_signal_emit_by_name(win->ctx_btn_open_with, "clicked");
    pump_main_loop_ms(350);

    g_assert_true(gtk_widget_get_visible(win->context_popover));
    g_assert_cmpstr(gtk_stack_get_visible_child_name(GTK_STACK(win->ctx_stack)), ==, "open_with");

    /* If any desktop applications are installed on the host, the list must offer buttons
     * even for generic Modland types such as cust.* / *.med / *.fc14. */
    GList *installed = g_app_info_get_all();
    gboolean has_showable = FALSE;
    for (GList *l = installed; l != NULL; l = l->next) {
        if (g_app_info_should_show(G_APP_INFO(l->data))) {
            has_showable = TRUE;
            break;
        }
    }
    g_list_free_full(installed, g_object_unref);

    if (has_showable) {
        g_assert_cmpint(count_widgets_of_type(win->ctx_ow_list_box, GTK_TYPE_BUTTON), >=, 1);
    }

    gtk_editable_set_text(GTK_EDITABLE(win->ctx_ow_search_entry), "zzz_no_such_app_xyz");
    pump_main_loop_ms(260);
    g_assert_true(gtk_widget_get_visible(win->context_popover));
    g_assert_cmpint(count_widgets_of_type(win->ctx_ow_list_box, GTK_TYPE_BUTTON), ==, 0);

    gtk_editable_set_text(GTK_EDITABLE(win->ctx_ow_search_entry), "");
    pump_main_loop_ms(260);
    g_assert_true(gtk_widget_get_visible(win->context_popover));
    if (has_showable) {
        g_assert_cmpint(count_widgets_of_type(win->ctx_ow_list_box, GTK_TYPE_BUTTON), >=, 1);
    }

    dispose_twice_and_unref(win_w);

    for (size_t i = 0; i < G_N_ELEMENTS(names); i++) {
        g_autofree char *p = g_build_filename(tmp_dir, names[i], NULL);
        g_unlink(p);
    }
    g_rmdir(tmp_dir);
}

static void
test_files_chooser_lifecycle(void)
{
    for (int cycle = 0; cycle < 2; cycle++) {
        GtkWidget *win = kajo_files_chooser_new_preview(NULL, "/tmp");
        kajo_files_chooser_set_simulated_column_width(win, 480);
        drain_main_context();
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
    g_test_add_func("/lifecycle/window/viewer-mode-switch", test_viewer_window_mode_switch_unloading);
    g_test_add_func("/lifecycle/window/ide", test_ide_window_lifecycle);
    g_test_add_func("/lifecycle/window/player", test_player_window_lifecycle);
    g_test_add_func("/lifecycle/window/files", test_files_window_lifecycle);
    g_test_add_func("/lifecycle/window/files-open-with-popover", test_files_open_with_popover);
    g_test_add_func("/lifecycle/window/files-chooser", test_files_chooser_lifecycle);

    g_test_add_func("/lifecycle/subview/viewer", test_viewer_subviews_detach);
    g_test_add_func("/lifecycle/subview/viewer-image-canvas", test_viewer_image_canvas_and_clear);
    g_test_add_func("/lifecycle/subview/viewer-markdown-clear", test_viewer_markdown_clear_stops_monitor);
    g_test_add_func("/lifecycle/subview/ide", test_ide_subviews_detach);
    g_test_add_func("/lifecycle/subview/player-and-files", test_player_and_files_subviews_detach);

    return g_test_run();
}
