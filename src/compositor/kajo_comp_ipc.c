/* kajo_comp_ipc.c — Client-side IPC helper for $XDG_RUNTIME_DIR/kajo-comp.sock (Phase 2d). */
#include "kajo_comp_ipc.h"
#include "../comp/core/comp_schema_keys.h"

#include <gio/gio.h>
#include <gio/gunixsocketaddress.h>
#include <json-glib/json-glib.h>
#include <math.h>
#include <string.h>

gchar *
kajo_comp_ipc_socket_path(void)
{
    const gchar *env_sock = g_getenv(COMP_IPC_ENV_SOCKET);
    if (env_sock && *env_sock)
        return g_strdup(env_sock);

    const gchar *niri_sock = g_getenv("NIRI_SOCKET");
    if (niri_sock && *niri_sock)
        return NULL;

    const gchar *xdg_run = g_getenv("XDG_RUNTIME_DIR");
    if (xdg_run && *xdg_run) {
        gchar *cand = g_build_filename(xdg_run, COMP_IPC_SOCK_NAME, NULL);
        if (g_file_test(cand, G_FILE_TEST_EXISTS))
            return cand;
        g_free(cand);
    }
    return NULL;
}

gboolean
kajo_comp_ipc_available(void)
{
    g_autofree gchar *path = kajo_comp_ipc_socket_path();
    return path != NULL && g_file_test(path, G_FILE_TEST_EXISTS);
}

gchar *
kajo_comp_ipc_send_request(const gchar *json_req)
{
    if (!json_req || !*json_req)
        return NULL;

    g_autofree gchar *socket_path = kajo_comp_ipc_socket_path();
    if (!socket_path)
        return NULL;

    g_autoptr(GError) error = NULL;
    g_autoptr(GSocket) socket = g_socket_new(G_SOCKET_FAMILY_UNIX,
                                             G_SOCKET_TYPE_STREAM,
                                             G_SOCKET_PROTOCOL_DEFAULT,
                                             &error);
    if (!socket)
        return NULL;

    g_socket_set_timeout(socket, 2);

    g_autoptr(GSocketAddress) address = g_unix_socket_address_new(socket_path);
    if (!g_socket_connect(socket, address, NULL, &error))
        return NULL;

    g_autoptr(GSocketConnection) conn = g_socket_connection_factory_create_connection(socket);
    if (!conn)
        return NULL;

    GOutputStream *ostream = g_io_stream_get_output_stream(G_IO_STREAM(conn));
    g_autofree gchar *request = g_str_has_suffix(json_req, "\n")
                                    ? g_strdup(json_req)
                                    : g_strdup_printf("%s\n", json_req);
    gsize bytes_written = 0;
    gchar *response = NULL;

    if (g_output_stream_write_all(ostream, request, strlen(request), &bytes_written, NULL, &error)) {
        GInputStream *istream = g_io_stream_get_input_stream(G_IO_STREAM(conn));
        g_autoptr(GDataInputStream) data_input = g_data_input_stream_new(istream);
        response = g_data_input_stream_read_line_utf8(data_input, NULL, NULL, &error);
    }

    g_io_stream_close(G_IO_STREAM(conn), NULL, NULL);
    return response;
}

gboolean
kajo_comp_ipc_send_action(const gchar *action_name)
{
    if (!action_name || !*action_name)
        return FALSE;

    g_autofree gchar *req = g_strdup_printf("{\"" COMP_IPC_KEY_CMD "\":\"" COMP_IPC_CMD_ACTION
                                            "\",\"" COMP_IPC_KEY_NAME "\":\"%s\"}", action_name);
    g_autofree gchar *resp = kajo_comp_ipc_send_request(req);
    if (!resp)
        return FALSE;
    if (g_str_has_prefix(resp, "{\"error\"")) {
        g_warning("kajo-comp: action '%s' rejected: %s", action_name, resp);
        return FALSE;
    }
    return g_str_has_prefix(resp, "{\"ok\"");
}

gboolean
kajo_comp_ipc_toggle_floating(void)
{
    return kajo_comp_ipc_send_action(COMP_IPC_ACT_TOGGLE_WINDOW_FLOATING);
}

