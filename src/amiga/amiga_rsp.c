#include "amiga_rsp_private.h"

#include <ctype.h>
#include <errno.h>
#include <json-glib/json-glib.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  GTask       *task;
  char        *wire_bytes; /* raw bytes to send ($...#cs or "\x03") */
  size_t       wire_len;
  bool         completes_on_stop;
  bool         sets_running_on_ok;
  bool         is_detach;
  bool         is_no_ack_handshake;
} RspPendingRpc;

typedef struct {
  GBytes *bytes;
  GTask  *notify_task; /* optional: completed TRUE when wire bytes are written */
} WireChunk;

struct _AmigaRspClient {
  GObject parent_instance;

  AmigaRspState      state;
  GSocketClient     *sock_client;
  GSocketConnection *conn;
  GInputStream      *in_stream;
  GOutputStream     *out_stream;
  GCancellable      *cancellable;

  bool               no_ack_mode;
  bool               rx_active;
  uint64_t           conn_gen;
  GString           *rx_buf;

  GQueue            *wire_tx_queue;    /* WireChunk* serialized on out_stream */
  WireChunk         *wire_tx_inflight; /* keeps GBytes buffer alive during write_all_async */

  GQueue            *tx_queue;         /* RspPendingRpc* awaiting response */
  RspPendingRpc     *in_flight;        /* currently awaiting wire reply */

  AmigaRspStopCb     stop_cb;
  gpointer           stop_ud;
};

G_DEFINE_FINAL_TYPE(AmigaRspClient, amiga_rsp_client, G_TYPE_OBJECT)

static void
rsp_pending_rpc_free(RspPendingRpc *rpc)
{
  if (!rpc) return;
  g_clear_object(&rpc->task);
  g_free(rpc->wire_bytes);
  g_free(rpc);
}

/* ─── Async TCP Wire Engine ─── */

static void fail_all_pending(AmigaRspClient *self, GQuark dom, gint code, const char *msg);
static void pump_tx(AmigaRspClient *self);
static void arm_rx(AmigaRspClient *self);

static void
wire_chunk_free(WireChunk *wc)
{
  if (!wc) return;
  if (wc->bytes) g_bytes_unref(wc->bytes);
  g_clear_object(&wc->notify_task);
  g_free(wc);
}

static void
close_connection_locked(AmigaRspClient *self)
{
  self->conn_gen++;
  self->rx_active = false;
  self->no_ack_mode = false;
  if (self->rx_buf) g_string_set_size(self->rx_buf, 0);
  if (self->wire_tx_inflight) {
    WireChunk *wc = g_steal_pointer(&self->wire_tx_inflight);
    if (wc->notify_task) {
      g_task_return_new_error(wc->notify_task, G_IO_ERROR, G_IO_ERROR_CONNECTION_CLOSED,
                              "Connection closed");
    }
    wire_chunk_free(wc);
  }
  if (self->wire_tx_queue) {
    while (!g_queue_is_empty(self->wire_tx_queue)) {
      WireChunk *wc = g_queue_pop_head(self->wire_tx_queue);
      if (wc->notify_task) {
        g_task_return_new_error(wc->notify_task, G_IO_ERROR, G_IO_ERROR_CONNECTION_CLOSED,
                                "Connection closed");
      }
      wire_chunk_free(wc);
    }
  }
  if (self->conn) {
    g_io_stream_close(G_IO_STREAM(self->conn), NULL, NULL);
    g_clear_object(&self->conn);
  }
  self->in_stream = NULL;
  self->out_stream = NULL;
  self->state = AMIGA_RSP_DISCONNECTED;
}

static void
amiga_rsp_client_dispose(GObject *obj)
{
  AmigaRspClient *self = AMIGA_RSP_CLIENT(obj);
  fail_all_pending(self, G_IO_ERROR, G_IO_ERROR_CANCELLED, "RSP client disposed");
  close_connection_locked(self);
  if (self->cancellable) {
    g_cancellable_cancel(self->cancellable);
    g_clear_object(&self->cancellable);
  }
  g_clear_object(&self->sock_client);
  G_OBJECT_CLASS(amiga_rsp_client_parent_class)->dispose(obj);
}

static void
amiga_rsp_client_finalize(GObject *obj)
{
  AmigaRspClient *self = AMIGA_RSP_CLIENT(obj);
  if (self->rx_buf) g_string_free(self->rx_buf, TRUE);
  if (self->wire_tx_queue) g_queue_free_full(self->wire_tx_queue, (GDestroyNotify)wire_chunk_free);
  wire_chunk_free(self->wire_tx_inflight);
  if (self->tx_queue) g_queue_free_full(self->tx_queue, (GDestroyNotify)rsp_pending_rpc_free);
  rsp_pending_rpc_free(self->in_flight);
  G_OBJECT_CLASS(amiga_rsp_client_parent_class)->finalize(obj);
}

static void
amiga_rsp_client_class_init(AmigaRspClientClass *klass)
{
  GObjectClass *oc = G_OBJECT_CLASS(klass);
  oc->dispose = amiga_rsp_client_dispose;
  oc->finalize = amiga_rsp_client_finalize;
}

static void
amiga_rsp_client_init(AmigaRspClient *self)
{
  self->state = AMIGA_RSP_DISCONNECTED;
  self->sock_client = g_socket_client_new();
  g_socket_client_set_enable_proxy(self->sock_client, FALSE);
  self->cancellable = g_cancellable_new();
  self->rx_buf = g_string_new("");
  self->wire_tx_queue = g_queue_new();
  self->tx_queue = g_queue_new();
}

static void
fail_all_pending(AmigaRspClient *self, GQuark dom, gint code, const char *msg)
{
  if (self->in_flight) {
    RspPendingRpc *rpc = g_steal_pointer(&self->in_flight);
    if (rpc->is_detach) {
      g_task_return_pointer(rpc->task, g_strdup("OK"), g_free);
    } else {
      g_task_return_new_error(rpc->task, dom, code, "%s", msg);
    }
    rsp_pending_rpc_free(rpc);
  }
  while (!g_queue_is_empty(self->tx_queue)) {
    RspPendingRpc *rpc = g_queue_pop_head(self->tx_queue);
    g_task_return_new_error(rpc->task, dom, code, "%s", msg);
    rsp_pending_rpc_free(rpc);
  }
}

