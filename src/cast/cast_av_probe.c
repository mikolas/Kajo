#include "kajo_cast_av.h"
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/dict.h>
#include <libavutil/pixdesc.h>
#include <string.h>

static gboolean
is_direct_audio_codec(enum AVCodecID id)
{
    switch (id) {
    case AV_CODEC_ID_AAC:
    case AV_CODEC_ID_MP3:
    case AV_CODEC_ID_OPUS:
    case AV_CODEC_ID_FLAC:
    case AV_CODEC_ID_VORBIS:
    case AV_CODEC_ID_PCM_S16LE:
    case AV_CODEC_ID_PCM_S24LE:
        return TRUE;
    default:
        return FALSE;
    }
}

static gboolean
is_direct_text_sub_codec(enum AVCodecID id)
{
    switch (id) {
    case AV_CODEC_ID_SUBRIP:
    case AV_CODEC_ID_SRT:
    case AV_CODEC_ID_ASS:
    case AV_CODEC_ID_SSA:
    case AV_CODEC_ID_MOV_TEXT:
    case AV_CODEC_ID_WEBVTT:
    case AV_CODEC_ID_TEXT:
        return TRUE;
    default:
        return FALSE;
    }
}

static gboolean
is_direct_container(const char *fmt_names,
                    const char *path,
                    gboolean has_video,
                    const KajoCastProfileCaps *caps,
                    char **out_mime,
                    gboolean *out_is_mkv)
{
    if (out_is_mkv)
        *out_is_mkv = FALSE;

    g_autofree char *lower = path ? g_ascii_strdown(path, -1) : g_strdup("");
    if (g_str_has_suffix(lower, ".png"))  { *out_mime = g_strdup("image/png");  return TRUE; }
    if (g_str_has_suffix(lower, ".jpg") || g_str_has_suffix(lower, ".jpeg")) {
        *out_mime = g_strdup("image/jpeg"); return TRUE;
    }
    if (g_str_has_suffix(lower, ".webp")) { *out_mime = g_strdup("image/webp"); return TRUE; }
    if (g_str_has_suffix(lower, ".gif"))  { *out_mime = g_strdup("image/gif");  return TRUE; }

    if (!fmt_names) {
        *out_mime = g_strdup(has_video ? "video/mp4" : "audio/mpeg");
        return FALSE;
    }

    if (strstr(fmt_names, "matroska") || strstr(fmt_names, "webm")) {
        if (g_str_has_suffix(lower, ".webm")) {
            *out_mime = g_strdup(has_video ? "video/webm" : "audio/webm");
            return TRUE;
        }
        if (out_is_mkv)
            *out_is_mkv = TRUE;
        *out_mime = g_strdup(has_video ? "video/x-matroska" : "audio/x-matroska");
        return caps ? caps->allow_mkv_direct : TRUE;
    }
    if (strstr(fmt_names, "mov") || strstr(fmt_names, "mp4") || strstr(fmt_names, "m4a")) {
        *out_mime = g_strdup(has_video ? "video/mp4" : "audio/mp4");
        return TRUE;
    }
    if (strcmp(fmt_names, "mp3") == 0) {
        *out_mime = g_strdup("audio/mpeg");
        return TRUE;
    }
    if (strcmp(fmt_names, "flac") == 0) {
        *out_mime = g_strdup("audio/flac");
        return TRUE;
    }
    if (strstr(fmt_names, "ogg")) {
        *out_mime = g_strdup(has_video ? "video/ogg" : "audio/ogg");
        return TRUE;
    }
    if (strcmp(fmt_names, "wav") == 0) {
        *out_mime = g_strdup("audio/wav");
        return TRUE;
    }

    *out_mime = g_strdup(has_video ? "video/mp4" : "audio/mp4");
    return FALSE;
}

static gboolean
is_image_path(const char *path)
{
    if (!path)
        return FALSE;
    g_autofree char *lower = g_ascii_strdown(path, -1);
    return g_str_has_suffix(lower, ".png") || g_str_has_suffix(lower, ".jpg") ||
           g_str_has_suffix(lower, ".jpeg") || g_str_has_suffix(lower, ".webp") ||
           g_str_has_suffix(lower, ".gif");
}

static const char *
dict_get(const AVDictionary *dict, const char *key)
{
    if (!dict)
        return NULL;
    const AVDictionaryEntry *e = av_dict_get(dict, key, NULL, 0);
    return (e && e->value && e->value[0]) ? e->value : NULL;
}

