#include "kajo_cast_profile.h"
#include <string.h>

#define PROFILE_STORE_GROUP "devices"

const char *
kajo_cast_profile_tier_label(KajoCastProfileTier tier)
{
    switch (tier) {
    case KAJO_CAST_PROFILE_MODERN_4K_HDR:     return "4K HDR";
    case KAJO_CAST_PROFILE_SMART_TV_STANDARD: return "SMART TV";
    case KAJO_CAST_PROFILE_LEGACY_1080P:      return "1080P LEGACY";
    case KAJO_CAST_PROFILE_AUDIO_ONLY:        return "AUDIO ONLY";
    }
    return "SMART TV";
}

const char *
kajo_cast_profile_override_label(KajoCastProfileOverride override)
{
    switch (override) {
    case KAJO_CAST_OVERRIDE_AUTO:         return "AUTO";
    case KAJO_CAST_OVERRIDE_MAX_QUALITY:  return "MAX QUALITY";
    case KAJO_CAST_OVERRIDE_H264_COMPAT:  return "H.264 COMPAT";
    case KAJO_CAST_OVERRIDE_FORCE_DIRECT: return "FORCE DIRECT";
    }
    return "AUTO";
}

KajoCastProfileTier
kajo_cast_profile_detect(const KajoCastDevice *dev)
{
    if (!dev)
        return KAJO_CAST_PROFILE_SMART_TV_STANDARD;
    if (!dev->has_video)
        return KAJO_CAST_PROFILE_AUDIO_ONLY;

    const char *raw = (dev->model && dev->model[0]) ? dev->model : dev->friendly_name;
    if (!raw || !raw[0])
        return KAJO_CAST_PROFILE_SMART_TV_STANDARD;

    g_autofree char *lower = g_ascii_strdown(raw, -1);

    if (strstr(lower, "google tv streamer") ||
        strstr(lower, "kirkwood") ||
        strstr(lower, "chromecast ultra") ||
        strstr(lower, "chromecast with google tv") ||
        strstr(lower, "chromecast hd") ||
        strstr(lower, "sabrina") ||
        strstr(lower, "shield")) {
        return KAJO_CAST_PROFILE_MODERN_4K_HDR;
    }

    if (strcmp(lower, "chromecast") == 0 ||
        strstr(lower, "eureka") ||
        strstr(lower, "nest hub") ||
        strstr(lower, "home hub")) {
        return KAJO_CAST_PROFILE_LEGACY_1080P;
    }

    return KAJO_CAST_PROFILE_SMART_TV_STANDARD;
}

KajoCastProfileCaps
kajo_cast_profile_caps_for_tier(KajoCastProfileTier tier)
{
    KajoCastProfileCaps c = { 0 };
    c.tier = tier;
    c.allow_10bit_h264 = FALSE;

    switch (tier) {
    case KAJO_CAST_PROFILE_MODERN_4K_HDR:
        c.allow_video = TRUE;
        c.allow_h264 = TRUE;
        c.allow_hevc = TRUE;
        c.allow_vp9 = TRUE;
        c.allow_av1 = TRUE;
        c.allow_vp8 = TRUE;
        c.allow_10bit_hevc = TRUE;
        c.allow_hdr = TRUE;
        c.allow_mkv_direct = TRUE;
        c.max_h264_level = 52;
        c.max_width = 3840;
        c.max_height = 2160;
        c.max_audio_channels = 6;
        c.transcode_h264_level = 51;
        break;
    case KAJO_CAST_PROFILE_SMART_TV_STANDARD:
        c.allow_video = TRUE;
        c.allow_h264 = TRUE;
        c.allow_hevc = FALSE;
        c.allow_vp9 = FALSE;
        c.allow_av1 = FALSE;
        c.allow_vp8 = TRUE;
        c.allow_10bit_hevc = FALSE;
        c.allow_hdr = FALSE;
        c.allow_mkv_direct = FALSE;
        c.max_h264_level = 42;
        c.max_width = 1920;
        c.max_height = 1080;
        c.max_audio_channels = 2;
        c.transcode_h264_level = 41;
        break;
    case KAJO_CAST_PROFILE_LEGACY_1080P:
        c.allow_video = TRUE;
        c.allow_h264 = TRUE;
        c.allow_hevc = FALSE;
        c.allow_vp9 = FALSE;
        c.allow_av1 = FALSE;
        c.allow_vp8 = TRUE;
        c.allow_10bit_hevc = FALSE;
        c.allow_hdr = FALSE;
        c.allow_mkv_direct = FALSE;
        c.max_h264_level = 41;
        c.max_width = 1920;
        c.max_height = 1080;
        c.max_audio_channels = 2;
        c.transcode_h264_level = 41;
        break;
    case KAJO_CAST_PROFILE_AUDIO_ONLY:
        c.allow_video = FALSE;
        c.max_audio_channels = 2;
        c.transcode_h264_level = 41;
        break;
    }

    return c;
}

