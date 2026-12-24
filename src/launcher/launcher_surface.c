#include "launcher_surface.h"
#include "emoji_dataset.h"
#include "../common/kajo_match.h"
#include "../common/kajo_search_db.h"
#include "../common/spawn_detached.h"
#include "../compositor/compositor.h"
#include "../icons.h"
#include "../vendor/tinyexpr/tinyexpr.h"
#include <gtk4-layer-shell.h>
#include <json-glib/json-glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

typedef enum {
    LAUNCHER_ITEM_APP,
    LAUNCHER_ITEM_EMOJI,
    LAUNCHER_ITEM_CALC,
    LAUNCHER_ITEM_CMD,
    LAUNCHER_ITEM_WINDOW,
    LAUNCHER_ITEM_FILE
} LauncherItemType;

typedef struct {
    LauncherItemType type;
    gchar *title;
    gchar *subtitle;
    gchar *icon;
    gchar *payload;
    gchar *domain;
    gchar *path;
    gboolean non_activatable;
} LauncherItem;

typedef struct {
    gchar *name;
    gchar *exec;
    gchar *icon;
    gchar *keywords;
    guint launch_count;
} AppEntry;

struct _ShellLauncherSurface {
    ShellCompositor *compositor;
    GtkWindow *window;
    GtkWidget *card;
    GtkWidget *search_entry;
    GtkWidget *scrolled_win;
    GtkWidget *list_box;

    GPtrArray *all_apps;
    gboolean is_visible;
};

static void append_launcher_item(ShellLauncherSurface *ls, LauncherItem *item);
static void update_launcher_results(ShellLauncherSurface *ls, const gchar *query);
static void on_row_activated(GtkListBox *box, GtkListBoxRow *row, gpointer user_data);

static gchar *
get_stats_file_path(void)
{
    const gchar *config_dir = g_get_user_config_dir();
    gchar *dir = g_build_filename(config_dir, "kajo", NULL);
    g_mkdir_with_parents(dir, 0755);
    gchar *filepath = g_build_filename(dir, "stats.json", NULL);
    g_free(dir);
    return filepath;
}

static void
load_app_stats(GPtrArray *apps)
{
    gchar *filepath = get_stats_file_path();
    if (!g_file_test(filepath, G_FILE_TEST_EXISTS)) {
        g_free(filepath);
        return;
    }

    GError *error = NULL;
    JsonParser *parser = json_parser_new();
    if (json_parser_load_from_file(parser, filepath, &error)) {
        JsonNode *root = json_parser_get_root(parser);
        if (JSON_NODE_HOLDS_OBJECT(root)) {
            JsonObject *obj = json_node_get_object(root);
            for (guint i = 0; i < apps->len; i++) {
                AppEntry *app = g_ptr_array_index(apps, i);
                if (app->exec && json_object_has_member(obj, app->exec)) {
                    app->launch_count = (guint)json_object_get_int_member(obj, app->exec);
                }
            }
        }
    } else {
        if (error) g_error_free(error);
    }
    g_object_unref(parser);
    g_free(filepath);
}

static void
save_app_stats(GPtrArray *apps)
{
    gchar *filepath = get_stats_file_path();
    JsonBuilder *builder = json_builder_new();
    json_builder_begin_object(builder);

    for (guint i = 0; i < apps->len; i++) {
        AppEntry *app = g_ptr_array_index(apps, i);
        if (app->exec && app->launch_count > 0) {
            json_builder_set_member_name(builder, app->exec);
            json_builder_add_int_value(builder, (gint64)app->launch_count);
        }
    }

    json_builder_end_object(builder);
    JsonGenerator *gen = json_generator_new();
    JsonNode *root = json_builder_get_root(builder);
    json_generator_set_root(gen, root);
    json_generator_to_file(gen, filepath, NULL);

    json_node_free(root);
    g_object_unref(builder);
    g_object_unref(gen);
    g_free(filepath);
}

static gint
sort_apps_by_frequency(gconstpointer a, gconstpointer b)
{
    const AppEntry *app_a = *(const AppEntry **)a;
    const AppEntry *app_b = *(const AppEntry **)b;

    if (app_a->launch_count != app_b->launch_count) {
        return (gint)app_b->launch_count - (gint)app_a->launch_count;
    }
    return g_strcmp0(app_a->name, app_b->name);
}

static void
free_launcher_item(gpointer data)
{
    LauncherItem *item = data;
    if (item) {
        g_free(item->title);
        g_free(item->subtitle);
        g_free(item->icon);
        g_free(item->payload);
        g_free(item->domain);
        g_free(item->path);
        g_free(item);
    }
}

