#include "../src/web/web_model.h"
#include "../src/web/web_sync_merge.h"
#include "../src/web/web_media_sniff_core.h"
#include "../src/web/web_abp_compiler.h"
#include "../src/web/web_storage.h"
#include <glib.h>
#include <glib/gstdio.h>
#include <string.h>

/* 1. Autohide Rail FSM (entry, exit, timeout, wait-then-input, hold-open, focus-loss) */
static void
test_rail_fsm_transitions(void)
{
    KajoWebRailFsm fsm;
    web_rail_fsm_init(&fsm);
    g_assert_cmpint(fsm.state, ==, KAJO_RAIL_FSM_COLLAPSED);

    /* Hover edge strip -> starts reveal timer */
    g_assert_cmpint(web_rail_fsm_trigger_enter(&fsm), ==, KAJO_RAIL_ACT_START_REVEAL_TIMER);
    g_assert_cmpint(fsm.state, ==, KAJO_RAIL_FSM_REVEAL_WAIT);

    /* Leave before reveal timer fires -> cancels timer and collapses */
    g_assert_cmpint(web_rail_fsm_trigger_leave(&fsm), ==, KAJO_RAIL_ACT_CANCEL_REVEAL_TIMER);
    g_assert_cmpint(fsm.state, ==, KAJO_RAIL_FSM_COLLAPSED);

    /* Stale reveal timeout after leave -> swallowed */
    g_assert_cmpint(web_rail_fsm_reveal_timeout(&fsm), ==, KAJO_RAIL_ACT_NONE);
    g_assert_cmpint(fsm.state, ==, KAJO_RAIL_FSM_COLLAPSED);

    /* Hover again + wait -> expands (pointer_on_rail set so synthetic trigger leave doesn't collapse!) */
    g_assert_cmpint(web_rail_fsm_trigger_enter(&fsm), ==, KAJO_RAIL_ACT_START_REVEAL_TIMER);
    g_assert_cmpint(web_rail_fsm_reveal_timeout(&fsm), ==, KAJO_RAIL_ACT_EXPAND);
    g_assert_cmpint(fsm.state, ==, KAJO_RAIL_FSM_EXPANDED);

    /* Synthetic leave on trigger when rail overlays it -> MUST stay expanded! */
    g_assert_cmpint(web_rail_fsm_trigger_leave(&fsm), ==, KAJO_RAIL_ACT_NONE);
    g_assert_cmpint(fsm.state, ==, KAJO_RAIL_FSM_EXPANDED);

    /* Explicit rail enter -> stays expanded */
    g_assert_cmpint(web_rail_fsm_rail_enter(&fsm), ==, KAJO_RAIL_ACT_NONE);
    g_assert_cmpint(fsm.state, ==, KAJO_RAIL_FSM_EXPANDED);

    /* Hold open (e.g. context menu / drag) prevents hide timer on leave */
    web_rail_fsm_hold(&fsm);
    g_assert_cmpint(web_rail_fsm_rail_leave(&fsm), ==, KAJO_RAIL_ACT_NONE);
    g_assert_cmpint(fsm.state, ==, KAJO_RAIL_FSM_EXPANDED);

    /* Release hold while pointer is away -> starts hide timer */
    g_assert_cmpint(web_rail_fsm_release(&fsm), ==, KAJO_RAIL_ACT_START_HIDE_TIMER);
    g_assert_cmpint(fsm.state, ==, KAJO_RAIL_FSM_HIDE_WAIT);

    /* Re-enter during hide grace -> cancels hide timer */
    g_assert_cmpint(web_rail_fsm_rail_enter(&fsm), ==, KAJO_RAIL_ACT_CANCEL_HIDE_TIMER);
    g_assert_cmpint(fsm.state, ==, KAJO_RAIL_FSM_EXPANDED);

    /* Leave and wait -> collapses */
    g_assert_cmpint(web_rail_fsm_rail_leave(&fsm), ==, KAJO_RAIL_ACT_START_HIDE_TIMER);
    g_assert_cmpint(web_rail_fsm_hide_timeout(&fsm), ==, KAJO_RAIL_ACT_COLLAPSE);
    g_assert_cmpint(fsm.state, ==, KAJO_RAIL_FSM_COLLAPSED);

    /* Keyboard reveal + Escape / focus-loss immediate collapse */
    g_assert_cmpint(web_rail_fsm_keyboard_reveal(&fsm), ==, KAJO_RAIL_ACT_EXPAND);
    g_assert_cmpint(web_rail_fsm_escape(&fsm), ==, KAJO_RAIL_ACT_COLLAPSE);
    g_assert_cmpint(fsm.state, ==, KAJO_RAIL_FSM_COLLAPSED);

    g_assert_cmpint(web_rail_fsm_keyboard_reveal(&fsm), ==, KAJO_RAIL_ACT_EXPAND);
    g_assert_cmpint(web_rail_fsm_focus_lost(&fsm), ==, KAJO_RAIL_ACT_COLLAPSE);
    g_assert_cmpint(fsm.state, ==, KAJO_RAIL_FSM_COLLAPSED);
}

