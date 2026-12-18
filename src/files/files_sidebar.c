#include "files_sidebar.h"
#include "files_model.h"
#include "files_network.h"
#include "files_dnd.h"
#include "../config.h"
#include "../common/kajo_widget_detach.h"
#include <string.h>

struct _KajoFilesSidebar {
    GtkListBox *list_box;
    GtkWidget *auth_revealer;
    GtkWidget *auth_title_lbl;
    GtkWidget *auth_fields_box;
    GtkWidget *auth_inputs_box;
    GtkWidget *auth_user_entry;
    GtkWidget *auth_domain_entry;
    GtkWidget *auth_pass_entry;
    gboolean is_narrow;

    GVolumeMonitor *vol_monitor;
    GCancellable *alive; /* cancelled in _free(); async callbacks check it before touching self */
    GCancellable *trash_cancel;
    guint64 trash_gen;
    guint cached_trash_count;
    GtkWidget *trash_label;
    GMountOperation *active_mount_op;
    GAskPasswordFlags active_mount_flags;
    GFile *pending_nav_file;

    KajoSidebarNavigateFunc nav_cb;
    KajoSidebarConnectServerFunc connect_cb;
    KajoSidebarStatusFunc status_cb;
    gpointer user_data;

    KajoSidebarDropFunc drop_cb;
    gpointer drop_user_data;

    char *current_uri;
    gboolean suppress_select;
    guint cfg_sub_id;
    GPtrArray *cached_pinned_uris;
};

static void
emit_status(KajoFilesSidebar *self, const char *msg, gboolean is_err)
{
    if (self && self->status_cb && msg)
        self->status_cb(msg, is_err, self->user_data);
}

/* ─── Lifetime token ───
 * The sidebar is a plain struct that is freed with its window, while GIO mount
 * operations complete later. Callbacks therefore receive a SidebarCtx holding a
 * ref on the sidebar's `alive` cancellable instead of a raw sidebar pointer. */

typedef struct {
    KajoFilesSidebar *self;
    GCancellable *alive;
} SidebarCtx;

static SidebarCtx *
sidebar_ctx_new(KajoFilesSidebar *self)
{
    SidebarCtx *ctx = g_new0(SidebarCtx, 1);
    ctx->self = self;
    ctx->alive = g_object_ref(self->alive);
    return ctx;
}

/* Returns the sidebar, or NULL if it has been freed since the op started. */
static KajoFilesSidebar *
sidebar_ctx_get(SidebarCtx *ctx)
{
    return g_cancellable_is_cancelled(ctx->alive) ? NULL : ctx->self;
}

static void
sidebar_ctx_free(gpointer data, GClosure *closure G_GNUC_UNUSED)
{
    SidebarCtx *ctx = data;
    g_object_unref(ctx->alive);
    g_free(ctx);
}

/* ─── Inline GVFS / LUKS Authentication Banner ─── */

static void
on_auth_submit_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesSidebar *self = user_data;
    g_autoptr(GMountOperation) op = g_steal_pointer(&self->active_mount_op);
    if (!op) {
        gtk_revealer_set_reveal_child(GTK_REVEALER(self->auth_revealer), FALSE);
        return;
    }

    const char *user = gtk_editable_get_text(GTK_EDITABLE(self->auth_user_entry));
    const char *domain = gtk_editable_get_text(GTK_EDITABLE(self->auth_domain_entry));
    const char *pass = gtk_editable_get_text(GTK_EDITABLE(self->auth_pass_entry));

    gboolean empty_user = (!gtk_widget_get_visible(self->auth_user_entry) || !user || user[0] == '\0');
    gboolean empty_pass = (!pass || pass[0] == '\0');

    if ((self->active_mount_flags & G_ASK_PASSWORD_ANONYMOUS_SUPPORTED) != 0 &&
        empty_user && empty_pass) {
        g_mount_operation_set_anonymous(op, TRUE);
    } else {
        g_mount_operation_set_anonymous(op, FALSE);
        if (gtk_widget_get_visible(self->auth_user_entry) && user && user[0] != '\0')
            g_mount_operation_set_username(op, user);
        if (gtk_widget_get_visible(self->auth_domain_entry) && domain && domain[0] != '\0')
            g_mount_operation_set_domain(op, domain);
        if (pass)
            g_mount_operation_set_password(op, pass);
    }

    gtk_editable_set_text(GTK_EDITABLE(self->auth_pass_entry), "");
    gtk_password_entry_set_show_peek_icon(GTK_PASSWORD_ENTRY(self->auth_pass_entry), FALSE);
    gtk_password_entry_set_show_peek_icon(GTK_PASSWORD_ENTRY(self->auth_pass_entry), TRUE);
    gtk_revealer_set_reveal_child(GTK_REVEALER(self->auth_revealer), FALSE);

    g_mount_operation_reply(op, G_MOUNT_OPERATION_HANDLED);
}

static void
on_auth_cancel_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    KajoFilesSidebar *self = user_data;
    gtk_editable_set_text(GTK_EDITABLE(self->auth_pass_entry), "");
    gtk_password_entry_set_show_peek_icon(GTK_PASSWORD_ENTRY(self->auth_pass_entry), FALSE);
    gtk_password_entry_set_show_peek_icon(GTK_PASSWORD_ENTRY(self->auth_pass_entry), TRUE);
    gtk_revealer_set_reveal_child(GTK_REVEALER(self->auth_revealer), FALSE);

    g_autoptr(GMountOperation) op = g_steal_pointer(&self->active_mount_op);
    if (op)
        g_mount_operation_reply(op, G_MOUNT_OPERATION_ABORTED);
}

