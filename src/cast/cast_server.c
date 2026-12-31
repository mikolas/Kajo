#include "cast_server.h"
#include <libsoup/soup.h>
#include <string.h>
#include <sys/random.h>

#define CAST_SERVER_CHUNK_BYTES (64u * 1024u)

static gboolean
cast_debug_enabled(void)
{
    const char *v = g_getenv("KAJO_CAST_DEBUG");
    return v && v[0] != '\0';
}

struct _CastServer {
    SoupServer *soup;
    char *bind_ip;
    char *allowed_peer_ip;
    char *token;
    char *base_url;
    guint16 port;
    gboolean running;

    /* Active media source (exactly one mode at a time) */
    GFile *media_file;
    char *media_content_type;
    KajoCastByteStream *media_stream;
    guint64 media_generation;

    /* Registered subtitles: int track_id -> GBytes* */
    GHashTable *subs_by_id;
};

static char *
generate_token_hex(void)
{
    guint8 raw[32];
    ssize_t n = getrandom(raw, sizeof(raw), 0);
    if (n != (ssize_t)sizeof(raw)) {
        for (gsize i = 0; i < sizeof(raw); i += 4) {
            guint32 r = g_random_int();
            memcpy(raw + i, &r, 4);
        }
    }
    static const char hex[] = "0123456789abcdef";
    char *out = g_malloc(sizeof(raw) * 2 + 1);
    for (gsize i = 0; i < sizeof(raw); i++) {
        out[i * 2]     = hex[(raw[i] >> 4) & 0x0f];
        out[i * 2 + 1] = hex[raw[i] & 0x0f];
    }
    out[sizeof(raw) * 2] = '\0';
    return out;
}

static void
add_cors_headers(SoupServerMessage *msg)
{
    SoupMessageHeaders *hdrs = soup_server_message_get_response_headers(msg);
    soup_message_headers_replace(hdrs, "Access-Control-Allow-Origin", "*");
    soup_message_headers_replace(hdrs, "Access-Control-Allow-Methods", "GET, HEAD, OPTIONS");
    soup_message_headers_replace(hdrs, "Access-Control-Allow-Headers", "Range, Content-Type");
    soup_message_headers_replace(hdrs, "Access-Control-Expose-Headers",
                                 "Content-Length, Content-Range, Accept-Ranges");
}

static gboolean
check_peer_allowed(CastServer *srv, SoupServerMessage *msg)
{
    if (!srv->allowed_peer_ip || !srv->allowed_peer_ip[0])
        return TRUE;
    const char *remote = soup_server_message_get_remote_host(msg);
    if (!remote)
        return FALSE;
    if (g_strcmp0(remote, srv->allowed_peer_ip) == 0)
        return TRUE;
    /* Handle IPv4-mapped IPv6 peer strings like "::ffff:192.168.1.50" */
    if (g_str_has_prefix(remote, "::ffff:") &&
        g_strcmp0(remote + 7, srv->allowed_peer_ip) == 0)
        return TRUE;
    return FALSE;
}

static gboolean
parse_token_path(CastServer *srv, const char *path, const char **out_rest)
{
    if (!srv->token || !path)
        return FALSE;
    g_autofree char *prefix = g_strdup_printf("/cast/%s/", srv->token);
    if (!g_str_has_prefix(path, prefix))
        return FALSE;
    if (out_rest)
        *out_rest = path + strlen(prefix);
    return TRUE;
}

/* --- Direct File Range Streaming State --- */

typedef struct {
    SoupServerMessage *msg;
    GFileInputStream *fis;
    goffset remaining;
    gboolean finished;
} FilePump;

static void
file_pump_free(FilePump *fp)
{
    if (!fp)
        return;
    if (fp->fis) {
        g_input_stream_close(G_INPUT_STREAM(fp->fis), NULL, NULL);
        g_clear_object(&fp->fis);
    }
    g_free(fp);
}