/* 2. Tab, Group, Pin, MRU, Undo-Close & Suspension Eligibility Model */
static void
test_tab_model_and_suspension(void)
{
    g_autoptr(KajoWebModel) m = web_model_new();
    const gint64 t0 = 1000 * G_USEC_PER_SEC;

    KajoWebTabMeta *a = web_model_add_tab(m, "https://a.example", "A", NULL, FALSE, t0);
    KajoWebTabMeta *b = web_model_add_tab(m, "https://b.example", "B", "WORK", FALSE, t0 + 1000);
    KajoWebTabMeta *c = web_model_add_tab(m, "https://c.example", "C", NULL, TRUE, t0 + 2000);

    guint64 id_a = a->id, id_b = b->id, id_c = c->id;
    g_assert_cmpuint(m->tabs->len, ==, 3);

    /* Activate A -> B -> C; MRU order is [C, B, A] */
    g_assert_true(web_model_activate(m, id_a, t0 + 10));
    g_assert_true(web_model_activate(m, id_b, t0 + 20));
    g_assert_true(web_model_activate(m, id_c, t0 + 30));
    g_assert_cmpuint(m->active_id, ==, id_c);
    g_assert_cmpuint(web_model_cycle_mru(m, TRUE), ==, id_b);

    /* Suspension guards: active, pinned, audible, capture_active are NEVER suspended */
    const gint64 later = t0 + 40LL * 60LL * G_USEC_PER_SEC;
    g_assert_false(web_model_can_suspend(m, web_model_find_tab(m, id_c), 30, later)); /* active + pinned */
    g_assert_true(web_model_can_suspend(m, web_model_find_tab(m, id_a), 30, later));  /* idle 40m > 30m */
    g_assert_false(web_model_can_suspend(m, web_model_find_tab(m, id_a), 0, later));  /* disabled */

    web_model_find_tab(m, id_a)->audible = TRUE;
    g_assert_false(web_model_can_suspend(m, web_model_find_tab(m, id_a), 30, later));
    web_model_find_tab(m, id_a)->audible = FALSE;
    web_model_find_tab(m, id_a)->capture_active = TRUE;
    g_assert_false(web_model_can_suspend(m, web_model_find_tab(m, id_a), 30, later));
    web_model_find_tab(m, id_a)->capture_active = FALSE;
    web_model_find_tab(m, id_a)->download_active = TRUE;
    g_assert_false(web_model_can_suspend(m, web_model_find_tab(m, id_a), 30, later));
    web_model_find_tab(m, id_a)->download_active = FALSE;

    /* Background tab creation preserves active_id and avoids hijacking MRU head */
    KajoWebTabMeta *bg = web_model_add_tab_ex(m, "https://bg.example", "BG", NULL, FALSE, FALSE, t0 + 40);
    g_assert_nonnull(bg);
    g_assert_cmpuint(m->active_id, ==, id_c);
    g_assert_cmpuint(web_model_cycle_mru(m, TRUE), ==, id_b);
    g_assert_true(web_model_close_tab(m, bg->id));

    /* Visual tab cycling (forward / backward with wraparound) */
    g_assert_true(web_model_activate(m, id_c, later)); /* order in m->tabs: [C (pinned), A, B] */
    g_assert_cmpuint(web_model_cycle_visual(m, TRUE), ==, id_a);
    g_assert_true(web_model_activate(m, id_a, later));
    g_assert_cmpuint(web_model_cycle_visual(m, TRUE), ==, id_b);
    g_assert_true(web_model_activate(m, id_b, later));
    g_assert_cmpuint(web_model_cycle_visual(m, TRUE), ==, id_c);
    g_assert_cmpuint(web_model_cycle_visual(m, FALSE), ==, id_a);

    /* Close B and reopen via Ctrl+Shift+T LIFO stack */
    g_assert_true(web_model_close_tab(m, id_b));
    g_assert_cmpuint(m->tabs->len, ==, 2);
    KajoWebTabMeta *reopened = web_model_reopen_closed(m, later);
    g_assert_nonnull(reopened);
    g_assert_cmpstr(reopened->uri, ==, "https://b.example");
    g_assert_cmpstr(reopened->group, ==, "WORK");
    g_assert_cmpuint(m->tabs->len, ==, 3);

    /* Group collapse state */
    g_assert_false(web_model_is_group_collapsed(m, "WORK"));
    web_model_set_group_collapsed(m, "WORK", TRUE);
    g_assert_true(web_model_is_group_collapsed(m, "WORK"));

    /* web_model_activate() stamps leave-time last_active_us on the previously active tab */
    g_autoptr(KajoWebModel) m2 = web_model_new();
    KajoWebTabMeta *x1 = web_model_add_tab(m2, "https://x1.example", "X1", NULL, FALSE, t0);
    KajoWebTabMeta *x2 = web_model_add_tab(m2, "https://x2.example", "X2", NULL, FALSE, t0);
    guint64 id_x1 = x1->id, id_x2 = x2->id;
    const gint64 t_leave = t0 + 35LL * 60LL * G_USEC_PER_SEC;
    g_assert_true(web_model_activate(m2, id_x1, t_leave - 10));
    g_assert_true(web_model_activate(m2, id_x2, t_leave)); /* leave x1 at t_leave */
    /* 10 min after leaving x1 (even though 45m after creation) -> MUST NOT suspend */
    g_assert_false(web_model_can_suspend(m2, web_model_find_tab(m2, id_x1), 30,
                                         t_leave + 10LL * 60LL * G_USEC_PER_SEC));
    /* 30 min after leaving x1 -> MUST suspend */
    g_assert_true(web_model_can_suspend(m2, web_model_find_tab(m2, id_x1), 30,
                                        t_leave + 30LL * 60LL * G_USEC_PER_SEC));

    /* Opening a foreground tab after sitting on a tab >= 30m must stamp leave-time on it */
    g_autoptr(KajoWebModel) m3 = web_model_new();
    KajoWebTabMeta *chat = web_model_add_tab(m3, "https://chat.example", "Chat", NULL, FALSE, t0);
    guint64 id_chat = chat->id;
    const gint64 t_open = t0 + 35LL * 60LL * G_USEC_PER_SEC;
    /* Background child tab must keep chat active and unaffected */
    KajoWebTabMeta *bg_child = web_model_add_tab_after(
        m3, id_chat, "https://bg-child.example", "BG Child", NULL, FALSE, FALSE, t_open - 60);
    g_assert_nonnull(bg_child);
    g_assert_cmpuint(m3->active_id, ==, id_chat);
    g_assert_false(web_model_can_suspend(m3, web_model_find_tab(m3, id_chat), 30, t_open));
    /* Foreground tab opened via web_model_add_tab_after() stamps chat->last_active_us = t_open */
    KajoWebTabMeta *fg_child = web_model_add_tab_after(
        m3, id_chat, "https://fg-child.example", "FG Child", NULL, FALSE, TRUE, t_open);
    g_assert_nonnull(fg_child);
    g_assert_cmpuint(m3->active_id, ==, fg_child->id);
    g_assert_false(web_model_can_suspend(m3, web_model_find_tab(m3, id_chat), 30,
                                         t_open + 60LL * G_USEC_PER_SEC));
    g_assert_true(web_model_can_suspend(m3, web_model_find_tab(m3, id_chat), 30,
                                        t_open + 30LL * 60LL * G_USEC_PER_SEC));
    /* Foreground tab opened via web_model_add_tab() stamps fg_child->last_active_us = t_open2 */
    const gint64 t_open2 = t_open + 35LL * 60LL * G_USEC_PER_SEC;
    KajoWebTabMeta *fg_new = web_model_add_tab(m3, "https://new.example", "New", NULL, FALSE, t_open2);
    g_assert_nonnull(fg_new);
    g_assert_cmpuint(m3->active_id, ==, fg_new->id);
    g_assert_false(web_model_can_suspend(m3, web_model_find_tab(m3, fg_child->id), 30,
                                         t_open2 + 60LL * G_USEC_PER_SEC));
    g_assert_true(web_model_can_suspend(m3, web_model_find_tab(m3, fg_child->id), 30,
                                        t_open2 + 30LL * 60LL * G_USEC_PER_SEC));

    /* Favicon preserved across close/reopen */
    web_model_set_tab_favicon(m2, id_x1, "https://x1.example/icon.png");
    g_assert_cmpstr(web_model_find_tab(m2, id_x1)->favicon_url, ==, "https://x1.example/icon.png");
    g_assert_true(web_model_close_tab(m2, id_x1));
    KajoWebTabMeta *x1_re = web_model_reopen_closed(m2, t_leave + 1);
    g_assert_nonnull(x1_re);
    g_assert_cmpstr(x1_re->favicon_url, ==, "https://x1.example/icon.png");
}

