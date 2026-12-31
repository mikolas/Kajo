#include "castv2_channel.h"
#include "cast_channel.pb-c.h"
#include <string.h>

#define CASTV2_SENDER_ID "sender-0"
#define CASTV2_RECEIVER_ID "receiver-0"
#define CASTV2_MAX_FRAME_BYTES (256u * 1024u)
#define CASTV2_HEARTBEAT_INTERVAL_SEC 5
#define CASTV2_HEARTBEAT_TIMEOUT_USEC (15 * G_USEC_PER_SEC)

static gboolean
cast_debug_enabled(void)
{
    const char *v = g_getenv("KAJO_CAST_DEBUG");
    return v && v[0] != '\0';
}

GBytes *
castv2_pack_frame(const char *source_id,
                  const char *destination_id,
                  const char *ns,
                  const char *payload_utf8)
{
    if (!source_id || !destination_id || !ns || !payload_utf8)
        return NULL;

    Extensions__Api__CastChannel__CastMessage msg =
        EXTENSIONS__API__CAST_CHANNEL__CAST_MESSAGE__INIT;
    msg.protocol_version = EXTENSIONS__API__CAST_CHANNEL__CAST_MESSAGE__PROTOCOL_VERSION__CASTV2_1_0;
    msg.source_id = (char *)source_id;
    msg.destination_id = (char *)destination_id;
    msg.namespace_ = (char *)ns;
    msg.payload_type = EXTENSIONS__API__CAST_CHANNEL__CAST_MESSAGE__PAYLOAD_TYPE__STRING;
    msg.payload_utf8 = (char *)payload_utf8;

    size_t body_len = extensions__api__cast_channel__cast_message__get_packed_size(&msg);
    if (body_len == 0 || body_len > CASTV2_MAX_FRAME_BYTES)
        return NULL;

    guint8 *buf = g_malloc(4 + body_len);
    guint32 be_len = GUINT32_TO_BE((guint32)body_len);
    memcpy(buf, &be_len, 4);
    extensions__api__cast_channel__cast_message__pack(&msg, buf + 4);
    return g_bytes_new_take(buf, 4 + body_len);
}

gboolean
castv2_unpack_frame(const guint8 *data,
                    gsize len,
                    char **out_source,
                    char **out_dest,
                    char **out_ns,
                    char **out_payload_utf8)
{
    if (out_source)       *out_source = NULL;
    if (out_dest)         *out_dest = NULL;
    if (out_ns)           *out_ns = NULL;
    if (out_payload_utf8) *out_payload_utf8 = NULL;

    if (!data || len < 4)
        return FALSE;

    guint32 be_len = 0;
    memcpy(&be_len, data, 4);
    guint32 body_len = GUINT32_FROM_BE(be_len);
    if (body_len == 0 || body_len > CASTV2_MAX_FRAME_BYTES || (gsize)body_len + 4 != len)
        return FALSE;

    Extensions__Api__CastChannel__CastMessage *msg =
        extensions__api__cast_channel__cast_message__unpack(NULL, body_len, data + 4);
    if (!msg)
        return FALSE;

    gboolean ok = (msg->payload_type ==
                   EXTENSIONS__API__CAST_CHANNEL__CAST_MESSAGE__PAYLOAD_TYPE__STRING &&
                   msg->source_id && msg->destination_id && msg->namespace_ && msg->payload_utf8);
    if (ok) {
        if (out_source)       *out_source = g_strdup(msg->source_id);
        if (out_dest)         *out_dest = g_strdup(msg->destination_id);
        if (out_ns)           *out_ns = g_strdup(msg->namespace_);
        if (out_payload_utf8) *out_payload_utf8 = g_strdup(msg->payload_utf8);
    }

    extensions__api__cast_channel__cast_message__free_unpacked(msg, NULL);
    return ok;
}

/* --- Castv2Channel --- */

struct _Castv2Channel {
    Castv2ChannelCallbacks cbs;
    gpointer user_data;

    GCancellable *cancellable;
    GSocketConnection *conn;
    GInputStream *in;
    GOutputStream *out;

