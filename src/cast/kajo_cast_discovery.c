#include "kajo_cast_discovery.h"
#include <microdns/microdns.h>
#include <stdlib.h>
#include <string.h>

#define CAST_MDNS_SERVICE "_googlecast._tcp.local"
#define CAST_CAP_VIDEO_OUT (1u << 0)
#define CAST_CAP_AUDIO_OUT (1u << 2)

KajoCastDevice *
kajo_cast_device_copy(const KajoCastDevice *src)
{
    if (!src)
        return NULL;
    KajoCastDevice *d = g_new0(KajoCastDevice, 1);
    d->id = g_strdup(src->id);
    d->friendly_name = g_strdup(src->friendly_name);
    d->model = g_strdup(src->model);
    d->host = g_strdup(src->host);
    d->srv_target = g_strdup(src->srv_target);
    d->port = src->port;
    d->capabilities = src->capabilities;
    d->status_text = g_strdup(src->status_text);
    d->has_video = src->has_video;
    d->has_audio = src->has_audio;
    return d;
}

void
kajo_cast_device_free(KajoCastDevice *dev)
{
    if (!dev)
        return;
    g_free(dev->id);
    g_free(dev->friendly_name);
    g_free(dev->model);
    g_free(dev->host);
    g_free(dev->srv_target);
    g_free(dev->status_text);
    g_free(dev);
}

void
kajo_cast_discovery_parse_txt(KajoCastDevice *dev, const char *const *entries, gsize n_entries)
{
    if (!dev || !entries)
        return;

    for (gsize i = 0; i < n_entries; i++) {
        const char *kv = entries[i];
        if (!kv || !*kv)
            continue;
        const char *eq = strchr(kv, '=');
        if (!eq)
            continue;

        gsize klen = (gsize)(eq - kv);
        const char *val = eq + 1;

        if (klen == 2 && strncmp(kv, "fn", 2) == 0) {
            char *copy = g_strdup(val);
            g_free(dev->friendly_name);
            dev->friendly_name = copy;
        } else if (klen == 2 && strncmp(kv, "md", 2) == 0) {
            char *copy = g_strdup(val);
            g_free(dev->model);
            dev->model = copy;
        } else if (klen == 2 && strncmp(kv, "id", 2) == 0) {
            char *copy = g_strdup(val);
            g_free(dev->id);
            dev->id = copy;
        } else if (klen == 2 && strncmp(kv, "rs", 2) == 0) {
            char *copy = g_strdup(val);
            g_free(dev->status_text);
            dev->status_text = copy;
        } else if (klen == 2 && strncmp(kv, "ca", 2) == 0) {
            char *endp = NULL;
            unsigned long ca = strtoul(val, &endp, 10);
            if (endp && endp != val) {
                dev->capabilities = (guint32)ca;
                dev->has_video = (ca & CAST_CAP_VIDEO_OUT) != 0;
                dev->has_audio = (ca & CAST_CAP_AUDIO_OUT) != 0;
            }
        }
    }
}

typedef struct {
    gatomicrefcount ref_count;
    GMutex lock;
    gint stop_flag;
    gboolean owner_alive;

    GMainContext *ctx;
    KajoCastDevicesChangedFunc cb;
    gpointer user_data;

    GHashTable *by_instance; /* char* instance_name -> KajoCastDevice* */
    GHashTable *host_by_srv; /* char* srv_target -> char* ipv4_or_ipv6 */
    GPtrArray *devices;      /* Deduplicated ready devices (KajoCastDevice*) */
} DiscoveryShared;

static DiscoveryShared *
discovery_shared_ref(DiscoveryShared *sh)
{
    g_atomic_ref_count_inc(&sh->ref_count);
    return sh;
}

