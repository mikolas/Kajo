#include "kajo_chrome.h"
#include "spawn_detached.h"
#include "../compositor/compositor.h"
#include <string.h>

#define KAJO_TIER_HYSTERESIS_PX 12

struct _KajoResponsiveController {
    GWeakRef               win_ref;
    GWeakRef               surface_ref;
    GWeakRef               float_btn_ref;
    GWeakRef               title_lbl_ref;
    char                  *full_title;
    char                  *m_title;
    char                  *s_title;

    KajoFootprintClass     footprint;
    KajoColTier            tier;
    int                    last_width;
    int                    simulated_width;
    gboolean               has_applied;
    gboolean               detached;

    KajoResponsiveCallback cb;
    gpointer               user_data;

    gulong                 realize_id;
    gulong                 def_width_id;
    gulong                 surface_width_id;
};

KajoColTier
kajo_col_tier_for_width(int width)
{
    if (width < 640)  return KAJO_COL_S;
    if (width < 960)  return KAJO_COL_M;
    if (width < 1400) return KAJO_COL_L;
    return KAJO_COL_XL;
}

KajoColTier
kajo_col_tier_with_hysteresis(int width, KajoColTier prev, int margin_px)
{
    if (margin_px <= 0)
        return kajo_col_tier_for_width(width);

    switch (prev) {
    case KAJO_COL_S:
        if (width < 640 + margin_px)
            return KAJO_COL_S;
        return kajo_col_tier_for_width(width);
    case KAJO_COL_M:
        if (width < 640 - margin_px)
            return KAJO_COL_S;
        if (width >= 960 + margin_px)
            return kajo_col_tier_for_width(width);
        return KAJO_COL_M;
    case KAJO_COL_L:
        if (width < 960 - margin_px)
            return kajo_col_tier_for_width(width);
        if (width >= 1400 + margin_px)
            return KAJO_COL_XL;
        return KAJO_COL_L;
    case KAJO_COL_XL:
        if (width >= 1400 - margin_px)
            return KAJO_COL_XL;
        return kajo_col_tier_for_width(width);
    }
    return kajo_col_tier_for_width(width);
}

const char *
kajo_col_tier_css_class(KajoColTier tier)
{
    switch (tier) {
    case KAJO_COL_S:  return "col-s";
    case KAJO_COL_M:  return "col-m";
    case KAJO_COL_L:  return "col-l";
    case KAJO_COL_XL: return "col-xl";
    }
    return "col-l";
}

void
kajo_responsive_pane_init(KajoResponsivePaneState *st, gboolean initial_visible)
{
    if (!st) return;
    st->user_visible = initial_visible;
    st->auto_collapsed = FALSE;
    st->initialized = TRUE;
}

gboolean
kajo_responsive_pane_sync(KajoResponsivePaneState *st, GtkWidget *pane, gboolean should_auto_collapse)
{
    if (!st || !pane)
        return FALSE;
    if (!st->initialized)
        kajo_responsive_pane_init(st, gtk_widget_get_visible(pane));

    if (should_auto_collapse) {
        if (gtk_widget_get_visible(pane)) {
            gtk_widget_set_visible(pane, FALSE);
            st->auto_collapsed = TRUE;
        }
    } else if (st->auto_collapsed) {
        gtk_widget_set_visible(pane, st->user_visible);
        st->auto_collapsed = FALSE;
    } else {
        gtk_widget_set_visible(pane, st->user_visible);
    }
    return gtk_widget_get_visible(pane);
}

gboolean
kajo_responsive_pane_toggle(KajoResponsivePaneState *st, GtkWidget *pane, gboolean in_auto_collapse_tier)
{
    if (!st || !pane)
        return FALSE;
    if (!st->initialized)
        kajo_responsive_pane_init(st, gtk_widget_get_visible(pane));

    gboolean next_vis = !gtk_widget_get_visible(pane);
    gtk_widget_set_visible(pane, next_vis);

    if (in_auto_collapse_tier) {
        st->auto_collapsed = !next_vis;
    } else {
        st->user_visible = next_vis;
        st->auto_collapsed = FALSE;
    }
    return next_vis;
}