KajoCastProfileCaps
kajo_cast_profile_resolve(const KajoCastDevice *dev,
                          KajoCastProfileOverride override)
{
    KajoCastProfileTier detected = kajo_cast_profile_detect(dev);

    if (dev && !dev->has_video) {
        KajoCastProfileCaps c = kajo_cast_profile_caps_for_tier(KAJO_CAST_PROFILE_AUDIO_ONLY);
        if (override == KAJO_CAST_OVERRIDE_FORCE_DIRECT)
            c.force_direct = TRUE;
        return c;
    }

    switch (override) {
    case KAJO_CAST_OVERRIDE_MAX_QUALITY:
        return kajo_cast_profile_caps_for_tier(KAJO_CAST_PROFILE_MODERN_4K_HDR);
    case KAJO_CAST_OVERRIDE_H264_COMPAT:
        return kajo_cast_profile_caps_for_tier(KAJO_CAST_PROFILE_LEGACY_1080P);
    case KAJO_CAST_OVERRIDE_FORCE_DIRECT: {
        KajoCastProfileCaps c = kajo_cast_profile_caps_for_tier(detected);
        c.force_direct = TRUE;
        return c;
    }
    case KAJO_CAST_OVERRIDE_AUTO:
    default:
        return kajo_cast_profile_caps_for_tier(detected);
    }
}

static char *
profile_store_path(void)
{
    return g_build_filename(g_get_user_config_dir(), "kajo", "cast_profiles.ini", NULL);
}

static const char *
override_to_key(KajoCastProfileOverride override)
{
    switch (override) {
    case KAJO_CAST_OVERRIDE_MAX_QUALITY:  return "max_quality";
    case KAJO_CAST_OVERRIDE_H264_COMPAT:  return "h264_compat";
    case KAJO_CAST_OVERRIDE_FORCE_DIRECT: return "force_direct";
    case KAJO_CAST_OVERRIDE_AUTO:
    default:
        return NULL;
    }
}

static KajoCastProfileOverride
key_to_override(const char *val)
{
    if (!val)
        return KAJO_CAST_OVERRIDE_AUTO;
    if (g_strcmp0(val, "max_quality") == 0)
        return KAJO_CAST_OVERRIDE_MAX_QUALITY;
    if (g_strcmp0(val, "h264_compat") == 0)
        return KAJO_CAST_OVERRIDE_H264_COMPAT;
    if (g_strcmp0(val, "force_direct") == 0)
        return KAJO_CAST_OVERRIDE_FORCE_DIRECT;
    return KAJO_CAST_OVERRIDE_AUTO;
}

KajoCastProfileOverride
kajo_cast_profile_store_get(const char *device_id)
{
    if (!device_id || !device_id[0])
        return KAJO_CAST_OVERRIDE_AUTO;

    g_autofree char *path = profile_store_path();
    g_autoptr(GKeyFile) kf = g_key_file_new();
    if (!g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL))
        return KAJO_CAST_OVERRIDE_AUTO;

    g_autofree char *val = g_key_file_get_string(kf, PROFILE_STORE_GROUP, device_id, NULL);
    return key_to_override(val);
}

gboolean
kajo_cast_profile_store_set(const char *device_id,
                            KajoCastProfileOverride override)
{
    if (!device_id || !device_id[0])
        return FALSE;

    g_autofree char *path = profile_store_path();
    g_autofree char *dir = g_path_get_dirname(path);
    if (g_mkdir_with_parents(dir, 0755) != 0)
        return FALSE;

    g_autoptr(GKeyFile) kf = g_key_file_new();
    g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL);

    const char *key_val = override_to_key(override);
    if (key_val) {
        g_key_file_set_string(kf, PROFILE_STORE_GROUP, device_id, key_val);
    } else {
        g_key_file_remove_key(kf, PROFILE_STORE_GROUP, device_id, NULL);
    }

    return g_key_file_save_to_file(kf, path, NULL);
}
