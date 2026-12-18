#define _POSIX_C_SOURCE 200809L
#include "widget.h"
#include "../audio/pa_conn.h"
#include <errno.h>
#include <gio/gio.h>
#include <glib-unix.h>
#include <gtk/gtk.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

#define PRIVACY_CAM_DEBOUNCE_MS        200
#define PRIVACY_ALSA_FALLBACK_SECONDS  5
#define PRIVACY_CAM_FALLBACK_SECONDS   10

extern const ShellWidgetClass privacy_widget_class;

typedef struct PrivacyWidget PrivacyWidget;

typedef struct {
    PrivacyWidget *priv;
    guint64        seq;
    gboolean       active_found;
} PrivacySourceQuery;

struct PrivacyWidget {
    ShellWidget base;
    ShellCompositor *compositor;
    GtkWidget *button;
    GtkWidget *icon_img;
    GtkWidget *label;
    GtkWidget *popover;

    GtkWidget *status_badge;
    GtkWidget *mic_status_label;
    GtkWidget *cam_status_label;
    GtkWidget *settings_btn;

    gboolean enabled;
    gboolean mic_active;
    gboolean cam_active;

    /* PulseAudio / PipeWire event-driven microphone monitor */
    ShellPaConn pa;
    gboolean    pa_connected;
    guint64     pa_source_query_seq;
    GPtrArray  *pending_pa_queries;
    guint       alsa_fallback_timer_id;
    gboolean    alsa_scan_in_flight;

    /* inotify + debounced GTask camera monitor */
    int         inotify_fd;
    int         dev_wd;
    guint       inotify_source_id;
    GHashTable *video_watches;
    guint       cam_debounce_id;
    guint       cam_fallback_timer_id;
    gboolean    cam_fallback_wanted;
    gboolean    cam_scan_in_flight;
    gboolean    cam_scan_pending;

    /* Lifetime token for in-flight GTask workers */
    GCancellable *cancellable;
};

static void update_privacy_ui(PrivacyWidget *priv);
static void privacy_dispatch_camera_scan(PrivacyWidget *priv);
static void privacy_dispatch_alsa_fallback_scan(PrivacyWidget *priv);
static void privacy_start_cam_fallback(PrivacyWidget *priv);
static void privacy_stop_inotify(PrivacyWidget *priv);

static inline void
unref_pa_op(pa_operation *op)
{
    if (op)
        pa_operation_unref(op);
}

gboolean
privacy_pa_source_is_active_mic(uint32_t monitor_of_sink, pa_source_state_t state)
{
    return monitor_of_sink == PA_INVALID_INDEX && state == PA_SOURCE_RUNNING;
}

int
privacy_widget_get_inotify_fd(const ShellWidget *widget)
{
    const PrivacyWidget *priv = (const PrivacyWidget *)widget;
    return priv ? priv->inotify_fd : -1;
}

static void
on_privacy_settings_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    PrivacyWidget *priv = user_data;
    shell_spawn_settings("audio", priv ? priv->popover : NULL);
}

static gboolean
check_alsa_mic_active(GCancellable *cancellable)
{
    if (cancellable && g_cancellable_is_cancelled(cancellable))
        return FALSE;

    GDir *asound = g_dir_open("/proc/asound", 0, NULL);
    if (!asound)
        return FALSE;

    gboolean active = FALSE;
    const gchar *card_entry = NULL;
    while (!active && (card_entry = g_dir_read_name(asound)) != NULL) {
        if (cancellable && g_cancellable_is_cancelled(cancellable))
            break;
        if (!g_str_has_prefix(card_entry, "card"))
            continue;
        gchar *card_path = g_build_filename("/proc/asound", card_entry, NULL);
        GDir *card_dir = g_dir_open(card_path, 0, NULL);
        if (card_dir) {
            const gchar *pcm_entry = NULL;
            while (!active && (pcm_entry = g_dir_read_name(card_dir)) != NULL) {
                if (cancellable && g_cancellable_is_cancelled(cancellable))
                    break;
                /* Capture PCM streams end with 'c', e.g. pcm0c */
                if (!g_str_has_prefix(pcm_entry, "pcm") || !g_str_has_suffix(pcm_entry, "c"))
                    continue;
                gchar *status_path = g_build_filename(card_path, pcm_entry, "sub0", "status", NULL);
                gchar *contents = NULL;
                if (g_file_get_contents(status_path, &contents, NULL, NULL)) {
                    if (strstr(contents, "state: RUNNING") != NULL)
                        active = TRUE;
                    g_free(contents);
                }
                g_free(status_path);
            }
            g_dir_close(card_dir);
        }
        g_free(card_path);
    }
    g_dir_close(asound);
    return active;
}

