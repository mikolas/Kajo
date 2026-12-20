/* test_comp_window_info.c — unit tests for comp_window_list_info bounds/sizing
 * contract and comp_window_get_info single-window lookup. */
#include "../src/comp/comp_window_private.h"

#include <glib.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <talloc.h>
#include <unistd.h>
#include <wlr/backend/headless.h>
#include <wlr/render/allocator.h>
#include <wlr/render/pixman.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_ext_foreign_toplevel_list_v1.h>
#include <wlr/types/wlr_ext_image_capture_source_v1.h>

static CompServer *
make_test_server(void)
{
    CompServer *s = talloc_zero(NULL, CompServer);
    g_assert_nonnull(s);
    wl_list_init(&s->outputs);
    wl_list_init(&s->keyboards);
    wl_list_init(&s->input_devs);
    wl_list_init(&s->windows);
    wl_list_init(&s->layer_surfaces);
    wl_list_init(&s->xwayland_wins);

    CompLayoutConfig lcfg;
    comp_layout_config_defaults(&lcfg);
    s->layout = comp_layout_new(&lcfg);
    g_assert_nonnull(s->layout);
    return s;
}

static void
free_test_server(CompServer *s)
{
    if (!s)
        return;
    comp_layout_free(s->layout);
    s->layout = NULL;
    talloc_free(s);
}

static CompWindow *
add_test_window(CompServer *s, const char *title, const char *app_id,
                bool mapped, bool floating, bool fullscreen, bool urgent,
                uint64_t focus_ts, bool add_to_layout)
{
    CompWindow *w = talloc_zero(s, CompWindow);
    g_assert_nonnull(w);
    w->server          = s;
    w->id              = comp_win_alloc_id(s, w);
    w->title           = title ? talloc_strdup(w, title) : NULL;
    w->app_id          = app_id ? talloc_strdup(w, app_id) : NULL;
    w->mapped          = mapped;
    w->is_floating     = floating;
    w->is_fullscreen   = fullscreen;
    w->is_urgent       = urgent;
    w->focus_timestamp = focus_ts;
    wl_list_insert(s->windows.prev, &w->link);
    if (add_to_layout && s->layout)
        g_assert_true(comp_layout_add_window(s->layout, w->id));
    return w;
}

static void
test_list_info_null_and_empty(void)
{
    g_assert_cmpuint(comp_window_list_info(NULL, NULL, 0), ==, 0);

    CompWindowInfo dummy;
    memset(&dummy, 0xA5, sizeof(dummy));
    g_assert_cmpuint(comp_window_list_info(NULL, &dummy, 1), ==, 0);

    CompServer *s = make_test_server();
    g_assert_cmpuint(comp_window_list_info(s, NULL, 0), ==, 0);
    g_assert_cmpuint(comp_window_list_info(s, NULL, 8), ==, 0);
    g_assert_cmpuint(comp_window_list_info(s, &dummy, 1), ==, 0);

    /* Unmapped windows must not be counted or written. */
    add_test_window(s, "Hidden", "org.kajo.hidden", false, false, false, false, 1, false);
    g_assert_cmpuint(comp_window_list_info(s, NULL, 0), ==, 0);
    g_assert_cmpuint(comp_window_list_info(s, &dummy, 1), ==, 0);

    free_test_server(s);
}

static void
test_list_info_max_out_zero(void)
{
    CompServer *s = make_test_server();
    add_test_window(s, "One", "app.one", true, false, false, false, 10, true);
    add_test_window(s, "Two", "app.two", true, false, false, false, 20, true);

    g_assert_cmpuint(comp_window_list_info(s, NULL, 0), ==, 2);

    CompWindowInfo sentinel;
    memset(&sentinel, 0x5A, sizeof(sentinel));
    CompWindowInfo copy = sentinel;
    g_assert_cmpuint(comp_window_list_info(s, &sentinel, 0), ==, 0);
    g_assert_cmpmem(&sentinel, sizeof(sentinel), &copy, sizeof(copy));

    free_test_server(s);
}

