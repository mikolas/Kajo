#include "files_window_private.h"

/* ─── Context Menu Popover (Item Context + Directory Background + Open With) ─── */

static GtkWidget *
create_ctx_action_button(const char *icon_name,
                         const char *label_text,
                         const char *shortcut_text,
                         gboolean is_danger,
                         GCallback callback,
                         gpointer user_data)
{
    GtkWidget *btn = gtk_button_new();
    gtk_widget_add_css_class(btn, "flat");
    gtk_widget_add_css_class(btn, "files-ctx-item");
    if (is_danger)
        gtk_widget_add_css_class(btn, "files-ctx-danger");

    GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_valign(hbox, GTK_ALIGN_CENTER);

    GtkWidget *ic = gtk_image_new_from_icon_name(icon_name);
    gtk_image_set_pixel_size(GTK_IMAGE(ic), 14);
    gtk_widget_add_css_class(ic, "files-ctx-icon");
    gtk_widget_set_valign(ic, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(hbox), ic);

    GtkWidget *lbl = gtk_label_new(label_text);
    gtk_widget_set_hexpand(lbl, TRUE);
    gtk_widget_set_halign(lbl, GTK_ALIGN_FILL);
    gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
    gtk_widget_set_valign(lbl, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(hbox), lbl);

    if (shortcut_text && shortcut_text[0] != '\0') {
        GtkWidget *sc = gtk_label_new(shortcut_text);
        gtk_widget_add_css_class(sc, "files-ctx-shortcut");
        gtk_widget_set_halign(sc, GTK_ALIGN_END);
        gtk_widget_set_valign(sc, GTK_ALIGN_CENTER);
        gtk_box_append(GTK_BOX(hbox), sc);
    }

    gtk_button_set_child(GTK_BUTTON(btn), hbox);
    g_object_set_data(G_OBJECT(btn), "ctx-label", lbl);
    if (callback)
        g_signal_connect(btn, "clicked", callback, user_data);
    return btn;
}

static void
set_ctx_action_button_label(GtkWidget *btn, const char *text)
{
    if (!btn || !text) return;
    GtkWidget *lbl = g_object_get_data(G_OBJECT(btn), "ctx-label");
    if (GTK_IS_LABEL(lbl))
        gtk_label_set_text(GTK_LABEL(lbl), text);
}

static void
close_context_menu(KajoFilesWindow *self)
{
    if (self && self->context_popover)
        gtk_popover_popdown(GTK_POPOVER(self->context_popover));
}

static void
on_ctx_open_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    close_context_menu(self);
    if (self->selected_item)
        files_window_activate_file_item(self, self->selected_item);
}

static void
on_ctx_quicklook_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    close_context_menu(self);
    if (self->selected_item)
        kajo_quicklook_show(self->quicklook);
}

static void
on_ctx_extract_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    close_context_menu(self);
    if (!self->selected_item || !self->current_dir)
        return;

    GFile *archive_file = kajo_file_item_get_file(self->selected_item);
    files_window_begin_op(self, "Extracting archive...");
    kajo_files_op_extract_archive_async(archive_file, self->current_dir, self->ops_cancel, files_window_on_file_op_completed, files_window_op_weak_new(self));
}

static void
on_ctx_compress_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    close_context_menu(self);
    files_window_show_inline_prompt(self, PROMPT_COMPRESS);
}

static void
on_ctx_item_terminal_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    close_context_menu(self);
    if (self->selected_item && kajo_file_item_is_dir(self->selected_item))
        kajo_files_open_terminal_at(kajo_file_item_get_file(self->selected_item));
    else if (self->current_dir)
        kajo_files_open_terminal_at(self->current_dir);
}

static void
on_ctx_item_newwin_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    close_context_menu(self);
    GtkApplication *app = gtk_window_get_application(GTK_WINDOW(self));
    const char *uri = NULL;
    g_autofree char *dir_uri = NULL;
    if (self->selected_item &&
        (kajo_file_item_is_dir(self->selected_item) || kajo_file_item_is_mountable(self->selected_item))) {
        uri = kajo_file_item_get_target_uri(self->selected_item);
        if (!uri) uri = kajo_file_item_get_uri(self->selected_item);
    } else if (self->current_dir) {
        dir_uri = g_file_get_uri(self->current_dir);
        uri = dir_uri;
    }
    GtkWidget *new_win = kajo_files_window_new(app, uri);
    gtk_window_present(GTK_WINDOW(new_win));
}

static void
on_ctx_item_pin_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    close_context_menu(self);
    if (!self->selected_item || !kajo_file_item_is_dir(self->selected_item) ||
        files_window_is_read_only_location(self))
        return;

    const char *uri = kajo_file_item_get_uri(self->selected_item);
    const char *name = kajo_file_item_get_display_name(self->selected_item);
    if (!uri || uri[0] == '\0')
        return;

    if (kajo_files_pinned_contains_uri(uri)) {
        if (kajo_files_pinned_remove_uri(uri)) {
            g_autofree char *msg = g_strdup_printf("Unpinned folder: %s", name ? name : uri);
            files_window_set_status_message(self, msg, FALSE);
        }
    } else {
        if (kajo_files_pinned_add_uri(uri)) {
            g_autofree char *msg = g_strdup_printf("Pinned folder to sidebar: %s", name ? name : uri);
            files_window_set_status_message(self, msg, FALSE);
        }
    }
    if (self->sidebar)
        kajo_files_sidebar_refresh(self->sidebar);
}

static void
on_ctx_bg_pin_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    close_context_menu(self);
    if (!self->current_dir || files_window_is_read_only_location(self))
        return;

    g_autofree char *uri = g_file_get_uri(self->current_dir);
    g_autofree char *base = g_file_get_basename(self->current_dir);
    const char *name = (base && base[0] != '\0') ? base : uri;
    if (!uri)
        return;

    if (kajo_files_pinned_contains_uri(uri)) {
        if (kajo_files_pinned_remove_uri(uri)) {
            g_autofree char *msg = g_strdup_printf("Unpinned folder: %s", name ? name : uri);
            files_window_set_status_message(self, msg, FALSE);
        }
    } else {
        if (kajo_files_pinned_add_uri(uri)) {
            g_autofree char *msg = g_strdup_printf("Pinned folder to sidebar: %s", name ? name : uri);
            files_window_set_status_message(self, msg, FALSE);
        }
    }
    if (self->sidebar)
        kajo_files_sidebar_refresh(self->sidebar);
}