static void
file_pump_next(FilePump *fp)
{
    if (fp->finished || !fp->fis)
        return;

    SoupMessageBody *body = soup_server_message_get_response_body(fp->msg);
    if (fp->remaining <= 0) {
        fp->finished = TRUE;
        soup_message_body_complete(body);
        soup_server_message_unpause(fp->msg);
        return;
    }

    gsize want = (gsize)MIN((goffset)CAST_SERVER_CHUNK_BYTES, fp->remaining);
    guint8 *buf = g_malloc(want);
    g_autoptr(GError) err = NULL;
    gssize got = g_input_stream_read(G_INPUT_STREAM(fp->fis), buf, want, NULL, &err);
    if (got <= 0) {
        g_free(buf);
        fp->finished = TRUE;
        soup_message_body_complete(body);
        soup_server_message_unpause(fp->msg);
        return;
    }

    fp->remaining -= got;
    g_autoptr(GBytes) chunk = g_bytes_new_take(buf, (gsize)got);
    soup_message_body_append_bytes(body, chunk);
    soup_server_message_unpause(fp->msg);
}

static void
on_file_pump_wrote(SoupServerMessage *msg G_GNUC_UNUSED, gpointer user_data)
{
    file_pump_next(user_data);
}

static void
on_file_pump_finished(SoupServerMessage *msg G_GNUC_UNUSED, gpointer user_data)
{
    FilePump *fp = user_data;
    fp->finished = TRUE;
    file_pump_free(fp);
}

static void
serve_local_file(CastServer *srv, SoupServerMessage *msg, const char *method)
{
    if (!srv->media_file) {
        soup_server_message_set_status(msg, SOUP_STATUS_NOT_FOUND, NULL);
        return;
    }

    g_autoptr(GError) err = NULL;
    g_autoptr(GFileInfo) fi = g_file_query_info(
        srv->media_file,
        G_FILE_ATTRIBUTE_STANDARD_SIZE "," G_FILE_ATTRIBUTE_STANDARD_CONTENT_TYPE,
        G_FILE_QUERY_INFO_NONE, NULL, &err);
    if (!fi) {
        soup_server_message_set_status(msg, SOUP_STATUS_NOT_FOUND, NULL);
        return;
    }

    goffset total_size = g_file_info_get_size(fi);
    const char *ctype = srv->media_content_type;
    g_autofree char *guessed_mime = NULL;
    if (!ctype || !ctype[0]) {
        const char *gio_ct = g_file_info_get_content_type(fi);
        if (gio_ct)
            guessed_mime = g_content_type_get_mime_type(gio_ct);
        ctype = guessed_mime ? guessed_mime : "application/octet-stream";
    }

    SoupMessageHeaders *req_hdrs = soup_server_message_get_request_headers(msg);
    SoupMessageHeaders *resp_hdrs = soup_server_message_get_response_headers(msg);
    soup_message_headers_replace(resp_hdrs, "Accept-Ranges", "bytes");
    soup_message_headers_set_content_type(resp_hdrs, ctype, NULL);

    goffset start = 0;
    goffset end = total_size > 0 ? total_size - 1 : 0;
    gboolean is_partial = FALSE;

    SoupRange *ranges = NULL;
    int n_ranges = 0;
    if (soup_message_headers_get_ranges(req_hdrs, total_size, &ranges, &n_ranges)) {
        if (n_ranges == 1 && ranges[0].start >= 0 && ranges[0].start <= ranges[0].end &&
            ranges[0].start < total_size) {
            start = ranges[0].start;
            end = MIN(ranges[0].end, total_size - 1);
            is_partial = TRUE;
        } else {
            soup_message_headers_free_ranges(req_hdrs, ranges);
            soup_message_headers_set_content_range(resp_hdrs, -1, -1, total_size);
            soup_server_message_set_status(msg, SOUP_STATUS_REQUESTED_RANGE_NOT_SATISFIABLE, NULL);
            return;
        }
        soup_message_headers_free_ranges(req_hdrs, ranges);
    } else if (soup_message_headers_get_one(req_hdrs, "Range") != NULL) {
        /* Header present but unsatisfiable/invalid */
        if (total_size > 0) {
            soup_message_headers_set_content_range(resp_hdrs, -1, -1, total_size);
            soup_server_message_set_status(msg, SOUP_STATUS_REQUESTED_RANGE_NOT_SATISFIABLE, NULL);
            return;
        }
    }

    goffset resp_len = total_size > 0 ? (end - start + 1) : 0;
    if (is_partial) {
        soup_server_message_set_status(msg, SOUP_STATUS_PARTIAL_CONTENT, NULL);
        soup_message_headers_set_content_range(resp_hdrs, start, end, total_size);
    } else {
        soup_server_message_set_status(msg, SOUP_STATUS_OK, NULL);
    }
    soup_message_headers_set_content_length(resp_hdrs, resp_len);

    if (g_strcmp0(method, "HEAD") == 0 || resp_len <= 0) {
        soup_message_body_complete(soup_server_message_get_response_body(msg));
        return;
    }

    GFileInputStream *fis = g_file_read(srv->media_file, NULL, &err);
    if (!fis) {
        soup_server_message_set_status(msg, SOUP_STATUS_INTERNAL_SERVER_ERROR, NULL);
        return;
    }
    if (start > 0 && !g_seekable_seek(G_SEEKABLE(fis), start, G_SEEK_SET, NULL, &err)) {
        g_object_unref(fis);
        soup_server_message_set_status(msg, SOUP_STATUS_INTERNAL_SERVER_ERROR, NULL);
        return;
    }

    SoupMessageBody *body = soup_server_message_get_response_body(msg);
    soup_message_body_set_accumulate(body, FALSE);
    soup_message_headers_set_encoding(resp_hdrs, SOUP_ENCODING_CONTENT_LENGTH);

    FilePump *fp = g_new0(FilePump, 1);
    fp->msg = msg;
    fp->fis = fis;
    fp->remaining = resp_len;

    g_signal_connect(msg, "wrote-headers", G_CALLBACK(on_file_pump_wrote), fp);
    g_signal_connect(msg, "wrote-chunk", G_CALLBACK(on_file_pump_wrote), fp);
    g_signal_connect(msg, "finished", G_CALLBACK(on_file_pump_finished), fp);
}

