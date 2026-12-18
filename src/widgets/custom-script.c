#include "widget.h"
#include "../common/alive_token.h"
#include <gio/gio.h>
#include <gtk/gtk.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const ShellWidgetClass custom_script_widget_class;

typedef struct {
    ShellWidget base;
    ShellCompositor *compositor;
    GtkWidget *button;
    GtkWidget *icon_img;
    GtkWidget *label;
    GtkGesture *right_click;

    gchar *exec_cmd;
    gchar *click_left_cmd;
    gchar *click_right_cmd;
    gint interval_sec;
    guint timer_id;
    KajoAliveToken *alive;
    GSubprocess *active_proc;
    GCancellable *proc_cancel;
    gboolean enabled;
    gboolean panel_active;
} CustomScriptWidget;

static void run_script_update(CustomScriptWidget *cs);
static gboolean custom_script_should_poll(const CustomScriptWidget *cs);
static void custom_script_stop_polling(CustomScriptWidget *cs);
static void custom_script_sync_timer(CustomScriptWidget *cs, gboolean run_now);

static void
on_script_btn_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    CustomScriptWidget *cs = user_data;
    if (cs && cs->click_left_cmd != NULL && cs->click_left_cmd[0] != '\0') {
        kajo_spawn_detached_command_line(cs->click_left_cmd, NULL);
    }
}

static void
on_script_right_clicked(GtkGestureClick *gesture G_GNUC_UNUSED,
                        gint n_press G_GNUC_UNUSED,
                        gdouble x G_GNUC_UNUSED,
                        gdouble y G_GNUC_UNUSED,
                        gpointer user_data)
{
    CustomScriptWidget *cs = user_data;
    if (cs && cs->click_right_cmd != NULL && cs->click_right_cmd[0] != '\0') {
        kajo_spawn_detached_command_line(cs->click_right_cmd, NULL);
    }
}

static gboolean on_cs_timer_tick(gpointer user_data);

void
custom_script_widget_configure(ShellWidget *widget, const ShellWidgetConfig *wc)
{
    CustomScriptWidget *cs = (CustomScriptWidget *)widget;
    if (!cs || !wc)
        return;

    gboolean interval_changed = FALSE;
    gboolean exec_cmd_changed = FALSE;

    if (wc->interval_sec > 0 && wc->interval_sec != cs->interval_sec) {
        cs->interval_sec = wc->interval_sec;
        interval_changed = TRUE;
    }

    const gchar *new_exec = (wc->exec_cmd && *wc->exec_cmd) ? wc->exec_cmd : NULL;
    if (g_strcmp0(cs->exec_cmd, new_exec) != 0) {
        exec_cmd_changed = TRUE;
        gchar *copy = g_strdup(new_exec);
        g_free(cs->exec_cmd);
        cs->exec_cmd = copy;
    }

    const gchar *new_left = (wc->click_left_cmd && *wc->click_left_cmd) ? wc->click_left_cmd : NULL;
    if (g_strcmp0(cs->click_left_cmd, new_left) != 0) {
        gchar *copy = g_strdup(new_left);
        g_free(cs->click_left_cmd);
        cs->click_left_cmd = copy;
    }

    const gchar *new_right = (wc->click_right_cmd && *wc->click_right_cmd) ? wc->click_right_cmd : NULL;
    if (g_strcmp0(cs->click_right_cmd, new_right) != 0) {
        gchar *copy = g_strdup(new_right);
        g_free(cs->click_right_cmd);
        cs->click_right_cmd = copy;
    }

    if (interval_changed && cs->timer_id != 0) {
        g_source_remove(cs->timer_id);
        cs->timer_id = 0;
    }

    if (cs->enabled) {
        custom_script_sync_timer(cs, exec_cmd_changed);
    }
}

typedef struct {
    KajoAliveToken *alive;
    GCancellable   *cancellable;
} ScriptRunCtx;

static void
script_run_ctx_free(ScriptRunCtx *ctx)
{
    if (!ctx) return;
    g_clear_pointer(&ctx->alive, kajo_alive_token_unref);
    g_clear_object(&ctx->cancellable);
    g_free(ctx);
}

static void
custom_script_cancel_inflight(CustomScriptWidget *cs)
{
    if (!cs) return;
    if (cs->proc_cancel) {
        g_cancellable_cancel(cs->proc_cancel);
        g_clear_object(&cs->proc_cancel);
    }
    if (cs->active_proc) {
        g_subprocess_force_exit(cs->active_proc);
        g_clear_object(&cs->active_proc);
    }
}