static gboolean
check_v4l2_camera_active(GCancellable *cancellable)
{
    if (cancellable && g_cancellable_is_cancelled(cancellable))
        return FALSE;

    GDir *v4l = g_dir_open("/sys/class/video4linux", 0, NULL);
    if (!v4l)
        return FALSE;
    const gchar *first_dev = g_dir_read_name(v4l);
    if (!first_dev) {
        g_dir_close(v4l);
        return FALSE;
    }
    g_dir_close(v4l);

    GDir *proc_dir = g_dir_open("/proc", 0, NULL);
    if (!proc_dir)
        return FALSE;

    uid_t my_uid = getuid();
    pid_t my_pid = getpid();
    gboolean active = FALSE;
    const gchar *pid_entry = NULL;
    while (!active && (pid_entry = g_dir_read_name(proc_dir)) != NULL) {
        if (cancellable && g_cancellable_is_cancelled(cancellable))
            break;
        if (!g_ascii_isdigit(pid_entry[0]))
            continue;
        if ((pid_t)atol(pid_entry) == my_pid)
            continue;

        char proc_pid_path[64];
        g_snprintf(proc_pid_path, sizeof(proc_pid_path), "/proc/%s", pid_entry);
        struct stat st;
        if (stat(proc_pid_path, &st) != 0 || st.st_uid != my_uid)
            continue;

        char fd_dir_path[80];
        g_snprintf(fd_dir_path, sizeof(fd_dir_path), "/proc/%s/fd", pid_entry);
        GDir *fd_dir = g_dir_open(fd_dir_path, 0, NULL);
        if (fd_dir) {
            const gchar *fd_entry = NULL;
            while (!active && (fd_entry = g_dir_read_name(fd_dir)) != NULL) {
                if (cancellable && g_cancellable_is_cancelled(cancellable))
                    break;
                if (!g_ascii_isdigit(fd_entry[0]))
                    continue;
                char fd_path[128];
                g_snprintf(fd_path, sizeof(fd_path), "%s/%s", fd_dir_path, fd_entry);
                char target[256];
                ssize_t len = readlink(fd_path, target, sizeof(target) - 1);
                if (len > 0) {
                    target[len] = '\0';
                    if (g_str_has_prefix(target, "/dev/video"))
                        active = TRUE;
                }
            }
            g_dir_close(fd_dir);
        }
    }
    g_dir_close(proc_dir);
    return active;
}

/* ─── Background GTask Workers ─── */

static void
cam_scan_thread_func(GTask        *task,
                     gpointer      source_object G_GNUC_UNUSED,
                     gpointer      task_data G_GNUC_UNUSED,
                     GCancellable *cancellable)
{
    if (g_task_return_error_if_cancelled(task))
        return;

    gboolean active = check_v4l2_camera_active(cancellable);

    if (g_task_return_error_if_cancelled(task))
        return;

    g_task_return_boolean(task, active);
}

static void
on_cam_scan_done(GObject *source_object G_GNUC_UNUSED,
                 GAsyncResult *res,
                 gpointer user_data)
{
    GTask *task = G_TASK(res);
    GCancellable *cancellable = g_task_get_cancellable(task);
    if (cancellable && g_cancellable_is_cancelled(cancellable))
        return;

    g_autoptr(GError) err = NULL;
    gboolean active = g_task_propagate_boolean(task, &err);
    if (err) {
        if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED))
            return;
        return;
    }

    PrivacyWidget *priv = user_data;
    priv->cam_scan_in_flight = FALSE;
    if (active != priv->cam_active) {
        priv->cam_active = active;
        update_privacy_ui(priv);
    }
    if (priv->cam_scan_pending) {
        priv->cam_scan_pending = FALSE;
        privacy_dispatch_camera_scan(priv);
    }
}

