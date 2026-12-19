#include "../src/viewer/viewer_pdf.h"
#include "../src/viewer/viewer_sidebar.h"

#include <cairo-pdf.h>
#include <glib/gstdio.h>
#include <math.h>
#include <string.h>

#define TEST_PDF_PAGES    100
#define TEST_LRU_CAP      12
#define TEST_LRU_MAX_BYTE ((gsize)192 * 1024 * 1024)

static char *
generate_test_pdf(int n_pages)
{
    g_autofree char *tmpl = g_build_filename(g_get_tmp_dir(), "kajo-test-pdf-XXXXXX.pdf", NULL);
    int fd = g_mkstemp(tmpl);
    g_assert_cmpint(fd, >=, 0);
    close(fd);

    /* US Letter: 612 x 792 pt */
    cairo_surface_t *surf = cairo_pdf_surface_create(tmpl, 612.0, 792.0);
    g_assert_cmpint(cairo_surface_status(surf), ==, CAIRO_STATUS_SUCCESS);
    cairo_t *cr = cairo_create(surf);

    for (int i = 0; i < n_pages; i++) {
        cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
        cairo_paint(cr);

        cairo_set_source_rgb(cr, 0.1, 0.1, 0.1);
        cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
        cairo_set_font_size(cr, 24.0);
        cairo_move_to(cr, 72.0, 100.0);
        g_autofree char *heading = g_strdup_printf("KAJO TEST PAGE %d", i + 1);
        cairo_show_text(cr, heading);

        cairo_set_font_size(cr, 14.0);
        cairo_move_to(cr, 72.0, 150.0);
        g_autofree char *needle = g_strdup_printf("NEEDLE_PAGE_%d", i);
        cairo_show_text(cr, needle);

        cairo_show_page(cr);
    }

    cairo_destroy(cr);
    cairo_surface_finish(surf);
    cairo_surface_destroy(surf);
    return g_steal_pointer(&tmpl);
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

typedef struct {
    int   total_slots;
    int   populated_slots;
    gsize total_bytes;
    int   target_page;
    gboolean target_has_paintable;
    int   tone_paper_count;
    int   tone_sepia_count;
    int   tone_dark_count;
} SlotStats;

static void
collect_pdf_slot_stats(ViewerPdfView *view, int target_page, SlotStats *out)
{
    memset(out, 0, sizeof(*out));
    out->target_page = target_page;

    GtkWidget *scroll = viewer_pdf_view_get_widget(view);
    GtkWidget *vp = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(scroll));
    GtkWidget *pages_box = GTK_IS_VIEWPORT(vp) ? gtk_viewport_get_child(GTK_VIEWPORT(vp)) : vp;
    g_assert_nonnull(pages_box);

    int page_idx = 0;
    for (GtkWidget *row = gtk_widget_get_first_child(pages_box);
         row != NULL;
         row = gtk_widget_get_next_sibling(row)) {
        for (GtkWidget *ov = gtk_widget_get_first_child(row);
             ov != NULL;
             ov = gtk_widget_get_next_sibling(ov)) {
            g_assert_true(GTK_IS_OVERLAY(ov));
            if (gtk_widget_has_css_class(ov, "tone-paper"))
                out->tone_paper_count++;
            if (gtk_widget_has_css_class(ov, "tone-sepia"))
                out->tone_sepia_count++;
            if (gtk_widget_has_css_class(ov, "tone-dark"))
                out->tone_dark_count++;

            GtkWidget *pic = gtk_overlay_get_child(GTK_OVERLAY(ov));
            g_assert_true(GTK_IS_PICTURE(pic));
            GdkPaintable *paint = gtk_picture_get_paintable(GTK_PICTURE(pic));
            if (paint) {
                out->populated_slots++;
                if (GDK_IS_TEXTURE(paint)) {
                    int w = gdk_texture_get_width(GDK_TEXTURE(paint));
                    int h = gdk_texture_get_height(GDK_TEXTURE(paint));
                    out->total_bytes += (gsize)w * (gsize)h * 4u;
                }
                if (page_idx == target_page)
                    out->target_has_paintable = TRUE;
            }
            out->total_slots++;
            page_idx++;
        }
    }
}

