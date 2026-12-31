#ifndef KAJO_CASTV2_CHANNEL_H
#define KAJO_CASTV2_CHANNEL_H

#include <gio/gio.h>
#include <json-glib/json-glib.h>
#include "kajo_cast_source.h"

G_BEGIN_DECLS

#define KAJO_CAST_NS_CONNECTION "urn:x-cast:com.google.cast.tp.connection"
#define KAJO_CAST_NS_HEARTBEAT  "urn:x-cast:com.google.cast.tp.heartbeat"
#define KAJO_CAST_NS_RECEIVER   "urn:x-cast:com.google.cast.receiver"
#define KAJO_CAST_NS_MEDIA      "urn:x-cast:com.google.cast.media"
#define KAJO_CAST_DEFAULT_MEDIA_APP_ID "CC1AD845"

/* Framing helpers exposed for unit testing. */
GBytes *castv2_pack_frame(const char *source_id,
                          const char *destination_id,
                          const char *ns,
                          const char *payload_utf8);

gboolean castv2_unpack_frame(const guint8 *data,
                             gsize len,
                             char **out_source,
                             char **out_dest,
                             char **out_ns,
                             char **out_payload_utf8);

typedef struct _Castv2Channel Castv2Channel;

typedef struct {
    void (*on_connected)(const char *local_ip, const char *peer_ip, gpointer user_data);
    void (*on_disconnected)(const char *error_msg, gpointer user_data);
    void (*on_message)(const char *source_id,
                       const char *ns,
                       JsonObject *json,
                       gpointer user_data);
} Castv2ChannelCallbacks;

Castv2Channel *castv2_channel_new(const Castv2ChannelCallbacks *cbs, gpointer user_data);
void           castv2_channel_free(Castv2Channel *ch);

void     castv2_channel_connect(Castv2Channel *ch, const char *host, guint16 port);
void     castv2_channel_disconnect(Castv2Channel *ch);
void     castv2_channel_close_graceful(Castv2Channel *ch);
gboolean castv2_channel_is_connected(const Castv2Channel *ch);

/* Send a raw UTF-8 JSON message on a Cast namespace. */
gboolean castv2_channel_send_json(Castv2Channel *ch,
                                  const char *destination_id,
                                  const char *ns,
                                  JsonObject *obj);

/* Send a simple tp.connection CONNECT / CLOSE to destination_id. */
gboolean castv2_channel_send_connect(Castv2Channel *ch, const char *destination_id);
gboolean castv2_channel_send_close(Castv2Channel *ch, const char *destination_id);

/* Convenience receiver/media senders (return requestId, or 0 on error). */
int castv2_channel_next_request_id(Castv2Channel *ch);
int castv2_channel_get_status(Castv2Channel *ch);
int castv2_channel_launch(Castv2Channel *ch, const char *app_id);
int castv2_channel_stop_app(Castv2Channel *ch, const char *session_id);
int castv2_channel_set_volume(Castv2Channel *ch, double level_0_to_1, gboolean has_level,
                              gboolean muted, gboolean has_muted);
int castv2_channel_load(Castv2Channel *ch,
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
                        int active_sub_track_id);
int castv2_channel_media_cmd(Castv2Channel *ch,
                             const char *transport_id,
                             const char *type,
                             gint64 media_session_id,
                             double seek_time_sec,
                             gboolean has_seek_time);
int castv2_channel_edit_tracks(Castv2Channel *ch,
                               const char *transport_id,
                               gint64 media_session_id,
                               int active_sub_track_id);

G_END_DECLS

#endif /* KAJO_CASTV2_CHANNEL_H */