static void
privacy_dispatch_camera_scan(PrivacyWidget *priv)
{
    if (!priv || !priv->enabled || !priv->cancellable)
        return;
    if (priv->cam_scan_in_flight) {
        priv->cam_scan_pending = TRUE;
        return;
    }

    priv->cam_scan_in_flight = TRUE;
    GTask *task = g_task_new(NULL, priv->cancellable, on_cam_scan_done, priv);
    g_task_run_in_thread(task, cam_scan_thread_func);
    g_object_unref(task);
}

static void
alsa_scan_thread_func(GTask        *task,
                      gpointer      source_object G_GNUC_UNUSED,
                      gpointer      task_data G_GNUC_UNUSED,
                      GCancellable *cancellable)
{
    if (g_task_return_error_if_cancelled(task))
        return;

    gboolean active = check_alsa_mic_active(cancellable);

    if (g_task_return_error_if_cancelled(task))
        return;

    g_task_return_boolean(task, active);
}

static void
on_alsa_scan_done(GObject *source_object G_GNUC_UNUSED,
                  GAsyncResult *res,
                  gpointer user_data)
{
    GTask *task = G_TASK(res);
    GCancellable *cancellable = g_task_get_cancellable(task);
    if (cancellable && g_cancellable_is_cancelled(cancellable))
        return;

    g_autoptr(GError) err = NULL;
    gboolean active = g_task_propagate_boolean(task, &err);
    if (err) {
        if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED))
            return;
        return;
    }

    PrivacyWidget *priv = user_data;
    priv->alsa_scan_in_flight = FALSE;
    if (!priv->pa_connected && active != priv->mic_active) {
        priv->mic_active = active;
        update_privacy_ui(priv);
    }
}

static void
privacy_dispatch_alsa_fallback_scan(PrivacyWidget *priv)
{
    if (!priv || !priv->enabled || priv->pa_connected || !priv->cancellable)
        return;
    if (priv->alsa_scan_in_flight)
        return;

    priv->alsa_scan_in_flight = TRUE;
    GTask *task = g_task_new(NULL, priv->cancellable, on_alsa_scan_done, priv);
    g_task_run_in_thread(task, alsa_scan_thread_func);
    g_object_unref(task);
}

static gboolean
on_alsa_fallback_timer(gpointer user_data)
{
    PrivacyWidget *priv = user_data;
    if (!priv || !priv->enabled || priv->pa_connected ||
        !shell_app_is_session_active(priv->base.app)) {
        if (priv)
            priv->alsa_fallback_timer_id = 0;
        return G_SOURCE_REMOVE;
    }
    privacy_dispatch_alsa_fallback_scan(priv);
    return G_SOURCE_CONTINUE;
}

static void
privacy_start_alsa_fallback(PrivacyWidget *priv)
{
    if (!priv || !priv->enabled || priv->pa_connected ||
        !shell_app_is_session_active(priv->base.app))
        return;
    if (priv->alsa_fallback_timer_id == 0) {
        priv->alsa_fallback_timer_id = g_timeout_add_seconds(
            PRIVACY_ALSA_FALLBACK_SECONDS, on_alsa_fallback_timer, priv);
        privacy_dispatch_alsa_fallback_scan(priv);
    }
}

static void
privacy_stop_alsa_fallback(PrivacyWidget *priv)
{
    if (priv && priv->alsa_fallback_timer_id != 0) {
        g_source_remove(priv->alsa_fallback_timer_id);
        priv->alsa_fallback_timer_id = 0;
    }
}

/* ─── PulseAudio / PipeWire Event-Driven Microphone Monitor ─── */

static void
privacy_pa_source_list_cb(pa_context *ctx G_GNUC_UNUSED,
                          const pa_source_info *info,
                          int eol,
                          void *userdata)
{
    PrivacySourceQuery *query = userdata;
    if (!query || !query->priv) {
        if (eol != 0)
            g_free(query);
        return;
    }

    PrivacyWidget *priv = query->priv;
    if (query->seq != priv->pa_source_query_seq) {
        if (eol != 0) {
            if (priv->pending_pa_queries)
                g_ptr_array_remove_fast(priv->pending_pa_queries, query);
            else
                g_free(query);
        }
        return;
    }

    if (eol != 0) {
        if (eol > 0 && query->active_found != priv->mic_active) {
            priv->mic_active = query->active_found;
            update_privacy_ui(priv);
        }
        if (priv->pending_pa_queries)
            g_ptr_array_remove_fast(priv->pending_pa_queries, query);
        else
            g_free(query);
        return;
    }

    if (info && privacy_pa_source_is_active_mic(info->monitor_of_sink, info->state))
        query->active_found = TRUE;
}

