#include "../src/cast/cast_server.h"
#include "../src/cast/castv2_channel.h"
#include "../src/cast/kajo_cast_av.h"
#include "../src/cast/kajo_cast_discovery.h"
#include "../src/cast/kajo_cast_session.h"
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libsoup/soup.h>
#include <math.h>
#include <string.h>

/* --- 1. CASTV2 Protobuf Framing --- */

static void
test_castv2_framing(void)
{
    const char *payload = "{\"type\":\"PING\",\"requestId\":7}";
    g_autoptr(GBytes) frame = castv2_pack_frame("sender-0", "receiver-0",
                                                KAJO_CAST_NS_HEARTBEAT, payload);
    g_assert_nonnull(frame);

    gsize len = 0;
    const guint8 *raw = g_bytes_get_data(frame, &len);
    g_assert_cmpuint(len, >, 4);

    guint32 be_len = 0;
    memcpy(&be_len, raw, 4);
    g_assert_cmpuint(GUINT32_FROM_BE(be_len) + 4, ==, len);

    g_autofree char *src = NULL, *dst = NULL, *ns = NULL, *body = NULL;
    gboolean ok = castv2_unpack_frame(raw, len, &src, &dst, &ns, &body);
    g_assert_true(ok);
    g_assert_cmpstr(src, ==, "sender-0");
    g_assert_cmpstr(dst, ==, "receiver-0");
    g_assert_cmpstr(ns, ==, KAJO_CAST_NS_HEARTBEAT);
    g_assert_cmpstr(body, ==, payload);

    /* Truncated / corrupt frame must fail cleanly */
    g_assert_false(castv2_unpack_frame(raw, len - 1, NULL, NULL, NULL, NULL));
    g_assert_false(castv2_unpack_frame(raw, 2, NULL, NULL, NULL, NULL));
}

/* --- 2. mDNS TXT Parsing --- */

static void
test_discovery_txt(void)
{
    const char *entries[] = {
        "id=abc123def456",
        "fn=Living Room TV",
        "md=Google TV Streamer",
        "ca=198661",
        "rs=Backdrop",
    };
    KajoCastDevice *d = g_new0(KajoCastDevice, 1);
    kajo_cast_discovery_parse_txt(d, entries, G_N_ELEMENTS(entries));

    g_assert_cmpstr(d->id, ==, "abc123def456");
    g_assert_cmpstr(d->friendly_name, ==, "Living Room TV");
    g_assert_cmpstr(d->model, ==, "Google TV Streamer");
    g_assert_cmpstr(d->status_text, ==, "Backdrop");
    g_assert_cmpuint(d->capabilities, ==, 198661u);
    g_assert_true(d->has_video);
    g_assert_true(d->has_audio);

    kajo_cast_device_free(d);
}

/* --- 3. CastServer HTTP Range, Token Auth, CORS WebVTT & ByteStream --- */

static gboolean
pump_loop_timeout(gpointer data)
{
    GMainLoop *loop = data;
    g_main_loop_quit(loop);
    return G_SOURCE_REMOVE;
}

typedef struct {
    GMainLoop *loop;
    GBytes *body;
    guint status;
    char *content_type;
    char *cors_origin;
    char *content_range;
    GError *err;
} HttpResp;

static void
on_http_done(GObject *src, GAsyncResult *res, gpointer user_data)
{
    HttpResp *r = user_data;
    SoupMessage *msg = soup_session_get_async_result_message(SOUP_SESSION(src), res);
    r->body = soup_session_send_and_read_finish(SOUP_SESSION(src), res, &r->err);
    if (msg) {
        r->status = soup_message_get_status(msg);
        SoupMessageHeaders *rh = soup_message_get_response_headers(msg);
        r->content_type = g_strdup(soup_message_headers_get_one(rh, "Content-Type"));
        r->cors_origin = g_strdup(soup_message_headers_get_one(rh, "Access-Control-Allow-Origin"));
        r->content_range = g_strdup(soup_message_headers_get_one(rh, "Content-Range"));
    }
    g_main_loop_quit(r->loop);
}