static void
build_auth_banner_ui(KajoFilesSidebar *self)
{
    if (!self->auth_revealer) return;

    GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_add_css_class(card, "files-auth-bar");
    gtk_widget_add_css_class(card, "files-context-banner");

    self->auth_title_lbl = gtk_label_new("🔒 AUTHENTICATION REQUIRED");
    gtk_widget_add_css_class(self->auth_title_lbl, "heading");
    gtk_widget_set_halign(self->auth_title_lbl, GTK_ALIGN_START);
    gtk_label_set_xalign(GTK_LABEL(self->auth_title_lbl), 0.0f);
    gtk_widget_set_hexpand(self->auth_title_lbl, TRUE);
    gtk_label_set_wrap(GTK_LABEL(self->auth_title_lbl), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(self->auth_title_lbl), PANGO_WRAP_WORD_CHAR);
    gtk_box_append(GTK_BOX(card), self->auth_title_lbl);

    self->auth_fields_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    self->auth_inputs_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_hexpand(self->auth_inputs_box, TRUE);

    self->auth_user_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(self->auth_user_entry), "Username");
    gtk_editable_set_width_chars(GTK_EDITABLE(self->auth_user_entry), 8);
    gtk_widget_set_hexpand(self->auth_user_entry, TRUE);

    self->auth_domain_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(self->auth_domain_entry), "Domain (WORKGROUP)");
    gtk_editable_set_width_chars(GTK_EDITABLE(self->auth_domain_entry), 8);
    gtk_widget_set_hexpand(self->auth_domain_entry, TRUE);

    self->auth_pass_entry = gtk_password_entry_new();
    gtk_password_entry_set_show_peek_icon(GTK_PASSWORD_ENTRY(self->auth_pass_entry), TRUE);
    gtk_editable_set_width_chars(GTK_EDITABLE(self->auth_pass_entry), 8);
    gtk_widget_set_hexpand(self->auth_pass_entry, TRUE);
    g_signal_connect(self->auth_pass_entry, "activate", G_CALLBACK(on_auth_submit_clicked), self);

    gtk_box_append(GTK_BOX(self->auth_inputs_box), self->auth_user_entry);
    gtk_box_append(GTK_BOX(self->auth_inputs_box), self->auth_domain_entry);
    gtk_box_append(GTK_BOX(self->auth_inputs_box), self->auth_pass_entry);

    GtkWidget *actions_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_halign(actions_box, GTK_ALIGN_END);
    gtk_widget_set_valign(actions_box, GTK_ALIGN_CENTER);

    GtkWidget *btn_mount = gtk_button_new_with_label("MOUNT / UNLOCK");
    gtk_widget_add_css_class(btn_mount, "action-btn-primary");
    g_signal_connect(btn_mount, "clicked", G_CALLBACK(on_auth_submit_clicked), self);

    GtkWidget *btn_cancel = gtk_button_new_with_label("CANCEL");
    gtk_widget_add_css_class(btn_cancel, "flat");
    g_signal_connect(btn_cancel, "clicked", G_CALLBACK(on_auth_cancel_clicked), self);

    gtk_box_append(GTK_BOX(actions_box), btn_mount);
    gtk_box_append(GTK_BOX(actions_box), btn_cancel);

    gtk_box_append(GTK_BOX(self->auth_fields_box), self->auth_inputs_box);
    gtk_box_append(GTK_BOX(self->auth_fields_box), actions_box);

    gtk_box_append(GTK_BOX(card), self->auth_fields_box);
    gtk_revealer_set_child(GTK_REVEALER(self->auth_revealer), card);
}

void
kajo_files_sidebar_set_narrow(KajoFilesSidebar *self, gboolean narrow)
{
    if (!self || self->is_narrow == narrow)
        return;
    self->is_narrow = narrow;
    GtkOrientation orient = narrow ? GTK_ORIENTATION_VERTICAL : GTK_ORIENTATION_HORIZONTAL;
    if (self->auth_fields_box)
        gtk_orientable_set_orientation(GTK_ORIENTABLE(self->auth_fields_box), orient);
    if (self->auth_inputs_box)
        gtk_orientable_set_orientation(GTK_ORIENTABLE(self->auth_inputs_box), orient);
}

static void
on_mount_op_ask_password(GMountOperation *op,
                         gchar *message,
                         gchar *default_user,
                         gchar *default_domain,
                         GAskPasswordFlags flags,
                         gpointer user_data)
{
    KajoFilesSidebar *self = sidebar_ctx_get(user_data);
    if (!self) {
        g_mount_operation_reply(op, G_MOUNT_OPERATION_ABORTED);
        return;
    }
    g_set_object(&self->active_mount_op, op);
    self->active_mount_flags = flags;

    g_autofree char *title = g_strdup_printf("🔒 %s", message ? message : "AUTHENTICATION / PASSPHRASE REQUIRED");
    gtk_label_set_text(GTK_LABEL(self->auth_title_lbl), title);

    gboolean need_user = (flags & G_ASK_PASSWORD_NEED_USERNAME) != 0;
    gboolean need_domain = (flags & G_ASK_PASSWORD_NEED_DOMAIN) != 0;

    gtk_widget_set_visible(self->auth_user_entry, need_user);
    gtk_widget_set_visible(self->auth_domain_entry, need_domain);

    if (need_user && default_user)
        gtk_editable_set_text(GTK_EDITABLE(self->auth_user_entry), default_user);
    if (need_domain && default_domain)
        gtk_editable_set_text(GTK_EDITABLE(self->auth_domain_entry), default_domain);

    gtk_password_entry_set_extra_menu(GTK_PASSWORD_ENTRY(self->auth_pass_entry), NULL);
    gtk_editable_set_text(GTK_EDITABLE(self->auth_pass_entry), "");
    g_object_set(self->auth_pass_entry,
                 "placeholder-text",
                 (flags & G_ASK_PASSWORD_ANONYMOUS_SUPPORTED)
                     ? "Password (leave empty for guest)"
                     : "Password / Passphrase",
                 NULL);
    gtk_revealer_set_reveal_child(GTK_REVEALER(self->auth_revealer), TRUE);
    gtk_widget_grab_focus(self->auth_pass_entry);
}

static GMountOperation *
create_kajo_mount_operation(KajoFilesSidebar *self)
{
    GMountOperation *op = g_mount_operation_new();
    g_signal_connect_data(op, "ask-password", G_CALLBACK(on_mount_op_ask_password),
                          sidebar_ctx_new(self), sidebar_ctx_free, 0);
    return op;
}