static void
privacy_pa_query_sources(PrivacyWidget *priv)
{
    if (!priv || !priv->pa.ctx ||
        pa_context_get_state(priv->pa.ctx) != PA_CONTEXT_READY)
        return;

    priv->pa_source_query_seq++;

    PrivacySourceQuery *query = g_new0(PrivacySourceQuery, 1);
    query->priv = priv;
    query->seq = priv->pa_source_query_seq;
    query->active_found = FALSE;

    if (priv->pending_pa_queries)
        g_ptr_array_add(priv->pending_pa_queries, query);

    pa_operation *op = pa_context_get_source_info_list(
        priv->pa.ctx, privacy_pa_source_list_cb, query);
    if (!op) {
        if (priv->pending_pa_queries)
            g_ptr_array_remove_fast(priv->pending_pa_queries, query);
        else
            g_free(query);
    } else {
        pa_operation_unref(op);
    }
}

static void
privacy_pa_subscription_cb(pa_context *ctx G_GNUC_UNUSED,
                           pa_subscription_event_type_t t,
                           uint32_t idx G_GNUC_UNUSED,
                           void *userdata)
{
    PrivacyWidget *priv = userdata;
    pa_subscription_event_type_t facility = t & PA_SUBSCRIPTION_EVENT_FACILITY_MASK;

    if (facility == PA_SUBSCRIPTION_EVENT_SOURCE ||
        facility == PA_SUBSCRIPTION_EVENT_SERVER) {
        privacy_pa_query_sources(priv);
    }
}

static void
privacy_pa_drop_cb(gpointer userdata)
{
    PrivacyWidget *priv = userdata;
    if (!priv)
        return;
    priv->pa_connected = FALSE;
    priv->pa_source_query_seq++;
}

static void
privacy_pa_state_cb(pa_context *ctx, pa_context_state_t state, gpointer userdata)
{
    PrivacyWidget *priv = userdata;
    if (!priv || !priv->enabled)
        return;

    if (state == PA_CONTEXT_READY) {
        priv->pa_connected = TRUE;
        privacy_stop_alsa_fallback(priv);

        /* Prune any orphaned tags from a previous disconnected context */
        if (priv->pending_pa_queries)
            g_ptr_array_set_size(priv->pending_pa_queries, 0);

        pa_context_set_subscribe_callback(ctx, privacy_pa_subscription_cb, priv);
        unref_pa_op(pa_context_subscribe(
            ctx,
            PA_SUBSCRIPTION_MASK_SOURCE | PA_SUBSCRIPTION_MASK_SERVER,
            NULL, NULL));

        privacy_pa_query_sources(priv);
    } else if (state == PA_CONTEXT_FAILED || state == PA_CONTEXT_TERMINATED) {
        priv->pa_connected = FALSE;
        privacy_start_alsa_fallback(priv);
    }
}

/* ─── inotify Event-Driven Camera Monitor ─── */

static gboolean
on_cam_debounce_timeout(gpointer user_data)
{
    PrivacyWidget *priv = user_data;
    if (!priv)
        return G_SOURCE_REMOVE;

    priv->cam_debounce_id = 0;
    privacy_dispatch_camera_scan(priv);
    return G_SOURCE_REMOVE;
}

static void
privacy_schedule_camera_scan(PrivacyWidget *priv)
{
    if (!priv || !priv->enabled)
        return;
    if (priv->cam_debounce_id != 0) {
        g_source_remove(priv->cam_debounce_id);
        priv->cam_debounce_id = 0;
    }
    priv->cam_debounce_id = g_timeout_add(
        PRIVACY_CAM_DEBOUNCE_MS, on_cam_debounce_timeout, priv);
}

