#ifndef KAJO_CAST_AV_H
#define KAJO_CAST_AV_H

#include "kajo_cast_session.h"

G_BEGIN_DECLS

/* Attach the 100% in-process libavformat/libavcodec/libswresample media
 * provider to a KajoCastSession. Zero subprocesses, zero temp files. */
void kajo_cast_av_attach(KajoCastSession *session);

/* Direct helpers exposed for unit testing. */
KajoCastMediaInfo *kajo_cast_av_probe_file(const char *path,
                                           const GPtrArray *ext_sub_files,
                                           const KajoCastProfileCaps *caps,
                                           GError **error);

GBytes *kajo_cast_av_text_to_vtt(const char *text, const char *ext_hint);
GBytes *kajo_cast_av_extract_sub_vtt(const char *media_path,
                                     const KajoCastTrack *track,
                                     GError **error);

KajoCastByteStream *kajo_cast_av_start_remux(const char *path,
                                             KajoCastDeliveryMode mode,
                                             int audio_stream_index,
                                             gint64 start_usec,
                                             const KajoCastProfileCaps *caps,
                                             GError **error);

G_END_DECLS

#endif /* KAJO_CAST_AV_H */
