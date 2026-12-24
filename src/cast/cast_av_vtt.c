#include "kajo_cast_av.h"
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <stdlib.h>
#include <string.h>

static void
format_vtt_ts(GString *out, gint64 ms)
{
    if (ms < 0)
        ms = 0;
    gint64 h = ms / 3600000;
    gint64 m = (ms / 60000) % 60;
    gint64 s = (ms / 1000) % 60;
    gint64 rem = ms % 1000;
    g_string_append_printf(out, "%02" G_GINT64_FORMAT ":%02" G_GINT64_FORMAT
                                ":%02" G_GINT64_FORMAT ".%03" G_GINT64_FORMAT,
                           h, m, s, rem);
}

/* Strip ASS override tags ({\...}) and convert \N / \n to real newlines. */
static void
append_clean_ass_text(GString *out, const char *src)
{
    if (!src)
        return;
    gboolean in_tag = FALSE;
    for (const char *p = src; *p; p++) {
        if (*p == '{') {
            in_tag = TRUE;
            continue;
        }
        if (*p == '}') {
            in_tag = FALSE;
            continue;
        }
        if (in_tag)
            continue;
        if (p[0] == '\\' && (p[1] == 'N' || p[1] == 'n')) {
            g_string_append_c(out, '\n');
            p++;
            continue;
        }
        if (p[0] == '\\' && p[1] == 'h') {
            g_string_append_c(out, ' ');
            p++;
            continue;
        }
        if (*p != '\r')
            g_string_append_c(out, *p);
    }
}

static gboolean
parse_ass_ts_ms(const char *s, gint64 *out_ms)
{
    int h = 0, m = 0, sec = 0, cs = 0;
    if (sscanf(s, "%d:%d:%d.%d", &h, &m, &sec, &cs) != 4)
        return FALSE;
    *out_ms = ((gint64)h * 3600 + (gint64)m * 60 + sec) * 1000 + cs * 10;
    return TRUE;
}

static GBytes *
convert_srt_to_vtt(const char *text)
{
    g_autoptr(GString) out = g_string_new("WEBVTT\n\n");
    /* Skip UTF-8 BOM if present */
    if ((guint8)text[0] == 0xEF && (guint8)text[1] == 0xBB && (guint8)text[2] == 0xBF)
        text += 3;

    g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
    for (gsize i = 0; lines && lines[i]; i++) {
        char *line = lines[i];
        gsize len = strlen(line);
        while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == ' ' || line[len - 1] == '\t'))
            line[--len] = '\0';

        if (strstr(line, "-->")) {
            /* Replace decimal commas in timestamps with dots for WebVTT */
            for (char *p = line; *p; p++) {
                if (*p == ',')
                    *p = '.';
            }
        }
        g_string_append(out, line);
        g_string_append_c(out, '\n');
    }

    gsize out_len = out->len;
    return g_bytes_new_take(g_string_free(g_steal_pointer(&out), FALSE), out_len);
}

static GBytes *
convert_ass_to_vtt(const char *text)
{
    g_autoptr(GString) out = g_string_new("WEBVTT\n\n");
    if ((guint8)text[0] == 0xEF && (guint8)text[1] == 0xBB && (guint8)text[2] == 0xBF)
        text += 3;

    int text_field_idx = 9; /* Standard SSA/ASS v4+ Events column index */
    g_auto(GStrv) lines = g_strsplit(text, "\n", -1);

    for (gsize i = 0; lines && lines[i]; i++) {
        char *line = lines[i];
        gsize len = strlen(line);
        while (len > 0 && line[len - 1] == '\r')
            line[--len] = '\0';

        if (g_str_has_prefix(line, "Format:")) {
            const char *cols = line + 7;
            if (strstr(cols, "Text")) {
                g_auto(GStrv) parts = g_strsplit(cols, ",", -1);
                for (int c = 0; parts && parts[c]; c++) {
                    g_strstrip(parts[c]);
                    if (g_ascii_strcasecmp(parts[c], "Text") == 0) {
                        text_field_idx = c;
                        break;
                    }
                }
            }
            continue;
        }

        if (!g_str_has_prefix(line, "Dialogue:"))
            continue;

        const char *p = line + 9;
        while (*p == ' ')
            p++;

        /* Split up to text_field_idx + 1 so commas inside dialogue text stay intact */
        g_auto(GStrv) fields = g_strsplit(p, ",", text_field_idx + 1);
        if (!fields || g_strv_length(fields) <= (guint)text_field_idx ||
            text_field_idx < 3)
            continue;

        gint64 start_ms = 0, end_ms = 0;
        if (!parse_ass_ts_ms(fields[1], &start_ms) ||
            !parse_ass_ts_ms(fields[2], &end_ms))
            continue;

        format_vtt_ts(out, start_ms);
        g_string_append(out, " --> ");
        format_vtt_ts(out, end_ms);
        g_string_append_c(out, '\n');
        append_clean_ass_text(out, fields[text_field_idx]);
        g_string_append(out, "\n\n");
    }

    gsize out_len = out->len;
    return g_bytes_new_take(g_string_free(g_steal_pointer(&out), FALSE), out_len);
}

