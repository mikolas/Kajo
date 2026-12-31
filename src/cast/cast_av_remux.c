#include "kajo_cast_av.h"
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/audio_fifo.h>
#include <libavutil/avutil.h>
#include <libavutil/channel_layout.h>
#include <libavutil/hwcontext.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
#include <string.h>

#define REMUX_AVIO_BUF_BYTES  (64 * 1024)
#define REMUX_QUEUE_MAX_BYTES (1024 * 1024)
#define VIDEO_ENC_TIME_BASE   ((AVRational){1, 90000})

typedef struct {
    char *path;
    KajoCastDeliveryMode mode;
    KajoCastProfileCaps caps;
    int req_audio_stream_idx;
    gint64 start_usec;
    KajoCastByteStream *bs;

    AVFormatContext *in_fmt;
    AVFormatContext *out_fmt;
    AVIOContext *avio;

    int in_video_idx;
    int in_audio_idx;
    int out_video_idx;
    int out_audio_idx;

    /* Audio decode -> resample -> FIFO -> AAC encode */
    AVCodecContext *adec_ctx;
    AVCodecContext *aenc_ctx;
    SwrContext *swr;
    AVAudioFifo *afifo;
    int64_t next_audio_pts;

    /* Video transcode (only in KAJO_CAST_DELIVERY_TRANSCODE) */
    AVCodecContext *vdec_ctx;
    AVCodecContext *venc_ctx;
    AVBufferRef *hw_device_ctx;
    gboolean use_vaapi;
    struct SwsContext *sws;
    AVFrame *vframe_sw;
    gboolean v_pts_base_set;
    int64_t v_pts_base;
    int64_t last_video_pts;
    gboolean has_last_video_pts;

    /* Monotonic timestamp rebasing for passthrough video */
    gboolean rebase_set;
    int64_t rebase_ts_usec;
} RemuxJob;

static void
remux_job_free(RemuxJob *j)
{
    if (!j)
        return;
    avcodec_free_context(&j->adec_ctx);
    avcodec_free_context(&j->aenc_ctx);
    avcodec_free_context(&j->vdec_ctx);
    avcodec_free_context(&j->venc_ctx);
    av_buffer_unref(&j->hw_device_ctx);
    swr_free(&j->swr);
    sws_freeContext(j->sws);
    j->sws = NULL;
    if (j->afifo) {
        av_audio_fifo_free(j->afifo);
        j->afifo = NULL;
    }
    av_frame_free(&j->vframe_sw);

    if (j->out_fmt) {
        j->out_fmt->pb = NULL;
        avformat_free_context(j->out_fmt);
        j->out_fmt = NULL;
    }
    if (j->avio) {
        av_freep(&j->avio->buffer);
        avio_context_free(&j->avio);
    }
    if (j->in_fmt)
        avformat_close_input(&j->in_fmt);

    g_clear_pointer(&j->bs, kajo_cast_byte_stream_unref);
    g_free(j->path);
    g_free(j);
}

static int
avio_write_cb(void *opaque, const uint8_t *buf, int buf_size)
{
    RemuxJob *j = opaque;
    if (buf_size <= 0)
        return 0;
    if (kajo_cast_byte_stream_is_cancelled(j->bs))
        return AVERROR_EXIT;

    g_autoptr(GBytes) chunk = g_bytes_new(buf, (gsize)buf_size);
    if (!kajo_cast_byte_stream_push(j->bs, chunk))
        return AVERROR_EXIT;
    return buf_size;
}

