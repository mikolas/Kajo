/* Volume widget - PulseAudio/PipeWire integration with rich audio popover */

#include <gtk/gtk.h>
#include <pulse/pulseaudio.h>
#include <pulse/glib-mainloop.h>

#include "widget.h"
#include "../audio/pa_conn.h"
#include "../common/kajo_widget_detach.h"
#include "../osd/osd.h"
#include "../shell.h"

extern const ShellWidgetClass volume_widget_class;

typedef struct {
    ShellWidget base;
    ShellCompositor *compositor;
    GtkWidget *button;          /* GtkMenuButton */
    GtkEventController *scroll_ctrl;
    GtkWidget *button_box;      /* icon + label inside button */
    GtkWidget *icon;
    GtkWidget *label;
    GtkWidget *popover;
    GtkWidget *master_scale;    /* volume slider */
    GtkWidget *mute_button;
    GtkWidget *settings_btn;
    GtkWidget *device_dropdown; /* GtkDropDown for output devices */
    GtkStringList *string_list;
    GPtrArray *sink_names;
    GPtrArray *pending_tags;
    gboolean updating_dropdown;
    GtkWidget *apps_box;        /* container for per-app sliders */
    GtkWidget *input_label;     /* source name */
    ShellPaConn pa;
    gchar *default_sink_name;
    gchar *default_source_name;
    guint8 sink_channels;
    guint32 volume_percent;     /* 0..150 */
    gboolean muted;
    gboolean initialized;
    guint sink_query_seq;
    guint sink_input_query_seq;
} VolumeWidget;

typedef struct {
    VolumeWidget *vol;
    guint query_seq;
} SinkQueryTag;

static void volume_query_default_sink(VolumeWidget *vol);
static void volume_query_sinks(VolumeWidget *vol);
static void volume_query_sink_inputs(VolumeWidget *vol);
static void volume_query_default_source(VolumeWidget *vol);
static void volume_sync_dropdown_selection(VolumeWidget *vol);
static void volume_master_scale_changed(GtkRange *range, gpointer userdata);
static void on_device_dropdown_selected(GObject *gobject, GParamSpec *pspec, gpointer userdata);

/* ─── UI update helpers ─── */

static const char *volume_icon_name(VolumeWidget *vol)
{
    if (vol->muted)
        return "audio-volume-muted-symbolic";
    if (vol->volume_percent <= 33)
        return "audio-volume-low-symbolic";
    if (vol->volume_percent <= 66)
        return "audio-volume-medium-symbolic";
    return "audio-volume-high-symbolic";
}

static void volume_update_icon(VolumeWidget *vol)
{
    gtk_image_set_from_icon_name(GTK_IMAGE(vol->icon), volume_icon_name(vol));

    gchar *text = g_strdup_printf("%u%%", vol->volume_percent);
    gtk_label_set_text(GTK_LABEL(vol->label), text);
    g_free(text);

    shell_widget_apply_mode_visibility(vol->base.mode, vol->icon, vol->label);

    if (vol->input_label) {
        gchar *badge = vol->muted ? g_strdup("[ MUTED ]") : g_strdup_printf("[ %u%% ]", vol->volume_percent);
        gtk_label_set_text(GTK_LABEL(vol->input_label), badge);
        if (vol->muted)
            gtk_widget_add_css_class(vol->input_label, "urgent");
        else
            gtk_widget_remove_css_class(vol->input_label, "urgent");
        g_free(badge);
    }

    if (vol->mute_button) {
        gtk_button_set_label(GTK_BUTTON(vol->mute_button),
                             vol->muted ? "UNMUTE SINK" : "MUTE SINK");
    }

    if (vol->muted)
        gtk_widget_add_css_class(vol->button, "muted");
    else
        gtk_widget_remove_css_class(vol->button, "muted");
}

/* ─── PulseAudio volume helpers ─── */

static pa_cvolume volume_make_cvolume(guint32 percent, int channels)
{
    pa_cvolume cv;
    pa_cvolume_init(&cv);
    cv.channels = (uint8_t)channels;
    pa_volume_t v = (pa_volume_t)((percent * PA_VOLUME_NORM + 50) / 100);
    pa_cvolume_set(&cv, cv.channels, v);
    return cv;
}