static void
free_app_entry(gpointer data)
{
    AppEntry *app = data;
    if (app) {
        g_free(app->name);
        g_free(app->exec);
        g_free(app->icon);
        g_free(app->keywords);
        g_free(app);
    }
}

static void
index_desktop_files_dir(GPtrArray *apps, const gchar *dir_path)
{
    if (!g_file_test(dir_path, G_FILE_TEST_IS_DIR))
        return;

    GDir *dir = g_dir_open(dir_path, 0, NULL);
    if (!dir)
        return;

    const gchar *filename;
    while ((filename = g_dir_read_name(dir)) != NULL) {
        if (!g_str_has_suffix(filename, ".desktop"))
            continue;

        gchar *filepath = g_build_filename(dir_path, filename, NULL);
        GKeyFile *keyfile = g_key_file_new();

        if (g_key_file_load_from_file(keyfile, filepath, G_KEY_FILE_NONE, NULL)) {
            gchar *type = g_key_file_get_string(keyfile, "Desktop Entry", "Type", NULL);
            gboolean nodisplay = g_key_file_get_boolean(keyfile, "Desktop Entry", "NoDisplay", NULL);

            if (g_strcmp0(type, "Application") == 0 && !nodisplay) {
                gchar *name = g_key_file_get_string(keyfile, "Desktop Entry", "Name", NULL);
                gchar *exec = g_key_file_get_string(keyfile, "Desktop Entry", "Exec", NULL);
                gchar *icon = g_key_file_get_string(keyfile, "Desktop Entry", "Icon", NULL);
                gchar *gen_name = g_key_file_get_string(keyfile, "Desktop Entry", "GenericName", NULL);
                gchar *kw_str = g_key_file_get_string(keyfile, "Desktop Entry", "Keywords", NULL);
                gchar *comment = g_key_file_get_string(keyfile, "Desktop Entry", "Comment", NULL);

                if (name && exec) {
                    /* Strip FreeDesktop %f, %u, %F, %U, etc. field codes per token */
                    gchar **tokens = g_strsplit(exec, " ", -1);
                    GString *cleaned = g_string_new(NULL);
                    for (gint t = 0; tokens && tokens[t] != NULL; t++) {
                        if (tokens[t][0] == '%')
                            continue;
                        if (cleaned->len > 0)
                            g_string_append_c(cleaned, ' ');
                        g_string_append(cleaned, tokens[t]);
                    }
                    g_strfreev(tokens);
                    gchar *clean_exec = g_string_free(cleaned, FALSE);
                    g_strstrip(clean_exec);

                    AppEntry *app = g_new0(AppEntry, 1);
                    app->name = name;
                    app->exec = clean_exec;
                    app->icon = icon;
                    g_autofree gchar *raw_keywords = g_strdup_printf("%s %s %s %s %s",
                                                                     name ? name : "",
                                                                     gen_name ? gen_name : "",
                                                                     kw_str ? kw_str : "",
                                                                     comment ? comment : "",
                                                                     clean_exec ? clean_exec : "");
                    app->keywords = g_utf8_casefold(raw_keywords, -1);

                    g_ptr_array_add(apps, app);
                    g_free(exec);
                } else {
                    g_free(name);
                    g_free(exec);
                    g_free(icon);
                }
                g_free(gen_name);
                g_free(kw_str);
                g_free(comment);
            }
            g_free(type);
        }

        g_key_file_free(keyfile);
        g_free(filepath);
    }

    g_dir_close(dir);
}

static void
populate_app_index(ShellLauncherSurface *ls)
{
    ls->all_apps = g_ptr_array_new_full(0, free_app_entry);

    const gchar *user_apps = g_build_filename(g_get_user_data_dir(), "applications", NULL);
    index_desktop_files_dir(ls->all_apps, user_apps);
    g_free((gchar *)user_apps);

    index_desktop_files_dir(ls->all_apps, "/usr/share/applications");
    index_desktop_files_dir(ls->all_apps, "/usr/local/share/applications");

    load_app_stats(ls->all_apps);
    g_ptr_array_sort(ls->all_apps, sort_apps_by_frequency);
}

static void
copy_text_to_clipboard(GtkWidget *widget, const gchar *text)
{
    if (!text || !*text) return;
    GdkDisplay *display = gtk_widget_get_display(widget);
    if (display) {
        GdkClipboard *clipboard = gdk_display_get_clipboard(display);
        gdk_clipboard_set_text(clipboard, text);
    }
}