/* --- Chunked ByteStream Streaming State --- */

typedef struct {
    SoupServerMessage *msg;
    KajoCastByteStream *bs;
    gboolean paused;
    gboolean finished;
} StreamPump;

static void stream_pump_drain(StreamPump *sp);

static void
on_stream_wake(gpointer user_data)
{
    StreamPump *sp = user_data;
    if (!sp->finished)
        stream_pump_drain(sp);
}

static void
stream_pump_drain(StreamPump *sp)
{
    if (sp->finished)
        return;

    SoupMessageBody *body = soup_server_message_get_response_body(sp->msg);
    GBytes *chunk = NULL;
    gboolean eof = FALSE;
    g_autofree char *err_msg = NULL;

    if (kajo_cast_byte_stream_try_pop(sp->bs, &chunk, &eof, &err_msg)) {
        soup_message_body_append_bytes(body, chunk);
        g_bytes_unref(chunk);
        sp->paused = FALSE;
        soup_server_message_unpause(sp->msg);
        return;
    }

    if (eof) {
        sp->finished = TRUE;
        soup_message_body_complete(body);
        sp->paused = FALSE;
        soup_server_message_unpause(sp->msg);
        return;
    }

    if (!sp->paused) {
        sp->paused = TRUE;
        soup_server_message_pause(sp->msg);
    }
}

static void
on_stream_pump_wrote(SoupServerMessage *msg G_GNUC_UNUSED, gpointer user_data)
{
    stream_pump_drain(user_data);
}