static gboolean
open_audio_transcoder(RemuxJob *j, const AVStream *in_st)
{
    const AVCodec *dec = avcodec_find_decoder(in_st->codecpar->codec_id);
    if (!dec)
        return FALSE;

    j->adec_ctx = avcodec_alloc_context3(dec);
    if (!j->adec_ctx || avcodec_parameters_to_context(j->adec_ctx, in_st->codecpar) < 0)
        return FALSE;
    if (avcodec_open2(j->adec_ctx, dec, NULL) < 0)
        return FALSE;

    const AVCodec *enc = avcodec_find_encoder(AV_CODEC_ID_AAC);
    if (!enc)
        return FALSE;

    j->aenc_ctx = avcodec_alloc_context3(enc);
    if (!j->aenc_ctx)
        return FALSE;

    gboolean keep_51 = (j->caps.max_audio_channels >= 6 &&
                        j->adec_ctx->ch_layout.nb_channels >= 6);
    int out_channels = keep_51 ? 6 : 2;

    j->aenc_ctx->sample_rate = 48000;
    j->aenc_ctx->sample_fmt = AV_SAMPLE_FMT_FLTP;
    j->aenc_ctx->bit_rate = keep_51 ? 384000 : 256000;
    av_channel_layout_default(&j->aenc_ctx->ch_layout, out_channels);
    j->aenc_ctx->time_base = (AVRational){1, 48000};
    if (j->out_fmt->oformat->flags & AVFMT_GLOBALHEADER)
        j->aenc_ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

    if (avcodec_open2(j->aenc_ctx, enc, NULL) < 0)
        return FALSE;

    if (swr_alloc_set_opts2(&j->swr,
                            &j->aenc_ctx->ch_layout, j->aenc_ctx->sample_fmt,
                            j->aenc_ctx->sample_rate,
                            &j->adec_ctx->ch_layout, j->adec_ctx->sample_fmt,
                            j->adec_ctx->sample_rate,
                            0, NULL) < 0 ||
        !j->swr || swr_init(j->swr) < 0)
        return FALSE;

    j->afifo = av_audio_fifo_alloc(j->aenc_ctx->sample_fmt,
                                   j->aenc_ctx->ch_layout.nb_channels, 4096);
    if (!j->afifo)
        return FALSE;

    AVStream *out_st = avformat_new_stream(j->out_fmt, NULL);
    if (!out_st || avcodec_parameters_from_context(out_st->codecpar, j->aenc_ctx) < 0)
        return FALSE;
    out_st->time_base = j->aenc_ctx->time_base;
    j->out_audio_idx = out_st->index;
    return TRUE;
}

static void
compute_target_size(const RemuxJob *j, int src_w, int src_h, int *out_w, int *out_h)
{
    int w = (src_w > 0) ? src_w : 1280;
    int h = (src_h > 0) ? src_h : 720;

    if (j->caps.max_width > 0 && j->caps.max_height > 0 &&
        (w > j->caps.max_width || h > j->caps.max_height)) {
        double sx = (double)j->caps.max_width / (double)w;
        double sy = (double)j->caps.max_height / (double)h;
        double scale = MIN(sx, sy);
        w = (int)(w * scale + 0.5);
        h = (int)(h * scale + 0.5);
    }

    w = MAX(2, w & ~1);
    h = MAX(2, h & ~1);
    *out_w = w;
    *out_h = h;
}

static void
apply_bt709_tags(AVCodecContext *ctx)
{
    ctx->color_primaries = AVCOL_PRI_BT709;
    ctx->color_trc = AVCOL_TRC_BT709;
    ctx->colorspace = AVCOL_SPC_BT709;
    ctx->color_range = AVCOL_RANGE_MPEG;
}