static void
http_resp_clear(HttpResp *r)
{
    g_clear_pointer(&r->body, g_bytes_unref);
    g_clear_pointer(&r->content_type, g_free);
    g_clear_pointer(&r->cors_origin, g_free);
    g_clear_pointer(&r->content_range, g_free);
    g_clear_error(&r->err);
    r->status = 0;
}

static void
http_fetch(SoupSession *session, const char *url, const char *range_hdr, HttpResp *r)
{
    http_resp_clear(r);
    g_autoptr(SoupMessage) msg = soup_message_new("GET", url);
    if (range_hdr)
        soup_message_headers_append(soup_message_get_request_headers(msg), "Range", range_hdr);
    soup_session_send_and_read_async(session, msg, G_PRIORITY_DEFAULT, NULL, on_http_done, r);
    guint tid = g_timeout_add_seconds(5, pump_loop_timeout, r->loop);
    g_main_loop_run(r->loop);
    if (g_main_context_find_source_by_id(NULL, tid))
        g_source_remove(tid);
}

typedef struct {
    KajoCastByteStream *bs;
} ProducerCtx;

static gpointer
producer_thread(gpointer data)
{
    ProducerCtx *p = data;
    const char *a = "CHUNK-ONE-";
    const char *b = "CHUNK-TWO";
    g_usleep(30000);
    g_autoptr(GBytes) ba = g_bytes_new(a, strlen(a));
    kajo_cast_byte_stream_push(p->bs, ba);
    g_usleep(20000);
    g_autoptr(GBytes) bb = g_bytes_new(b, strlen(b));
    kajo_cast_byte_stream_push(p->bs, bb);
    kajo_cast_byte_stream_finish(p->bs, NULL);
    kajo_cast_byte_stream_unref(p->bs);
    g_free(p);
    return NULL;
}