/* ─── Mount / Eject / Unmount Callbacks ─── */

static void
on_volume_mount_ready(GObject *source, GAsyncResult *res, gpointer user_data)
{
    SidebarCtx *ctx = user_data;
    GVolume *vol = G_VOLUME(source);
    GError *error = NULL;
    gboolean ok = g_volume_mount_finish(vol, res, &error);
    KajoFilesSidebar *self = sidebar_ctx_get(ctx);
    sidebar_ctx_free(ctx, NULL);
    if (!self) {
        g_clear_error(&error);
        return;
    }

    if (!ok) {
        if (!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_FAILED_HANDLED))
            emit_status(self, error ? error->message : "Mount failed", TRUE);
        g_clear_error(&error);
        return;
    }

    g_autoptr(GMount) mount = g_volume_get_mount(vol);
    if (mount) {
        g_autoptr(GFile) root = g_mount_get_root(mount);
        if (root && self->nav_cb) {
            g_autofree char *uri = g_file_get_uri(root);
            self->nav_cb(uri, self->user_data);
        }
    }
    kajo_files_sidebar_refresh(self);
}

static void
on_enclosing_mount_ready(GObject *source, GAsyncResult *res, gpointer user_data)
{
    SidebarCtx *ctx = user_data;
    GFile *file = G_FILE(source);
    GError *error = NULL;
    gboolean ok = g_file_mount_enclosing_volume_finish(file, res, &error);
    KajoFilesSidebar *self = sidebar_ctx_get(ctx);
    sidebar_ctx_free(ctx, NULL);
    if (!self) {
        g_clear_error(&error);
        return;
    }

    if (!ok) {
        if (!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_ALREADY_MOUNTED) &&
            !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_FAILED_HANDLED)) {
            emit_status(self, error ? error->message : "Failed to connect to remote share", TRUE);
            g_clear_error(&error);
            return;
        }
        g_clear_error(&error);
    }

    g_autofree char *uri = g_file_get_uri(file);
    if (uri && kajo_files_network_is_remote_uri(uri))
        kajo_files_network_record_server(uri, NULL);
    kajo_files_sidebar_refresh(self);
    if (uri && self->nav_cb)
        self->nav_cb(uri, self->user_data);
}

void
kajo_files_sidebar_mount_uri(KajoFilesSidebar *self, GFile *target_file)
{
    g_return_if_fail(self != NULL && G_IS_FILE(target_file));

    g_autoptr(GMountOperation) op = create_kajo_mount_operation(self);
    g_file_mount_enclosing_volume(
        target_file,
        G_MOUNT_MOUNT_NONE,
        op,
        self->alive,
        on_enclosing_mount_ready,
        sidebar_ctx_new(self)
    );
}

static void
on_mount_eject_ready(GObject *source, GAsyncResult *res, gpointer user_data)
{
    SidebarCtx *ctx = user_data;
    GError *error = NULL;
    gboolean ok = g_mount_eject_with_operation_finish(G_MOUNT(source), res, &error);
    KajoFilesSidebar *self = sidebar_ctx_get(ctx);
    sidebar_ctx_free(ctx, NULL);
    if (!self) {
        g_clear_error(&error);
        return;
    }
    if (!ok) {
        emit_status(self, error ? error->message : "Failed to eject device", TRUE);
        g_clear_error(&error);
    } else {
        emit_status(self, "Safely ejected device", FALSE);
    }
    kajo_files_sidebar_refresh(self);
}

static void
on_mount_unmount_ready(GObject *source, GAsyncResult *res, gpointer user_data)
{
    SidebarCtx *ctx = user_data;
    GError *error = NULL;
    gboolean ok = g_mount_unmount_with_operation_finish(G_MOUNT(source), res, &error);
    KajoFilesSidebar *self = sidebar_ctx_get(ctx);
    sidebar_ctx_free(ctx, NULL);
    if (!self) {
        g_clear_error(&error);
        return;
    }
    if (!ok) {
        emit_status(self, error ? error->message : "Failed to unmount volume", TRUE);
        g_clear_error(&error);
    } else {
        emit_status(self, "Unmounted volume", FALSE);
    }
    kajo_files_sidebar_refresh(self);
}

static void
on_eject_btn_clicked(GtkButton *btn, gpointer user_data)
{
    KajoFilesSidebar *self = user_data;
    GMount *mount = g_object_get_data(G_OBJECT(btn), "gmount");
    if (!G_IS_MOUNT(mount)) return;

    g_autoptr(GMountOperation) op = create_kajo_mount_operation(self);
    if (g_mount_can_eject(mount)) {
        g_mount_eject_with_operation(mount, G_MOUNT_UNMOUNT_NONE, op, self->alive, on_mount_eject_ready, sidebar_ctx_new(self));
    } else {
        g_mount_unmount_with_operation(mount, G_MOUNT_UNMOUNT_NONE, op, self->alive, on_mount_unmount_ready, sidebar_ctx_new(self));
    }
}

/* ─── Pinned Folders Persistence (files.toml [pinned] folders) ─── */

static char *
normalize_pinned_uri(const char *uri)
{
    if (!uri || uri[0] == '\0')
        return NULL;
    g_autoptr(GFile) f = strstr(uri, "://")
        ? g_file_new_for_uri(uri)
        : g_file_new_for_path(uri);
    return f ? g_file_get_uri(f) : NULL;
}

static gboolean
uri_array_equal(const GPtrArray *a, const GPtrArray *b)
{
    guint na = a ? a->len : 0;
    guint nb = b ? b->len : 0;
    if (na != nb)
        return FALSE;
    for (guint i = 0; i < na; i++) {
        const char *sa = g_ptr_array_index(a, i);
        const char *sb = g_ptr_array_index(b, i);
        if (g_strcmp0(sa, sb) != 0)
            return FALSE;
    }
    return TRUE;
}