static void
apply_bound_widgets(KajoResponsiveController *rc)
{
    if (!rc || rc->detached)
        return;

    g_autoptr(GtkWidget) btn_float = g_weak_ref_get(&rc->float_btn_ref);
    if (btn_float && GTK_IS_BUTTON(btn_float)) {
        const char *lbl = (rc->tier <= KAJO_COL_M) ? "🗗" : "🗗 FLOAT / TILE";
        gtk_button_set_label(GTK_BUTTON(btn_float), lbl);
    }

    g_autoptr(GtkWidget) title_lbl = g_weak_ref_get(&rc->title_lbl_ref);
    if (title_lbl && GTK_IS_LABEL(title_lbl)) {
        const char *txt = rc->full_title;
        if (rc->tier == KAJO_COL_S)
            txt = rc->s_title;
        else if (rc->tier == KAJO_COL_M)
            txt = rc->m_title;

        if (txt) {
            gtk_label_set_text(GTK_LABEL(title_lbl), txt);
            gtk_widget_set_visible(title_lbl, TRUE);
        } else {
            gtk_widget_set_visible(title_lbl, FALSE);
        }
    }
}

static void
apply_window_tier_classes(GtkWidget *win, KajoColTier tier)
{
    static const char *const tier_classes[] = { "col-s", "col-m", "col-l", "col-xl" };
    for (guint i = 0; i < G_N_ELEMENTS(tier_classes); i++) {
        if ((KajoColTier)i == tier)
            gtk_widget_add_css_class(win, tier_classes[i]);
        else
            gtk_widget_remove_css_class(win, tier_classes[i]);
    }

    if (tier == KAJO_COL_S)
        gtk_widget_add_css_class(win, "narrow-col");
    else
        gtk_widget_remove_css_class(win, "narrow-col");

    if (tier == KAJO_COL_M)
        gtk_widget_add_css_class(win, "compact-hdr");
    else
        gtk_widget_remove_css_class(win, "compact-hdr");
}

static void
evaluate_width(KajoResponsiveController *rc, int width, gboolean use_hysteresis, gboolean force_cb)
{
    if (!rc || rc->detached || width <= 0)
        return;

    g_autoptr(GtkWindow) win = g_weak_ref_get(&rc->win_ref);
    if (!win)
        return;

    KajoColTier next = (rc->has_applied && use_hysteresis)
        ? kajo_col_tier_with_hysteresis(width, rc->tier, KAJO_TIER_HYSTERESIS_PX)
        : kajo_col_tier_for_width(width);

    gboolean changed = (!rc->has_applied || next != rc->tier);
    rc->tier = next;
    rc->last_width = width;
    rc->has_applied = TRUE;

    if (changed || force_cb) {
        apply_window_tier_classes(GTK_WIDGET(win), rc->tier);
        apply_bound_widgets(rc);
        if (rc->cb)
            rc->cb(rc->tier, width, rc->user_data);
    }
}

static void
on_rc_surface_width_changed(GdkSurface *surface, GParamSpec *pspec G_GNUC_UNUSED, gpointer ud)
{
    KajoResponsiveController *rc = ud;
    if (!rc || rc->detached || rc->simulated_width >= 460)
        return;
    evaluate_width(rc, gdk_surface_get_width(surface), TRUE, FALSE);
}

static void
on_rc_default_width_changed(GtkWindow *win, GParamSpec *pspec G_GNUC_UNUSED, gpointer ud)
{
    KajoResponsiveController *rc = ud;
    if (!rc || rc->detached || rc->simulated_width >= 460)
        return;
    int dw = 0;
    gtk_window_get_default_size(win, &dw, NULL);
    if (dw > 0)
        evaluate_width(rc, dw, TRUE, FALSE);
}

static void
on_rc_window_realize(GtkWidget *widget, gpointer ud)
{
    KajoResponsiveController *rc = ud;
    if (!rc || rc->detached)
        return;

    GdkSurface *surface = gtk_native_get_surface(GTK_NATIVE(widget));
    if (surface) {
        g_autoptr(GdkSurface) prev = g_weak_ref_get(&rc->surface_ref);
        if (prev && rc->surface_width_id > 0) {
            g_signal_handler_disconnect(prev, rc->surface_width_id);
            rc->surface_width_id = 0;
        }
        g_weak_ref_set(&rc->surface_ref, surface);
        rc->surface_width_id = g_signal_connect(surface, "notify::width",
                                                G_CALLBACK(on_rc_surface_width_changed), rc);
        if (rc->simulated_width < 460) {
            int sw = gdk_surface_get_width(surface);
            if (sw > 0)
                evaluate_width(rc, sw, FALSE, FALSE);
        }
    }
}