static gboolean
try_open_vaapi_encoder(RemuxJob *j, int target_w, int target_h, AVRational fr, int gop)
{
    if (g_strcmp0(g_getenv("KAJO_CAST_DISABLE_VAAPI"), "1") == 0)
        return FALSE;

    const AVCodec *enc = avcodec_find_encoder_by_name("h264_vaapi");
    if (!enc)
        return FALSE;

    if (av_hwdevice_ctx_create(&j->hw_device_ctx, AV_HWDEVICE_TYPE_VAAPI,
                               "/dev/dri/renderD128", NULL, 0) < 0) {
        j->hw_device_ctx = NULL;
        return FALSE;
    }

    AVBufferRef *hw_frames_ref = av_hwframe_ctx_alloc(j->hw_device_ctx);
    if (!hw_frames_ref) {
        av_buffer_unref(&j->hw_device_ctx);
        return FALSE;
    }

    AVHWFramesContext *frames_ctx = (AVHWFramesContext *)hw_frames_ref->data;
    frames_ctx->format = AV_PIX_FMT_VAAPI;
    frames_ctx->sw_format = AV_PIX_FMT_NV12;
    frames_ctx->width = target_w;
    frames_ctx->height = target_h;
    frames_ctx->initial_pool_size = 20;

    if (av_hwframe_ctx_init(hw_frames_ref) < 0) {
        av_buffer_unref(&hw_frames_ref);
        av_buffer_unref(&j->hw_device_ctx);
        return FALSE;
    }

    AVCodecContext *ctx = avcodec_alloc_context3(enc);
    if (!ctx) {
        av_buffer_unref(&hw_frames_ref);
        av_buffer_unref(&j->hw_device_ctx);
        return FALSE;
    }

    ctx->width = target_w;
    ctx->height = target_h;
    ctx->pix_fmt = AV_PIX_FMT_VAAPI;
    ctx->hw_frames_ctx = av_buffer_ref(hw_frames_ref);
    av_buffer_unref(&hw_frames_ref);
    ctx->time_base = VIDEO_ENC_TIME_BASE;
    ctx->framerate = fr;
    ctx->gop_size = gop;
    ctx->max_b_frames = 0;
    ctx->profile = AV_PROFILE_H264_HIGH;
    ctx->level = j->caps.transcode_h264_level > 0 ? j->caps.transcode_h264_level : 41;
    ctx->global_quality = 20;
    apply_bt709_tags(ctx);
    if (j->out_fmt->oformat->flags & AVFMT_GLOBALHEADER)
        ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

    av_opt_set(ctx->priv_data, "rc_mode", "CQP", 0);
    av_opt_set_int(ctx->priv_data, "qp", 20, 0);

    if (avcodec_open2(ctx, enc, NULL) < 0) {
        avcodec_free_context(&ctx);
        av_buffer_unref(&j->hw_device_ctx);
        return FALSE;
    }

    AVFrame *sw = av_frame_alloc();
    sw->format = AV_PIX_FMT_NV12;
    sw->width = target_w;
    sw->height = target_h;
    if (av_frame_get_buffer(sw, 32) < 0) {
        av_frame_free(&sw);
        avcodec_free_context(&ctx);
        av_buffer_unref(&j->hw_device_ctx);
        return FALSE;
    }

    j->venc_ctx = ctx;
    j->vframe_sw = sw;
    j->use_vaapi = TRUE;
    return TRUE;
}

static gboolean
open_sw_video_encoder(RemuxJob *j, int target_w, int target_h, AVRational fr, int gop)
{
    const AVCodec *enc = avcodec_find_encoder_by_name("libx264");
    if (!enc)
        enc = avcodec_find_encoder(AV_CODEC_ID_H264);
    if (!enc)
        return FALSE;

    AVCodecContext *ctx = avcodec_alloc_context3(enc);
    if (!ctx)
        return FALSE;

    ctx->width = target_w;
    ctx->height = target_h;
    ctx->pix_fmt = AV_PIX_FMT_YUV420P;
    ctx->framerate = fr;
    ctx->time_base = VIDEO_ENC_TIME_BASE;
    ctx->gop_size = gop;
    ctx->max_b_frames = 0;
    ctx->bit_rate = 0;
    ctx->rc_max_rate = (target_w > 1920) ? 35000000 : 18000000;
    ctx->rc_buffer_size = ctx->rc_max_rate * 2;
    apply_bt709_tags(ctx);
    if (j->out_fmt->oformat->flags & AVFMT_GLOBALHEADER)
        ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

    const char *level_str = (j->caps.transcode_h264_level >= 51) ? "5.1" : "4.1";
    av_opt_set(ctx->priv_data, "preset", "veryfast", 0);
    av_opt_set(ctx->priv_data, "tune", "zerolatency", 0);
    av_opt_set(ctx->priv_data, "crf", "19", 0);
    av_opt_set(ctx->priv_data, "profile", "high", 0);
    av_opt_set(ctx->priv_data, "level", level_str, 0);

    if (avcodec_open2(ctx, enc, NULL) < 0) {
        avcodec_free_context(&ctx);
        return FALSE;
    }

    AVFrame *sw = av_frame_alloc();
    sw->format = AV_PIX_FMT_YUV420P;
    sw->width = target_w;
    sw->height = target_h;
    if (av_frame_get_buffer(sw, 32) < 0) {
        av_frame_free(&sw);
        avcodec_free_context(&ctx);
        return FALSE;
    }

    j->venc_ctx = ctx;
    j->vframe_sw = sw;
    j->use_vaapi = FALSE;
    return TRUE;
}