gboolean
kajo_files_pinned_contains_uri(const char *uri)
{
    g_autofree char *norm = normalize_pinned_uri(uri);
    if (!norm)
        return FALSE;

    g_autoptr(KajoFilesCfgRef) cfg = kajo_config_store_acquire_files(NULL);
    if (!cfg || !cfg->pinned_folders)
        return FALSE;

    for (guint i = 0; i < cfg->pinned_folders->len; i++) {
        const char *entry = g_ptr_array_index(cfg->pinned_folders, i);
        g_autofree char *entry_norm = normalize_pinned_uri(entry);
        if (entry_norm && g_strcmp0(entry_norm, norm) == 0)
            return TRUE;
    }
    return FALSE;
}

typedef struct {
    const char *norm_uri;
    gboolean    changed;
} PinnedMutateCtx;

static void
mutate_pin_add(KajoFilesCfg *draft, gpointer user_data)
{
    PinnedMutateCtx *m = user_data;
    if (!draft->pinned_folders)
        draft->pinned_folders = g_ptr_array_new_with_free_func(g_free);

    for (guint i = 0; i < draft->pinned_folders->len; i++) {
        const char *entry = g_ptr_array_index(draft->pinned_folders, i);
        g_autofree char *entry_norm = normalize_pinned_uri(entry);
        if (entry_norm && g_strcmp0(entry_norm, m->norm_uri) == 0)
            return;
    }
    g_ptr_array_add(draft->pinned_folders, g_strdup(m->norm_uri));
    m->changed = TRUE;
}

static void
mutate_pin_remove(KajoFilesCfg *draft, gpointer user_data)
{
    PinnedMutateCtx *m = user_data;
    if (!draft->pinned_folders)
        return;

    for (guint i = 0; i < draft->pinned_folders->len; i++) {
        const char *entry = g_ptr_array_index(draft->pinned_folders, i);
        g_autofree char *entry_norm = normalize_pinned_uri(entry);
        if (entry_norm && g_strcmp0(entry_norm, m->norm_uri) == 0) {
            g_ptr_array_remove_index(draft->pinned_folders, i);
            m->changed = TRUE;
            return;
        }
    }
}

gboolean
kajo_files_pinned_add_uri(const char *uri)
{
    g_autofree char *norm = normalize_pinned_uri(uri);
    if (!norm)
        return FALSE;
    PinnedMutateCtx m = { .norm_uri = norm, .changed = FALSE };
    if (!kajo_config_store_update_files(NULL, mutate_pin_add, &m, NULL))
        return FALSE;
    return m.changed;
}

gboolean
kajo_files_pinned_remove_uri(const char *uri)
{
    g_autofree char *norm = normalize_pinned_uri(uri);
    if (!norm)
        return FALSE;
    PinnedMutateCtx m = { .norm_uri = norm, .changed = FALSE };
    if (!kajo_config_store_update_files(NULL, mutate_pin_remove, &m, NULL))
        return FALSE;
    return m.changed;
}

static void
on_unpin_btn_clicked(GtkButton *btn, gpointer user_data)
{
    KajoFilesSidebar *self = user_data;
    const char *uri = g_object_get_data(G_OBJECT(btn), "pinned-uri");
    const char *label = g_object_get_data(G_OBJECT(btn), "pinned-label");
    if (!uri) return;

    g_autofree char *uri_copy = g_strdup(uri);
    g_autofree char *lbl_copy = g_strdup(label ? label : uri);
    if (kajo_files_pinned_remove_uri(uri_copy)) {
        g_autofree char *msg = g_strdup_printf("Unpinned folder: %s", lbl_copy);
        emit_status(self, msg, FALSE);
        kajo_files_sidebar_refresh(self);
    }
}

static void
append_pinned_row(KajoFilesSidebar *self, const char *uri)
{
    g_autofree char *norm_uri = normalize_pinned_uri(uri);
    if (!norm_uri || norm_uri[0] == '\0')
        return;

    g_autoptr(GFile) f = g_file_new_for_uri(norm_uri);
    g_autofree char *base = f ? g_file_get_basename(f) : NULL;
    g_autofree char *local_path = f ? g_file_get_path(f) : NULL;
    const char *title = (base && base[0] != '\0') ? base : norm_uri;
    if (g_strcmp0(title, "/") == 0)
        title = "Root (/)";
    const char *icon_name = (f && !g_file_is_native(f))
        ? "folder-remote-symbolic"
        : "folder-symbolic";

    GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_valign(hbox, GTK_ALIGN_CENTER);
    gtk_widget_set_tooltip_text(hbox, local_path ? local_path : norm_uri);

    GtkWidget *icon = gtk_image_new_from_icon_name(icon_name);
    gtk_image_set_pixel_size(GTK_IMAGE(icon), 18);
    gtk_widget_set_valign(icon, GTK_ALIGN_CENTER);

    GtkWidget *lbl = gtk_label_new(title);
    gtk_widget_add_css_class(lbl, "sidebar-label");
    gtk_widget_set_hexpand(lbl, TRUE);
    gtk_widget_set_halign(lbl, GTK_ALIGN_START);
    gtk_widget_set_valign(lbl, GTK_ALIGN_CENTER);
    gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);

    GtkWidget *unpin_btn = gtk_button_new_with_label("✕");
    gtk_widget_add_css_class(unpin_btn, "flat");
    gtk_widget_add_css_class(unpin_btn, "files-eject-btn");
    gtk_widget_set_valign(unpin_btn, GTK_ALIGN_CENTER);
    gtk_widget_set_tooltip_text(unpin_btn, "Unpin Folder");
    g_object_set_data_full(G_OBJECT(unpin_btn), "pinned-uri", g_strdup(norm_uri), g_free);
    g_object_set_data_full(G_OBJECT(unpin_btn), "pinned-label", g_strdup(title), g_free);
    g_signal_connect(unpin_btn, "clicked", G_CALLBACK(on_unpin_btn_clicked), self);

    gtk_box_append(GTK_BOX(hbox), icon);
    gtk_box_append(GTK_BOX(hbox), lbl);
    gtk_box_append(GTK_BOX(hbox), unpin_btn);

    g_object_set_data_full(G_OBJECT(hbox), "target-uri", g_strdup(norm_uri), g_free);

    GtkWidget *row = gtk_list_box_row_new();
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), hbox);
    if (self->drop_cb)
        kajo_files_dnd_attach_uri_drop_target(row, norm_uri, self->drop_cb, self->drop_user_data);
    gtk_list_box_append(self->list_box, row);
}