static void pump_wire_tx(AmigaRspClient *self);

static void
enqueue_wire_bytes(AmigaRspClient *self, const char *data, size_t len, GTask *notify_task)
{
  if (!self->out_stream) {
    if (notify_task) {
      g_task_return_new_error(notify_task, G_IO_ERROR, G_IO_ERROR_NOT_CONNECTED, "Not connected");
    }
    return;
  }
  WireChunk *wc = g_new0(WireChunk, 1);
  wc->bytes = g_bytes_new(data, len);
  wc->notify_task = notify_task ? g_object_ref(notify_task) : NULL;
  g_queue_push_tail(self->wire_tx_queue, wc);
  pump_wire_tx(self);
}

static void
send_ack_byte(AmigaRspClient *self, const char *ack)
{
  if (!self->out_stream || self->no_ack_mode) return;
  enqueue_wire_bytes(self, ack, 1, NULL);
}

static void
handle_decoded_packet(AmigaRspClient *self, const char *payload)
{
  bool is_stop_pkt = (payload[0] == 'T' || payload[0] == 'S' ||
                      payload[0] == 'W' || payload[0] == 'X');

  if (is_stop_pkt) {
    AmigaStopEvent ev = {0};
    bool ok = amiga_rsp_parse_stop_reply(payload, &ev);
    if (ok) {
      self->state = (ev.kind == AMIGA_STOP_EXIT) ? AMIGA_RSP_DISCONNECTED : AMIGA_RSP_STOPPED;
    }

    if (self->in_flight && self->in_flight->completes_on_stop) {
      RspPendingRpc *rpc = g_steal_pointer(&self->in_flight);
      g_task_return_pointer(rpc->task, g_strdup(payload), g_free);
      rsp_pending_rpc_free(rpc);
      pump_tx(self);
    }

    if (ok) {
      if (self->stop_cb) {
        g_object_ref(self);
        self->stop_cb(self, &ev, self->stop_ud);
        g_object_unref(self);
      }
      amiga_stop_event_clear(&ev);
    }
    return;
  }

  if (self->in_flight) {
    RspPendingRpc *rpc = g_steal_pointer(&self->in_flight);
    if (rpc->is_no_ack_handshake && g_strcmp0(payload, "OK") == 0) {
      send_ack_byte(self, "+");
      self->no_ack_mode = true;
    }
    if (rpc->sets_running_on_ok && g_strcmp0(payload, "OK") == 0) {
      self->state = AMIGA_RSP_RUNNING;
    } else if (rpc->is_detach) {
      close_connection_locked(self);
    }
    g_task_return_pointer(rpc->task, g_strdup(payload), g_free);
    rsp_pending_rpc_free(rpc);
    pump_tx(self);
  }
}

static void
process_rx_buffer(AmigaRspClient *self)
{
  while (self->rx_buf && self->rx_buf->len > 0) {
    char c0 = self->rx_buf->str[0];
    if (c0 == '+' || c0 == '-') {
      g_string_erase(self->rx_buf, 0, 1);
      continue;
    }
    if (c0 != '$') {
      const char *dollar = memchr(self->rx_buf->str, '$', self->rx_buf->len);
      if (!dollar) {
        g_string_set_size(self->rx_buf, 0);
        break;
      }
      g_string_erase(self->rx_buf, 0, (gssize)(dollar - self->rx_buf->str));
      continue;
    }

    const char *hash = memchr(self->rx_buf->str + 1, '#', self->rx_buf->len - 1);
    if (!hash) break;
    size_t hash_idx = (size_t)(hash - self->rx_buf->str);
    if (hash_idx + 2u >= self->rx_buf->len) break;

    int hi = amiga_rsp_hex_nibble(self->rx_buf->str[hash_idx + 1u]);
    int lo = amiga_rsp_hex_nibble(self->rx_buf->str[hash_idx + 2u]);
    size_t plen = hash_idx - 1u;
    uint8_t expect_cs = (hi >= 0 && lo >= 0) ? (uint8_t)((hi << 4) | lo) : 0;
    uint8_t got_cs = amiga_rsp_checksum(self->rx_buf->str + 1u, plen);

    g_autofree char *expanded = NULL;
    bool valid_cs = (hi >= 0 && lo >= 0 && expect_cs == got_cs);
    if (valid_cs) {
      expanded = amiga_rsp_expand_rle(self->rx_buf->str + 1u, plen);
    }
    g_string_erase(self->rx_buf, 0, (gssize)(hash_idx + 3u));

    if (!valid_cs) {
      send_ack_byte(self, "-");
      continue;
    }
    if (!(self->in_flight && self->in_flight->is_no_ack_handshake &&
          g_strcmp0(expanded, "OK") == 0)) {
      send_ack_byte(self, "+");
    }
    handle_decoded_packet(self, expanded);
  }
}

typedef struct {
  GWeakRef weak_client;
  uint64_t conn_gen;
} WireRxCtx;

typedef struct {
  GWeakRef  weak_client;
  GBytes   *bytes;
  uint64_t  conn_gen;
} WireTxCtx;

static void
on_rx_chunk(GObject *src, GAsyncResult *res, gpointer ud)
{
  WireRxCtx *ctx = ud;
  g_autoptr(GError) err = NULL;
  g_autoptr(GBytes) bytes = g_input_stream_read_bytes_finish(G_INPUT_STREAM(src), res, &err);

  g_autoptr(AmigaRspClient) self = g_weak_ref_get(&ctx->weak_client);
  uint64_t conn_gen = ctx->conn_gen;
  g_weak_ref_clear(&ctx->weak_client);
  g_free(ctx);

  if (!self || conn_gen != self->conn_gen) return;
  if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
    fail_all_pending(self, G_IO_ERROR, G_IO_ERROR_CANCELLED, "Cancelled");
    close_connection_locked(self);
    return;
  }
  self->rx_active = false;

  if (!bytes || g_bytes_get_size(bytes) == 0) {
    fail_all_pending(self, G_IO_ERROR, G_IO_ERROR_CONNECTION_CLOSED,
                     err ? err->message : "Amiberry RSP socket closed");
    close_connection_locked(self);
    return;
  }

  gsize sz = 0;
  const char *data = g_bytes_get_data(bytes, &sz);
  g_string_append_len(self->rx_buf, data, (gssize)sz);
  process_rx_buffer(self);

  if (self->in_stream && self->state != AMIGA_RSP_DISCONNECTED &&
      conn_gen == self->conn_gen) {
    arm_rx(self);
  }
}