static void
on_ctx_restore_trash_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    close_context_menu(self);
    on_trash_restore_clicked(NULL, self);
}

static void
on_ctx_copy_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    close_context_menu(self);
    g_autoptr(GPtrArray) sel_items = files_window_get_selected_items(self);
    if (!sel_items || sel_items->len == 0) return;
    kajo_files_clipboard_set(sel_items, FALSE);
    gtk_widget_set_sensitive(self->btn_paste, !files_window_is_read_only_location(self));
    g_autofree char *msg = g_strdup_printf("Copied %u item(s) to clipboard", sel_items->len);
    files_window_set_status_message(self, msg, FALSE);
}

static void
on_ctx_cut_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    close_context_menu(self);
    if (files_window_is_read_only_location(self)) {
        files_window_set_status_message(self, "Cannot cut items from this read-only location", TRUE);
        return;
    }
    g_autoptr(GPtrArray) sel_items = files_window_get_selected_items(self);
    if (!sel_items || sel_items->len == 0) return;
    kajo_files_clipboard_set(sel_items, TRUE);
    gtk_widget_set_sensitive(self->btn_paste, TRUE);
    g_autofree char *msg = g_strdup_printf("Cut %u item(s) to clipboard", sel_items->len);
    files_window_set_status_message(self, msg, FALSE);
}

void
files_window_copy_selected_item_path(KajoFilesWindow *self)
{
    if (!self) return;
    g_autoptr(GPtrArray) sel_items = files_window_get_selected_items(self);
    if (!sel_items || sel_items->len == 0) return;
    g_autofree char *copied = kajo_files_copy_items_paths_to_clipboard(sel_items);
    if (copied) {
        if (sel_items->len > 1) {
            g_autofree char *msg = g_strdup_printf("Copied %u paths to clipboard", sel_items->len);
            files_window_set_status_message(self, msg, FALSE);
        } else {
            g_autofree char *msg = g_strdup_printf("Copied path: %s", copied);
            files_window_set_status_message(self, msg, FALSE);
        }
    }
}

static void
on_ctx_copy_path_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    close_context_menu(self);
    files_window_copy_selected_item_path(self);
}

static void
on_ctx_rename_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    close_context_menu(self);
    files_window_show_inline_prompt(self, PROMPT_RENAME);
}

static void
on_ctx_move_trash_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    close_context_menu(self);
    files_window_trash_selected_item(self);
}

static void
on_ctx_delete_perm_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    close_context_menu(self);
    files_window_show_inline_prompt(self, PROMPT_DELETE_PERM);
}

static void
on_ctx_inspector_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    close_context_menu(self);
    on_btn_inspector_clicked(NULL, self);
}

static void
on_ctx_bg_mkdir_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    close_context_menu(self);
    files_window_show_inline_prompt(self, PROMPT_MKDIR);
}

static void
on_ctx_bg_new_file_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    close_context_menu(self);
    files_window_show_inline_prompt(self, PROMPT_NEW_FILE);
}

static void
on_ctx_bg_paste_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    close_context_menu(self);
    on_btn_paste_clicked(NULL, self);
}

static void
on_ctx_bg_terminal_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    close_context_menu(self);
    on_btn_terminal_clicked(NULL, self);
}

static void
on_ctx_bg_newwin_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    close_context_menu(self);
    GtkApplication *app = gtk_window_get_application(GTK_WINDOW(self));
    g_autofree char *uri = self->current_dir ? g_file_get_uri(self->current_dir) : NULL;
    GtkWidget *new_win = kajo_files_window_new(app, uri);
    gtk_window_present(GTK_WINDOW(new_win));
}

static void
on_ctx_bg_hidden_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    close_context_menu(self);
    on_btn_hidden_clicked(NULL, self);
}

static void
on_ctx_bg_reload_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    close_context_menu(self);
    files_window_reload_directory(self);
}

/* ─── Open With Sub-View Handlers ─── */

static void
on_ctx_open_with_app_clicked(GtkButton *btn, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    GAppInfo *raw_app = g_object_get_data(G_OBJECT(btn), "app-info");
    g_autoptr(KajoFileItem) item = (self && self->ctx_ow_item)
        ? g_object_ref(self->ctx_ow_item)
        : ((self && self->selected_item) ? g_object_ref(self->selected_item) : NULL);
    g_autoptr(GAppInfo) app_info = raw_app ? g_object_ref(raw_app) : NULL;
    gboolean set_default = self ? self->open_with_set_default : FALSE;

    close_context_menu(self);

    if (!self || !item || !app_info)
        return;

    g_autoptr(GError) err = NULL;
    if (kajo_files_open_item_with_app(item, app_info, set_default, &err)) {
        if (set_default) {
            g_autofree char *msg = g_strdup_printf(
                "Opened with %s (saved as default for %s)",
                g_app_info_get_display_name(app_info),
                kajo_file_item_get_content_type(item)
            );
            files_window_set_status_message(self, msg, FALSE);
        }
    } else if (err) {
        files_window_set_status_message(self, err->message, TRUE);
    }
}

/* Built-in "Open With" choices for disk images (the plain Open action mounts them). They do not
 * take part in "Set as Default for this type". */

static void
on_ow_mount_image_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    g_autoptr(KajoFileItem) item = (self && self->ctx_ow_item)
        ? g_object_ref(self->ctx_ow_item)
        : ((self && self->selected_item) ? g_object_ref(self->selected_item) : NULL);
    close_context_menu(self);
    if (self && item)
        files_window_open_disk_image(self, kajo_file_item_get_file(item), FALSE);
}

static void
on_ctx_ow_default_toggle_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    self->open_with_set_default = !self->open_with_set_default;
    gtk_button_set_label(
        GTK_BUTTON(self->ctx_ow_default_btn),
        self->open_with_set_default ? "☑  Set as Default for this type" : "☐  Set as Default for this type"
    );
    files_window_set_widget_active_class(self->ctx_ow_default_btn, self->open_with_set_default);
}

static void
on_ctx_ow_back_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    gtk_stack_set_visible_child_name(GTK_STACK(self->ctx_stack), "main");
}