static gboolean
wait_for_page_rendered(ViewerPdfView *view, int page_index, int timeout_ms)
{
    gint64 deadline = g_get_monotonic_time() + (gint64)timeout_ms * 1000;
    while (g_get_monotonic_time() < deadline) {
        while (g_main_context_iteration(NULL, FALSE)) {
        }
        SlotStats st;
        collect_pdf_slot_stats(view, page_index, &st);
        if (st.target_has_paintable)
            return TRUE;
        g_usleep(5000);
    }
    return FALSE;
}

static void
test_pdf_lru_eviction_and_byte_budget(void)
{
    if (!gtk_init_check() || !gdk_display_get_default()) {
        g_test_skip("No display available for GTK4 PDF tests");
        return;
    }

    g_autofree char *pdf_path = generate_test_pdf(TEST_PDF_PAGES);
    g_autoptr(GFile) file = g_file_new_for_path(pdf_path);

    GtkWidget *win = gtk_window_new();
    gtk_window_set_default_size(GTK_WINDOW(win), 1000, 760);

    ViewerPdfView *view = viewer_pdf_view_new(NULL, NULL, NULL);
    gtk_window_set_child(GTK_WINDOW(win), viewer_pdf_view_get_widget(view));
    gtk_window_present(GTK_WINDOW(win));
    pump_main_loop_ms(120);

    g_autoptr(GError) err = NULL;
    g_assert_cmpint(viewer_pdf_view_load_file(view, file, NULL, &err), ==, VIEWER_PDF_LOAD_OK);
    g_assert_no_error(err);
    g_assert_cmpint(viewer_pdf_view_get_num_pages(view), ==, TEST_PDF_PAGES);

    /* Zoom to >= 2.0x scale */
    viewer_pdf_view_set_zoom_fit(view, VIEWER_FIT_ACTUAL);
    while (viewer_pdf_view_get_zoom(view) < 2.0)
        viewer_pdf_view_step_zoom(view, 1);
    pump_main_loop_ms(80);

    /* Scroll through 100 pages in steps and check bounds at every stop */
    for (int p = 0; p < TEST_PDF_PAGES; p += 5) {
        viewer_pdf_view_jump_to_page(view, p);
        g_assert_true(wait_for_page_rendered(view, p, 3000));
        pump_main_loop_ms(60);

        SlotStats st;
        collect_pdf_slot_stats(view, p, &st);
        g_assert_cmpint(st.total_slots, ==, TEST_PDF_PAGES);
        g_assert_true(st.target_has_paintable);
        g_assert_cmpint(st.populated_slots, <=, TEST_LRU_CAP);
        g_assert_cmpuint(st.total_bytes, <=, TEST_LRU_MAX_BYTE);
    }

    /* Page 0 must have been evicted and its GtkPicture paintable cleared */
    SlotStats st0;
    collect_pdf_slot_stats(view, 0, &st0);
    g_assert_false(st0.target_has_paintable);

    /* Scrolling back to page 0 must automatically re-render it */
    viewer_pdf_view_jump_to_page(view, 0);
    g_assert_true(wait_for_page_rendered(view, 0, 3000));

    /* Now zoom to >= 3.0x scale where each US Letter page is ~17.45 MB (192 MB caps below 12 pages) */
    while (viewer_pdf_view_get_zoom(view) < 3.0)
        viewer_pdf_view_step_zoom(view, 1);
    pump_main_loop_ms(80);

    for (int p = 0; p < 60; p += 3) {
        viewer_pdf_view_jump_to_page(view, p);
        g_assert_true(wait_for_page_rendered(view, p, 4000));
        pump_main_loop_ms(60);

        SlotStats st;
        collect_pdf_slot_stats(view, p, &st);
        g_assert_true(st.target_has_paintable);
        g_assert_cmpint(st.populated_slots, <=, TEST_LRU_CAP);
        g_assert_cmpuint(st.total_bytes, <=, TEST_LRU_MAX_BYTE);
    }

    viewer_pdf_view_free(view);
    gtk_window_destroy(GTK_WINDOW(win));
    pump_main_loop_ms(50);
    g_unlink(pdf_path);
}