/* 2b. Stateless kajo:// suspension, form_dirty guard & pressure-only pinned policy */
static void
test_suspension_kajo_uris_and_pressure_policy(void)
{
    g_autoptr(KajoWebModel) m = web_model_new();
    const gint64 t0 = 1000 * G_USEC_PER_SEC;
    const gint64 later = t0 + 45LL * 60LL * G_USEC_PER_SEC;

    const gchar *stateless_uris[] = {
        "kajo://newtab",
        "kajo://newtab/",
        "kajo://bookmarks",
        "kajo://bookmarks?q=rust",
        "kajo://history",
        "kajo://history?q=wayland",
        "kajo://adblock",
        "kajo://permissions",
        "kajo://apps",
        "kajo://gpu",
    };

    GArray *stateless_ids = g_array_new(FALSE, FALSE, sizeof(guint64));
    for (gsize i = 0; i < G_N_ELEMENTS(stateless_uris); i++) {
        KajoWebTabMeta *t = web_model_add_tab_ex(
            m, stateless_uris[i], "Stateless", NULL, FALSE, FALSE, t0);
        g_assert_nonnull(t);
        g_array_append_val(stateless_ids, t->id);
    }

    KajoWebTabMeta *crashed = web_model_add_tab_ex(
        m, "kajo://crashed?reason=oom&url=https://a.example", "Crashed", NULL, FALSE, FALSE, t0);
    KajoWebTabMeta *downloads = web_model_add_tab_ex(
        m, "kajo://downloads", "Downloads", NULL, FALSE, FALSE, t0);
    KajoWebTabMeta *downloads_q = web_model_add_tab_ex(
        m, "kajo://downloads?q=iso", "Downloads Filter", NULL, FALSE, FALSE, t0);
    KajoWebTabMeta *pinned_bg = web_model_add_tab_ex(
        m, "https://pinned.example", "Pinned", NULL, TRUE, FALSE, t0);
    KajoWebTabMeta *form_tab = web_model_add_tab_ex(
        m, "https://form.example", "Form", NULL, FALSE, FALSE, t0);
    KajoWebTabMeta *active_tab = web_model_add_tab(
        m, "https://active.example", "Active", NULL, FALSE, t0);

    guint64 id_crashed = crashed->id;
    guint64 id_downloads = downloads->id;
    guint64 id_downloads_q = downloads_q->id;
    guint64 id_pinned = pinned_bg->id;
    guint64 id_form = form_tab->id;
    guint64 id_active = active_tab->id;

    /* All stateless kajo:// tabs are eligible for routine idle and pressure suspension */
    for (guint i = 0; i < stateless_ids->len; i++) {
        guint64 sid = g_array_index(stateless_ids, guint64, i);
        KajoWebTabMeta *t = web_model_find_tab(m, sid);
        g_assert_nonnull(t);
        g_assert_true(web_model_can_suspend(m, t, 30, later));
        g_assert_true(web_model_can_suspend_under_pressure(m, t, FALSE));
    }
    g_array_unref(stateless_ids);

    /* kajo://crashed and kajo://downloads remain exempt from both idle and pressure suspension */
    g_assert_false(web_model_can_suspend(m, web_model_find_tab(m, id_crashed), 30, later));
    g_assert_false(web_model_can_suspend_under_pressure(m, web_model_find_tab(m, id_crashed), TRUE));
    g_assert_false(web_model_can_suspend(m, web_model_find_tab(m, id_downloads), 30, later));
    g_assert_false(web_model_can_suspend_under_pressure(m, web_model_find_tab(m, id_downloads), TRUE));
    g_assert_false(web_model_can_suspend(m, web_model_find_tab(m, id_downloads_q), 30, later));
    g_assert_false(web_model_can_suspend_under_pressure(m, web_model_find_tab(m, id_downloads_q), TRUE));

    /* Pinned tab is exempt from routine idle suspension and unpinned pressure tier,
     * but eligible under the pressure-only pinned tier (allow_pinned = TRUE). */
    KajoWebTabMeta *pt = web_model_find_tab(m, id_pinned);
    g_assert_false(web_model_can_suspend(m, pt, 30, later));
    g_assert_false(web_model_can_suspend_under_pressure(m, pt, FALSE));
    g_assert_true(web_model_can_suspend_under_pressure(m, pt, TRUE));

    /* Active tab and form_dirty tabs remain protected even under pressure */
    g_assert_false(web_model_can_suspend_under_pressure(m, web_model_find_tab(m, id_active), TRUE));
    KajoWebTabMeta *ft = web_model_find_tab(m, id_form);
    ft->form_dirty = TRUE;
    g_assert_false(web_model_can_suspend(m, ft, 30, later));
    g_assert_false(web_model_can_suspend_under_pressure(m, ft, TRUE));
    ft->form_dirty = FALSE;
    g_assert_true(web_model_can_suspend(m, ft, 30, later));
    g_assert_true(web_model_can_suspend_under_pressure(m, ft, FALSE));
}