static gboolean
on_cam_fallback_timer(gpointer user_data)
{
    PrivacyWidget *priv = user_data;
    if (!priv || !priv->enabled || !shell_app_is_session_active(priv->base.app)) {
        if (priv)
            priv->cam_fallback_timer_id = 0;
        return G_SOURCE_REMOVE;
    }
    privacy_dispatch_camera_scan(priv);
    return G_SOURCE_CONTINUE;
}

static void
privacy_stop_cam_fallback(PrivacyWidget *priv)
{
    if (priv && priv->cam_fallback_timer_id != 0) {
        g_source_remove(priv->cam_fallback_timer_id);
        priv->cam_fallback_timer_id = 0;
    }
}

static void
privacy_start_cam_fallback(PrivacyWidget *priv)
{
    if (!priv || !priv->enabled)
        return;
    priv->cam_fallback_wanted = TRUE;
    if (!shell_app_is_session_active(priv->base.app))
        return;
    if (priv->cam_fallback_timer_id == 0) {
        priv->cam_fallback_timer_id = g_timeout_add_seconds(
            PRIVACY_CAM_FALLBACK_SECONDS, on_cam_fallback_timer, priv);
    }
}

static gboolean
privacy_watch_video_device(PrivacyWidget *priv, const gchar *name)
{
    if (!priv || priv->inotify_fd < 0 || !priv->video_watches ||
        !name || !g_str_has_prefix(name, "video"))
        return TRUE;

    if (g_hash_table_contains(priv->video_watches, name))
        return TRUE;

    g_autofree gchar *path = g_build_filename("/dev", name, NULL);
    int wd = inotify_add_watch(
        priv->inotify_fd, path, IN_OPEN | IN_CLOSE_WRITE | IN_CLOSE_NOWRITE);
    if (wd < 0)
        return errno == ENOENT;

    g_hash_table_insert(priv->video_watches, g_strdup(name), GINT_TO_POINTER(wd));
    return TRUE;
}

static void
privacy_unwatch_video_device(PrivacyWidget *priv, const gchar *name)
{
    if (!priv || !priv->video_watches || !name)
        return;

    gpointer val = NULL;
    if (g_hash_table_lookup_extended(priv->video_watches, name, NULL, &val)) {
        int wd = GPOINTER_TO_INT(val);
        if (priv->inotify_fd >= 0 && wd >= 0)
            inotify_rm_watch(priv->inotify_fd, wd);
        g_hash_table_remove(priv->video_watches, name);
    }
}

static void
privacy_remove_video_watch_by_wd(PrivacyWidget *priv, int wd)
{
    if (!priv || !priv->video_watches)
        return;

    GHashTableIter iter;
    gpointer key = NULL, val = NULL;
    g_hash_table_iter_init(&iter, priv->video_watches);
    while (g_hash_table_iter_next(&iter, &key, &val)) {
        if (GPOINTER_TO_INT(val) == wd) {
            g_hash_table_iter_remove(&iter);
            break;
        }
    }
}

static gboolean
privacy_sync_video_watches(PrivacyWidget *priv)
{
    GDir *dev_dir = g_dir_open("/dev", 0, NULL);
    if (!dev_dir)
        return FALSE;

    gboolean all_ok = TRUE;
    const gchar *entry = NULL;
    while ((entry = g_dir_read_name(dev_dir)) != NULL) {
        if (!g_str_has_prefix(entry, "video"))
            continue;
        if (!privacy_watch_video_device(priv, entry))
            all_ok = FALSE;
    }
    g_dir_close(dev_dir);
    return all_ok;
}