GBytes *
kajo_cast_av_text_to_vtt(const char *text, const char *ext_hint)
{
    if (!text)
        return NULL;

    g_autofree char *ext = ext_hint ? g_ascii_strdown(ext_hint, -1) : g_strdup("");
    if (strstr(ext, "vtt") || g_str_has_prefix(text, "WEBVTT")) {
        return g_bytes_new(text, strlen(text));
    }
    if (strstr(ext, "ass") || strstr(ext, "ssa") || strstr(text, "Dialogue:")) {
        return convert_ass_to_vtt(text);
    }
    return convert_srt_to_vtt(text);
}

static void
append_ass_packet_cue(GString *out, const char *ass_line, gint64 start_ms, gint64 end_ms)
{
    if (!ass_line || !*ass_line)
        return;

    /* Embedded MKV ASS packets are ReadOrder,Layer,Style,Name,MarginL,MarginR,MarginV,Effect,Text
     * (8 commas before Text). */
    const char *p = ass_line;
    for (int i = 0; i < 8; i++) {
        const char *comma = strchr(p, ',');
        if (!comma)
            break;
        p = comma + 1;
    }

    format_vtt_ts(out, start_ms);
    g_string_append(out, " --> ");
    format_vtt_ts(out, end_ms);
    g_string_append_c(out, '\n');
    append_clean_ass_text(out, p);
    g_string_append(out, "\n\n");
}

GBytes *
kajo_cast_av_extract_sub_vtt(const char *media_path,
                             const KajoCastTrack *track,
                             GError **error)
{
    g_return_val_if_fail(track != NULL, NULL);

    if (track->external && track->source_path) {
        g_autofree char *contents = NULL;
        gsize len = 0;
        if (!g_file_get_contents(track->source_path, &contents, &len, error))
            return NULL;
        const char *dot = strrchr(track->source_path, '.');
        return kajo_cast_av_text_to_vtt(contents, dot ? dot + 1 : "srt");
    }

    if (!media_path || track->stream_index < 0)
        return NULL;

    AVFormatContext *fmt = NULL;
    if (avformat_open_input(&fmt, media_path, NULL, NULL) < 0) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED,
                    "Failed to open media for subtitle extraction");
        return NULL;
    }
    if (avformat_find_stream_info(fmt, NULL) < 0 ||
        (unsigned int)track->stream_index >= fmt->nb_streams) {
        avformat_close_input(&fmt);
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED,
                    "Subtitle stream %d not found", track->stream_index);
        return NULL;
    }

    AVStream *st = fmt->streams[track->stream_index];
    enum AVCodecID cid = st->codecpar->codec_id;
    gboolean is_ass = (cid == AV_CODEC_ID_ASS || cid == AV_CODEC_ID_SSA);

    /* Discard non-target streams so demuxing embedded subs is very fast. */
    for (unsigned int i = 0; i < fmt->nb_streams; i++) {
        if ((int)i != track->stream_index)
            fmt->streams[i]->discard = AVDISCARD_ALL;
    }

    AVPacket *pkt = av_packet_alloc();
    g_autoptr(GString) out = g_string_new("WEBVTT\n\n");
    int cue_count = 0;

    while (av_read_frame(fmt, pkt) >= 0) {
        if (pkt->stream_index == track->stream_index && pkt->data && pkt->size > 0) {
            gint64 start_ms = (pkt->pts != AV_NOPTS_VALUE)
                ? (gint64)av_rescale_q(pkt->pts, st->time_base, (AVRational){1, 1000})
                : 0;
            gint64 dur_ms = (pkt->duration > 0)
                ? (gint64)av_rescale_q(pkt->duration, st->time_base, (AVRational){1, 1000})
                : 3000;
            g_autofree char *txt = g_strndup((const char *)pkt->data, (gsize)pkt->size);

            if (is_ass) {
                append_ass_packet_cue(out, txt, start_ms, start_ms + dur_ms);
            } else {
                format_vtt_ts(out, start_ms);
                g_string_append(out, " --> ");
                format_vtt_ts(out, start_ms + dur_ms);
                g_string_append_c(out, '\n');
                append_clean_ass_text(out, txt);
                g_string_append(out, "\n\n");
            }
            cue_count++;
        }
        av_packet_unref(pkt);
    }

    av_packet_free(&pkt);
    avformat_close_input(&fmt);

    if (cue_count == 0)
        return NULL;

    gsize out_len = out->len;
    return g_bytes_new_take(g_string_free(g_steal_pointer(&out), FALSE), out_len);
}
