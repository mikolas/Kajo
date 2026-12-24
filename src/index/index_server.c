#include "index_private.h"

#include <gio/gunixsocketaddress.h>
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <string.h>

static void
write_json_reply(GSocketConnection *conn, JsonBuilder *b)
{
    JsonNode *root = json_builder_get_root(b);
    g_autoptr(JsonGenerator) gen = json_generator_new();
    json_generator_set_root(gen, root);
    g_autofree char *str = json_generator_to_data(gen, NULL);
    json_node_unref(root);

    g_autofree char *line = g_strdup_printf("%s\n", str);
    GOutputStream *out = g_io_stream_get_output_stream(G_IO_STREAM(conn));
    g_output_stream_write_all(out, line, strlen(line), NULL, NULL, NULL);
    g_io_stream_close(G_IO_STREAM(conn), NULL, NULL);
}

static void
reply_error(GSocketConnection *conn, const char *msg)
{
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "ok");
    json_builder_add_boolean_value(b, FALSE);
    json_builder_set_member_name(b, "error");
    json_builder_add_string_value(b, msg ? msg : "error");
    json_builder_end_object(b);
    write_json_reply(conn, b);
}

static void
reply_ok_simple(GSocketConnection *conn)
{
    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "ok");
    json_builder_add_boolean_value(b, TRUE);
    json_builder_end_object(b);
    write_json_reply(conn, b);
}

static gint64
query_scalar_int64(sqlite3 *db, const char *sql)
{
    sqlite3_stmt *stmt = NULL;
    gint64 val = 0;
    if (db && sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        if (sqlite3_step(stmt) == SQLITE_ROW)
            val = sqlite3_column_int64(stmt, 0);
        sqlite3_finalize(stmt);
    }
    return val;
}

static void
handle_status_cmd(KajoIndexDaemon *d, GSocketConnection *conn)
{
    gint64 files_cnt = query_scalar_int64(d->db, "SELECT COUNT(*) FROM files WHERE is_dir = 0;");
    gint64 app_cnt   = query_scalar_int64(d->db, "SELECT COUNT(*) FROM app_entries;");

    g_autoptr(JsonBuilder) b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "ok");
    json_builder_add_boolean_value(b, TRUE);
    json_builder_set_member_name(b, "scanning");
    json_builder_add_boolean_value(b, index_daemon_is_scanning(d));
    json_builder_set_member_name(b, "files");
    json_builder_add_int_value(b, files_cnt);
    json_builder_set_member_name(b, "app_entries");
    json_builder_add_int_value(b, app_cnt);
    json_builder_set_member_name(b, "watches");
    json_builder_add_int_value(b, d->wd_to_dir ? (gint64)g_hash_table_size(d->wd_to_dir) : 0);
    json_builder_set_member_name(b, "max_watches");
    json_builder_add_int_value(b, d->effective_max_watches);
    json_builder_set_member_name(b, "watch_limit_reached");
    json_builder_add_boolean_value(b, d->watch_limit_reached);

    json_builder_set_member_name(b, "roots");
    json_builder_begin_array(b);
    for (guint i = 0; i < d->roots->len; i++) {
        KajoIndexRoot *r = g_ptr_array_index(d->roots, i);
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "path");
        json_builder_add_string_value(b, r->path ? r->path : "");
        json_builder_set_member_name(b, "source");
        json_builder_add_string_value(b, r->source ? r->source : "user");
        json_builder_end_object(b);
    }
    json_builder_end_array(b);
    json_builder_end_object(b);
    write_json_reply(conn, b);
}

static void
handle_upsert_app_entries_cmd(KajoIndexDaemon *d, GSocketConnection *conn, JsonObject *obj)
{
    const char *domain = json_object_get_string_member_with_default(obj, "domain", "");
    if (!*domain) {
        reply_error(conn, "Missing domain");
        return;
    }

    JsonArray *arr = json_object_has_member(obj, "entries")
        ? json_object_get_array_member(obj, "entries") : NULL;
    guint n = arr ? json_array_get_length(arr) : 0;
    if (n == 0) {
        reply_ok_simple(conn);
        return;
    }

    g_autofree KajoAppEntryInput *inputs = g_new0(KajoAppEntryInput, n);
    for (guint i = 0; i < n; i++) {
        JsonObject *eo = json_array_get_object_element(arr, i);
        if (!eo) continue;
        inputs[i].file_id         = json_object_get_int_member_with_default(eo, "file_id", 0);
        inputs[i].uri             = json_object_get_string_member_with_default(eo, "uri", "");
        inputs[i].root_path       = json_object_get_string_member_with_default(eo, "root_path", "");
        inputs[i].title           = json_object_get_string_member_with_default(eo, "title", "");
        inputs[i].subtitle        = json_object_get_string_member_with_default(eo, "subtitle", "");
        inputs[i].tags            = json_object_get_string_member_with_default(eo, "tags", "");
        inputs[i].description     = json_object_get_string_member_with_default(eo, "description", "");
        inputs[i].launcher_expose = json_object_get_boolean_member_with_default(eo, "launcher_expose", TRUE);
        inputs[i].source_mtime_ns = json_object_get_int_member_with_default(eo, "source_mtime_ns", 0);
    }

    g_autoptr(GError) err = NULL;
    if (!kajo_search_db_upsert_app_entries(d->db, domain, inputs, n, &err)) {
        reply_error(conn, err ? err->message : "Upsert failed");
        return;
    }
    reply_ok_simple(conn);
}

