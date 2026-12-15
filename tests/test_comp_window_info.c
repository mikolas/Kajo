/* test_comp_window_info.c — unit tests for comp_window_list_info bounds/sizing
 * contract and comp_window_get_info single-window lookup. */
#include "../src/comp/comp_window_private.h"

#include <glib.h>
#include <stdlib.h>
#include <string.h>
#include <talloc.h>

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
    return g_test_run();
}