static guint32 volume_percent_from_cvolume(const pa_cvolume *cv)
{
    if (!cv || cv->channels == 0)
        return 0;
    pa_volume_t avg = pa_cvolume_avg(cv);
    return (guint32)((avg * 100 + PA_VOLUME_NORM / 2) / PA_VOLUME_NORM);
}

/* ─── Master volume / default sink callbacks ─── */

static void volume_sink_info_cb(pa_context *ctx G_GNUC_UNUSED, const pa_sink_info *info,
                                int eol, void *userdata)
{
    VolumeWidget *vol = userdata;

    if (eol > 0 || !info)
        return;

    /* Only update master from default sink */
    if (!vol->default_sink_name || g_strcmp0(info->name, vol->default_sink_name) != 0)
        return;

    if (info->volume.channels > 0)
        vol->sink_channels = info->volume.channels;

    guint32 new_percent = volume_percent_from_cvolume(&info->volume);
    gboolean new_muted = info->mute ? TRUE : FALSE;
    gboolean changed = (vol->volume_percent != new_percent || vol->muted != new_muted);

    vol->volume_percent = new_percent;
    vol->muted = new_muted;

    volume_update_icon(vol);

    /* Update master scale without retriggering the signal */
    if (vol->master_scale && GTK_IS_RANGE(vol->master_scale)) {
        g_signal_handlers_block_by_func(vol->master_scale,
                                        (gpointer)G_CALLBACK(volume_master_scale_changed), vol);
        gtk_range_set_value(GTK_RANGE(vol->master_scale), (double)vol->volume_percent);
        g_signal_handlers_unblock_by_func(vol->master_scale,
                                          (gpointer)G_CALLBACK(volume_master_scale_changed), vol);
    }

    if (!vol->initialized) {
        vol->initialized = TRUE;
    } else if (changed && vol->base.app && shell_app_is_session_active(vol->base.app)) {
        ShellOSD *osd = shell_app_get_osd(vol->base.app);
        if (osd) {
            shell_osd_show_volume(osd, vol->volume_percent, vol->muted);
        }
    }
}

static inline void
unref_pa_op(pa_operation *op)
{
    if (op)
        pa_operation_unref(op);
}

static void volume_server_info_cb(pa_context *ctx, const pa_server_info *info,
                                  void *userdata)
{
    VolumeWidget *vol = userdata;

    if (!info)
        return;

    if (info->default_sink_name) {
        g_free(vol->default_sink_name);
        vol->default_sink_name = g_strdup(info->default_sink_name);
    }
    if (info->default_source_name) {
        g_free(vol->default_source_name);
        vol->default_source_name = g_strdup(info->default_source_name);
    }

    if (vol->default_sink_name) {
        volume_sync_dropdown_selection(vol);
        unref_pa_op(pa_context_get_sink_info_by_name(ctx, vol->default_sink_name,
                                                     volume_sink_info_cb, vol));
    }
    volume_query_default_source(vol);
}

static void volume_query_default_sink(VolumeWidget *vol)
{
    if (!vol->pa.ctx ||
        pa_context_get_state(vol->pa.ctx) != PA_CONTEXT_READY)
        return;

    unref_pa_op(pa_context_get_server_info(vol->pa.ctx, volume_server_info_cb, vol));
}

/* ─── Output device list (sinks enumeration) ─── */

static void volume_sync_dropdown_selection(VolumeWidget *vol)
{
    if (!vol || !vol->device_dropdown || !vol->sink_names || !vol->default_sink_name)
        return;

    for (guint i = 0; i < vol->sink_names->len; i++) {
        const char *name = g_ptr_array_index(vol->sink_names, i);
        if (g_strcmp0(name, vol->default_sink_name) == 0) {
            g_signal_handlers_block_by_func(vol->device_dropdown, on_device_dropdown_selected, vol);
            gtk_drop_down_set_selected(GTK_DROP_DOWN(vol->device_dropdown), i);
            g_signal_handlers_unblock_by_func(vol->device_dropdown, on_device_dropdown_selected, vol);
            break;
        }
    }
}