static void
test_pdf_layout_height_stability(void)
{
    if (!gtk_init_check() || !gdk_display_get_default()) {
        g_test_skip("No display available for GTK4 PDF tests");
        return;
    }

    g_autofree char *pdf_path = generate_test_pdf(30);
    g_autoptr(GFile) file = g_file_new_for_path(pdf_path);

    GtkWidget *win = gtk_window_new();
    gtk_window_set_default_size(GTK_WINDOW(win), 1000, 760);

    ViewerPdfView *view = viewer_pdf_view_new(NULL, NULL, NULL);
    GtkWidget *scroll = viewer_pdf_view_get_widget(view);
    gtk_window_set_child(GTK_WINDOW(win), scroll);
    gtk_window_present(GTK_WINDOW(win));
    pump_main_loop_ms(120);

    g_assert_cmpint(viewer_pdf_view_load_file(view, file, NULL, NULL), ==, VIEWER_PDF_LOAD_OK);
    viewer_pdf_view_set_zoom_fit(view, VIEWER_FIT_ACTUAL);
    pump_main_loop_ms(100);

    GtkWidget *vp = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(scroll));
    GtkWidget *pages_box = GTK_IS_VIEWPORT(vp) ? gtk_viewport_get_child(GTK_VIEWPORT(vp)) : vp;
    GtkAdjustment *vadj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroll));

    /* Check both 1P and 2P SPREAD modes */
    for (int mode = 0; mode < 2; mode++) {
        viewer_pdf_view_set_spread(view, mode == 1);
        pump_main_loop_ms(100);

        viewer_pdf_view_jump_to_page(view, 0);
        g_assert_true(wait_for_page_rendered(view, 0, 3000));
        pump_main_loop_ms(60);

        int height_before = gtk_widget_get_height(pages_box);
        g_assert_cmpint(height_before, >, 0);

        /* Scroll through > PDF_LRU_CAPACITY distinct pages to deterministically evict page 0 */
        for (int p = 2; p < 30; p += 2) {
            viewer_pdf_view_jump_to_page(view, p);
            g_assert_true(wait_for_page_rendered(view, p, 3000));
        }
        pump_main_loop_ms(80);

        double scroll_at_end = gtk_adjustment_get_value(vadj);
        int height_after = gtk_widget_get_height(pages_box);
        g_assert_cmpint(height_after, ==, height_before);

        /* Verify page 0 was evicted and scroll value did not jump */
        SlotStats st0;
        collect_pdf_slot_stats(view, 0, &st0);
        g_assert_false(st0.target_has_paintable);
        g_assert_cmpfloat(fabs(gtk_adjustment_get_value(vadj) - scroll_at_end), <, 1.0);
    }

    viewer_pdf_view_free(view);
    gtk_window_destroy(GTK_WINDOW(win));
    pump_main_loop_ms(50);
    g_unlink(pdf_path);
}