static gboolean
on_camera_inotify_event(gint fd, GIOCondition condition, gpointer user_data)
{
    PrivacyWidget *priv = user_data;
    if (!priv || !priv->enabled)
        return G_SOURCE_REMOVE;

    if (condition & (G_IO_ERR | G_IO_HUP)) {
        priv->inotify_source_id = 0;
        privacy_stop_inotify(priv);
        privacy_start_cam_fallback(priv);
        return G_SOURCE_REMOVE;
    }

    char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
    gboolean trigger = FALSE;

    for (;;) {
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (n == 0)
            break;

        const char *p = buf;
        while (p < buf + n) {
            const struct inotify_event *ev = (const struct inotify_event *)p;
            if (ev->mask & IN_Q_OVERFLOW) {
                if (!privacy_sync_video_watches(priv))
                    privacy_start_cam_fallback(priv);
                trigger = TRUE;
            } else if (ev->wd == priv->dev_wd) {
                if (ev->len > 0 && !(ev->mask & IN_ISDIR) &&
                    g_str_has_prefix(ev->name, "video")) {
                    if (ev->mask & IN_CREATE) {
                        if (!privacy_watch_video_device(priv, ev->name))
                            privacy_start_cam_fallback(priv);
                        trigger = TRUE;
                    }
                    if (ev->mask & IN_DELETE) {
                        privacy_unwatch_video_device(priv, ev->name);
                        trigger = TRUE;
                    }
                }
            } else {
                if (ev->mask & (IN_OPEN | IN_CLOSE_WRITE | IN_CLOSE_NOWRITE))
                    trigger = TRUE;
                if (ev->mask & IN_IGNORED) {
                    privacy_remove_video_watch_by_wd(priv, ev->wd);
                    trigger = TRUE;
                }
            }
            p += sizeof(struct inotify_event) + ev->len;
        }
    }

    if (trigger)
        privacy_schedule_camera_scan(priv);

    return G_SOURCE_CONTINUE;
}

static void
privacy_start_inotify(PrivacyWidget *priv)
{
    if (!priv || priv->inotify_fd >= 0)
        return;

    int ifd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (ifd < 0) {
        privacy_start_cam_fallback(priv);
        return;
    }

    int dev_wd = inotify_add_watch(ifd, "/dev", IN_CREATE | IN_DELETE);
    if (dev_wd < 0) {
        close(ifd);
        privacy_start_cam_fallback(priv);
        return;
    }

    priv->inotify_fd = ifd;
    priv->dev_wd = dev_wd;

    if (!privacy_sync_video_watches(priv))
        privacy_start_cam_fallback(priv);

    priv->inotify_source_id = g_unix_fd_add(
        priv->inotify_fd, G_IO_IN | G_IO_ERR | G_IO_HUP,
        on_camera_inotify_event, priv);
}

static void
privacy_stop_inotify(PrivacyWidget *priv)
{
    if (!priv)
        return;

    if (priv->inotify_source_id != 0) {
        g_source_remove(priv->inotify_source_id);
        priv->inotify_source_id = 0;
    }
    if (priv->video_watches)
        g_hash_table_remove_all(priv->video_watches);
    priv->dev_wd = -1;
    if (priv->inotify_fd >= 0) {
        close(priv->inotify_fd);
        priv->inotify_fd = -1;
    }
}

static void
privacy_widget_stop_monitors(PrivacyWidget *priv)
{
    if (!priv)
        return;

    priv->enabled = FALSE;

    if (priv->cancellable) {
        g_cancellable_cancel(priv->cancellable);
        g_clear_object(&priv->cancellable);
    }
    priv->cam_scan_in_flight = FALSE;
    priv->cam_scan_pending = FALSE;
    priv->alsa_scan_in_flight = FALSE;

    if (priv->cam_debounce_id != 0) {
        g_source_remove(priv->cam_debounce_id);
        priv->cam_debounce_id = 0;
    }
    if (priv->cam_fallback_timer_id != 0) {
        g_source_remove(priv->cam_fallback_timer_id);
        priv->cam_fallback_timer_id = 0;
    }
    privacy_stop_alsa_fallback(priv);

    shell_pa_conn_close(&priv->pa);
    priv->pa_connected = FALSE;
    priv->pa_source_query_seq++;
    if (priv->pending_pa_queries)
        g_ptr_array_set_size(priv->pending_pa_queries, 0);

    privacy_stop_inotify(priv);
}