static void
test_cast_server(void)
{
    g_autofree char *tmp_dir = g_dir_make_tmp("kajo-cast-test-XXXXXX", NULL);
    g_autofree char *data_path = g_build_filename(tmp_dir, "sample.bin", NULL);
    const char *sample = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    g_assert_true(g_file_set_contents(data_path, sample, -1, NULL));

    CastServer *srv = cast_server_new();
    g_autoptr(GError) err = NULL;
    g_assert_true(cast_server_start(srv, "127.0.0.1", "127.0.0.1", &err));
    g_assert_no_error(err);

    g_autoptr(GFile) file = g_file_new_for_path(data_path);
    g_autofree char *media_url = cast_server_set_file(srv, file, "application/octet-stream");
    g_autoptr(GBytes) vtt = g_bytes_new_static("WEBVTT\n\n00:00:00.000 --> 00:00:01.000\nHi\n", 40);
    g_autofree char *sub_url = cast_server_add_subtitle(srv, 1, vtt);

    g_autoptr(SoupSession) session = soup_session_new();
    g_autoptr(GMainLoop) loop = g_main_loop_new(NULL, FALSE);
    HttpResp r = { .loop = loop };

    /* 1. Invalid token -> 403 */
    g_autofree char *bad_url = g_strdup_printf("http://127.0.0.1:%u/cast/deadbeef/media",
                                               cast_server_get_port(srv));
    http_fetch(session, bad_url, NULL, &r);
    g_assert_cmpuint(r.status, ==, 403);

    /* 2. Full file GET -> 200 */
    http_fetch(session, media_url, NULL, &r);
    g_assert_no_error(r.err);
    g_assert_cmpuint(r.status, ==, 200);
    g_assert_cmpstr(r.cors_origin, ==, "*");
    gsize blen = 0;
    const char *bdata = g_bytes_get_data(r.body, &blen);
    g_assert_cmpuint(blen, ==, strlen(sample));
    g_assert_true(memcmp(bdata, sample, blen) == 0);

    /* 3. Partial Range GET -> 206 */
    http_fetch(session, media_url, "bytes=10-15", &r);
    g_assert_no_error(r.err);
    g_assert_cmpuint(r.status, ==, 206);
    g_assert_cmpstr(r.content_range, ==, "bytes 10-15/36");
    bdata = g_bytes_get_data(r.body, &blen);
    g_assert_cmpuint(blen, ==, 6);
    g_assert_true(memcmp(bdata, "ABCDEF", 6) == 0);

    /* 4. Out-of-range -> 416 */
    http_fetch(session, media_url, "bytes=100-200", &r);
    g_assert_cmpuint(r.status, ==, 416);

    /* 5. WebVTT subtitle -> 200 + text/vtt + CORS */
    http_fetch(session, sub_url, NULL, &r);
    g_assert_no_error(r.err);
    g_assert_cmpuint(r.status, ==, 200);
    g_assert_cmpstr(r.cors_origin, ==, "*");
    g_assert_nonnull(strstr(r.content_type, "text/vtt"));

    /* 6. Peer-IP lock rejects mismatched peer */
    cast_server_set_allowed_peer(srv, "10.255.255.1");
    http_fetch(session, media_url, NULL, &r);
    g_assert_cmpuint(r.status, ==, 403);
    cast_server_set_allowed_peer(srv, "127.0.0.1");

    /* 7. Chunked KajoCastByteStream streaming */
    KajoCastByteStream *bs = kajo_cast_byte_stream_new(64 * 1024);
    g_autofree char *stream_url = cast_server_set_stream(srv, bs, "video/mp4");
    ProducerCtx *pctx = g_new0(ProducerCtx, 1);
    pctx->bs = kajo_cast_byte_stream_ref(bs);
    GThread *pth = g_thread_new("test-prod", producer_thread, pctx);

    http_fetch(session, stream_url, NULL, &r);
    g_thread_join(pth);
    g_assert_no_error(r.err);
    g_assert_cmpuint(r.status, ==, 200);
    bdata = g_bytes_get_data(r.body, &blen);
    g_assert_cmpuint(blen, ==, strlen("CHUNK-ONE-CHUNK-TWO"));
    g_assert_true(memcmp(bdata, "CHUNK-ONE-CHUNK-TWO", blen) == 0);

    kajo_cast_byte_stream_unref(bs);

    /* 8. Multi-chunk (> 256 KB, > 4 x 64 KB chunks) Direct Play + mid-file Range */
    const gsize big_len = 300u * 1024u;
    g_autofree guint8 *big_buf = g_malloc(big_len);
    for (gsize i = 0; i < big_len; i++)
        big_buf[i] = (guint8)((i * 31u + 17u) & 0xffu);
    g_autofree char *big_path = g_build_filename(tmp_dir, "big.mp4", NULL);
    g_assert_true(g_file_set_contents(big_path, (const char *)big_buf, (gssize)big_len, NULL));
    g_autoptr(GFile) big_file = g_file_new_for_path(big_path);
    g_autofree char *big_url = cast_server_set_file(srv, big_file, "video/mp4");

    http_fetch(session, big_url, NULL, &r);
    g_assert_no_error(r.err);
    g_assert_cmpuint(r.status, ==, 200);
    bdata = g_bytes_get_data(r.body, &blen);
    g_assert_cmpuint(blen, ==, big_len);
    g_assert_true(memcmp(bdata, big_buf, big_len) == 0);

    http_fetch(session, big_url, "bytes=70000-210000", &r);
    g_assert_no_error(r.err);
    g_assert_cmpuint(r.status, ==, 206);
    g_assert_cmpstr(r.content_range, ==, "bytes 70000-210000/307200");
    bdata = g_bytes_get_data(r.body, &blen);
    g_assert_cmpuint(blen, ==, 140001u);
    g_assert_true(memcmp(bdata, big_buf + 70000u, 140001u) == 0);

    http_resp_clear(&r);
    cast_server_free(srv);
    g_unlink(big_path);
    g_unlink(data_path);
    g_rmdir(tmp_dir);
}

/* --- 4. In-Process AV: SRT/ASS -> VTT, Synthetic Probe & fMP4 Remux --- */