static char *
format_track_label(const char *title, const char *lang, const char *codec, int idx, int channels)
{
    g_autoptr(GString) s = g_string_new(NULL);
    if (title)
        g_string_append(s, title);
    else if (lang) {
        g_autofree char *up = g_ascii_strup(lang, -1);
        g_string_append(s, up);
    } else {
        g_string_append_printf(s, "Track %d", idx);
    }

    if (codec) {
        g_autofree char *up = g_ascii_strup(codec, -1);
        g_string_append_printf(s, " (%s", up);
        if (channels > 0)
            g_string_append_printf(s, ", %dch", channels);
        g_string_append_c(s, ')');
    }
    return g_string_free(g_steal_pointer(&s), FALSE);
}

static gboolean
evaluate_video_stream(const AVCodecParameters *cp,
                      const KajoCastProfileCaps *caps,
                      KajoCastMediaInfo *info,
                      char **out_reason)
{
    int bit_depth = 8;
    gboolean is_420 = TRUE;

    const AVPixFmtDescriptor *desc = av_pix_fmt_desc_get((enum AVPixelFormat)cp->format);
    if (desc) {
        if (desc->nb_components > 0 && desc->comp[0].depth > 0)
            bit_depth = desc->comp[0].depth;
        if (desc->nb_components >= 3 && !(desc->flags & AV_PIX_FMT_FLAG_RGB))
            is_420 = (desc->log2_chroma_w == 1 && desc->log2_chroma_h == 1);
    }

    if (cp->codec_id == AV_CODEC_ID_H264) {
        if (cp->profile == AV_PROFILE_H264_HIGH_10 ||
            cp->profile == AV_PROFILE_H264_HIGH_10_INTRA) {
            if (bit_depth < 10)
                bit_depth = 10;
        } else if (cp->profile == AV_PROFILE_H264_HIGH_422 ||
                   cp->profile == AV_PROFILE_H264_HIGH_422_INTRA ||
                   cp->profile == AV_PROFILE_H264_HIGH_444 ||
                   cp->profile == AV_PROFILE_H264_HIGH_444_PREDICTIVE ||
                   cp->profile == AV_PROFILE_H264_HIGH_444_INTRA) {
            is_420 = FALSE;
        }
    }

    gboolean is_hdr = (cp->color_trc == AVCOL_TRC_SMPTE2084 ||
                       cp->color_trc == AVCOL_TRC_ARIB_STD_B67 ||
                       cp->color_primaries == AVCOL_PRI_BT2020);

    info->video_bit_depth = bit_depth;
    info->video_level = cp->level;
    info->is_hdr = is_hdr;

    if (!caps->allow_video)
        return FALSE;

    switch (cp->codec_id) {
    case AV_CODEC_ID_H264:
        if (!caps->allow_h264) {
            *out_reason = g_strdup("H.264 disabled");
            return FALSE;
        }
        if (bit_depth > 8 && !caps->allow_10bit_h264) {
            *out_reason = g_strdup("10-bit H.264 -> 8-bit");
            return FALSE;
        }
        if (!is_420) {
            *out_reason = g_strdup("Non-4:2:0 H.264 -> 4:2:0");
            return FALSE;
        }
        if (cp->level > 0 && caps->max_h264_level > 0 && cp->level > caps->max_h264_level) {
            *out_reason = g_strdup_printf("H.264 L%.1f -> L%.1f",
                                          cp->level / 10.0, caps->transcode_h264_level / 10.0);
            return FALSE;
        }
        break;
    case AV_CODEC_ID_HEVC:
        if (!caps->allow_hevc) {
            *out_reason = g_strdup("HEVC -> H.264");
            return FALSE;
        }
        if (bit_depth > 8 && !caps->allow_10bit_hevc) {
            *out_reason = g_strdup("10-bit HEVC -> 8-bit H.264");
            return FALSE;
        }
        break;
    case AV_CODEC_ID_VP9:
        if (!caps->allow_vp9) {
            *out_reason = g_strdup("VP9 -> H.264");
            return FALSE;
        }
        break;
    case AV_CODEC_ID_AV1:
        if (!caps->allow_av1) {
            *out_reason = g_strdup("AV1 -> H.264");
            return FALSE;
        }
        break;
    case AV_CODEC_ID_VP8:
        if (!caps->allow_vp8) {
            *out_reason = g_strdup("VP8 -> H.264");
            return FALSE;
        }
        break;
    default: {
        const char *name = avcodec_get_name(cp->codec_id);
        g_autofree char *up = g_ascii_strup(name ? name : "VIDEO", -1);
        *out_reason = g_strdup_printf("%s -> H.264", up);
        return FALSE;
    }
    }

    if ((caps->max_width > 0 && cp->width > caps->max_width) ||
        (caps->max_height > 0 && cp->height > caps->max_height)) {
        *out_reason = g_strdup_printf("%dx%d -> %dp", cp->width, cp->height, caps->max_height);
        return FALSE;
    }

    if (is_hdr && !caps->allow_hdr) {
        *out_reason = g_strdup("HDR -> SDR");
        return FALSE;
    }

    return TRUE;
}