static void
test_pdf_tone_classes_and_search(void)
{
    if (!gtk_init_check() || !gdk_display_get_default()) {
        g_test_skip("No display available for GTK4 PDF tests");
        return;
    }

    g_autofree char *pdf_path = generate_test_pdf(25);
    g_autoptr(GFile) file = g_file_new_for_path(pdf_path);

    GtkWidget *win = gtk_window_new();
    gtk_window_set_default_size(GTK_WINDOW(win), 900, 700);

    ViewerPdfView *view = viewer_pdf_view_new(NULL, NULL, NULL);
    gtk_window_set_child(GTK_WINDOW(win), viewer_pdf_view_get_widget(view));
    gtk_window_present(GTK_WINDOW(win));
    pump_main_loop_ms(100);

    g_assert_cmpint(viewer_pdf_view_load_file(view, file, NULL, NULL), ==, VIEWER_PDF_LOAD_OK);
    pump_main_loop_ms(80);

    SlotStats st;
    collect_pdf_slot_stats(view, 0, &st);
    g_assert_cmpint(st.tone_paper_count, ==, 25);
    g_assert_cmpint(st.tone_sepia_count, ==, 0);
    g_assert_cmpint(st.tone_dark_count, ==, 0);

    viewer_pdf_view_set_tone(view, KAJO_PDF_TONE_SEPIA);
    collect_pdf_slot_stats(view, 0, &st);
    g_assert_cmpint(st.tone_paper_count, ==, 0);
    g_assert_cmpint(st.tone_sepia_count, ==, 25);
    g_assert_cmpint(st.tone_dark_count, ==, 0);

    viewer_pdf_view_set_tone(view, KAJO_PDF_TONE_DARK);
    collect_pdf_slot_stats(view, 0, &st);
    g_assert_cmpint(st.tone_paper_count, ==, 0);
    g_assert_cmpint(st.tone_sepia_count, ==, 0);
    g_assert_cmpint(st.tone_dark_count, ==, 25);

    /* Search highlights work and survive eviction + re-render */
    viewer_pdf_view_set_search(view, "NEEDLE_PAGE_0", FALSE);
    g_assert_cmpint(viewer_pdf_view_get_search_total(view), ==, 1);
    g_assert_cmpint(viewer_pdf_view_get_search_index(view), ==, 0);
    g_assert_true(wait_for_page_rendered(view, 0, 3000));

    /* Scroll away across > PDF_LRU_CAPACITY distinct pages to evict page 0, then return */
    for (int p = 2; p < 25; p += 1) {
        if (p > 15)
            break;
        viewer_pdf_view_jump_to_page(view, p);
        g_assert_true(wait_for_page_rendered(view, p, 3000));
    }
    viewer_pdf_view_jump_to_page(view, 0);
    g_assert_true(wait_for_page_rendered(view, 0, 3000));
    g_assert_cmpint(viewer_pdf_view_get_search_total(view), ==, 1);

    viewer_pdf_view_free(view);
    gtk_window_destroy(GTK_WINDOW(win));
    pump_main_loop_ms(50);
    g_unlink(pdf_path);
}

typedef struct {
    int total_thumbs;
    int rendered_thumbs;
    int max_w;
    int max_h;
} ThumbStats;

static void
walk_for_thumb_pics(GtkWidget *w, ThumbStats *out)
{
    if (!w)
        return;
    if (GTK_IS_PICTURE(w) && gtk_widget_has_css_class(w, "viewer-thumb-preview")) {
        out->total_thumbs++;
        GdkPaintable *p = gtk_picture_get_paintable(GTK_PICTURE(w));
        if (p) {
            out->rendered_thumbs++;
            if (GDK_IS_TEXTURE(p)) {
                int tw = gdk_texture_get_width(GDK_TEXTURE(p));
                int th = gdk_texture_get_height(GDK_TEXTURE(p));
                out->max_w = MAX(out->max_w, tw);
                out->max_h = MAX(out->max_h, th);
            }
        }
        return;
    }
    for (GtkWidget *c = gtk_widget_get_first_child(w); c != NULL; c = gtk_widget_get_next_sibling(c)) {
        walk_for_thumb_pics(c, out);
    }
}

static void
collect_thumb_stats(ViewerSidebar *sb, ThumbStats *out)
{
    memset(out, 0, sizeof(*out));
    walk_for_thumb_pics(viewer_sidebar_get_widget(sb), out);
}