static void
discovery_shared_unref(DiscoveryShared *sh)
{
    if (!sh || !g_atomic_ref_count_dec(&sh->ref_count))
        return;
    g_clear_pointer(&sh->by_instance, g_hash_table_unref);
    g_clear_pointer(&sh->host_by_srv, g_hash_table_unref);
    g_clear_pointer(&sh->devices, g_ptr_array_unref);
    g_clear_pointer(&sh->ctx, g_main_context_unref);
    g_mutex_clear(&sh->lock);
    g_free(sh);
}

struct _KajoCastDiscovery {
    DiscoveryShared *sh;
    GThread *thread;
    gboolean running;
};

typedef struct {
    DiscoveryShared *sh;
    GPtrArray *snapshot;
} NotifyMsg;

static gboolean
dispatch_notify_cb(gpointer data)
{
    NotifyMsg *msg = data;
    KajoCastDevicesChangedFunc cb = NULL;
    gpointer udata = NULL;

    g_mutex_lock(&msg->sh->lock);
    if (msg->sh->owner_alive && msg->sh->cb) {
        cb = msg->sh->cb;
        udata = msg->sh->user_data;
    }
    g_mutex_unlock(&msg->sh->lock);

    if (cb)
        cb(msg->snapshot, udata);
    return G_SOURCE_REMOVE;
}

static void
notify_msg_free(gpointer data)
{
    NotifyMsg *msg = data;
    g_clear_pointer(&msg->snapshot, g_ptr_array_unref);
    discovery_shared_unref(msg->sh);
    g_free(msg);
}

static KajoCastDevice *
ensure_instance_locked(DiscoveryShared *sh, const char *name)
{
    KajoCastDevice *d = g_hash_table_lookup(sh->by_instance, name);
    if (!d) {
        d = g_new0(KajoCastDevice, 1);
        d->port = 8009;
        d->has_video = TRUE;
        d->has_audio = TRUE;
        g_hash_table_insert(sh->by_instance, g_strdup(name), d);
    }
    return d;
}

static gint
cmp_devices(gconstpointer a, gconstpointer b)
{
    const KajoCastDevice *da = *(const KajoCastDevice *const *)a;
    const KajoCastDevice *db = *(const KajoCastDevice *const *)b;
    const char *na = da->friendly_name ? da->friendly_name : (da->host ? da->host : "");
    const char *nb = db->friendly_name ? db->friendly_name : (db->host ? db->host : "");
    return g_ascii_strcasecmp(na, nb);
}

static void
rebuild_devices_locked(DiscoveryShared *sh, gboolean *out_changed)
{
    g_autoptr(GPtrArray) next = g_ptr_array_new_with_free_func((GDestroyNotify)kajo_cast_device_free);
    g_autoptr(GHashTable) seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);

    GHashTableIter iter;
    gpointer key, val;
    g_hash_table_iter_init(&iter, sh->by_instance);
    while (g_hash_table_iter_next(&iter, &key, &val)) {
        KajoCastDevice *d = val;
        if (!d->host && d->srv_target) {
            const char *h = g_hash_table_lookup(sh->host_by_srv, d->srv_target);
            if (h)
                d->host = g_strdup(h);
        }
        if (!d->host || d->port == 0)
            continue;

        g_autofree char *dedup_key = d->id ? g_strdup(d->id)
                                           : g_strdup_printf("%s:%u", d->host, d->port);
        if (g_hash_table_contains(seen, dedup_key))
            continue;
        g_hash_table_add(seen, g_steal_pointer(&dedup_key));

        KajoCastDevice *copy = kajo_cast_device_copy(d);
        if (!copy->friendly_name)
            copy->friendly_name = g_strdup(copy->model ? copy->model : copy->host);
        if (!copy->id)
            copy->id = g_strdup_printf("%s:%u", copy->host, copy->port);
        g_ptr_array_add(next, copy);
    }

    g_ptr_array_sort(next, cmp_devices);

    gboolean changed = (next->len != sh->devices->len);
    if (!changed) {
        for (guint i = 0; i < next->len; i++) {
            const KajoCastDevice *a = g_ptr_array_index(next, i);
            const KajoCastDevice *b = g_ptr_array_index(sh->devices, i);
            if (g_strcmp0(a->id, b->id) != 0 ||
                g_strcmp0(a->friendly_name, b->friendly_name) != 0 ||
                g_strcmp0(a->host, b->host) != 0 ||
                a->port != b->port ||
                g_strcmp0(a->status_text, b->status_text) != 0) {
                changed = TRUE;
                break;
            }
        }
    }

    if (changed) {
        g_ptr_array_unref(sh->devices);
        sh->devices = g_steal_pointer(&next);
    }
    if (out_changed)
        *out_changed = changed;
}