static void
update_privacy_ui(PrivacyWidget *priv)
{
    if (!priv->mic_active && !priv->cam_active) {
        gtk_widget_remove_css_class(priv->button, "active");
        gtk_widget_set_visible(priv->button, FALSE);
        if (priv->status_badge) {
            gtk_widget_remove_css_class(priv->status_badge, "peak-warn");
            gtk_label_set_text(GTK_LABEL(priv->status_badge), "[ CLEAR ]");
        }
        return;
    }

    gtk_widget_set_visible(priv->button, TRUE);
    gtk_widget_add_css_class(priv->button, "active");

    const gchar *icon_name = (priv->cam_active && !priv->mic_active)
        ? "privacy-camera-symbolic"
        : "privacy-mic-symbolic";
    gtk_image_set_from_icon_name(GTK_IMAGE(priv->icon_img), icon_name);

    const gchar *badge_str = "[ ACTIVE ]";
    if (priv->mic_active && priv->cam_active) {
        gtk_label_set_text(GTK_LABEL(priv->label), "Mic + Cam");
        badge_str = "[ MIC+CAM ]";
    } else if (priv->mic_active) {
        gtk_label_set_text(GTK_LABEL(priv->label), "Mic Active");
        badge_str = "[ MIC ]";
    } else {
        gtk_label_set_text(GTK_LABEL(priv->label), "Cam Active");
        badge_str = "[ CAM ]";
    }
    shell_widget_apply_mode_visibility(priv->base.mode, priv->icon_img, priv->label);

    if (priv->status_badge != NULL) {
        gtk_label_set_text(GTK_LABEL(priv->status_badge), badge_str);
        gtk_widget_add_css_class(priv->status_badge, "peak-warn");
    }
    if (priv->mic_status_label != NULL) {
        gtk_label_set_text(GTK_LABEL(priv->mic_status_label),
                           priv->mic_active ? "Microphone: In Use" : "Microphone: Inactive");
    }
    if (priv->cam_status_label != NULL) {
        gtk_label_set_text(GTK_LABEL(priv->cam_status_label),
                           priv->cam_active ? "Camera: In Use" : "Camera: Inactive");
    }
}

/* ─── Declarative GtkPopover Template Subclass ─── */

typedef struct _ShellPrivacyPopover {
    GtkPopover parent_instance;

    GtkWidget *status_badge;
    GtkWidget *mic_status_label;
    GtkWidget *cam_status_label;
    GtkWidget *settings_btn;
    gboolean   template_disposed;
} ShellPrivacyPopover;

typedef struct _ShellPrivacyPopoverClass {
    GtkPopoverClass parent_class;
} ShellPrivacyPopoverClass;

G_DEFINE_TYPE(ShellPrivacyPopover, shell_privacy_popover, GTK_TYPE_POPOVER)

static void
shell_privacy_popover_dispose(GObject *object)
{
    ShellPrivacyPopover *self = (ShellPrivacyPopover *)object;
    if (!self->template_disposed) {
        self->template_disposed = TRUE;
        gtk_widget_dispose_template(GTK_WIDGET(self), shell_privacy_popover_get_type());
    }
    G_OBJECT_CLASS(shell_privacy_popover_parent_class)->dispose(object);
}

static void
shell_privacy_popover_init(ShellPrivacyPopover *self)
{
    gtk_widget_init_template(GTK_WIDGET(self));
}

static void
shell_privacy_popover_class_init(ShellPrivacyPopoverClass *klass)
{
    G_OBJECT_CLASS(klass)->dispose = shell_privacy_popover_dispose;
    GtkWidgetClass *widget_class = GTK_WIDGET_CLASS(klass);

    gtk_widget_class_set_template_from_resource(
        widget_class, "/org/kajo/shell/ui/privacy_popover.ui");

    gtk_widget_class_bind_template_child(widget_class, ShellPrivacyPopover, status_badge);
    gtk_widget_class_bind_template_child(widget_class, ShellPrivacyPopover, mic_status_label);
    gtk_widget_class_bind_template_child(widget_class, ShellPrivacyPopover, cam_status_label);
    gtk_widget_class_bind_template_child(widget_class, ShellPrivacyPopover, settings_btn);
}

static GtkWidget *
build_privacy_popover(PrivacyWidget *priv)
{
    ShellPrivacyPopover *popover = g_object_new(shell_privacy_popover_get_type(), NULL);

    priv->status_badge = popover->status_badge;
    priv->mic_status_label = popover->mic_status_label;
    priv->cam_status_label = popover->cam_status_label;
    priv->settings_btn = popover->settings_btn;
    g_signal_connect(popover->settings_btn, "clicked", G_CALLBACK(on_privacy_settings_clicked), priv);

    return GTK_WIDGET(popover);
}