static gboolean
open_video_transcoder(RemuxJob *j, const AVStream *in_st)
{
    const AVCodec *dec = avcodec_find_decoder(in_st->codecpar->codec_id);
    if (!dec)
        return FALSE;

    j->vdec_ctx = avcodec_alloc_context3(dec);
    if (!j->vdec_ctx || avcodec_parameters_to_context(j->vdec_ctx, in_st->codecpar) < 0)
        return FALSE;
    if (avcodec_open2(j->vdec_ctx, dec, NULL) < 0)
        return FALSE;

    int target_w = 0, target_h = 0;
    compute_target_size(j, j->vdec_ctx->width, j->vdec_ctx->height, &target_w, &target_h);

    AVRational fr = av_guess_frame_rate(j->in_fmt, (AVStream *)in_st, NULL);
    if (fr.num <= 0 || fr.den <= 0)
        fr = (AVRational){30, 1};
    int gop = (int)CLAMP(av_q2d(fr) * 2.0 + 0.5, 24.0, 120.0);

    if (!try_open_vaapi_encoder(j, target_w, target_h, fr, gop) &&
        !open_sw_video_encoder(j, target_w, target_h, fr, gop))
        return FALSE;

    AVStream *out_st = avformat_new_stream(j->out_fmt, NULL);
    if (!out_st || avcodec_parameters_from_context(out_st->codecpar, j->venc_ctx) < 0)
        return FALSE;
    out_st->time_base = j->venc_ctx->time_base;
    out_st->avg_frame_rate = fr;
    j->out_video_idx = out_st->index;
    return TRUE;
}

static gboolean
drain_audio_encoder(RemuxJob *j, AVPacket *out_pkt, gboolean flush)
{
    AVStream *out_st = j->out_fmt->streams[j->out_audio_idx];
    const int frame_size = j->aenc_ctx->frame_size > 0 ? j->aenc_ctx->frame_size : 1024;

    while (av_audio_fifo_size(j->afifo) >= frame_size ||
           (flush && av_audio_fifo_size(j->afifo) > 0)) {
        int take = MIN(frame_size, av_audio_fifo_size(j->afifo));
        AVFrame *enc_f = av_frame_alloc();
        enc_f->nb_samples = take;
        enc_f->format = j->aenc_ctx->sample_fmt;
        enc_f->sample_rate = j->aenc_ctx->sample_rate;
        av_channel_layout_copy(&enc_f->ch_layout, &j->aenc_ctx->ch_layout);
        if (av_frame_get_buffer(enc_f, 0) < 0) {
            av_frame_free(&enc_f);
            return FALSE;
        }
        if (av_audio_fifo_read(j->afifo, (void **)enc_f->data, take) < take) {
            av_frame_free(&enc_f);
            return FALSE;
        }
        enc_f->pts = j->next_audio_pts;
        j->next_audio_pts += take;

        int sr = avcodec_send_frame(j->aenc_ctx, enc_f);
        av_frame_free(&enc_f);
        if (sr < 0)
            return FALSE;

        while (avcodec_receive_packet(j->aenc_ctx, out_pkt) >= 0) {
            out_pkt->stream_index = j->out_audio_idx;
            av_packet_rescale_ts(out_pkt, j->aenc_ctx->time_base, out_st->time_base);
            int wr = av_interleaved_write_frame(j->out_fmt, out_pkt);
            av_packet_unref(out_pkt);
            if (wr < 0)
                return FALSE;
        }
    }

    if (flush) {
        avcodec_send_frame(j->aenc_ctx, NULL);
        while (avcodec_receive_packet(j->aenc_ctx, out_pkt) >= 0) {
            out_pkt->stream_index = j->out_audio_idx;
            av_packet_rescale_ts(out_pkt, j->aenc_ctx->time_base, out_st->time_base);
            int wr = av_interleaved_write_frame(j->out_fmt, out_pkt);
            av_packet_unref(out_pkt);
            if (wr < 0)
                return FALSE;
        }
    }
    return TRUE;
}