static void
test_list_info_truncation_and_bounds(void)
{
    CompServer *s = make_test_server();
    CompWindow *w1 = add_test_window(s, "Win 1", "app.1", true, false, false, false, 100, true);
    add_test_window(s, "Unmapped", "app.unmapped", false, false, false, false, 150, false);
    CompWindow *w2 = add_test_window(s, "Win 2", "app.2", true, true, false, true, 200, true);
    CompWindow *w3 = add_test_window(s, "Win 3", "app.3", true, false, true, false, 300, true);
    CompWindow *w4 = add_test_window(s, NULL, NULL, true, false, false, false, 400, true);
    CompWindow *w5 = add_test_window(s, "Win 5", "app.5", true, false, false, false, 500, true);

    /* out == NULL returns total mapped count regardless of max_out. */
    g_assert_cmpuint(comp_window_list_info(s, NULL, 0), ==, 5);
    g_assert_cmpuint(comp_window_list_info(s, NULL, 2), ==, 5);

    /* Exact-sized heap buffer for truncation: ASan catches any OOB write. */
    CompWindowInfo *small = calloc(2, sizeof(*small));
    g_assert_nonnull(small);
    size_t n_small = comp_window_list_info(s, small, 2);
    g_assert_cmpuint(n_small, ==, 2);
    g_assert_cmpuint(small[0].id, ==, w1->id);
    g_assert_cmpstr(small[0].title, ==, "Win 1");
    g_assert_cmpstr(small[0].app_id, ==, "app.1");
    g_assert_cmpuint(small[1].id, ==, w2->id);
    g_assert_cmpstr(small[1].title, ==, "Win 2");
    g_assert_cmpstr(small[1].app_id, ==, "app.2");
    g_assert_true(small[1].is_floating);
    g_assert_true(small[1].is_urgent);
    free(small);

    /* Sentinel slot past max_out must remain untouched. */
    CompWindowInfo buf[4];
    memset(buf, 0xCC, sizeof(buf));
    CompWindowInfo canary = buf[3];
    size_t n_three = comp_window_list_info(s, buf, 3);
    g_assert_cmpuint(n_three, ==, 3);
    g_assert_cmpuint(buf[0].id, ==, w1->id);
    g_assert_cmpuint(buf[1].id, ==, w2->id);
    g_assert_cmpuint(buf[2].id, ==, w3->id);
    g_assert_true(buf[2].is_fullscreen);
    g_assert_cmpmem(&buf[3], sizeof(buf[3]), &canary, sizeof(canary));

    /* Over-sized buffer returns actual mapped count (5). */
    CompWindowInfo full[8];
    size_t n_full = comp_window_list_info(s, full, 8);
    g_assert_cmpuint(n_full, ==, 5);
    g_assert_cmpuint(full[3].id, ==, w4->id);
    g_assert_cmpstr(full[3].title, ==, "");
    g_assert_cmpstr(full[3].app_id, ==, "");
    g_assert_cmpuint(full[4].id, ==, w5->id);
    g_assert_true(full[4].is_focused);

    free_test_server(s);
}

static void
test_get_info_lookup(void)
{
    CompServer *s = make_test_server();
    CompWindow *mapped_w = add_test_window(s, "Editor", "org.kajo.IDE",
                                           true, true, false, true, 4242, true);
    CompWindow *null_meta_w = add_test_window(s, NULL, NULL,
                                              true, false, true, false, 777, true);
    CompWindow *unmapped_w = add_test_window(s, "Unmapped", "org.kajo.unmapped",
                                             false, false, false, false, 99, false);

    CompWindowInfo info;
    memset(&info, 0, sizeof(info));

    /* Null/zero argument guards. */
    g_assert_false(comp_window_get_info(NULL, mapped_w->id, &info));
    g_assert_false(comp_window_get_info(s, mapped_w->id, NULL));
    g_assert_false(comp_window_get_info(s, 0, &info));

    /* Mapped window with full metadata. */
    g_assert_true(comp_window_get_info(s, mapped_w->id, &info));
    g_assert_cmpuint(info.id, ==, mapped_w->id);
    g_assert_cmpstr(info.title, ==, "Editor");
    g_assert_cmpstr(info.app_id, ==, "org.kajo.IDE");
    g_assert_cmpuint(info.workspace_idx, ==, 1);
    g_assert_false(info.is_focused);
    g_assert_true(info.is_floating);
    g_assert_false(info.is_fullscreen);
    g_assert_true(info.is_urgent);
    g_assert_cmpuint(info.focus_timestamp, ==, 4242);

    /* Mapped window with NULL title/app_id defaults to empty strings and is focused. */
    g_assert_true(comp_window_get_info(s, null_meta_w->id, &info));
    g_assert_cmpuint(info.id, ==, null_meta_w->id);
    g_assert_cmpstr(info.title, ==, "");
    g_assert_cmpstr(info.app_id, ==, "");
    g_assert_true(info.is_focused);
    g_assert_true(info.is_fullscreen);

    /* Unmapped window returns false. */
    g_assert_false(comp_window_get_info(s, unmapped_w->id, &info));

    /* Invalid / out-of-range IDs return false. */
    g_assert_false(comp_window_get_info(s, 0xdeadbeef00009999ULL, &info));
    g_assert_false(comp_window_get_info(s, ((uint64_t)999 << 32) | 1u, &info));

    /* Stale generational ID after free + slot reuse returns false. */
    CompWinId stale_id = mapped_w->id;
    comp_win_free_id(s, stale_id);
    g_assert_false(comp_window_get_info(s, stale_id, &info));

    CompWindow *reused_w = add_test_window(s, "Reused", "org.kajo.reused",
                                           true, false, false, false, 9001, true);
    g_assert_cmpuint(reused_w->id, !=, stale_id);
    g_assert_false(comp_window_get_info(s, stale_id, &info));
    g_assert_true(comp_window_get_info(s, reused_w->id, &info));
    g_assert_cmpstr(info.title, ==, "Reused");

    free_test_server(s);
}