static gboolean
is_retro_mod_candidate(const char *ctype, const char *filename)
{
    static const char *const mod_mimes[] = {
        "audio/x-mod", "audio/x-xm", "audio/x-s3m", "audio/x-it",
        "audio/x-med", "audio/x-stm", "audio/x-amf", "audio/prs.sid",
        "audio/x-psf", "audio/x-minipsf", "audio/x-spc", "audio/x-nsf",
        "audio/x-sc68", NULL
    };
    if (ctype) {
        for (int i = 0; mod_mimes[i]; i++) {
            if (g_strcmp0(ctype, mod_mimes[i]) == 0)
                return TRUE;
        }
    }
    if (!filename || filename[0] == '\0')
        return FALSE;

    g_autofree char *lower = g_ascii_strdown(filename, -1);
    static const char *const prefixes[] = {
        "mod.", "cust.", "custom.", "mdat.", "tfx.", "fc.", "fc13.", "fc14.",
        "ahx.", "hvl.", "med.", "sid.", "okta.", "hip.", "hipc.", "hip7.",
        "dm.", "dm2.", "bp.", "bp3.", "dw.", "mon.", "rjp.", "sng.",
        "sfx.", "stp.", "digi.", "dbm.", "sndh.", "sc68.", "ym.", NULL
    };
    for (int i = 0; prefixes[i]; i++) {
        if (g_str_has_prefix(lower, prefixes[i]))
            return TRUE;
    }

    static const char *const suffixes[] = {
        ".mod", ".xm", ".s3m", ".it", ".mptm", ".med", ".mmd0", ".mmd1",
        ".mmd2", ".mmd3", ".sid", ".mus", ".cust", ".custom", ".fc", ".fc13",
        ".fc14", ".ahx", ".hvl", ".tfx", ".mdat", ".okta", ".okt", ".hip",
        ".hipc", ".hip7", ".dm", ".dm2", ".bp", ".bp3", ".dw", ".mon",
        ".rjp", ".sng", ".sap", ".nsf", ".nsfe", ".spc", ".vgm", ".vgz",
        ".gym", ".hes", ".kss", ".ay", ".gbs", ".psf", ".minipsf", ".ym",
        ".sndh", ".sc68", ".stm", ".669", ".mtm", ".ult", ".far", ".psm",
        ".ptm", ".dbm", ".digi", ".sfx", ".stp", ".symmod", ".mo3", ".umx", NULL
    };
    for (int i = 0; suffixes[i]; i++) {
        if (g_str_has_suffix(lower, suffixes[i]))
            return TRUE;
    }
    return FALSE;
}

static GAppInfo *
load_kajo_desktop_app(const char *desktop_id)
{
    if (!desktop_id)
        return NULL;
    GDesktopAppInfo *dt = g_desktop_app_info_new(desktop_id);
    if (!dt) {
        g_autofree char *sys_path = g_build_filename("/usr/local/share/applications", desktop_id, NULL);
        if (g_file_test(sys_path, G_FILE_TEST_EXISTS))
            dt = g_desktop_app_info_new_from_filename(sys_path);
    }
    return dt ? G_APP_INFO(dt) : NULL;
}

static gboolean
app_list_contains(GList *list, GAppInfo *target)
{
    if (!target)
        return FALSE;
    const char *tid = g_app_info_get_id(target);
    for (GList *l = list; l != NULL; l = l->next) {
        GAppInfo *cand = G_APP_INFO(l->data);
        if (g_app_info_equal(cand, target))
            return TRUE;
        const char *cid = g_app_info_get_id(cand);
        if (tid && cid && g_strcmp0(cid, tid) == 0)
            return TRUE;
    }
    return FALSE;
}

static gint
compare_app_info_by_name(gconstpointer a, gconstpointer b)
{
    GAppInfo *aa = G_APP_INFO((gpointer)a);
    GAppInfo *bb = G_APP_INFO((gpointer)b);
    const char *na = g_app_info_get_display_name(aa);
    const char *nb = g_app_info_get_display_name(bb);
    g_autofree char *fa = g_utf8_casefold(na ? na : "", -1);
    g_autofree char *fb = g_utf8_casefold(nb ? nb : "", -1);
    return g_strcmp0(fa, fb);
}

static gboolean
app_matches_filter(GAppInfo *app, const char *folded_filter)
{
    if (!folded_filter || folded_filter[0] == '\0')
        return TRUE;

    const char *fields[3] = {
        g_app_info_get_display_name(app),
        g_app_info_get_name(app),
        g_app_info_get_executable(app),
    };
    for (int i = 0; i < 3; i++) {
        if (!fields[i] || fields[i][0] == '\0')
            continue;
        g_autofree char *f = g_utf8_casefold(fields[i], -1);
        if (strstr(f, folded_filter) != NULL)
            return TRUE;
    }
    return FALSE;
}

static GtkWidget *
create_open_with_app_row(KajoFilesWindow *self, GAppInfo *app, GAppInfo *default_app)
{
    GtkWidget *row_btn = gtk_button_new();
    gtk_widget_add_css_class(row_btn, "flat");
    gtk_widget_add_css_class(row_btn, "files-menu-row");
    if (default_app && g_app_info_equal(app, default_app))
        gtk_widget_add_css_class(row_btn, "active");

    GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_valign(hbox, GTK_ALIGN_CENTER);

    GIcon *gicon = g_app_info_get_icon(app);
    GtkWidget *ic = gicon
        ? gtk_image_new_from_gicon(gicon)
        : gtk_image_new_from_icon_name("application-x-executable");
    gtk_image_set_pixel_size(GTK_IMAGE(ic), 16);
    gtk_widget_set_valign(ic, GTK_ALIGN_CENTER);

    GtkWidget *nm = gtk_label_new(g_app_info_get_display_name(app));
    gtk_widget_set_hexpand(nm, TRUE);
    gtk_widget_set_halign(nm, GTK_ALIGN_START);
    gtk_widget_set_valign(nm, GTK_ALIGN_CENTER);
    gtk_label_set_ellipsize(GTK_LABEL(nm), PANGO_ELLIPSIZE_END);

    gtk_box_append(GTK_BOX(hbox), ic);
    gtk_box_append(GTK_BOX(hbox), nm);

    if (default_app && g_app_info_equal(app, default_app)) {
        GtkWidget *def_badge = gtk_label_new("DEFAULT");
        gtk_widget_add_css_class(def_badge, "files-ctx-shortcut");
        gtk_widget_set_valign(def_badge, GTK_ALIGN_CENTER);
        gtk_box_append(GTK_BOX(hbox), def_badge);
    }

    gtk_button_set_child(GTK_BUTTON(row_btn), hbox);
    g_object_set_data_full(G_OBJECT(row_btn), "app-info", g_object_ref(app), g_object_unref);
    g_signal_connect(row_btn, "clicked", G_CALLBACK(on_ctx_open_with_app_clicked), self);
    return row_btn;
}