static void
on_stream_pump_finished(SoupServerMessage *msg G_GNUC_UNUSED, gpointer user_data)
{
    StreamPump *sp = user_data;
    sp->finished = TRUE;
    kajo_cast_byte_stream_set_wake_cb(sp->bs, NULL, NULL, NULL, NULL);
    kajo_cast_byte_stream_unref(sp->bs);
    g_free(sp);
}

static void
serve_byte_stream(CastServer *srv, SoupServerMessage *msg, const char *method)
{
    if (!srv->media_stream) {
        soup_server_message_set_status(msg, SOUP_STATUS_NOT_FOUND, NULL);
        return;
    }

    SoupMessageHeaders *resp_hdrs = soup_server_message_get_response_headers(msg);
    soup_message_headers_set_content_type(
        resp_hdrs,
        srv->media_content_type ? srv->media_content_type : "video/mp4",
        NULL);
    soup_message_headers_set_encoding(resp_hdrs, SOUP_ENCODING_CHUNKED);
    soup_message_headers_replace(resp_hdrs, "Cache-Control", "no-store");
    soup_server_message_set_status(msg, SOUP_STATUS_OK, NULL);

    if (g_strcmp0(method, "HEAD") == 0) {
        soup_message_body_complete(soup_server_message_get_response_body(msg));
        return;
    }

    SoupMessageBody *body = soup_server_message_get_response_body(msg);
    soup_message_body_set_accumulate(body, FALSE);

    StreamPump *sp = g_new0(StreamPump, 1);
    sp->msg = msg;
    sp->bs = kajo_cast_byte_stream_ref(srv->media_stream);

    kajo_cast_byte_stream_set_wake_cb(sp->bs, NULL, on_stream_wake, sp, NULL);
    g_signal_connect(msg, "wrote-headers", G_CALLBACK(on_stream_pump_wrote), sp);
    g_signal_connect(msg, "wrote-chunk", G_CALLBACK(on_stream_pump_wrote), sp);
    g_signal_connect(msg, "finished", G_CALLBACK(on_stream_pump_finished), sp);
}

static void
serve_subtitle(CastServer *srv, SoupServerMessage *msg, const char *method, const char *sub_part)
{
    /* Expect "<id>.vtt" */
    char *endp = NULL;
    long id = g_ascii_strtoll(sub_part, &endp, 10);
    if (!endp || endp == sub_part || g_strcmp0(endp, ".vtt") != 0 || id <= 0) {
        soup_server_message_set_status(msg, SOUP_STATUS_NOT_FOUND, NULL);
        return;
    }

    GBytes *vtt = g_hash_table_lookup(srv->subs_by_id, GINT_TO_POINTER((int)id));
    if (!vtt) {
        soup_server_message_set_status(msg, SOUP_STATUS_NOT_FOUND, NULL);
        return;
    }

    gsize len = 0;
    const char *data = g_bytes_get_data(vtt, &len);
    SoupMessageHeaders *resp_hdrs = soup_server_message_get_response_headers(msg);
    soup_message_headers_replace(resp_hdrs, "Content-Type", "text/vtt; charset=utf-8");
    soup_server_message_set_status(msg, SOUP_STATUS_OK, NULL);

    if (g_strcmp0(method, "HEAD") == 0) {
        soup_message_headers_set_content_length(resp_hdrs, (goffset)len);
        soup_message_body_complete(soup_server_message_get_response_body(msg));
        return;
    }

    soup_server_message_set_response(msg, "text/vtt; charset=utf-8", SOUP_MEMORY_COPY, data, len);
}