/* 3. Omnibar URL vs Bang vs Search Resolution */
static void
test_omnibar_classifier(void)
{
    g_autofree gchar *u1 = web_model_resolve_input("kajo://gpu", KAJO_WEB_SEARCH_DUCKDUCKGO, NULL);
    g_assert_cmpstr(u1, ==, "kajo://gpu");
    g_autofree gchar *u1b = web_model_resolve_input("chrome://gpu", KAJO_WEB_SEARCH_DUCKDUCKGO, NULL);
    g_assert_cmpstr(u1b, ==, "chrome://gpu");
    g_autofree gchar *u1c = web_model_resolve_input("devtools://devtools/bundled/inspector.html", KAJO_WEB_SEARCH_DUCKDUCKGO, NULL);
    g_assert_cmpstr(u1c, ==, "devtools://devtools/bundled/inspector.html");

    g_autofree gchar *u2 = web_model_resolve_input("webkit.org/blog", KAJO_WEB_SEARCH_DUCKDUCKGO, NULL);
    g_assert_cmpstr(u2, ==, "https://webkit.org/blog");

    g_autofree gchar *u3 = web_model_resolve_input("localhost:8080/api", KAJO_WEB_SEARCH_DUCKDUCKGO, NULL);
    g_assert_cmpstr(u3, ==, "http://localhost:8080/api");

    g_autofree gchar *u4 = web_model_resolve_input("!g gtk4 webkit", KAJO_WEB_SEARCH_DUCKDUCKGO, NULL);
    g_assert_true(g_str_has_prefix(u4, "https://www.google.com/search?q=gtk4%20webkit"));

    g_autofree gchar *u5 = web_model_resolve_input("wayland dmabuf", KAJO_WEB_SEARCH_KAGI, NULL);
    g_assert_true(g_str_has_prefix(u5, "https://kagi.com/search?q=wayland%20dmabuf"));

    g_autofree gchar *u6 = web_model_resolve_input("hello world", KAJO_WEB_SEARCH_CUSTOM, "https://searx.local/search?q=%s");
    g_assert_cmpstr(u6, ==, "https://searx.local/search?q=hello%20world");

    g_autofree gchar *h1 = web_model_extract_host("https://docs.gtk.org/gtk4/index.html");
    g_assert_cmpstr(h1, ==, "docs.gtk.org");
    g_autofree gchar *h2 = web_model_extract_host("kajo://newtab");
    g_assert_cmpstr(h2, ==, "kajo://newtab");

    g_autofree gchar *f1 = web_model_resolve_input("/tmp/my page.html", KAJO_WEB_SEARCH_DUCKDUCKGO, NULL);
    g_assert_cmpstr(f1, ==, "file:///tmp/my%20page.html");

    g_autofree gchar *f2 = web_model_resolve_input("~/docs/index.html", KAJO_WEB_SEARCH_DUCKDUCKGO, NULL);
    {
        g_autofree gchar *home_doc = g_build_filename(g_get_home_dir(), "docs", "index.html", NULL);
        g_autofree gchar *exp_uri = g_filename_to_uri(home_doc, NULL, NULL);
        g_assert_cmpstr(f2, ==, exp_uri);
    }

    g_autofree gchar *f3 = web_model_resolve_input("file:///tmp/a.html", KAJO_WEB_SEARCH_DUCKDUCKGO, NULL);
    g_assert_cmpstr(f3, ==, "file:///tmp/a.html");

    /* CLI local file resolution (absolute, relative from cwd, #fragment) */
    g_autofree gchar *tmpdir = g_dir_make_tmp("kajo-web-cli-XXXXXX", NULL);
    g_autofree gchar *html_path = g_build_filename(tmpdir, "test page.html", NULL);
    g_assert_true(g_file_set_contents(html_path, "<!doctype html><h1>ok</h1>", -1, NULL));

    g_autofree gchar *expected_file_uri = g_filename_to_uri(html_path, NULL, NULL);
    g_autofree gchar *cli_abs = web_model_resolve_cli_arg(html_path);
    g_assert_cmpstr(cli_abs, ==, expected_file_uri);

    g_autofree gchar *abs_frag_in = g_strconcat(html_path, "#sec-1", NULL);
    g_autofree gchar *abs_frag_exp = g_strconcat(expected_file_uri, "#sec-1", NULL);
    g_autofree gchar *cli_abs_frag = web_model_resolve_cli_arg(abs_frag_in);
    g_assert_cmpstr(cli_abs_frag, ==, abs_frag_exp);

    g_autofree gchar *orig_cwd = g_get_current_dir();
    g_assert_cmpint(g_chdir(tmpdir), ==, 0);
    g_autofree gchar *cli_rel = web_model_resolve_cli_arg("test page.html");
    g_autofree gchar *cli_rel_frag = web_model_resolve_cli_arg("test page.html#top");
    g_assert_cmpstr(cli_rel, ==, expected_file_uri);
    {
        g_autofree gchar *rel_frag_exp = g_strconcat(expected_file_uri, "#top", NULL);
        g_assert_cmpstr(cli_rel_frag, ==, rel_frag_exp);
    }
    g_assert_cmpint(g_chdir(orig_cwd), ==, 0);

    g_autofree gchar *cli_url = web_model_resolve_cli_arg("https://example.com");
    g_assert_cmpstr(cli_url, ==, "https://example.com");
    g_autofree gchar *cli_host = web_model_resolve_cli_arg("example.com");
    g_assert_cmpstr(cli_host, ==, "example.com");

    g_unlink(html_path);
    g_rmdir(tmpdir);
}

/* 4. Profile Registry (profiles.toml) Persistence & Sanitization */
static void
test_profile_registry_roundtrip(void)
{
    g_autofree gchar *tmpdir = g_dir_make_tmp("kajo-web-prof-XXXXXX", NULL);
    g_autofree gchar *path = g_build_filename(tmpdir, "profiles.toml", NULL);

    g_autoptr(KajoWebProfileRegistry) reg = web_profile_registry_new();
    g_assert_cmpuint(reg->profiles->len, ==, 1); /* default profile */

    KajoWebProfileInfo *work = web_profile_registry_add(reg, "Work Dev!", "💼", "#00b294");
    g_assert_nonnull(work);
    g_assert_cmpstr(work->id, ==, "work-dev");
    work->sync_enabled = TRUE;
    g_free(work->google_email);
    work->google_email = g_strdup("dev@example.com");
    g_free(reg->last_profile_id);
    reg->last_profile_id = g_strdup("work-dev");

    g_autoptr(GError) err = NULL;
    g_assert_true(web_profile_registry_save(reg, path, &err));
    g_assert_no_error(err);

    g_autoptr(KajoWebProfileRegistry) loaded = web_profile_registry_new();
    g_assert_true(web_profile_registry_load(loaded, path));
    g_assert_cmpuint(loaded->profiles->len, ==, 2);
    g_assert_cmpstr(loaded->last_profile_id, ==, "work-dev");

    KajoWebProfileInfo *lw = web_profile_registry_find(loaded, "work-dev");
    g_assert_nonnull(lw);
    g_assert_cmpstr(lw->name, ==, "WORK DEV!");
    g_assert_cmpstr(lw->accent_color, ==, "#00b294");
    g_assert_cmpstr(lw->google_email, ==, "dev@example.com");
    g_assert_true(lw->sync_enabled);

    /* Cannot remove default profile, can remove work-dev */
    g_assert_false(web_profile_registry_remove(loaded, "default"));
    g_assert_true(web_profile_registry_remove(loaded, "work-dev"));
    g_assert_cmpuint(loaded->profiles->len, ==, 1);

    /* Control chars / quotes / backslashes in profile name must escape safely in TOML */
    KajoWebProfileInfo *special = web_profile_registry_add(loaded, "Line1\nLine2\t\"Quote\"\\End", "🌐", "#0078d4");
    g_assert_nonnull(special);
    g_free(special->name);
    special->name = g_strdup("Line1\nLine2\t\"Quote\"\\End");
    g_assert_true(web_profile_registry_save(loaded, path, &err));
    g_assert_no_error(err);
    g_autoptr(KajoWebProfileRegistry) reloaded_special = web_profile_registry_new();
    g_assert_true(web_profile_registry_load(reloaded_special, path));
    KajoWebProfileInfo *ls = web_profile_registry_find(reloaded_special, special->id);
    g_assert_nonnull(ls);
    g_assert_cmpstr(ls->name, ==, "Line1\nLine2\t\"Quote\"\\End");

    g_unlink(path);
    g_rmdir(tmpdir);
}