static void
kajo_responsive_free(KajoResponsiveController *rc)
{
    if (!rc)
        return;
    kajo_responsive_detach(rc);
    g_weak_ref_clear(&rc->win_ref);
    g_weak_ref_clear(&rc->surface_ref);
    g_weak_ref_clear(&rc->float_btn_ref);
    g_weak_ref_clear(&rc->title_lbl_ref);
    g_free(rc->full_title);
    g_free(rc->m_title);
    g_free(rc->s_title);
    g_free(rc);
}

KajoResponsiveController *
kajo_responsive_attach(GtkWindow              *window,
                       KajoFootprintClass      footprint,
                       KajoResponsiveCallback  cb,
                       gpointer                user_data)
{
    g_return_val_if_fail(GTK_IS_WINDOW(window), NULL);

    KajoResponsiveController *rc = g_new0(KajoResponsiveController, 1);
    g_weak_ref_init(&rc->win_ref, window);
    g_weak_ref_init(&rc->surface_ref, NULL);
    g_weak_ref_init(&rc->float_btn_ref, NULL);
    g_weak_ref_init(&rc->title_lbl_ref, NULL);
    rc->footprint = footprint;
    rc->cb = cb;
    rc->user_data = user_data;

    int init_w = 0;
    gtk_window_get_default_size(window, &init_w, NULL);
    if (init_w <= 0)
        init_w = (footprint == KAJO_FOOTPRINT_C) ? 1280 : 1120;
    rc->tier = kajo_col_tier_for_width(init_w);
    rc->last_width = init_w;

    rc->realize_id = g_signal_connect(window, "realize", G_CALLBACK(on_rc_window_realize), rc);
    rc->def_width_id = g_signal_connect(window, "notify::default-width", G_CALLBACK(on_rc_default_width_changed), rc);

    g_object_set_data_full(G_OBJECT(window), "kajo-responsive-ctrl", rc,
                           (GDestroyNotify)kajo_responsive_free);

    evaluate_width(rc, init_w, FALSE, TRUE);
    if (gtk_widget_get_realized(GTK_WIDGET(window)))
        on_rc_window_realize(GTK_WIDGET(window), rc);

    return rc;
}

void
kajo_responsive_detach(KajoResponsiveController *rc)
{
    if (!rc || rc->detached)
        return;
    rc->detached = TRUE;
    rc->cb = NULL;
    rc->user_data = NULL;

    g_autoptr(GdkSurface) surface = g_weak_ref_get(&rc->surface_ref);
    if (surface && rc->surface_width_id > 0)
        g_signal_handler_disconnect(surface, rc->surface_width_id);
    rc->surface_width_id = 0;

    g_autoptr(GtkWindow) win = g_weak_ref_get(&rc->win_ref);
    if (win) {
        if (rc->realize_id > 0)
            g_signal_handler_disconnect(win, rc->realize_id);
        if (rc->def_width_id > 0)
            g_signal_handler_disconnect(win, rc->def_width_id);
    }
    rc->realize_id = 0;
    rc->def_width_id = 0;
}

void
kajo_responsive_bind_float_button(KajoResponsiveController *rc, GtkWidget *btn_float)
{
    if (!rc || rc->detached)
        return;
    g_weak_ref_set(&rc->float_btn_ref, btn_float);
    apply_bound_widgets(rc);
}

void
kajo_responsive_bind_title_label(KajoResponsiveController *rc,
                                 GtkWidget                *title_lbl,
                                 const char               *full_title,
                                 const char               *m_title,
                                 const char               *s_title)
{
    if (!rc || rc->detached)
        return;
    g_free(rc->full_title);
    g_free(rc->m_title);
    g_free(rc->s_title);
    rc->full_title = g_strdup(full_title);
    rc->m_title    = g_strdup(m_title);
    rc->s_title    = g_strdup(s_title);
    g_weak_ref_set(&rc->title_lbl_ref, title_lbl);
    apply_bound_widgets(rc);
}