static void
on_http_request(SoupServer *server G_GNUC_UNUSED,
                SoupServerMessage *msg,
                const char *path,
                GHashTable *query G_GNUC_UNUSED,
                gpointer user_data)
{
    CastServer *srv = user_data;
    const char *method = soup_server_message_get_method(msg);
    const char *remote = soup_server_message_get_remote_host(msg);
    const char *range_hdr = soup_message_headers_get_one(
        soup_server_message_get_request_headers(msg), "Range");
    add_cors_headers(msg);

    if (!check_peer_allowed(srv, msg)) {
        soup_server_message_set_status(msg, SOUP_STATUS_FORBIDDEN, NULL);
        goto log_out;
    }

    if (g_strcmp0(method, "OPTIONS") == 0) {
        soup_server_message_set_status(msg, SOUP_STATUS_NO_CONTENT, NULL);
        goto log_out;
    }

    if (g_strcmp0(method, "GET") != 0 && g_strcmp0(method, "HEAD") != 0) {
        soup_server_message_set_status(msg, SOUP_STATUS_METHOD_NOT_ALLOWED, NULL);
        goto log_out;
    }

    const char *rest = NULL;
    if (!parse_token_path(srv, path, &rest)) {
        soup_server_message_set_status(msg, SOUP_STATUS_FORBIDDEN, NULL);
        goto log_out;
    }

    if (g_strcmp0(rest, "media") == 0) {
        if (srv->media_stream)
            serve_byte_stream(srv, msg, method);
        else
            serve_local_file(srv, msg, method);
    } else if (g_str_has_prefix(rest, "sub/")) {
        serve_subtitle(srv, msg, method, rest + 4);
    } else {
        soup_server_message_set_status(msg, SOUP_STATUS_NOT_FOUND, NULL);
    }

log_out:
    if (cast_debug_enabled()) {
        g_printerr("[kajo-cast] HTTP %s from=%s range=%s -> %u\n",
                   method ? method : "?",
                   remote ? remote : "?",
                   range_hdr ? range_hdr : "-",
                   soup_server_message_get_status(msg));
    }
}

/* --- Public Lifecycle --- */

CastServer *
cast_server_new(void)
{
    CastServer *srv = g_new0(CastServer, 1);
    srv->subs_by_id = g_hash_table_new_full(g_direct_hash, g_direct_equal,
                                            NULL, (GDestroyNotify)g_bytes_unref);
    return srv;
}

void
cast_server_free(CastServer *srv)
{
    if (!srv)
        return;
    cast_server_stop(srv);
    g_clear_pointer(&srv->subs_by_id, g_hash_table_unref);
    g_free(srv);
}

gboolean
cast_server_start(CastServer *srv,
                  const char *bind_ip,
                  const char *allowed_peer_ip,
                  GError **error)
{
    g_return_val_if_fail(srv != NULL, FALSE);
    cast_server_stop(srv);

    const char *ip = (bind_ip && bind_ip[0]) ? bind_ip : "0.0.0.0";
    g_autoptr(GInetAddress) ia = g_inet_address_new_from_string(ip);
    if (!ia) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                    "Invalid bind IP address: %s", ip);
        return FALSE;
    }

    SoupServer *soup = soup_server_new("server-header", "KajoCast", NULL);
    soup_server_add_handler(soup, "/cast", on_http_request, srv, NULL);

    gboolean listened = FALSE;
    gboolean is_loopback = (g_strcmp0(ip, "127.0.0.1") == 0 || g_strcmp0(ip, "::1") == 0);
    if (!is_loopback) {
        for (guint16 p = KAJO_CAST_HTTP_PORT_MIN; p <= KAJO_CAST_HTTP_PORT_MAX; p++) {
            g_autoptr(GSocketAddress) saddr = g_inet_socket_address_new(ia, p);
            g_autoptr(GError) try_err = NULL;
            if (soup_server_listen(soup, saddr, 0, &try_err)) {
                listened = TRUE;
                break;
            }
        }
    }

    if (!listened) {
        g_autoptr(GSocketAddress) saddr = g_inet_socket_address_new(ia, 0);
        if (!soup_server_listen(soup, saddr, 0, error)) {
            g_object_unref(soup);
            return FALSE;
        }
    }

    GSList *uris = soup_server_get_uris(soup);
    guint16 port = 0;
    if (uris && uris->data)
        port = (guint16)g_uri_get_port((GUri *)uris->data);
    g_slist_free_full(uris, (GDestroyNotify)g_uri_unref);

    if (port == 0) {
        soup_server_disconnect(soup);
        g_object_unref(soup);
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED,
                    "Failed to determine HTTP server port");
        return FALSE;
    }

    srv->soup = soup;
    srv->port = port;
    srv->bind_ip = g_strdup(ip);
    srv->allowed_peer_ip = g_strdup(allowed_peer_ip);
    srv->token = generate_token_hex();
    if (strchr(ip, ':'))
        srv->base_url = g_strdup_printf("http://[%s]:%u/cast/%s", ip, port, srv->token);
    else
        srv->base_url = g_strdup_printf("http://%s:%u/cast/%s", ip, port, srv->token);
    srv->running = TRUE;

    if (cast_debug_enabled()) {
        g_printerr("[kajo-cast] HTTP listen %s (allowed_peer=%s)\n",
                   srv->base_url,
                   srv->allowed_peer_ip ? srv->allowed_peer_ip : "*");
    }
    return TRUE;
}