    gboolean connected;
    gboolean writing;
    gboolean closing_after_flush;
    GQueue write_queue; /* GBytes* */

    guint8 hdr_buf[4];
    guint8 *body_buf;
    guint32 body_len;

    guint heartbeat_timer_id;
    gint64 last_rx_usec;
    int next_req_id;
};

static gboolean
on_accept_certificate(GTlsConnection *conn G_GNUC_UNUSED,
                      GTlsCertificate *peer_cert G_GNUC_UNUSED,
                      GTlsCertificateFlags errors G_GNUC_UNUSED,
                      gpointer user_data G_GNUC_UNUSED)
{
    /* Google Cast devices use self-signed device certificates on LAN port 8009. */
    return TRUE;
}

static void
clear_write_queue(Castv2Channel *ch)
{
    GBytes *b;
    while ((b = g_queue_pop_head(&ch->write_queue)) != NULL)
        g_bytes_unref(b);
}

static void
fail_and_close(Castv2Channel *ch, const char *err_msg, gboolean notify)
{
    gboolean was_active = (ch->connected || ch->conn != NULL || ch->cancellable != NULL);
    if (ch->heartbeat_timer_id > 0) {
        g_source_remove(ch->heartbeat_timer_id);
        ch->heartbeat_timer_id = 0;
    }
    if (ch->cancellable) {
        g_cancellable_cancel(ch->cancellable);
        g_clear_object(&ch->cancellable);
    }
    clear_write_queue(ch);
    ch->writing = FALSE;
    ch->closing_after_flush = FALSE;
    ch->connected = FALSE;
    g_clear_pointer(&ch->body_buf, g_free);
    ch->body_len = 0;
    ch->in = NULL;
    ch->out = NULL;
    if (ch->conn) {
        g_io_stream_close(G_IO_STREAM(ch->conn), NULL, NULL);
        g_clear_object(&ch->conn);
    }

    if (notify && was_active && ch->cbs.on_disconnected)
        ch->cbs.on_disconnected(err_msg, ch->user_data);
}

static void pump_writes(Castv2Channel *ch);

typedef struct {
    Castv2Channel *ch;
    GCancellable *cancel;
    GBytes *frame;
} IoCtx;

static void
io_ctx_free(IoCtx *ctx)
{
    g_clear_object(&ctx->cancel);
    g_clear_pointer(&ctx->frame, g_bytes_unref);
    g_free(ctx);
}

static void
on_write_done(GObject *src, GAsyncResult *res, gpointer user_data)
{
    IoCtx *ctx = user_data;
    Castv2Channel *ch = ctx->ch;
    g_autoptr(GError) err = NULL;
    gsize written = 0;
    gboolean ok = g_output_stream_write_all_finish(G_OUTPUT_STREAM(src), res, &written, &err);
    gboolean cancelled = g_cancellable_is_cancelled(ctx->cancel);
    io_ctx_free(ctx);

    if (cancelled || (err && g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)))
        return;

    ch->writing = FALSE;
    if (!ok) {
        fail_and_close(ch, err ? err->message : "Cast write failed", TRUE);
        return;
    }
    if (ch->closing_after_flush && g_queue_is_empty(&ch->write_queue)) {
        fail_and_close(ch, NULL, FALSE);
        return;
    }
    pump_writes(ch);
}

static void
pump_writes(Castv2Channel *ch)
{
    if (!ch->connected || ch->writing || !ch->out || !ch->cancellable)
        return;

    GBytes *frame = g_queue_pop_head(&ch->write_queue);
    if (!frame)
        return;

    ch->writing = TRUE;
    gsize len = 0;
    const guint8 *data = g_bytes_get_data(frame, &len);

    IoCtx *ctx = g_new0(IoCtx, 1);
    ctx->ch = ch;
    ctx->cancel = g_object_ref(ch->cancellable);
    ctx->frame = frame;

    g_output_stream_write_all_async(ch->out, data, len, G_PRIORITY_DEFAULT,
                                    ch->cancellable, on_write_done, ctx);
}