void
kajo_responsive_set_simulated_width(KajoResponsiveController *rc, int col_width)
{
    if (!rc || rc->detached)
        return;
    g_autoptr(GtkWindow) win = g_weak_ref_get(&rc->win_ref);
    if (!win)
        return;

    rc->simulated_width = col_width;
    if (col_width >= 460) {
        GtkWidget *child = gtk_window_get_child(win);
        if (child && !g_object_get_data(G_OBJECT(child), "kajo-sim-paned")) {
            g_object_ref(child);
            gtk_window_set_child(win, NULL);

            GtkWidget *hpaned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
            g_object_set_data(G_OBJECT(hpaned), "kajo-sim-paned", GINT_TO_POINTER(1));
            gtk_paned_set_resize_start_child(GTK_PANED(hpaned), FALSE);
            gtk_paned_set_shrink_start_child(GTK_PANED(hpaned), TRUE);
            gtk_paned_set_position(GTK_PANED(hpaned), col_width);
            gtk_paned_set_start_child(GTK_PANED(hpaned), child);
            gtk_paned_set_end_child(GTK_PANED(hpaned), gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0));
            gtk_window_set_child(win, hpaned);
            g_object_unref(child);
        } else if (GTK_IS_PANED(child)) {
            gtk_paned_set_position(GTK_PANED(child), col_width);
        }
        evaluate_width(rc, col_width, FALSE, TRUE);
    } else if (rc->last_width > 0) {
        evaluate_width(rc, rc->last_width, FALSE, TRUE);
    }
}

void
kajo_responsive_sync(KajoResponsiveController *rc)
{
    if (!rc || rc->detached)
        return;
    int w = (rc->simulated_width >= 460) ? rc->simulated_width : rc->last_width;
    if (w > 0)
        evaluate_width(rc, w, FALSE, TRUE);
}

KajoColTier
kajo_responsive_get_tier(const KajoResponsiveController *rc)
{
    return rc ? rc->tier : KAJO_COL_L;
}

int
kajo_responsive_get_width(const KajoResponsiveController *rc)
{
    return rc ? rc->last_width : 0;
}

/* ─── Canonical Window & Chrome Helpers ─── */

void
kajo_chrome_window_init(GtkWindow *win, const char *app_css_class)
{
    g_return_if_fail(GTK_IS_WINDOW(win));
    gtk_window_set_decorated(win, FALSE);
    gtk_widget_add_css_class(GTK_WIDGET(win), "kajo-window");
    gtk_widget_add_css_class(GTK_WIDGET(win), "shell-settings-window");
    if (app_css_class && app_css_class[0])
        gtk_widget_add_css_class(GTK_WIDGET(win), app_css_class);
}

static void
on_chrome_float_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data G_GNUC_UNUSED)
{
    niri_toggle_window_floating();
}

GtkWidget *
kajo_chrome_float_button_new(void)
{
    GtkWidget *btn = gtk_button_new_with_label("🗗 FLOAT / TILE");
    gtk_widget_add_css_class(btn, "flat");
    gtk_widget_add_css_class(btn, "kajo-tool-btn");
    gtk_widget_set_tooltip_text(btn, "Float / Tile Window");
    gtk_widget_set_valign(btn, GTK_ALIGN_CENTER);
    g_signal_connect(btn, "clicked", G_CALLBACK(on_chrome_float_clicked), NULL);
    return btn;
}

static void
on_chrome_close_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    if (GTK_IS_WINDOW(user_data))
        gtk_window_close(GTK_WINDOW(user_data));
}

GtkWidget *
kajo_chrome_close_button_new(GtkWindow *win)
{
    GtkWidget *btn = gtk_button_new_with_label("✕");
    gtk_widget_add_css_class(btn, "kajo-close-btn");
    gtk_widget_set_tooltip_text(btn, "Close Window (Ctrl+Q)");
    gtk_widget_set_valign(btn, GTK_ALIGN_CENTER);
    if (win)
        g_signal_connect_object(btn, "clicked", G_CALLBACK(on_chrome_close_clicked), win, 0);
    return btn;
}