static void
arm_rx(AmigaRspClient *self)
{
  if (!self->in_stream || self->rx_active ||
      g_cancellable_is_cancelled(self->cancellable)) {
    return;
  }
  self->rx_active = true;
  WireRxCtx *ctx = g_new0(WireRxCtx, 1);
  g_weak_ref_init(&ctx->weak_client, self);
  ctx->conn_gen = self->conn_gen;
  g_input_stream_read_bytes_async(
      self->in_stream, 8192, G_PRIORITY_DEFAULT, self->cancellable, on_rx_chunk, ctx);
}

static void
on_tx_written(GObject *src, GAsyncResult *res, gpointer ud)
{
  WireTxCtx *ctx = ud;
  g_autoptr(GError) err = NULL;
  gsize bw = 0;
  bool ok = g_output_stream_write_all_finish(G_OUTPUT_STREAM(src), res, &bw, &err);

  g_autoptr(AmigaRspClient) self = g_weak_ref_get(&ctx->weak_client);
  uint64_t conn_gen = ctx->conn_gen;
  g_weak_ref_clear(&ctx->weak_client);
  g_clear_pointer(&ctx->bytes, g_bytes_unref);
  g_free(ctx);

  if (!self || conn_gen != self->conn_gen) return;
  WireChunk *done = g_steal_pointer(&self->wire_tx_inflight);

  if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
    if (done && done->notify_task) {
      g_task_return_new_error(done->notify_task, G_IO_ERROR, G_IO_ERROR_CANCELLED, "Cancelled");
    }
    wire_chunk_free(done);
    fail_all_pending(self, G_IO_ERROR, G_IO_ERROR_CANCELLED, "Cancelled");
    close_connection_locked(self);
    return;
  }
  if (!ok) {
    if (done && done->notify_task) {
      g_task_return_new_error(done->notify_task, G_IO_ERROR, G_IO_ERROR_FAILED,
                              "%s", err ? err->message : "RSP write failed");
    }
    wire_chunk_free(done);
    fail_all_pending(self, G_IO_ERROR, G_IO_ERROR_FAILED,
                     err ? err->message : "RSP write failed");
    close_connection_locked(self);
    return;
  }
  if (done && done->notify_task) {
    g_task_return_boolean(done->notify_task, TRUE);
  }
  wire_chunk_free(done);
  if (conn_gen == self->conn_gen) {
    pump_wire_tx(self);
    pump_tx(self);
  }
}

static void
pump_wire_tx(AmigaRspClient *self)
{
  if (!self->out_stream || self->wire_tx_inflight != NULL ||
      g_queue_is_empty(self->wire_tx_queue) ||
      g_cancellable_is_cancelled(self->cancellable)) {
    return;
  }
  WireChunk *wc = g_queue_pop_head(self->wire_tx_queue);
  self->wire_tx_inflight = wc;

  gsize len = 0;
  const void *data = g_bytes_get_data(wc->bytes, &len);
  WireTxCtx *ctx = g_new0(WireTxCtx, 1);
  g_weak_ref_init(&ctx->weak_client, self);
  ctx->bytes = g_bytes_ref(wc->bytes);
  ctx->conn_gen = self->conn_gen;
  g_output_stream_write_all_async(
      self->out_stream, data, len,
      G_PRIORITY_DEFAULT, self->cancellable, on_tx_written, ctx);
}

static void
pump_tx(AmigaRspClient *self)
{
  if (!self->out_stream || self->in_flight != NULL || g_queue_is_empty(self->tx_queue)) {
    return;
  }
  RspPendingRpc *rpc = g_queue_pop_head(self->tx_queue);
  self->in_flight = rpc;
  enqueue_wire_bytes(self, rpc->wire_bytes, rpc->wire_len, NULL);
}

static void
queue_wire_rpc(AmigaRspClient      *self,
               const char          *wire,
               size_t               wire_len,
               bool                 completes_on_stop,
               bool                 sets_running_on_ok,
               bool                 is_detach,
               bool                 is_no_ack_handshake,
               GCancellable        *cancellable,
               GAsyncReadyCallback  cb,
               gpointer             ud)
{
  GTask *task = g_task_new(self, cancellable, cb, ud);
  if (!self->conn || self->state == AMIGA_RSP_DISCONNECTED) {
    g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_NOT_CONNECTED,
                            "Not connected to Amiberry RSP");
    g_object_unref(task);
    return;
  }
  if (g_cancellable_is_cancelled(cancellable)) {
    g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_CANCELLED, "Cancelled");
    g_object_unref(task);
    return;
  }

  RspPendingRpc *rpc = g_new0(RspPendingRpc, 1);
  rpc->task = task;
  rpc->wire_bytes = g_memdup2(wire, wire_len + 1u);
  rpc->wire_len = wire_len;
  rpc->completes_on_stop = completes_on_stop;
  rpc->sets_running_on_ok = sets_running_on_ok;
  rpc->is_detach = is_detach;
  rpc->is_no_ack_handshake = is_no_ack_handshake;
  g_queue_push_tail(self->tx_queue, rpc);
  pump_tx(self);
}

/* ─── Public Client API ─── */

AmigaRspClient *
amiga_rsp_client_new(void)
{
  return g_object_new(AMIGA_TYPE_RSP_CLIENT, NULL);
}

AmigaRspState
amiga_rsp_client_get_state(AmigaRspClient *client)
{
  g_return_val_if_fail(AMIGA_IS_RSP_CLIENT(client), AMIGA_RSP_DISCONNECTED);
  return client->state;
}

