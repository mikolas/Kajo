#include <glib.h>
#include "../src/autohide.h"
#include "../src/config.h"
#include "../src/panel.h"
#include "../src/shell.h"

static gint     g_panel_visible_calls = 0;
static gboolean g_last_panel_visible  = TRUE;

void
shell_app_set_panel_visible(ShellApp *self G_GNUC_UNUSED, gboolean visible)
{
    g_panel_visible_calls++;
    g_last_panel_visible = visible;
}

GtkWindow *
shell_panel_get_window(ShellPanel *panel)
{
    return panel ? panel->window : NULL;
}

GtkWidget *
shell_panel_get_container(ShellPanel *panel)
{
    return panel ? panel->container : NULL;
}

static void
test_autohide_initial_disabled(void)
{
    KajoShellCfg *cfg = kajo_shell_cfg_new_default();
    cfg->autohide_enabled = FALSE;

    ShellAutohide *ah = shell_autohide_new(NULL, cfg);
    g_assert_nonnull(ah);
    g_assert_false(ah->enabled);
    g_assert_cmpint(ah->state, ==, AUTOHIDE_VISIBLE);
    g_assert_cmpuint(ah->hide_timeout_id, ==, 0);

    shell_autohide_destroy(ah);
    kajo_shell_cfg_free(cfg);
}

static void
test_autohide_enter_leave_cycle(void)
{
    KajoShellCfg *cfg = kajo_shell_cfg_new_default();
    cfg->autohide_enabled = TRUE;
    cfg->autohide_reveal_delay = 0;
    cfg->autohide_hide_delay = 15;
    cfg->autohide_reveal_duration = 15;
    cfg->autohide_hide_duration = 15;

    ShellAutohide *ah = shell_autohide_new(NULL, cfg);
    g_assert_nonnull(ah);
    g_assert_true(ah->enabled);
    g_assert_cmpint(ah->state, ==, AUTOHIDE_HIDDEN);
    g_assert_cmpint(ah->hide_duration, ==, 15);

    /* Pointer enters edge strip with reveal_delay = 0 -> reveals immediately */
    shell_autohide_enter(ah);
    g_assert_true(ah->pointer_inside);
    g_assert_cmpint(ah->state, ==, AUTOHIDE_VISIBLE);
    g_assert_cmpuint(ah->hide_timeout_id, ==, 0);

    /* Pointer leaves panel -> schedules hide timeout */
    shell_autohide_leave(ah);
    g_assert_false(ah->pointer_inside);
    g_assert_cmpuint(ah->hide_timeout_id, !=, 0);

    /* Let hide timeout fire */
    gint64 deadline = g_get_monotonic_time() + 500 * 1000;
    while (ah->state != AUTOHIDE_HIDDEN && g_get_monotonic_time() < deadline) {
        g_main_context_iteration(NULL, TRUE);
    }

    g_assert_cmpint(ah->state, ==, AUTOHIDE_HIDDEN);
    g_assert_cmpuint(ah->hide_timeout_id, ==, 0);

    /* Now test reveal_delay > 0 dwell timer and early leave cancellation */
    cfg->autohide_reveal_delay = 25;
    shell_autohide_reload_config(ah, cfg);
    g_assert_cmpint(ah->reveal_delay, ==, 25);

    /* Enter then immediately leave before dwell expires -> stays hidden */
    shell_autohide_enter(ah);
    g_assert_cmpint(ah->state, ==, AUTOHIDE_HIDDEN);
    g_assert_cmpuint(ah->reveal_timeout_id, !=, 0);
    shell_autohide_leave(ah);
    g_assert_cmpuint(ah->reveal_timeout_id, ==, 0);
    g_assert_cmpint(ah->state, ==, AUTOHIDE_HIDDEN);

    /* Enter and hold until dwell expires -> reveals */
    shell_autohide_enter(ah);
    g_assert_cmpuint(ah->reveal_timeout_id, !=, 0);
    deadline = g_get_monotonic_time() + 500 * 1000;
    while (ah->state != AUTOHIDE_VISIBLE && g_get_monotonic_time() < deadline) {
        g_main_context_iteration(NULL, TRUE);
    }
    g_assert_cmpint(ah->state, ==, AUTOHIDE_VISIBLE);
    g_assert_cmpuint(ah->reveal_timeout_id, ==, 0);

    shell_autohide_destroy(ah);
    kajo_shell_cfg_free(cfg);
}