static void
open_launcher_file_item(const LauncherItem *item, gboolean reveal_in_files)
{
    if (!item || !item->payload)
        return;

    const char *target = (item->path && *item->path) ? item->path : item->payload;
    if (reveal_in_files) {
        g_autofree gchar *dir = g_file_test(target, G_FILE_TEST_IS_DIR)
            ? g_strdup(target)
            : g_path_get_dirname(target);
        const char *argv[] = { "kajo-files", dir, NULL };
        kajo_spawn_detached_argv(NULL, argv, NULL, NULL);
        return;
    }

    if (g_strcmp0(item->domain, "mod") == 0) {
        const char *argv[] = { "kajo-mod", item->payload, NULL };
        kajo_spawn_detached_argv(NULL, argv, NULL, NULL);
        return;
    }

    g_autofree gchar *uri = g_path_is_absolute(target)
        ? g_filename_to_uri(target, NULL, NULL)
        : g_strdup(item->payload);
    if (!uri || !g_app_info_launch_default_for_uri(uri, NULL, NULL)) {
        const char *argv[] = { "xdg-open", target, NULL };
        kajo_spawn_detached_argv(NULL, argv, NULL, NULL);
    }
}

static void
activate_launcher_row(ShellLauncherSurface *ls, GtkListBoxRow *row, gboolean reveal_in_files)
{
    if (!row) return;

    LauncherItem *item = g_object_get_data(G_OBJECT(row), "launcher-item");
    if (!item || item->non_activatable)
        return;

    if (item->payload) {
        switch (item->type) {
            case LAUNCHER_ITEM_APP:
                for (guint i = 0; i < ls->all_apps->len; i++) {
                    AppEntry *app = g_ptr_array_index(ls->all_apps, i);
                    if (g_strcmp0(app->exec, item->payload) == 0) {
                        app->launch_count++;
                        save_app_stats(ls->all_apps);
                        g_ptr_array_sort(ls->all_apps, sort_apps_by_frequency);
                        break;
                    }
                }
                kajo_spawn_detached_command_line(item->payload, NULL);
                break;
            case LAUNCHER_ITEM_EMOJI:
            case LAUNCHER_ITEM_CALC:
                copy_text_to_clipboard(GTK_WIDGET(ls->window), item->payload);
                break;
            case LAUNCHER_ITEM_CMD: {
                gchar *terminal_cmd = g_strdup_printf("x-terminal-emulator -e %s", item->payload);
                if (!kajo_spawn_detached_command_line(terminal_cmd, NULL)) {
                    kajo_spawn_detached_command_line(item->payload, NULL);
                }
                g_free(terminal_cmd);
                break;
            }
            case LAUNCHER_ITEM_WINDOW: {
                guint64 win_id = g_ascii_strtoull(item->payload, NULL, 10);
                if (win_id > 0) {
                    shell_compositor_focus_window(ls->compositor, win_id);
                }
                break;
            }
            case LAUNCHER_ITEM_FILE:
                open_launcher_file_item(item, reveal_in_files);
                break;
        }
    }
    shell_launcher_surface_hide(ls);
}

static void
on_row_activated(GtkListBox *box G_GNUC_UNUSED, GtkListBoxRow *row, gpointer user_data)
{
    activate_launcher_row((ShellLauncherSurface *)user_data, row, FALSE);
}

static void
on_search_changed(GtkSearchEntry *entry, gpointer user_data)
{
    ShellLauncherSurface *ls = user_data;
    const gchar *text = gtk_editable_get_text(GTK_EDITABLE(entry));
    update_launcher_results(ls, text);
}