void
amiga_rsp_client_set_stop_callback(AmigaRspClient *client,
                                   AmigaRspStopCb  cb,
                                   gpointer        user_data)
{
  g_return_if_fail(AMIGA_IS_RSP_CLIENT(client));
  client->stop_cb = cb;
  client->stop_ud = user_data;
}

typedef struct {
  GTask        *outer_task;
  GWeakRef      weak_client;
  uint64_t      conn_gen;
  GCancellable *caller_cancellable;
  gulong        cancel_handler_id;
} ConnectCtx;

static void
connect_ctx_free(ConnectCtx *cx)
{
  if (!cx) return;
  if (cx->caller_cancellable && cx->cancel_handler_id != 0) {
    g_cancellable_disconnect(cx->caller_cancellable, cx->cancel_handler_id);
    cx->cancel_handler_id = 0;
  }
  g_clear_object(&cx->caller_cancellable);
  g_clear_object(&cx->outer_task);
  g_weak_ref_clear(&cx->weak_client);
  g_free(cx);
}

static void
on_caller_connect_cancelled(GCancellable *cancellable G_GNUC_UNUSED, gpointer ud)
{
  GCancellable *client_cancel = ud;
  g_cancellable_cancel(client_cancel);
}

static void
on_no_ack_done(GObject *src, GAsyncResult *res, gpointer ud)
{
  ConnectCtx *cx = ud;
  g_autoptr(GError) err = NULL;
  g_autofree char *reply = amiga_rsp_client_raw_command_finish(AMIGA_RSP_CLIENT(src), res, &err);
  g_autoptr(AmigaRspClient) self = g_weak_ref_get(&cx->weak_client);

  if (!self || cx->conn_gen != self->conn_gen) {
    if (err) {
      g_task_return_error(cx->outer_task, g_steal_pointer(&err));
    } else {
      g_task_return_new_error(cx->outer_task, G_IO_ERROR, G_IO_ERROR_CANCELLED, "Cancelled");
    }
    connect_ctx_free(cx);
    return;
  }

  if (err) {
    close_connection_locked(self);
    g_task_return_error(cx->outer_task, g_steal_pointer(&err));
  } else {
    g_task_return_boolean(cx->outer_task, TRUE);
  }
  connect_ctx_free(cx);
}

static void
on_tcp_connected(GObject *src, GAsyncResult *res, gpointer ud)
{
  ConnectCtx *cx = ud;
  g_autoptr(GError) err = NULL;
  GSocketConnection *conn = g_socket_client_connect_to_host_finish(G_SOCKET_CLIENT(src), res, &err);
  g_autoptr(AmigaRspClient) self = g_weak_ref_get(&cx->weak_client);

  if (!self || cx->conn_gen != self->conn_gen) {
    if (conn) {
      g_io_stream_close(G_IO_STREAM(conn), NULL, NULL);
      g_object_unref(conn);
    }
    g_task_return_new_error(cx->outer_task, G_IO_ERROR, G_IO_ERROR_CANCELLED, "Cancelled");
    connect_ctx_free(cx);
    return;
  }
  if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
    if (conn) {
      g_io_stream_close(G_IO_STREAM(conn), NULL, NULL);
      g_object_unref(conn);
    }
    self->state = AMIGA_RSP_DISCONNECTED;
    g_task_return_new_error(cx->outer_task, G_IO_ERROR, G_IO_ERROR_CANCELLED, "Cancelled");
    connect_ctx_free(cx);
    return;
  }
  if (!conn) {
    self->state = AMIGA_RSP_DISCONNECTED;
    g_task_return_error(cx->outer_task, g_steal_pointer(&err));
    connect_ctx_free(cx);
    return;
  }

  GSocket *sock = g_socket_connection_get_socket(conn);
  if (sock) {
    g_socket_set_option(sock, IPPROTO_TCP, TCP_NODELAY, 1, NULL);
  }

  self->conn = conn;
  self->in_stream = g_io_stream_get_input_stream(G_IO_STREAM(conn));
  self->out_stream = g_io_stream_get_output_stream(G_IO_STREAM(conn));
  self->state = AMIGA_RSP_STOPPED;
  arm_rx(self);

  g_autofree char *pkt = amiga_rsp_frame_packet("QStartNoAckMode");
  queue_wire_rpc(self, pkt, strlen(pkt), false, false, false, true,
                 g_task_get_cancellable(cx->outer_task), on_no_ack_done, cx);
}

void
amiga_rsp_client_connect_async(AmigaRspClient      *client,
                               const char          *host,
                               uint16_t             port,
                               GCancellable        *cancellable,
                               GAsyncReadyCallback  callback,
                               gpointer             user_data)
{
  g_return_if_fail(AMIGA_IS_RSP_CLIENT(client));
  GTask *task = g_task_new(client, cancellable, callback, user_data);
  if (g_cancellable_is_cancelled(cancellable)) {
    g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_CANCELLED, "Cancelled");
    g_object_unref(task);
    return;
  }
  if (!client->sock_client) {
    g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_CLOSED, "RSP client disposed");
    g_object_unref(task);
    return;
  }
  fail_all_pending(client, G_IO_ERROR, G_IO_ERROR_CANCELLED, "Reconnecting");
  close_connection_locked(client);
  if (client->cancellable) {
    g_cancellable_cancel(client->cancellable);
    g_clear_object(&client->cancellable);
  }
  client->cancellable = g_cancellable_new();
  client->state = AMIGA_RSP_CONNECTING;

  ConnectCtx *cx = g_new0(ConnectCtx, 1);
  cx->outer_task = task;
  g_weak_ref_init(&cx->weak_client, client);
  cx->conn_gen = client->conn_gen;
  if (cancellable) {
    cx->caller_cancellable = g_object_ref(cancellable);
    cx->cancel_handler_id = g_cancellable_connect(
        cancellable,
        G_CALLBACK(on_caller_connect_cancelled),
        g_object_ref(client->cancellable),
        g_object_unref);
  }

  const char *h = (host && host[0]) ? host : "127.0.0.1";
  g_socket_client_connect_to_host_async(
      client->sock_client, h, port ? port : 2345, client->cancellable, on_tcp_connected, cx);
}