gboolean
kajo_comp_ipc_reload_config(void)
{
    return kajo_comp_ipc_send_action(COMP_IPC_ACT_RELOAD_CONFIG);
}

gboolean
kajo_comp_ipc_quit(void)
{
    return kajo_comp_ipc_send_action(COMP_IPC_ACT_QUIT);
}

static gboolean
parse_lock_state_response(const gchar *resp, gboolean *out_locked)
{
    if (!resp || !*resp)
        return FALSE;

    g_autoptr(JsonParser) parser = json_parser_new();
    if (!json_parser_load_from_data(parser, resp, -1, NULL))
        return FALSE;

    JsonNode *root = json_parser_get_root(parser);
    if (!root || !JSON_NODE_HOLDS_OBJECT(root))
        return FALSE;

    JsonObject *ro = json_node_get_object(root);
    if (!ro)
        return FALSE;

    JsonObject *ok_o = NULL;
    if (json_object_has_member(ro, "ok") && !json_object_get_null_member(ro, "ok")) {
        JsonNode *n = json_object_get_member(ro, "ok");
        if (n && JSON_NODE_HOLDS_OBJECT(n))
            ok_o = json_node_get_object(n);
    } else if (json_object_has_member(ro, "Ok") && !json_object_get_null_member(ro, "Ok")) {
        JsonNode *n = json_object_get_member(ro, "Ok");
        if (n && JSON_NODE_HOLDS_OBJECT(n))
            ok_o = json_node_get_object(n);
    }
    if (!ok_o)
        return FALSE;

    if (json_object_has_member(ok_o, "locked")) {
        if (out_locked)
            *out_locked = json_object_get_boolean_member(ok_o, "locked");
        return TRUE;
    }
    if (json_object_has_member(ok_o, "Locked")) {
        if (out_locked)
            *out_locked = json_object_get_boolean_member(ok_o, "Locked");
        return TRUE;
    }
    return FALSE;
}

gboolean
kajo_comp_ipc_get_lock_state(gboolean *out_locked)
{
    if (out_locked)
        *out_locked = FALSE;

    g_autofree gchar *resp = kajo_comp_ipc_send_request(
        "{\"" COMP_IPC_KEY_CMD "\":\"get-lock-state\"}");
    if (!resp)
        return FALSE;

    return parse_lock_state_response(resp, out_locked);
}

static void
get_lock_state_thread_func(GTask        *task,
                           gpointer      source_object G_GNUC_UNUSED,
                           gpointer      task_data G_GNUC_UNUSED,
                           GCancellable *cancellable)
{
    if (g_task_return_error_if_cancelled(task))
        return;

    gboolean locked = FALSE;
    if (!kajo_comp_ipc_get_lock_state(&locked)) {
        g_task_return_new_error(task,
                                G_IO_ERROR,
                                G_IO_ERROR_FAILED,
                                "kajo-comp get-lock-state query failed");
        return;
    }
    if (g_task_return_error_if_cancelled(task))
        return;

    g_task_return_boolean(task, locked);
}

void
kajo_comp_ipc_get_lock_state_async(GCancellable        *cancellable,
                                   GAsyncReadyCallback  callback,
                                   gpointer             user_data)
{
    GTask *task = g_task_new(NULL, cancellable, callback, user_data);
    g_task_run_in_thread(task, get_lock_state_thread_func);
    g_object_unref(task);
}

gboolean
kajo_comp_ipc_get_lock_state_finish(GAsyncResult *res,
                                    gboolean     *out_locked,
                                    GError      **error)
{
    g_return_val_if_fail(g_task_is_valid(res, NULL), FALSE);
    GError *local_err = NULL;
    gboolean locked = g_task_propagate_boolean(G_TASK(res), &local_err);
    if (local_err) {
        g_propagate_error(error, local_err);
        if (out_locked)
            *out_locked = FALSE;
        return FALSE;
    }
    if (out_locked)
        *out_locked = locked;
    return TRUE;
}