static gboolean
on_key_pressed(GtkEventControllerKey *controller,
               guint keyval,
               guint keycode,
               GdkModifierType state,
               gpointer user_data)
{
    ShellLauncherSurface *ls = user_data;

    if (keyval == GDK_KEY_Escape) {
        shell_launcher_surface_hide(ls);
        return GDK_EVENT_STOP;
    } else if ((state & GDK_CONTROL_MASK) != 0 &&
               (keyval == GDK_KEY_c || keyval == GDK_KEY_C)) {
        GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(ls->list_box));
        if (!row)
            row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(ls->list_box), 0);
        if (row) {
            LauncherItem *item = g_object_get_data(G_OBJECT(row), "launcher-item");
            if (item && item->type == LAUNCHER_ITEM_FILE && !item->non_activatable) {
                const char *cp = (item->path && *item->path) ? item->path : item->payload;
                if (cp && *cp) {
                    copy_text_to_clipboard(GTK_WIDGET(ls->window), cp);
                    shell_launcher_surface_hide(ls);
                    return GDK_EVENT_STOP;
                }
            }
        }
    } else if (keyval == GDK_KEY_Return || keyval == GDK_KEY_KP_Enter) {
        GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(ls->list_box));
        if (!row) {
            row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(ls->list_box), 0);
        }
        if (row) {
            gboolean shift_held = (state & GDK_SHIFT_MASK) != 0;
            activate_launcher_row(ls, row, shift_held);
        }
        return GDK_EVENT_STOP;
    } else if (keyval == GDK_KEY_Down) {
        GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(ls->list_box));
        gint idx = row ? gtk_list_box_row_get_index(row) : -1;
        row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(ls->list_box), idx + 1);
        if (row) {
            gtk_list_box_select_row(GTK_LIST_BOX(ls->list_box), row);
            graphene_point_t pt = GRAPHENE_POINT_INIT(0.f, 0.f);
            graphene_point_t out_pt;
            if (gtk_widget_compute_point(GTK_WIDGET(row), ls->list_box, &pt, &out_pt)) {
                gdouble row_y = (gdouble)out_pt.y;
                GtkAdjustment *vadj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(ls->scrolled_win));
                gdouble page_size = gtk_adjustment_get_page_size(vadj);
                gdouble val = gtk_adjustment_get_value(vadj);
                if (row_y + 40 > val + page_size) {
                    gtk_adjustment_set_value(vadj, row_y + 40 - page_size);
                }
            }
        }
        return GDK_EVENT_STOP;
    } else if (keyval == GDK_KEY_Up) {
        GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(ls->list_box));
        gint idx = row ? gtk_list_box_row_get_index(row) : 0;
        if (idx > 0) {
            row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(ls->list_box), idx - 1);
            if (row) {
                gtk_list_box_select_row(GTK_LIST_BOX(ls->list_box), row);
                graphene_point_t pt = GRAPHENE_POINT_INIT(0.f, 0.f);
                graphene_point_t out_pt;
                if (gtk_widget_compute_point(GTK_WIDGET(row), ls->list_box, &pt, &out_pt)) {
                    gdouble row_y = (gdouble)out_pt.y;
                    GtkAdjustment *vadj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(ls->scrolled_win));
                    gdouble val = gtk_adjustment_get_value(vadj);
                    if (row_y < val) {
                        gtk_adjustment_set_value(vadj, row_y);
                    }
                }
            }
        }
        return GDK_EVENT_STOP;
    }

    return GDK_EVENT_PROPAGATE;
}

static gchar *
abbreviate_home_path(const gchar *abs_path)
{
    if (!abs_path || !*abs_path)
        return g_strdup("");
    const char *home = g_get_home_dir();
    if (home && *home && g_str_has_prefix(abs_path, home)) {
        const char *rest = abs_path + strlen(home);
        if (*rest == '\0')
            return g_strdup("~");
        if (*rest == '/')
            return g_strdup_printf("~%s", rest);
    }
    return g_strdup(abs_path);
}

static void
append_launcher_item(ShellLauncherSurface *ls, LauncherItem *item)
{
    GtkWidget *list_row = gtk_list_box_row_new();
    if (item->non_activatable) {
        gtk_list_box_row_set_selectable(GTK_LIST_BOX_ROW(list_row), FALSE);
        gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(list_row), FALSE);
    }
    g_object_set_data_full(G_OBJECT(list_row), "launcher-item", item, free_launcher_item);

    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_valign(row, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(row, "shell-launcher-row");

    GtkWidget *img = NULL;
    if (item->type == LAUNCHER_ITEM_EMOJI) {
        img = gtk_label_new(item->icon ? item->icon : "😀");
        gtk_widget_add_css_class(img, "shell-launcher-emoji-icon");
    } else if (item->type == LAUNCHER_ITEM_WINDOW) {
        img = shell_icons_create_app_icon_widget(item->icon, 24);
    } else {
        img = shell_icons_create_icon_widget(item->icon, 24);
    }
    gtk_widget_set_valign(img, GTK_ALIGN_CENTER);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_hexpand(vbox, TRUE);
    gtk_widget_set_valign(vbox, GTK_ALIGN_CENTER);

    GtkWidget *lbl = gtk_label_new(item->title);
    gtk_widget_set_halign(lbl, GTK_ALIGN_START);
    gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);
    if (item->non_activatable)
        gtk_widget_add_css_class(lbl, "kajo-muted-hint");

    gtk_box_append(GTK_BOX(vbox), lbl);

    if (item->subtitle && *item->subtitle) {
        GtkWidget *sub_lbl = gtk_label_new(item->subtitle);
        gtk_widget_set_halign(sub_lbl, GTK_ALIGN_START);
        gtk_label_set_ellipsize(GTK_LABEL(sub_lbl), PANGO_ELLIPSIZE_END);
        gtk_widget_add_css_class(sub_lbl, "shell-popover-section-title");
        gtk_box_append(GTK_BOX(vbox), sub_lbl);
    }

    gtk_box_append(GTK_BOX(row), img);
    gtk_box_append(GTK_BOX(row), vbox);

    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(list_row), row);
    gtk_list_box_append(GTK_LIST_BOX(ls->list_box), list_row);
}

