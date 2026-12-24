#include "kajo_cast_av.h"
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/audio_fifo.h>
#include <libavutil/avutil.h>
#include <libavutil/channel_layout.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
#include <string.h>

#define REMUX_AVIO_BUF_BYTES (64 * 1024)
#define REMUX_QUEUE_MAX_BYTES (1024 * 1024)

typedef struct {
    char *path;
    KajoCastDeliveryMode mode;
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
    struct SwsContext *sws;
    AVFrame *vframe_yuv;
    int64_t next_video_pts;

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
    swr_free(&j->swr);
    sws_freeContext(j->sws);
    j->sws = NULL;
    if (j->afifo) {
        av_audio_fifo_free(j->afifo);
        j->afifo = NULL;
    }
    av_frame_free(&j->vframe_yuv);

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

    j->aenc_ctx->sample_rate = 48000;
    j->aenc_ctx->sample_fmt = AV_SAMPLE_FMT_FLTP;
    j->aenc_ctx->bit_rate = 192000;
    av_channel_layout_default(&j->aenc_ctx->ch_layout, 2);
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

    const AVCodec *enc = avcodec_find_encoder_by_name("libx264");
    if (!enc)
        enc = avcodec_find_encoder(AV_CODEC_ID_H264);
    if (!enc)
        return FALSE;

    j->venc_ctx = avcodec_alloc_context3(enc);
    if (!j->venc_ctx)
        return FALSE;

    j->venc_ctx->width = (j->vdec_ctx->width > 0) ? (j->vdec_ctx->width & ~1) : 1280;
    j->venc_ctx->height = (j->vdec_ctx->height > 0) ? (j->vdec_ctx->height & ~1) : 720;
    j->venc_ctx->pix_fmt = AV_PIX_FMT_YUV420P;

    AVRational fr = av_guess_frame_rate(j->in_fmt, (AVStream *)in_st, NULL);
    if (fr.num <= 0 || fr.den <= 0)
        fr = (AVRational){30, 1};
    j->venc_ctx->framerate = fr;
    j->venc_ctx->time_base = av_inv_q(fr);
    j->venc_ctx->gop_size = 60;
    j->venc_ctx->max_b_frames = 0;
    j->venc_ctx->bit_rate = 4000000;
    if (j->out_fmt->oformat->flags & AVFMT_GLOBALHEADER)
        j->venc_ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

    av_opt_set(j->venc_ctx->priv_data, "preset", "veryfast", 0);
    av_opt_set(j->venc_ctx->priv_data, "tune", "zerolatency", 0);

    if (avcodec_open2(j->venc_ctx, enc, NULL) < 0)
        return FALSE;

    j->vframe_yuv = av_frame_alloc();
    j->vframe_yuv->format = AV_PIX_FMT_YUV420P;
    j->vframe_yuv->width = j->venc_ctx->width;
    j->vframe_yuv->height = j->venc_ctx->height;
    if (av_frame_get_buffer(j->vframe_yuv, 32) < 0)
        return FALSE;

    AVStream *out_st = avformat_new_stream(j->out_fmt, NULL);
    if (!out_st || avcodec_parameters_from_context(out_st->codecpar, j->venc_ctx) < 0)
        return FALSE;
    out_st->time_base = j->venc_ctx->time_base;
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

static gboolean
process_video_transcode(RemuxJob *j, AVPacket *in_pkt, AVFrame *dec_f, AVPacket *out_pkt,
                        gboolean flush)
{
    AVStream *out_st = j->out_fmt->streams[j->out_video_idx];
    if (avcodec_send_packet(j->vdec_ctx, flush ? NULL : in_pkt) < 0 && !flush)
        return TRUE;

    while (avcodec_receive_frame(j->vdec_ctx, dec_f) >= 0) {
        j->sws = sws_getCachedContext(
            j->sws,
            dec_f->width, dec_f->height, (enum AVPixelFormat)dec_f->format,
            j->venc_ctx->width, j->venc_ctx->height, j->venc_ctx->pix_fmt,
            SWS_BILINEAR, NULL, NULL, NULL);
        if (!j->sws)
            return FALSE;
        if (av_frame_make_writable(j->vframe_yuv) < 0)
            return FALSE;

        sws_scale(j->sws, (const uint8_t *const *)dec_f->data, dec_f->linesize,
                  0, dec_f->height, j->vframe_yuv->data, j->vframe_yuv->linesize);
        j->vframe_yuv->pts = j->next_video_pts++;

        if (avcodec_send_frame(j->venc_ctx, j->vframe_yuv) < 0)
            return FALSE;
        while (avcodec_receive_packet(j->venc_ctx, out_pkt) >= 0) {
            out_pkt->stream_index = j->out_video_idx;
            av_packet_rescale_ts(out_pkt, j->venc_ctx->time_base, out_st->time_base);
            int wr = av_interleaved_write_frame(j->out_fmt, out_pkt);
            av_packet_unref(out_pkt);
            if (wr < 0)
                return FALSE;
        }
    }

    if (flush) {
        avcodec_send_frame(j->venc_ctx, NULL);
        while (avcodec_receive_packet(j->venc_ctx, out_pkt) >= 0) {
            out_pkt->stream_index = j->out_video_idx;
            av_packet_rescale_ts(out_pkt, j->venc_ctx->time_base, out_st->time_base);
            int wr = av_interleaved_write_frame(j->out_fmt, out_pkt);
            av_packet_unref(out_pkt);
            if (wr < 0)
                return FALSE;
        }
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
        if (st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO && j->in_video_idx < 0)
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