static void
test_autohide_popover_unlock_recovers_stuck_state(void)
{
    KajoShellCfg *cfg = kajo_shell_cfg_new_default();
    cfg->autohide_enabled = TRUE;
    cfg->autohide_reveal_delay = 0;
    cfg->autohide_hide_delay = 15;

    ShellAutohide *ah = shell_autohide_new(NULL, cfg);
    g_assert_cmpint(ah->state, ==, AUTOHIDE_HIDDEN);

    /* Pointer enters panel and opens a popover */
    shell_autohide_enter(ah);
    g_assert_true(ah->pointer_inside);
    g_assert_cmpint(ah->state, ==, AUTOHIDE_VISIBLE);

    shell_autohide_lock(ah);
    g_assert_cmpint(ah->popover_count, ==, 1);

    /* Simulate Wayland popup dismissal consuming the leave event:
     * unlock is called while pointer_inside was still TRUE */
    shell_autohide_unlock(ah);
    g_assert_cmpint(ah->popover_count, ==, 0);
    g_assert_false(ah->pointer_inside);
    g_assert_cmpuint(ah->hide_timeout_id, !=, 0);

    gint64 deadline = g_get_monotonic_time() + 500 * 1000;
    while (ah->state != AUTOHIDE_HIDDEN && g_get_monotonic_time() < deadline) {
        g_main_context_iteration(NULL, TRUE);
    }

    g_assert_cmpint(ah->state, ==, AUTOHIDE_HIDDEN);

    shell_autohide_destroy(ah);
    kajo_shell_cfg_free(cfg);
}

static void
test_autohide_edge_strip_survives_reload(void)
{
    KajoShellCfg *cfg = kajo_shell_cfg_new_default();
    cfg->autohide_enabled = FALSE;
    cfg->autohide_edge_strip_px = 5;

    ShellAutohide *ah = shell_autohide_new(NULL, cfg);
    g_assert_cmpint(ah->edge_strip_px, ==, 5);

    cfg->autohide_edge_strip_px = 9;
    shell_autohide_reload_config(ah, cfg);
    g_assert_cmpint(ah->edge_strip_px, ==, 9);

    shell_autohide_destroy(ah);
    kajo_shell_cfg_free(cfg);
}

static void
test_autohide_reload_config_live(void)
{
    KajoShellCfg *cfg = kajo_shell_cfg_new_default();
    cfg->autohide_enabled = FALSE;
    cfg->autohide_hide_delay = 15;

    ShellAutohide *ah = shell_autohide_new(NULL, cfg);
    g_assert_cmpint(ah->state, ==, AUTOHIDE_VISIBLE);

    /* Enable autohide live via reload_config */
    cfg->autohide_enabled = TRUE;
    shell_autohide_reload_config(ah, cfg);
    g_assert_true(ah->enabled);
    g_assert_cmpuint(ah->hide_timeout_id, !=, 0);

    gint64 deadline = g_get_monotonic_time() + 500 * 1000;
    while (ah->state != AUTOHIDE_HIDDEN && g_get_monotonic_time() < deadline) {
        g_main_context_iteration(NULL, TRUE);
    }
    g_assert_cmpint(ah->state, ==, AUTOHIDE_HIDDEN);

    /* Disable autohide live via reload_config */
    cfg->autohide_enabled = FALSE;
    shell_autohide_reload_config(ah, cfg);
    g_assert_false(ah->enabled);
    g_assert_cmpint(ah->state, ==, AUTOHIDE_VISIBLE);
    g_assert_cmpuint(ah->hide_timeout_id, ==, 0);

    shell_autohide_destroy(ah);
    kajo_shell_cfg_free(cfg);
}