typedef struct {
    gconstpointer ptr;
    int           score;
    guint         launch_count;
} LauncherScoredHit;

static gint
cmp_scored_hits(gconstpointer a, gconstpointer b)
{
    const LauncherScoredHit *ha = (const LauncherScoredHit *)a;
    const LauncherScoredHit *hb = (const LauncherScoredHit *)b;
    if (hb->score != ha->score)
        return (hb->score > ha->score) - (hb->score < ha->score);
    if (hb->launch_count != ha->launch_count)
        return (hb->launch_count > ha->launch_count) - (hb->launch_count < ha->launch_count);
    return 0;
}

static void
update_launcher_results(ShellLauncherSurface *ls, const gchar *query)
{
    /* Clear listbox */
    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(ls->list_box)) != NULL) {
        gtk_list_box_remove(GTK_LIST_BOX(ls->list_box), child);
    }

    gchar *clean_query = g_strdup(query ? query : "");
    g_strstrip(clean_query);

    /* ── 1. Emoji Plugin (Prefix ':') ── */
    if (clean_query[0] == ':') {
        g_autofree gchar *eq = kajo_match_fold(clean_query + 1);
        g_autoptr(GArray) hits = g_array_new(FALSE, FALSE, sizeof(LauncherScoredHit));

        for (int i = 0; full_emoji_dataset[i].name != NULL; i++) {
            int score = 1;
            if (*eq != '\0') {
                const char *fields[2] = {
                    full_emoji_dataset[i].name,
                    full_emoji_dataset[i].keywords,
                };
                KajoMatchResult mr = kajo_match_folded_fields(eq, fields, 2, KAJO_MATCH_FUZZY);
                if (!mr.matched)
                    continue;
                score = mr.score;
            }
            LauncherScoredHit h = {
                .ptr = &full_emoji_dataset[i],
                .score = score,
                .launch_count = 0,
            };
            g_array_append_val(hits, h);
            if (*eq == '\0' && hits->len >= 100)
                break;
        }
        if (*eq != '\0' && hits->len > 1)
            g_array_sort(hits, cmp_scored_hits);

        guint limit = MIN(hits->len, 100u);
        for (guint i = 0; i < limit; i++) {
            const LauncherScoredHit *h = &g_array_index(hits, LauncherScoredHit, i);
            const ShellEmojiItem *em = (const ShellEmojiItem *)h->ptr;
            LauncherItem *item = g_new0(LauncherItem, 1);
            item->type = LAUNCHER_ITEM_EMOJI;
            item->title = g_strdup_printf("%s  :%s:", em->emoji, em->name);
            item->subtitle = NULL;
            item->icon = g_strdup(em->emoji);
            item->payload = g_strdup(em->emoji);
            append_launcher_item(ls, item);
        }
    }
    /* ── 2. Calculator Plugin (Prefix '=') ── */
    else if (clean_query[0] == '=') {
        const gchar *expr = clean_query + 1;
        while (*expr == ' ') expr++;
        if (*expr != '\0') {
            int err = 0;
            double res = te_interp(expr, &err);
            if (err == 0 && !isnan(res) && !isinf(res)) {
                gchar *res_str = g_strdup_printf("%.6g", res);
                LauncherItem *item = g_new0(LauncherItem, 1);
                item->type = LAUNCHER_ITEM_CALC;
                item->title = g_strdup_printf("= %s", res_str);
                item->subtitle = g_strdup("Copy calculation result to clipboard");
                item->icon = g_strdup("accessories-calculator-symbolic");
                item->payload = res_str;
                append_launcher_item(ls, item);
            }
        }
    }
    /* ── 3. Shell Command Plugin (Prefix '>') ── */
    else if (clean_query[0] == '>') {
        const gchar *cmd = clean_query + 1;
        if (*cmd != '\0') {
            LauncherItem *item = g_new0(LauncherItem, 1);
            item->type = LAUNCHER_ITEM_CMD;
            item->title = g_strdup_printf("> Run: %s", cmd);
            item->subtitle = g_strdup("Execute terminal command");
            item->icon = g_strdup("utilities-terminal-symbolic");
            item->payload = g_strdup(cmd);
            append_launcher_item(ls, item);
        }
    }
    /* ── 4. Window Switcher Plugin (Prefix 'w:') ── */
    else if ((clean_query[0] == 'w' || clean_query[0] == 'W') && clean_query[1] == ':') {
        g_autofree gchar *wq_fold = kajo_match_fold(clean_query + 2);
        const GArray *windows = shell_compositor_get_windows(ls->compositor);
        if (windows) {
            g_autoptr(GArray) hits = g_array_new(FALSE, FALSE, sizeof(LauncherScoredHit));
            for (guint i = 0; i < windows->len; i++) {
                const CompositorWindow *win = &g_array_index(windows, CompositorWindow, i);
                int score = 1;
                if (*wq_fold != '\0') {
                    const char *fields[2] = { win->title, win->app_id };
                    KajoMatchResult mr = kajo_match_folded_fields(wq_fold, fields, 2, KAJO_MATCH_FUZZY);
                    if (!mr.matched)
                        continue;
                    score = mr.score;
                }
                LauncherScoredHit h = { .ptr = win, .score = score, .launch_count = 0 };
                g_array_append_val(hits, h);
            }
            if (*wq_fold != '\0' && hits->len > 1)
                g_array_sort(hits, cmp_scored_hits);

            for (guint i = 0; i < hits->len; i++) {
                const CompositorWindow *win = (const CompositorWindow *)g_array_index(hits, LauncherScoredHit, i).ptr;
                LauncherItem *item = g_new0(LauncherItem, 1);
                item->type = LAUNCHER_ITEM_WINDOW;
                item->title = g_strdup_printf("%s — %s", win->app_id ? win->app_id : "Window", win->title ? win->title : "Untitled");
                item->subtitle = g_strdup_printf("Workspace #%" G_GUINT64_FORMAT " • Click or Enter to focus", win->workspace_id);
                item->icon = g_strdup(win->app_id ? win->app_id : "window-new-symbolic");
                item->payload = g_strdup_printf("%" G_GUINT64_FORMAT, win->id);
                append_launcher_item(ls, item);
            }
        }
    }
    /* ── 4.5. Indexed File Search Plugin (Prefix '/') ── */
    else if (clean_query[0] == '/') {
        guint added = 0;

        /* Direct path fast-path (/path/on/disk or /~/...) */
        g_autofree gchar *direct_path = NULL;
        if (g_str_has_prefix(clean_query, "/~") &&
            (clean_query[2] == '\0' || clean_query[2] == '/')) {
            direct_path = g_build_filename(g_get_home_dir(), clean_query + 2, NULL);
        } else {
            direct_path = g_strdup(clean_query);
        }

        if (direct_path && g_file_test(direct_path, G_FILE_TEST_EXISTS)) {
            gboolean is_dir = g_file_test(direct_path, G_FILE_TEST_IS_DIR);
            LauncherItem *item = g_new0(LauncherItem, 1);
            item->type = LAUNCHER_ITEM_FILE;
            item->title = g_strdup_printf("Open path: %s", direct_path);
            item->subtitle = g_strdup(is_dir
                ? "Directory • Enter open, Shift+Enter Files, Ctrl+C copy"
                : "Filesystem path • Enter open, Shift+Enter reveal, Ctrl+C copy");
            item->icon = g_strdup(is_dir ? "folder-symbolic" : "text-x-generic-symbolic");
            item->payload = g_strdup(direct_path);
            item->path = g_strdup(direct_path);
            append_launcher_item(ls, item);
            added++;
        }

        g_autofree gchar *fq = g_strdup(clean_query + 1);
        g_strstrip(fq);
        if (fq[0] != '\0') {
            KajoSearchQuery sq = {
                .domain        = NULL,
                .root_prefix   = NULL,
                .query         = fq,
                .include_dirs  = TRUE,
                .include_files = TRUE,
                .limit         = 40,
            };
            g_autoptr(GPtrArray) hits = kajo_search_db_query(NULL, &sq, NULL);
            for (guint i = 0; hits && i < hits->len; i++) {
                const KajoSearchResult *res = g_ptr_array_index(hits, i);
                if (direct_path && g_strcmp0(res->uri, direct_path) == 0)
                    continue;

                const char *display_path = (res->path && *res->path) ? res->path : res->uri;
                g_autofree gchar *parent = display_path ? g_path_get_dirname(display_path) : g_strdup("");
                g_autofree gchar *short_dir = abbreviate_home_path(parent);

                LauncherItem *item = g_new0(LauncherItem, 1);
                item->type = LAUNCHER_ITEM_FILE;
                if (res->domain && *res->domain) {
                    g_autofree gchar *dom_up = g_ascii_strup(res->domain, -1);
                    item->title = g_strdup_printf("%s  [%s]",
                                                  (res->title && *res->title) ? res->title : "File",
                                                  dom_up);
                } else {
                    item->title = g_strdup((res->title && *res->title) ? res->title : display_path);
                }

                if (res->subtitle && *res->subtitle)
                    item->subtitle = g_strdup_printf("%s • %s", res->subtitle, short_dir);
                else
                    item->subtitle = g_strdup(short_dir);

                if (g_strcmp0(res->domain, "mod") == 0)
                    item->icon = g_strdup("audio-x-generic-symbolic");
                else if (res->is_dir)
                    item->icon = g_strdup("folder-symbolic");
                else
                    item->icon = g_strdup("text-x-generic-symbolic");

                item->payload = g_strdup(res->uri ? res->uri : display_path);
                item->path = g_strdup(res->path ? res->path : "");
                item->domain = g_strdup(res->domain ? res->domain : "");
                append_launcher_item(ls, item);
                added++;
            }
        }

        if (added == 0) {
            LauncherItem *hint = g_new0(LauncherItem, 1);
            hint->type = LAUNCHER_ITEM_FILE;
            hint->non_activatable = TRUE;
            hint->title = g_strdup("No indexed files — check Settings → Search");
            hint->subtitle = g_strdup("Type /name, ext:pdf, in:docs, or an exact /path");
            hint->icon = g_strdup("edit-find-symbolic");
            append_launcher_item(ls, hint);
        }
    }
    /* ── 5. Applications Plugin (Bare Text) ── */
    else {
        g_autofree gchar *query_fold = kajo_match_fold(clean_query);
        g_autoptr(GArray) hits = g_array_new(FALSE, FALSE, sizeof(LauncherScoredHit));

        for (guint i = 0; i < ls->all_apps->len; i++) {
            AppEntry *app = g_ptr_array_index(ls->all_apps, i);
            int score = 1;
            if (*query_fold != '\0') {
                const char *fields[2] = { app->name, app->keywords };
                KajoMatchResult mr = kajo_match_folded_fields(query_fold, fields, 2, KAJO_MATCH_FUZZY);
                if (!mr.matched)
                    continue;
                score = mr.score;
            }
            LauncherScoredHit h = {
                .ptr = app,
                .score = score,
                .launch_count = app->launch_count,
            };
            g_array_append_val(hits, h);
            if (*query_fold == '\0' && hits->len >= 50)
                break;
        }
        if (*query_fold != '\0' && hits->len > 1)
            g_array_sort(hits, cmp_scored_hits);

        guint limit = MIN(hits->len, 50u);
        for (guint i = 0; i < limit; i++) {
            AppEntry *app = (AppEntry *)g_array_index(hits, LauncherScoredHit, i).ptr;
            LauncherItem *item = g_new0(LauncherItem, 1);
            item->type = LAUNCHER_ITEM_APP;
            item->title = g_strdup(app->name);
            item->subtitle = NULL;
            item->icon = g_strdup(app->icon);
            item->payload = g_strdup(app->exec);
            append_launcher_item(ls, item);
        }
    }

    /* Auto select first item */
    GtkListBoxRow *first = gtk_list_box_get_row_at_index(GTK_LIST_BOX(ls->list_box), 0);
    if (first) {
        gtk_list_box_select_row(GTK_LIST_BOX(ls->list_box), first);
    }

    g_free(clean_query);
}