static void
test_av_sub_conversion(void)
{
    const char *srt = "1\r\n00:01:02,345 --> 00:01:05,678\r\nHello world\r\n\r\n";
    g_autoptr(GBytes) vtt1 = kajo_cast_av_text_to_vtt(srt, "srt");
    g_assert_nonnull(vtt1);
    const char *s1 = g_bytes_get_data(vtt1, NULL);
    g_assert_true(g_str_has_prefix(s1, "WEBVTT"));
    g_assert_nonnull(strstr(s1, "00:01:02.345 --> 00:01:05.678"));
    g_assert_nonnull(strstr(s1, "Hello world"));

    const char *ass =
        "[Events]\n"
        "Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n"
        "Dialogue: 0,0:00:01.50,0:00:04.25,Default,,0,0,0,,{\\i1}Line 1\\NLine 2, ok{\\i0}\n";
    g_autoptr(GBytes) vtt2 = kajo_cast_av_text_to_vtt(ass, "ass");
    g_assert_nonnull(vtt2);
    const char *s2 = g_bytes_get_data(vtt2, NULL);
    g_assert_nonnull(strstr(s2, "00:00:01.500 --> 00:00:04.250"));
    g_assert_nonnull(strstr(s2, "Line 1\nLine 2, ok"));
    g_assert_null(strstr(s2, "{\\i1}"));
}

/* Generate a tiny 0.5s audio-only WAV (PCM) and wrap/probe + remux it in-process. */
static gboolean
write_synthetic_audio_file(const char *path, enum AVCodecID codec_id, const char *fmt_name)
{
    AVFormatContext *fmt = NULL;
    if (avformat_alloc_output_context2(&fmt, NULL, fmt_name, path) < 0 || !fmt)
        return FALSE;

    const AVCodec *enc = avcodec_find_encoder(codec_id);
    if (!enc) {
        avformat_free_context(fmt);
        return FALSE;
    }

    AVCodecContext *ctx = avcodec_alloc_context3(enc);
    ctx->sample_rate = 48000;
    ctx->sample_fmt = (codec_id == AV_CODEC_ID_AC3) ? AV_SAMPLE_FMT_FLTP : AV_SAMPLE_FMT_S16;
    ctx->bit_rate = 128000;
    av_channel_layout_default(&ctx->ch_layout, 2);
    ctx->time_base = (AVRational){1, 48000};
    if (fmt->oformat->flags & AVFMT_GLOBALHEADER)
        ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

    if (avcodec_open2(ctx, enc, NULL) < 0) {
        avcodec_free_context(&ctx);
        avformat_free_context(fmt);
        return FALSE;
    }

    AVStream *st = avformat_new_stream(fmt, NULL);
    avcodec_parameters_from_context(st->codecpar, ctx);
    st->time_base = ctx->time_base;

    if (avio_open(&fmt->pb, path, AVIO_FLAG_WRITE) < 0 ||
        avformat_write_header(fmt, NULL) < 0) {
        avcodec_free_context(&ctx);
        avformat_free_context(fmt);
        return FALSE;
    }

    int fsz = ctx->frame_size > 0 ? ctx->frame_size : 1024;
    AVPacket *pkt = av_packet_alloc();
    int64_t pts = 0;

    for (int i = 0; i < 12; i++) {
        AVFrame *f = av_frame_alloc();
        f->nb_samples = fsz;
        f->format = ctx->sample_fmt;
        f->sample_rate = 48000;
        av_channel_layout_copy(&f->ch_layout, &ctx->ch_layout);
        av_frame_get_buffer(f, 0);
        for (int ch = 0; ch < 2; ch++) {
            for (int n = 0; n < fsz; n++) {
                float val = 0.25f * sinf(2.0f * (float)G_PI * 440.0f * (float)(pts + n) / 48000.0f);
                if (ctx->sample_fmt == AV_SAMPLE_FMT_FLTP)
                    ((float *)f->data[ch])[n] = val;
                else
                    ((int16_t *)f->data[0])[n * 2 + ch] = (int16_t)(val * 32767.0f);
            }
        }
        f->pts = pts;
        pts += fsz;
        avcodec_send_frame(ctx, f);
        av_frame_free(&f);
        while (avcodec_receive_packet(ctx, pkt) >= 0) {
            pkt->stream_index = st->index;
            av_packet_rescale_ts(pkt, ctx->time_base, st->time_base);
            av_interleaved_write_frame(fmt, pkt);
            av_packet_unref(pkt);
        }
    }
    avcodec_send_frame(ctx, NULL);
    while (avcodec_receive_packet(ctx, pkt) >= 0) {
        pkt->stream_index = st->index;
        av_packet_rescale_ts(pkt, ctx->time_base, st->time_base);
        av_interleaved_write_frame(fmt, pkt);
        av_packet_unref(pkt);
    }

    av_write_trailer(fmt);
    avio_closep(&fmt->pb);
    av_packet_free(&pkt);
    avcodec_free_context(&ctx);
    avformat_free_context(fmt);
    return TRUE;
}