static gboolean
enqueue_frame(Castv2Channel *ch, GBytes *frame)
{
    if (!ch || !ch->connected || !frame) {
        if (frame) g_bytes_unref(frame);
        return FALSE;
    }
    g_queue_push_tail(&ch->write_queue, frame);
    pump_writes(ch);
    return TRUE;
}

static void read_header_async(Castv2Channel *ch);

static void
handle_incoming_message(Castv2Channel *ch,
                        const char *source_id,
                        const char *ns,
                        const char *payload_utf8)
{
    ch->last_rx_usec = g_get_monotonic_time();

    g_autoptr(JsonParser) parser = json_parser_new();
    if (!json_parser_load_from_data(parser, payload_utf8, -1, NULL))
        return;

    JsonNode *root = json_parser_get_root(parser);
    if (!root || !JSON_NODE_HOLDS_OBJECT(root))
        return;

    JsonObject *obj = json_node_get_object(root);
    const char *type = json_object_get_string_member_with_default(obj, "type", "");

    if (g_strcmp0(ns, KAJO_CAST_NS_HEARTBEAT) == 0) {
        if (g_strcmp0(type, "PING") == 0) {
            g_autoptr(JsonObject) pong = json_object_new();
            json_object_set_string_member(pong, "type", "PONG");
            castv2_channel_send_json(ch, source_id ? source_id : CASTV2_RECEIVER_ID,
                                     KAJO_CAST_NS_HEARTBEAT, pong);
        }
        return;
    }

    if (cast_debug_enabled())
        g_printerr("[kajo-cast] RX [%s] %s\n", ns ? ns : "?", payload_utf8);

    if (g_strcmp0(ns, KAJO_CAST_NS_CONNECTION) == 0 && g_strcmp0(type, "CLOSE") == 0) {
        if (g_strcmp0(source_id, CASTV2_RECEIVER_ID) == 0) {
            fail_and_close(ch, "Cast receiver closed connection", TRUE);
            return;
        }
    }

    if (ch->cbs.on_message)
        ch->cbs.on_message(source_id, ns, obj, ch->user_data);
}

static void
on_read_body_done(GObject *src, GAsyncResult *res, gpointer user_data)
{
    IoCtx *ctx = user_data;
    Castv2Channel *ch = ctx->ch;
    g_autoptr(GError) err = NULL;
    gsize read_n = 0;
    gboolean ok = g_input_stream_read_all_finish(G_INPUT_STREAM(src), res, &read_n, &err);
    gboolean cancelled = g_cancellable_is_cancelled(ctx->cancel);
    io_ctx_free(ctx);

    if (cancelled || (err && g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)))
        return;

    if (!ok || read_n != ch->body_len) {
        fail_and_close(ch, err ? err->message : "Cast connection closed", TRUE);
        return;
    }

    g_autofree guint8 *full = g_malloc(4 + ch->body_len);
    memcpy(full, ch->hdr_buf, 4);
    memcpy(full + 4, ch->body_buf, ch->body_len);
    g_clear_pointer(&ch->body_buf, g_free);
    guint32 frame_len = 4 + ch->body_len;
    ch->body_len = 0;

    g_autofree char *source_id = NULL;
    g_autofree char *dest_id = NULL;
    g_autofree char *ns = NULL;
    g_autofree char *payload = NULL;
    if (castv2_unpack_frame(full, frame_len, &source_id, &dest_id, &ns, &payload))
        handle_incoming_message(ch, source_id, ns, payload);

    if (ch->connected && ch->cancellable)
        read_header_async(ch);
}

static void
on_read_hdr_done(GObject *src, GAsyncResult *res, gpointer user_data)
{
    IoCtx *ctx = user_data;
    Castv2Channel *ch = ctx->ch;
    g_autoptr(GError) err = NULL;
    gsize read_n = 0;
    gboolean ok = g_input_stream_read_all_finish(G_INPUT_STREAM(src), res, &read_n, &err);
    gboolean cancelled = g_cancellable_is_cancelled(ctx->cancel);
    io_ctx_free(ctx);

    if (cancelled || (err && g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)))
        return;

    if (!ok || read_n != 4) {
        fail_and_close(ch, err ? err->message : "Cast connection closed", TRUE);
        return;
    }

    guint32 be_len = 0;
    memcpy(&be_len, ch->hdr_buf, 4);
    guint32 len = GUINT32_FROM_BE(be_len);
    if (len == 0 || len > CASTV2_MAX_FRAME_BYTES) {
        fail_and_close(ch, "Invalid Cast frame length", TRUE);
        return;
    }

    ch->body_len = len;
    ch->body_buf = g_malloc(len);

    IoCtx *bctx = g_new0(IoCtx, 1);
    bctx->ch = ch;
    bctx->cancel = g_object_ref(ch->cancellable);
    g_input_stream_read_all_async(ch->in, ch->body_buf, ch->body_len, G_PRIORITY_DEFAULT,
                                  ch->cancellable, on_read_body_done, bctx);
}