GtkWidget *
kajo_chrome_overflow_button_new(GtkWidget **out_menu_box)
{
    GtkWidget *mb = gtk_menu_button_new();
    gtk_menu_button_set_label(GTK_MENU_BUTTON(mb), "⋯");
    gtk_widget_add_css_class(mb, "kajo-overflow-btn");
    gtk_widget_set_tooltip_text(mb, "More Actions");
    gtk_widget_set_valign(mb, GTK_ALIGN_CENTER);

    GtkWidget *pop = gtk_popover_new();
    gtk_popover_set_has_arrow(GTK_POPOVER(pop), FALSE);
    gtk_widget_add_css_class(pop, "kajo-overflow-popover");

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_size_request(box, 220, -1);
    gtk_popover_set_child(GTK_POPOVER(pop), box);
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(mb), pop);

    if (out_menu_box)
        *out_menu_box = box;
    return mb;
}

static void
on_overflow_item_pre_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    GWeakRef *ref = user_data;
    g_autoptr(GtkPopover) pop = ref ? g_weak_ref_get(ref) : NULL;
    if (pop)
        gtk_popover_popdown(pop);
}

static void
weak_ref_free(gpointer data)
{
    GWeakRef *ref = data;
    if (!ref) return;
    g_weak_ref_clear(ref);
    g_free(ref);
}

static void
weak_ref_closure_free(gpointer data, GClosure *closure G_GNUC_UNUSED)
{
    weak_ref_free(data);
}

GtkWidget *
kajo_chrome_overflow_add_item(GtkWidget  *menu_box,
                              GtkPopover *popover,
                              const char *label,
                              const char *shortcut,
                              GCallback   clicked_cb,
                              gpointer    user_data)
{
    g_return_val_if_fail(GTK_IS_BOX(menu_box), NULL);

    GtkWidget *btn = gtk_button_new();
    gtk_widget_add_css_class(btn, "flat");
    gtk_widget_add_css_class(btn, "kajo-overflow-item");
    gtk_widget_set_halign(btn, GTK_ALIGN_FILL);

    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_valign(row, GTK_ALIGN_CENTER);

    GtkWidget *lbl = gtk_label_new(label ? label : "");
    gtk_widget_set_hexpand(lbl, TRUE);
    gtk_widget_set_halign(lbl, GTK_ALIGN_START);
    gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
    gtk_widget_set_valign(lbl, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(row), lbl);

    if (shortcut && shortcut[0]) {
        GtkWidget *sc = gtk_label_new(shortcut);
        gtk_widget_add_css_class(sc, "kajo-shortcut-hint");
        gtk_widget_set_halign(sc, GTK_ALIGN_END);
        gtk_widget_set_valign(sc, GTK_ALIGN_CENTER);
        gtk_box_append(GTK_BOX(row), sc);
    }

    gtk_button_set_child(GTK_BUTTON(btn), row);
    if (popover) {
        GWeakRef *ref = g_new0(GWeakRef, 1);
        g_weak_ref_init(ref, popover);
        g_signal_connect_data(btn, "clicked", G_CALLBACK(on_overflow_item_pre_clicked),
                              ref, weak_ref_closure_free, 0);
    }
    if (clicked_cb)
        g_signal_connect(btn, "clicked", clicked_cb, user_data);

    gtk_box_append(GTK_BOX(menu_box), btn);
    return btn;
}

gboolean
kajo_chrome_is_text_input_focused(GtkWindow *win)
{
    if (!GTK_IS_WINDOW(win))
        return FALSE;
    GtkWidget *focus = gtk_window_get_focus(win);
    if (!focus)
        return FALSE;
    return (GTK_IS_EDITABLE(focus) ||
            GTK_IS_ENTRY(focus) ||
            GTK_IS_SEARCH_ENTRY(focus) ||
            GTK_IS_PASSWORD_ENTRY(focus) ||
            GTK_IS_TEXT_VIEW(focus) ||
            gtk_widget_get_ancestor(focus, GTK_TYPE_ENTRY) != NULL ||
            gtk_widget_get_ancestor(focus, GTK_TYPE_SEARCH_ENTRY) != NULL ||
            gtk_widget_get_ancestor(focus, GTK_TYPE_PASSWORD_ENTRY) != NULL ||
            gtk_widget_get_ancestor(focus, GTK_TYPE_TEXT_VIEW) != NULL);
}