static void
test_av_probe_and_remux(void)
{
    g_autofree char *tmp_dir = g_dir_make_tmp("kajo-cast-av-XXXXXX", NULL);
    g_autofree char *wav_path = g_build_filename(tmp_dir, "direct.wav", NULL);
    g_autofree char *ac3_path = g_build_filename(tmp_dir, "remux.mkv", NULL);

    g_assert_true(write_synthetic_audio_file(wav_path, AV_CODEC_ID_PCM_S16LE, "wav"));
    g_autoptr(GError) err = NULL;
    KajoCastMediaInfo *wav_info = kajo_cast_av_probe_file(wav_path, NULL, &err);
    g_assert_no_error(err);
    g_assert_nonnull(wav_info);
    g_assert_cmpint(wav_info->mode, ==, KAJO_CAST_DELIVERY_DIRECT);
    g_assert_true(wav_info->has_audio);
    g_assert_false(wav_info->has_video);
    kajo_cast_media_info_free(wav_info);

    /* AC-3 inside MKV -> must classify as REMUX_AUDIO and produce valid fMP4 bytes */
    if (write_synthetic_audio_file(ac3_path, AV_CODEC_ID_AC3, "matroska")) {
        KajoCastMediaInfo *ac3_info = kajo_cast_av_probe_file(ac3_path, NULL, &err);
        g_assert_no_error(err);
        g_assert_nonnull(ac3_info);
        g_assert_cmpint(ac3_info->mode, ==, KAJO_CAST_DELIVERY_REMUX_AUDIO);
        kajo_cast_media_info_free(ac3_info);

        KajoCastByteStream *bs = kajo_cast_av_start_remux(
            ac3_path, KAJO_CAST_DELIVERY_REMUX_AUDIO, -1, 0, &err);
        g_assert_no_error(err);
        g_assert_nonnull(bs);

        g_autoptr(GByteArray) collected = g_byte_array_new();
        gint64 deadline = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
        gboolean eof = FALSE;
        while (!eof && g_get_monotonic_time() < deadline) {
            GBytes *chunk = NULL;
            g_autofree char *berr = NULL;
            if (kajo_cast_byte_stream_try_pop(bs, &chunk, &eof, &berr)) {
                gsize cl = 0;
                const guint8 *cd = g_bytes_get_data(chunk, &cl);
                g_byte_array_append(collected, cd, (guint)cl);
                g_bytes_unref(chunk);
            } else if (!eof) {
                g_assert_null(berr);
                g_usleep(10000);
            }
        }
        g_assert_true(eof);
        g_assert_cmpuint(collected->len, >, 128);
        /* Verify fragmented MP4 starts with 'ftyp' box */
        g_assert_true(memcmp(collected->data + 4, "ftyp", 4) == 0);
        kajo_cast_byte_stream_unref(bs);
    }

    g_unlink(wav_path);
    g_unlink(ac3_path);
    g_rmdir(tmp_dir);
}

/* --- 5. End-to-End Mock TLS Castv2 Receiver + KajoCastSession --- */

typedef struct {
    GSocketService *svc;
    GTlsCertificate *cert;
    GMainLoop *loop;
    gboolean saw_connect;
    gboolean saw_launch;
    gboolean saw_load;
    gboolean saw_pause;
    gboolean saw_seek;
    gboolean saw_volume;
    gboolean saw_edit_tracks;
    gboolean saw_stop;
    gboolean got_eof;
    gboolean got_ready;
    guint16 port;
    GInputStream *in;
    GOutputStream *out;
    GIOStream *tls_stream;
    guint8 hdr[4];
    guint8 *body;
    guint32 body_len;
    GCancellable *cancel;
} MockReceiver;

static void mock_read_hdr(MockReceiver *m);