static void
test_switcher_many_windows_and_empty(void)
{
    CompServer *s = make_test_server();

    /* Zero mapped windows: collect_candidates returns 0 without allocating. */
    comp_switcher_step(s, true, COMP_SWITCH_SCOPE_ALL, false, 0);
    g_assert_false(comp_switcher_is_active(s));

    /* More than 64 mapped windows: comp_switcher_step(same_app=true) must look up
     * the focused window via comp_window_get_info without a fixed 64-entry scan,
     * and collect_candidates must size its buffer via comp_window_list_info(NULL). */
    for (int i = 0; i < 69; i++)
        add_test_window(s, "Other", "org.kajo.other", true, false, false, false, (uint64_t)(i + 1), true);
    add_test_window(s, "Solo", "org.kajo.solo", true, false, false, false, 100, true);

    g_assert_cmpuint(comp_window_list_info(s, NULL, 0), ==, 70);
    comp_switcher_step(s, true, COMP_SWITCH_SCOPE_ALL, true, 0);
    g_assert_false(comp_switcher_is_active(s));

    free_test_server(s);
}

static void
test_switcher_live_metadata_and_stale_id(void)
{
    CompServer *s = make_test_server();
    s->scene = wlr_scene_create();
    g_assert_nonnull(s->scene);
    s->tree_overlay = wlr_scene_tree_create(&s->scene->tree);
    g_assert_nonnull(s->tree_overlay);

    CompWindow *w1 = add_test_window(s, "Initial Title 1", "org.kajo.app",
                                     true, false, false, false, 300, true);
    CompWindow *w2 = add_test_window(s, "Initial Title 2", "org.kajo.app",
                                     true, false, false, true, 200, true);
    CompWindow *w3 = add_test_window(s, "Initial Title 3", "org.kajo.other",
                                     true, false, false, false, 100, true);

    /* Open switcher with held modifier so it stays active and renders cards. */
    comp_switcher_step(s, true, COMP_SWITCH_SCOPE_ALL, false, COMP_MOD_ALT);
    g_assert_true(comp_switcher_is_active(s));

    /* Simulate update_window_strings(): free old buffers and allocate replacements.
     * Previously this left dangling pointers in CompSwitcher->items that triggered
     * heap-use-after-free in comp_text_render_label() on subsequent rebuilds. */
    talloc_free(w1->title);
    talloc_free(w1->app_id);
    w1->title  = talloc_strdup(w1, "Updated Live Title 1");
    w1->app_id = talloc_strdup(w1, "org.kajo.app.renamed");

    talloc_free(w2->title);
    w2->title = talloc_strdup(w2, "");
    talloc_free(w2->app_id);
    w2->app_id = talloc_strdup(w2, "org.kajo.fallback");

    /* Live metadata refresh for visible cards and offscreen/unknown IDs. */
    comp_switcher_on_window_metadata(s, w1->id);
    comp_switcher_on_window_metadata(s, w2->id);
    comp_switcher_on_window_metadata(s, 0);
    comp_switcher_on_window_metadata(s, 0xdeadbeef00009999ULL);

    /* Step forward and backward to force scene rebuilds with updated strings. */
    comp_switcher_step(s, true, COMP_SWITCH_SCOPE_ALL, false, COMP_MOD_ALT);
    comp_switcher_step(s, false, COMP_SWITCH_SCOPE_ALL, false, COMP_MOD_ALT);
    g_assert_true(comp_switcher_is_active(s));

    /* Stale ID fallback: invalidate w3's generational ID without unmapping it
     * from the switcher, then rebuild the scene; must fall back to "(untitled)"
     * safely without UB or uninitialized reads. */
    CompWinId stale_id = w3->id;
    comp_win_free_id(s, stale_id);
    comp_switcher_step(s, true, COMP_SWITCH_SCOPE_ALL, false, COMP_MOD_ALT);
    g_assert_true(comp_switcher_is_active(s));

    comp_switcher_cancel(s);
    g_assert_false(comp_switcher_is_active(s));

    /* same_app switcher: changing app_id while open must preserve the active
     * switcher session and avoid crashing on metadata refresh or stepping. */
    talloc_free(w1->app_id);
    w1->app_id = talloc_strdup(w1, "org.kajo.same");
    talloc_free(w2->app_id);
    w2->app_id = talloc_strdup(w2, "org.kajo.same");

    comp_switcher_step(s, true, COMP_SWITCH_SCOPE_ALL, true, COMP_MOD_ALT);
    g_assert_true(comp_switcher_is_active(s));

    talloc_free(w2->app_id);
    w2->app_id = talloc_strdup(w2, "org.kajo.changed");
    comp_switcher_on_window_metadata(s, w2->id);
    g_assert_true(comp_switcher_is_active(s));

    comp_switcher_step(s, true, COMP_SWITCH_SCOPE_ALL, true, COMP_MOD_ALT);
    g_assert_true(comp_switcher_is_active(s));

    comp_switcher_cancel(s);
    g_assert_false(comp_switcher_is_active(s));

    wlr_scene_node_destroy(&s->scene->tree.node);
    s->scene = NULL;
    s->tree_overlay = NULL;
    free_test_server(s);
}