static void
on_script_communicate_done(GObject *source, GAsyncResult *res, gpointer user_data)
{
    ScriptRunCtx *ctx = user_data;
    g_autofree gchar *stdout_buf = NULL;
    g_autoptr(GError) err = NULL;

    gboolean ok = g_subprocess_communicate_utf8_finish(
        G_SUBPROCESS(source), res, &stdout_buf, NULL, &err);

    if (g_cancellable_is_cancelled(ctx->cancellable) ||
        g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        script_run_ctx_free(ctx);
        return;
    }

    CustomScriptWidget *cs = kajo_alive_token_get(ctx->alive);
    if (!cs || ctx->cancellable != cs->proc_cancel) {
        script_run_ctx_free(ctx);
        return;
    }

    g_clear_object(&cs->active_proc);
    g_clear_object(&cs->proc_cancel);
    script_run_ctx_free(ctx);

    if (ok && stdout_buf && cs->label) {
        /* Keep first line (matching previous single-line reader behavior) */
        gsize line_len = strcspn(stdout_buf, "\r\n");
        stdout_buf[line_len] = '\0';
        g_strstrip(stdout_buf);
        if (stdout_buf[0] != '\0') {
            gtk_label_set_text(GTK_LABEL(cs->label), stdout_buf);
            shell_widget_apply_mode_visibility(cs->base.mode, cs->icon_img, cs->label);
        }
    }
}

static void
run_script_update(CustomScriptWidget *cs)
{
    if (cs->exec_cmd == NULL || cs->exec_cmd[0] == '\0') {
        gtk_label_set_text(GTK_LABEL(cs->label), "Custom");
        return;
    }

    gchar **argv = NULL;
    gint argc = 0;
    if (!g_shell_parse_argv(cs->exec_cmd, &argc, &argv, NULL) || !argv || !argv[0]) {
        g_strfreev(argv);
        return;
    }

    custom_script_cancel_inflight(cs);

    g_autoptr(GSubprocessLauncher) launcher = g_subprocess_launcher_new(
        G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE);
    GSubprocess *proc = g_subprocess_launcher_spawnv(launcher, (const gchar *const *)argv, NULL);
    g_strfreev(argv);
    if (!proc)
        return;

    cs->active_proc = proc;
    cs->proc_cancel = g_cancellable_new();
    ScriptRunCtx *ctx = g_new0(ScriptRunCtx, 1);
    ctx->alive = kajo_alive_token_ref(cs->alive);
    ctx->cancellable = g_object_ref(cs->proc_cancel);

    g_subprocess_communicate_utf8_async(
        cs->active_proc, NULL, cs->proc_cancel, on_script_communicate_done, ctx);
}

static gboolean
custom_script_should_poll(const CustomScriptWidget *cs)
{
    if (!cs || !cs->enabled || !cs->panel_active)
        return FALSE;
    if (cs->exec_cmd == NULL || cs->exec_cmd[0] == '\0')
        return FALSE;
    return (cs->base.mode == WIDGET_MODE_LABEL ||
            cs->base.mode == WIDGET_MODE_FULL);
}

static void
custom_script_stop_polling(CustomScriptWidget *cs)
{
    if (!cs)
        return;
    if (cs->timer_id != 0) {
        g_source_remove(cs->timer_id);
        cs->timer_id = 0;
    }
    custom_script_cancel_inflight(cs);
}

static void
custom_script_sync_timer(CustomScriptWidget *cs, gboolean run_now)
{
    if (!cs)
        return;

    if (custom_script_should_poll(cs)) {
        if (run_now || cs->timer_id == 0) {
            run_script_update(cs);
        }
        if (cs->timer_id == 0) {
            gint interval = cs->interval_sec > 0 ? cs->interval_sec : 5;
            cs->timer_id = g_timeout_add_seconds((guint)interval, on_cs_timer_tick, cs);
        }
    } else {
        custom_script_stop_polling(cs);
    }
}

static gboolean
on_cs_timer_tick(gpointer user_data)
{
    CustomScriptWidget *cs = user_data;
    if (!custom_script_should_poll(cs)) {
        if (cs)
            cs->timer_id = 0;
        return G_SOURCE_REMOVE;
    }
    run_script_update(cs);
    return G_SOURCE_CONTINUE;
}