static void
append_ow_section_header(GtkWidget *list_box, const char *title)
{
    GtkWidget *hdr = gtk_label_new(title);
    gtk_widget_add_css_class(hdr, "shell-popover-subtitle");
    gtk_widget_set_halign(hdr, GTK_ALIGN_START);
    gtk_widget_set_margin_top(hdr, 4);
    gtk_widget_set_margin_start(hdr, 2);
    gtk_box_append(GTK_BOX(list_box), hdr);
}

static void
populate_open_with_list(KajoFilesWindow *self, const char *filter_text)
{
    if (!self || !self->ctx_ow_list_box)
        return;

    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(self->ctx_ow_list_box)) != NULL) {
        gtk_box_remove(GTK_BOX(self->ctx_ow_list_box), child);
    }

    KajoFileItem *item = self->ctx_ow_item ? self->ctx_ow_item : self->selected_item;
    if (!item)
        return;

    const char *ctype = kajo_file_item_get_content_type(item);
    const char *item_name = kajo_file_item_get_name(item);
    g_autofree char *item_local = g_file_get_path(kajo_file_item_get_file(item));
    g_autofree char *folded_filter = (filter_text && filter_text[0] != '\0')
        ? g_utf8_casefold(filter_text, -1)
        : NULL;

    g_autoptr(GAppInfo) default_app = ctype ? g_app_info_get_default_for_type(ctype, FALSE) : NULL;
    GList *raw_rec = ctype ? g_app_info_get_all_for_type(ctype) : NULL;
    GList *recommended = NULL;

    for (GList *l = raw_rec; l != NULL; l = l->next) {
        GAppInfo *app = G_APP_INFO(l->data);
        if ((g_app_info_should_show(app) || (default_app && g_app_info_equal(app, default_app))) &&
            !app_list_contains(recommended, app)) {
            recommended = g_list_append(recommended, g_object_ref(app));
        }
    }
    g_list_free_full(raw_rec, g_object_unref);

    if (ctype && (g_str_has_prefix(ctype, "video/") ||
                  g_str_has_prefix(ctype, "audio/") ||
                  g_strcmp0(ctype, "application/ogg") == 0)) {
        GAppInfo *kp_info = load_kajo_desktop_app("org.kajo.Player.desktop");
        if (kp_info) {
            if (!app_list_contains(recommended, kp_info))
                recommended = g_list_prepend(recommended, kp_info);
            else
                g_object_unref(kp_info);
        }
    }

    if (is_retro_mod_candidate(ctype, item_name)) {
        GAppInfo *km_info = load_kajo_desktop_app("org.kajo.Mod.desktop");
        if (km_info) {
            if (!app_list_contains(recommended, km_info))
                recommended = g_list_prepend(recommended, km_info);
            else
                g_object_unref(km_info);
        }
    }

    GList *all_apps = g_app_info_get_all();
    GList *others = NULL;
    for (GList *l = all_apps; l != NULL; l = l->next) {
        GAppInfo *app = G_APP_INFO(l->data);
        if (!g_app_info_should_show(app))
            continue;
        if (app_list_contains(recommended, app) || app_list_contains(others, app))
            continue;
        others = g_list_prepend(others, g_object_ref(app));
    }
    g_list_free_full(all_apps, g_object_unref);
    others = g_list_sort(others, compare_app_info_by_name);

    guint total_rows = 0;

    if (item_local && kajo_files_is_disk_image(ctype, item_name) &&
        (!folded_filter || strstr("mount disk image", folded_filter) != NULL)) {
        gtk_box_append(GTK_BOX(self->ctx_ow_list_box), create_ctx_action_button(
            "drive-optical-symbolic", "Mount Disk Image", "", FALSE, G_CALLBACK(on_ow_mount_image_clicked), self));
        total_rows++;
    }

    guint rec_count = 0;
    for (GList *l = recommended; l != NULL; l = l->next) {
        GAppInfo *app = G_APP_INFO(l->data);
        if (!app_matches_filter(app, folded_filter))
            continue;
        if (rec_count == 0)
            append_ow_section_header(self->ctx_ow_list_box, "RECOMMENDED");
        gtk_box_append(GTK_BOX(self->ctx_ow_list_box), create_open_with_app_row(self, app, default_app));
        rec_count++;
        total_rows++;
    }

    guint other_count = 0;
    for (GList *l = others; l != NULL; l = l->next) {
        GAppInfo *app = G_APP_INFO(l->data);
        if (!app_matches_filter(app, folded_filter))
            continue;
        if (other_count == 0) {
            append_ow_section_header(
                self->ctx_ow_list_box,
                rec_count > 0 ? "OTHER APPLICATIONS" : "ALL APPLICATIONS"
            );
        }
        gtk_box_append(GTK_BOX(self->ctx_ow_list_box), create_open_with_app_row(self, app, default_app));
        other_count++;
        total_rows++;
    }

    if (total_rows == 0) {
        GtkWidget *empty = gtk_label_new(
            (folded_filter && folded_filter[0] != '\0')
                ? "No matching applications"
                : "No applications installed"
        );
        gtk_widget_add_css_class(empty, "shell-popover-subtitle");
        gtk_label_set_wrap(GTK_LABEL(empty), TRUE);
        gtk_widget_set_margin_top(empty, 8);
        gtk_widget_set_margin_bottom(empty, 8);
        gtk_box_append(GTK_BOX(self->ctx_ow_list_box), empty);
    }

    g_list_free_full(recommended, g_object_unref);
    g_list_free_full(others, g_object_unref);
}

static void
on_ctx_ow_search_changed(GtkSearchEntry *entry, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    if (!self || self->disposing || !self->context_popover || !gtk_widget_get_visible(self->context_popover))
        return;
    const char *q = gtk_editable_get_text(GTK_EDITABLE(entry));
    populate_open_with_list(self, q);
}

static void
on_context_popover_closed(GtkPopover *popover G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    if (!self || self->disposing)
        return;
    g_clear_object(&self->ctx_ow_item);
    if (self->ctx_ow_search_entry) {
        g_signal_handlers_block_by_func(self->ctx_ow_search_entry, on_ctx_ow_search_changed, self);
        gtk_editable_set_text(GTK_EDITABLE(self->ctx_ow_search_entry), "");
        g_signal_handlers_unblock_by_func(self->ctx_ow_search_entry, on_ctx_ow_search_changed, self);
    }
}