static ShellWidget *
privacy_widget_create(ShellCompositor *compositor)
{
    PrivacyWidget *priv = g_new0(PrivacyWidget, 1);
    priv->base.klass = &privacy_widget_class;
    priv->compositor = compositor;
    priv->mic_active = FALSE;
    priv->cam_active = FALSE;
    priv->inotify_fd = -1;
    priv->dev_wd = -1;
    priv->pending_pa_queries = g_ptr_array_new_with_free_func(g_free);
    priv->video_watches = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);

    /* Build Button */
    priv->button = gtk_menu_button_new();
    gtk_menu_button_set_has_frame(GTK_MENU_BUTTON(priv->button), FALSE);
    gtk_widget_add_css_class(priv->button, "shell-widget");
    gtk_widget_add_css_class(priv->button, "shell-widget-privacy");

    priv->icon_img = gtk_image_new_from_icon_name("privacy-mic-symbolic");
    priv->label = gtk_label_new("Privacy");
    GtkWidget *hbox = shell_widget_pack_bar_box(priv->icon_img, priv->label);
    gtk_menu_button_set_child(GTK_MENU_BUTTON(priv->button), hbox);

    /* Build Popover */
    priv->popover = build_privacy_popover(priv);
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(priv->button), priv->popover);

    update_privacy_ui(priv);

    return (ShellWidget *)priv;
}

static void
privacy_widget_destroy(ShellWidget *widget)
{
    PrivacyWidget *priv = (PrivacyWidget *)widget;
    if (priv == NULL)
        return;

    privacy_widget_stop_monitors(priv);

    if (priv->settings_btn)
        g_signal_handlers_disconnect_by_data(priv->settings_btn, priv);
    if (priv->pending_pa_queries) {
        g_ptr_array_free(priv->pending_pa_queries, TRUE);
        priv->pending_pa_queries = NULL;
    }
    if (priv->video_watches) {
        g_hash_table_destroy(priv->video_watches);
        priv->video_watches = NULL;
    }
    g_free(priv);
}

static GtkWidget *
privacy_widget_get_widget(ShellWidget *widget)
{
    PrivacyWidget *priv = (PrivacyWidget *)widget;
    return priv->button;
}

static void
privacy_widget_enable(ShellWidget *widget)
{
    PrivacyWidget *priv = (PrivacyWidget *)widget;
    if (!priv)
        return;

    if (priv->icon_img)
        gtk_image_set_pixel_size(GTK_IMAGE(priv->icon_img), shell_widget_get_icon_size(widget));
    shell_widget_apply_mode_visibility(widget->mode, priv->icon_img, priv->label);

    if (!priv->enabled) {
        priv->enabled = TRUE;
        priv->cancellable = g_cancellable_new();

        if (!shell_pa_conn_open(&priv->pa, "shell-privacy-widget",
                                privacy_pa_state_cb, privacy_pa_drop_cb, priv)) {
            privacy_start_alsa_fallback(priv);
        }

        privacy_start_inotify(priv);
        privacy_dispatch_camera_scan(priv);
    }

    update_privacy_ui(priv);
}

static void
privacy_widget_disable(ShellWidget *widget)
{
    PrivacyWidget *priv = (PrivacyWidget *)widget;
    privacy_widget_stop_monitors(priv);
}

static void
privacy_widget_set_active(ShellWidget *widget, gboolean active G_GNUC_UNUSED)
{
    PrivacyWidget *priv = (PrivacyWidget *)widget;
    if (!priv || !priv->enabled)
        return;

    if (!shell_app_is_session_active(widget->app)) {
        privacy_stop_alsa_fallback(priv);
        privacy_stop_cam_fallback(priv);
        return;
    }

    if (!priv->pa_connected)
        privacy_start_alsa_fallback(priv);
    if (priv->cam_fallback_wanted)
        privacy_start_cam_fallback(priv);
}

const ShellWidgetClass privacy_widget_class = {
    .id = "privacy",
    .name = "Privacy Indicators",
    .create = privacy_widget_create,
    .destroy = privacy_widget_destroy,
    .get_widget = privacy_widget_get_widget,
    .enable = privacy_widget_enable,
    .disable = privacy_widget_disable,
    .set_active = privacy_widget_set_active,
};