static void
mock_send(MockReceiver *m, const char *src, const char *ns, const char *payload)
{
    if (!m->out || g_cancellable_is_cancelled(m->cancel))
        return;
    g_autoptr(GBytes) f = castv2_pack_frame(src, "sender-0", ns, payload);
    gsize len = 0;
    const guint8 *data = g_bytes_get_data(f, &len);
    gsize written = 0;
    g_output_stream_write_all(m->out, data, len, &written, m->cancel, NULL);
}

static void
mock_handle_msg(MockReceiver *m, const char *dst, const char *ns, const char *payload)
{
    g_autoptr(JsonParser) p = json_parser_new();
    if (!json_parser_load_from_data(p, payload, -1, NULL))
        return;
    JsonObject *o = json_node_get_object(json_parser_get_root(p));
    const char *type = json_object_get_string_member_with_default(o, "type", "");

    if (g_strcmp0(ns, KAJO_CAST_NS_CONNECTION) == 0 && g_strcmp0(type, "CONNECT") == 0) {
        if (g_strcmp0(dst, "receiver-0") == 0)
            m->saw_connect = TRUE;
    } else if (g_strcmp0(ns, KAJO_CAST_NS_RECEIVER) == 0) {
        if (g_strcmp0(type, "LAUNCH") == 0) {
            m->saw_launch = TRUE;
            mock_send(m, "receiver-0", KAJO_CAST_NS_RECEIVER,
                      "{\"type\":\"RECEIVER_STATUS\",\"status\":{"
                      "\"volume\":{\"level\":0.75,\"muted\":false},"
                      "\"applications\":[{\"appId\":\"CC1AD845\",\"sessionId\":\"sess-1\","
                      "\"transportId\":\"tr-1\"}]}}");
        } else if (g_strcmp0(type, "SET_VOLUME") == 0) {
            m->saw_volume = TRUE;
        }
    } else if (g_strcmp0(ns, KAJO_CAST_NS_MEDIA) == 0) {
        if (g_strcmp0(type, "LOAD") == 0) {
            m->saw_load = TRUE;
            mock_send(m, "tr-1", KAJO_CAST_NS_MEDIA,
                      "{\"type\":\"MEDIA_STATUS\",\"status\":[{\"mediaSessionId\":42,"
                      "\"playerState\":\"PLAYING\",\"currentTime\":1.5,"
                      "\"media\":{\"duration\":60.0}}]}");
        } else if (g_strcmp0(type, "PAUSE") == 0) {
            m->saw_pause = TRUE;
            mock_send(m, "tr-1", KAJO_CAST_NS_MEDIA,
                      "{\"type\":\"MEDIA_STATUS\",\"status\":[{\"mediaSessionId\":42,"
                      "\"playerState\":\"PAUSED\",\"currentTime\":2.0}]}");
        } else if (g_strcmp0(type, "SEEK") == 0) {
            m->saw_seek = TRUE;
        } else if (g_strcmp0(type, "EDIT_TRACKS_INFO") == 0) {
            m->saw_edit_tracks = TRUE;
            mock_send(m, "tr-1", KAJO_CAST_NS_MEDIA,
                      "{\"type\":\"MEDIA_STATUS\",\"status\":[{\"mediaSessionId\":42,"
                      "\"playerState\":\"IDLE\",\"idleReason\":\"FINISHED\"}]}");
        } else if (g_strcmp0(type, "STOP") == 0) {
            m->saw_stop = TRUE;
            g_main_loop_quit(m->loop);
        }
    }
}

static void
on_mock_body(GObject *src, GAsyncResult *res, gpointer user_data)
{
    MockReceiver *m = user_data;
    g_autoptr(GError) err = NULL;
    gsize n = 0;
    if (!g_input_stream_read_all_finish(G_INPUT_STREAM(src), res, &n, &err) ||
        n != m->body_len || g_cancellable_is_cancelled(m->cancel)) {
        g_clear_pointer(&m->body, g_free);
        return;
    }

    g_autofree guint8 *full = g_malloc(4 + m->body_len);
    memcpy(full, m->hdr, 4);
    memcpy(full + 4, m->body, m->body_len);
    g_clear_pointer(&m->body, g_free);

    g_autofree char *s = NULL, *d = NULL, *ns = NULL, *pl = NULL;
    if (castv2_unpack_frame(full, 4 + m->body_len, &s, &d, &ns, &pl))
        mock_handle_msg(m, d, ns, pl);

    mock_read_hdr(m);
}

