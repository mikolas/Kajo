#include <gtk/gtk.h>
#include "../src/common/kajo_chrome.h"

static void
drain_main_context(void)
{
    for (int i = 0; i < 32 && g_main_context_iteration(NULL, FALSE); i++) {
    }
}

static void
test_tier_boundaries_and_hysteresis(void)
{
    g_assert_cmpint(kajo_col_tier_for_width(460), ==, KAJO_COL_S);
    g_assert_cmpint(kajo_col_tier_for_width(639), ==, KAJO_COL_S);
    g_assert_cmpint(kajo_col_tier_for_width(640), ==, KAJO_COL_M);
    g_assert_cmpint(kajo_col_tier_for_width(959), ==, KAJO_COL_M);
    g_assert_cmpint(kajo_col_tier_for_width(960), ==, KAJO_COL_L);
    g_assert_cmpint(kajo_col_tier_for_width(1399), ==, KAJO_COL_L);
    g_assert_cmpint(kajo_col_tier_for_width(1400), ==, KAJO_COL_XL);
    g_assert_cmpint(kajo_col_tier_for_width(1920), ==, KAJO_COL_XL);

    g_assert_cmpstr(kajo_col_tier_css_class(KAJO_COL_S), ==, "col-s");
    g_assert_cmpstr(kajo_col_tier_css_class(KAJO_COL_M), ==, "col-m");
    g_assert_cmpstr(kajo_col_tier_css_class(KAJO_COL_L), ==, "col-l");
    g_assert_cmpstr(kajo_col_tier_css_class(KAJO_COL_XL), ==, "col-xl");

    /* Hysteresis resists flicker across 640 / 960 / 1400 within +/- 12px */
    g_assert_cmpint(kajo_col_tier_with_hysteresis(645, KAJO_COL_S, 12), ==, KAJO_COL_S);
    g_assert_cmpint(kajo_col_tier_with_hysteresis(652, KAJO_COL_S, 12), ==, KAJO_COL_M);
    g_assert_cmpint(kajo_col_tier_with_hysteresis(632, KAJO_COL_M, 12), ==, KAJO_COL_M);
    g_assert_cmpint(kajo_col_tier_with_hysteresis(627, KAJO_COL_M, 12), ==, KAJO_COL_S);
    g_assert_cmpint(kajo_col_tier_with_hysteresis(965, KAJO_COL_M, 12), ==, KAJO_COL_M);
    g_assert_cmpint(kajo_col_tier_with_hysteresis(972, KAJO_COL_M, 12), ==, KAJO_COL_L);
    g_assert_cmpint(kajo_col_tier_with_hysteresis(952, KAJO_COL_L, 12), ==, KAJO_COL_L);
    g_assert_cmpint(kajo_col_tier_with_hysteresis(947, KAJO_COL_L, 12), ==, KAJO_COL_M);
    g_assert_cmpint(kajo_col_tier_with_hysteresis(1408, KAJO_COL_L, 12), ==, KAJO_COL_L);
    g_assert_cmpint(kajo_col_tier_with_hysteresis(1412, KAJO_COL_L, 12), ==, KAJO_COL_XL);
    g_assert_cmpint(kajo_col_tier_with_hysteresis(1390, KAJO_COL_XL, 12), ==, KAJO_COL_XL);
    g_assert_cmpint(kajo_col_tier_with_hysteresis(1387, KAJO_COL_XL, 12), ==, KAJO_COL_L);
}

static void
test_pane_state_restore_and_user_override(void)
{
    GtkWidget *pane = g_object_ref_sink(gtk_box_new(GTK_ORIENTATION_VERTICAL, 0));
    KajoResponsivePaneState st = {0};
    kajo_responsive_pane_init(&st, TRUE);

    /* Shrink to narrow -> auto-collapses while preserving user_visible=TRUE */
    g_assert_false(kajo_responsive_pane_sync(&st, pane, TRUE));
    g_assert_false(gtk_widget_get_visible(pane));
    g_assert_true(st.user_visible);
    g_assert_true(st.auto_collapsed);

    /* User manually peeks pane while narrow -> does not forget wide preference */
    g_assert_true(kajo_responsive_pane_toggle(&st, pane, TRUE));
    g_assert_true(gtk_widget_get_visible(pane));
    g_assert_true(st.user_visible);

    /* User closes it while narrow */
    g_assert_false(kajo_responsive_pane_toggle(&st, pane, TRUE));
    g_assert_true(st.auto_collapsed);

    /* Widen back -> restores user_visible=TRUE */
    g_assert_true(kajo_responsive_pane_sync(&st, pane, FALSE));
    g_assert_true(gtk_widget_get_visible(pane));
    g_assert_false(st.auto_collapsed);

    /* User explicitly hides while wide -> stays hidden across narrow/wide cycle */
    g_assert_false(kajo_responsive_pane_toggle(&st, pane, FALSE));
    g_assert_false(st.user_visible);
    g_assert_false(kajo_responsive_pane_sync(&st, pane, TRUE));
    g_assert_false(kajo_responsive_pane_sync(&st, pane, FALSE));
    g_assert_false(gtk_widget_get_visible(pane));

    g_object_run_dispose(G_OBJECT(pane));
    g_object_unref(pane);
}

typedef struct {
    int         calls;
    KajoColTier last_tier;
    int         last_width;
} ResponsiveSpy;

static void
on_resp_cb(KajoColTier tier, int width, gpointer user_data)
{
    ResponsiveSpy *spy = user_data;
    spy->calls++;
    spy->last_tier = tier;
    spy->last_width = width;
}