/* 5. CRDT Bookmark Merge & AES-256-GCM E2EE Round-Trip */
static void
test_sync_crdt_and_e2ee(void)
{
    GPtrArray *local = g_ptr_array_new_with_free_func(web_bookmark_free);
    GPtrArray *remote = g_ptr_array_new_with_free_func(web_bookmark_free);

    /* Same UUID: remote has newer title */
    g_ptr_array_add(local, web_bookmark_new("u1", "Old Title", "https://a.org", "DEV", 1000, FALSE));
    g_ptr_array_add(remote, web_bookmark_new("u1", "New Title", "https://a.org", "DEV", 2000, FALSE));

    /* Tombstone conflict: local deleted later than remote edit -> stays deleted */
    g_ptr_array_add(local, web_bookmark_new("u2", "Gone", "https://b.org", "", 3000, TRUE));
    g_ptr_array_add(remote, web_bookmark_new("u2", "Edited", "https://b.org", "", 2500, FALSE));

    /* Remote-only bookmark */
    g_ptr_array_add(remote, web_bookmark_new("u3", "Remote Only", "https://c.org", "NEWS", 1500, FALSE));

    GPtrArray *merged = web_sync_merge_bookmarks(local, remote);
    g_assert_cmpuint(merged->len, ==, 3);

    gboolean saw_u1 = FALSE, saw_u2 = FALSE, saw_u3 = FALSE;
    for (guint i = 0; i < merged->len; i++) {
        KajoWebBookmark *b = g_ptr_array_index(merged, i);
        if (g_strcmp0(b->uuid, "u1") == 0) {
            g_assert_cmpstr(b->title, ==, "New Title");
            g_assert_false(b->deleted);
            saw_u1 = TRUE;
        } else if (g_strcmp0(b->uuid, "u2") == 0) {
            g_assert_true(b->deleted);
            saw_u2 = TRUE;
        } else if (g_strcmp0(b->uuid, "u3") == 0) {
            g_assert_cmpstr(b->uri, ==, "https://c.org");
            saw_u3 = TRUE;
        }
    }
    g_assert_true(saw_u1 && saw_u2 && saw_u3);

    /* JSON round-trip */
    g_autofree gchar *json = web_sync_bookmarks_to_json(merged);
    g_autoptr(GError) err = NULL;
    GPtrArray *parsed = web_sync_bookmarks_from_json(json, &err);
    g_assert_no_error(err);
    g_assert_nonnull(parsed);
    g_assert_cmpuint(parsed->len, ==, 3);

    /* E2EE AES-256-GCM encrypt/decrypt + wrong passphrase rejection */
    g_autofree gchar *env = web_sync_encrypt_payload(json, "hunter2-kajo-secret", &err);
    g_assert_no_error(err);
    g_assert_nonnull(env);
    g_assert_null(strstr(env, "New Title"));

    g_autofree gchar *dec = web_sync_decrypt_payload(env, "hunter2-kajo-secret", &err);
    g_assert_no_error(err);
    g_assert_cmpstr(dec, ==, json);

    g_autoptr(GError) bad_err = NULL;
    g_autofree gchar *bad = web_sync_decrypt_payload(env, "wrong-passphrase", &bad_err);
    g_assert_null(bad);
    g_assert_nonnull(bad_err);

    g_ptr_array_unref(parsed);
    g_ptr_array_unref(merged);
    g_ptr_array_unref(remote);
    g_ptr_array_unref(local);
}