static void on_device_dropdown_selected(GObject *gobject, GParamSpec *pspec G_GNUC_UNUSED, gpointer userdata)
{
    VolumeWidget *vol = userdata;
    if (vol->updating_dropdown || !vol->pa.ctx || !vol->sink_names)
        return;

    guint selected = gtk_drop_down_get_selected(GTK_DROP_DOWN(gobject));
    if (selected < vol->sink_names->len) {
        const char *sink_name = g_ptr_array_index(vol->sink_names, selected);
        if (sink_name && pa_context_get_state(vol->pa.ctx) == PA_CONTEXT_READY) {
            if (g_strcmp0(sink_name, vol->default_sink_name) != 0) {
                g_free(vol->default_sink_name);
                vol->default_sink_name = g_strdup(sink_name);
                unref_pa_op(pa_context_set_default_sink(vol->pa.ctx, sink_name, NULL, NULL));
                unref_pa_op(pa_context_get_sink_info_by_name(vol->pa.ctx, vol->default_sink_name,
                                                             volume_sink_info_cb, vol));
            }
        }
    }
}

static void volume_sink_list_cb(pa_context *ctx G_GNUC_UNUSED, const pa_sink_info *info,
                                int eol, void *userdata)
{
    SinkQueryTag *tag = userdata;
    if (!tag || !tag->vol) {
        g_free(tag);
        return;
    }
    VolumeWidget *vol = tag->vol;

    if (tag->query_seq != vol->sink_query_seq) {
        if (eol != 0) {
            if (vol->pending_tags)
                g_ptr_array_remove_fast(vol->pending_tags, tag);
            else
                g_free(tag);
        }
        return;
    }

    if (eol != 0) {
        vol->updating_dropdown = FALSE;
        volume_sync_dropdown_selection(vol);
        if (vol->pending_tags)
            g_ptr_array_remove_fast(vol->pending_tags, tag);
        else
            g_free(tag);
        return;
    }
    if (!info)
        return;

    /* Prevent duplicate entries if multiple queries are in flight */
    for (guint i = 0; i < vol->sink_names->len; i++) {
        const char *existing = g_ptr_array_index(vol->sink_names, i);
        if (g_strcmp0(existing, info->name) == 0)
            return;
    }

    const char *desc = (info->description && info->description[0] != '\0') ? info->description : info->name;
    g_ptr_array_add(vol->sink_names, g_strdup(info->name));
    gtk_string_list_append(vol->string_list, desc);

    if (vol->default_sink_name && g_strcmp0(info->name, vol->default_sink_name) == 0) {
        if (info->volume.channels > 0)
            vol->sink_channels = info->volume.channels;
        volume_sync_dropdown_selection(vol);
    }
}

static void volume_clear_container(GtkWidget *container, VolumeWidget *vol)
{
    if (!container)
        return;
    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(container)) != NULL) {
        if (vol) {
            for (GtkWidget *sub = gtk_widget_get_first_child(child);
                 sub != NULL;
                 sub = gtk_widget_get_next_sibling(sub)) {
                g_signal_handlers_disconnect_by_data(sub, vol);
            }
        }
        gtk_box_remove(GTK_BOX(container), child);
    }
}

static void volume_query_sinks(VolumeWidget *vol)
{
    if (!vol->pa.ctx ||
        pa_context_get_state(vol->pa.ctx) != PA_CONTEXT_READY)
        return;

    vol->sink_query_seq++;
    vol->updating_dropdown = TRUE;

    if (vol->sink_names)
        g_ptr_array_set_size(vol->sink_names, 0);

    GtkStringList *new_list = gtk_string_list_new(NULL);
    if (vol->string_list) {
        g_object_unref(vol->string_list);
    }
    vol->string_list = new_list;

    if (vol->device_dropdown) {
        gtk_drop_down_set_model(GTK_DROP_DOWN(vol->device_dropdown), G_LIST_MODEL(vol->string_list));
    }

    SinkQueryTag *tag = g_new0(SinkQueryTag, 1);
    tag->vol = vol;
    tag->query_seq = vol->sink_query_seq;
    if (vol->pending_tags)
        g_ptr_array_add(vol->pending_tags, tag);

    pa_operation *op = pa_context_get_sink_info_list(vol->pa.ctx, volume_sink_list_cb, tag);
    if (!op) {
        vol->updating_dropdown = FALSE;
        if (vol->pending_tags)
            g_ptr_array_remove_fast(vol->pending_tags, tag);
        else
            g_free(tag);
    } else {
        pa_operation_unref(op);
    }
}

/* ─── Per-application volume (sink-inputs) ─── */

