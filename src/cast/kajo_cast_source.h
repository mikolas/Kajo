#ifndef KAJO_CAST_SOURCE_H
#define KAJO_CAST_SOURCE_H

#include <gio/gio.h>
#include "kajo_cast_profile.h"

G_BEGIN_DECLS

typedef enum {
    KAJO_CAST_SOURCE_LOCAL_FILE = 0,
    KAJO_CAST_SOURCE_REMOTE_URL,
    KAJO_CAST_SOURCE_LIVE_STREAM,
} KajoCastSourceKind;

typedef enum {
    KAJO_CAST_DELIVERY_DIRECT = 0,
    KAJO_CAST_DELIVERY_REMUX_AUDIO,
    KAJO_CAST_DELIVERY_TRANSCODE,
    KAJO_CAST_DELIVERY_REMOTE,
    KAJO_CAST_DELIVERY_LIVE,
} KajoCastDeliveryMode;

const char *kajo_cast_delivery_mode_label(KajoCastDeliveryMode mode);

typedef struct {
    int id;               /* 1-based track ID sent to Cast receiver */
    int stream_index;     /* Container stream index (-1 for external files) */
    gboolean is_sub;      /* TRUE = subtitle/text track, FALSE = audio track */
    gboolean external;    /* TRUE = loaded from external file */
    gboolean is_default;
    char *label;
    char *lang;
    char *codec;
    char *source_path;    /* Local path for external sub files */
    int channels;
    int sample_rate;
    GBytes *vtt_bytes;    /* Converted WebVTT bytes in RAM (optional, cached) */
} KajoCastTrack;

KajoCastTrack *kajo_cast_track_new(void);
KajoCastTrack *kajo_cast_track_copy(const KajoCastTrack *src);
void           kajo_cast_track_free(KajoCastTrack *track);

/* Result of probing a media file (populated by kajo_cast_av or fallback). */
typedef struct {
    KajoCastDeliveryMode mode;
    char *content_type;
    char *video_codec;
    char *audio_codec;
    int video_width;
    int video_height;
    int video_bit_depth;
    int video_level;
    gboolean is_hdr;
    gint64 duration_usec;
    gboolean has_video;
    gboolean has_audio;
    char *reason;         /* Human-readable rationale for remux/transcode/override */
    GPtrArray *tracks;    /* ElementType: KajoCastTrack* */
} KajoCastMediaInfo;

KajoCastMediaInfo *kajo_cast_media_info_new(void);
void               kajo_cast_media_info_free(KajoCastMediaInfo *info);

/* Bounded, thread-safe chunk queue linking in-process producers (kajo_cast_av,
 * future kajo-mod PCM / screencopy) to the libsoup-3.0 HTTP server. */
typedef struct _KajoCastByteStream KajoCastByteStream;

typedef void (*KajoCastStreamWakeFunc)(gpointer user_data);

KajoCastByteStream *kajo_cast_byte_stream_new(gsize max_queue_bytes);
KajoCastByteStream *kajo_cast_byte_stream_ref(KajoCastByteStream *bs);
void                kajo_cast_byte_stream_unref(KajoCastByteStream *bs);

/* Called by consumer on its GMainContext to wake when bytes/EOF arrive. */
void kajo_cast_byte_stream_set_wake_cb(KajoCastByteStream *bs,
                                       GMainContext *ctx,
                                       KajoCastStreamWakeFunc cb,
                                       gpointer user_data,
                                       GDestroyNotify notify);

/* Producer API (thread-safe; blocks when queue is full until popped or cancelled). */
gboolean kajo_cast_byte_stream_push(KajoCastByteStream *bs, GBytes *chunk);
void     kajo_cast_byte_stream_finish(KajoCastByteStream *bs, const char *error_msg);
void     kajo_cast_byte_stream_cancel(KajoCastByteStream *bs);
gboolean kajo_cast_byte_stream_is_cancelled(KajoCastByteStream *bs);

/* Consumer API (non-blocking). Returns TRUE if a chunk was popped;
 * if returns FALSE, check *out_eof / *out_error. */
gboolean kajo_cast_byte_stream_try_pop(KajoCastByteStream *bs,
                                       GBytes **out_chunk,
                                       gboolean *out_eof,
                                       char **out_error);

/* High-level protocol-agnostic media source passed to KajoCastSession. */
typedef struct {
    KajoCastSourceKind kind;
    GFile *file;                  /* For LOCAL_FILE */
    char *remote_url;             /* For REMOTE_URL */
    KajoCastByteStream *live_bs;  /* For LIVE_STREAM */
    char *content_type;           /* Optional override */
    char *title;
    char *subtitle;
    GPtrArray *ext_sub_files;     /* ElementType: char* (local file paths) */
} KajoCastSource;

KajoCastSource *kajo_cast_source_new_local_file(GFile *file,
                                                const char *title,
                                                const char *subtitle);
KajoCastSource *kajo_cast_source_new_remote_url(const char *url,
                                                const char *content_type,
                                                const char *title,
                                                const char *subtitle);
KajoCastSource *kajo_cast_source_new_live_stream(KajoCastByteStream *stream,
                                                 const char *content_type,
                                                 const char *title,
                                                 const char *subtitle);
void            kajo_cast_source_add_ext_sub(KajoCastSource *src, const char *path);
KajoCastSource *kajo_cast_source_copy(const KajoCastSource *src);
void            kajo_cast_source_free(KajoCastSource *src);

/* Optional media processing provider registered by kajo_cast_av_attach().
 * Keeps kajo_cast_core 100% FFmpeg-free for consumers like kajo-web. */
typedef struct {
    KajoCastMediaInfo *(*probe_file)(const char *path,
                                     const GPtrArray *ext_sub_files,
                                     const KajoCastProfileCaps *caps,
                                     GError **error,
                                     gpointer user_data);
    GBytes *(*extract_sub_vtt)(const char *media_path,
                               const KajoCastTrack *track,
                               GError **error,
                               gpointer user_data);
    KajoCastByteStream *(*start_stream)(const char *path,
                                        KajoCastDeliveryMode mode,
                                        int audio_stream_index,
                                        gint64 start_usec,
                                        const KajoCastProfileCaps *caps,
                                        GError **error,
                                        gpointer user_data);
    gpointer user_data;
    GDestroyNotify destroy;
} KajoCastMediaProvider;

G_END_DECLS

#endif /* KAJO_CAST_SOURCE_H */