/* 6. VDH-Style Media Stream Sniffer (HLS / DASH / Progressive + Deduplication) */
static void
test_media_sniffer_core(void)
{
    g_assert_cmpint(web_media_classify_resource("https://cdn.example/live/master.m3u8?tok=1", NULL, 0),
                    ==, KAJO_MEDIA_HLS);
    g_assert_cmpint(web_media_classify_resource("https://cdn.example/vod/stream.mpd", NULL, 0),
                    ==, KAJO_MEDIA_DASH);
    g_assert_cmpint(web_media_classify_resource("https://cdn.example/clip.mp4", "video/mp4", 1024 * 1024),
                    ==, KAJO_MEDIA_PROGRESSIVE);
    /* Tiny video (<512KB) ignored to avoid UI animation spam */
    g_assert_cmpint(web_media_classify_resource("https://cdn.example/spinner.mp4", "video/mp4", 64 * 1024),
                    ==, KAJO_MEDIA_NONE);
    g_assert_cmpint(web_media_classify_resource("https://cdn.example/style.css", "text/css", 999999),
                    ==, KAJO_MEDIA_NONE);

    /* HLS master playlist parsing */
    const gchar *hls =
        "#EXTM3U\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=4800000,RESOLUTION=1920x1080\n"
        "variants/1080p.m3u8\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=1500000,RESOLUTION=1280x720\n"
        "https://cdn.example/abs/720p.m3u8\n";
    GPtrArray *hv = web_media_parse_hls_master(hls, "https://cdn.example/live/master.m3u8");
    g_assert_cmpuint(hv->len, ==, 2);
    KajoWebMediaStream *s0 = g_ptr_array_index(hv, 0);
    g_assert_cmpint(s0->width, ==, 1920);
    g_assert_cmpint(s0->height, ==, 1080);
    g_assert_cmpstr(s0->uri, ==, "https://cdn.example/live/variants/1080p.m3u8");
    KajoWebMediaStream *s1 = g_ptr_array_index(hv, 1);
    g_assert_cmpint(s1->height, ==, 720);
    g_assert_cmpstr(s1->uri, ==, "https://cdn.example/abs/720p.m3u8");

    /* DASH MPD parsing */
    const gchar *mpd =
        "<MPD><Period><AdaptationSet mimeType=\"video/mp4\">"
        "<Representation id=\"1\" width=\"1920\" height=\"1080\" bandwidth=\"5200000\"/>"
        "<Representation id=\"2\" width=\"854\" height=\"480\" bandwidth=\"1200000\"/>"
        "</AdaptationSet></Period></MPD>";
    GPtrArray *dv = web_media_parse_dash_mpd(mpd, "https://cdn.example/vod/stream.mpd");
    g_assert_cmpuint(dv->len, ==, 2);
    KajoWebMediaStream *d0 = g_ptr_array_index(dv, 0);
    g_assert_cmpint(d0->kind, ==, KAJO_MEDIA_DASH);
    g_assert_cmpint(d0->height, ==, 1080);

    /* Deduplication (exact + ?range=/&range= byte-range normalization + 64-stream cap) */
    GPtrArray *dedup = g_ptr_array_new_with_free_func(web_media_stream_free);
    g_assert_true(web_media_list_add_unique(dedup,
        web_media_stream_new(KAJO_MEDIA_HLS, "https://x/a.m3u8", "A", NULL, 0, 0, 0, 0)));
    g_assert_false(web_media_list_add_unique(dedup,
        web_media_stream_new(KAJO_MEDIA_HLS, "https://x/a.m3u8", "A dup", NULL, 0, 0, 0, 0)));
    g_assert_true(web_media_list_add_unique(dedup,
        web_media_stream_new(KAJO_MEDIA_PROGRESSIVE, "https://cdn/vp?itag=18&range=0-1024", "S1", NULL, 0, 0, 0, 0)));
    g_assert_false(web_media_list_add_unique(dedup,
        web_media_stream_new(KAJO_MEDIA_PROGRESSIVE, "https://cdn/vp?itag=18&range=1025-4096", "S2", NULL, 0, 0, 0, 0)));
    g_assert_cmpuint(dedup->len, ==, 2);
    for (guint i = 2; i < 72; i++) {
        g_autofree gchar *u = g_strdup_printf("https://cdn/stream_%u.mp4", i);
        gboolean ok = web_media_list_add_unique(dedup,
            web_media_stream_new(KAJO_MEDIA_PROGRESSIVE, u, "S", NULL, 0, 0, 0, 0));
        if (i < 64)
            g_assert_true(ok);
        else
            g_assert_false(ok);
    }
    g_assert_cmpuint(dedup->len, ==, 64);

    /* Media segment URL filtering (chunks/init segments ignored, manifests/progressive kept) */
    g_assert_cmpint(web_media_classify_resource("https://cdn.example/seg/001.m4s", "video/mp4", 0),
                    ==, KAJO_MEDIA_NONE);
    g_assert_cmpint(web_media_classify_resource("https://cdn.example/seg/chunk01.ts", "video/mp2t", 0),
                    ==, KAJO_MEDIA_NONE);
    g_assert_cmpint(web_media_classify_resource("https://cdn.example/vod/init.mp4", "video/mp4", 0),
                    ==, KAJO_MEDIA_NONE);
    g_assert_cmpint(web_media_classify_resource("https://cdn.example/vod/chunk-0001.mp4", "video/mp4", 0),
                    ==, KAJO_MEDIA_NONE);
    g_assert_cmpint(web_media_classify_resource("https://cdn.example/videoplayback?mime=video/mp4&range=0-65535", "video/mp4", 0),
                    ==, KAJO_MEDIA_NONE);

    /* Extended header parsers, Content-Range, manifest capture & page_has_manifest filtering */
    g_assert_cmpint(web_media_parse_content_range_total("bytes 0-65535/5242880"), ==, 5242880);
    g_assert_cmpint(web_media_parse_content_range_total("bytes 0-65535/*"), ==, 0);
    g_autofree gchar *cd1 = web_media_parse_content_disposition_filename("attachment; filename=\"clip.mp4\"");
    g_assert_cmpstr(cd1, ==, "clip.mp4");
    g_autofree gchar *cd2 = web_media_parse_content_disposition_filename("inline; filename*=UTF-8''my%20video.webm");
    g_assert_cmpstr(cd2, ==, "my video.webm");
    g_assert_cmpfloat(web_media_parse_iso8601_duration("PT1H2M3.5S"), >, 3723.0);
    g_assert_true(web_media_should_capture_manifest("https://cdn.example/a.m3u8?x=1", "text/plain"));
    g_assert_true(web_media_should_capture_manifest("https://player.vimeo.com/video/123456/config", "application/json"));
    g_assert_false(web_media_should_capture_manifest("https://example.com/api/config", "application/json"));
    g_assert_cmpint(web_media_classify_resource_ex("https://cdn.example/clip.mp4", "video/mp4", 1024, "bytes 0-1023/2097152", FALSE),
                    ==, KAJO_MEDIA_PROGRESSIVE);
    g_assert_cmpint(web_media_classify_resource_ex("https://cdn.example/small.mp4", "video/mp4", 5 * 1024 * 1024, NULL, TRUE),
                    ==, KAJO_MEDIA_NONE);
    g_assert_cmpint(web_media_classify_resource_ex("https://cdn.example/big.mp4", "video/mp4", 25 * 1024 * 1024, NULL, TRUE),
                    ==, KAJO_MEDIA_PROGRESSIVE);

    /* HLS master with EXT-X-MEDIA audio/subtitles + AES-128 vs SAMPLE-AES DRM */
    const gchar *hls_av =
        "#EXTM3U\n"
        "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud\",NAME=\"English\",LANGUAGE=\"en\",DEFAULT=YES,URI=\"audio/en.m3u8\"\n"
        "#EXT-X-MEDIA:TYPE=SUBTITLES,GROUP-ID=\"subs\",NAME=\"EN\",LANGUAGE=\"en\",URI=\"subs/en.m3u8\"\n"
        "#EXT-X-KEY:METHOD=AES-128,URI=\"key.bin\"\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=6000000,RESOLUTION=1920x1080,CODECS=\"avc1.640028\",AUDIO=\"aud\",SUBTITLES=\"subs\"\n"
        "video/1080p.m3u8\n";
    g_autoptr(GPtrArray) hav = web_media_parse_hls_master(hls_av, "https://cdn.example/v/master.m3u8");
    g_assert_cmpuint(hav->len, ==, 2); /* 1080p + standalone audio rendition */
    KajoWebMediaStream *hs0 = g_ptr_array_index(hav, 0);
    g_assert_false(hs0->has_drm);
    g_assert_false(hs0->is_audio_only);
    g_assert_cmpstr(hs0->audio_uri, ==, "https://cdn.example/v/audio/en.m3u8");
    g_assert_cmpstr(hs0->subtitle_uri, ==, "https://cdn.example/v/subs/en.m3u8");
    g_assert_cmpstr(hs0->audio_lang, ==, "en");
    KajoWebMediaStream *hs1 = g_ptr_array_index(hav, 1);
    g_assert_true(hs1->is_audio_only);

    const gchar *hls_media =
        "#EXTM3U\n"
        "#EXT-X-KEY:METHOD=SAMPLE-AES,URI=\"skd://key\"\n"
        "#EXTINF:10.5,\nseg0.ts\n"
        "#EXTINF:12.0,\nseg1.ts\n";
    g_autoptr(GPtrArray) hm = web_media_parse_hls_master(hls_media, "https://cdn.example/v/index.m3u8");
    g_assert_cmpuint(hm->len, ==, 1);
    KajoWebMediaStream *hm0 = g_ptr_array_index(hm, 0);
    g_assert_true(hm0->has_drm);
    g_assert_cmpfloat(hm0->duration_sec, >, 22.0);

    /* DASH MPD with ContentProtection Widevine UUID + audio/video AdaptationSets */
    const gchar *mpd_drm =
        "<MPD mediaPresentationDuration=\"PT2M15S\"><Period>"
        "<AdaptationSet mimeType=\"video/mp4\" contentType=\"video\">"
        "<ContentProtection schemeIdUri=\"urn:uuid:edef8ba9-79d6-4ace-a3c8-27dcd51d21ed\"/>"
        "<Representation id=\"v1\" width=\"1280\" height=\"720\" bandwidth=\"2500000\"/>"
        "</AdaptationSet>"
        "<AdaptationSet mimeType=\"audio/mp4\" contentType=\"audio\" lang=\"en\">"
        "<Representation id=\"a1\" bandwidth=\"128000\"/>"
        "</AdaptationSet></Period></MPD>";
    g_autoptr(GPtrArray) mdv = web_media_parse_dash_mpd(mpd_drm, "https://cdn.example/dash/manifest.mpd");
    g_assert_cmpuint(mdv->len, ==, 2);
    KajoWebMediaStream *mv0 = g_ptr_array_index(mdv, 0);
    KajoWebMediaStream *mv1 = g_ptr_array_index(mdv, 1);
    g_assert_true(mv0->has_drm);
    g_assert_cmpstr(mv0->rep_id, ==, "v1");
    g_assert_cmpfloat(mv0->duration_sec, >, 134.0);
    g_assert_true(mv1->is_audio_only);
    g_assert_cmpstr(mv1->audio_lang, ==, "en");

    /* Vimeo player config JSON extraction */
    const gchar *vimeo_json =
        "{\"video\":{\"title\":\"Demo Reel\",\"duration\":42},"
        "\"request\":{\"files\":{"
        "\"hls\":{\"default_cdn\":\"akfire\",\"cdns\":{\"akfire\":{\"url\":\"https://vod.example/master.m3u8\"}}},"
        "\"progressive\":[{\"url\":\"https://vod.example/720p.mp4\",\"width\":1280,\"height\":720,\"quality\":\"720p\",\"mime\":\"video/mp4\"}]}}}";
    g_autoptr(GPtrArray) vv = web_media_parse_vimeo_config(vimeo_json, "https://player.vimeo.com/video/99/config");
    g_assert_cmpuint(vv->len, ==, 2);
    KajoWebMediaStream *vs0 = g_ptr_array_index(vv, 0);
    g_assert_cmpint(vs0->height, ==, 720);
    g_assert_cmpfloat(vs0->duration_sec, >, 41.0);
    /* Pinned & smart after-tab insertion + reading-order invariants */
    {
        const gint64 t0 = 1000 * G_USEC_PER_SEC;
        g_autoptr(KajoWebModel) tm = web_model_new();
        KajoWebTabMeta *p = web_model_add_tab(tm, "https://pin.example", "Pin", NULL, TRUE, t0);
        KajoWebTabMeta *t1 = web_model_add_tab(tm, "https://one.example", "1", NULL, FALSE, t0 + 1);
        KajoWebTabMeta *t2 = web_model_add_tab(tm, "https://two.example", "2", NULL, FALSE, t0 + 2);
        /* Inserting after t1 places child between t1 and t2 */
        KajoWebTabMeta *c1 = web_model_add_tab_after(tm, t1->id, "https://c1.example", "C1", NULL, FALSE, FALSE, t0 + 3);
        /* Inserting after c1 continues reading-order chain before t2 */
        KajoWebTabMeta *c2 = web_model_add_tab_after(tm, c1->id, "https://c2.example", "C2", NULL, FALSE, FALSE, t0 + 4);
        /* Inserting after a pinned tab skips past pinned tabs to first unpinned slot */
        KajoWebTabMeta *cp = web_model_add_tab_after(tm, p->id, "https://cp.example", "CP", NULL, FALSE, FALSE, t0 + 5);
        /* Regular add appends at the end */
        KajoWebTabMeta *end_tab = web_model_add_tab(tm, "https://end.example", "End", NULL, FALSE, t0 + 6);
        g_assert_cmpuint(tm->tabs->len, ==, 7);
        g_assert_cmpuint(((KajoWebTabMeta *)g_ptr_array_index(tm->tabs, 0))->id, ==, p->id);
        g_assert_cmpuint(((KajoWebTabMeta *)g_ptr_array_index(tm->tabs, 1))->id, ==, cp->id);
        g_assert_cmpuint(((KajoWebTabMeta *)g_ptr_array_index(tm->tabs, 2))->id, ==, t1->id);
        g_assert_cmpuint(((KajoWebTabMeta *)g_ptr_array_index(tm->tabs, 3))->id, ==, c1->id);
        g_assert_cmpuint(((KajoWebTabMeta *)g_ptr_array_index(tm->tabs, 4))->id, ==, c2->id);
        g_assert_cmpuint(((KajoWebTabMeta *)g_ptr_array_index(tm->tabs, 5))->id, ==, t2->id);
        g_assert_cmpuint(((KajoWebTabMeta *)g_ptr_array_index(tm->tabs, 6))->id, ==, end_tab->id);
    }

    g_ptr_array_unref(dedup);
    g_ptr_array_unref(dv);
    g_ptr_array_unref(hv);
}