gboolean
kajo_chrome_open_settings(const char *page)
{
    g_autoptr(GError) err = NULL;
    if (page && page[0]) {
        const char *argv[] = { "kajo-settings", "--page", page, NULL };
        if (kajo_spawn_detached_argv(NULL, argv, NULL, &err))
            return TRUE;
    } else {
        const char *argv[] = { "kajo-settings", NULL };
        if (kajo_spawn_detached_argv(NULL, argv, NULL, &err))
            return TRUE;
    }
    if (err)
        g_warning("kajo_chrome_open_settings: %s", err->message);
    return FALSE;
}

/* ─── Unified F1 Shortcuts Dialog ─── */

typedef struct {
    GtkWidget *row_widget;
    char      *search_blob; /* folded lowercase section + keys + desc */
} ShortcutFilterRow;

typedef struct {
    GtkWidget *header_widget;
    GPtrArray *rows; /* ShortcutFilterRow* (unowned widgets) */
} ShortcutFilterSection;

typedef struct {
    GtkWidget *dialog;
    GtkWidget *search_entry;
    GPtrArray *sections; /* ShortcutFilterSection* */
    GPtrArray *all_rows; /* ShortcutFilterRow* */
} ShortcutDialogCtx;

static void
shortcut_filter_row_free(gpointer data)
{
    ShortcutFilterRow *r = data;
    if (!r) return;
    g_free(r->search_blob);
    g_free(r);
}

static void
shortcut_filter_section_free(gpointer data)
{
    ShortcutFilterSection *s = data;
    if (!s) return;
    g_clear_pointer(&s->rows, g_ptr_array_unref);
    g_free(s);
}

static void
shortcut_dialog_ctx_free(gpointer data)
{
    ShortcutDialogCtx *ctx = data;
    if (!ctx) return;
    g_clear_pointer(&ctx->sections, g_ptr_array_unref);
    g_clear_pointer(&ctx->all_rows, g_ptr_array_unref);
    g_free(ctx);
}

static void
on_shortcut_filter_changed(GtkSearchEntry *entry, gpointer ud)
{
    ShortcutDialogCtx *ctx = ud;
    if (!ctx) return;
    const char *raw = gtk_editable_get_text(GTK_EDITABLE(entry));
    g_autofree char *q = raw ? g_utf8_strdown(raw, -1) : g_strdup("");
    gboolean has_q = (q && q[0] != '\0');

    for (guint i = 0; i < ctx->all_rows->len; i++) {
        ShortcutFilterRow *r = g_ptr_array_index(ctx->all_rows, i);
        gboolean vis = (!has_q || (r->search_blob && strstr(r->search_blob, q) != NULL));
        gtk_widget_set_visible(r->row_widget, vis);
    }

    for (guint i = 0; i < ctx->sections->len; i++) {
        ShortcutFilterSection *sec = g_ptr_array_index(ctx->sections, i);
        gboolean any_vis = FALSE;
        for (guint j = 0; j < sec->rows->len; j++) {
            ShortcutFilterRow *r = g_ptr_array_index(sec->rows, j);
            if (gtk_widget_get_visible(r->row_widget)) {
                any_vis = TRUE;
                break;
            }
        }
        gtk_widget_set_visible(sec->header_widget, any_vis);
    }
}

static gboolean
on_shortcut_dialog_key(GtkEventControllerKey *ctrl G_GNUC_UNUSED,
                       guint                  keyval,
                       guint                  keycode G_GNUC_UNUSED,
                       GdkModifierType        state,
                       gpointer               ud)
{
    ShortcutDialogCtx *ctx = ud;
    if (!ctx || !ctx->dialog)
        return FALSE;

    gboolean mod = (state & GDK_CONTROL_MASK) != 0;
    if (keyval == GDK_KEY_Escape) {
        const char *q = gtk_editable_get_text(GTK_EDITABLE(ctx->search_entry));
        if (q && q[0] != '\0') {
            gtk_editable_set_text(GTK_EDITABLE(ctx->search_entry), "");
            return TRUE;
        }
        gtk_window_close(GTK_WINDOW(ctx->dialog));
        return TRUE;
    }
    if (keyval == GDK_KEY_F1 ||
        (mod && (keyval == GDK_KEY_w || keyval == GDK_KEY_W ||
                 keyval == GDK_KEY_q || keyval == GDK_KEY_Q))) {
        gtk_window_close(GTK_WINDOW(ctx->dialog));
        return TRUE;
    }
    return FALSE;
}