static void
on_window_is_active_changed(GObject *gobject, GParamSpec *pspec, gpointer user_data)
{
    ShellLauncherSurface *ls = user_data;
    if (ls && ls->is_visible && !gtk_window_is_active(GTK_WINDOW(gobject))) {
        shell_launcher_surface_hide(ls);
    }
}

/* ─── Declarative GtkWindow Template Subclass ─── */

typedef struct _ShellLauncherWindow {
    GtkWindow parent_instance;

    GtkWidget *card;
    GtkWidget *search_entry;
    GtkWidget *scrolled_win;
    GtkWidget *list_box;
    gboolean   template_disposed;
} ShellLauncherWindow;

typedef struct _ShellLauncherWindowClass {
    GtkWindowClass parent_class;
} ShellLauncherWindowClass;

G_DEFINE_TYPE(ShellLauncherWindow, shell_launcher_window, GTK_TYPE_WINDOW)

static void
shell_launcher_window_dispose(GObject *object)
{
    ShellLauncherWindow *self = (ShellLauncherWindow *)object;
    if (!self->template_disposed) {
        self->template_disposed = TRUE;
        gtk_window_set_child(GTK_WINDOW(self), NULL);
        gtk_widget_dispose_template(GTK_WIDGET(self), shell_launcher_window_get_type());
    }
    G_OBJECT_CLASS(shell_launcher_window_parent_class)->dispose(object);
}