static gboolean
process_audio_packet(RemuxJob *j, AVPacket *in_pkt, AVFrame *dec_f, AVPacket *out_pkt,
                     gboolean flush)
{
    if (avcodec_send_packet(j->adec_ctx, flush ? NULL : in_pkt) < 0 && !flush)
        return TRUE; /* Tolerate occasional corrupt audio packets */

    while (avcodec_receive_frame(j->adec_ctx, dec_f) >= 0) {
        int dst_samples = (int)av_rescale_rnd(
            swr_get_delay(j->swr, j->adec_ctx->sample_rate) + dec_f->nb_samples,
            j->aenc_ctx->sample_rate, j->adec_ctx->sample_rate, AV_ROUND_UP);
        if (dst_samples <= 0)
            continue;

        uint8_t **converted = NULL;
        int linesize = 0;
        if (av_samples_alloc_array_and_samples(&converted, &linesize,
                                               j->aenc_ctx->ch_layout.nb_channels,
                                               dst_samples, j->aenc_ctx->sample_fmt, 0) < 0)
            continue;

        int got = swr_convert(j->swr, converted, dst_samples,
                              (const uint8_t **)dec_f->extended_data, dec_f->nb_samples);
        if (got > 0) {
            if (av_audio_fifo_realloc(j->afifo, av_audio_fifo_size(j->afifo) + got) >= 0)
                av_audio_fifo_write(j->afifo, (void **)converted, got);
        }
        if (converted) {
            av_freep(&converted[0]);
            av_freep(&converted);
        }

        if (!drain_audio_encoder(j, out_pkt, FALSE))
            return FALSE;
    }

    if (flush)
        return drain_audio_encoder(j, out_pkt, TRUE);
    return TRUE;
}

static int
sws_colorspace_for_av(enum AVColorSpace spc)
{
    switch (spc) {
    case AVCOL_SPC_BT2020_NCL:
    case AVCOL_SPC_BT2020_CL:
        return SWS_CS_BT2020;
    case AVCOL_SPC_SMPTE170M:
    case AVCOL_SPC_BT470BG:
        return SWS_CS_ITU601;
    case AVCOL_SPC_BT709:
    default:
        return SWS_CS_ITU709;
    }
}

static int64_t
compute_video_pts(RemuxJob *j, const AVStream *in_v, const AVFrame *dec_f)
{
    int64_t raw_ts = dec_f->best_effort_timestamp;
    int64_t pts = 0;

    if (raw_ts != AV_NOPTS_VALUE) {
        int64_t scaled = av_rescale_q(raw_ts, in_v->time_base, j->venc_ctx->time_base);
        if (!j->v_pts_base_set) {
            j->v_pts_base_set = TRUE;
            j->v_pts_base = scaled;
        }
        pts = scaled - j->v_pts_base;
    } else if (j->has_last_video_pts) {
        AVRational fr = j->venc_ctx->framerate;
        int64_t step = (fr.num > 0 && fr.den > 0)
            ? av_rescale_q(1, av_inv_q(fr), j->venc_ctx->time_base)
            : 3000;
        pts = j->last_video_pts + MAX(1, step);
    }

    if (j->has_last_video_pts && pts <= j->last_video_pts)
        pts = j->last_video_pts + 1;

    j->has_last_video_pts = TRUE;
    j->last_video_pts = pts;
    return pts;
}