void
kajo_chrome_show_shortcuts_dialog(GtkWindow               *parent,
                                  const char              *app_title,
                                  const KajoShortcutEntry *entries,
                                  gsize                    n_entries)
{
    g_return_if_fail(GTK_IS_WINDOW(parent));

    GWeakRef *existing_ref = g_object_get_data(G_OBJECT(parent), "kajo-shortcuts-dlg-ref");
    if (existing_ref) {
        g_autoptr(GtkWindow) existing = g_weak_ref_get(existing_ref);
        if (existing) {
            gtk_window_close(existing);
            return;
        }
    }

    GtkWidget *dlg = gtk_window_new();
    kajo_chrome_window_init(GTK_WINDOW(dlg), "kajo-shortcuts-dialog");
    gtk_window_set_transient_for(GTK_WINDOW(dlg), parent);
    gtk_window_set_modal(GTK_WINDOW(dlg), TRUE);
    gtk_window_set_destroy_with_parent(GTK_WINDOW(dlg), TRUE);
    gtk_window_set_default_size(GTK_WINDOW(dlg), 540, 500);

    g_autofree char *win_title = g_strdup_printf("%s — KEYBOARD SHORTCUTS", app_title ? app_title : "KAJO");
    gtk_window_set_title(GTK_WINDOW(dlg), win_title);

    GWeakRef *store_ref = g_new0(GWeakRef, 1);
    g_weak_ref_init(store_ref, dlg);
    g_object_set_data_full(G_OBJECT(parent), "kajo-shortcuts-dlg-ref", store_ref, weak_ref_free);

    ShortcutDialogCtx *ctx = g_new0(ShortcutDialogCtx, 1);
    ctx->dialog = dlg;
    ctx->sections = g_ptr_array_new_with_free_func(shortcut_filter_section_free);
    ctx->all_rows = g_ptr_array_new_with_free_func(shortcut_filter_row_free);
    g_object_set_data_full(G_OBJECT(dlg), "kajo-shortcuts-ctx", ctx, shortcut_dialog_ctx_free);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

    /* Header bar */
    GtkWidget *handle = gtk_window_handle_new();
    GtkWidget *hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(hdr, "kajo-header-bar");

    GtkWidget *badge = gtk_label_new("F1");
    gtk_widget_add_css_class(badge, "kajo-badge");
    gtk_widget_add_css_class(badge, "accent");
    gtk_widget_set_valign(badge, GTK_ALIGN_CENTER);

    GtkWidget *t_lbl = gtk_label_new(win_title);
    gtk_widget_add_css_class(t_lbl, "kajo-header-title");
    gtk_widget_set_hexpand(t_lbl, TRUE);
    gtk_widget_set_halign(t_lbl, GTK_ALIGN_START);
    gtk_widget_set_valign(t_lbl, GTK_ALIGN_CENTER);
    gtk_label_set_ellipsize(GTK_LABEL(t_lbl), PANGO_ELLIPSIZE_END);

    GtkWidget *btn_close = kajo_chrome_close_button_new(GTK_WINDOW(dlg));

    gtk_box_append(GTK_BOX(hdr), badge);
    gtk_box_append(GTK_BOX(hdr), t_lbl);
    gtk_box_append(GTK_BOX(hdr), btn_close);
    gtk_window_handle_set_child(GTK_WINDOW_HANDLE(handle), hdr);
    gtk_box_append(GTK_BOX(vbox), handle);

    /* Filter strip */
    GtkWidget *search_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(search_bar, "kajo-find-bar");
    ctx->search_entry = gtk_search_entry_new();
    gtk_widget_add_css_class(ctx->search_entry, "kajo-search-entry");
    gtk_widget_set_hexpand(ctx->search_entry, TRUE);
    gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(ctx->search_entry), "Filter shortcuts…");
    g_signal_connect(ctx->search_entry, "search-changed", G_CALLBACK(on_shortcut_filter_changed), ctx);
    gtk_box_append(GTK_BOX(search_bar), ctx->search_entry);
    gtk_box_append(GTK_BOX(vbox), search_bar);

    /* Scrolled grouped list */
    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(scroll, TRUE);

    GtkWidget *list_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_margin_top(list_box, 10);
    gtk_widget_set_margin_bottom(list_box, 12);
    gtk_widget_set_margin_start(list_box, 12);
    gtk_widget_set_margin_end(list_box, 12);

    const char *cur_section = NULL;
    ShortcutFilterSection *cur_sec_obj = NULL;

    for (gsize i = 0; i < n_entries; i++) {
        const KajoShortcutEntry *e = &entries[i];
        const char *sec_name = (e->section && e->section[0]) ? e->section : "GENERAL";
        if (!cur_sec_obj || g_strcmp0(cur_section, sec_name) != 0) {
            cur_section = sec_name;
            GtkWidget *sec_lbl = gtk_label_new(sec_name);
            gtk_widget_add_css_class(sec_lbl, "kajo-shortcuts-section");
            gtk_widget_set_halign(sec_lbl, GTK_ALIGN_START);
            gtk_box_append(GTK_BOX(list_box), sec_lbl);

            cur_sec_obj = g_new0(ShortcutFilterSection, 1);
            cur_sec_obj->header_widget = sec_lbl;
            cur_sec_obj->rows = g_ptr_array_new();
            g_ptr_array_add(ctx->sections, cur_sec_obj);
        }

        GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
        gtk_widget_add_css_class(row, "kajo-shortcut-row");
        gtk_widget_set_valign(row, GTK_ALIGN_CENTER);

        GtkWidget *desc_lbl = gtk_label_new(e->description ? e->description : "");
        gtk_widget_add_css_class(desc_lbl, "kajo-shortcut-desc");
        gtk_widget_set_hexpand(desc_lbl, TRUE);
        gtk_widget_set_halign(desc_lbl, GTK_ALIGN_START);
        gtk_widget_set_valign(desc_lbl, GTK_ALIGN_CENTER);
        gtk_label_set_ellipsize(GTK_LABEL(desc_lbl), PANGO_ELLIPSIZE_END);

        GtkWidget *key_lbl = gtk_label_new(e->keys ? e->keys : "");
        gtk_widget_add_css_class(key_lbl, "kajo-badge");
        gtk_widget_set_halign(key_lbl, GTK_ALIGN_END);
        gtk_widget_set_valign(key_lbl, GTK_ALIGN_CENTER);

        gtk_box_append(GTK_BOX(row), desc_lbl);
        gtk_box_append(GTK_BOX(row), key_lbl);
        gtk_box_append(GTK_BOX(list_box), row);

        g_autofree char *raw_blob = g_strdup_printf("%s %s %s",
            sec_name,
            e->keys ? e->keys : "",
            e->description ? e->description : "");
        ShortcutFilterRow *fr = g_new0(ShortcutFilterRow, 1);
        fr->row_widget = row;
        fr->search_blob = g_utf8_strdown(raw_blob, -1);
        g_ptr_array_add(ctx->all_rows, fr);
        g_ptr_array_add(cur_sec_obj->rows, fr);
    }

    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), list_box);
    gtk_box_append(GTK_BOX(vbox), scroll);

    /* Footer */
    GtkWidget *foot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(foot, "kajo-status-bar");
    GtkWidget *hint = gtk_label_new("ESC / F1 TO CLOSE  ·  TYPE TO FILTER");
    gtk_widget_set_hexpand(hint, TRUE);
    gtk_widget_set_halign(hint, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(foot), hint);
    gtk_box_append(GTK_BOX(vbox), foot);

    gtk_window_set_child(GTK_WINDOW(dlg), vbox);

    GtkEventController *kc = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(kc, GTK_PHASE_CAPTURE);
    g_signal_connect(kc, "key-pressed", G_CALLBACK(on_shortcut_dialog_key), ctx);
    gtk_widget_add_controller(dlg, kc);

    gtk_window_present(GTK_WINDOW(dlg));
    gtk_widget_grab_focus(ctx->search_entry);
}