bool
amiga_rsp_client_connect_finish(AmigaRspClient *client, GAsyncResult *result, GError **error)
{
  g_return_val_if_fail(AMIGA_IS_RSP_CLIENT(client), false);
  return g_task_propagate_boolean(G_TASK(result), error);
}

void
amiga_rsp_client_raw_command_async(AmigaRspClient      *client,
                                   const char          *payload,
                                   GCancellable        *cancellable,
                                   GAsyncReadyCallback  callback,
                                   gpointer             user_data)
{
  g_return_if_fail(AMIGA_IS_RSP_CLIENT(client));
  g_autofree char *pkt = amiga_rsp_frame_packet(payload ? payload : "");
  queue_wire_rpc(client, pkt, strlen(pkt), false, false, false, false,
                 cancellable, callback, user_data);
}

char *
amiga_rsp_client_raw_command_finish(AmigaRspClient *client,
                                    GAsyncResult   *result,
                                    GError        **error)
{
  g_return_val_if_fail(AMIGA_IS_RSP_CLIENT(client), NULL);
  return g_task_propagate_pointer(G_TASK(result), error);
}

static bool
is_rcmd_allowed_while_running(const char *cmd)
{
  if (!cmd) return false;
  return g_strcmp0(cmd, "capabilities") == 0 ||
         g_strcmp0(cmd, "execution-status") == 0 ||
         g_str_has_prefix(cmd, "input ");
}

static void
on_rcmd_raw_done(GObject *src, GAsyncResult *res, gpointer ud)
{
  GTask *outer = ud;
  g_autoptr(GError) err = NULL;
  g_autofree char *raw = amiga_rsp_client_raw_command_finish(AMIGA_RSP_CLIENT(src), res, &err);
  if (err) {
    g_task_return_error(outer, g_steal_pointer(&err));
    g_object_unref(outer);
    return;
  }
  if (!raw || raw[0] == '\0') {
    g_task_return_new_error(outer, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                            "Unsupported qRcmd command");
    g_object_unref(outer);
    return;
  }
  if (g_strcmp0(raw, "OK") == 0) {
    g_task_return_pointer(outer, g_strdup("OK"), g_free);
    g_object_unref(outer);
    return;
  }
  if (raw[0] == 'E' && strlen(raw) == 3) {
    g_task_return_new_error(outer, G_IO_ERROR, G_IO_ERROR_FAILED,
                            "Amiberry qRcmd error %s", raw);
    g_object_unref(outer);
    return;
  }
  uint8_t *decoded = NULL;
  size_t len = 0;
  if (!amiga_rsp_hex_decode(raw, &decoded, &len)) {
    g_task_return_pointer(outer, g_strdup(raw), g_free);
  } else {
    g_task_return_pointer(outer, (char *)decoded, g_free);
  }
  g_object_unref(outer);
}

void
amiga_rsp_client_rcmd_async(AmigaRspClient      *client,
                            const char          *cmd_utf8,
                            GCancellable        *cancellable,
                            GAsyncReadyCallback  callback,
                            gpointer             user_data)
{
  g_return_if_fail(AMIGA_IS_RSP_CLIENT(client));
  GTask *outer = g_task_new(client, cancellable, callback, user_data);
  if (client->state == AMIGA_RSP_RUNNING && !is_rcmd_allowed_while_running(cmd_utf8)) {
    g_task_return_new_error(outer, G_IO_ERROR, G_IO_ERROR_BUSY,
                            "qRcmd '%s' requires halted CPU (E16)", cmd_utf8 ? cmd_utf8 : "");
    g_object_unref(outer);
    return;
  }
  g_autofree char *hex = amiga_rsp_hex_encode(
      (const uint8_t *)(cmd_utf8 ? cmd_utf8 : ""), cmd_utf8 ? strlen(cmd_utf8) : 0);
  g_autofree char *payload = g_strdup_printf("qRcmd,%s", hex);
  amiga_rsp_client_raw_command_async(client, payload, cancellable, on_rcmd_raw_done, outer);
}

char *
amiga_rsp_client_rcmd_finish(AmigaRspClient *client, GAsyncResult *result, GError **error)
{
  g_return_val_if_fail(AMIGA_IS_RSP_CLIENT(client), NULL);
  return g_task_propagate_pointer(G_TASK(result), error);
}

/* Expect-OK or hex forwarder helpers */
static void
on_expect_ok_done(GObject *src, GAsyncResult *res, gpointer ud)
{
  GTask *outer = ud;
  g_autoptr(GError) err = NULL;
  g_autofree char *reply = amiga_rsp_client_raw_command_finish(AMIGA_RSP_CLIENT(src), res, &err);
  if (err) {
    g_task_return_error(outer, g_steal_pointer(&err));
  } else if (g_strcmp0(reply, "OK") == 0 || (reply && (reply[0] == 'T' || reply[0] == 'S'))) {
    g_task_return_boolean(outer, TRUE);
  } else {
    g_task_return_new_error(outer, G_IO_ERROR, G_IO_ERROR_FAILED,
                            "RSP command failed: %s", reply && reply[0] ? reply : "empty");
  }
  g_object_unref(outer);
}

static void
on_read_regs_done(GObject *src, GAsyncResult *res, gpointer ud)
{
  GTask *outer = ud;
  g_autoptr(GError) err = NULL;
  g_autofree char *reply = amiga_rsp_client_raw_command_finish(AMIGA_RSP_CLIENT(src), res, &err);
  if (err) {
    g_task_return_error(outer, g_steal_pointer(&err));
    g_object_unref(outer);
    return;
  }
  AmigaCpuRegs *regs = g_new0(AmigaCpuRegs, 1);
  if (!amiga_rsp_parse_regs_g(reply, regs)) {
    g_free(regs);
    g_task_return_new_error(outer, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                            "Invalid g register reply: %s", reply ? reply : "");
  } else {
    g_task_return_pointer(outer, regs, g_free);
  }
  g_object_unref(outer);
}