static void
read_header_async(Castv2Channel *ch)
{
    if (!ch->connected || !ch->in || !ch->cancellable)
        return;
    IoCtx *ctx = g_new0(IoCtx, 1);
    ctx->ch = ch;
    ctx->cancel = g_object_ref(ch->cancellable);
    g_input_stream_read_all_async(ch->in, ch->hdr_buf, 4, G_PRIORITY_DEFAULT,
                                  ch->cancellable, on_read_hdr_done, ctx);
}

static gboolean
on_heartbeat_tick(gpointer user_data)
{
    Castv2Channel *ch = user_data;
    if (!ch->connected) {
        ch->heartbeat_timer_id = 0;
        return G_SOURCE_REMOVE;
    }

    gint64 idle = g_get_monotonic_time() - ch->last_rx_usec;
    if (idle > CASTV2_HEARTBEAT_TIMEOUT_USEC) {
        ch->heartbeat_timer_id = 0;
        fail_and_close(ch, "Cast heartbeat timed out", TRUE);
        return G_SOURCE_REMOVE;
    }

    g_autoptr(JsonObject) ping = json_object_new();
    json_object_set_string_member(ping, "type", "PING");
    castv2_channel_send_json(ch, CASTV2_RECEIVER_ID, KAJO_CAST_NS_HEARTBEAT, ping);
    return G_SOURCE_CONTINUE;
}

static char *
addr_to_ip_string(GSocketAddress *addr)
{
    if (!G_IS_INET_SOCKET_ADDRESS(addr))
        return NULL;
    GInetAddress *ia = g_inet_socket_address_get_address(G_INET_SOCKET_ADDRESS(addr));
    return ia ? g_inet_address_to_string(ia) : NULL;
}

static void
on_tls_event(GSocketClient *client G_GNUC_UNUSED,
             GSocketClientEvent event,
             GSocketConnectable *connectable G_GNUC_UNUSED,
             GIOStream *connection,
             gpointer user_data G_GNUC_UNUSED)
{
    if (event == G_SOCKET_CLIENT_TLS_HANDSHAKING && G_IS_TLS_CLIENT_CONNECTION(connection)) {
        g_signal_connect(connection, "accept-certificate", G_CALLBACK(on_accept_certificate), NULL);
    }
}

static void
on_connect_done(GObject *src, GAsyncResult *res, gpointer user_data)
{
    IoCtx *ctx = user_data;
    Castv2Channel *ch = ctx->ch;
    g_autoptr(GError) err = NULL;
    GSocketConnection *conn = g_socket_client_connect_to_host_finish(G_SOCKET_CLIENT(src), res, &err);
    gboolean cancelled = g_cancellable_is_cancelled(ctx->cancel);
    io_ctx_free(ctx);

    if (cancelled || (err && g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED))) {
        g_clear_object(&conn);
        return;
    }

    if (!conn) {
        fail_and_close(ch, err ? err->message : "Unable to connect to Cast device", TRUE);
        return;
    }

    ch->conn = conn;
    ch->in = g_io_stream_get_input_stream(G_IO_STREAM(conn));
    ch->out = g_io_stream_get_output_stream(G_IO_STREAM(conn));
    ch->connected = TRUE;
    ch->last_rx_usec = g_get_monotonic_time();

    g_autoptr(GSocketAddress) local_addr = g_socket_connection_get_local_address(conn, NULL);
    g_autoptr(GSocketAddress) remote_addr = g_socket_connection_get_remote_address(conn, NULL);
    g_autofree char *local_ip = addr_to_ip_string(local_addr);
    g_autofree char *peer_ip = addr_to_ip_string(remote_addr);

    /* Open the virtual connection to the platform receiver immediately. */
    castv2_channel_send_connect(ch, CASTV2_RECEIVER_ID);
    read_header_async(ch);

    ch->heartbeat_timer_id = g_timeout_add_seconds(CASTV2_HEARTBEAT_INTERVAL_SEC,
                                                   on_heartbeat_tick, ch);

    if (ch->cbs.on_connected)
        ch->cbs.on_connected(local_ip, peer_ip, ch->user_data);
}