static void volume_app_scale_changed(GtkRange *range, gpointer userdata)
{
    VolumeWidget *vol = userdata;
    guint32 idx = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(range), "sink-input-index"));
    guint32 channels = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(range), "channels"));

    if (!vol->pa.ctx ||
        pa_context_get_state(vol->pa.ctx) != PA_CONTEXT_READY)
        return;

    guint32 percent = (guint32)gtk_range_get_value(range);
    pa_cvolume cv = volume_make_cvolume(percent, channels > 0 ? (int)channels : 2);

    unref_pa_op(pa_context_set_sink_input_volume(vol->pa.ctx, idx, &cv, NULL, NULL));
}

static GtkWidget *
volume_find_app_row(VolumeWidget *vol, guint32 idx)
{
    if (!vol || !vol->apps_box)
        return NULL;
    for (GtkWidget *child = gtk_widget_get_first_child(vol->apps_box);
         child != NULL;
         child = gtk_widget_get_next_sibling(child)) {
        if (GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(child), "sink-input-index")) == idx)
            return child;
    }
    return NULL;
}

static void volume_sink_input_list_cb(pa_context *ctx G_GNUC_UNUSED,
                                      const pa_sink_input_info *info,
                                      int eol, void *userdata)
{
    SinkQueryTag *tag = userdata;
    if (!tag || !tag->vol)
        return;

    VolumeWidget *vol = tag->vol;
    if (tag->query_seq != vol->sink_input_query_seq) {
        if (eol != 0) {
            if (vol->pending_tags)
                g_ptr_array_remove_fast(vol->pending_tags, tag);
            else
                g_free(tag);
        }
        return;
    }

    if (eol != 0) {
        if (eol > 0 && vol->apps_box) {
            GtkWidget *child = gtk_widget_get_first_child(vol->apps_box);
            while (child != NULL) {
                GtkWidget *next = gtk_widget_get_next_sibling(child);
                guint seen = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(child), "seen-seq"));
                if (seen != tag->query_seq) {
                    kajo_widget_disconnect_tree_by_data(child, vol);
                    gtk_box_remove(GTK_BOX(vol->apps_box), child);
                }
                child = next;
            }
        }
        if (vol->pending_tags)
            g_ptr_array_remove_fast(vol->pending_tags, tag);
        else
            g_free(tag);
        return;
    }

    if (!info || !vol->apps_box)
        return;

    /* Get application name */
    const char *app_name = pa_proplist_gets(info->proplist, PA_PROP_APPLICATION_NAME);
    if (!app_name)
        app_name = "Unknown";

    guint32 percent = volume_percent_from_cvolume(&info->volume);
    gchar app_title[128];
    snprintf(app_title, sizeof(app_title), "%s (%u%%)", app_name, percent);

    GtkWidget *row = volume_find_app_row(vol, info->index);
    if (row) {
        g_object_set_data(G_OBJECT(row), "seen-seq", GUINT_TO_POINTER(tag->query_seq));
        GtkWidget *name_label = g_object_get_data(G_OBJECT(row), "row-label");
        GtkWidget *scale = g_object_get_data(G_OBJECT(row), "row-scale");
        if (name_label && GTK_IS_LABEL(name_label))
            gtk_label_set_text(GTK_LABEL(name_label), app_title);
        if (scale && GTK_IS_RANGE(scale)) {
            g_object_set_data(G_OBJECT(scale), "channels",
                              GUINT_TO_POINTER((guint32)info->volume.channels));
            if ((gtk_widget_get_state_flags(scale) & GTK_STATE_FLAG_ACTIVE) == 0) {
                g_signal_handlers_block_by_func(scale,
                                                (gpointer)G_CALLBACK(volume_app_scale_changed), vol);
                gtk_range_set_value(GTK_RANGE(scale), (double)percent);
                g_signal_handlers_unblock_by_func(scale,
                                                  (gpointer)G_CALLBACK(volume_app_scale_changed), vol);
            }
        }
        return;
    }

    row = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    GtkWidget *name_label = gtk_label_new(app_title);
    gtk_label_set_xalign(GTK_LABEL(name_label), 0.0f);
    gtk_box_append(GTK_BOX(row), name_label);

    GtkWidget *scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 150, 1);
    gtk_scale_set_draw_value(GTK_SCALE(scale), TRUE);
    gtk_widget_set_hexpand(scale, TRUE);
    gtk_range_set_value(GTK_RANGE(scale), (double)percent);

    g_object_set_data(G_OBJECT(row), "sink-input-index", GUINT_TO_POINTER(info->index));
    g_object_set_data(G_OBJECT(row), "row-label", name_label);
    g_object_set_data(G_OBJECT(row), "row-scale", scale);
    g_object_set_data(G_OBJECT(row), "seen-seq", GUINT_TO_POINTER(tag->query_seq));

    g_object_set_data(G_OBJECT(scale), "sink-input-index",
                      GUINT_TO_POINTER(info->index));
    g_object_set_data(G_OBJECT(scale), "channels",
                      GUINT_TO_POINTER((guint32)info->volume.channels));

    g_signal_connect(scale, "value-changed",
                     G_CALLBACK(volume_app_scale_changed), vol);

    gtk_box_append(GTK_BOX(row), scale);
    gtk_box_append(GTK_BOX(vol->apps_box), row);
}