void
amiga_rsp_client_read_regs_async(AmigaRspClient      *client,
                                 GCancellable        *cancellable,
                                 GAsyncReadyCallback  callback,
                                 gpointer             user_data)
{
  g_return_if_fail(AMIGA_IS_RSP_CLIENT(client));
  GTask *outer = g_task_new(client, cancellable, callback, user_data);
  if (client->state == AMIGA_RSP_RUNNING) {
    g_task_return_new_error(outer, G_IO_ERROR, G_IO_ERROR_BUSY, "CPU is running (E16)");
    g_object_unref(outer);
    return;
  }
  amiga_rsp_client_raw_command_async(client, "g", cancellable, on_read_regs_done, outer);
}

bool
amiga_rsp_client_read_regs_finish(AmigaRspClient *client,
                                  GAsyncResult   *result,
                                  AmigaCpuRegs   *out_regs,
                                  GError        **error)
{
  g_return_val_if_fail(AMIGA_IS_RSP_CLIENT(client), false);
  g_autofree AmigaCpuRegs *r = g_task_propagate_pointer(G_TASK(result), error);
  if (!r) return false;
  if (out_regs) *out_regs = *r;
  return true;
}

void
amiga_rsp_client_write_regs_async(AmigaRspClient      *client,
                                  const AmigaCpuRegs  *regs,
                                  GCancellable        *cancellable,
                                  GAsyncReadyCallback  callback,
                                  gpointer             user_data)
{
  g_return_if_fail(AMIGA_IS_RSP_CLIENT(client));
  GTask *outer = g_task_new(client, cancellable, callback, user_data);
  if (!regs || client->state == AMIGA_RSP_RUNNING) {
    g_task_return_new_error(outer, G_IO_ERROR, G_IO_ERROR_BUSY, "Cannot write regs while running");
    g_object_unref(outer);
    return;
  }
  g_autofree char *payload = amiga_rsp_format_regs_G(regs);
  amiga_rsp_client_raw_command_async(client, payload, cancellable, on_expect_ok_done, outer);
}

bool
amiga_rsp_client_write_regs_finish(AmigaRspClient *client, GAsyncResult *result, GError **error)
{
  g_return_val_if_fail(AMIGA_IS_RSP_CLIENT(client), false);
  return g_task_propagate_boolean(G_TASK(result), error);
}

typedef struct {
  GTask      *outer;
  GWeakRef    weak_client;
  uint32_t    addr;
  size_t      remaining;
  size_t      cur_chunk;
  GByteArray *buf;
} ReadMemCtx;

static void
read_mem_ctx_free(ReadMemCtx *mc)
{
  if (!mc) return;
  g_clear_object(&mc->outer);
  g_weak_ref_clear(&mc->weak_client);
  if (mc->buf) g_byte_array_unref(mc->buf);
  g_free(mc);
}

static void on_read_mem_chunk_done(GObject *src, GAsyncResult *res, gpointer ud);

static void
dispatch_next_mem_chunk(AmigaRspClient *client, ReadMemCtx *mc)
{
  mc->cur_chunk = MIN(mc->remaining, (size_t)2048);
  g_autofree char *cmd = g_strdup_printf("m%x,%zx", mc->addr, mc->cur_chunk);
  amiga_rsp_client_raw_command_async(
      client, cmd, g_task_get_cancellable(mc->outer), on_read_mem_chunk_done, mc);
}

static void
on_read_mem_chunk_done(GObject *src, GAsyncResult *res, gpointer ud)
{
  ReadMemCtx *mc = ud;
  g_autoptr(GError) err = NULL;
  g_autofree char *reply = amiga_rsp_client_raw_command_finish(AMIGA_RSP_CLIENT(src), res, &err);
  if (err) {
    g_task_return_error(mc->outer, g_steal_pointer(&err));
    read_mem_ctx_free(mc);
    return;
  }
  if (!reply || reply[0] == 'E') {
    g_task_return_new_error(mc->outer, G_IO_ERROR, G_IO_ERROR_FAILED,
                            "Memory read failed at $%x: %s", mc->addr, reply ? reply : "");
    read_mem_ctx_free(mc);
    return;
  }
  g_autofree uint8_t *bytes = NULL;
  size_t blen = 0;
  if (!amiga_rsp_hex_decode(reply, &bytes, &blen) || blen == 0) {
    g_task_return_new_error(mc->outer, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                            "Invalid hex memory reply at $%x", mc->addr);
    read_mem_ctx_free(mc);
    return;
  }
  g_byte_array_append(mc->buf, bytes, (guint)MIN(blen, mc->cur_chunk));
  mc->addr += (uint32_t)MIN(blen, mc->cur_chunk);
  mc->remaining -= MIN(blen, mc->cur_chunk);

  g_autoptr(AmigaRspClient) client = g_weak_ref_get(&mc->weak_client);
  if (mc->remaining == 0 || !client) {
    GBytes *out = g_byte_array_free_to_bytes(g_steal_pointer(&mc->buf));
    g_task_return_pointer(mc->outer, out, (GDestroyNotify)g_bytes_unref);
    read_mem_ctx_free(mc);
    return;
  }
  dispatch_next_mem_chunk(client, mc);
}

void
amiga_rsp_client_read_mem_async(AmigaRspClient      *client,
                                uint32_t             addr,
                                size_t               len,
                                GCancellable        *cancellable,
                                GAsyncReadyCallback  callback,
                                gpointer             user_data)
{
  g_return_if_fail(AMIGA_IS_RSP_CLIENT(client));
  GTask *outer = g_task_new(client, cancellable, callback, user_data);
  if (len == 0) {
    g_task_return_pointer(outer, g_bytes_new_static("", 0), (GDestroyNotify)g_bytes_unref);
    g_object_unref(outer);
    return;
  }
  if (client->state == AMIGA_RSP_RUNNING) {
    g_task_return_new_error(outer, G_IO_ERROR, G_IO_ERROR_BUSY, "CPU is running (E16)");
    g_object_unref(outer);
    return;
  }
  ReadMemCtx *mc = g_new0(ReadMemCtx, 1);
  mc->outer = outer;
  g_weak_ref_init(&mc->weak_client, client);
  mc->addr = addr;
  mc->remaining = len;
  mc->buf = g_byte_array_sized_new((guint)len);
  dispatch_next_mem_chunk(client, mc);
}