static void
on_ctx_open_with_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    if (!self->selected_item) return;

    g_set_object(&self->ctx_ow_item, self->selected_item);

    const char *ctype = kajo_file_item_get_content_type(self->selected_item);
    gtk_label_set_text(GTK_LABEL(self->ctx_ow_mime_lbl), ctype ? ctype : "application/octet-stream");

    self->open_with_set_default = FALSE;
    gtk_button_set_label(GTK_BUTTON(self->ctx_ow_default_btn), "☐  Set as Default for this type");
    files_window_set_widget_active_class(self->ctx_ow_default_btn, FALSE);

    if (self->ctx_ow_search_entry) {
        g_signal_handlers_block_by_func(self->ctx_ow_search_entry, on_ctx_ow_search_changed, self);
        gtk_editable_set_text(GTK_EDITABLE(self->ctx_ow_search_entry), "");
        g_signal_handlers_unblock_by_func(self->ctx_ow_search_entry, on_ctx_ow_search_changed, self);
    }

    populate_open_with_list(self, "");
    gtk_stack_set_visible_child_name(GTK_STACK(self->ctx_stack), "open_with");
}

void
files_window_build_context_menu_popover(KajoFilesWindow *self)
{
    self->context_popover = gtk_popover_new();
    gtk_popover_set_has_arrow(GTK_POPOVER(self->context_popover), FALSE);
    gtk_popover_set_autohide(GTK_POPOVER(self->context_popover), TRUE);
    gtk_popover_set_position(GTK_POPOVER(self->context_popover), GTK_POS_RIGHT);
    gtk_widget_add_css_class(self->context_popover, "shell-popover");
    gtk_widget_add_css_class(self->context_popover, "files-context-popover");
    gtk_widget_set_parent(
        self->context_popover,
        self->content_vbox ? self->content_vbox : GTK_WIDGET(self->root_overlay)
    );
    g_signal_connect(self->context_popover, "closed", G_CALLBACK(on_context_popover_closed), self);

    self->ctx_stack = gtk_stack_new();
    gtk_stack_set_transition_type(GTK_STACK(self->ctx_stack), GTK_STACK_TRANSITION_TYPE_SLIDE_LEFT_RIGHT);
    gtk_stack_set_vhomogeneous(GTK_STACK(self->ctx_stack), FALSE);
    gtk_stack_set_hhomogeneous(GTK_STACK(self->ctx_stack), FALSE);
    gtk_widget_set_size_request(self->ctx_stack, 280, -1);

    /* ── Page 1: Main Context Menu (Item or Directory Background) ── */
    GtkWidget *main_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

    GtkWidget *hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(hdr, "shell-popover-header");
    gtk_widget_set_valign(hdr, GTK_ALIGN_CENTER);

    self->ctx_hdr_icon = gtk_image_new_from_icon_name("folder");
    gtk_image_set_pixel_size(GTK_IMAGE(self->ctx_hdr_icon), 16);
    gtk_widget_set_valign(self->ctx_hdr_icon, GTK_ALIGN_CENTER);

    self->ctx_hdr_title_lbl = gtk_label_new("ITEM");
    gtk_widget_add_css_class(self->ctx_hdr_title_lbl, "files-ctx-title");
    gtk_widget_set_hexpand(self->ctx_hdr_title_lbl, TRUE);
    gtk_widget_set_halign(self->ctx_hdr_title_lbl, GTK_ALIGN_FILL);
    gtk_label_set_xalign(GTK_LABEL(self->ctx_hdr_title_lbl), 0.0f);
    gtk_widget_set_valign(self->ctx_hdr_title_lbl, GTK_ALIGN_CENTER);
    gtk_label_set_ellipsize(GTK_LABEL(self->ctx_hdr_title_lbl), PANGO_ELLIPSIZE_MIDDLE);

    self->ctx_hdr_badge_lbl = gtk_label_new("");
    gtk_widget_add_css_class(self->ctx_hdr_badge_lbl, "shell-popover-badge");
    gtk_widget_set_halign(self->ctx_hdr_badge_lbl, GTK_ALIGN_END);
    gtk_widget_set_valign(self->ctx_hdr_badge_lbl, GTK_ALIGN_CENTER);

    gtk_box_append(GTK_BOX(hdr), self->ctx_hdr_icon);
    gtk_box_append(GTK_BOX(hdr), self->ctx_hdr_title_lbl);
    gtk_box_append(GTK_BOX(hdr), self->ctx_hdr_badge_lbl);
    gtk_box_append(GTK_BOX(main_page), hdr);

    /* Item Actions Box */
    self->ctx_item_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
    gtk_widget_add_css_class(self->ctx_item_box, "shell-popover-body");

    self->ctx_btn_open = create_ctx_action_button(
        "media-playback-start-symbolic", "Open", "Enter", FALSE, G_CALLBACK(on_ctx_open_clicked), self);
    gtk_box_append(GTK_BOX(self->ctx_item_box), self->ctx_btn_open);

    self->ctx_btn_open_with = create_ctx_action_button(
        "system-run-symbolic", "Open With...", "▸", FALSE, G_CALLBACK(on_ctx_open_with_clicked), self);
    gtk_box_append(GTK_BOX(self->ctx_item_box), self->ctx_btn_open_with);

    self->ctx_btn_quicklook = create_ctx_action_button(
        "view-reveal-symbolic", "Quick Look", "Space", FALSE, G_CALLBACK(on_ctx_quicklook_clicked), self);
    gtk_box_append(GTK_BOX(self->ctx_item_box), self->ctx_btn_quicklook);

    self->ctx_btn_extract = create_ctx_action_button(
        "package-x-generic-symbolic", "Extract Here", "", FALSE, G_CALLBACK(on_ctx_extract_clicked), self);
    gtk_box_append(GTK_BOX(self->ctx_item_box), self->ctx_btn_extract);

    self->ctx_btn_compress = create_ctx_action_button(
        "package-x-generic-symbolic", "Compress to Archive...", "Ctrl+Shift+A", FALSE, G_CALLBACK(on_ctx_compress_clicked), self);
    gtk_box_append(GTK_BOX(self->ctx_item_box), self->ctx_btn_compress);

    self->ctx_btn_item_terminal = create_ctx_action_button(
        "utilities-terminal-symbolic", "Open Terminal Here", "", FALSE, G_CALLBACK(on_ctx_item_terminal_clicked), self);
    gtk_box_append(GTK_BOX(self->ctx_item_box), self->ctx_btn_item_terminal);

    self->ctx_btn_item_newwin = create_ctx_action_button(
        "window-new-symbolic", "Open in New Window", "Ctrl+N", FALSE, G_CALLBACK(on_ctx_item_newwin_clicked), self);
    gtk_box_append(GTK_BOX(self->ctx_item_box), self->ctx_btn_item_newwin);

    self->ctx_btn_pin = create_ctx_action_button(
        "view-pin-symbolic", "Pin to Sidebar", "", FALSE, G_CALLBACK(on_ctx_item_pin_clicked), self);
    gtk_box_append(GTK_BOX(self->ctx_item_box), self->ctx_btn_pin);

    self->ctx_btn_restore_trash = create_ctx_action_button(
        "edit-undo-symbolic", "Restore from Trash", "", FALSE, G_CALLBACK(on_ctx_restore_trash_clicked), self);
    gtk_box_append(GTK_BOX(self->ctx_item_box), self->ctx_btn_restore_trash);

    gtk_box_append(GTK_BOX(self->ctx_item_box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));

    gtk_box_append(GTK_BOX(self->ctx_item_box),
        create_ctx_action_button("edit-copy-symbolic", "Copy", "Ctrl+C", FALSE, G_CALLBACK(on_ctx_copy_clicked), self));
    self->ctx_btn_cut = create_ctx_action_button(
        "edit-cut-symbolic", "Cut", "Ctrl+X", FALSE, G_CALLBACK(on_ctx_cut_clicked), self);
    gtk_box_append(GTK_BOX(self->ctx_item_box), self->ctx_btn_cut);
    gtk_box_append(GTK_BOX(self->ctx_item_box),
        create_ctx_action_button("insert-link-symbolic", "Copy Path / URI", "Ctrl+Shift+C", FALSE, G_CALLBACK(on_ctx_copy_path_clicked), self));

    gtk_box_append(GTK_BOX(self->ctx_item_box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));

    self->ctx_btn_rename = create_ctx_action_button(
        "document-edit-symbolic", "Rename...", "F2", FALSE, G_CALLBACK(on_ctx_rename_clicked), self);
    gtk_box_append(GTK_BOX(self->ctx_item_box), self->ctx_btn_rename);

    self->ctx_btn_move_trash = create_ctx_action_button(
        "user-trash-symbolic", "Move to Trash", "Del", FALSE, G_CALLBACK(on_ctx_move_trash_clicked), self);
    gtk_box_append(GTK_BOX(self->ctx_item_box), self->ctx_btn_move_trash);

    self->ctx_btn_delete_perm = create_ctx_action_button(
        "edit-delete-symbolic", "Delete Permanently", "Shift+Del", TRUE, G_CALLBACK(on_ctx_delete_perm_clicked), self);
    gtk_box_append(GTK_BOX(self->ctx_item_box), self->ctx_btn_delete_perm);

    gtk_box_append(GTK_BOX(self->ctx_item_box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));

    gtk_box_append(GTK_BOX(self->ctx_item_box),
        create_ctx_action_button("dialog-information-symbolic", "Toggle Inspector", "Ctrl+I", FALSE, G_CALLBACK(on_ctx_inspector_clicked), self));

    gtk_box_append(GTK_BOX(main_page), self->ctx_item_box);

    /* Directory Background Actions Box */
    self->ctx_bg_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
    gtk_widget_add_css_class(self->ctx_bg_box, "shell-popover-body");

    self->ctx_btn_bg_mkdir = create_ctx_action_button(
        "folder-new-symbolic", "New Folder...", "Ctrl+Shift+N", FALSE, G_CALLBACK(on_ctx_bg_mkdir_clicked), self);
    gtk_box_append(GTK_BOX(self->ctx_bg_box), self->ctx_btn_bg_mkdir);
    self->ctx_btn_bg_new_file = create_ctx_action_button(
        "document-new-symbolic", "New Empty File...", "Ctrl+Alt+N", FALSE, G_CALLBACK(on_ctx_bg_new_file_clicked), self);
    gtk_box_append(GTK_BOX(self->ctx_bg_box), self->ctx_btn_bg_new_file);

    self->ctx_btn_bg_paste = create_ctx_action_button(
        "edit-paste-symbolic", "Paste Here", "Ctrl+V", FALSE, G_CALLBACK(on_ctx_bg_paste_clicked), self);
    gtk_box_append(GTK_BOX(self->ctx_bg_box), self->ctx_btn_bg_paste);

    gtk_box_append(GTK_BOX(self->ctx_bg_box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));

    gtk_box_append(GTK_BOX(self->ctx_bg_box),
        create_ctx_action_button("utilities-terminal-symbolic", "Open Terminal Here", "Ctrl+Shift+T", FALSE, G_CALLBACK(on_ctx_bg_terminal_clicked), self));
    gtk_box_append(GTK_BOX(self->ctx_bg_box),
        create_ctx_action_button("window-new-symbolic", "Open in New Window", "Ctrl+N", FALSE, G_CALLBACK(on_ctx_bg_newwin_clicked), self));

    self->ctx_btn_bg_pin = create_ctx_action_button(
        "view-pin-symbolic", "Pin Folder to Sidebar", "", FALSE, G_CALLBACK(on_ctx_bg_pin_clicked), self);
    gtk_box_append(GTK_BOX(self->ctx_bg_box), self->ctx_btn_bg_pin);

    gtk_box_append(GTK_BOX(self->ctx_bg_box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));

    gtk_box_append(GTK_BOX(self->ctx_bg_box),
        create_ctx_action_button("view-reveal-symbolic", "Toggle Hidden Files", "Ctrl+H", FALSE, G_CALLBACK(on_ctx_bg_hidden_clicked), self));
    gtk_box_append(GTK_BOX(self->ctx_bg_box),
        create_ctx_action_button("view-refresh-symbolic", "Reload Directory", "Ctrl+R", FALSE, G_CALLBACK(on_ctx_bg_reload_clicked), self));
    gtk_box_append(GTK_BOX(self->ctx_bg_box),
        create_ctx_action_button("dialog-information-symbolic", "Toggle Inspector", "Ctrl+I", FALSE, G_CALLBACK(on_ctx_inspector_clicked), self));

    gtk_box_append(GTK_BOX(main_page), self->ctx_bg_box);
    gtk_stack_add_named(GTK_STACK(self->ctx_stack), main_page, "main");

    /* ── Page 2: Open With / Set Default Sub-View ── */
    GtkWidget *ow_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

    GtkWidget *ow_hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_add_css_class(ow_hdr, "shell-popover-header");
    gtk_widget_set_valign(ow_hdr, GTK_ALIGN_CENTER);

    GtkWidget *btn_back = gtk_button_new_with_label("← BACK");
    gtk_widget_add_css_class(btn_back, "flat");
    gtk_widget_add_css_class(btn_back, "kajo-tool-btn");
    gtk_widget_set_valign(btn_back, GTK_ALIGN_CENTER);
    g_signal_connect(btn_back, "clicked", G_CALLBACK(on_ctx_ow_back_clicked), self);

    self->ctx_ow_mime_lbl = gtk_label_new("MIME");
    gtk_widget_add_css_class(self->ctx_ow_mime_lbl, "shell-popover-badge");
    gtk_widget_set_hexpand(self->ctx_ow_mime_lbl, TRUE);
    gtk_widget_set_halign(self->ctx_ow_mime_lbl, GTK_ALIGN_END);
    gtk_widget_set_valign(self->ctx_ow_mime_lbl, GTK_ALIGN_CENTER);
    gtk_label_set_ellipsize(GTK_LABEL(self->ctx_ow_mime_lbl), PANGO_ELLIPSIZE_MIDDLE);

    gtk_box_append(GTK_BOX(ow_hdr), btn_back);
    gtk_box_append(GTK_BOX(ow_hdr), self->ctx_ow_mime_lbl);
    gtk_box_append(GTK_BOX(ow_page), ow_hdr);

    GtkWidget *ow_body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_add_css_class(ow_body, "shell-popover-body");

    self->ctx_ow_search_entry = gtk_search_entry_new();
    gtk_widget_add_css_class(self->ctx_ow_search_entry, "kajo-search-entry");
    gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(self->ctx_ow_search_entry), "Filter applications...");
    g_signal_connect(self->ctx_ow_search_entry, "search-changed", G_CALLBACK(on_ctx_ow_search_changed), self);
    gtk_box_append(GTK_BOX(ow_body), self->ctx_ow_search_entry);

    GtkWidget *ow_scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(ow_scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(ow_scroll), 260);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(ow_scroll), TRUE);

    self->ctx_ow_list_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(ow_scroll), self->ctx_ow_list_box);
    gtk_box_append(GTK_BOX(ow_body), ow_scroll);

    gtk_box_append(GTK_BOX(ow_body), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));

    self->ctx_ow_default_btn = gtk_button_new_with_label("☐  Set as Default for this type");
    gtk_widget_add_css_class(self->ctx_ow_default_btn, "flat");
    gtk_widget_add_css_class(self->ctx_ow_default_btn, "files-menu-row");
    g_signal_connect(self->ctx_ow_default_btn, "clicked", G_CALLBACK(on_ctx_ow_default_toggle_clicked), self);
    gtk_box_append(GTK_BOX(ow_body), self->ctx_ow_default_btn);

    gtk_box_append(GTK_BOX(ow_page), ow_body);
    gtk_stack_add_named(GTK_STACK(self->ctx_stack), ow_page, "open_with");

    gtk_popover_set_child(GTK_POPOVER(self->context_popover), self->ctx_stack);
}