Castv2Channel *
castv2_channel_new(const Castv2ChannelCallbacks *cbs, gpointer user_data)
{
    Castv2Channel *ch = g_new0(Castv2Channel, 1);
    if (cbs)
        ch->cbs = *cbs;
    ch->user_data = user_data;
    g_queue_init(&ch->write_queue);
    ch->next_req_id = 1;
    return ch;
}

void
castv2_channel_free(Castv2Channel *ch)
{
    if (!ch)
        return;
    fail_and_close(ch, NULL, FALSE);
    g_free(ch);
}

void
castv2_channel_connect(Castv2Channel *ch, const char *host, guint16 port)
{
    g_return_if_fail(ch != NULL);
    g_return_if_fail(host != NULL && *host != '\0');

    fail_and_close(ch, NULL, FALSE);
    ch->cancellable = g_cancellable_new();

    g_autoptr(GSocketClient) client = g_socket_client_new();
    g_socket_client_set_tls(client, TRUE);
    g_socket_client_set_timeout(client, 10);
    g_signal_connect(client, "event", G_CALLBACK(on_tls_event), NULL);

    IoCtx *ctx = g_new0(IoCtx, 1);
    ctx->ch = ch;
    ctx->cancel = g_object_ref(ch->cancellable);

    g_socket_client_connect_to_host_async(client, host, port > 0 ? port : 8009,
                                          ch->cancellable, on_connect_done, ctx);
}

void
castv2_channel_disconnect(Castv2Channel *ch)
{
    if (!ch)
        return;
    fail_and_close(ch, NULL, FALSE);
}

void
castv2_channel_close_graceful(Castv2Channel *ch)
{
    if (!ch)
        return;
    if (!ch->connected || (!ch->writing && g_queue_is_empty(&ch->write_queue))) {
        fail_and_close(ch, NULL, FALSE);
        return;
    }
    if (ch->heartbeat_timer_id > 0) {
        g_source_remove(ch->heartbeat_timer_id);
        ch->heartbeat_timer_id = 0;
    }
    ch->closing_after_flush = TRUE;
    pump_writes(ch);
}

gboolean
castv2_channel_is_connected(const Castv2Channel *ch)
{
    return ch && ch->connected;
}

gboolean
castv2_channel_send_json(Castv2Channel *ch,
                         const char *destination_id,
                         const char *ns,
                         JsonObject *obj)
{
    if (!ch || !ch->connected || !destination_id || !ns || !obj)
        return FALSE;

    g_autoptr(JsonNode) node = json_node_new(JSON_NODE_OBJECT);
    json_node_set_object(node, obj);

    g_autoptr(JsonGenerator) gen = json_generator_new();
    json_generator_set_root(gen, node);
    g_autofree char *payload = json_generator_to_data(gen, NULL);
    if (!payload)
        return FALSE;

    if (cast_debug_enabled() && g_strcmp0(ns, KAJO_CAST_NS_HEARTBEAT) != 0)
        g_printerr("[kajo-cast] TX [%s] %s\n", ns, payload);

    return enqueue_frame(ch, castv2_pack_frame(CASTV2_SENDER_ID, destination_id, ns, payload));
}

gboolean
castv2_channel_send_connect(Castv2Channel *ch, const char *destination_id)
{
    g_autoptr(JsonObject) obj = json_object_new();
    json_object_set_string_member(obj, "type", "CONNECT");
    return castv2_channel_send_json(ch, destination_id, KAJO_CAST_NS_CONNECTION, obj);
}