static ShellWidget *
custom_script_widget_create(ShellCompositor *compositor)
{
    CustomScriptWidget *cs = g_new0(CustomScriptWidget, 1);
    cs->base.klass = &custom_script_widget_class;
    cs->compositor = compositor;
    cs->alive = kajo_alive_token_new(cs);
    cs->interval_sec = 5;
    cs->exec_cmd = g_strdup("echo 'Script'");

    cs->button = gtk_button_new();
    gtk_button_set_has_frame(GTK_BUTTON(cs->button), FALSE);
    gtk_widget_add_css_class(cs->button, "shell-widget");
    gtk_widget_add_css_class(cs->button, "shell-widget-custom");

    cs->icon_img = gtk_image_new_from_icon_name("fl-terminal-symbolic");
    cs->label = gtk_label_new("Script");
    GtkWidget *hbox = shell_widget_pack_bar_box(cs->icon_img, cs->label);
    gtk_button_set_child(GTK_BUTTON(cs->button), hbox);

    g_signal_connect(cs->button, "clicked", G_CALLBACK(on_script_btn_clicked), cs);

    cs->right_click = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(cs->right_click), 3);
    g_signal_connect(cs->right_click, "pressed", G_CALLBACK(on_script_right_clicked), cs);
    gtk_widget_add_controller(cs->button, GTK_EVENT_CONTROLLER(cs->right_click));

    return (ShellWidget *)cs;
}

static void
custom_script_widget_destroy(ShellWidget *widget)
{
    CustomScriptWidget *cs = (CustomScriptWidget *)widget;
    if (cs == NULL)
        return;

    if (cs->button) {
        g_signal_handlers_disconnect_by_data(cs->button, cs);
    }
    if (cs->right_click) {
        g_signal_handlers_disconnect_by_data(cs->right_click, cs);
        cs->right_click = NULL;
    }

    custom_script_stop_polling(cs);
    kajo_alive_token_invalidate(cs->alive);
    g_clear_pointer(&cs->alive, kajo_alive_token_unref);

    g_free(cs->exec_cmd);
    g_free(cs->click_left_cmd);
    g_free(cs->click_right_cmd);
    g_free(cs);
}

static GtkWidget *
custom_script_widget_get_widget(ShellWidget *widget)
{
    CustomScriptWidget *cs = (CustomScriptWidget *)widget;
    return cs->button;
}

static void
custom_script_widget_enable(ShellWidget *widget)
{
    CustomScriptWidget *cs = (CustomScriptWidget *)widget;
    if (!cs)
        return;

    cs->enabled = TRUE;
    cs->panel_active = widget->app ? shell_app_is_panel_active(widget->app) : TRUE;

    if (cs->icon_img) {
        gtk_image_set_pixel_size(GTK_IMAGE(cs->icon_img), shell_widget_get_icon_size(widget));
    }
    shell_widget_apply_mode_visibility(widget->mode, cs->icon_img, cs->label);

    custom_script_sync_timer(cs, TRUE);
}

static void
custom_script_widget_disable(ShellWidget *widget)
{
    CustomScriptWidget *cs = (CustomScriptWidget *)widget;
    if (!cs)
        return;

    cs->enabled = FALSE;
    custom_script_stop_polling(cs);
}

static void
custom_script_widget_set_active(ShellWidget *widget, gboolean active)
{
    CustomScriptWidget *cs = (CustomScriptWidget *)widget;
    if (!cs)
        return;

    gboolean was_active = cs->panel_active;
    gboolean was_polling = (cs->timer_id != 0);
    cs->panel_active = active;
    shell_widget_apply_mode_visibility(widget->mode, cs->icon_img, cs->label);
    custom_script_sync_timer(cs, (active && !was_active) || !was_polling);
}

guint
custom_script_widget_get_timer_id(const ShellWidget *widget)
{
    const CustomScriptWidget *cs = (const CustomScriptWidget *)widget;
    return cs ? cs->timer_id : 0;
}

const gchar *
custom_script_widget_get_label_text(const ShellWidget *widget)
{
    const CustomScriptWidget *cs = (const CustomScriptWidget *)widget;
    return (cs && cs->label) ? gtk_label_get_text(GTK_LABEL(cs->label)) : NULL;
}

const ShellWidgetClass custom_script_widget_class = {
    .id = "custom-script",
    .name = "Custom Script Execution",
    .create = custom_script_widget_create,
    .destroy = custom_script_widget_destroy,
    .get_widget = custom_script_widget_get_widget,
    .enable = custom_script_widget_enable,
    .disable = custom_script_widget_disable,
    .set_active = custom_script_widget_set_active,
};
