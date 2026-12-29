#ifndef KAJO_CAST_SESSION_H
#define KAJO_CAST_SESSION_H

#include "kajo_cast_discovery.h"
#include "kajo_cast_profile.h"
#include "kajo_cast_source.h"

G_BEGIN_DECLS

typedef enum {
    KAJO_CAST_CONN_IDLE = 0,
    KAJO_CAST_CONN_CONNECTING,
    KAJO_CAST_CONN_LAUNCHING,
    KAJO_CAST_CONN_READY,
    KAJO_CAST_CONN_ERROR,
} KajoCastConnState;

typedef enum {
    KAJO_CAST_PLAYER_IDLE = 0,
    KAJO_CAST_PLAYER_LOADING,
    KAJO_CAST_PLAYER_BUFFERING,
    KAJO_CAST_PLAYER_PLAYING,
    KAJO_CAST_PLAYER_PAUSED,
} KajoCastPlayerState;

typedef enum {
    KAJO_CAST_DIRTY_NONE       = 0,
    KAJO_CAST_DIRTY_CONNECTION = 1u << 0,
    KAJO_CAST_DIRTY_PLAYBACK   = 1u << 1,
    KAJO_CAST_DIRTY_POSITION   = 1u << 2,
    KAJO_CAST_DIRTY_VOLUME     = 1u << 3,
    KAJO_CAST_DIRTY_TRACKS     = 1u << 4,
    KAJO_CAST_DIRTY_EOF        = 1u << 5,
    KAJO_CAST_DIRTY_ERROR      = 1u << 6,
    KAJO_CAST_DIRTY_NOTICE     = 1u << 7,
    KAJO_CAST_DIRTY_ALL        = (1u << 8) - 1u,
} KajoCastDirtyFlags;

typedef struct {
    KajoCastConnState conn_state;
    KajoCastPlayerState player_state;
    KajoCastDeliveryMode delivery_mode;
    KajoCastProfileTier profile_tier;
    KajoCastProfileOverride profile_override;

    const char *device_name;
    const char *device_host;
    const char *media_title;
    const char *content_type;
    const char *delivery_reason;
    const char *status_notice;

    gint64 position_usec;
    gint64 duration_usec;
    double volume;
    gboolean muted;

    int active_sub_id;    /* 0 = off */
    int active_audio_id;  /* 0 = default */
    const GPtrArray *tracks; /* ElementType: KajoCastTrack* */

    const char *idle_reason;
    const char *error_message;
} KajoCastState;

typedef void (*KajoCastStateChangedFunc)(const KajoCastState *state,
                                         KajoCastDirtyFlags dirty,
                                         gpointer user_data);

typedef struct _KajoCastSession KajoCastSession;

KajoCastSession *kajo_cast_session_new(KajoCastStateChangedFunc cb, gpointer user_data);
void             kajo_cast_session_detach(KajoCastSession *self);
void             kajo_cast_session_free(KajoCastSession *self);

/* Register an optional media processing provider (e.g. kajo_cast_av_attach()). */
void kajo_cast_session_set_media_provider(KajoCastSession *self,
                                          const KajoCastMediaProvider *provider);

/* Connect to a discovered device. Any queued load() starts once CC1AD845 is ready. */
void     kajo_cast_session_connect(KajoCastSession *self, const KajoCastDevice *device);
void     kajo_cast_session_disconnect(KajoCastSession *self, gboolean stop_remote);
gboolean kajo_cast_session_is_active(const KajoCastSession *self);

/* Load a KajoCastSource (copied internally) starting at start_pos_usec. */
gboolean kajo_cast_session_load(KajoCastSession *self,
                                const KajoCastSource *source,
                                gint64 start_pos_usec);

/* Transport Controls */
void kajo_cast_session_set_playing(KajoCastSession *self, gboolean playing);
void kajo_cast_session_seek_usec(KajoCastSession *self, gint64 target_usec);
void kajo_cast_session_stop_media(KajoCastSession *self);

/* Volume & Mute */
void kajo_cast_session_set_volume(KajoCastSession *self, double volume_0_to_1);
void kajo_cast_session_set_muted(KajoCastSession *self, gboolean muted);

/* Subtitle & Audio Track Selection */
void     kajo_cast_session_set_sub_track(KajoCastSession *self, int track_id);
gboolean kajo_cast_session_add_external_sub(KajoCastSession *self, const char *path);
void     kajo_cast_session_set_audio_track(KajoCastSession *self, int track_id);

/* Profile Override (persisted per receiver id; reloads active media cleanly). */
void kajo_cast_session_set_profile_override(KajoCastSession *self,
                                            KajoCastProfileOverride override);

const KajoCastState *kajo_cast_session_get_state(const KajoCastSession *self);
gint64               kajo_cast_session_get_position_usec(const KajoCastSession *self);

/* Test helpers */
void kajo_cast_session_set_test_bind_loopback(KajoCastSession *self, gboolean enabled);
void kajo_cast_session_set_test_blackscreen_timeout_ms(KajoCastSession *self, guint ms);

G_END_DECLS

#endif /* KAJO_CAST_SESSION_H */