static void volume_query_sink_inputs(VolumeWidget *vol)
{
    if (!vol->pa.ctx ||
        pa_context_get_state(vol->pa.ctx) != PA_CONTEXT_READY)
        return;

    vol->sink_input_query_seq++;

    SinkQueryTag *tag = g_new0(SinkQueryTag, 1);
    tag->vol = vol;
    tag->query_seq = vol->sink_input_query_seq;
    if (vol->pending_tags)
        g_ptr_array_add(vol->pending_tags, tag);

    pa_operation *op = pa_context_get_sink_input_info_list(vol->pa.ctx,
                                                           volume_sink_input_list_cb, tag);
    if (!op) {
        if (vol->pending_tags)
            g_ptr_array_remove_fast(vol->pending_tags, tag);
        else
            g_free(tag);
    } else {
        pa_operation_unref(op);
    }
}

/* ─── Input (source/microphone) ─── */

static void volume_source_info_cb(pa_context *ctx G_GNUC_UNUSED, const pa_source_info *info,
                                  int eol, void *userdata)
{
    VolumeWidget *vol = userdata;

    if (eol > 0 || !info)
        return;

    if (!vol->default_source_name ||
        g_strcmp0(info->name, vol->default_source_name) != 0)
        return;

    guint32 percent = volume_percent_from_cvolume(&info->volume);

    const char *desc = info->description ? info->description : info->name;
    gchar input_buf[128];
    snprintf(input_buf, sizeof(input_buf), "Input: %s (%u%%)", desc, percent);
    if (vol->input_label) {
        gtk_widget_set_tooltip_text(vol->input_label, input_buf);
    }
}

static void volume_query_default_source(VolumeWidget *vol)
{
    if (!vol->pa.ctx ||
        pa_context_get_state(vol->pa.ctx) != PA_CONTEXT_READY ||
        !vol->default_source_name)
        return;

    unref_pa_op(pa_context_get_source_info_by_name(vol->pa.ctx, vol->default_source_name,
                                                   volume_source_info_cb, vol));
}

/* ─── Subscription callback ─── */

static void volume_subscription_cb(pa_context *ctx G_GNUC_UNUSED,
                                   pa_subscription_event_type_t type,
                                   uint32_t idx G_GNUC_UNUSED, void *userdata)
{
    VolumeWidget *vol = userdata;
    unsigned facility = type & PA_SUBSCRIPTION_EVENT_FACILITY_MASK;
    unsigned ev_type = type & PA_SUBSCRIPTION_EVENT_TYPE_MASK;

    if (facility == PA_SUBSCRIPTION_EVENT_SERVER) {
        volume_query_default_sink(vol);
        volume_query_sinks(vol);
    } else if (facility == PA_SUBSCRIPTION_EVENT_SINK) {
        volume_query_default_sink(vol);
        if (ev_type == PA_SUBSCRIPTION_EVENT_NEW ||
            ev_type == PA_SUBSCRIPTION_EVENT_REMOVE) {
            volume_query_sinks(vol);
        }
    } else if (facility == PA_SUBSCRIPTION_EVENT_SINK_INPUT) {
        if (vol->popover && gtk_widget_get_mapped(vol->popover)) {
            volume_query_sink_inputs(vol);
        }
    } else if (facility == PA_SUBSCRIPTION_EVENT_SOURCE) {
        volume_query_default_source(vol);
    }
}