static void
test_responsive_controller_and_shortcuts_dialog(void)
{
    GtkWidget *win = g_object_ref_sink(gtk_window_new());
    kajo_chrome_window_init(GTK_WINDOW(win), "shell-files-window");
    g_assert_true(gtk_widget_has_css_class(win, "kajo-window"));
    g_assert_true(gtk_widget_has_css_class(win, "shell-settings-window"));
    g_assert_true(gtk_widget_has_css_class(win, "shell-files-window"));
    g_assert_false(gtk_window_get_decorated(GTK_WINDOW(win)));

    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *title_lbl = gtk_label_new("KAJO TEST");
    GtkWidget *btn_float = kajo_chrome_float_button_new();
    GtkWidget *btn_close = kajo_chrome_close_button_new(GTK_WINDOW(win));
    GtkWidget *ov_box = NULL;
    GtkWidget *ov_btn = kajo_chrome_overflow_button_new(&ov_box);
    GtkPopover *ov_pop = gtk_menu_button_get_popover(GTK_MENU_BUTTON(ov_btn));
    kajo_chrome_overflow_add_item(ov_box, ov_pop, "Action One", "Ctrl+1", NULL, NULL);

    gtk_box_append(GTK_BOX(hdr), title_lbl);
    gtk_box_append(GTK_BOX(hdr), ov_btn);
    gtk_box_append(GTK_BOX(hdr), btn_float);
    gtk_box_append(GTK_BOX(hdr), btn_close);
    gtk_box_append(GTK_BOX(root), hdr);
    gtk_window_set_child(GTK_WINDOW(win), root);
    gtk_window_set_default_size(GTK_WINDOW(win), 1120, 700);

    ResponsiveSpy spy = {0};
    KajoResponsiveController *rc = kajo_responsive_attach(
        GTK_WINDOW(win), KAJO_FOOTPRINT_A, on_resp_cb, &spy
    );
    kajo_responsive_bind_float_button(rc, btn_float);
    kajo_responsive_bind_title_label(rc, title_lbl, "KAJO TEST", "TEST", NULL);
    kajo_responsive_sync(rc);

    g_assert_cmpint(kajo_responsive_get_tier(rc), ==, KAJO_COL_L);
    g_assert_true(gtk_widget_has_css_class(win, "col-l"));
    g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(btn_float)), ==, "🗗 FLOAT / TILE");
    g_assert_true(gtk_widget_get_visible(title_lbl));

    gtk_widget_realize(win);
    drain_main_context();

    /* Simulate M (710px) and S (480px) column widths */
    kajo_responsive_set_simulated_width(rc, 710);
    drain_main_context();
    g_assert_cmpint(kajo_responsive_get_tier(rc), ==, KAJO_COL_M);
    g_assert_true(gtk_widget_has_css_class(win, "col-m"));
    g_assert_true(gtk_widget_has_css_class(win, "compact-hdr"));
    g_assert_false(gtk_widget_has_css_class(win, "col-l"));
    g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(btn_float)), ==, "🗗");
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(title_lbl)), ==, "TEST");

    kajo_responsive_set_simulated_width(rc, 480);
    drain_main_context();
    g_assert_cmpint(kajo_responsive_get_tier(rc), ==, KAJO_COL_S);
    g_assert_true(gtk_widget_has_css_class(win, "col-s"));
    g_assert_true(gtk_widget_has_css_class(win, "narrow-col"));
    g_assert_false(gtk_widget_get_visible(title_lbl));

    /* Simulate XL (1440px) */
    kajo_responsive_set_simulated_width(rc, 1440);
    drain_main_context();
    g_assert_cmpint(kajo_responsive_get_tier(rc), ==, KAJO_COL_XL);
    g_assert_true(gtk_widget_has_css_class(win, "col-xl"));
    g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(btn_float)), ==, "🗗 FLOAT / TILE");

    /* F1 shortcuts dialog open & second call toggle */
    static const KajoShortcutEntry entries[] = {
        { "WINDOW", "Ctrl+Q", "Close Window" },
        { "SEARCH", "Ctrl+F", "Filter" },
    };
    kajo_chrome_show_shortcuts_dialog(GTK_WINDOW(win), "TEST APP", entries, G_N_ELEMENTS(entries));
    drain_main_context();
    kajo_chrome_show_shortcuts_dialog(GTK_WINDOW(win), "TEST APP", entries, G_N_ELEMENTS(entries));
    drain_main_context();

    /* Idempotent detach + double-dispose */
    kajo_responsive_detach(rc);
    kajo_responsive_detach(rc);
    g_object_run_dispose(G_OBJECT(win));
    drain_main_context();
    g_object_run_dispose(G_OBJECT(win));
    drain_main_context();
    g_object_unref(win);
}

int
main(int argc, char **argv)
{
    g_setenv("GTK_A11Y", "none", FALSE);
    g_setenv("GSK_RENDERER", "cairo", FALSE);

    g_test_init(&argc, &argv, NULL);

    g_test_add_func("/chrome/tier-boundaries-and-hysteresis", test_tier_boundaries_and_hysteresis);

    if (!gtk_init_check()) {
        g_test_skip("GTK4 display unavailable; skipping widget tests");
        return g_test_run();
    }

    g_test_add_func("/chrome/pane-state-restore-and-override", test_pane_state_restore_and_user_override);
    g_test_add_func("/chrome/responsive-controller-and-shortcuts", test_responsive_controller_and_shortcuts_dialog);

    return g_test_run();
}
