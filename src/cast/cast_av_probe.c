#include "kajo_cast_av.h"
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/dict.h>
#include <string.h>

static gboolean
is_direct_video_codec(enum AVCodecID id)
{
    switch (id) {
    case AV_CODEC_ID_H264:
    case AV_CODEC_ID_HEVC:
    case AV_CODEC_ID_VP9:
    case AV_CODEC_ID_AV1:
    case AV_CODEC_ID_VP8:
        return TRUE;
    default:
        return FALSE;
    }
}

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
is_direct_container(const char *fmt_names, const char *path, gboolean has_video,
                    char **out_mime)
{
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
        } else {
            *out_mime = g_strdup(has_video ? "video/x-matroska" : "audio/x-matroska");
        }
        return TRUE;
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

KajoCastMediaInfo *
kajo_cast_av_probe_file(const char *path,
                        const GPtrArray *ext_sub_files,
                        GError **error)
{
    g_return_val_if_fail(path != NULL && *path != '\0', NULL);

    KajoCastMediaInfo *info = kajo_cast_media_info_new();

    if (is_image_path(path)) {
        info->mode = KAJO_CAST_DELIVERY_DIRECT;
        is_direct_container(NULL, path, FALSE, &info->content_type);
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
            video_ok = is_direct_video_codec(cp->codec_id);
        } else if (cp->codec_type == AVMEDIA_TYPE_AUDIO) {
            audio_count++;
            if (!info->has_audio) {
                info->has_audio = TRUE;
                info->audio_codec = g_strdup(codec_name);
                audio_ok = is_direct_audio_codec(cp->codec_id);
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
    gboolean container_ok = is_direct_container(fmt_names, path, info->has_video,
                                                &info->content_type);

    if (container_ok && video_ok && audio_ok) {
        info->mode = KAJO_CAST_DELIVERY_DIRECT;
    } else if (info->has_video && video_ok) {
        info->mode = KAJO_CAST_DELIVERY_REMUX_AUDIO;
    } else if (!info->has_video && info->has_audio) {
        info->mode = KAJO_CAST_DELIVERY_REMUX_AUDIO;
    } else {
        info->mode = KAJO_CAST_DELIVERY_TRANSCODE;
    }

    avformat_close_input(&fmt);
    return info;
}

static KajoCastMediaInfo *
provider_probe_file(const char *path,
                    const GPtrArray *ext_sub_files,
                    GError **error,
                    gpointer user_data G_GNUC_UNUSED)
{
    return kajo_cast_av_probe_file(path, ext_sub_files, error);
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
                      GError **error,
                      gpointer user_data G_GNUC_UNUSED)
{
    return kajo_cast_av_start_remux(path, mode, audio_stream_index, start_usec, error);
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