static void
test_sidebar_gated_async_thumbnails(void)
{
    if (!gtk_init_check() || !gdk_display_get_default()) {
        g_test_skip("No display available for GTK4 PDF tests");
        return;
    }

    g_autofree char *pdf_path = generate_test_pdf(20);
    g_autoptr(GFile) file = g_file_new_for_path(pdf_path);
    PopplerDocument *doc = poppler_document_new_from_gfile(file, NULL, NULL, NULL);
    g_assert_nonnull(doc);

    GtkWidget *win = gtk_window_new();
    gtk_window_set_default_size(GTK_WINDOW(win), 400, 600);

    ViewerSidebar *sb = viewer_sidebar_new(NULL, NULL, NULL);
    GtkWidget *sb_w = viewer_sidebar_get_widget(sb);
    /* Start with sidebar hidden (unmapped) */
    gtk_widget_set_visible(sb_w, FALSE);
    gtk_window_set_child(GTK_WINDOW(win), sb_w);
    gtk_window_present(GTK_WINDOW(win));
    pump_main_loop_ms(100);

    viewer_sidebar_set_mode(sb, VIEWER_KIND_PDF);
    viewer_sidebar_set_pdf_doc(sb, doc);
    pump_main_loop_ms(250);

    /* Hidden sidebar -> zero thumbnail renders */
    ThumbStats st;
    collect_thumb_stats(sb, &st);
    g_assert_cmpint(st.total_thumbs, ==, 20);
    g_assert_cmpint(st.rendered_thumbs, ==, 0);

    /* Visible sidebar on default outline tab -> still zero thumbnail renders */
    gtk_widget_set_visible(sb_w, TRUE);
    pump_main_loop_ms(250);
    collect_thumb_stats(sb, &st);
    g_assert_cmpint(st.rendered_thumbs, ==, 0);

    /* Switch to PAGES tab -> async thumbnail rendering begins */
    viewer_sidebar_toggle_pdf_tab(sb, TRUE);
    gint64 deadline = g_get_monotonic_time() + 5000 * 1000;
    while (g_get_monotonic_time() < deadline) {
        while (g_main_context_iteration(NULL, FALSE)) {
        }
        collect_thumb_stats(sb, &st);
        if (st.rendered_thumbs >= 4)
            break;
        g_usleep(5000);
    }
    g_assert_cmpint(st.rendered_thumbs, >=, 4);
    g_assert_cmpint(st.max_w, >, 0);
    g_assert_cmpint(st.max_h, >, 0);
    g_assert_cmpint(st.max_w, <=, 110);
    g_assert_cmpint(st.max_h, <=, 142);

    /* Switch back to outline tab -> thumbnail queue pauses */
    viewer_sidebar_toggle_pdf_tab(sb, FALSE);
    pump_main_loop_ms(120);
    collect_thumb_stats(sb, &st);
    int count_after_pause = st.rendered_thumbs;
    pump_main_loop_ms(250);
    collect_thumb_stats(sb, &st);
    g_assert_cmpint(st.rendered_thumbs, ==, count_after_pause);

    /* Switch back to PAGES tab -> resumes and finishes all 20 thumbnails */
    viewer_sidebar_toggle_pdf_tab(sb, TRUE);
    deadline = g_get_monotonic_time() + 8000 * 1000;
    while (g_get_monotonic_time() < deadline) {
        while (g_main_context_iteration(NULL, FALSE)) {
        }
        collect_thumb_stats(sb, &st);
        if (st.rendered_thumbs == 20)
            break;
        g_usleep(5000);
    }
    g_assert_cmpint(st.rendered_thumbs, ==, 20);
    g_assert_cmpint(st.max_w, <=, 110);
    g_assert_cmpint(st.max_h, <=, 142);

    /* Reset doc and test unmap cancellation mid-flight */
    viewer_sidebar_set_pdf_doc(sb, doc);
    pump_main_loop_ms(20);
    gtk_widget_set_visible(sb_w, FALSE);
    pump_main_loop_ms(120);

    viewer_sidebar_free(sb);
    g_object_unref(doc);
    gtk_window_destroy(GTK_WINDOW(win));
    pump_main_loop_ms(50);
    g_unlink(pdf_path);
}