static void
open_context_menu_at(KajoFilesWindow *self, KajoFileItem *item, int x, int y)
{
    if (!self || !self->context_popover)
        return;

    gtk_stack_set_visible_child_name(GTK_STACK(self->ctx_stack), "main");

    gboolean is_trash = files_window_is_virtual_trash(self);
    gboolean is_recent = files_window_is_virtual_recent(self);
    gboolean is_archive = files_window_is_read_only_archive(self);
    gboolean is_network = files_window_is_virtual_network(self);

    if (item) {
        g_autoptr(GPtrArray) sel_items = files_window_get_selected_items(self);
        gboolean multi = (sel_items && sel_items->len > 1);
        gboolean is_dir = kajo_file_item_is_dir(item);
        gboolean is_mountable = kajo_file_item_is_mountable(item);
        gboolean is_virtual_remote = is_network || is_mountable;
        const char *ctype = kajo_file_item_get_content_type(item);
        const char *name = kajo_file_item_get_name(item);
        g_autofree char *sz_str = kajo_file_item_format_subtitle(item);

        if (multi) {
            g_autofree char *multi_title = g_strdup_printf("%u ITEMS SELECTED", sel_items->len);
            gtk_image_set_from_icon_name(GTK_IMAGE(self->ctx_hdr_icon), "edit-select-all-symbolic");
            gtk_label_set_text(GTK_LABEL(self->ctx_hdr_title_lbl), multi_title);
            gtk_label_set_text(GTK_LABEL(self->ctx_hdr_badge_lbl), "BATCH");
        } else {
            files_window_set_image_for_item(GTK_IMAGE(self->ctx_hdr_icon), item);
            gtk_label_set_text(GTK_LABEL(self->ctx_hdr_title_lbl), kajo_file_item_get_display_name(item));
            gtk_label_set_text(GTK_LABEL(self->ctx_hdr_badge_lbl), sz_str);
        }

        gtk_widget_set_visible(self->ctx_item_box, TRUE);
        gtk_widget_set_visible(self->ctx_bg_box, FALSE);

        gtk_widget_set_visible(self->ctx_btn_open, !multi);
        gtk_widget_set_visible(self->ctx_btn_open_with, !multi && !is_dir && !is_archive && !is_trash && !is_virtual_remote);
        gtk_widget_set_visible(self->ctx_btn_quicklook, !multi && !is_virtual_remote);
        gtk_widget_set_visible(self->ctx_btn_extract, !multi && !is_dir && !is_archive && !is_trash && !is_recent && !is_virtual_remote && kajo_files_is_archive(ctype, name));
        gtk_widget_set_visible(self->ctx_btn_compress, !is_trash && !is_archive && !is_recent && !is_virtual_remote);
        gtk_widget_set_visible(self->ctx_btn_item_terminal, !multi && is_dir && !is_archive && !is_trash && !is_recent && !is_virtual_remote);
        gtk_widget_set_visible(self->ctx_btn_item_newwin, !multi && (is_dir || is_mountable));
        gboolean can_pin = (!multi && is_dir && !is_archive && !is_trash && !is_recent && !is_virtual_remote);
        gtk_widget_set_visible(self->ctx_btn_pin, can_pin);
        if (can_pin) {
            gboolean pinned = kajo_files_pinned_contains_uri(kajo_file_item_get_uri(item));
            set_ctx_action_button_label(self->ctx_btn_pin, pinned ? "Unpin from Sidebar" : "Pin to Sidebar");
        }
        gtk_widget_set_visible(self->ctx_btn_restore_trash, is_trash);
        gtk_widget_set_sensitive(self->ctx_btn_cut, !is_archive && !is_trash && !is_recent && !is_virtual_remote);
        gtk_widget_set_visible(self->ctx_btn_rename, !multi && !is_archive && !is_trash && !is_recent && !is_virtual_remote);
        gtk_widget_set_visible(self->ctx_btn_move_trash, !is_trash && !is_archive && !is_recent && !is_virtual_remote);
        gtk_widget_set_visible(self->ctx_btn_delete_perm, !is_archive && !is_recent && !is_virtual_remote);
    } else {
        g_autofree char *base = NULL;
        if (is_archive && self->current_dir) {
            g_autofree char *cur_uri = g_file_get_uri(self->current_dir);
            g_autofree char *arch_path = NULL;
            g_autofree char *inner_path = NULL;
            if (kajo_files_parse_archive_uri(cur_uri, &arch_path, &inner_path)) {
                if (inner_path && inner_path[0] != '\0')
                    base = g_path_get_basename(inner_path);
                else if (arch_path)
                    base = g_path_get_basename(arch_path);
            }
        } else if (is_network) {
            base = g_strdup("NETWORK");
        } else if (is_recent) {
            base = g_strdup("RECENT FILES");
        } else if (is_trash) {
            base = g_strdup("TRASH");
        } else if (self->current_dir) {
            base = g_file_get_basename(self->current_dir);
        }

        const char *bg_icon = "folder";
        const char *bg_badge = "DIR";
        if (is_archive)      { bg_icon = "package-x-generic"; bg_badge = "ARCHIVE"; }
        else if (is_network) { bg_icon = "network-workgroup-symbolic"; bg_badge = "LAN"; }
        else if (is_recent)  { bg_icon = "document-open-recent-symbolic"; bg_badge = "RECENT"; }
        else if (is_trash)   { bg_icon = "user-trash"; bg_badge = "TRASH"; }

        gtk_image_set_from_icon_name(GTK_IMAGE(self->ctx_hdr_icon), bg_icon);
        gtk_label_set_text(GTK_LABEL(self->ctx_hdr_title_lbl), base ? base : "CURRENT FOLDER");
        gtk_label_set_text(GTK_LABEL(self->ctx_hdr_badge_lbl), bg_badge);

        gtk_widget_set_visible(self->ctx_item_box, FALSE);
        gtk_widget_set_visible(self->ctx_bg_box, TRUE);
        gboolean read_only = is_archive || is_trash || is_network || is_recent;
        gtk_widget_set_sensitive(self->ctx_btn_bg_mkdir, !read_only);
        gtk_widget_set_sensitive(self->ctx_btn_bg_new_file, !read_only);
        gtk_widget_set_sensitive(self->ctx_btn_bg_paste, !read_only && kajo_files_clipboard_has_files());
        gboolean can_pin_cur = (!read_only && self->current_dir != NULL);
        gtk_widget_set_visible(self->ctx_btn_bg_pin, can_pin_cur);
        if (can_pin_cur) {
            g_autofree char *cur_uri = g_file_get_uri(self->current_dir);
            gboolean pinned = kajo_files_pinned_contains_uri(cur_uri);
            set_ctx_action_button_label(self->ctx_btn_bg_pin,
                pinned ? "Unpin Folder from Sidebar" : "Pin Folder to Sidebar");
        }
    }

    GtkWidget *pop_parent = gtk_widget_get_parent(self->context_popover);
    double px = (double)x;
    double py = (double)y;
    graphene_point_t pt = { 0, 0 };
    if (pop_parent &&
        gtk_widget_compute_point(GTK_WIDGET(self->view_stack), pop_parent,
                                 &GRAPHENE_POINT_INIT((float)x, (float)y), &pt)) {
        px = pt.x;
        py = pt.y;
    }
    GdkRectangle rect = { MAX(1, (int)px), MAX(1, (int)py), 1, 1 };
    gtk_popover_set_pointing_to(GTK_POPOVER(self->context_popover), &rect);
    gtk_popover_popup(GTK_POPOVER(self->context_popover));
}

