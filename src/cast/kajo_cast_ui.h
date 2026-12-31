#ifndef KAJO_CAST_UI_H
#define KAJO_CAST_UI_H

#include <gtk/gtk.h>
#include "kajo_cast_discovery.h"
#include "kajo_cast_session.h"

G_BEGIN_DECLS

typedef struct _KajoCastUi KajoCastUi;

typedef struct {
    void (*on_device_selected)(const KajoCastDevice *device, gpointer user_data);
    void (*on_disconnect)(gpointer user_data);
    void (*on_volume_changed)(double volume_0_to_1, gpointer user_data);
    void (*on_profile_changed)(KajoCastProfileOverride override, gpointer user_data);
} KajoCastUiCallbacks;

/* Creates a reusable Aero + Metro Cast header button + map-gated mDNS device popover.
 * mDNS discovery runs ONLY while the popover is open (0% background activity). */
KajoCastUi *kajo_cast_ui_new(const KajoCastUiCallbacks *cbs, gpointer user_data);

/* Call in owner GObject dispose() while widgets are still alive. */
void kajo_cast_ui_detach(KajoCastUi *ui);

/* Call in owner GObject finalize(). */
void kajo_cast_ui_free(KajoCastUi *ui);

GtkWidget  *kajo_cast_ui_get_button(KajoCastUi *ui);
GtkWidget  *kajo_cast_ui_get_button_label(KajoCastUi *ui);
GtkPopover *kajo_cast_ui_get_popover(KajoCastUi *ui);
gboolean    kajo_cast_ui_is_popover_open(KajoCastUi *ui);
void        kajo_cast_ui_open_popover(KajoCastUi *ui);

/* Sync button active state, connected target header, and remote volume slider. */
void kajo_cast_ui_update_state(KajoCastUi *ui, const KajoCastState *state);

/* Reusable "CASTING TO: <DEVICE>" centered stage overlay card. */
typedef struct {
    GtkWidget *root;
    GtkWidget *device_lbl;
    GtkWidget *title_lbl;
    GtkWidget *mode_badge;
    GtkWidget *status_lbl;
    GtkWidget *stop_btn;
} KajoCastStageCard;

KajoCastStageCard *kajo_cast_stage_card_new(GCallback on_stop_clicked, gpointer user_data);
void               kajo_cast_stage_card_update(KajoCastStageCard *card,
                                               const KajoCastState *state,
                                               const char *fallback_title);
void               kajo_cast_stage_card_free(KajoCastStageCard *card);

G_END_DECLS

#endif /* KAJO_CAST_UI_H */