static void
shell_launcher_window_init(ShellLauncherWindow *self)
{
    gtk_widget_init_template(GTK_WIDGET(self));
}

static void
shell_launcher_window_class_init(ShellLauncherWindowClass *klass)
{
    G_OBJECT_CLASS(klass)->dispose = shell_launcher_window_dispose;
    GtkWidgetClass *widget_class = GTK_WIDGET_CLASS(klass);

    gtk_widget_class_set_template_from_resource(
        widget_class, "/org/kajo/shell/ui/launcher_window.ui");

    gtk_widget_class_bind_template_child(widget_class, ShellLauncherWindow, card);
    gtk_widget_class_bind_template_child(widget_class, ShellLauncherWindow, search_entry);
    gtk_widget_class_bind_template_child(widget_class, ShellLauncherWindow, scrolled_win);
    gtk_widget_class_bind_template_child(widget_class, ShellLauncherWindow, list_box);
}

static void
on_launcher_swiped(GtkGestureSwipe *gesture,
                   gdouble          vx,
                   gdouble          vy,
                   gpointer         user_data)
{
    ShellLauncherSurface *ls = (ShellLauncherSurface *)user_data;
    if (!ls || !ls->is_visible)
        return;

    /* Fast upward or horizontal swipe dismisses the launcher in touch/tablet mode */
    if ((vy < -450.0 && fabs(vy) > 1.4 * fabs(vx)) ||
        (fabs(vx) > 650.0 && fabs(vx) > 2.0 * fabs(vy))) {
        gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
        shell_launcher_surface_hide(ls);
    }
}