static bool
mdns_stop_cb(void *cookie)
{
    DiscoveryShared *sh = cookie;
    return g_atomic_int_get(&sh->stop_flag) != 0;
}

static void
mdns_listen_cb(void *cookie, int status, const struct rr_entry *entries)
{
    DiscoveryShared *sh = cookie;
    if (status < 0 || !entries || g_atomic_int_get(&sh->stop_flag))
        return;

    gboolean touched = FALSE;
    g_mutex_lock(&sh->lock);

    for (const struct rr_entry *e = entries; e != NULL; e = e->next) {
        if (!e->name)
            continue;

        if (e->type == RR_PTR && e->data.PTR.domain &&
            g_str_has_suffix(e->data.PTR.domain, CAST_MDNS_SERVICE)) {
            ensure_instance_locked(sh, e->data.PTR.domain);
            touched = TRUE;
        } else if (e->type == RR_SRV && g_str_has_suffix(e->name, CAST_MDNS_SERVICE)) {
            KajoCastDevice *d = ensure_instance_locked(sh, e->name);
            if (e->data.SRV.port > 0)
                d->port = e->data.SRV.port;
            if (e->data.SRV.target) {
                g_free(d->srv_target);
                d->srv_target = g_strdup(e->data.SRV.target);
                const char *h = g_hash_table_lookup(sh->host_by_srv, d->srv_target);
                if (h) {
                    g_free(d->host);
                    d->host = g_strdup(h);
                }
            }
            touched = TRUE;
        } else if (e->type == RR_TXT && g_str_has_suffix(e->name, CAST_MDNS_SERVICE)) {
            KajoCastDevice *d = ensure_instance_locked(sh, e->name);
            g_autoptr(GPtrArray) txts = g_ptr_array_new();
            for (const struct rr_data_txt *t = e->data.TXT; t != NULL; t = t->next) {
                if (t->txt[0] != '\0')
                    g_ptr_array_add(txts, (gpointer)t->txt);
            }
            if (txts->len > 0) {
                kajo_cast_discovery_parse_txt(d, (const char *const *)txts->pdata, txts->len);
                touched = TRUE;
            }
        } else if (e->type == RR_A && e->data.A.addr_str[0] != '\0') {
            /* Prefer IPv4 address for Cast HTTP/TLS reachability. */
            g_hash_table_replace(sh->host_by_srv, g_strdup(e->name), g_strdup(e->data.A.addr_str));
            touched = TRUE;
        } else if (e->type == RR_AAAA && e->data.AAAA.addr_str[0] != '\0') {
            if (!g_hash_table_contains(sh->host_by_srv, e->name)) {
                g_hash_table_replace(sh->host_by_srv, g_strdup(e->name),
                                     g_strdup(e->data.AAAA.addr_str));
                touched = TRUE;
            }
        }
    }

    gboolean changed = FALSE;
    if (touched)
        rebuild_devices_locked(sh, &changed);

    if (changed && sh->owner_alive && sh->cb && sh->ctx) {
        NotifyMsg *msg = g_new0(NotifyMsg, 1);
        msg->sh = discovery_shared_ref(sh);
        msg->snapshot = g_ptr_array_new_with_free_func((GDestroyNotify)kajo_cast_device_free);
        for (guint i = 0; i < sh->devices->len; i++)
            g_ptr_array_add(msg->snapshot, kajo_cast_device_copy(g_ptr_array_index(sh->devices, i)));
        g_main_context_invoke_full(sh->ctx, G_PRIORITY_DEFAULT, dispatch_notify_cb, msg, notify_msg_free);
    }

    g_mutex_unlock(&sh->lock);
}