static gboolean
drain_video_packets(RemuxJob *j, AVPacket *out_pkt)
{
    AVStream *out_st = j->out_fmt->streams[j->out_video_idx];
    while (avcodec_receive_packet(j->venc_ctx, out_pkt) >= 0) {
        out_pkt->stream_index = j->out_video_idx;
        av_packet_rescale_ts(out_pkt, j->venc_ctx->time_base, out_st->time_base);
        int wr = av_interleaved_write_frame(j->out_fmt, out_pkt);
        av_packet_unref(out_pkt);
        if (wr < 0)
            return FALSE;
    }
    return TRUE;
}

static gboolean
process_video_transcode(RemuxJob *j, AVPacket *in_pkt, AVFrame *dec_f, AVPacket *out_pkt,
                        gboolean flush)
{
    const AVStream *in_v = j->in_fmt->streams[j->in_video_idx];
    if (avcodec_send_packet(j->vdec_ctx, flush ? NULL : in_pkt) < 0 && !flush)
        return TRUE;

    while (avcodec_receive_frame(j->vdec_ctx, dec_f) >= 0) {
        gboolean scaling_down = (dec_f->width > j->venc_ctx->width ||
                                 dec_f->height > j->venc_ctx->height);
        enum AVPixelFormat sw_dst_fmt = (enum AVPixelFormat)j->vframe_sw->format;
        int sws_flags = scaling_down ? SWS_BICUBIC : SWS_BILINEAR;

        j->sws = sws_getCachedContext(
            j->sws,
            dec_f->width, dec_f->height, (enum AVPixelFormat)dec_f->format,
            j->venc_ctx->width, j->venc_ctx->height, sw_dst_fmt,
            sws_flags, NULL, NULL, NULL);
        if (!j->sws)
            return FALSE;

        int src_cs = sws_colorspace_for_av(dec_f->colorspace);
        if (src_cs != SWS_CS_ITU709) {
            int src_range = (dec_f->color_range == AVCOL_RANGE_JPEG) ? 1 : 0;
            sws_setColorspaceDetails(
                j->sws,
                sws_getCoefficients(src_cs), src_range,
                sws_getCoefficients(SWS_CS_ITU709), 0,
                0, 1 << 16, 1 << 16);
        }

        if (av_frame_make_writable(j->vframe_sw) < 0)
            return FALSE;

        sws_scale(j->sws, (const uint8_t *const *)dec_f->data, dec_f->linesize,
                  0, dec_f->height, j->vframe_sw->data, j->vframe_sw->linesize);

        j->vframe_sw->color_primaries = AVCOL_PRI_BT709;
        j->vframe_sw->color_trc = AVCOL_TRC_BT709;
        j->vframe_sw->colorspace = AVCOL_SPC_BT709;
        j->vframe_sw->color_range = AVCOL_RANGE_MPEG;

        int64_t pts = compute_video_pts(j, in_v, dec_f);
        int sr = 0;

        if (j->use_vaapi) {
            AVFrame *hw_f = av_frame_alloc();
            if (!hw_f)
                return FALSE;
            if (av_hwframe_get_buffer(j->venc_ctx->hw_frames_ctx, hw_f, 0) < 0 ||
                av_hwframe_transfer_data(hw_f, j->vframe_sw, 0) < 0) {
                av_frame_free(&hw_f);
                return FALSE;
            }
            hw_f->pts = pts;
            hw_f->color_primaries = AVCOL_PRI_BT709;
            hw_f->color_trc = AVCOL_TRC_BT709;
            hw_f->colorspace = AVCOL_SPC_BT709;
            hw_f->color_range = AVCOL_RANGE_MPEG;
            sr = avcodec_send_frame(j->venc_ctx, hw_f);
            av_frame_free(&hw_f);
        } else {
            j->vframe_sw->pts = pts;
            sr = avcodec_send_frame(j->venc_ctx, j->vframe_sw);
        }

        if (sr < 0)
            return FALSE;
        if (!drain_video_packets(j, out_pkt))
            return FALSE;
    }

    if (flush) {
        avcodec_send_frame(j->venc_ctx, NULL);
        return drain_video_packets(j, out_pkt);
    }
    return TRUE;
}