GBytes *
amiga_rsp_client_read_mem_finish(AmigaRspClient *client, GAsyncResult *result, GError **error)
{
  g_return_val_if_fail(AMIGA_IS_RSP_CLIENT(client), NULL);
  return g_task_propagate_pointer(G_TASK(result), error);
}

void
amiga_rsp_client_write_mem_async(AmigaRspClient      *client,
                                 uint32_t             addr,
                                 const uint8_t       *bytes,
                                 size_t               len,
                                 GCancellable        *cancellable,
                                 GAsyncReadyCallback  callback,
                                 gpointer             user_data)
{
  g_return_if_fail(AMIGA_IS_RSP_CLIENT(client));
  GTask *outer = g_task_new(client, cancellable, callback, user_data);
  if (!bytes && len > 0) {
    g_task_return_new_error(outer, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "NULL write buffer");
    g_object_unref(outer);
    return;
  }
  g_autofree char *hex = amiga_rsp_hex_encode(bytes, len);
  g_autofree char *cmd = g_strdup_printf("M%x,%zx:%s", addr, len, hex);
  amiga_rsp_client_raw_command_async(client, cmd, cancellable, on_expect_ok_done, outer);
}

bool
amiga_rsp_client_write_mem_finish(AmigaRspClient *client, GAsyncResult *result, GError **error)
{
  g_return_val_if_fail(AMIGA_IS_RSP_CLIENT(client), false);
  return g_task_propagate_boolean(G_TASK(result), error);
}

void
amiga_rsp_client_bp_set_async(AmigaRspClient      *client,
                              uint32_t             addr,
                              GCancellable        *cancellable,
                              GAsyncReadyCallback  callback,
                              gpointer             user_data)
{
  g_return_if_fail(AMIGA_IS_RSP_CLIENT(client));
  GTask *outer = g_task_new(client, cancellable, callback, user_data);
  if ((addr & 1u) != 0) {
    g_task_return_new_error(outer, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                            "68000 breakpoint address $%x must be even (E01)", addr);
    g_object_unref(outer);
    return;
  }
  g_autofree char *cmd = g_strdup_printf("Z0,%x,2", addr);
  amiga_rsp_client_raw_command_async(client, cmd, cancellable, on_expect_ok_done, outer);
}

bool
amiga_rsp_client_bp_set_finish(AmigaRspClient *client, GAsyncResult *result, GError **error)
{
  g_return_val_if_fail(AMIGA_IS_RSP_CLIENT(client), false);
  return g_task_propagate_boolean(G_TASK(result), error);
}

void
amiga_rsp_client_bp_remove_async(AmigaRspClient      *client,
                                 uint32_t             addr,
                                 GCancellable        *cancellable,
                                 GAsyncReadyCallback  callback,
                                 gpointer             user_data)
{
  g_return_if_fail(AMIGA_IS_RSP_CLIENT(client));
  GTask *outer = g_task_new(client, cancellable, callback, user_data);
  g_autofree char *cmd = g_strdup_printf("z0,%x,2", addr);
  amiga_rsp_client_raw_command_async(client, cmd, cancellable, on_expect_ok_done, outer);
}

bool
amiga_rsp_client_bp_remove_finish(AmigaRspClient *client, GAsyncResult *result, GError **error)
{
  g_return_val_if_fail(AMIGA_IS_RSP_CLIENT(client), false);
  return g_task_propagate_boolean(G_TASK(result), error);
}

void
amiga_rsp_client_watch_set_async(AmigaRspClient      *client,
                                 uint8_t              z_type,
                                 uint32_t             addr,
                                 uint32_t             len,
                                 GCancellable        *cancellable,
                                 GAsyncReadyCallback  callback,
                                 gpointer             user_data)
{
  g_return_if_fail(AMIGA_IS_RSP_CLIENT(client));
  GTask *outer = g_task_new(client, cancellable, callback, user_data);
  if (z_type < 2 || z_type > 4 || len == 0 || len > 0x10000u) {
    g_task_return_new_error(outer, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                            "Invalid Z%u watchpoint range len=0x%x", z_type, len);
    g_object_unref(outer);
    return;
  }
  g_autofree char *cmd = g_strdup_printf("Z%u,%x,%x", z_type, addr, len);
  amiga_rsp_client_raw_command_async(client, cmd, cancellable, on_expect_ok_done, outer);
}

bool
amiga_rsp_client_watch_set_finish(AmigaRspClient *client, GAsyncResult *result, GError **error)
{
  g_return_val_if_fail(AMIGA_IS_RSP_CLIENT(client), false);
  return g_task_propagate_boolean(G_TASK(result), error);
}

void
amiga_rsp_client_watch_remove_async(AmigaRspClient      *client,
                                    uint8_t              z_type,
                                    uint32_t             addr,
                                    uint32_t             len,
                                    GCancellable        *cancellable,
                                    GAsyncReadyCallback  callback,
                                    gpointer             user_data)
{
  g_return_if_fail(AMIGA_IS_RSP_CLIENT(client));
  GTask *outer = g_task_new(client, cancellable, callback, user_data);
  g_autofree char *cmd = g_strdup_printf("z%u,%x,%x", z_type, addr, len);
  amiga_rsp_client_raw_command_async(client, cmd, cancellable, on_expect_ok_done, outer);
}

bool
amiga_rsp_client_watch_remove_finish(AmigaRspClient *client, GAsyncResult *result, GError **error)
{
  g_return_val_if_fail(AMIGA_IS_RSP_CLIENT(client), false);
  return g_task_propagate_boolean(G_TASK(result), error);
}