void
files_window_open_context_menu_for_selection(KajoFilesWindow *self)
{
    if (!self) return;

    int x = gtk_widget_get_width(GTK_WIDGET(self->view_stack)) / 3;
    int y = gtk_widget_get_height(GTK_WIDGET(self->view_stack)) / 3;

    open_context_menu_at(self, self->selected_item, x, y);
}

void
on_view_stack_right_click(GtkGestureClick *gesture G_GNUC_UNUSED,
                          int n_press,
                          double x,
                          double y,
                          gpointer user_data)
{
    KajoFilesWindow *self = user_data;
    if (n_press != 1) return;

    GtkWidget *picked = gtk_widget_pick(GTK_WIDGET(self->view_stack), x, y, GTK_PICK_DEFAULT);
    KajoFileItem *hit_item = NULL;

    if (picked) {
        /* Ignore right-clicks on the Details List column header buttons */
        if (picked == self->col_btn_name || picked == self->col_btn_size ||
            picked == self->col_btn_type || picked == self->col_btn_modified ||
            gtk_widget_get_ancestor(picked, GTK_TYPE_BUTTON) != NULL) {
            return;
        }

        for (GtkWidget *w = picked; w && w != GTK_WIDGET(self->view_stack); w = gtk_widget_get_parent(w)) {
            KajoFileItem *cand = g_object_get_data(G_OBJECT(w), "file-item");
            if (cand) {
                hit_item = cand;
                break;
            }
        }

        if (hit_item && self->visible_items) {
            for (guint i = 0; i < self->visible_items->len; i++) {
                if (g_ptr_array_index(self->visible_items, i) == hit_item) {
                    if (self->selection_model &&
                        gtk_selection_model_is_selected(GTK_SELECTION_MODEL(self->selection_model), i)) {
                        g_set_object(&self->selected_item, hit_item);
                    } else {
                        files_window_set_selected_item_by_index(self, (int)i);
                    }
                    break;
                }
            }
        }
    }

    open_context_menu_at(self, hit_item, (int)x, (int)y);
}