/* ─── PA context state callback & auto-reconnect ─── */



/* Shared reconnect/teardown lives in ShellPaConn (src/audio/pa_conn.c). */
static void volume_pa_drop_cb(gpointer userdata)
{
    VolumeWidget *vol = userdata;
    vol->initialized = FALSE;
    vol->sink_query_seq++;
    vol->sink_input_query_seq++;
    if (vol->pending_tags)
        g_ptr_array_set_size(vol->pending_tags, 0);
}

static void volume_context_state_cb(pa_context *ctx, pa_context_state_t state, gpointer userdata)
{
    VolumeWidget *vol = userdata;

    switch (state) {
    case PA_CONTEXT_READY:
        if (vol->pending_tags)
            g_ptr_array_set_size(vol->pending_tags, 0);
        pa_context_set_subscribe_callback(ctx, volume_subscription_cb, vol);
        unref_pa_op(pa_context_subscribe(ctx,
            PA_SUBSCRIPTION_MASK_SINK |
            PA_SUBSCRIPTION_MASK_SINK_INPUT |
            PA_SUBSCRIPTION_MASK_SOURCE |
            PA_SUBSCRIPTION_MASK_SERVER,
            NULL, NULL));
        volume_query_default_sink(vol);
        volume_query_sinks(vol);
        if (vol->popover && gtk_widget_get_mapped(vol->popover)) {
            volume_query_sink_inputs(vol);
        }
        break;
    case PA_CONTEXT_FAILED:
    case PA_CONTEXT_TERMINATED:
        gtk_label_set_text(GTK_LABEL(vol->label), "--");
        gtk_image_set_from_icon_name(GTK_IMAGE(vol->icon),
                                     "audio-volume-muted-symbolic");
        break;
    default:
        break;
    }
}


/* ─── UI interaction handlers ─── */

static void volume_set_volume_absolute(VolumeWidget *vol, guint32 percent)
{
    if (!vol->pa.ctx ||
        pa_context_get_state(vol->pa.ctx) != PA_CONTEXT_READY)
        return;

    const char *sink = vol->default_sink_name ? vol->default_sink_name : "@DEFAULT_SINK@";
    int channels = vol->sink_channels > 0 ? (int)vol->sink_channels : 2;
    pa_cvolume cv = volume_make_cvolume(percent, channels);
    unref_pa_op(pa_context_set_sink_volume_by_name(vol->pa.ctx, sink,
                                                   &cv, NULL, NULL));
}

static void volume_set_volume(VolumeWidget *vol, gint delta_percent)
{
    gint new_percent = (gint)vol->volume_percent + delta_percent;
    if (new_percent < 0) new_percent = 0;
    if (new_percent > 150) new_percent = 150;

    volume_set_volume_absolute(vol, (guint32)new_percent);
}

static gboolean volume_scroll_cb(GtkEventControllerScroll *controller G_GNUC_UNUSED,
                                 double dx G_GNUC_UNUSED, double dy, gpointer userdata)
{
    VolumeWidget *vol = userdata;

    if (dy < 0)
        volume_set_volume(vol, 5);
    else if (dy > 0)
        volume_set_volume(vol, -5);

    return TRUE;
}

static void volume_master_scale_changed(GtkRange *range, gpointer userdata)
{
    VolumeWidget *vol = userdata;
    guint32 percent = (guint32)gtk_range_get_value(range);
    volume_set_volume_absolute(vol, percent);
}

static void volume_mute_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer userdata)
{
    VolumeWidget *vol = userdata;

    if (!vol->pa.ctx ||
        pa_context_get_state(vol->pa.ctx) != PA_CONTEXT_READY)
        return;

    const char *sink = vol->default_sink_name ? vol->default_sink_name : "@DEFAULT_SINK@";
    unref_pa_op(pa_context_set_sink_mute_by_name(vol->pa.ctx, sink,
                                                 !vol->muted, NULL, NULL));
}

void volume_widget_change_volume(ShellWidget *widget, gint delta_percent)
{
    if (!widget) return;
    VolumeWidget *vol = (VolumeWidget *)widget;
    volume_set_volume(vol, delta_percent);
}