/* ─── Sidebar Row Builders (Matching kajo-settings) ─── */

static void
append_category_header(GtkListBox *box, const char *title)
{
    GtkWidget *lbl = gtk_label_new(title);
    gtk_widget_add_css_class(lbl, "sidebar-category-header");
    gtk_widget_set_halign(lbl, GTK_ALIGN_START);
    gtk_widget_set_margin_start(lbl, 12);
    gtk_widget_set_margin_top(lbl, 12);
    gtk_widget_set_margin_bottom(lbl, 4);

    GtkWidget *row = gtk_list_box_row_new();
    gtk_widget_add_css_class(row, "sidebar-header-row");
    gtk_list_box_row_set_selectable(GTK_LIST_BOX_ROW(row), FALSE);
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), FALSE);
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), lbl);
    gtk_list_box_append(box, row);
}

static GtkWidget *
append_place_row(KajoFilesSidebar *self,
                 const char *icon_name,
                 const char *title,
                 const char *subtitle,
                 const char *uri,
                 const char *action_tag)
{
    GtkListBox *box = self->list_box;
    GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_valign(hbox, GTK_ALIGN_CENTER);

    GtkWidget *icon = gtk_image_new_from_icon_name(icon_name);
    gtk_image_set_pixel_size(GTK_IMAGE(icon), 18);
    gtk_widget_set_valign(icon, GTK_ALIGN_CENTER);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
    gtk_widget_set_hexpand(vbox, TRUE);
    gtk_widget_set_valign(vbox, GTK_ALIGN_CENTER);

    GtkWidget *lbl = gtk_label_new(title);
    gtk_widget_add_css_class(lbl, "sidebar-label");
    gtk_widget_set_halign(lbl, GTK_ALIGN_START);
    gtk_widget_set_valign(lbl, GTK_ALIGN_CENTER);
    gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);
    gtk_box_append(GTK_BOX(vbox), lbl);

    if (subtitle && subtitle[0] != '\0') {
        GtkWidget *sub = gtk_label_new(subtitle);
        gtk_widget_add_css_class(sub, "shell-popover-subtitle");
        gtk_widget_set_halign(sub, GTK_ALIGN_START);
        gtk_widget_set_valign(sub, GTK_ALIGN_CENTER);
        gtk_label_set_ellipsize(GTK_LABEL(sub), PANGO_ELLIPSIZE_END);
        gtk_box_append(GTK_BOX(vbox), sub);
    }

    GtkWidget *chevron = gtk_label_new("›");
    gtk_widget_add_css_class(chevron, "sidebar-chevron");
    gtk_widget_set_valign(chevron, GTK_ALIGN_CENTER);

    gtk_box_append(GTK_BOX(hbox), icon);
    gtk_box_append(GTK_BOX(hbox), vbox);
    gtk_box_append(GTK_BOX(hbox), chevron);

    if (uri)
        g_object_set_data_full(G_OBJECT(hbox), "target-uri", g_strdup(uri), g_free);
    if (action_tag)
        g_object_set_data_full(G_OBJECT(hbox), "action-tag", g_strdup(action_tag), g_free);

    GtkWidget *row = gtk_list_box_row_new();
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), hbox);
    if (uri && self->drop_cb)
        kajo_files_dnd_attach_uri_drop_target(row, uri, self->drop_cb, self->drop_user_data);
    gtk_list_box_append(box, row);
    return lbl;
}