static void
test_pdf_rapid_switch_cancel_in_flight(void)
{
    if (!gtk_init_check() || !gdk_display_get_default()) {
        g_test_skip("No display available for GTK4 PDF tests");
        return;
    }

    const int pages_a = 20;
    const int pages_b = 12;
    g_autofree char *pdf_a = generate_test_pdf(pages_a);
    g_autofree char *pdf_b = generate_test_pdf(pages_b);
    g_autoptr(GFile) file_a = g_file_new_for_path(pdf_a);
    g_autoptr(GFile) file_b = g_file_new_for_path(pdf_b);

    GtkWidget *win = gtk_window_new();
    gtk_window_set_default_size(GTK_WINDOW(win), 1000, 760);

    ViewerPdfView *view = viewer_pdf_view_new(NULL, NULL, NULL);
    gtk_window_set_child(GTK_WINDOW(win), viewer_pdf_view_get_widget(view));
    gtk_window_present(GTK_WINDOW(win));
    pump_main_loop_ms(100);

    g_autoptr(GError) err = NULL;
    g_assert_cmpint(viewer_pdf_view_load_file(view, file_a, NULL, &err), ==, VIEWER_PDF_LOAD_OK);
    g_assert_no_error(err);

    /* Zoom in so each async page render takes non-trivial time, maximizing
     * in-flight cancellation and cross-generation callback overlap. */
    viewer_pdf_view_set_zoom_fit(view, VIEWER_FIT_ACTUAL);
    while (viewer_pdf_view_get_zoom(view) < 3.0)
        viewer_pdf_view_step_zoom(view, 1);

    /* Rapidly alternate documents across the 30ms render-dispatch boundary to
     * exercise both pre-render and post-render cancellation and stale doc_gen
     * callbacks without triggering GLib criticals. */
    const int n_switches = 36;
    for (int i = 0; i < n_switches; i++) {
        gboolean use_b = (i % 2 == 1);
        GFile *target_file = use_b ? file_b : file_a;
        int expected_pages = use_b ? pages_b : pages_a;

        g_assert_cmpint(viewer_pdf_view_load_file(view, target_file, NULL, &err),
                        ==, VIEWER_PDF_LOAD_OK);
        g_assert_no_error(err);
        g_assert_cmpint(viewer_pdf_view_get_num_pages(view), ==, expected_pages);

        viewer_pdf_view_jump_to_page(view, (i * 3) % expected_pages);
        if (i % 3 == 0) {
            /* Wait until the 30ms viewport timer is due, dispatch it, and
             * cancel immediately to race with worker thread startup. */
            g_usleep(31000);
            while (g_main_context_iteration(NULL, FALSE)) {
            }
        } else if (i % 3 == 1) {
            pump_main_loop_ms(38);
        } else {
            pump_main_loop_ms(12);
        }
    }

    /* Final document (file_b, pages_b) must settle and render cleanly. */
    viewer_pdf_view_jump_to_page(view, 0);
    g_assert_true(wait_for_page_rendered(view, 0, 5000));
    pump_main_loop_ms(120);

    SlotStats st;
    collect_pdf_slot_stats(view, 0, &st);
    g_assert_cmpint(st.total_slots, ==, pages_b);
    g_assert_true(st.target_has_paintable);
    g_assert_cmpint(st.populated_slots, <=, TEST_LRU_CAP);
    g_assert_cmpuint(st.total_bytes, <=, TEST_LRU_MAX_BYTE);

    /* Also exercise freeing/detaching the view while a render is in flight. */
    g_assert_cmpint(viewer_pdf_view_load_file(view, file_a, NULL, &err), ==, VIEWER_PDF_LOAD_OK);
    g_assert_no_error(err);
    viewer_pdf_view_jump_to_page(view, 5);
    pump_main_loop_ms(35);

    viewer_pdf_view_free(view);
    gtk_window_destroy(GTK_WINDOW(win));
    pump_main_loop_ms(150);

    g_unlink(pdf_a);
    g_unlink(pdf_b);
}