void volume_widget_toggle_mute(ShellWidget *widget)
{
    if (!widget) return;
    VolumeWidget *vol = (VolumeWidget *)widget;
    volume_mute_clicked(NULL, vol);
}

/* ─── Declarative GtkPopover Template Subclass ─── */

typedef struct _ShellVolumePopover {
    GtkPopover parent_instance;

    GtkWidget *input_label;
    GtkWidget *master_scale;
    GtkWidget *device_dropdown;
    GtkWidget *apps_box;
    GtkWidget *mute_button;
    GtkWidget *settings_btn;
    gboolean   template_disposed;
} ShellVolumePopover;

typedef struct _ShellVolumePopoverClass {
    GtkPopoverClass parent_class;
} ShellVolumePopoverClass;

G_DEFINE_TYPE(ShellVolumePopover, shell_volume_popover, GTK_TYPE_POPOVER)

static void
shell_volume_popover_dispose(GObject *object)
{
    ShellVolumePopover *self = (ShellVolumePopover *)object;
    if (!self->template_disposed) {
        self->template_disposed = TRUE;
        gtk_widget_dispose_template(GTK_WIDGET(self), shell_volume_popover_get_type());
    }
    G_OBJECT_CLASS(shell_volume_popover_parent_class)->dispose(object);
}

static void
shell_volume_popover_init(ShellVolumePopover *self)
{
    gtk_widget_init_template(GTK_WIDGET(self));
}

static void
shell_volume_popover_class_init(ShellVolumePopoverClass *klass)
{
    G_OBJECT_CLASS(klass)->dispose = shell_volume_popover_dispose;
    GtkWidgetClass *widget_class = GTK_WIDGET_CLASS(klass);

    gtk_widget_class_set_template_from_resource(
        widget_class, "/org/kajo/shell/ui/volume_popover.ui");

    gtk_widget_class_bind_template_child(widget_class, ShellVolumePopover, input_label);
    gtk_widget_class_bind_template_child(widget_class, ShellVolumePopover, master_scale);
    gtk_widget_class_bind_template_child(widget_class, ShellVolumePopover, device_dropdown);
    gtk_widget_class_bind_template_child(widget_class, ShellVolumePopover, apps_box);
    gtk_widget_class_bind_template_child(widget_class, ShellVolumePopover, mute_button);
    gtk_widget_class_bind_template_child(widget_class, ShellVolumePopover, settings_btn);
}

/* ─── Popover construction ─── */

static void
on_volume_settings_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    VolumeWidget *vol = user_data;
    shell_spawn_settings("audio", vol ? vol->popover : NULL);
}

static void
on_volume_popover_map(GtkWidget *widget G_GNUC_UNUSED, gpointer user_data)
{
    VolumeWidget *vol = user_data;
    if (!vol)
        return;
    volume_query_default_sink(vol);
    volume_query_sinks(vol);
    volume_query_sink_inputs(vol);
}

static GtkWidget *volume_build_popover(VolumeWidget *vol)
{
    ShellVolumePopover *popover = g_object_new(shell_volume_popover_get_type(), NULL);

    vol->input_label = popover->input_label;
    vol->master_scale = popover->master_scale;
    vol->device_dropdown = popover->device_dropdown;
    vol->apps_box = popover->apps_box;
    vol->mute_button = popover->mute_button;
    vol->settings_btn = popover->settings_btn;

    vol->string_list = gtk_string_list_new(NULL);
    gtk_drop_down_set_model(GTK_DROP_DOWN(vol->device_dropdown), G_LIST_MODEL(vol->string_list));

    g_signal_connect(vol->master_scale, "value-changed",
                     G_CALLBACK(volume_master_scale_changed), vol);

    g_signal_connect(vol->device_dropdown, "notify::selected",
                     G_CALLBACK(on_device_dropdown_selected), vol);

    g_signal_connect(vol->mute_button, "clicked",
                     G_CALLBACK(volume_mute_clicked), vol);

    g_signal_connect(popover->settings_btn, "clicked",
                     G_CALLBACK(on_volume_settings_clicked), vol);

    g_signal_connect(popover, "map",
                     G_CALLBACK(on_volume_popover_map), vol);

    return GTK_WIDGET(popover);
}

/* ─── Widget lifecycle ─── */