ShellLauncherSurface *
shell_launcher_surface_new(ShellCompositor *compositor)
{
    ShellLauncherSurface *ls = g_new0(ShellLauncherSurface, 1);
    ls->compositor = compositor;
    ls->is_visible = FALSE;

    populate_app_index(ls);

    ShellLauncherWindow *win = g_object_new(shell_launcher_window_get_type(), NULL);
    ls->window = GTK_WINDOW(win);
    ls->card = win->card;
    ls->search_entry = win->search_entry;
    ls->scrolled_win = win->scrolled_win;
    ls->list_box = win->list_box;

    /* Configure Wayland Layer-Shell Overlay */
    gtk_layer_init_for_window(ls->window);
    gtk_layer_set_layer(ls->window, GTK_LAYER_SHELL_LAYER_OVERLAY);
    gtk_layer_set_namespace(ls->window, "kajo-launcher");
    gtk_layer_set_keyboard_mode(ls->window, GTK_LAYER_SHELL_KEYBOARD_MODE_EXCLUSIVE);
    gtk_layer_set_exclusive_zone(ls->window, 0);

    /* Key Event Controller on Main Window with CAPTURE phase */
    GtkEventController *key_ctrl = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(key_ctrl, GTK_PHASE_CAPTURE);
    g_signal_connect(key_ctrl, "key-pressed", G_CALLBACK(on_key_pressed), ls);
    gtk_widget_add_controller(GTK_WIDGET(ls->window), key_ctrl);

    /* Touch Swipe Gesture Controller to dismiss Launcher in tablet mode */
    GtkGesture *swipe = gtk_gesture_swipe_new();
    g_signal_connect(swipe, "swipe", G_CALLBACK(on_launcher_swiped), ls);
    gtk_widget_add_controller(GTK_WIDGET(ls->window), GTK_EVENT_CONTROLLER(swipe));

    /* Dismiss when window loses active status / click outside */
    g_signal_connect(ls->window, "notify::is-active", G_CALLBACK(on_window_is_active_changed), ls);

    g_signal_connect(ls->search_entry, "search-changed", G_CALLBACK(on_search_changed), ls);
    g_signal_connect(ls->list_box, "row-activated", G_CALLBACK(on_row_activated), ls);

    gtk_widget_set_visible(GTK_WIDGET(ls->window), FALSE);

    return ls;
}

void
shell_launcher_surface_show(ShellLauncherSurface *ls)
{
    if (!ls) return;
    ls->is_visible = TRUE;

    gtk_editable_set_text(GTK_EDITABLE(ls->search_entry), "");
    update_launcher_results(ls, "");

    gtk_widget_set_visible(GTK_WIDGET(ls->window), TRUE);
    gtk_window_present(ls->window);
    gtk_widget_grab_focus(ls->search_entry);
}

void
shell_launcher_surface_hide(ShellLauncherSurface *ls)
{
    if (!ls) return;
    ls->is_visible = FALSE;
    gtk_widget_set_visible(GTK_WIDGET(ls->window), FALSE);
}

void
shell_launcher_surface_toggle(ShellLauncherSurface *ls)
{
    if (!ls) return;
    if (ls->is_visible) {
        shell_launcher_surface_hide(ls);
    } else {
        shell_launcher_surface_show(ls);
    }
}

void
shell_launcher_surface_destroy(ShellLauncherSurface *ls)
{
    if (!ls) return;

    if (ls->all_apps) {
        g_ptr_array_free(ls->all_apps, TRUE);
    }

    if (ls->window) {
        gtk_window_destroy(ls->window);
    }

    g_free(ls);
}