typedef struct {
    struct wl_listener listener;
    int                count;
} DestroyCounter;

static void
count_destroy_notify(struct wl_listener *listener, void *data)
{
    (void)data;
    DestroyCounter *dc = wl_container_of(listener, dc, listener);
    dc->count++;
    wl_list_remove(&dc->listener.link);
    wl_list_init(&dc->listener.link);
}

static void
test_capture_anchor_lifecycle_and_isolation(void)
{
    CompServer *s = make_test_server();
    s->display = wl_display_create();
    g_assert_nonnull(s->display);
    s->loop = wl_display_get_event_loop(s->display);
    g_assert_nonnull(s->loop);

    s->backend = wlr_headless_backend_create(s->loop);
    g_assert_nonnull(s->backend);
    s->renderer = wlr_pixman_renderer_create();
    g_assert_nonnull(s->renderer);
    s->allocator = wlr_allocator_autocreate(s->backend, s->renderer);
    g_assert_nonnull(s->allocator);

    s->scene = wlr_scene_create();
    g_assert_nonnull(s->scene);
    s->tree_tiled = wlr_scene_tree_create(&s->scene->tree);
    g_assert_nonnull(s->tree_tiled);

    /* Create a real wl_client over a socketpair so request_accept exercises wlroots end-to-end. */
    int sv[2] = { -1, -1 };
    g_assert_cmpint(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv), ==, 0);
    struct wl_client *client = wl_client_create(s->display, sv[0]);
    g_assert_nonnull(client);

    CompWindow *w = add_test_window(s, "Captured", "org.kajo.capture",
                                    true, false, false, false, 100, true);
    g_assert_true(comp_window_create_chrome(w, NULL));
    g_assert_nonnull(w->scene_tree);
    wlr_scene_node_set_enabled(&w->scene_tree->node, true);

    CompWindowGeometry g = {
        .id      = w->id,
        .visible = true,
        .focused = true,
        .rect    = { .x = 10, .y = 20, .w = 640, .h = 480 },
    };
    comp_window_update_borders(w, 640, 480, &g);
    g_assert_cmpint(w->last_outer_w, ==, 640);
    g_assert_cmpint(w->last_outer_h, ==, 480);
    g_assert_null(w->capture_anchor);
    g_assert_null(w->capture_source);

    /* Attach two destroy listeners to w->scene_tree (modeling CompFxSurface + fx_transition). */
    DestroyCounter fx_tree_destroy = { .listener.notify = count_destroy_notify };
    DestroyCounter tr_tree_destroy = { .listener.notify = count_destroy_notify };
    wl_signal_add(&w->scene_tree->node.events.destroy, &fx_tree_destroy.listener);
    wl_signal_add(&w->scene_tree->node.events.destroy, &tr_tree_destroy.listener);

    struct wlr_ext_foreign_toplevel_handle_v1 fake_handle = { .data = w };
    struct wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request req = {
        .toplevel_handle = &fake_handle,
        .client          = client,
    };

    /* 1. Lazy creation: disabled transparent rect under w->scene_tree sized to outer dims. */
    comp_window_accept_capture_request(s, &req);
    g_assert_nonnull(w->capture_anchor);
    g_assert_nonnull(w->capture_source);
    g_assert_true(w->capture_anchor->node.parent == w->scene_tree);
    g_assert_false(w->capture_anchor->node.enabled);
    g_assert_cmpint(w->capture_anchor->width, ==, 640);
    g_assert_cmpint(w->capture_anchor->height, ==, 480);
    g_assert_cmpfloat(w->capture_anchor->color[3], ==, 0.0f);

    /* Disabled capture_anchor must never intercept pointer hit-testing. */
    double hit_sx = 0.0, hit_sy = 0.0;
    struct wlr_scene_node *hit = wlr_scene_node_at(&w->scene_tree->node, 100.0, 100.0, &hit_sx, &hit_sy);
    g_assert_true(hit != &w->capture_anchor->node);

    /* 2. Geometry resize syncs capture_anchor dimensions. */
    g.rect.w = 800;
    g.rect.h = 600;
    comp_window_update_borders(w, 800, 600, &g);
    g_assert_cmpint(w->capture_anchor->width, ==, 800);
    g_assert_cmpint(w->capture_anchor->height, ==, 600);

    /* 3. Capture teardown (lock / GPU recovery) destroys only capture_anchor & capture_source,
     *    emitting source->events.destroy without touching w->scene_tree->node.events.destroy. */
    DestroyCounter source_destroy = { .listener.notify = count_destroy_notify };
    wl_signal_add(&w->capture_source->events.destroy, &source_destroy.listener);

    comp_window_destroy_capture_sources(s);
    g_assert_cmpint(source_destroy.count, ==, 1);
    g_assert_null(w->capture_anchor);
    g_assert_null(w->capture_source);
    g_assert_cmpint(fx_tree_destroy.count, ==, 0);
    g_assert_cmpint(tr_tree_destroy.count, ==, 0);
    g_assert_false(wl_list_empty(&fx_tree_destroy.listener.link));
    g_assert_false(wl_list_empty(&tr_tree_destroy.listener.link));

    /* 4. Repeated capture after unlock/recovery creates a fresh anchor & source cleanly. */
    comp_window_accept_capture_request(s, &req);
    g_assert_nonnull(w->capture_anchor);
    g_assert_nonnull(w->capture_source);
    g_assert_cmpint(w->capture_anchor->width, ==, 800);
    g_assert_cmpint(w->capture_anchor->height, ==, 600);

    /* 5. Unmap tears down capture_anchor and capture_source before renderer/allocator free. */
    source_destroy.count = 0;
    wl_signal_add(&w->capture_source->events.destroy, &source_destroy.listener);

    comp_window_unmap_xwayland(w);
    g_assert_false(w->mapped);
    g_assert_cmpint(source_destroy.count, ==, 1);
    g_assert_null(w->capture_anchor);
    g_assert_null(w->capture_source);
    g_assert_cmpint(fx_tree_destroy.count, ==, 0);
    g_assert_cmpint(tr_tree_destroy.count, ==, 0);

    wl_list_remove(&fx_tree_destroy.listener.link);
    wl_list_remove(&tr_tree_destroy.listener.link);

    wl_client_destroy(client);
    close(sv[1]);
    wlr_scene_node_destroy(&s->scene->tree.node);
    s->scene = NULL;
    s->tree_tiled = NULL;
    wlr_backend_destroy(s->backend);
    s->backend = NULL;
    wl_display_destroy(s->display);
    s->display = NULL;
    wlr_allocator_destroy(s->allocator);
    s->allocator = NULL;
    wlr_renderer_destroy(s->renderer);
    s->renderer = NULL;
    free_test_server(s);
}

