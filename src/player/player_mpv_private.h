#ifndef KAJO_PLAYER_MPV_PRIVATE_H
#define KAJO_PLAYER_MPV_PRIVATE_H

/* Internal test & inspection helpers for src/player/player_mpv.c. */

#include "player_mpv.h"

G_BEGIN_DECLS

#define KAJO_MPV_POS_THROTTLE_MS   250
#define KAJO_MPV_POS_THROTTLE_USEC (KAJO_MPV_POS_THROTTLE_MS * G_TIME_SPAN_MILLISECOND)

KajoMpvDirtyFlags kajo_player_mpv_classify_property(const char *prop_name);

KajoPlayerMpv    *kajo_player_mpv_new_for_test(KajoMpvStateChangedFunc state_cb,
                                               gpointer user_data);

void              kajo_player_mpv_test_commit_dirty(KajoPlayerMpv *self,
                                                    KajoMpvDirtyFlags dirty,
                                                    gint64 position_usec,
                                                    gint64 now_mono_usec);

gboolean          kajo_player_mpv_test_has_throttle_timer(const KajoPlayerMpv *self);

G_END_DECLS

#endif /* KAJO_PLAYER_MPV_PRIVATE_H */
