#ifndef KAJO_CAST_DISCOVERY_H
#define KAJO_CAST_DISCOVERY_H

#include <gio/gio.h>

G_BEGIN_DECLS

typedef struct {
    char *id;
    char *friendly_name;
    char *model;
    char *host;
    char *srv_target;
    guint16 port;
    guint32 capabilities;
    char *status_text;
    gboolean has_video;
    gboolean has_audio;
} KajoCastDevice;

KajoCastDevice *kajo_cast_device_copy(const KajoCastDevice *src);
void            kajo_cast_device_free(KajoCastDevice *dev);

/* Pure helper: parse Google Cast TXT key=value pairs ("fn=", "md=", "id=", "ca=", "rs=")
 * into a KajoCastDevice. Exposed for unit testing. */
void kajo_cast_discovery_parse_txt(KajoCastDevice *dev, const char *const *entries, gsize n_entries);

typedef struct _KajoCastDiscovery KajoCastDiscovery;

/* Called on the main context with a GPtrArray of KajoCastDevice* (owned by caller until return). */
typedef void (*KajoCastDevicesChangedFunc)(const GPtrArray *devices, gpointer user_data);

KajoCastDiscovery *kajo_cast_discovery_new(KajoCastDevicesChangedFunc cb, gpointer user_data);
void               kajo_cast_discovery_free(KajoCastDiscovery *self);

void     kajo_cast_discovery_start(KajoCastDiscovery *self);
void     kajo_cast_discovery_stop(KajoCastDiscovery *self);
gboolean kajo_cast_discovery_is_running(const KajoCastDiscovery *self);

/* Returns a fresh GPtrArray of copied KajoCastDevice* (free with g_ptr_array_unref). */
GPtrArray *kajo_cast_discovery_dup_devices(KajoCastDiscovery *self);

G_END_DECLS

#endif /* KAJO_CAST_DISCOVERY_H */