void
cast_server_stop(CastServer *srv)
{
    if (!srv)
        return;
    cast_server_clear_media(srv);
    if (srv->soup) {
        soup_server_disconnect(srv->soup);
        g_clear_object(&srv->soup);
    }
    g_clear_pointer(&srv->bind_ip, g_free);
    g_clear_pointer(&srv->allowed_peer_ip, g_free);
    g_clear_pointer(&srv->token, g_free);
    g_clear_pointer(&srv->base_url, g_free);
    srv->port = 0;
    srv->running = FALSE;
}

gboolean    cast_server_is_running(const CastServer *srv) { return srv && srv->running; }
guint16     cast_server_get_port(const CastServer *srv)   { return srv ? srv->port : 0; }
const char *cast_server_get_token(const CastServer *srv)  { return srv ? srv->token : NULL; }
const char *cast_server_get_base_url(const CastServer *srv) { return srv ? srv->base_url : NULL; }

void
cast_server_clear_media(CastServer *srv)
{
    if (!srv)
        return;
    g_clear_object(&srv->media_file);
    g_clear_pointer(&srv->media_content_type, g_free);
    if (srv->media_stream) {
        kajo_cast_byte_stream_cancel(srv->media_stream);
        g_clear_pointer(&srv->media_stream, kajo_cast_byte_stream_unref);
    }
    if (srv->subs_by_id)
        g_hash_table_remove_all(srv->subs_by_id);
    srv->media_generation++;
}

char *
cast_server_set_file(CastServer *srv, GFile *file, const char *content_type)
{
    g_return_val_if_fail(srv != NULL && srv->running && G_IS_FILE(file), NULL);
    cast_server_clear_media(srv);
    srv->media_file = g_object_ref(file);
    srv->media_content_type = g_strdup(content_type);
    return g_strdup_printf("%s/media", srv->base_url);
}

char *
cast_server_set_stream(CastServer *srv, KajoCastByteStream *bs, const char *content_type)
{
    g_return_val_if_fail(srv != NULL && srv->running && bs != NULL, NULL);
    cast_server_clear_media(srv);
    srv->media_stream = kajo_cast_byte_stream_ref(bs);
    srv->media_content_type = g_strdup(content_type ? content_type : "video/mp4");
    return g_strdup_printf("%s/media", srv->base_url);
}

char *
cast_server_add_subtitle(CastServer *srv, int track_id, GBytes *vtt_bytes)
{
    g_return_val_if_fail(srv != NULL && srv->running && track_id > 0 && vtt_bytes != NULL, NULL);
    g_hash_table_replace(srv->subs_by_id, GINT_TO_POINTER(track_id), g_bytes_ref(vtt_bytes));
    return g_strdup_printf("%s/sub/%d.vtt", srv->base_url, track_id);
}

void
cast_server_set_allowed_peer(CastServer *srv, const char *peer_ip)
{
    if (!srv)
        return;
    char *copy = g_strdup(peer_ip);
    g_free(srv->allowed_peer_ip);
    srv->allowed_peer_ip = copy;
}