static void
test_grab_coalesce_and_end_flush(void)
{
    CompServer *s = make_test_server();
    s->usable_area     = (CompRect){ 0.0, 0.0, 1280.0, 720.0 };
    s->has_usable_area = true;

    struct wlr_cursor cursor = { 0 };
    cursor.x = 100.0;
    cursor.y = 100.0;
    s->cursor = &cursor;

    CompWindow *w = add_test_window(s, "Float", "org.kajo.float",
                                    true, true, false, false, 1, false);
    w->last_screen_rect = (CompRect){ 50.0, 60.0, 400.0, 300.0 };
    g_assert_true(comp_layout_add_floating(s->layout, w->id, w->last_screen_rect));

    g_assert_true(comp_window_begin_mod_grab(s, w, false, 0x110));
    g_assert_cmpuint(s->grab_win, ==, w->id);
    g_assert_cmpint(s->grab_mode, ==, COMP_GRAB_FLOATING_MOVE);
    g_assert_false(s->grab_dirty);

    /* Multiple raw pointer motions before a frame only mark grab_dirty. */
    for (int i = 1; i <= 10; i++) {
        cursor.x = 100.0 + (double)(i * 5);
        cursor.y = 100.0 + (double)(i * 2);
        s->grab_dirty = true;
    }
    CompWindowGeometry g[4];
    size_t n = comp_layout_arrange(s->layout, 1280.0, 720.0, g, 4);
    g_assert_cmpuint(n, ==, 1);
    g_assert_cmpfloat_with_epsilon(g[0].rect.x, 50.0, 1e-6);
    g_assert_cmpfloat_with_epsilon(g[0].rect.y, 60.0, 1e-6);

    /* A single frame flush applies the coalesced cursor position once. */
    comp_window_flush_grab(s);
    g_assert_false(s->grab_dirty);
    n = comp_layout_arrange(s->layout, 1280.0, 720.0, g, 4);
    g_assert_cmpuint(n, ==, 1);
    g_assert_cmpfloat_with_epsilon(g[0].rect.x, 100.0, 1e-6);
    g_assert_cmpfloat_with_epsilon(g[0].rect.y, 80.0, 1e-6);

    /* Motion followed by comp_window_end_grab flushes the final delta before clearing state. */
    cursor.x = 180.0;
    cursor.y = 140.0;
    s->grab_dirty = true;
    comp_window_end_grab(s);
    g_assert_cmpuint(s->grab_win, ==, 0);
    g_assert_cmpint(s->grab_mode, ==, COMP_GRAB_NONE);
    g_assert_false(s->grab_dirty);
    n = comp_layout_arrange(s->layout, 1280.0, 720.0, g, 4);
    g_assert_cmpuint(n, ==, 1);
    g_assert_cmpfloat_with_epsilon(g[0].rect.x, 130.0, 1e-6);
    g_assert_cmpfloat_with_epsilon(g[0].rect.y, 100.0, 1e-6);

    /* Mid-grab unmap clears grab_dirty safely without applying stale motion. */
    w->last_screen_rect = g[0].rect;
    g_assert_true(comp_window_begin_mod_grab(s, w, false, 0x110));
    cursor.x = 300.0;
    cursor.y = 300.0;
    s->grab_dirty = true;
    w->mapped = false;
    comp_window_end_grab(s);
    g_assert_cmpuint(s->grab_win, ==, 0);
    g_assert_cmpint(s->grab_mode, ==, COMP_GRAB_NONE);
    g_assert_false(s->grab_dirty);
    n = comp_layout_arrange(s->layout, 1280.0, 720.0, g, 4);
    g_assert_cmpuint(n, ==, 1);
    g_assert_cmpfloat_with_epsilon(g[0].rect.x, 130.0, 1e-6);
    g_assert_cmpfloat_with_epsilon(g[0].rect.y, 100.0, 1e-6);

    s->cursor = NULL;
    free_test_server(s);
}

int
main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/comp/window_info/list_null_and_empty", test_list_info_null_and_empty);
    g_test_add_func("/comp/window_info/list_max_out_zero", test_list_info_max_out_zero);
    g_test_add_func("/comp/window_info/list_truncation_and_bounds", test_list_info_truncation_and_bounds);
    g_test_add_func("/comp/window_info/get_info_lookup", test_get_info_lookup);
    g_test_add_func("/comp/window_info/switcher_many_windows_and_empty", test_switcher_many_windows_and_empty);
    g_test_add_func("/comp/window_info/switcher_live_metadata_and_stale_id", test_switcher_live_metadata_and_stale_id);
    g_test_add_func("/comp/window_info/capture_anchor_lifecycle_and_isolation", test_capture_anchor_lifecycle_and_isolation);
    g_test_add_func("/comp/window_info/grab_coalesce_and_end_flush", test_grab_coalesce_and_end_flush);
    return g_test_run();
}