/* 7. ABP / EasyList -> WebKit Content Blocker Compiler Safety & Translation */
static void
test_abp_compiler_safety(void)
{
    /* Disjunctions, bounded quantifiers, lookaheads & PCRE shorthands MUST be rejected */
    g_assert_false(web_abp_is_webkit_regex_safe("^https?://criteo\\.(com|net)/"));
    g_assert_false(web_abp_is_webkit_regex_safe("^https?://a\\.b/[0-9]{2,4}"));
    g_assert_false(web_abp_is_webkit_regex_safe("^https?://(?:foo)bar"));
    g_assert_false(web_abp_is_webkit_regex_safe("^https?://foo/\\d+"));
    g_assert_true(web_abp_is_webkit_regex_safe("^https?://([^/]+\\.)?adobedtm\\.com/"));

    const char *sample =
        "||doubleclick.net^\n"
        "||aas.snmdt.fi^$third-party,script\n"
        "@@||doubleclick.net/ok.js$domain=example.com\n"
        "##.global-ad-banner\n"
        "##div:has(> .sponsored)\n"
        "~hs.fi##.unless-only-global\n"
        "hs.fi##[data-ad-position]\n"
        "hs.fi#?#div:has-text(Mainos)\n"
        "0.0.0.0 tracker.test.invalid\n";
    guint n = 0;
    g_autofree gchar *json = web_abp_compile_text_to_json(sample, 100, &n);
    g_assert_nonnull(json);
    g_assert_cmpuint(n, ==, 5);
    g_assert_nonnull(strstr(json, "snmdt"));
    g_assert_nonnull(strstr(json, "ignore-previous-rules"));
    g_assert_nonnull(strstr(json, "css-display-none"));
    g_assert_null(strstr(json, "global-ad-banner"));
    g_assert_null(strstr(json, "sponsored"));
    g_assert_null(strstr(json, "unless-only-global"));
    g_assert_null(strstr(json, "has-text"));
}