static void
test_pdf_view_clear(void)
{
    if (!gtk_init_check() || !gdk_display_get_default()) {
        g_test_skip("No display available for GTK4 PDF tests");
        return;
    }

    g_autofree char *pdf_path = generate_test_pdf(10);
    g_autoptr(GFile) file = g_file_new_for_path(pdf_path);

    GtkWidget *win = gtk_window_new();
    gtk_window_set_default_size(GTK_WINDOW(win), 900, 700);

    ViewerPdfView *view = viewer_pdf_view_new(NULL, NULL, NULL);
    gtk_window_set_child(GTK_WINDOW(win), viewer_pdf_view_get_widget(view));
    gtk_window_present(GTK_WINDOW(win));
    pump_main_loop_ms(100);

    g_autoptr(GError) err = NULL;
    g_assert_cmpint(viewer_pdf_view_load_file(view, file, NULL, &err), ==, VIEWER_PDF_LOAD_OK);
    g_assert_no_error(err);
    viewer_pdf_view_set_tone(view, KAJO_PDF_TONE_DARK);
    viewer_pdf_view_set_spread(view, TRUE);
    g_assert_true(wait_for_page_rendered(view, 0, 3000));

    SlotStats before;
    collect_pdf_slot_stats(view, 0, &before);
    g_assert_cmpint(before.total_slots, ==, 10);
    g_assert_cmpint(before.populated_slots, >=, 1);
    g_assert_cmpuint(before.total_bytes, >, 0);
    g_assert_nonnull(viewer_pdf_view_get_document(view));
    g_assert_nonnull(viewer_pdf_view_get_render_document(view));

    viewer_pdf_view_clear(view);
    pump_main_loop_ms(80);

    SlotStats after;
    collect_pdf_slot_stats(view, 0, &after);
    g_assert_cmpint(viewer_pdf_view_get_num_pages(view), ==, 0);
    g_assert_null(viewer_pdf_view_get_document(view));
    g_assert_null(viewer_pdf_view_get_render_document(view));
    g_assert_cmpint(after.total_slots, ==, 0);
    g_assert_cmpint(after.populated_slots, ==, 0);
    g_assert_cmpuint(after.total_bytes, ==, 0);

    /* User preferences must survive clear */
    g_assert_cmpint(viewer_pdf_view_get_tone(view), ==, KAJO_PDF_TONE_DARK);
    g_assert_true(viewer_pdf_view_get_spread(view));

    /* Reloading after clear must work cleanly */
    g_assert_cmpint(viewer_pdf_view_load_file(view, file, NULL, &err), ==, VIEWER_PDF_LOAD_OK);
    g_assert_no_error(err);
    g_assert_true(wait_for_page_rendered(view, 0, 3000));

    viewer_pdf_view_free(view);
    gtk_window_destroy(GTK_WINDOW(win));
    pump_main_loop_ms(50);
    g_unlink(pdf_path);
}

int
main(int argc, char *argv[])
{
    g_test_init(&argc, &argv, NULL);

    g_test_add_func("/viewer-pdf/lru-eviction-and-byte-budget", test_pdf_lru_eviction_and_byte_budget);
    g_test_add_func("/viewer-pdf/layout-height-stability", test_pdf_layout_height_stability);
    g_test_add_func("/viewer-pdf/tone-css-classes-and-search", test_pdf_tone_classes_and_search);
    g_test_add_func("/viewer-pdf/sidebar-gated-async-thumbnails", test_sidebar_gated_async_thumbnails);
    g_test_add_func("/viewer-pdf/rapid-switch-cancel-in-flight", test_pdf_rapid_switch_cancel_in_flight);
    g_test_add_func("/viewer-pdf/view-clear", test_pdf_view_clear);

    return g_test_run();
}