gboolean
castv2_channel_send_close(Castv2Channel *ch, const char *destination_id)
{
    g_autoptr(JsonObject) obj = json_object_new();
    json_object_set_string_member(obj, "type", "CLOSE");
    return castv2_channel_send_json(ch, destination_id, KAJO_CAST_NS_CONNECTION, obj);
}

int
castv2_channel_next_request_id(Castv2Channel *ch)
{
    if (!ch)
        return 0;
    if (ch->next_req_id <= 0 || ch->next_req_id >= G_MAXINT - 1)
        ch->next_req_id = 1;
    return ch->next_req_id++;
}

int
castv2_channel_get_status(Castv2Channel *ch)
{
    int req = castv2_channel_next_request_id(ch);
    g_autoptr(JsonObject) obj = json_object_new();
    json_object_set_string_member(obj, "type", "GET_STATUS");
    json_object_set_int_member(obj, "requestId", req);
    return castv2_channel_send_json(ch, CASTV2_RECEIVER_ID, KAJO_CAST_NS_RECEIVER, obj) ? req : 0;
}

int
castv2_channel_launch(Castv2Channel *ch, const char *app_id)
{
    int req = castv2_channel_next_request_id(ch);
    g_autoptr(JsonObject) obj = json_object_new();
    json_object_set_string_member(obj, "type", "LAUNCH");
    json_object_set_string_member(obj, "appId", app_id ? app_id : KAJO_CAST_DEFAULT_MEDIA_APP_ID);
    json_object_set_int_member(obj, "requestId", req);
    return castv2_channel_send_json(ch, CASTV2_RECEIVER_ID, KAJO_CAST_NS_RECEIVER, obj) ? req : 0;
}

int
castv2_channel_stop_app(Castv2Channel *ch, const char *session_id)
{
    int req = castv2_channel_next_request_id(ch);
    g_autoptr(JsonObject) obj = json_object_new();
    json_object_set_string_member(obj, "type", "STOP");
    if (session_id && *session_id)
        json_object_set_string_member(obj, "sessionId", session_id);
    json_object_set_int_member(obj, "requestId", req);
    return castv2_channel_send_json(ch, CASTV2_RECEIVER_ID, KAJO_CAST_NS_RECEIVER, obj) ? req : 0;
}

int
castv2_channel_set_volume(Castv2Channel *ch,
                          double level_0_to_1,
                          gboolean has_level,
                          gboolean muted,
                          gboolean has_muted)
{
    int req = castv2_channel_next_request_id(ch);
    g_autoptr(JsonObject) vol = json_object_new();
    if (has_level)
        json_object_set_double_member(vol, "level", CLAMP(level_0_to_1, 0.0, 1.0));
    if (has_muted)
        json_object_set_boolean_member(vol, "muted", muted);

    g_autoptr(JsonObject) obj = json_object_new();
    json_object_set_string_member(obj, "type", "SET_VOLUME");
    json_object_set_object_member(obj, "volume", json_object_ref(vol));
    json_object_set_int_member(obj, "requestId", req);
    return castv2_channel_send_json(ch, CASTV2_RECEIVER_ID, KAJO_CAST_NS_RECEIVER, obj) ? req : 0;
}