KajoCastMediaInfo *
kajo_cast_av_probe_file(const char *path,
                        const GPtrArray *ext_sub_files,
                        const KajoCastProfileCaps *caps,
                        GError **error)
{
    g_return_val_if_fail(path != NULL && *path != '\0', NULL);

    KajoCastProfileCaps default_caps =
        kajo_cast_profile_caps_for_tier(KAJO_CAST_PROFILE_MODERN_4K_HDR);
    const KajoCastProfileCaps *eff = caps ? caps : &default_caps;

    KajoCastMediaInfo *info = kajo_cast_media_info_new();

    if (is_image_path(path)) {
        info->mode = KAJO_CAST_DELIVERY_DIRECT;
        is_direct_container(NULL, path, FALSE, eff, &info->content_type, NULL);
        return info;
    }

    AVFormatContext *fmt = NULL;
    int rc = avformat_open_input(&fmt, path, NULL, NULL);
    if (rc < 0) {
        char errbuf[128] = {0};
        av_strerror(rc, errbuf, sizeof(errbuf));
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED,
                    "avformat_open_input failed: %s", errbuf);
        kajo_cast_media_info_free(info);
        return NULL;
    }

    if (avformat_find_stream_info(fmt, NULL) < 0) {
        avformat_close_input(&fmt);
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED,
                    "avformat_find_stream_info failed");
        kajo_cast_media_info_free(info);
        return NULL;
    }

    if (fmt->duration != AV_NOPTS_VALUE && fmt->duration > 0)
        info->duration_usec = (gint64)av_rescale_q(fmt->duration, AV_TIME_BASE_Q,
                                                   (AVRational){1, G_USEC_PER_SEC});

    gboolean video_ok = TRUE;
    gboolean audio_ok = TRUE;
    g_autofree char *video_reason = NULL;
    g_autofree char *audio_reason = NULL;
    int next_track_id = 1;
    int audio_count = 0;
    int sub_count = 0;

    for (unsigned int i = 0; i < fmt->nb_streams; i++) {
        AVStream *st = fmt->streams[i];
        AVCodecParameters *cp = st->codecpar;
        if (!cp)
            continue;

        /* Skip embedded album art / attached pictures */
        if (st->disposition & AV_DISPOSITION_ATTACHED_PIC)
            continue;

        const char *codec_name = avcodec_get_name(cp->codec_id);
        const char *lang = dict_get(st->metadata, "language");
        const char *title = dict_get(st->metadata, "title");

        if (cp->codec_type == AVMEDIA_TYPE_VIDEO && !info->has_video) {
            info->has_video = TRUE;
            info->video_width = cp->width;
            info->video_height = cp->height;
            info->video_codec = g_strdup(codec_name);
            video_ok = evaluate_video_stream(cp, eff, info, &video_reason);
        } else if (cp->codec_type == AVMEDIA_TYPE_AUDIO) {
            audio_count++;
            if (!info->has_audio) {
                info->has_audio = TRUE;
                info->audio_codec = g_strdup(codec_name);
                int ch = cp->ch_layout.nb_channels;
                gboolean codec_ok = is_direct_audio_codec(cp->codec_id);
                gboolean ch_ok = (eff->max_audio_channels <= 0 || ch <= eff->max_audio_channels);
                audio_ok = codec_ok && ch_ok;
                if (!codec_ok)
                    audio_reason = g_strdup("Audio -> AAC");
                else if (!ch_ok)
                    audio_reason = g_strdup_printf("%dch -> %dch AAC", ch, eff->max_audio_channels);
            }
            KajoCastTrack *t = kajo_cast_track_new();
            t->id = next_track_id++;
            t->stream_index = (int)i;
            t->is_sub = FALSE;
            t->is_default = (st->disposition & AV_DISPOSITION_DEFAULT) != 0;
            t->lang = g_strdup(lang);
            t->codec = g_strdup(codec_name);
            t->channels = cp->ch_layout.nb_channels;
            t->sample_rate = cp->sample_rate;
            t->label = format_track_label(title, lang, codec_name, audio_count, t->channels);
            g_ptr_array_add(info->tracks, t);
        } else if (cp->codec_type == AVMEDIA_TYPE_SUBTITLE &&
                   is_direct_text_sub_codec(cp->codec_id)) {
            sub_count++;
            KajoCastTrack *t = kajo_cast_track_new();
            t->id = next_track_id++;
            t->stream_index = (int)i;
            t->is_sub = TRUE;
            t->is_default = (st->disposition & AV_DISPOSITION_DEFAULT) != 0;
            t->lang = g_strdup(lang);
            t->codec = g_strdup(codec_name);
            t->label = format_track_label(title, lang, codec_name, sub_count, 0);
            g_ptr_array_add(info->tracks, t);
        }
    }

    if (ext_sub_files) {
        for (guint i = 0; i < ext_sub_files->len; i++) {
            const char *spath = g_ptr_array_index(ext_sub_files, i);
            if (!spath || !g_file_test(spath, G_FILE_TEST_IS_REGULAR))
                continue;
            g_autofree char *base = g_path_get_basename(spath);
            KajoCastTrack *t = kajo_cast_track_new();
            t->id = next_track_id++;
            t->stream_index = -1;
            t->is_sub = TRUE;
            t->external = TRUE;
            t->source_path = g_strdup(spath);
            t->label = g_strdup_printf("%s (EXT)", base);
            t->codec = g_strdup("vtt");
            g_ptr_array_add(info->tracks, t);
        }
    }

    const char *fmt_names = fmt->iformat ? fmt->iformat->name : NULL;
    gboolean is_mkv = FALSE;
    gboolean container_ok = is_direct_container(fmt_names, path, info->has_video, eff,
                                                &info->content_type, &is_mkv);

    if (eff->force_direct) {
        info->mode = KAJO_CAST_DELIVERY_DIRECT;
        info->reason = g_strdup("Force Direct");
    } else if (!eff->allow_video) {
        if (!info->has_video && info->has_audio && container_ok && audio_ok) {
            info->mode = KAJO_CAST_DELIVERY_DIRECT;
        } else if (info->has_audio) {
            info->mode = KAJO_CAST_DELIVERY_REMUX_AUDIO;
            g_free(info->content_type);
            info->content_type = g_strdup("audio/mp4");
            info->reason = g_strdup("Audio-only receiver");
        } else {
            info->mode = KAJO_CAST_DELIVERY_DIRECT;
        }
    } else if (container_ok && video_ok && audio_ok) {
        info->mode = KAJO_CAST_DELIVERY_DIRECT;
    } else if (info->has_video && video_ok) {
        info->mode = KAJO_CAST_DELIVERY_REMUX_AUDIO;
        if (!container_ok && is_mkv)
            info->reason = g_strdup("MKV -> MP4");
        else if (!container_ok)
            info->reason = g_strdup("Container -> MP4");
        else if (audio_reason)
            info->reason = g_steal_pointer(&audio_reason);
    } else if (!info->has_video && info->has_audio) {
        info->mode = KAJO_CAST_DELIVERY_REMUX_AUDIO;
        if (audio_reason)
            info->reason = g_steal_pointer(&audio_reason);
        else
            info->reason = g_strdup("Audio -> MP4");
    } else {
        info->mode = KAJO_CAST_DELIVERY_TRANSCODE;
        if (video_reason)
            info->reason = g_steal_pointer(&video_reason);
        else
            info->reason = g_strdup("Video -> H.264");
    }

    avformat_close_input(&fmt);
    return info;
}

