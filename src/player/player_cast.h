#ifndef KAJO_PLAYER_CAST_H
#define KAJO_PLAYER_CAST_H

#include "player_window_private.h"
#include "../cast/kajo_cast_av.h"
#include "../cast/kajo_cast_ui.h"

G_BEGIN_DECLS

typedef struct _KajoPlayerCast KajoPlayerCast;

KajoPlayerCast *player_cast_new(KajoPlayerWindow *win);
void            player_cast_detach(KajoPlayerCast *pc);
void            player_cast_free(KajoPlayerCast *pc);

GtkWidget *player_cast_get_button(KajoPlayerCast *pc);
GtkWidget *player_cast_get_button_label(KajoPlayerCast *pc);
GtkWidget *player_cast_get_stage_widget(KajoPlayerCast *pc);
gboolean   player_cast_is_popover_open(KajoPlayerCast *pc);
void       player_cast_open_popover(KajoPlayerCast *pc);

/* Returns TRUE while connected/connecting/launching to a Cast receiver. */
gboolean player_cast_is_active(const KajoPlayerCast *pc);

/* Returns the underlying Cast state (may be NULL). */
const KajoCastState *player_cast_get_state(const KajoPlayerCast *pc);

/* Called by player_window when the active queue track changes. */
void player_cast_on_track_selected(KajoPlayerCast *pc, const KajoMediaTrack *track);

/* Transport & Track Routing (call only when player_cast_is_active() is TRUE) */
void     player_cast_set_playing(KajoPlayerCast *pc, gboolean playing);
void     player_cast_toggle_play_pause(KajoPlayerCast *pc);
void     player_cast_seek_absolute_usec(KajoPlayerCast *pc, gint64 target_usec);
void     player_cast_seek_relative_sec(KajoPlayerCast *pc, double delta_sec);
void     player_cast_set_volume(KajoPlayerCast *pc, double volume_0_to_1);
void     player_cast_set_muted(KajoPlayerCast *pc, gboolean muted);
void     player_cast_set_sid(KajoPlayerCast *pc, int sid);
void     player_cast_set_aid(KajoPlayerCast *pc, int aid);
gboolean player_cast_add_subtitle_file(KajoPlayerCast *pc, const char *path);

G_END_DECLS

#endif /* KAJO_PLAYER_CAST_H */