static gpointer
remux_thread_main(gpointer data)
{
    RemuxJob *j = data;
    const char *err_msg = NULL;

    AVPacket *pkt = av_packet_alloc();
    AVPacket *out_pkt = av_packet_alloc();
    AVFrame *dec_f = av_frame_alloc();

    if (avformat_open_input(&j->in_fmt, j->path, NULL, NULL) < 0 ||
        avformat_find_stream_info(j->in_fmt, NULL) < 0) {
        err_msg = "Failed to open input media in remuxer";
        goto done;
    }

    for (unsigned int i = 0; i < j->in_fmt->nb_streams; i++) {
        AVStream *st = j->in_fmt->streams[i];
        if (st->disposition & AV_DISPOSITION_ATTACHED_PIC)
            continue;
        if (st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO &&
            j->caps.allow_video && j->in_video_idx < 0)
            j->in_video_idx = (int)i;
        else if (st->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
            if (j->req_audio_stream_idx >= 0 && (int)i == j->req_audio_stream_idx)
                j->in_audio_idx = (int)i;
            else if (j->in_audio_idx < 0 && j->req_audio_stream_idx < 0)
                j->in_audio_idx = (int)i;
        }
    }

    if (j->in_video_idx < 0 && j->in_audio_idx < 0) {
        err_msg = "No playable video or audio streams found";
        goto done;
    }

    if (j->start_usec > 0) {
        int64_t seek_ts = av_rescale_q(j->start_usec,
                                       (AVRational){1, G_USEC_PER_SEC}, AV_TIME_BASE_Q);
        av_seek_frame(j->in_fmt, -1, seek_ts, AVSEEK_FLAG_BACKWARD);
    }

    if (avformat_alloc_output_context2(&j->out_fmt, NULL, "mp4", NULL) < 0 || !j->out_fmt) {
        err_msg = "Failed to allocate fragmented MP4 muxer";
        goto done;
    }

    uint8_t *avio_buf = av_malloc(REMUX_AVIO_BUF_BYTES);
    j->avio = avio_alloc_context(avio_buf, REMUX_AVIO_BUF_BYTES, 1, j, NULL, avio_write_cb, NULL);
    if (!j->avio) {
        av_free(avio_buf);
        err_msg = "Failed to allocate custom AVIOContext";
        goto done;
    }
    j->out_fmt->pb = j->avio;
    j->out_fmt->flags |= AVFMT_FLAG_CUSTOM_IO;

    /* Set up video output stream (zero-copy passthrough or H.264 transcode). */
    if (j->in_video_idx >= 0) {
        AVStream *in_v = j->in_fmt->streams[j->in_video_idx];
        if (j->mode == KAJO_CAST_DELIVERY_TRANSCODE) {
            if (!open_video_transcoder(j, in_v)) {
                err_msg = "Failed to initialize H.264 transcoder";
                goto done;
            }
        } else {
            AVStream *out_v = avformat_new_stream(j->out_fmt, NULL);
            if (!out_v || avcodec_parameters_copy(out_v->codecpar, in_v->codecpar) < 0) {
                err_msg = "Failed to copy video stream parameters";
                goto done;
            }
            out_v->codecpar->codec_tag = 0;
            out_v->time_base = in_v->time_base;
            j->out_video_idx = out_v->index;
        }
    }

    /* Set up audio output stream (in-process resample + AAC encode). */
    if (j->in_audio_idx >= 0) {
        AVStream *in_a = j->in_fmt->streams[j->in_audio_idx];
        if (!open_audio_transcoder(j, in_a)) {
            err_msg = "Failed to initialize in-process AAC audio encoder";
            goto done;
        }
    }

    AVDictionary *mux_opts = NULL;
    av_dict_set(&mux_opts, "movflags", "frag_keyframe+empty_moov+default_base_moof", 0);
    int hdr_rc = avformat_write_header(j->out_fmt, &mux_opts);
    av_dict_free(&mux_opts);
    if (hdr_rc < 0) {
        err_msg = "Failed to write fragmented MP4 header";
        goto done;
    }

    while (!kajo_cast_byte_stream_is_cancelled(j->bs) &&
           av_read_frame(j->in_fmt, pkt) >= 0) {
        if (pkt->stream_index == j->in_video_idx && j->out_video_idx >= 0) {
            if (j->mode == KAJO_CAST_DELIVERY_TRANSCODE) {
                if (!process_video_transcode(j, pkt, dec_f, out_pkt, FALSE)) {
                    av_packet_unref(pkt);
                    break;
                }
            } else {
                AVStream *in_v = j->in_fmt->streams[j->in_video_idx];
                AVStream *out_v = j->out_fmt->streams[j->out_video_idx];
                int64_t ts_us = (pkt->dts != AV_NOPTS_VALUE)
                    ? av_rescale_q(pkt->dts, in_v->time_base, (AVRational){1, G_USEC_PER_SEC})
                    : ((pkt->pts != AV_NOPTS_VALUE)
                       ? av_rescale_q(pkt->pts, in_v->time_base, (AVRational){1, G_USEC_PER_SEC})
                       : 0);
                if (!j->rebase_set) {
                    if (!(pkt->flags & AV_PKT_FLAG_KEY)) {
                        av_packet_unref(pkt);
                        continue;
                    }
                    j->rebase_set = TRUE;
                    j->rebase_ts_usec = ts_us;
                }
                int64_t delta = av_rescale_q(j->rebase_ts_usec,
                                             (AVRational){1, G_USEC_PER_SEC}, in_v->time_base);
                if (pkt->pts != AV_NOPTS_VALUE) pkt->pts = MAX(0, pkt->pts - delta);
                if (pkt->dts != AV_NOPTS_VALUE) pkt->dts = MAX(0, pkt->dts - delta);
                pkt->stream_index = j->out_video_idx;
                pkt->pos = -1;
                av_packet_rescale_ts(pkt, in_v->time_base, out_v->time_base);
                if (av_interleaved_write_frame(j->out_fmt, pkt) < 0) {
                    av_packet_unref(pkt);
                    break;
                }
            }
        } else if (pkt->stream_index == j->in_audio_idx && j->out_audio_idx >= 0) {
            if (!process_audio_packet(j, pkt, dec_f, out_pkt, FALSE)) {
                av_packet_unref(pkt);
                break;
            }
        }
        av_packet_unref(pkt);
    }

    if (!kajo_cast_byte_stream_is_cancelled(j->bs)) {
        if (j->venc_ctx)
            process_video_transcode(j, NULL, dec_f, out_pkt, TRUE);
        if (j->aenc_ctx)
            process_audio_packet(j, NULL, dec_f, out_pkt, TRUE);
        av_write_trailer(j->out_fmt);
        avio_flush(j->avio);
    }

done:
    av_packet_free(&pkt);
    av_packet_free(&out_pkt);
    av_frame_free(&dec_f);
    kajo_cast_byte_stream_finish(j->bs, err_msg);
    remux_job_free(j);
    return NULL;
}

KajoCastByteStream *
kajo_cast_av_start_remux(const char *path,
                         KajoCastDeliveryMode mode,
                         int audio_stream_index,
                         gint64 start_usec,
                         const KajoCastProfileCaps *caps,
                         GError **error)
{
    if (!path || !*path) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                    "Invalid media path for remux");
        return NULL;
    }

    KajoCastByteStream *bs = kajo_cast_byte_stream_new(REMUX_QUEUE_MAX_BYTES);
    RemuxJob *j = g_new0(RemuxJob, 1);
    j->path = g_strdup(path);
    j->mode = mode;
    j->caps = caps ? *caps : kajo_cast_profile_caps_for_tier(KAJO_CAST_PROFILE_MODERN_4K_HDR);
    j->req_audio_stream_idx = audio_stream_index;
    j->start_usec = MAX(0, start_usec);
    j->bs = kajo_cast_byte_stream_ref(bs);
    j->in_video_idx = -1;
    j->in_audio_idx = -1;
    j->out_video_idx = -1;
    j->out_audio_idx = -1;

    GThread *th = g_thread_new("kajo-cast-remux", remux_thread_main, j);
    g_thread_unref(th);
    return bs;
}