static void
append_drive_row(KajoFilesSidebar *self,
                 const char *icon_name,
                 const char *title,
                 GFile *mount_root,
                 GMount *mount,
                 GVolume *unmounted_vol)
{
    GtkWidget *vbox_outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_valign(vbox_outer, GTK_ALIGN_CENTER);

    GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_valign(hbox, GTK_ALIGN_CENTER);

    GtkWidget *icon = gtk_image_new_from_icon_name(icon_name);
    gtk_image_set_pixel_size(GTK_IMAGE(icon), 18);
    gtk_widget_set_valign(icon, GTK_ALIGN_CENTER);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_hexpand(vbox, TRUE);
    gtk_widget_set_valign(vbox, GTK_ALIGN_CENTER);

    GtkWidget *lbl = gtk_label_new(title);
    gtk_widget_add_css_class(lbl, "sidebar-label");
    gtk_widget_set_halign(lbl, GTK_ALIGN_START);
    gtk_widget_set_valign(lbl, GTK_ALIGN_CENTER);
    gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);
    gtk_box_append(GTK_BOX(vbox), lbl);

    gtk_box_append(GTK_BOX(hbox), icon);
    gtk_box_append(GTK_BOX(hbox), vbox);

    if (mount && (g_mount_can_unmount(mount) || g_mount_can_eject(mount))) {
        GtkWidget *eject_btn = gtk_button_new_with_label("⏏");
        gtk_widget_add_css_class(eject_btn, "flat");
        gtk_widget_add_css_class(eject_btn, "files-eject-btn");
        gtk_widget_set_valign(eject_btn, GTK_ALIGN_CENTER);
        gtk_widget_set_tooltip_text(eject_btn, "Unmount / Safely Eject");
        g_object_set_data_full(G_OBJECT(eject_btn), "gmount", g_object_ref(mount), g_object_unref);
        g_signal_connect(eject_btn, "clicked", G_CALLBACK(on_eject_btn_clicked), self);
        gtk_box_append(GTK_BOX(hbox), eject_btn);
    }

    gtk_box_append(GTK_BOX(vbox_outer), hbox);

    if (mount_root) {
        g_autofree char *uri = g_file_get_uri(mount_root);
        g_object_set_data_full(G_OBJECT(vbox_outer), "target-uri", g_strdup(uri), g_free);

        /* Avoid synchronous network RPCs on the GTK main loop for remote mounts */
        g_autoptr(GFileInfo) fs_info = g_file_is_native(mount_root)
            ? g_file_query_filesystem_info(
                mount_root,
                G_FILE_ATTRIBUTE_FILESYSTEM_SIZE "," G_FILE_ATTRIBUTE_FILESYSTEM_FREE,
                NULL,
                NULL
            )
            : NULL;
        if (fs_info && g_file_info_has_attribute(fs_info, G_FILE_ATTRIBUTE_FILESYSTEM_SIZE)) {
            guint64 total = g_file_info_get_attribute_uint64(fs_info, G_FILE_ATTRIBUTE_FILESYSTEM_SIZE);
            guint64 free_b = g_file_info_get_attribute_uint64(fs_info, G_FILE_ATTRIBUTE_FILESYSTEM_FREE);
            if (total > 0) {
                double used_frac = (double)(total - free_b) / (double)total;
                used_frac = CLAMP(used_frac, 0.0, 1.0);

                GtkWidget *bar = gtk_level_bar_new_for_interval(0.0, 1.0);
                gtk_level_bar_set_value(GTK_LEVEL_BAR(bar), used_frac);
                gtk_widget_add_css_class(bar, "files-drive-bar");
                if (used_frac >= 0.90)
                    gtk_widget_add_css_class(bar, "critical");
                gtk_box_append(GTK_BOX(vbox), bar);

                g_autofree char *free_str = kajo_files_format_size(free_b, FALSE);
                g_autofree char *tot_str = kajo_files_format_size(total, FALSE);
                g_autofree char *cap_txt = g_strdup_printf("%s free / %s", free_str, tot_str);
                GtkWidget *sub = gtk_label_new(cap_txt);
                gtk_widget_add_css_class(sub, "shell-popover-subtitle");
                gtk_widget_set_halign(sub, GTK_ALIGN_START);
                gtk_box_append(GTK_BOX(vbox), sub);
            }
        }
    } else if (unmounted_vol) {
        GtkWidget *sub = gtk_label_new("[ UNMOUNTED — CLICK TO MOUNT ]");
        gtk_widget_add_css_class(sub, "shell-popover-subtitle");
        gtk_widget_set_halign(sub, GTK_ALIGN_START);
        gtk_box_append(GTK_BOX(vbox), sub);
        g_object_set_data_full(G_OBJECT(vbox_outer), "gvolume", g_object_ref(unmounted_vol), g_object_unref);
    }

    GtkWidget *row = gtk_list_box_row_new();
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), vbox_outer);
    if (mount_root && self->drop_cb) {
        g_autofree char *uri = g_file_get_uri(mount_root);
        kajo_files_dnd_attach_uri_drop_target(row, uri, self->drop_cb, self->drop_user_data);
    }
    gtk_list_box_append(self->list_box, row);
}

typedef struct {
    KajoFilesSidebar *self;
    GCancellable     *alive;
    guint64           gen;
} SidebarTrashCtx;

static void
on_trash_count_ready(GObject *source, GAsyncResult *res, gpointer user_data)
{
    SidebarTrashCtx *ctx = user_data;
    KajoFilesSidebar *self = g_cancellable_is_cancelled(ctx->alive) ? NULL : ctx->self;
    guint64 gen = ctx->gen;
    g_object_unref(ctx->alive);
    g_free(ctx);

    g_autoptr(GError) err = NULL;
    g_autoptr(GFileInfo) info = g_file_query_info_finish(G_FILE(source), res, &err);
    if (!self || gen != self->trash_gen || !self->trash_label ||
        g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        return;

    guint cnt = 0;
    if (info && g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_TRASH_ITEM_COUNT))
        cnt = g_file_info_get_attribute_uint32(info, G_FILE_ATTRIBUTE_TRASH_ITEM_COUNT);
    self->cached_trash_count = cnt;

    g_autofree char *lbl = (cnt > 0)
        ? g_strdup_printf("Trash (%u)", cnt)
        : g_strdup("Trash");
    gtk_label_set_text(GTK_LABEL(self->trash_label), lbl);
}

static void
query_trash_item_count_async(KajoFilesSidebar *self)
{
    if (!self || !self->alive)
        return;
    if (self->trash_cancel) {
        g_cancellable_cancel(self->trash_cancel);
        g_clear_object(&self->trash_cancel);
    }
    self->trash_cancel = g_cancellable_new();
    guint64 gen = ++self->trash_gen;

    SidebarTrashCtx *ctx = g_new0(SidebarTrashCtx, 1);
    ctx->self = self;
    ctx->alive = g_object_ref(self->alive);
    ctx->gen = gen;

    g_autoptr(GFile) trash = g_file_new_for_uri("trash:///");
    g_file_query_info_async(
        trash,
        G_FILE_ATTRIBUTE_TRASH_ITEM_COUNT,
        G_FILE_QUERY_INFO_NONE,
        G_PRIORITY_LOW,
        self->trash_cancel,
        on_trash_count_ready,
        ctx
    );
}