/* --- Non-blocking cached/coalesced HDR brightness state --- */

static GMutex   g_hdr_cache_lock;
static gboolean g_hdr_cache_valid      = FALSE;
static gboolean g_hdr_cache_active     = FALSE;
static gdouble  g_hdr_cache_brightness = 1.0;

static gboolean g_hdr_write_in_flight  = FALSE;
static gboolean g_hdr_write_pending    = FALSE;
static gchar   *g_hdr_pending_output   = NULL;
static gdouble  g_hdr_pending_val      = 1.0;

void
kajo_comp_ipc_update_cached_hdr_brightness(gboolean valid,
                                           gboolean hdr_active,
                                           gdouble  brightness)
{
    g_mutex_lock(&g_hdr_cache_lock);
    g_hdr_cache_valid = valid;
    if (valid) {
        g_hdr_cache_active = hdr_active;
        if (isfinite(brightness))
            g_hdr_cache_brightness = CLAMP(brightness, 0.05, 1.0);
        else
            g_hdr_cache_brightness = 1.0;
    } else {
        g_hdr_cache_active = FALSE;
        g_hdr_cache_brightness = 1.0;
    }
    g_mutex_unlock(&g_hdr_cache_lock);
}

gboolean
kajo_comp_ipc_get_cached_hdr_brightness(gboolean *out_hdr_active,
                                        gdouble  *out_brightness)
{
    g_mutex_lock(&g_hdr_cache_lock);
    gboolean valid = g_hdr_cache_valid;
    if (valid) {
        if (out_hdr_active)
            *out_hdr_active = g_hdr_cache_active;
        if (out_brightness)
            *out_brightness = g_hdr_cache_brightness;
    } else {
        if (out_hdr_active)
            *out_hdr_active = FALSE;
        if (out_brightness)
            *out_brightness = 1.0;
    }
    g_mutex_unlock(&g_hdr_cache_lock);
    return valid;
}

static void
hdr_brightness_write_thread_func(GTask        *task,
                                 gpointer      source_object G_GNUC_UNUSED,
                                 gpointer      task_data G_GNUC_UNUSED,
                                 GCancellable *cancellable G_GNUC_UNUSED)
{
    for (;;) {
        g_mutex_lock(&g_hdr_cache_lock);
        if (!g_hdr_write_pending) {
            g_hdr_write_in_flight = FALSE;
            g_mutex_unlock(&g_hdr_cache_lock);
            break;
        }
        gchar *output_name = g_steal_pointer(&g_hdr_pending_output);
        gdouble val = g_hdr_pending_val;
        g_hdr_write_pending = FALSE;
        g_mutex_unlock(&g_hdr_cache_lock);

        (void)kajo_comp_ipc_set_output_brightness(output_name, val);
        g_free(output_name);
    }

    g_task_return_boolean(task, TRUE);
}

void
kajo_comp_ipc_set_output_brightness_async(const gchar *output_name,
                                          gdouble      brightness)
{
    if (!isfinite(brightness))
        return;

    gdouble clamped = CLAMP(brightness, 0.05, 1.0);
    gboolean launch = FALSE;

    g_mutex_lock(&g_hdr_cache_lock);
    if (g_hdr_cache_valid && g_hdr_cache_active)
        g_hdr_cache_brightness = clamped;
    g_free(g_hdr_pending_output);
    g_hdr_pending_output = (output_name && *output_name) ? g_strdup(output_name) : NULL;
    g_hdr_pending_val = clamped;
    g_hdr_write_pending = TRUE;
    if (!g_hdr_write_in_flight) {
        g_hdr_write_in_flight = TRUE;
        launch = TRUE;
    }
    g_mutex_unlock(&g_hdr_cache_lock);

    if (launch) {
        GTask *task = g_task_new(NULL, NULL, NULL, NULL);
        g_task_run_in_thread(task, hdr_brightness_write_thread_func);
        g_object_unref(task);
    }
}

