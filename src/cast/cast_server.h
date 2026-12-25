#ifndef KAJO_CAST_SERVER_H
#define KAJO_CAST_SERVER_H

#include <gio/gio.h>
#include "kajo_cast_source.h"

G_BEGIN_DECLS

/* Fixed LAN HTTP port range tried first for non-loopback binds so a single
 * firewall rule (e.g. ufw allow 8090:8099/tcp) covers Cast callbacks.
 * Falls back to ephemeral port 0 if all ports in this range are busy. */
#define KAJO_CAST_HTTP_PORT_MIN 8090
#define KAJO_CAST_HTTP_PORT_MAX 8099

typedef struct _CastServer CastServer;

CastServer *cast_server_new(void);
void        cast_server_free(CastServer *srv);

/* Bind an ephemeral port on bind_ip (e.g. local IP from the Cast TCP socket,
 * or "127.0.0.1" in unit tests). Generates a fresh 256-bit URL token. */
gboolean cast_server_start(CastServer *srv,
                           const char *bind_ip,
                           const char *allowed_peer_ip,
                           GError **error);
void     cast_server_stop(CastServer *srv);

gboolean    cast_server_is_running(const CastServer *srv);
guint16     cast_server_get_port(const CastServer *srv);
const char *cast_server_get_token(const CastServer *srv);
const char *cast_server_get_base_url(const CastServer *srv);

/* Clear current media & subtitle registrations (cancels any active byte stream). */
void cast_server_clear_media(CastServer *srv);

/* Register a direct-play local file served with HTTP 206 byte ranges.
 * Returns the full LAN URL (owned by caller, g_free()). */
char *cast_server_set_file(CastServer *srv, GFile *file, const char *content_type);

/* Register a chunked live/remux KajoCastByteStream.
 * Returns the full LAN URL (owned by caller, g_free()). */
char *cast_server_set_stream(CastServer *srv, KajoCastByteStream *bs, const char *content_type);

/* Register an in-memory WebVTT subtitle track.
 * Returns the full LAN URL (owned by caller, g_free()). */
char *cast_server_add_subtitle(CastServer *srv, int track_id, GBytes *vtt_bytes);

/* Change allowed peer IP (NULL disables peer-IP check, used only in tests). */
void cast_server_set_allowed_peer(CastServer *srv, const char *peer_ip);

G_END_DECLS

#endif /* KAJO_CAST_SERVER_H */