static KajoCastMediaInfo *
provider_probe_file(const char *path,
                    const GPtrArray *ext_sub_files,
                    const KajoCastProfileCaps *caps,
                    GError **error,
                    gpointer user_data G_GNUC_UNUSED)
{
    return kajo_cast_av_probe_file(path, ext_sub_files, caps, error);
}

static GBytes *
provider_extract_sub(const char *media_path,
                     const KajoCastTrack *track,
                     GError **error,
                     gpointer user_data G_GNUC_UNUSED)
{
    return kajo_cast_av_extract_sub_vtt(media_path, track, error);
}

static KajoCastByteStream *
provider_start_stream(const char *path,
                      KajoCastDeliveryMode mode,
                      int audio_stream_index,
                      gint64 start_usec,
                      const KajoCastProfileCaps *caps,
                      GError **error,
                      gpointer user_data G_GNUC_UNUSED)
{
    return kajo_cast_av_start_remux(path, mode, audio_stream_index, start_usec, caps, error);
}

void
kajo_cast_av_attach(KajoCastSession *session)
{
    if (!session)
        return;

    KajoCastMediaProvider prov = {
        .probe_file = provider_probe_file,
        .extract_sub_vtt = provider_extract_sub,
        .start_stream = provider_start_stream,
        .user_data = NULL,
        .destroy = NULL,
    };
    kajo_cast_session_set_media_provider(session, &prov);
}