static void
test_autohide_touch_reveal_and_force_hide(void)
{
    KajoShellCfg *cfg = kajo_shell_cfg_new_default();
    cfg->autohide_enabled = TRUE;
    cfg->autohide_hide_delay = 15;
    cfg->touch_gestures_enabled = TRUE;

    ShellAutohide *ah = shell_autohide_new(NULL, cfg);
    g_assert_cmpint(ah->state, ==, AUTOHIDE_HIDDEN);
    /* Touch-friendly edge strip: -(39 - 6) = -33 */
    g_assert_cmpint(ah->anim_target_margin, ==, -(cfg->panel_height - 6));

    /* Touch reveal schedules dwell timer while keeping pointer_inside FALSE */
    shell_autohide_touch_reveal(ah, 20);
    g_assert_false(ah->pointer_inside);
    g_assert_cmpint(ah->state, ==, AUTOHIDE_VISIBLE);
    g_assert_cmpuint(ah->hide_timeout_id, !=, 0);

    /* Outward swipe force-hides immediately */
    shell_autohide_force_hide(ah);
    g_assert_cmpint(ah->state, ==, AUTOHIDE_HIDDEN);
    g_assert_cmpuint(ah->hide_timeout_id, ==, 0);

    /* Touch reveal again and let dwell timeout expire naturally */
    shell_autohide_touch_reveal(ah, 20);
    g_assert_cmpint(ah->state, ==, AUTOHIDE_VISIBLE);

    gint64 deadline = g_get_monotonic_time() + 500 * 1000;
    while (ah->state != AUTOHIDE_HIDDEN && g_get_monotonic_time() < deadline) {
        g_main_context_iteration(NULL, TRUE);
    }
    g_assert_cmpint(ah->state, ==, AUTOHIDE_HIDDEN);

    shell_autohide_destroy(ah);
    kajo_shell_cfg_free(cfg);
}

static void
test_autohide_notifies_shell_app_visibility(void)
{
    KajoShellCfg *cfg = kajo_shell_cfg_new_default();
    cfg->autohide_enabled = TRUE;
    cfg->autohide_reveal_delay = 0;
    cfg->autohide_hide_delay = 10;

    ShellApp fake_app = {0};
    ShellPanel fake_panel = {0};
    fake_panel.app = &fake_app;

    g_panel_visible_calls = 0;
    g_last_panel_visible = TRUE;

    ShellAutohide *ah = shell_autohide_new(&fake_panel, cfg);
    g_assert_cmpint(ah->state, ==, AUTOHIDE_HIDDEN);
    g_assert_cmpint(g_panel_visible_calls, >=, 1);
    g_assert_false(g_last_panel_visible);

    /* Reveal notifies ShellApp TRUE */
    shell_autohide_enter(ah);
    g_assert_true(g_last_panel_visible);

    /* Leave and wait for hide -> notifies ShellApp FALSE */
    shell_autohide_leave(ah);
    gint64 deadline = g_get_monotonic_time() + 500 * 1000;
    while (ah->state != AUTOHIDE_HIDDEN && g_get_monotonic_time() < deadline) {
        g_main_context_iteration(NULL, TRUE);
    }
    g_assert_cmpint(ah->state, ==, AUTOHIDE_HIDDEN);
    g_assert_false(g_last_panel_visible);

    /* Disabling autohide via reload_config notifies ShellApp TRUE */
    cfg->autohide_enabled = FALSE;
    shell_autohide_reload_config(ah, cfg);
    g_assert_cmpint(ah->state, ==, AUTOHIDE_VISIBLE);
    g_assert_true(g_last_panel_visible);

    shell_autohide_destroy(ah);
    kajo_shell_cfg_free(cfg);
}

int
main(int argc, char *argv[])
{
    g_test_init(&argc, &argv, NULL);

    g_test_add_func("/autohide/initial-disabled", test_autohide_initial_disabled);
    g_test_add_func("/autohide/enter-leave-cycle", test_autohide_enter_leave_cycle);
    g_test_add_func("/autohide/popover-unlock-recovery", test_autohide_popover_unlock_recovers_stuck_state);
    g_test_add_func("/autohide/reload-config-live", test_autohide_reload_config_live);
    g_test_add_func("/autohide/edge-strip-survives-reload", test_autohide_edge_strip_survives_reload);
    g_test_add_func("/autohide/touch-reveal-and-force-hide", test_autohide_touch_reveal_and_force_hide);
    g_test_add_func("/autohide/notifies-shell-app-visibility", test_autohide_notifies_shell_app_visibility);

    return g_test_run();
}