void
kajo_files_sidebar_refresh(KajoFilesSidebar *self)
{
    if (!self || !GTK_IS_LIST_BOX(self->list_box))
        return;

    self->suppress_select = TRUE;
    self->trash_label = NULL;

    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(GTK_WIDGET(self->list_box))) != NULL) {
        gtk_list_box_remove(self->list_box, child);
    }

    /* 1. PLACES */
    append_category_header(self->list_box, "PLACES");

    g_autoptr(GFile) home_file = g_file_new_for_path(g_get_home_dir());
    g_autofree char *home_uri = g_file_get_uri(home_file);
    append_place_row(self, "user-home-symbolic", "Home", NULL, home_uri, NULL);

    struct {
        GUserDirectory dir;
        const char *icon;
        const char *fallback_name;
    } xdg_dirs[] = {
        { G_USER_DIRECTORY_DESKTOP,   "user-desktop-symbolic",     "Desktop"   },
        { G_USER_DIRECTORY_DOCUMENTS, "folder-documents-symbolic", "Documents" },
        { G_USER_DIRECTORY_DOWNLOAD,  "folder-download-symbolic",  "Downloads" },
        { G_USER_DIRECTORY_MUSIC,     "folder-music-symbolic",     "Music"     },
        { G_USER_DIRECTORY_PICTURES,  "folder-pictures-symbolic",  "Pictures"  },
        { G_USER_DIRECTORY_VIDEOS,    "folder-videos-symbolic",    "Videos"    },
    };

    for (guint i = 0; i < G_N_ELEMENTS(xdg_dirs); i++) {
        const char *path = g_get_user_special_dir(xdg_dirs[i].dir);
        if (path && g_file_test(path, G_FILE_TEST_IS_DIR)) {
            g_autoptr(GFile) f = g_file_new_for_path(path);
            g_autofree char *uri = g_file_get_uri(f);
            append_place_row(self, xdg_dirs[i].icon, xdg_dirs[i].fallback_name, NULL, uri, NULL);
        }
    }

    append_place_row(self, "document-open-recent-symbolic", "Recent", NULL, "recent:///", NULL);

    g_autofree char *trash_lbl = (self->cached_trash_count > 0)
        ? g_strdup_printf("Trash (%u)", self->cached_trash_count)
        : g_strdup("Trash");
    self->trash_label = append_place_row(self, "user-trash-symbolic", trash_lbl, NULL, "trash:///", NULL);
    query_trash_item_count_async(self);

    /* 1b. PINNED FOLDERS (only shown when at least one folder is pinned) */
    g_autoptr(KajoFilesCfgRef) files_cfg = kajo_config_store_acquire_files(NULL);
    if (self->cached_pinned_uris)
        g_ptr_array_set_size(self->cached_pinned_uris, 0);
    else
        self->cached_pinned_uris = g_ptr_array_new_with_free_func(g_free);

    if (files_cfg && files_cfg->pinned_folders && files_cfg->pinned_folders->len > 0) {
        append_category_header(self->list_box, "PINNED FOLDERS");
        for (guint i = 0; i < files_cfg->pinned_folders->len; i++) {
            const char *pin_uri = g_ptr_array_index(files_cfg->pinned_folders, i);
            if (!pin_uri || pin_uri[0] == '\0')
                continue;
            g_ptr_array_add(self->cached_pinned_uris, g_strdup(pin_uri));
            append_pinned_row(self, pin_uri);
        }
    }

    /* 2. DEVICES & DRIVES */
    append_category_header(self->list_box, "DEVICES & DRIVES");

    g_autoptr(GFile) root_file = g_file_new_for_path("/");
    append_drive_row(self, "drive-harddisk-system-symbolic", "System Root (/)", root_file, NULL, NULL);

    if (self->vol_monitor) {
        GList *mounts = g_volume_monitor_get_mounts(self->vol_monitor);
        for (GList *l = mounts; l != NULL; l = l->next) {
            GMount *m = G_MOUNT(l->data);
            g_autoptr(GFile) m_root = g_mount_get_root(m);
            g_autofree char *m_name = g_mount_get_name(m);
            const char *m_icon = (m_root && !g_file_is_native(m_root))
                ? "folder-remote-symbolic"
                : "drive-removable-media-symbolic";
            append_drive_row(
                self,
                m_icon,
                m_name ? m_name : "Mounted Volume",
                m_root,
                m,
                NULL
            );
            g_object_unref(m);
        }
        g_list_free(mounts);

        GList *volumes = g_volume_monitor_get_volumes(self->vol_monitor);
        for (GList *l = volumes; l != NULL; l = l->next) {
            GVolume *v = G_VOLUME(l->data);
            g_autoptr(GMount) m = g_volume_get_mount(v);
            if (!m) {
                g_autofree char *v_name = g_volume_get_name(v);
                append_drive_row(
                    self,
                    "drive-harddisk-symbolic",
                    v_name ? v_name : "Unmounted Volume",
                    NULL,
                    NULL,
                    v
                );
            }
            g_object_unref(v);
        }
        g_list_free(volumes);
    }

    /* 3. NETWORK */
    append_category_header(self->list_box, "NETWORK");
    append_place_row(self, "network-workgroup-symbolic", "Browse Network", "LAN / SMB / SFTP", "network:///", NULL);
    append_place_row(self, "network-server-symbolic", "+ CONNECT TO SERVER", "smb://, sftp://, davs://", NULL, "connect-server");

    self->suppress_select = FALSE;
    if (self->current_uri)
        kajo_files_sidebar_sync_active_uri(self, self->current_uri);
}

void
kajo_files_sidebar_sync_active_uri(KajoFilesSidebar *self, const char *active_uri)
{
    if (!self || !active_uri) return;

    if (g_strcmp0(self->current_uri, active_uri) != 0) {
        g_free(self->current_uri);
        self->current_uri = g_strdup(active_uri);
    }

    self->suppress_select = TRUE;
    GtkWidget *child = gtk_widget_get_first_child(GTK_WIDGET(self->list_box));
    gboolean matched = FALSE;

    while (child) {
        if (GTK_IS_LIST_BOX_ROW(child)) {
            GtkWidget *row_child = gtk_list_box_row_get_child(GTK_LIST_BOX_ROW(child));
            if (row_child) {
                const char *row_uri = g_object_get_data(G_OBJECT(row_child), "target-uri");
                if (row_uri && g_strcmp0(row_uri, active_uri) == 0) {
                    gtk_list_box_select_row(self->list_box, GTK_LIST_BOX_ROW(child));
                    matched = TRUE;
                    break;
                }
            }
        }
        child = gtk_widget_get_next_sibling(child);
    }

    if (!matched)
        gtk_list_box_unselect_all(self->list_box);

    self->suppress_select = FALSE;
}

