#ifndef KAJO_MOD_WINDOW_H
#define KAJO_MOD_WINDOW_H

#include <gtk/gtk.h>
#include "mod_vis.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KAJO_TYPE_MOD_WINDOW (kajo_mod_window_get_type())
G_DECLARE_FINAL_TYPE(KajoModWindow, kajo_mod_window, KAJO, MOD_WINDOW, GtkApplicationWindow)

typedef enum {
    KAJO_MOD_OPEN_APPEND_PLAY = 0, /* Append to playlist and start playing first added track */
    KAJO_MOD_OPEN_REPLACE     = 1, /* Replace current playlist and start playing track 0 */
    KAJO_MOD_OPEN_ENQUEUE     = 2, /* Append to playlist; start playing only if idle */
} KajoModOpenMode;

KajoModWindow *kajo_mod_window_new(GtkApplication *app, int initial_width, int initial_height);
void           kajo_mod_window_set_simulated_column_width(KajoModWindow *self, int col_width);
void           kajo_mod_window_set_view_name(KajoModWindow *self, const char *view_name);
void           kajo_mod_window_open_paths(KajoModWindow *self, const char * const *paths, int n_paths);
void           kajo_mod_window_open_paths_mode(KajoModWindow      *self,
                                               const char * const *paths,
                                               int                 n_paths,
                                               KajoModOpenMode     mode);

#ifdef __cplusplus
}
#endif

#endif /* KAJO_MOD_WINDOW_H */