static void
on_mock_hdr(GObject *src, GAsyncResult *res, gpointer user_data)
{
    MockReceiver *m = user_data;
    g_autoptr(GError) err = NULL;
    gsize n = 0;
    if (!g_input_stream_read_all_finish(G_INPUT_STREAM(src), res, &n, &err) ||
        n != 4 || g_cancellable_is_cancelled(m->cancel))
        return;

    guint32 be = 0;
    memcpy(&be, m->hdr, 4);
    m->body_len = GUINT32_FROM_BE(be);
    if (m->body_len == 0 || m->body_len > 65536)
        return;
    m->body = g_malloc(m->body_len);
    g_input_stream_read_all_async(m->in, m->body, m->body_len, G_PRIORITY_DEFAULT,
                                  m->cancel, on_mock_body, m);
}

static void
mock_read_hdr(MockReceiver *m)
{
    g_input_stream_read_all_async(m->in, m->hdr, 4, G_PRIORITY_DEFAULT,
                                  m->cancel, on_mock_hdr, m);
}

static void
on_mock_tls_handshake(GObject *src, GAsyncResult *res, gpointer user_data)
{
    MockReceiver *m = user_data;
    if (!g_tls_connection_handshake_finish(G_TLS_CONNECTION(src), res, NULL))
        return;
    m->in = g_io_stream_get_input_stream(m->tls_stream);
    m->out = g_io_stream_get_output_stream(m->tls_stream);
    mock_read_hdr(m);
}

static gboolean
on_mock_incoming(GSocketService *svc G_GNUC_UNUSED,
                 GSocketConnection *conn,
                 GObject *source_object G_GNUC_UNUSED,
                 gpointer user_data)
{
    MockReceiver *m = user_data;
    g_autoptr(GError) err = NULL;
    m->tls_stream = g_tls_server_connection_new(G_IO_STREAM(conn), m->cert, &err);
    g_assert_no_error(err);
    g_tls_connection_handshake_async(G_TLS_CONNECTION(m->tls_stream), G_PRIORITY_DEFAULT,
                                     m->cancel, on_mock_tls_handshake, m);
    return TRUE;
}

typedef struct {
    MockReceiver *m;
    KajoCastSession *sess;
} SessionTestCtx;

static void
on_session_state(const KajoCastState *st, KajoCastDirtyFlags dirty, gpointer user_data)
{
    SessionTestCtx *ctx = user_data;
    if ((dirty & KAJO_CAST_DIRTY_PLAYBACK) && st->player_state == KAJO_CAST_PLAYER_PLAYING) {
        ctx->m->got_ready = TRUE;
        kajo_cast_session_set_playing(ctx->sess, FALSE);
        kajo_cast_session_seek_usec(ctx->sess, 12 * G_USEC_PER_SEC);
        kajo_cast_session_set_volume(ctx->sess, 0.5);
        kajo_cast_session_set_sub_track(ctx->sess, 1);
    }
    if (dirty & KAJO_CAST_DIRTY_EOF) {
        ctx->m->got_eof = TRUE;
        g_main_loop_quit(ctx->m->loop);
    }
}