static gboolean
on_incoming_connection(GSocketService    *service G_GNUC_UNUSED,
                       GSocketConnection *conn,
                       GObject           *src_obj G_GNUC_UNUSED,
                       gpointer           user_data)
{
    KajoIndexDaemon *d = user_data;
    GInputStream *in = g_io_stream_get_input_stream(G_IO_STREAM(conn));
    g_autoptr(GDataInputStream) din = g_data_input_stream_new(in);
    g_autoptr(GError) err = NULL;
    g_autofree char *line = g_data_input_stream_read_line_utf8(din, NULL, NULL, &err);
    if (!line || !*line) {
        reply_error(conn, err ? err->message : "Empty request");
        return TRUE;
    }

    g_autoptr(JsonParser) parser = json_parser_new();
    if (!json_parser_load_from_data(parser, line, -1, &err)) {
        reply_error(conn, err ? err->message : "Invalid JSON");
        return TRUE;
    }
    JsonNode *root = json_parser_get_root(parser);
    if (!root || !JSON_NODE_HOLDS_OBJECT(root)) {
        reply_error(conn, "Expected JSON object");
        return TRUE;
    }

    JsonObject *obj = json_node_get_object(root);
    const char *cmd = json_object_get_string_member_with_default(obj, "cmd", "");

    if (g_strcmp0(cmd, "status") == 0) {
        handle_status_cmd(d, conn);
    } else if (g_strcmp0(cmd, "register_root") == 0) {
        const char *path = json_object_get_string_member_with_default(obj, "path", "");
        const char *src  = json_object_get_string_member_with_default(obj, "source", "user");
        if (!index_daemon_add_root(d, path, src, &err))
            reply_error(conn, err ? err->message : "register_root failed");
        else
            reply_ok_simple(conn);
    } else if (g_strcmp0(cmd, "remove_root") == 0) {
        const char *path = json_object_get_string_member_with_default(obj, "path", "");
        if (!index_daemon_remove_root(d, path, &err))
            reply_error(conn, err ? err->message : "remove_root failed");
        else
            reply_ok_simple(conn);
    } else if (g_strcmp0(cmd, "reindex") == 0) {
        const char *target = json_object_get_string_member_with_default(obj, "root", "");
        if (*target) {
            g_autofree char *norm = index_expand_path(target);
            for (guint i = 0; i < d->roots->len; i++) {
                KajoIndexRoot *r = g_ptr_array_index(d->roots, i);
                if (g_strcmp0(r->path, norm) == 0)
                    index_daemon_enqueue_reconcile_root(d, r);
            }
        } else {
            index_daemon_enqueue_reconcile_all(d);
        }
        reply_ok_simple(conn);
    } else if (g_strcmp0(cmd, "reload_config") == 0) {
        if (d->cfg_store)
            kajo_config_store_reload(d->cfg_store, KAJO_CONFIG_DOMAIN_SEARCH);
        index_daemon_reload_settings(d);
        index_daemon_enqueue_reconcile_all(d);
        reply_ok_simple(conn);
    } else if (g_strcmp0(cmd, "upsert_app_entries") == 0) {
        handle_upsert_app_entries_cmd(d, conn, obj);
    } else {
        reply_error(conn, "Unknown command");
    }

    return TRUE;
}

gboolean
index_server_start(KajoIndexDaemon *d, GError **err)
{
    g_autofree char *sdir = g_path_get_dirname(d->socket_path);
    g_mkdir_with_parents(sdir, 0700);
    g_unlink(d->socket_path);

    d->server = g_socket_service_new();
    g_autoptr(GSocketAddress) addr = g_unix_socket_address_new(d->socket_path);
    if (!g_socket_listener_add_address(G_SOCKET_LISTENER(d->server),
                                       addr,
                                       G_SOCKET_TYPE_STREAM,
                                       G_SOCKET_PROTOCOL_DEFAULT,
                                       NULL,
                                       NULL,
                                       err)) {
        g_clear_object(&d->server);
        return FALSE;
    }

    g_signal_connect(d->server, "incoming", G_CALLBACK(on_incoming_connection), d);
    g_socket_service_start(d->server);
    return TRUE;
}

void
index_server_stop(KajoIndexDaemon *d)
{
    if (!d)
        return;
    if (d->server) {
        g_socket_service_stop(d->server);
        g_socket_listener_close(G_SOCKET_LISTENER(d->server));
        g_clear_object(&d->server);
    }
    if (d->socket_path)
        g_unlink(d->socket_path);
}