static void
on_sidebar_row_selected(GtkListBox *box G_GNUC_UNUSED, GtkListBoxRow *row, gpointer user_data)
{
    KajoFilesSidebar *self = user_data;
    if (!row || self->suppress_select)
        return;

    GtkWidget *child = gtk_list_box_row_get_child(row);
    if (!child) return;

    const char *action_tag = g_object_get_data(G_OBJECT(child), "action-tag");
    if (g_strcmp0(action_tag, "connect-server") == 0) {
        if (self->connect_cb)
            self->connect_cb(self->user_data);
        return;
    }

    GVolume *vol = g_object_get_data(G_OBJECT(child), "gvolume");
    if (G_IS_VOLUME(vol)) {
        emit_status(self, "Mounting volume...", FALSE);
        g_autoptr(GMountOperation) op = create_kajo_mount_operation(self);
        g_volume_mount(vol, G_MOUNT_MOUNT_NONE, op, self->alive, on_volume_mount_ready, sidebar_ctx_new(self));
        return;
    }

    const char *target_uri = g_object_get_data(G_OBJECT(child), "target-uri");
    if (target_uri && self->nav_cb) {
        self->nav_cb(target_uri, self->user_data);
    }
}

static void
on_files_config_changed(KajoConfigStore *store G_GNUC_UNUSED,
                        KajoConfigDomain changed_domains,
                        gpointer user_data)
{
    KajoFilesSidebar *self = user_data;
    if (!self || (changed_domains & KAJO_CONFIG_DOMAIN_FILES) == 0)
        return;

    g_autoptr(KajoFilesCfgRef) cfg = kajo_config_store_acquire_files(NULL);
    const GPtrArray *latest = cfg ? cfg->pinned_folders : NULL;
    if (!uri_array_equal(self->cached_pinned_uris, latest))
        kajo_files_sidebar_refresh(self);
}

static void
on_vol_monitor_changed(GVolumeMonitor *monitor G_GNUC_UNUSED,
                       gpointer item G_GNUC_UNUSED,
                       gpointer user_data)
{
    KajoFilesSidebar *self = user_data;
    kajo_files_sidebar_refresh(self);
}

KajoFilesSidebar *
kajo_files_sidebar_new(GtkListBox *list_box,
                       GtkWidget *auth_banner_revealer,
                       KajoSidebarNavigateFunc nav_cb,
                       KajoSidebarConnectServerFunc connect_cb,
                       KajoSidebarStatusFunc status_cb,
                       gpointer user_data)
{
    KajoFilesSidebar *self = g_new0(KajoFilesSidebar, 1);
    self->alive = g_cancellable_new();
    self->list_box = list_box;
    self->auth_revealer = auth_banner_revealer;
    self->nav_cb = nav_cb;
    self->connect_cb = connect_cb;
    self->status_cb = status_cb;
    self->user_data = user_data;

    build_auth_banner_ui(self);

    self->vol_monitor = g_volume_monitor_get();
    if (self->vol_monitor) {
        g_signal_connect(self->vol_monitor, "volume-added", G_CALLBACK(on_vol_monitor_changed), self);
        g_signal_connect(self->vol_monitor, "volume-removed", G_CALLBACK(on_vol_monitor_changed), self);
        g_signal_connect(self->vol_monitor, "volume-changed", G_CALLBACK(on_vol_monitor_changed), self);
        g_signal_connect(self->vol_monitor, "mount-added", G_CALLBACK(on_vol_monitor_changed), self);
        g_signal_connect(self->vol_monitor, "mount-removed", G_CALLBACK(on_vol_monitor_changed), self);
        g_signal_connect(self->vol_monitor, "mount-changed", G_CALLBACK(on_vol_monitor_changed), self);
    }

    g_signal_connect(self->list_box, "row-selected", G_CALLBACK(on_sidebar_row_selected), self);
    self->cfg_sub_id = kajo_config_store_subscribe(
        NULL, KAJO_CONFIG_DOMAIN_FILES, on_files_config_changed, self, NULL);
    kajo_files_sidebar_refresh(self);

    return self;
}

void
kajo_files_sidebar_set_drop_handler(KajoFilesSidebar *self,
                                    KajoSidebarDropFunc drop_cb,
                                    gpointer user_data)
{
    if (!self) return;
    self->drop_cb = drop_cb;
    self->drop_user_data = user_data;
    kajo_files_sidebar_refresh(self);
}

void
kajo_files_sidebar_detach(KajoFilesSidebar *self)
{
    if (!self) return;
    self->trash_gen++;
    if (self->trash_cancel) {
        g_cancellable_cancel(self->trash_cancel);
        g_clear_object(&self->trash_cancel);
    }
    if (self->alive) {
        g_cancellable_cancel(self->alive);
        g_clear_object(&self->alive);
    }
    g_autoptr(GMountOperation) pending_op = g_steal_pointer(&self->active_mount_op);
    if (pending_op)
        g_mount_operation_reply(pending_op, G_MOUNT_OPERATION_ABORTED);
    if (self->cfg_sub_id > 0) {
        kajo_config_store_unsubscribe(NULL, self->cfg_sub_id);
        self->cfg_sub_id = 0;
    }
    if (self->vol_monitor) {
        g_signal_handlers_disconnect_by_data(self->vol_monitor, self);
        g_clear_object(&self->vol_monitor);
    }
    if (self->list_box) {
        kajo_widget_disconnect_tree_by_data(GTK_WIDGET(self->list_box), self);
    }
    if (self->auth_revealer) {
        kajo_widget_disconnect_tree_by_data(self->auth_revealer, self);
    }
    self->list_box = NULL;
    self->trash_label = NULL;
    self->auth_revealer = NULL;
    self->auth_title_lbl = NULL;
    self->auth_fields_box = NULL;
    self->auth_inputs_box = NULL;
    self->auth_user_entry = NULL;
    self->auth_domain_entry = NULL;
    self->auth_pass_entry = NULL;
}

void
kajo_files_sidebar_free(KajoFilesSidebar *self)
{
    if (!self) return;
    kajo_files_sidebar_detach(self);
    g_clear_object(&self->active_mount_op);
    g_clear_object(&self->pending_nav_file);
    if (self->cached_pinned_uris) {
        g_ptr_array_unref(self->cached_pinned_uris);
        self->cached_pinned_uris = NULL;
    }
    g_free(self->current_uri);
    g_free(self);
}