int
castv2_channel_load(Castv2Channel *ch,
                    const char *transport_id,
                    const char *media_url,
                    const char *content_type,
                    gboolean is_live,
                    double current_time_sec,
                    gboolean autoplay,
                    const char *title,
                    const char *subtitle,
                    const GPtrArray *sub_tracks,
                    const char *const *sub_urls,
                    int active_sub_track_id)
{
    if (!ch || !transport_id || !media_url)
        return 0;

    int req = castv2_channel_next_request_id(ch);
    g_autoptr(JsonObject) media = json_object_new();
    json_object_set_string_member(media, "contentId", media_url);
    json_object_set_string_member(media, "contentType", content_type ? content_type : "video/mp4");
    json_object_set_string_member(media, "streamType", is_live ? "LIVE" : "BUFFERED");

    g_autoptr(JsonObject) meta = json_object_new();
    json_object_set_int_member(meta, "metadataType", 0);
    if (title && *title)
        json_object_set_string_member(meta, "title", title);
    if (subtitle && *subtitle)
        json_object_set_string_member(meta, "subtitle", subtitle);
    json_object_set_object_member(media, "metadata", json_object_ref(meta));

    if (sub_tracks && sub_urls && sub_tracks->len > 0) {
        g_autoptr(JsonArray) tracks_arr = json_array_new();
        for (guint i = 0; i < sub_tracks->len; i++) {
            const KajoCastTrack *t = g_ptr_array_index(sub_tracks, i);
            if (!t || !sub_urls[i])
                continue;
            g_autoptr(JsonObject) tobj = json_object_new();
            json_object_set_int_member(tobj, "trackId", t->id);
            json_object_set_string_member(tobj, "type", "TEXT");
            json_object_set_string_member(tobj, "subtype", "SUBTITLES");
            json_object_set_string_member(tobj, "trackContentId", sub_urls[i]);
            json_object_set_string_member(tobj, "trackContentType", "text/vtt");
            json_object_set_string_member(tobj, "name", t->label ? t->label : "Subtitles");
            if (t->lang && *t->lang)
                json_object_set_string_member(tobj, "language", t->lang);
            json_array_add_object_element(tracks_arr, json_object_ref(tobj));
        }
        if (json_array_get_length(tracks_arr) > 0)
            json_object_set_array_member(media, "tracks", json_array_ref(tracks_arr));
    }

    g_autoptr(JsonObject) obj = json_object_new();
    json_object_set_string_member(obj, "type", "LOAD");
    json_object_set_int_member(obj, "requestId", req);
    json_object_set_boolean_member(obj, "autoplay", autoplay);
    if (!is_live && current_time_sec > 0.0)
        json_object_set_double_member(obj, "currentTime", current_time_sec);
    json_object_set_object_member(obj, "media", json_object_ref(media));

    if (active_sub_track_id > 0) {
        g_autoptr(JsonArray) active = json_array_new();
        json_array_add_int_element(active, active_sub_track_id);
        json_object_set_array_member(obj, "activeTrackIds", json_array_ref(active));
    }

    return castv2_channel_send_json(ch, transport_id, KAJO_CAST_NS_MEDIA, obj) ? req : 0;
}

int
castv2_channel_media_cmd(Castv2Channel *ch,
                         const char *transport_id,
                         const char *type,
                         gint64 media_session_id,
                         double seek_time_sec,
                         gboolean has_seek_time)
{
    if (!ch || !transport_id || !type)
        return 0;

    int req = castv2_channel_next_request_id(ch);
    g_autoptr(JsonObject) obj = json_object_new();
    json_object_set_string_member(obj, "type", type);
    json_object_set_int_member(obj, "requestId", req);
    if (media_session_id > 0)
        json_object_set_int_member(obj, "mediaSessionId", media_session_id);
    if (has_seek_time)
        json_object_set_double_member(obj, "currentTime", MAX(0.0, seek_time_sec));

    return castv2_channel_send_json(ch, transport_id, KAJO_CAST_NS_MEDIA, obj) ? req : 0;
}

int
castv2_channel_edit_tracks(Castv2Channel *ch,
                           const char *transport_id,
                           gint64 media_session_id,
                           int active_sub_track_id)
{
    if (!ch || !transport_id)
        return 0;

    int req = castv2_channel_next_request_id(ch);
    g_autoptr(JsonObject) obj = json_object_new();
    json_object_set_string_member(obj, "type", "EDIT_TRACKS_INFO");
    json_object_set_int_member(obj, "requestId", req);
    if (media_session_id > 0)
        json_object_set_int_member(obj, "mediaSessionId", media_session_id);

    g_autoptr(JsonArray) active = json_array_new();
    if (active_sub_track_id > 0)
        json_array_add_int_element(active, active_sub_track_id);
    json_object_set_array_member(obj, "activeTrackIds", json_array_ref(active));

    return castv2_channel_send_json(ch, transport_id, KAJO_CAST_NS_MEDIA, obj) ? req : 0;
}