static ShellWidget *volume_create(ShellCompositor *compositor)
{
    VolumeWidget *vol = g_new0(VolumeWidget, 1);
    vol->base.klass = &volume_widget_class;
    vol->compositor = compositor;
    vol->sink_channels = 2;
    vol->sink_names = g_ptr_array_new_with_free_func(g_free);
    vol->pending_tags = g_ptr_array_new_with_free_func(g_free);

    /* Panel button: GtkMenuButton (flat) with icon + label */
    vol->button = gtk_menu_button_new();
    gtk_menu_button_set_has_frame(GTK_MENU_BUTTON(vol->button), FALSE);
    gtk_widget_add_css_class(vol->button, "flat");
    gtk_widget_add_css_class(vol->button, "shell-widget");
    gtk_widget_add_css_class(vol->button, "shell-widget-volume");

    vol->icon = gtk_image_new_from_icon_name("audio-volume-muted-symbolic");
    gtk_image_set_pixel_size(GTK_IMAGE(vol->icon), shell_widget_get_icon_size((ShellWidget *)vol));
    vol->label = gtk_label_new("--");
    vol->button_box = shell_widget_pack_bar_box(vol->icon, vol->label);
    gtk_menu_button_set_child(GTK_MENU_BUTTON(vol->button), vol->button_box);

    /* Build popover and attach to button */
    vol->popover = volume_build_popover(vol);
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(vol->button), vol->popover);

    /* Scroll controller on button for volume adjustment */
    vol->scroll_ctrl = gtk_event_controller_scroll_new(
        GTK_EVENT_CONTROLLER_SCROLL_VERTICAL |
        GTK_EVENT_CONTROLLER_SCROLL_DISCRETE);
    g_signal_connect(vol->scroll_ctrl, "scroll", G_CALLBACK(volume_scroll_cb), vol);
    gtk_widget_add_controller(vol->button, vol->scroll_ctrl);

    /* Connect to PulseAudio */
    shell_pa_conn_open(&vol->pa, "shell-volume-widget", volume_context_state_cb,
                       volume_pa_drop_cb, vol);

    return (ShellWidget *)vol;
}

static void volume_destroy(ShellWidget *widget)
{
    VolumeWidget *vol = (VolumeWidget *)widget;

    vol->sink_query_seq++;
    vol->sink_input_query_seq++;

    if (vol->scroll_ctrl) {
        g_signal_handlers_disconnect_by_data(vol->scroll_ctrl, vol);
        if (vol->button && gtk_event_controller_get_widget(vol->scroll_ctrl) == vol->button)
            gtk_widget_remove_controller(vol->button, vol->scroll_ctrl);
        vol->scroll_ctrl = NULL;
    }
    if (vol->button)
        kajo_widget_disconnect_tree_by_data(vol->button, vol);
    if (vol->popover)
        kajo_widget_disconnect_tree_by_data(vol->popover, vol);
    if (vol->apps_box)
        volume_clear_container(vol->apps_box, vol);

    if (vol->sink_names) {
        g_ptr_array_free(vol->sink_names, TRUE);
        vol->sink_names = NULL;
    }

    shell_pa_conn_close(&vol->pa);

    if (vol->pending_tags) {
        g_ptr_array_free(vol->pending_tags, TRUE);
        vol->pending_tags = NULL;
    }

    if (vol->string_list) {
        g_clear_object(&vol->string_list);
    }
    g_free(vol->default_sink_name);
    g_free(vol->default_source_name);
    g_free(vol);
}

static GtkWidget *volume_get_widget(ShellWidget *widget)
{
    VolumeWidget *vol = (VolumeWidget *)widget;
    return vol->button;
}

static void volume_enable(ShellWidget *widget)
{
    VolumeWidget *vol = (VolumeWidget *)widget;
    if (vol) {
        if (vol->icon)
            gtk_image_set_pixel_size(GTK_IMAGE(vol->icon), shell_widget_get_icon_size(widget));
        shell_widget_apply_mode_visibility(widget->mode, vol->icon, vol->label);
    }
}

static void volume_disable(ShellWidget *widget)
{
    (void)widget;
}

const ShellWidgetClass volume_widget_class = {
    .id         = "volume",
    .name       = "Volume",
    .create     = volume_create,
    .destroy    = volume_destroy,
    .get_widget = volume_get_widget,
    .enable     = volume_enable,
    .disable    = volume_disable,
};