gboolean
kajo_comp_ipc_get_primary_hdr_brightness(gboolean *out_hdr_active,
                                         gdouble  *out_brightness)
{
    if (out_hdr_active)
        *out_hdr_active = FALSE;
    if (out_brightness)
        *out_brightness = 1.0;

    g_autofree gchar *resp = kajo_comp_ipc_send_request(
        "{\"" COMP_IPC_KEY_CMD "\":\"" COMP_IPC_CMD_GET_OUTPUTS "\"}");
    if (!resp)
        return FALSE;

    g_autoptr(JsonParser) parser = json_parser_new();
    if (!json_parser_load_from_data(parser, resp, -1, NULL))
        return FALSE;

    JsonNode *root = json_parser_get_root(parser);
    if (!root || !JSON_NODE_HOLDS_OBJECT(root))
        return FALSE;

    JsonObject *ro = json_node_get_object(root);
    if (!ro || !json_object_has_member(ro, "ok") || json_object_get_null_member(ro, "ok"))
        return FALSE;

    JsonObject *ok_o = json_object_get_object_member(ro, "ok");
    if (!ok_o || !json_object_has_member(ok_o, "outputs"))
        return FALSE;

    JsonArray *arr = json_object_get_array_member(ok_o, "outputs");
    if (!arr || json_array_get_length(arr) == 0)
        return FALSE;

    JsonObject *picked = NULL;
    for (guint i = 0; i < json_array_get_length(arr); i++) {
        JsonObject *cand = json_array_get_object_element(arr, i);
        if (!cand)
            continue;
        if (!picked)
            picked = cand;
        if (json_object_get_boolean_member_with_default(cand, "active", FALSE)) {
            picked = cand;
            break;
        }
    }
    if (!picked)
        return FALSE;

    gboolean hdr_active = json_object_get_boolean_member_with_default(picked, "hdr_active", FALSE);
    gdouble hdr_br = json_object_get_double_member_with_default(picked, "hdr_brightness", 1.0);
    if (!isfinite(hdr_br) || hdr_br < 0.05)
        hdr_br = (hdr_br > 0.0 && isfinite(hdr_br)) ? 0.05 : 1.0;
    else if (hdr_br > 1.0)
        hdr_br = 1.0;

    if (out_hdr_active)
        *out_hdr_active = hdr_active;
    if (out_brightness)
        *out_brightness = hdr_br;
    return TRUE;
}

gboolean
kajo_comp_ipc_set_output_brightness(const gchar *output_name, gdouble brightness)
{
    if (!isfinite(brightness))
        return FALSE;
    gdouble clamped = CLAMP(brightness, 0.05, 1.0);
    gchar val_buf[32];
    g_ascii_formatd(val_buf, sizeof(val_buf), "%.4f", clamped);

    g_autoptr(JsonBuilder) builder = json_builder_new();
    json_builder_begin_object(builder);
    json_builder_set_member_name(builder, COMP_IPC_KEY_CMD);
    json_builder_add_string_value(builder, COMP_IPC_CMD_ACTION);
    json_builder_set_member_name(builder, COMP_IPC_KEY_NAME);
    json_builder_add_string_value(builder, COMP_IPC_ACT_SET_OUTPUT_BRIGHTNESS);
    if (output_name && *output_name) {
        json_builder_set_member_name(builder, COMP_IPC_KEY_OUTPUT);
        json_builder_add_string_value(builder, output_name);
    }
    json_builder_set_member_name(builder, COMP_KEY_BRIGHTNESS);
    json_builder_add_double_value(builder, g_ascii_strtod(val_buf, NULL));
    json_builder_end_object(builder);

    g_autoptr(JsonGenerator) gen = json_generator_new();
    g_autoptr(JsonNode) root = json_builder_get_root(builder);
    json_generator_set_root(gen, root);
    g_autofree gchar *req = json_generator_to_data(gen, NULL);
    g_autofree gchar *resp = kajo_comp_ipc_send_request(req);
    if (!resp)
        return FALSE;
    if (g_str_has_prefix(resp, "{\"error\"")) {
        g_warning("kajo-comp: set-output-brightness rejected: %s", resp);
        return FALSE;
    }
    return g_str_has_prefix(resp, "{\"ok\"");
}
