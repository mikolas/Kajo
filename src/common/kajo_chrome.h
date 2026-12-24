#ifndef KAJO_COMMON_CHROME_H
#define KAJO_COMMON_CHROME_H

#include <gtk/gtk.h>

G_BEGIN_DECLS

/* 4-tier responsive column width model (docs/design_system.md §4.1.1) */
typedef enum {
    KAJO_COL_S  = 0, /* 460 - 639 px */
    KAJO_COL_M  = 1, /* 640 - 959 px */
    KAJO_COL_L  = 2, /* 960 - 1399 px */
    KAJO_COL_XL = 3, /* >= 1400 px */
} KajoColTier;

typedef enum {
    KAJO_FOOTPRINT_A = 0, /* Sidekick-capable down to S (460px) */
    KAJO_FOOTPRINT_B = 1, /* Browser / Multi-pane (optimal >= M) */
    KAJO_FOOTPRINT_C = 2, /* Studio / Workstation (optimal >= L) */
} KajoFootprintClass;

KajoColTier kajo_col_tier_for_width(int width);
KajoColTier kajo_col_tier_with_hysteresis(int width, KajoColTier prev, int margin_px);
const char *kajo_col_tier_css_class(KajoColTier tier);

/* Tracks user-desired pane visibility separately from temporary responsive auto-collapse,
 * so shrinking L -> S -> L restores auto-collapsed panes without overriding manual toggles. */
typedef struct {
    gboolean user_visible;
    gboolean auto_collapsed;
    gboolean initialized;
} KajoResponsivePaneState;

void     kajo_responsive_pane_init(KajoResponsivePaneState *st, gboolean initial_visible);
gboolean kajo_responsive_pane_sync(KajoResponsivePaneState *st, GtkWidget *pane, gboolean should_auto_collapse);
gboolean kajo_responsive_pane_toggle(KajoResponsivePaneState *st, GtkWidget *pane, gboolean in_auto_collapse_tier);

typedef struct _KajoResponsiveController KajoResponsiveController;
typedef void (*KajoResponsiveCallback)(KajoColTier tier, int width, gpointer user_data);

KajoResponsiveController *kajo_responsive_attach(GtkWindow              *window,
                                                 KajoFootprintClass      footprint,
                                                 KajoResponsiveCallback  cb,
                                                 gpointer                user_data);
void        kajo_responsive_detach(KajoResponsiveController *rc);
void        kajo_responsive_bind_float_button(KajoResponsiveController *rc, GtkWidget *btn_float);
void        kajo_responsive_bind_title_label(KajoResponsiveController *rc,
                                             GtkWidget                *title_lbl,
                                             const char               *full_title,
                                             const char               *m_title,
                                             const char               *s_title);
void        kajo_responsive_set_simulated_width(KajoResponsiveController *rc, int col_width);
void        kajo_responsive_sync(KajoResponsiveController *rc);
KajoColTier kajo_responsive_get_tier(const KajoResponsiveController *rc);
int         kajo_responsive_get_width(const KajoResponsiveController *rc);

/* Canonical Window & Chrome Helpers */
void       kajo_chrome_window_init(GtkWindow *win, const char *app_css_class);
GtkWidget *kajo_chrome_float_button_new(void);
GtkWidget *kajo_chrome_close_button_new(GtkWindow *win);
GtkWidget *kajo_chrome_overflow_button_new(GtkWidget **out_menu_box);
GtkWidget *kajo_chrome_overflow_add_item(GtkWidget  *menu_box,
                                         GtkPopover *popover,
                                         const char *label,
                                         const char *shortcut,
                                         GCallback   clicked_cb,
                                         gpointer    user_data);

gboolean   kajo_chrome_is_text_input_focused(GtkWindow *win);
gboolean   kajo_chrome_open_settings(const char *page);

typedef struct {
    const char *section;
    const char *keys;
    const char *description;
} KajoShortcutEntry;

void kajo_chrome_show_shortcuts_dialog(GtkWindow               *parent,
                                       const char              *app_title,
                                       const KajoShortcutEntry *entries,
                                       gsize                    n_entries);

G_END_DECLS

#endif /* KAJO_COMMON_CHROME_H */