static void
test_session_tls_mock(void)
{
    g_autofree char *tmp_dir = g_dir_make_tmp("kajo-cast-tls-XXXXXX", NULL);
    g_autofree char *cert_path = g_build_filename(tmp_dir, "cert.pem", NULL);
    g_autofree char *key_path = g_build_filename(tmp_dir, "key.pem", NULL);

    /* Generate ephemeral self-signed cert in temp dir for TLS mock server */
    g_autofree char *cmd_out = NULL;
    int exit_status = 0;
    const char *argv[] = {
        "openssl", "req", "-x509", "-newkey", "rsa:2048",
        "-keyout", key_path, "-out", cert_path,
        "-days", "1", "-nodes", "-subj", "/CN=localhost", NULL
    };
    gboolean gen_ok = g_spawn_sync(NULL, (char **)argv, NULL, G_SPAWN_SEARCH_PATH |
                                   G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL,
                                   &cmd_out, NULL, &exit_status, NULL);
    if (!gen_ok || exit_status != 0) {
        g_test_skip("openssl unavailable for mock TLS cert generation");
        g_rmdir(tmp_dir);
        return;
    }

    g_autoptr(GError) err = NULL;
    GTlsCertificate *cert = g_tls_certificate_new_from_files(cert_path, key_path, &err);
    g_assert_no_error(err);

    MockReceiver m = { 0 };
    m.cert = cert;
    m.cancel = g_cancellable_new();
    m.loop = g_main_loop_new(NULL, FALSE);
    m.svc = g_socket_service_new();

    g_autoptr(GInetAddress) lo = g_inet_address_new_loopback(G_SOCKET_FAMILY_IPV4);
    g_autoptr(GSocketAddress) saddr = g_inet_socket_address_new(lo, 0);
    g_autoptr(GSocketAddress) eff = NULL;
    g_assert_true(g_socket_listener_add_address(G_SOCKET_LISTENER(m.svc), saddr,
                                                G_SOCKET_TYPE_STREAM, G_SOCKET_PROTOCOL_TCP,
                                                NULL, &eff, &err));
    m.port = g_inet_socket_address_get_port(G_INET_SOCKET_ADDRESS(eff));
    g_signal_connect(m.svc, "incoming", G_CALLBACK(on_mock_incoming), &m);
    g_socket_service_start(m.svc);

    SessionTestCtx ctx = { .m = &m };
    KajoCastSession *sess = kajo_cast_session_new(on_session_state, &ctx);
    ctx.sess = sess;
    kajo_cast_session_set_test_bind_loopback(sess, TRUE);

    KajoCastDevice dev = {
        .id = "mock-1",
        .friendly_name = "Mock Google TV Streamer",
        .host = "127.0.0.1",
        .port = m.port,
        .has_video = TRUE,
    };
    kajo_cast_session_connect(sess, &dev);

    KajoCastSource *src = kajo_cast_source_new_remote_url(
        "http://127.0.0.1/video.mp4", "video/mp4", "Test Clip", "Subtitle");
    g_assert_true(kajo_cast_session_load(sess, src, 0));
    kajo_cast_source_free(src);

    guint tid = g_timeout_add_seconds(5, pump_loop_timeout, m.loop);
    g_main_loop_run(m.loop);
    if (g_main_context_find_source_by_id(NULL, tid))
        g_source_remove(tid);

    kajo_cast_session_disconnect(sess, TRUE);
    guint stop_tid = g_timeout_add_seconds(2, pump_loop_timeout, m.loop);
    g_main_loop_run(m.loop);
    if (g_main_context_find_source_by_id(NULL, stop_tid))
        g_source_remove(stop_tid);

    g_assert_true(m.saw_connect);
    g_assert_true(m.saw_launch);
    g_assert_true(m.saw_load);
    g_assert_true(m.got_ready);
    g_assert_true(m.saw_pause);
    g_assert_true(m.saw_seek);
    g_assert_true(m.saw_volume);
    g_assert_true(m.saw_edit_tracks);
    g_assert_true(m.got_eof);
    g_assert_true(m.saw_stop);

    g_cancellable_cancel(m.cancel);
    kajo_cast_session_free(sess);
    g_socket_service_stop(m.svc);
    g_clear_object(&m.svc);
    g_clear_object(&m.tls_stream);
    g_clear_object(&m.cancel);
    g_clear_object(&m.cert);
    g_clear_pointer(&m.body, g_free);
    g_main_loop_unref(m.loop);

    g_unlink(cert_path);
    g_unlink(key_path);
    g_rmdir(tmp_dir);
}

int
main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/cast/castv2-framing", test_castv2_framing);
    g_test_add_func("/cast/discovery-txt", test_discovery_txt);
    g_test_add_func("/cast/server-http-range-and-stream", test_cast_server);
    g_test_add_func("/cast/av-sub-conversion", test_av_sub_conversion);
    g_test_add_func("/cast/av-probe-and-remux", test_av_probe_and_remux);
    g_test_add_func("/cast/session-tls-mock", test_session_tls_mock);
    return g_test_run();
}