/* 8. SQLite History Persistence & Targeted Deletion */
static void
test_storage_history_and_delete(void)
{
    g_autoptr(GError) err = NULL;
    g_autofree gchar *tmp = g_dir_make_tmp("kajo-web-test-XXXXXX", &err);
    g_assert_no_error(err);
    g_assert_nonnull(tmp);

    KajoWebStorage *st = web_storage_new(tmp);
    g_assert_nonnull(st);

    web_storage_record_visit(st, "https://example.com/a", "Page A");
    web_storage_record_visit(st, "https://example.org/b", "Page B");
    web_storage_update_title(st, "https://example.org/b", "Page B Updated");

    g_autoptr(GPtrArray) all = web_storage_search_history(st, NULL, 20);
    g_assert_cmpuint(all->len, ==, 2);
    for (guint i = 0; i < all->len; i++) {
        const KajoWebHistoryEntry *he = g_ptr_array_index(all, i);
        if (g_strcmp0(he->uri, "https://example.org/b") == 0) {
            g_assert_cmpstr(he->title, ==, "Page B Updated");
            g_assert_cmpint(he->visit_count, ==, 1);
        }
    }

    web_storage_delete_history_uri(st, "https://example.com/a");
    g_autoptr(GPtrArray) after_del = web_storage_search_history(st, NULL, 20);
    g_assert_cmpuint(after_del->len, ==, 1);
    const KajoWebHistoryEntry *rem = g_ptr_array_index(after_del, 0);
    g_assert_cmpstr(rem->uri, ==, "https://example.org/b");

    web_storage_clear_history(st);
    g_autoptr(GPtrArray) after_clr = web_storage_search_history(st, NULL, 20);
    g_assert_cmpuint(after_clr->len, ==, 0);

    gint64 d1 = web_storage_record_download(st, "https://example.com/a.iso", "a.iso", "/tmp/a.iso", 1024, 1024, "complete");
    gint64 d2 = web_storage_record_download(st, "https://example.com/b.tar", "b.tar", "/tmp/b.tar", 512, 2048, "canceled");
    g_assert_cmpint(d1, >, 0);
    g_assert_cmpint(d2, >, d1);
    g_autoptr(GPtrArray) dls = web_storage_list_downloads(st, 20);
    g_assert_cmpuint(dls->len, ==, 2);
    const KajoWebDownloadRecord *first = g_ptr_array_index(dls, 0);
    g_assert_cmpint(first->id, ==, d2);
    g_assert_cmpstr(first->filename, ==, "b.tar");
    g_assert_cmpstr(first->state, ==, "canceled");

    web_storage_delete_download(st, d2);
    g_autoptr(GPtrArray) dls_after_del = web_storage_list_downloads(st, 20);
    g_assert_cmpuint(dls_after_del->len, ==, 1);
    g_assert_cmpint(((const KajoWebDownloadRecord *)g_ptr_array_index(dls_after_del, 0))->id, ==, d1);

    web_storage_clear_downloads(st);
    g_autoptr(GPtrArray) dls_after_clr = web_storage_list_downloads(st, 20);
    g_assert_cmpuint(dls_after_clr->len, ==, 0);

    /* Session save/load preserves favicon_url */
    g_autoptr(KajoWebModel) sm = web_model_new();
    KajoWebTabMeta *st1 = web_model_add_tab(sm, "https://fav.example/a", "Fav A", NULL, FALSE, 1000);
    web_model_set_tab_favicon(sm, st1->id, "https://fav.example/assets/logo.png");
    KajoWebTabMeta *st2 = web_model_add_tab(sm, "https://plain.example/b", "Plain B", NULL, TRUE, 2000);
    g_assert_nonnull(st2);
    g_assert_true(web_storage_save_session(st, sm));

    g_autoptr(KajoWebModel) loaded_sm = web_model_new();
    g_assert_true(web_storage_load_session(st, loaded_sm));
    g_assert_cmpuint(loaded_sm->tabs->len, ==, 2);
    KajoWebTabMeta *lt1 = web_model_find_tab(loaded_sm, 2);
    KajoWebTabMeta *lt2 = web_model_find_tab(loaded_sm, 1);
    g_assert_nonnull(lt1);
    g_assert_nonnull(lt2);
    g_assert_cmpstr(lt1->favicon_url, ==, "https://fav.example/assets/logo.png");
    g_assert_null(lt2->favicon_url);

    g_autofree gchar *sess_p = g_build_filename(tmp, "session.json", NULL);
    g_unlink(sess_p);

    web_storage_free(st);

    g_autofree gchar *db = g_build_filename(tmp, "history.db", NULL);
    g_autofree gchar *wal = g_build_filename(tmp, "history.db-wal", NULL);
    g_autofree gchar *shm = g_build_filename(tmp, "history.db-shm", NULL);
    g_unlink(db);
    g_unlink(wal);
    g_unlink(shm);
    g_rmdir(tmp);
}

int
main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/web/rail-fsm", test_rail_fsm_transitions);
    g_test_add_func("/web/tab-model-and-suspension", test_tab_model_and_suspension);
    g_test_add_func("/web/suspension-kajo-uris-and-pressure", test_suspension_kajo_uris_and_pressure_policy);
    g_test_add_func("/web/omnibar-classifier", test_omnibar_classifier);
    g_test_add_func("/web/profile-registry-roundtrip", test_profile_registry_roundtrip);
    g_test_add_func("/web/sync-crdt-and-e2ee", test_sync_crdt_and_e2ee);
    g_test_add_func("/web/media-sniffer-core", test_media_sniffer_core);
    g_test_add_func("/web/abp-compiler-safety", test_abp_compiler_safety);
    g_test_add_func("/web/storage-history", test_storage_history_and_delete);
    return g_test_run();
}
