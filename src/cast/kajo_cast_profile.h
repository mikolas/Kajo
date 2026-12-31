#ifndef KAJO_CAST_PROFILE_H
#define KAJO_CAST_PROFILE_H

#include "kajo_cast_discovery.h"

G_BEGIN_DECLS

typedef enum {
    KAJO_CAST_PROFILE_MODERN_4K_HDR = 0,
    KAJO_CAST_PROFILE_SMART_TV_STANDARD,
    KAJO_CAST_PROFILE_LEGACY_1080P,
    KAJO_CAST_PROFILE_AUDIO_ONLY,
} KajoCastProfileTier;

typedef enum {
    KAJO_CAST_OVERRIDE_AUTO = 0,
    KAJO_CAST_OVERRIDE_MAX_QUALITY,
    KAJO_CAST_OVERRIDE_H264_COMPAT,
    KAJO_CAST_OVERRIDE_FORCE_DIRECT,
} KajoCastProfileOverride;

typedef struct {
    KajoCastProfileTier tier;
    gboolean allow_video;
    gboolean allow_h264;
    gboolean allow_hevc;
    gboolean allow_vp9;
    gboolean allow_av1;
    gboolean allow_vp8;
    gboolean allow_10bit_h264;   /* Always FALSE: virtually no Cast hardware decodes Hi10P */
    gboolean allow_10bit_hevc;
    gboolean allow_hdr;
    gboolean allow_mkv_direct;
    gboolean force_direct;
    int max_h264_level;          /* H.264 level * 10 (e.g. 41 = L4.1, 42 = L4.2, 52 = L5.2) */
    int max_width;
    int max_height;
    int max_audio_channels;
    int transcode_h264_level;    /* Target encoder H.264 level * 10 (41 or 51) */
} KajoCastProfileCaps;

const char *kajo_cast_profile_tier_label(KajoCastProfileTier tier);
const char *kajo_cast_profile_override_label(KajoCastProfileOverride override);

KajoCastProfileTier kajo_cast_profile_detect(const KajoCastDevice *dev);
KajoCastProfileCaps kajo_cast_profile_caps_for_tier(KajoCastProfileTier tier);
KajoCastProfileCaps kajo_cast_profile_resolve(const KajoCastDevice *dev,
                                              KajoCastProfileOverride override);

/* Per-device override persistence ($XDG_CONFIG_HOME/kajo/cast_profiles.ini). */
KajoCastProfileOverride kajo_cast_profile_store_get(const char *device_id);
gboolean                kajo_cast_profile_store_set(const char *device_id,
                                                    KajoCastProfileOverride override);

G_END_DECLS

#endif /* KAJO_CAST_PROFILE_H */