static gpointer
discovery_thread_main(gpointer data)
{
    DiscoveryShared *sh = data;
    struct mdns_ctx *ctx = NULL;
    const char *const services[] = { CAST_MDNS_SERVICE };

    /* IPv4 multicast works reliably across Linux laptops & Google TV Streamers;
     * passing NULL can fail on hosts with IPv6 disabled. */
    int rc = mdns_init(&ctx, MDNS_ADDR_IPV4, MDNS_PORT);
    if (rc < 0)
        rc = mdns_init(&ctx, NULL, MDNS_PORT);

    if (rc >= 0 && ctx) {
        mdns_listen(ctx, services, 1, RR_PTR, 2, mdns_stop_cb, mdns_listen_cb, sh);
        mdns_destroy(ctx);
    }

    discovery_shared_unref(sh);
    return NULL;
}

KajoCastDiscovery *
kajo_cast_discovery_new(KajoCastDevicesChangedFunc cb, gpointer user_data)
{
    KajoCastDiscovery *self = g_new0(KajoCastDiscovery, 1);
    DiscoveryShared *sh = g_new0(DiscoveryShared, 1);
    g_atomic_ref_count_init(&sh->ref_count);
    g_mutex_init(&sh->lock);
    sh->owner_alive = TRUE;
    sh->ctx = g_main_context_ref_thread_default();
    sh->cb = cb;
    sh->user_data = user_data;
    sh->by_instance = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
                                            (GDestroyNotify)kajo_cast_device_free);
    sh->host_by_srv = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    sh->devices = g_ptr_array_new_with_free_func((GDestroyNotify)kajo_cast_device_free);
    self->sh = sh;
    return self;
}

void
kajo_cast_discovery_start(KajoCastDiscovery *self)
{
    if (!self || self->running)
        return;

    g_atomic_int_set(&self->sh->stop_flag, 0);
    self->running = TRUE;
    self->thread = g_thread_new("kajo-cast-mdns", discovery_thread_main,
                                discovery_shared_ref(self->sh));
}

void
kajo_cast_discovery_stop(KajoCastDiscovery *self)
{
    if (!self || !self->running)
        return;

    g_atomic_int_set(&self->sh->stop_flag, 1);
    self->running = FALSE;
    if (self->thread) {
        g_thread_join(self->thread);
        self->thread = NULL;
    }
}

gboolean
kajo_cast_discovery_is_running(const KajoCastDiscovery *self)
{
    return self && self->running;
}

GPtrArray *
kajo_cast_discovery_dup_devices(KajoCastDiscovery *self)
{
    GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)kajo_cast_device_free);
    if (!self)
        return out;

    g_mutex_lock(&self->sh->lock);
    for (guint i = 0; i < self->sh->devices->len; i++)
        g_ptr_array_add(out, kajo_cast_device_copy(g_ptr_array_index(self->sh->devices, i)));
    g_mutex_unlock(&self->sh->lock);
    return out;
}

void
kajo_cast_discovery_free(KajoCastDiscovery *self)
{
    if (!self)
        return;

    g_mutex_lock(&self->sh->lock);
    self->sh->owner_alive = FALSE;
    self->sh->cb = NULL;
    self->sh->user_data = NULL;
    g_mutex_unlock(&self->sh->lock);

    kajo_cast_discovery_stop(self);
    discovery_shared_unref(self->sh);
    g_free(self);
}
