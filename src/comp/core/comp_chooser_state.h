#ifndef KAJO_COMP_CHOOSER_STATE_H
#define KAJO_COMP_CHOOSER_STATE_H

#include "comp_layout.h"

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define COMP_CHOOSER_STATE_MAX 64
#define COMP_CHOOSER_APP_MAX   128

typedef struct CompChooserGeomEntry {
    char   app_id[COMP_CHOOSER_APP_MAX];
    double x;
    double y;
    double w;
    double h;
} CompChooserGeomEntry;

typedef struct CompChooserState {
    CompChooserGeomEntry entries[COMP_CHOOSER_STATE_MAX];
    size_t               count;
    char                *path;
} CompChooserState;

void comp_chooser_state_init  (CompChooserState *st, const char *path);
void comp_chooser_state_finish(CompChooserState *st);
bool comp_chooser_state_load  (CompChooserState *st);
bool comp_chooser_state_save  (const CompChooserState *st);
bool comp_chooser_state_get   (const CompChooserState *st, const char *app_id, CompRect *out_rect);
void comp_chooser_state_set   (CompChooserState *st, const char *app_id, CompRect rect);

#ifdef __cplusplus
}
#endif

#endif /* KAJO_COMP_CHOOSER_STATE_H */