static void
dispatch_vcont_safe(AmigaRspClient      *client,
                    const char          *payload,
                    GCancellable        *cancellable,
                    GAsyncReadyCallback  callback,
                    gpointer             user_data)
{
  GTask *task = g_task_new(client, cancellable, callback, user_data);
  if (!client->conn || client->state == AMIGA_RSP_DISCONNECTED) {
    g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_NOT_CONNECTED, "Not connected");
    g_object_unref(task);
    return;
  }
  client->state = AMIGA_RSP_RUNNING;
  g_autofree char *pkt = amiga_rsp_frame_packet(payload);
  enqueue_wire_bytes(client, pkt, strlen(pkt), task);
  g_object_unref(task);
}

void
amiga_rsp_client_continue_async(AmigaRspClient      *client,
                                GCancellable        *cancellable,
                                GAsyncReadyCallback  callback,
                                gpointer             user_data)
{
  g_return_if_fail(AMIGA_IS_RSP_CLIENT(client));
  dispatch_vcont_safe(client, "vCont;c", cancellable, callback, user_data);
}

bool
amiga_rsp_client_continue_finish(AmigaRspClient *client, GAsyncResult *result, GError **error)
{
  g_return_val_if_fail(AMIGA_IS_RSP_CLIENT(client), false);
  return g_task_propagate_boolean(G_TASK(result), error);
}

void
amiga_rsp_client_step_into_async(AmigaRspClient      *client,
                                 GCancellable        *cancellable,
                                 GAsyncReadyCallback  callback,
                                 gpointer             user_data)
{
  g_return_if_fail(AMIGA_IS_RSP_CLIENT(client));
  dispatch_vcont_safe(client, "vCont;s", cancellable, callback, user_data);
}

bool
amiga_rsp_client_step_into_finish(AmigaRspClient *client, GAsyncResult *result, GError **error)
{
  g_return_val_if_fail(AMIGA_IS_RSP_CLIENT(client), false);
  return g_task_propagate_boolean(G_TASK(result), error);
}

void
amiga_rsp_client_step_range_async(AmigaRspClient      *client,
                                  uint32_t             start_addr,
                                  uint32_t             end_addr,
                                  GCancellable        *cancellable,
                                  GAsyncReadyCallback  callback,
                                  gpointer             user_data)
{
  g_return_if_fail(AMIGA_IS_RSP_CLIENT(client));
  g_autofree char *cmd = g_strdup_printf("vCont;r%x,%x", start_addr, end_addr);
  dispatch_vcont_safe(client, cmd, cancellable, callback, user_data);
}

bool
amiga_rsp_client_step_range_finish(AmigaRspClient *client, GAsyncResult *result, GError **error)
{
  g_return_val_if_fail(AMIGA_IS_RSP_CLIENT(client), false);
  return g_task_propagate_boolean(G_TASK(result), error);
}

void
amiga_rsp_client_step_over_async(AmigaRspClient      *client,
                                 GCancellable        *cancellable,
                                 GAsyncReadyCallback  callback,
                                 gpointer             user_data)
{
  g_return_if_fail(AMIGA_IS_RSP_CLIENT(client));
  GTask *outer = g_task_new(client, cancellable, callback, user_data);
  if (client->state == AMIGA_RSP_RUNNING) {
    g_task_return_new_error(outer, G_IO_ERROR, G_IO_ERROR_BUSY, "CPU is running (E16)");
    g_object_unref(outer);
    return;
  }
  g_autofree char *hex = amiga_rsp_hex_encode((const uint8_t *)"step-over", 9);
  g_autofree char *payload = g_strdup_printf("qRcmd,%s", hex);
  g_autofree char *pkt = amiga_rsp_frame_packet(payload);
  /* Stage 1 returns "OK" while setting state=RUNNING; stage 2 fires stop_cb with T05... */
  queue_wire_rpc(client, pkt, strlen(pkt), false, true, false, false,
                 cancellable, on_expect_ok_done, outer);
}

bool
amiga_rsp_client_step_over_finish(AmigaRspClient *client, GAsyncResult *result, GError **error)
{
  g_return_val_if_fail(AMIGA_IS_RSP_CLIENT(client), false);
  return g_task_propagate_boolean(G_TASK(result), error);
}

void
amiga_rsp_client_interrupt_async(AmigaRspClient      *client,
                                 GCancellable        *cancellable,
                                 GAsyncReadyCallback  callback,
                                 gpointer             user_data)
{
  g_return_if_fail(AMIGA_IS_RSP_CLIENT(client));
  GTask *outer = g_task_new(client, cancellable, callback, user_data);
  if (client->state == AMIGA_RSP_STOPPED) {
    g_task_return_boolean(outer, TRUE);
    g_object_unref(outer);
    return;
  }
  const char brk[2] = { 0x03, '\0' };
  queue_wire_rpc(client, brk, 1, true, false, false, false,
                 cancellable, on_expect_ok_done, outer);
}

bool
amiga_rsp_client_interrupt_finish(AmigaRspClient *client, GAsyncResult *result, GError **error)
{
  g_return_val_if_fail(AMIGA_IS_RSP_CLIENT(client), false);
  return g_task_propagate_boolean(G_TASK(result), error);
}

void
amiga_rsp_client_detach_async(AmigaRspClient      *client,
                              GCancellable        *cancellable,
                              GAsyncReadyCallback  callback,
                              gpointer             user_data)
{
  g_return_if_fail(AMIGA_IS_RSP_CLIENT(client));
  GTask *outer = g_task_new(client, cancellable, callback, user_data);
  if (!client->conn || client->state == AMIGA_RSP_DISCONNECTED) {
    g_task_return_boolean(outer, TRUE);
    g_object_unref(outer);
    return;
  }
  client->state = AMIGA_RSP_DETACHING;
  g_autofree char *pkt = amiga_rsp_frame_packet("D");
  queue_wire_rpc(client, pkt, strlen(pkt), false, false, true, false,
                 cancellable, on_expect_ok_done, outer);
}

bool
amiga_rsp_client_detach_finish(AmigaRspClient *client, GAsyncResult *result, GError **error)
{
  g_return_val_if_fail(AMIGA_IS_RSP_CLIENT(client), false);
  return g_task_propagate_boolean(G_TASK(result), error);
}
