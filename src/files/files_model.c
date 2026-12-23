#include "files_model.h"
#include "files_network.h"
#include <archive.h>
#include <archive_entry.h>
#include <string.h>
#include <sys/stat.h>

struct _KajoFileItem {
    GObject parent_instance;

    GFile *file;
    char *uri;
    char *target_uri;
    char *name;
    char *display_name;
    char *name_folded;
    char *display_folded;
    char *collate_key;
    char *content_type;
    char *type_description;
    char *icon_name;
    GIcon *gicon;

    guint64 size;
    gint64 mtime_sec;
    guint32 unix_mode;

    gboolean is_dir;
    gboolean is_hidden;
    gboolean is_symlink;
    gboolean is_mountable;

    char *symlink_target;
    char *trash_orig_path;
    char *trash_deletion_date;
    char *rel_path;
};

G_DEFINE_TYPE(KajoFileItem, kajo_file_item, G_TYPE_OBJECT)

static void
kajo_file_item_finalize(GObject *object)
{
    KajoFileItem *self = KAJO_FILE_ITEM(object);

    g_clear_object(&self->file);
    g_clear_object(&self->gicon);
    g_clear_pointer(&self->uri, g_free);
    g_clear_pointer(&self->target_uri, g_free);
    g_clear_pointer(&self->name, g_free);
    g_clear_pointer(&self->display_name, g_free);
    g_clear_pointer(&self->name_folded, g_free);
    g_clear_pointer(&self->display_folded, g_free);
    g_clear_pointer(&self->collate_key, g_free);
    g_clear_pointer(&self->content_type, g_free);
    g_clear_pointer(&self->type_description, g_free);
    g_clear_pointer(&self->icon_name, g_free);
    g_clear_pointer(&self->symlink_target, g_free);
    g_clear_pointer(&self->trash_orig_path, g_free);
    g_clear_pointer(&self->trash_deletion_date, g_free);
    g_clear_pointer(&self->rel_path, g_free);

    G_OBJECT_CLASS(kajo_file_item_parent_class)->finalize(object);
}

static void
kajo_file_item_class_init(KajoFileItemClass *klass)
{
    GObjectClass *object_class = G_OBJECT_CLASS(klass);
    object_class->finalize = kajo_file_item_finalize;
}

static void
kajo_file_item_init(KajoFileItem *self G_GNUC_UNUSED)
{
}

static char *
resolve_fallback_icon_name(const char *content_type, gboolean is_dir, gboolean is_mountable)
{
    if (is_mountable) return g_strdup("network-server-symbolic");
    if (is_dir) return g_strdup("folder");
    if (!content_type) return g_strdup("text-x-generic");

    if (g_str_has_prefix(content_type, "image/"))
        return g_strdup("image-x-generic");
    if (g_str_has_prefix(content_type, "video/"))
        return g_strdup("video-x-generic");
    if (g_str_has_prefix(content_type, "audio/"))
        return g_strdup("audio-x-generic");
    if (g_strcmp0(content_type, "application/pdf") == 0)
        return g_strdup("x-office-document");
    if (strstr(content_type, "zip") || strstr(content_type, "tar") ||
        strstr(content_type, "compressed") || strstr(content_type, "archive"))
        return g_strdup("package-x-generic");
    if (g_str_has_prefix(content_type, "text/") ||
        strstr(content_type, "json") || strstr(content_type, "xml") ||
        strstr(content_type, "script"))
        return g_strdup("text-x-generic");
    if (strstr(content_type, "executable") || strstr(content_type, "sharedlib"))
        return g_strdup("application-x-executable");

    return g_strdup("text-x-generic");
}

static char *
resolve_type_description(const char *content_type,
                         gboolean is_dir,
                         gboolean is_mountable,
                         const char *uri)
{
    if (is_mountable) return g_strdup(kajo_files_network_scheme_description(uri));
    if (is_dir) return g_strdup("Folder");
    if (!content_type || content_type[0] == '\0') return g_strdup("File");

    char *desc = g_content_type_get_description(content_type);
    if (desc && desc[0] != '\0')
        return desc;
    g_free(desc);
    return g_strdup(content_type);
}

static char *
safe_utf8_casefold(const char *str)
{
    if (!str)
        return NULL;
    if (g_utf8_validate(str, -1, NULL))
        return g_utf8_casefold(str, -1);
    g_autofree char *valid = g_utf8_make_valid(str, -1);
    return g_utf8_casefold(valid, -1);
}

KajoFileItem *
kajo_file_item_new_from_info(GFile *parent_dir, GFileInfo *info)
{
    g_return_val_if_fail(G_IS_FILE(parent_dir), NULL);
    g_return_val_if_fail(G_IS_FILE_INFO(info), NULL);

    KajoFileItem *self = g_object_new(KAJO_TYPE_FILE_ITEM, NULL);

    const char *name = g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_STANDARD_NAME)
        ? g_file_info_get_name(info) : NULL;
    const char *disp = g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_STANDARD_DISPLAY_NAME)
        ? g_file_info_get_display_name(info) : NULL;
    if (!name) name = disp;
    if (!name) name = "unknown";
    if (!disp || disp[0] == '\0') disp = name;

    self->name = g_strdup(name);
    self->display_name = g_utf8_make_valid(disp, -1);
    self->name_folded = safe_utf8_casefold(self->name);
    self->display_folded = safe_utf8_casefold(self->display_name);
    self->collate_key = g_utf8_collate_key_for_filename(
        self->display_folded ? self->display_folded : self->display_name, -1
    );
    self->file = g_file_get_child(parent_dir, name);
    self->uri = g_file_get_uri(self->file);

    const char *target = g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_STANDARD_TARGET_URI);
    if (target && target[0] != '\0')
        self->target_uri = g_strdup(target);

    GFileType ftype = g_file_info_get_file_type(info);
    self->is_dir = (ftype == G_FILE_TYPE_DIRECTORY);
    self->is_mountable = (ftype == G_FILE_TYPE_MOUNTABLE) ||
                         (ftype == G_FILE_TYPE_SHORTCUT && self->target_uri != NULL);
    gboolean attr_hidden = g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_STANDARD_IS_HIDDEN)
        ? g_file_info_get_is_hidden(info) : FALSE;
    self->is_hidden = attr_hidden || (name[0] == '.');
    self->is_symlink = g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_STANDARD_IS_SYMLINK)
        ? g_file_info_get_is_symlink(info) : FALSE;

    const char *ctype = g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_STANDARD_FAST_CONTENT_TYPE);
    if (!ctype && g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_STANDARD_CONTENT_TYPE))
        ctype = g_file_info_get_content_type(info);
    if (!ctype)
        ctype = self->is_dir ? "inode/directory" : "application/octet-stream";

    self->content_type = g_strdup(ctype);
    self->type_description = NULL; /* Lazily resolved on demand */

    if (g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_STANDARD_ICON)) {
        GIcon *icon = g_file_info_get_icon(info);
        if (icon)
            self->gicon = g_object_ref(icon);
    }
    self->icon_name = resolve_fallback_icon_name(self->content_type, self->is_dir, self->is_mountable);

    self->size = g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_STANDARD_SIZE)
        ? (guint64)g_file_info_get_size(info) : 0;

    if (g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_TIME_MODIFIED)) {
        self->mtime_sec = (gint64)g_file_info_get_attribute_uint64(info, G_FILE_ATTRIBUTE_TIME_MODIFIED);
    } else {
        g_autoptr(GDateTime) dt = g_file_info_get_modification_date_time(info);
        self->mtime_sec = dt ? g_date_time_to_unix(dt) : 0;
    }

    if (g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_UNIX_MODE))
        self->unix_mode = g_file_info_get_attribute_uint32(info, G_FILE_ATTRIBUTE_UNIX_MODE);
    else
        self->unix_mode = self->is_dir ? 0755 : 0644;

    if (self->is_symlink && g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_STANDARD_SYMLINK_TARGET)) {
        const char *sym = g_file_info_get_symlink_target(info);
        if (sym) self->symlink_target = g_strdup(sym);
    }

    const char *orig_path = g_file_info_get_attribute_byte_string(info, G_FILE_ATTRIBUTE_TRASH_ORIG_PATH);
    if (!orig_path)
        orig_path = g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_TRASH_ORIG_PATH);
    if (orig_path)
        self->trash_orig_path = g_strdup(orig_path);

    const char *del_date = g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_TRASH_DELETION_DATE);
    if (del_date)
        self->trash_deletion_date = g_strdup(del_date);

    return self;
}

KajoFileItem *
kajo_file_item_new_manual(GFile *file,
                          const char *name,
                          const char *display_name,
                          const char *content_type,
                          guint64 size,
                          gint64 mtime_sec,
                          guint32 unix_mode,
                          gboolean is_dir,
                          gboolean is_hidden)
{
    KajoFileItem *self = g_object_new(KAJO_TYPE_FILE_ITEM, NULL);

    if (file) {
        self->file = g_object_ref(file);
        self->uri = g_file_get_uri(file);
    } else {
        self->uri = g_strdup_printf("file:///%s", name ? name : "item");
        self->file = g_file_new_for_uri(self->uri);
    }

    self->name = g_strdup(name ? name : "item");
    self->display_name = g_utf8_make_valid(display_name ? display_name : self->name, -1);
    self->name_folded = safe_utf8_casefold(self->name);
    self->display_folded = safe_utf8_casefold(self->display_name);
    self->collate_key = g_utf8_collate_key_for_filename(
        self->display_folded ? self->display_folded : self->display_name, -1
    );
    self->content_type = g_strdup(content_type ? content_type : (is_dir ? "inode/directory" : "application/octet-stream"));
    self->type_description = resolve_type_description(self->content_type, is_dir, FALSE, self->uri);
    self->icon_name = resolve_fallback_icon_name(self->content_type, is_dir, FALSE);
    self->size = size;
    self->mtime_sec = mtime_sec;
    self->unix_mode = unix_mode;
    self->is_dir = is_dir;
    self->is_hidden = is_hidden;

    return self;
}

KajoFileItem *
kajo_file_item_new_network_location(const char *display_name,
                                    const char *target_uri,
                                    const char *type_description,
                                    const char *icon_name,
                                    GIcon      *gicon)
{
    g_return_val_if_fail(target_uri != NULL && target_uri[0] != '\0', NULL);

    KajoFileItem *self = g_object_new(KAJO_TYPE_FILE_ITEM, NULL);

    const char *label = (display_name && display_name[0] != '\0') ? display_name : target_uri;
    self->file = g_file_new_for_uri(target_uri);
    self->uri = g_strdup(target_uri);
    self->target_uri = g_strdup(target_uri);
    self->name = g_strdup(label);
    self->display_name = g_utf8_make_valid(label, -1);
    self->name_folded = safe_utf8_casefold(self->name);
    self->display_folded = safe_utf8_casefold(self->display_name);
    self->collate_key = g_utf8_collate_key_for_filename(
        self->display_folded ? self->display_folded : self->display_name, -1
    );
    self->content_type = g_strdup("inode/directory");
    self->type_description = (type_description && type_description[0] != '\0')
        ? g_strdup(type_description)
        : g_strdup(kajo_files_network_scheme_description(target_uri));
    self->icon_name = g_strdup((icon_name && icon_name[0] != '\0') ? icon_name : "network-server-symbolic");
    if (gicon)
        self->gicon = g_object_ref(gicon);
    self->is_dir = FALSE;
    self->is_mountable = TRUE;
    self->is_hidden = FALSE;
    self->unix_mode = 0755;

    return self;
}

GFile      *kajo_file_item_get_file(const KajoFileItem *self) { return self ? self->file : NULL; }
const char *kajo_file_item_get_uri(const KajoFileItem *self) { return self ? self->uri : NULL; }
const char *kajo_file_item_get_target_uri(const KajoFileItem *self) { return self ? self->target_uri : NULL; }
const char *kajo_file_item_get_name(const KajoFileItem *self) { return self ? self->name : ""; }
const char *kajo_file_item_get_display_name(const KajoFileItem *self) { return self ? self->display_name : ""; }
const char *kajo_file_item_get_content_type(const KajoFileItem *self) { return self ? self->content_type : ""; }
const char *
kajo_file_item_get_type_description(const KajoFileItem *self)
{
    if (!self) return "";
    if (!self->type_description) {
        KajoFileItem *mutable_self = (KajoFileItem *)self;
        mutable_self->type_description = resolve_type_description(
            self->content_type, self->is_dir, self->is_mountable,
            self->target_uri ? self->target_uri : self->uri
        );
    }
    return self->type_description ? self->type_description : "";
}
const char *kajo_file_item_get_icon_name(const KajoFileItem *self) { return self ? self->icon_name : "text-x-generic"; }
GIcon      *kajo_file_item_get_gicon(const KajoFileItem *self) { return self ? self->gicon : NULL; }
guint64     kajo_file_item_get_size(const KajoFileItem *self) { return self ? self->size : 0; }
gint64      kajo_file_item_get_mtime(const KajoFileItem *self) { return self ? self->mtime_sec : 0; }
guint32     kajo_file_item_get_unix_mode(const KajoFileItem *self) { return self ? self->unix_mode : 0; }
gboolean    kajo_file_item_is_dir(const KajoFileItem *self) { return self ? self->is_dir : FALSE; }
gboolean    kajo_file_item_is_hidden(const KajoFileItem *self) { return self ? self->is_hidden : FALSE; }
gboolean    kajo_file_item_is_symlink(const KajoFileItem *self) { return self ? self->is_symlink : FALSE; }
gboolean    kajo_file_item_is_mountable(const KajoFileItem *self) { return self ? self->is_mountable : FALSE; }
const char *kajo_file_item_get_symlink_target(const KajoFileItem *self) { return self ? self->symlink_target : NULL; }
const char *kajo_file_item_get_trash_orig_path(const KajoFileItem *self) { return self ? self->trash_orig_path : NULL; }
const char *kajo_file_item_get_trash_deletion_date(const KajoFileItem *self) { return self ? self->trash_deletion_date : NULL; }
const char *kajo_file_item_get_rel_path(const KajoFileItem *self) { return self ? self->rel_path : NULL; }
void
kajo_file_item_set_rel_path(KajoFileItem *self, const char *rel_path)
{
    if (!self || self->rel_path == rel_path)
        return;
    g_free(self->rel_path);
    self->rel_path = g_strdup(rel_path);
}

char *
kajo_files_format_size(guint64 bytes, gboolean is_dir)
{
    if (is_dir)
        return g_strdup("[ FOLDER ]");
    if (bytes < 1024ULL)
        return g_strdup_printf("%" G_GUINT64_FORMAT " B", bytes);
    if (bytes < 1024ULL * 1024ULL)
        return g_strdup_printf("%.1f KB", (double)bytes / 1024.0);
    if (bytes < 1024ULL * 1024ULL * 1024ULL)
        return g_strdup_printf("%.1f MB", (double)bytes / (1024.0 * 1024.0));
    return g_strdup_printf("%.2f GB", (double)bytes / (1024.0 * 1024.0 * 1024.0));
}

char *
kajo_file_item_format_subtitle(const KajoFileItem *self)
{
    if (!self)
        return g_strdup("");
    if (self->is_mountable) {
        const char *u = self->target_uri ? self->target_uri : self->uri;
        return g_strdup(kajo_files_network_scheme_label(u));
    }
    return kajo_files_format_size(self->size, self->is_dir);
}

char *
kajo_files_format_permissions(guint32 mode, gboolean is_dir, gboolean is_symlink)
{
    char perm[11];
    perm[0] = is_symlink ? 'l' : (is_dir ? 'd' : '-');
    perm[1] = (mode & 0400) ? 'r' : '-';
    perm[2] = (mode & 0200) ? 'w' : '-';
    perm[3] = (mode & 0100) ? 'x' : '-';
    perm[4] = (mode & 0040) ? 'r' : '-';
    perm[5] = (mode & 0020) ? 'w' : '-';
    perm[6] = (mode & 0010) ? 'x' : '-';
    perm[7] = (mode & 0004) ? 'r' : '-';
    perm[8] = (mode & 0002) ? 'w' : '-';
    perm[9] = (mode & 0001) ? 'x' : '-';
    perm[10] = '\0';

    return g_strdup_printf("%s (%04o)", perm, mode & 07777);
}

char *
kajo_files_format_mtime(gint64 mtime_sec)
{
    if (mtime_sec <= 0)
        return g_strdup("--");
    g_autoptr(GDateTime) dt = g_date_time_new_from_unix_local(mtime_sec);
    if (!dt)
        return g_strdup("--");
    return g_date_time_format(dt, "%Y-%m-%d %H:%M");
}

gboolean
kajo_files_is_text_or_code(const char *content_type, const char *filename)
{
    if (content_type) {
        if (g_str_has_prefix(content_type, "text/"))
            return TRUE;
        if (strstr(content_type, "json") || strstr(content_type, "xml") ||
            strstr(content_type, "javascript") || strstr(content_type, "shellscript") ||
            strstr(content_type, "x-sh") || strstr(content_type, "yaml") ||
            strstr(content_type, "toml") || strstr(content_type, "markdown"))
            return TRUE;
    }

    if (filename) {
        static const char *const text_exts[] = {
            ".c", ".h", ".cpp", ".hpp", ".cc", ".rs", ".py", ".js", ".ts",
            ".json", ".toml", ".yaml", ".yml", ".ini", ".conf", ".cfg",
            ".kdl", ".blp", ".ui", ".css", ".html", ".xml", ".svg",
            ".md", ".txt", ".log", ".sh", ".zsh", ".bash", ".fish",
            ".desktop", ".service", ".meson", "meson.build", "Makefile",
            ".gitignore", ".gitmodules", NULL
        };
        for (int i = 0; text_exts[i] != NULL; i++) {
            if (g_str_has_suffix(filename, text_exts[i]) || g_strcmp0(filename, text_exts[i]) == 0)
                return TRUE;
        }
    }

    return FALSE;
}

gboolean
kajo_files_is_archive(const char *content_type, const char *filename)
{
    if (content_type) {
        if (strstr(content_type, "zip") ||
            strstr(content_type, "tar") ||
            strstr(content_type, "7z") ||
            strstr(content_type, "rar") ||
            strstr(content_type, "compressed") ||
            strstr(content_type, "archive") ||
            strstr(content_type, "x-iso9660-image") ||
            g_strcmp0(content_type, "application/vnd.efi.iso") == 0) {
            return TRUE;
        }
    }
    if (filename) {
        g_autofree char *lower = g_ascii_strdown(filename, -1);
        static const char *const exts[] = {
            ".zip", ".tar", ".tar.gz", ".tgz", ".tar.xz", ".txz",
            ".tar.bz2", ".tbz2", ".tar.zst", ".tzst", ".7z", ".rar",
            ".iso", ".cpio", ".deb", ".rpm", NULL
        };
        for (int i = 0; exts[i] != NULL; i++) {
            if (g_str_has_suffix(lower, exts[i]))
                return TRUE;
        }
    }
    return FALSE;
}

gboolean
kajo_files_is_disk_image(const char *content_type, const char *filename)
{
    if (content_type &&
        (g_strcmp0(content_type, "application/vnd.efi.iso") == 0 ||
         g_strcmp0(content_type, "application/x-iso9660-image") == 0 ||
         g_strcmp0(content_type, "application/x-cd-image") == 0 ||
         g_strcmp0(content_type, "application/x-raw-disk-image") == 0)) {
        return TRUE;
    }
    /* Extensions only count when the type is unknown: ".raw" is also a camera RAW photo format
     * and must keep opening in an image viewer. (.dmg is deliberately not included: UDisks2
     * cannot loop-mount Apple disk images.) */
    gboolean generic = !content_type || content_type[0] == '\0' ||
                       g_strcmp0(content_type, "application/octet-stream") == 0;
    if (!generic || !filename)
        return FALSE;
    g_autofree char *lower = g_ascii_strdown(filename, -1);
    return g_str_has_suffix(lower, ".iso") || g_str_has_suffix(lower, ".img") ||
           g_str_has_suffix(lower, ".raw");
}

static gboolean
path_has_dotdot_segment(const char *path)
{
    if (!path)
        return TRUE;
    g_auto(GStrv) parts = g_strsplit(path, "/", -1);
    for (int i = 0; parts && parts[i] != NULL; i++) {
        if (g_strcmp0(parts[i], "..") == 0)
            return TRUE;
    }
    return FALSE;
}

/* The ONE archive path normalizer (model listing, URIs, extraction and previews all use it):
 * splits on '/', drops empty and "." segments (so leading "/" and "./" vanish and the result is
 * always relative), and returns NULL for any ".." segment. "" means "nothing left". */
char *
kajo_files_normalize_archive_path(const char *raw)
{
    if (!raw)
        return g_strdup("");

    g_auto(GStrv) parts = g_strsplit(raw, "/", -1);
    GString *out = g_string_new("");

    for (int i = 0; parts && parts[i] != NULL; i++) {
        const char *seg = parts[i];
        if (seg[0] == '\0' || g_strcmp0(seg, ".") == 0)
            continue;
        if (g_strcmp0(seg, "..") == 0) {
            g_string_free(out, TRUE);
            return NULL;
        }
        if (out->len > 0)
            g_string_append_c(out, '/');
        g_string_append(out, seg);
    }

    return g_string_free(out, FALSE);
}

gboolean
kajo_files_parse_archive_uri(const char *uri,
                             char **out_archive_path,
                             char **out_inner_path)
{
    if (out_archive_path) *out_archive_path = NULL;
    if (out_inner_path) *out_inner_path = NULL;

    if (!uri || !g_str_has_prefix(uri, "archive:///"))
        return FALSE;

    const char *body = uri + strlen("archive://"); /* starts at first '/' */

    /* GIO normalizes a GFile URI and decodes %21 back to '!', so a directory whose name ends
     * in '!' ("/home/u/wow!/pack.zip") produces an earlier "!/" than the real delimiter.
     * Collect every candidate; when there are several, pick the first whose prefix is an
     * existing regular file. With a single candidate (the normal case) no stat is done. */
    const char *first_bang = NULL;
    const char *chosen_bang = NULL;
    const char *chosen_inner = NULL;
    gsize n_candidates = 0;
    for (const char *p = strstr(body, "!/"); p != NULL; p = strstr(p + 1, "!/")) {
        if (p == body)
            continue;
        n_candidates++;
        if (!first_bang)
            first_bang = p;
    }
    if (n_candidates == 0) {
        gsize body_len = strlen(body);
        if (body_len > 1 && body[body_len - 1] == '!') {
            first_bang = body + body_len - 1;
            n_candidates = 1;
            chosen_bang = first_bang;
            chosen_inner = body + body_len;
        }
    } else if (n_candidates == 1) {
        chosen_bang = first_bang;
        chosen_inner = first_bang + 2;
    } else {
        for (const char *p = strstr(body, "!/"); p != NULL; p = strstr(p + 1, "!/")) {
            if (p == body)
                continue;
            g_autofree char *cand = g_uri_unescape_segment(body, p, "/");
            if (cand && cand[0] == '/' && g_file_test(cand, G_FILE_TEST_IS_REGULAR)) {
                chosen_bang = p;
                chosen_inner = p + 2;
                break;
            }
        }
        if (!chosen_bang) { /* nothing exists yet: keep the historic leftmost split */
            chosen_bang = first_bang;
            chosen_inner = first_bang + 2;
        }
    }
    if (!chosen_bang || chosen_bang == body)
        return FALSE;

    g_autofree char *arch_path = g_uri_unescape_segment(body, chosen_bang, "/");
    if (!arch_path || arch_path[0] != '/' || arch_path[1] == '\0' ||
        path_has_dotdot_segment(arch_path)) {
        return FALSE;
    }

    g_autofree char *unesc_inner = g_uri_unescape_string(chosen_inner, "/");
    if (!unesc_inner)
        return FALSE;

    g_autofree char *norm_inner = kajo_files_normalize_archive_path(unesc_inner);
    if (!norm_inner)
        return FALSE;

    if (out_archive_path)
        *out_archive_path = g_steal_pointer(&arch_path);
    if (out_inner_path)
        *out_inner_path = g_steal_pointer(&norm_inner);
    return TRUE;
}

char *
kajo_files_build_archive_uri(const char *archive_path,
                             const char *inner_path)
{
    if (!archive_path || archive_path[0] != '/' || path_has_dotdot_segment(archive_path))
        return NULL;

    g_autofree char *norm_inner = kajo_files_normalize_archive_path(inner_path ? inner_path : "");
    if (!norm_inner)
        return NULL;

    g_autofree char *esc_arch = g_uri_escape_string(archive_path, "/", TRUE);
    if (norm_inner[0] == '\0')
        return g_strdup_printf("archive://%s!/", esc_arch);

    g_autofree char *esc_inner = g_uri_escape_string(norm_inner, "/", TRUE);
    return g_strdup_printf("archive://%s!/%s", esc_arch, esc_inner);
}

gboolean
kajo_files_is_preview_cache_path(const char *path)
{
    if (!path || path[0] != '/')
        return FALSE;
    g_autofree char *root = g_build_filename(g_get_user_cache_dir(), "kajo", "archive-preview", NULL);
    gsize n = strlen(root);
    return strncmp(path, root, n) == 0 && (path[n] == '/' || path[n] == '\0');
}

char *
kajo_files_get_parent_uri(GFile *dir)
{
    if (!dir)
        return NULL;

    g_autofree char *uri = g_file_get_uri(dir);
    g_autofree char *arch_path = NULL;
    g_autofree char *inner_path = NULL;

    if (uri && kajo_files_parse_archive_uri(uri, &arch_path, &inner_path)) {
        if (inner_path && inner_path[0] != '\0') {
            const char *slash = strrchr(inner_path, '/');
            if (slash) {
                g_autofree char *parent_inner = g_strndup(inner_path, (gsize)(slash - inner_path));
                return kajo_files_build_archive_uri(arch_path, parent_inner);
            }
            return kajo_files_build_archive_uri(arch_path, "");
        }
        g_autoptr(GFile) host_file = g_file_new_for_path(arch_path);
        g_autoptr(GFile) host_parent = host_file ? g_file_get_parent(host_file) : NULL;
        return host_parent ? g_file_get_uri(host_parent) : NULL;
    }

    g_autoptr(GFile) parent = g_file_get_parent(dir);
    return parent ? g_file_get_uri(parent) : NULL;
}

gboolean
kajo_file_sort_field_default_ascending(KajoFileSortField field)
{
    switch (field) {
    case KAJO_SORT_SIZE:
    case KAJO_SORT_MODIFIED:
        return FALSE; /* Largest / Newest first by default */
    case KAJO_SORT_NAME:
    case KAJO_SORT_TYPE:
    default:
        return TRUE;  /* A -> Z first by default */
    }
}

const char *
kajo_file_sort_field_to_string(KajoFileSortField field)
{
    switch (field) {
    case KAJO_SORT_SIZE:     return "size";
    case KAJO_SORT_MODIFIED: return "modified";
    case KAJO_SORT_TYPE:     return "type";
    case KAJO_SORT_NAME:
    default:                 return "name";
    }
}

KajoFileSortField
kajo_file_sort_field_from_string(const char *str)
{
    if (!str) return KAJO_SORT_NAME;
    if (g_ascii_strcasecmp(str, "size") == 0)     return KAJO_SORT_SIZE;
    if (g_ascii_strcasecmp(str, "modified") == 0) return KAJO_SORT_MODIFIED;
    if (g_ascii_strcasecmp(str, "type") == 0)     return KAJO_SORT_TYPE;
    return KAJO_SORT_NAME;
}

const char *
kajo_file_view_mode_to_string(KajoFileViewMode mode)
{
    return (mode == KAJO_VIEW_LIST) ? "list" : "grid";
}

KajoFileViewMode
kajo_file_view_mode_from_string(const char *str)
{
    if (str && g_ascii_strcasecmp(str, "list") == 0)
        return KAJO_VIEW_LIST;
    return KAJO_VIEW_GRID;
}

static int
compare_natural_names(const KajoFileItem *a, const KajoFileItem *b)
{
    const char *ka = a->collate_key ? a->collate_key : "";
    const char *kb = b->collate_key ? b->collate_key : "";
    int cmp = strcmp(ka, kb);
    if (cmp == 0) {
        cmp = strcmp(a->display_name ? a->display_name : "",
                     b->display_name ? b->display_name : "");
    }
    return cmp;
}

int
kajo_file_item_compare_full(const KajoFileItem *a,
                            const KajoFileItem *b,
                            KajoFileSortField field,
                            gboolean ascending,
                            gboolean folders_first)
{
    if (!a && !b) return 0;
    if (!a) return -1;
    if (!b) return 1;

    gboolean a_folderish = a->is_dir || a->is_mountable;
    gboolean b_folderish = b->is_dir || b->is_mountable;
    if (folders_first && a_folderish != b_folderish)
        return a_folderish ? -1 : 1;

    int cmp = 0;
    switch (field) {
    case KAJO_SORT_SIZE:
        if (a->size < b->size) cmp = -1;
        else if (a->size > b->size) cmp = 1;
        break;
    case KAJO_SORT_MODIFIED:
        if (a->mtime_sec < b->mtime_sec) cmp = -1;
        else if (a->mtime_sec > b->mtime_sec) cmp = 1;
        break;
    case KAJO_SORT_TYPE:
        cmp = g_ascii_strcasecmp(kajo_file_item_get_type_description(a),
                                 kajo_file_item_get_type_description(b));
        break;
    case KAJO_SORT_NAME:
    default:
        cmp = compare_natural_names(a, b);
        return ascending ? cmp : -cmp;
    }

    if (cmp != 0)
        return ascending ? cmp : -cmp;

    /* Tie-breaker always remains natural A -> Z regardless of ascending/descending */
    return compare_natural_names(a, b);
}

int
kajo_file_item_compare(const KajoFileItem *a,
                       const KajoFileItem *b,
                       KajoFileSortField field,
                       gboolean ascending)
{
    return kajo_file_item_compare_full(a, b, field, ascending, TRUE);
}

gboolean
kajo_file_item_matches_filter(const KajoFileItem *item,
                              gboolean show_hidden,
                              const char *search_query)
{
    if (!item) return FALSE;
    if (!show_hidden && item->is_hidden)
        return FALSE;

    if (!search_query || search_query[0] == '\0')
        return TRUE;

    g_autofree char *q_folded = safe_utf8_casefold(search_query);
    const char *q = q_folded ? q_folded : search_query;

    if (item->display_folded && strstr(item->display_folded, q) != NULL)
        return TRUE;
    if (item->name_folded && strstr(item->name_folded, q) != NULL)
        return TRUE;

    return FALSE;
}

void
kajo_breadcrumb_segment_free(gpointer data)
{
    KajoBreadcrumbSegment *seg = data;
    if (!seg) return;
    g_free(seg->uri);
    g_free(seg->label);
    g_free(seg->tooltip);
    g_free(seg);
}

static void
append_host_breadcrumb_segments(GPtrArray *result, GFile *dir)
{
    if (!result || !dir)
        return;

    g_autoptr(GPtrArray) chain = g_ptr_array_new_with_free_func(g_object_unref);
    GFile *cursor = g_object_ref(dir);
    const char *home_dir = g_get_home_dir();
    g_autoptr(GFile) home_file = home_dir ? g_file_new_for_path(home_dir) : NULL;

    while (cursor != NULL) {
        g_ptr_array_insert(chain, 0, cursor);
        cursor = g_file_get_parent(cursor);
    }

    for (guint i = 0; i < chain->len; i++) {
        GFile *seg = g_ptr_array_index(chain, i);
        g_autofree char *seg_uri = g_file_get_uri(seg);
        g_autofree char *seg_path = g_file_get_path(seg);
        char *seg_label = NULL;

        if (home_file && g_file_equal(seg, home_file)) {
            g_autofree char *hbase = g_file_get_basename(seg);
            seg_label = (hbase && hbase[0] != '\0')
                ? g_strdup_printf("⌂ %s", hbase)
                : g_strdup("⌂ HOME");
        } else {
            g_autofree char *base = g_file_get_basename(seg);
            if (!base || g_strcmp0(base, "/") == 0 || base[0] == '\0') {
                g_autofree char *scheme = g_file_get_uri_scheme(seg);
                if (g_strcmp0(scheme, "trash") == 0)
                    seg_label = g_strdup("🗑 TRASH");
                else if (g_strcmp0(scheme, "network") == 0)
                    seg_label = g_strdup("🌐 NETWORK");
                else if (g_strcmp0(scheme, "recent") == 0)
                    seg_label = g_strdup("🕒 RECENT");
                else if (g_strcmp0(scheme, "file") == 0)
                    seg_label = g_strdup("/");
                else
                    seg_label = g_strdup(seg_uri ? seg_uri : "/");
            } else {
                seg_label = g_steal_pointer(&base);
            }
        }

        KajoBreadcrumbSegment *out_seg = g_new0(KajoBreadcrumbSegment, 1);
        out_seg->uri = g_strdup(seg_uri ? seg_uri : "");
        out_seg->label = seg_label;
        out_seg->tooltip = g_strdup(seg_path ? seg_path : (seg_uri ? seg_uri : ""));
        g_ptr_array_add(result, out_seg);
    }
}

GPtrArray *
kajo_files_build_breadcrumb_chain(GFile *dir)
{
    GPtrArray *result = g_ptr_array_new_with_free_func(kajo_breadcrumb_segment_free);
    if (!dir)
        return result;

    g_autofree char *dir_uri = g_file_get_uri(dir);
    g_autofree char *arch_path = NULL;
    g_autofree char *inner_path = NULL;

    if (dir_uri && kajo_files_parse_archive_uri(dir_uri, &arch_path, &inner_path)) {
        g_autoptr(GFile) arch_file = g_file_new_for_path(arch_path);
        g_autoptr(GFile) host_parent = arch_file ? g_file_get_parent(arch_file) : NULL;
        /* A nested archive lives in the internal preview cache: do not expose that path chain. */
        if (host_parent && !kajo_files_is_preview_cache_path(arch_path))
            append_host_breadcrumb_segments(result, host_parent);

        g_autofree char *arch_base_raw = g_path_get_basename(arch_path);
        g_autofree char *arch_base = g_utf8_make_valid(arch_base_raw ? arch_base_raw : "archive", -1);
        KajoBreadcrumbSegment *arch_seg = g_new0(KajoBreadcrumbSegment, 1);
        arch_seg->uri = kajo_files_build_archive_uri(arch_path, "");
        arch_seg->label = g_strdup_printf("📦 %s", arch_base);
        arch_seg->tooltip = g_strdup(arch_path);
        g_ptr_array_add(result, arch_seg);

        if (inner_path && inner_path[0] != '\0') {
            g_auto(GStrv) parts = g_strsplit(inner_path, "/", -1);
            g_autoptr(GString) accum = g_string_new("");
            for (int i = 0; parts && parts[i] != NULL; i++) {
                if (parts[i][0] == '\0')
                    continue;
                if (accum->len > 0)
                    g_string_append_c(accum, '/');
                g_string_append(accum, parts[i]);

                KajoBreadcrumbSegment *sub_seg = g_new0(KajoBreadcrumbSegment, 1);
                sub_seg->uri = kajo_files_build_archive_uri(arch_path, accum->str);
                sub_seg->label = g_utf8_make_valid(parts[i], -1);
                sub_seg->tooltip = g_strdup_printf("%s!/%s", arch_path, accum->str);
                g_ptr_array_add(result, sub_seg);
            }
        }
        return result;
    }

    append_host_breadcrumb_segments(result, dir);
    return result;
}

KajoRebuildSelectionAction
kajo_files_rebuild_selection_action(gboolean has_matches,
                                    gboolean autoselect_pending,
                                    gboolean search_active)
{
    if (has_matches)
        return KAJO_REBUILD_SEL_RESTORE;
    if (autoselect_pending || search_active)
        return KAJO_REBUILD_SEL_FIRST;
    return KAJO_REBUILD_SEL_CLEAR;
}

GtkBitset *
kajo_files_match_selection_uris(GPtrArray *visible_items, GPtrArray *selected_uris)
{
    GtkBitset *bitset = gtk_bitset_new_empty();
    if (!visible_items || !selected_uris || visible_items->len == 0 || selected_uris->len == 0)
        return bitset;

    g_autoptr(GHashTable) uri_set = g_hash_table_new(g_str_hash, g_str_equal);
    for (guint i = 0; i < selected_uris->len; i++) {
        const char *u = g_ptr_array_index(selected_uris, i);
        if (u && u[0] != '\0')
            g_hash_table_add(uri_set, (gpointer)u);
    }

    for (guint i = 0; i < visible_items->len; i++) {
        KajoFileItem *it = g_ptr_array_index(visible_items, i);
        if (!it) continue;
        const char *u = kajo_file_item_get_uri(it);
        if (!u || u[0] == '\0')
            u = kajo_file_item_get_name(it);
        if (u && g_hash_table_contains(uri_set, u)) {
            gtk_bitset_add(bitset, i);
        }
    }

    return bitset;
}

/* ─── Async Worker-Thread Directory Enumeration ─── */

#define KAJO_ENUM_ATTRIBUTES \
    G_FILE_ATTRIBUTE_STANDARD_NAME "," \
    G_FILE_ATTRIBUTE_STANDARD_DISPLAY_NAME "," \
    G_FILE_ATTRIBUTE_STANDARD_TYPE "," \
    G_FILE_ATTRIBUTE_STANDARD_SIZE "," \
    G_FILE_ATTRIBUTE_STANDARD_ICON "," \
    G_FILE_ATTRIBUTE_STANDARD_FAST_CONTENT_TYPE "," \
    G_FILE_ATTRIBUTE_STANDARD_IS_HIDDEN "," \
    G_FILE_ATTRIBUTE_STANDARD_IS_SYMLINK "," \
    G_FILE_ATTRIBUTE_STANDARD_SYMLINK_TARGET "," \
    G_FILE_ATTRIBUTE_STANDARD_TARGET_URI "," \
    G_FILE_ATTRIBUTE_TIME_MODIFIED "," \
    G_FILE_ATTRIBUTE_UNIX_MODE "," \
    G_FILE_ATTRIBUTE_TRASH_ORIG_PATH "," \
    G_FILE_ATTRIBUTE_TRASH_DELETION_DATE "," \
    G_FILE_ATTRIBUTE_MOUNTABLE_CAN_MOUNT

typedef struct {
    GFile *dir;
    GPtrArray *mounted_snapshot;
    KajoDirEnumCallback callback;
    gpointer user_data;
} EnumTaskData;

static void
enum_task_data_free(EnumTaskData *d)
{
    if (!d) return;
    g_clear_object(&d->dir);
    g_clear_pointer(&d->mounted_snapshot, g_ptr_array_unref);
    g_free(d);
}

/* ─── Archive index: one decompression pass per (archive, mtime, size), reused by every
 *     folder view of that archive instead of re-reading the whole file for each click ─── */

#define KAJO_ARCHIVE_INDEX_MAX_ENTRIES 2000000u

typedef struct {
    char    *norm;            /* normalized relative path, no leading/trailing '/' */
    guint64  size;
    gint64   mtime;
    guint32  mode;
    gboolean is_dir;
    gboolean is_symlink;
    char    *symlink_target;  /* valid UTF-8 or NULL */
} ArchiveIndexEntry;

static void
archive_index_entry_free(gpointer data)
{
    ArchiveIndexEntry *e = data;
    if (!e) return;
    g_free(e->norm);
    g_free(e->symlink_target);
    g_free(e);
}

typedef struct {
    gatomicrefcount rc;
    char           *path;
    gint64          mtime;
    gint64          size;
    GPtrArray      *entries; /* ArchiveIndexEntry* */
} ArchiveIndex;

static GMutex       g_archive_index_lock;
static ArchiveIndex *g_archive_index = NULL; /* single most-recent slot */

static ArchiveIndex *
archive_index_ref(ArchiveIndex *idx)
{
    g_atomic_ref_count_inc(&idx->rc);
    return idx;
}

static void
archive_index_unref(ArchiveIndex *idx)
{
    if (!idx || !g_atomic_ref_count_dec(&idx->rc))
        return;
    g_free(idx->path);
    g_ptr_array_unref(idx->entries);
    g_free(idx);
}

static ArchiveIndex *
archive_index_build(const char *archive_path,
                    gint64 archive_mtime,
                    gint64 archive_size,
                    GCancellable *cancellable,
                    GError **error)
{
    struct archive *a = archive_read_new();
    archive_read_support_filter_all(a);
    archive_read_support_format_all(a);

    if (archive_read_open_filename(a, archive_path, 32768) != ARCHIVE_OK) {
        const char *err_s = archive_error_string(a);
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED,
                            err_s ? err_s : "Unable to open archive");
        archive_read_free(a);
        return NULL;
    }

    GPtrArray *entries = g_ptr_array_new_with_free_func(archive_index_entry_free);
    struct archive_entry *entry = NULL;

    while (TRUE) {
        if (g_cancellable_set_error_if_cancelled(cancellable, error)) {
            archive_read_free(a);
            g_ptr_array_unref(entries);
            return NULL;
        }
        int r = archive_read_next_header(a, &entry);
        if (r == ARCHIVE_EOF)
            break;
        if (r != ARCHIVE_OK && r != ARCHIVE_WARN) {
            const char *err_s = archive_error_string(a);
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED,
                                err_s ? err_s : "Archive header read error");
            archive_read_free(a);
            g_ptr_array_unref(entries);
            return NULL;
        }
        if (entries->len >= KAJO_ARCHIVE_INDEX_MAX_ENTRIES) {
            g_set_error(error, G_IO_ERROR, G_IO_ERROR_MESSAGE_TOO_LARGE,
                        "Archive has more than %u entries and cannot be browsed",
                        KAJO_ARCHIVE_INDEX_MAX_ENTRIES);
            archive_read_free(a);
            g_ptr_array_unref(entries);
            return NULL;
        }

        const char *raw_path = archive_entry_pathname_utf8(entry);
        if (!raw_path || raw_path[0] == '\0')
            raw_path = archive_entry_pathname(entry);

        char *norm = raw_path ? kajo_files_normalize_archive_path(raw_path) : NULL;
        if (!norm || norm[0] == '\0') {
            g_free(norm);
            archive_read_data_skip(a);
            continue;
        }

        mode_t ftype = archive_entry_filetype(entry);
        ArchiveIndexEntry *ie = g_new0(ArchiveIndexEntry, 1);
        ie->norm = norm;
        ie->is_dir = (ftype == AE_IFDIR) || g_str_has_suffix(raw_path, "/");
        ie->mtime = archive_entry_mtime_is_set(entry) ? (gint64)archive_entry_mtime(entry) : archive_mtime;
        la_int64_t raw_sz = archive_entry_size(entry);
        ie->size = ie->is_dir ? 0 : (guint64)MAX(0, raw_sz);
        ie->mode = (guint32)(archive_entry_perm(entry) & 07777);
        if (ie->mode == 0)
            ie->mode = ie->is_dir ? 0755 : 0644;
        if (ftype == AE_IFLNK) {
            const char *sym = archive_entry_symlink_utf8(entry);
            if (!sym || sym[0] == '\0')
                sym = archive_entry_symlink(entry);
            ie->is_symlink = TRUE;
            if (sym && sym[0] != '\0')
                ie->symlink_target = g_utf8_make_valid(sym, -1); /* may hold arbitrary bytes */
        }
        g_ptr_array_add(entries, ie);
        archive_read_data_skip(a);
    }

    archive_read_free(a);

    ArchiveIndex *idx = g_new0(ArchiveIndex, 1);
    g_atomic_ref_count_init(&idx->rc);
    idx->path = g_strdup(archive_path);
    idx->mtime = archive_mtime;
    idx->size = archive_size;
    idx->entries = entries;
    return idx;
}

static ArchiveIndex *
archive_index_get(const char *archive_path, GCancellable *cancellable, GError **error)
{
    struct stat st;
    gint64 mtime = 0, size = 0;
    if (stat(archive_path, &st) == 0) {
        mtime = (gint64)st.st_mtime;
        size = (gint64)st.st_size;
    }

    g_mutex_lock(&g_archive_index_lock);
    if (g_archive_index &&
        g_strcmp0(g_archive_index->path, archive_path) == 0 &&
        g_archive_index->mtime == mtime && g_archive_index->size == size) {
        ArchiveIndex *hit = archive_index_ref(g_archive_index);
        g_mutex_unlock(&g_archive_index_lock);
        return hit;
    }
    g_mutex_unlock(&g_archive_index_lock);

    ArchiveIndex *idx = archive_index_build(archive_path, mtime, size, cancellable, error);
    if (!idx)
        return NULL;

    g_mutex_lock(&g_archive_index_lock);
    ArchiveIndex *old = g_archive_index;
    g_archive_index = archive_index_ref(idx);
    g_mutex_unlock(&g_archive_index_lock);
    archive_index_unref(old);
    return idx;
}

static KajoFileItem *
archive_dir_item_new(const char *archive_path, const char *inner_path, const char *dir_name, gint64 mtime)
{
    g_autofree char *disp = g_utf8_make_valid(dir_name, -1);
    g_autofree char *child_inner = (inner_path && inner_path[0] != '\0')
        ? g_strdup_printf("%s/%s", inner_path, dir_name)
        : g_strdup(dir_name);
    g_autofree char *child_uri = kajo_files_build_archive_uri(archive_path, child_inner);
    g_autoptr(GFile) child_file = g_file_new_for_uri(child_uri ? child_uri : "archive:///!/");
    return kajo_file_item_new_manual(child_file, dir_name, disp, "inode/directory",
                                     0, mtime, 0755, TRUE, dir_name[0] == '.');
}

static GPtrArray *
enumerate_archive_dir_sync(const char *archive_path,
                           const char *inner_path,
                           GCancellable *cancellable,
                           GError **error)
{
    ArchiveIndex *idx = archive_index_get(archive_path, cancellable, error);
    if (!idx)
        return NULL;

    GPtrArray *items = g_ptr_array_new_with_free_func(g_object_unref);
    g_autoptr(GHashTable) items_by_name = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    gsize inner_len = inner_path ? strlen(inner_path) : 0;

    for (guint i = 0; i < idx->entries->len; i++) {
        if (g_cancellable_set_error_if_cancelled(cancellable, error)) {
            g_ptr_array_unref(items);
            archive_index_unref(idx);
            return NULL;
        }
        const ArchiveIndexEntry *e = g_ptr_array_index(idx->entries, i);
        const char *rel = e->norm;
        if (inner_len > 0) {
            if (strncmp(e->norm, inner_path, inner_len) != 0 || e->norm[inner_len] != '/')
                continue;
            rel = e->norm + inner_len + 1;
            if (rel[0] == '\0')
                continue;
        }

        const char *slash = strchr(rel, '/');
        if (slash != NULL) {
            /* Nested entry: make sure the immediate child directory exists. A directory wins
             * over a same-named file ("a" and "a/b" in one archive). */
            g_autofree char *dir_name = g_strndup(rel, (gsize)(slash - rel));
            if (dir_name[0] == '\0')
                continue;
            KajoFileItem *existing = g_hash_table_lookup(items_by_name, dir_name);
            if (existing && kajo_file_item_is_dir(existing))
                continue;
            if (existing)
                g_ptr_array_remove(items, existing); /* drops the file item */
            KajoFileItem *dir_item = archive_dir_item_new(archive_path, inner_path, dir_name, e->mtime);
            g_hash_table_insert(items_by_name, g_strdup(dir_name), dir_item);
            g_ptr_array_add(items, dir_item);
            continue;
        }

        KajoFileItem *existing = g_hash_table_lookup(items_by_name, rel);
        if (existing) {
            if (e->is_dir && kajo_file_item_is_dir(existing)) {
                existing->mtime_sec = e->mtime; /* explicit dir header refines a synthesized one */
            }
            continue; /* duplicate name, or a file shadowed by an existing directory */
        }

        if (e->is_dir) {
            KajoFileItem *dir_item = archive_dir_item_new(archive_path, inner_path, rel, e->mtime);
            dir_item->unix_mode = e->mode;
            g_hash_table_insert(items_by_name, g_strdup(rel), dir_item);
            g_ptr_array_add(items, dir_item);
            continue;
        }

        g_autofree char *disp = g_utf8_make_valid(rel, -1);
        g_autofree char *child_inner = (inner_len > 0)
            ? g_strdup_printf("%s/%s", inner_path, rel)
            : g_strdup(rel);
        g_autofree char *child_uri = kajo_files_build_archive_uri(archive_path, child_inner);
        g_autoptr(GFile) child_file = g_file_new_for_uri(child_uri ? child_uri : "archive:///!/");
        g_autofree char *guessed_ct = g_content_type_guess(rel, NULL, 0, NULL);
        const char *ctype = (guessed_ct && guessed_ct[0] != '\0') ? guessed_ct : "application/octet-stream";

        KajoFileItem *child_item = kajo_file_item_new_manual(
            child_file, rel, disp, ctype, e->size, e->mtime, e->mode, FALSE, rel[0] == '.');
        if (e->is_symlink) {
            child_item->is_symlink = TRUE;
            if (e->symlink_target)
                child_item->symlink_target = g_strdup(e->symlink_target);
        }
        g_hash_table_insert(items_by_name, g_strdup(rel), child_item);
        g_ptr_array_add(items, child_item);
    }

    archive_index_unref(idx);
    return items;
}

static void
enumerate_thread_cb(GTask *task,
                    gpointer source_object G_GNUC_UNUSED,
                    gpointer task_data,
                    GCancellable *cancellable)
{
    EnumTaskData *d = task_data;
    GError *error = NULL;

    if (d->dir && g_file_has_uri_scheme(d->dir, "network")) {
        GPtrArray *net_items = kajo_files_network_enumerate_sync(
            d->dir, d->mounted_snapshot, cancellable, &error
        );
        if (!net_items) {
            g_task_return_error(task, error);
            return;
        }
        g_task_return_pointer(task, net_items, (GDestroyNotify)g_ptr_array_unref);
        return;
    }

    g_autofree char *dir_uri = d->dir ? g_file_get_uri(d->dir) : NULL;
    g_autofree char *arch_path = NULL;
    g_autofree char *inner_path = NULL;
    if (dir_uri && kajo_files_parse_archive_uri(dir_uri, &arch_path, &inner_path)) {
        GPtrArray *arch_items = enumerate_archive_dir_sync(arch_path, inner_path, cancellable, &error);
        if (!arch_items) {
            g_task_return_error(task, error);
            return;
        }
        g_task_return_pointer(task, arch_items, (GDestroyNotify)g_ptr_array_unref);
        return;
    }

    g_autoptr(GFileEnumerator) enumerator = g_file_enumerate_children(
        d->dir,
        KAJO_ENUM_ATTRIBUTES,
        G_FILE_QUERY_INFO_NONE,
        cancellable,
        &error
    );

    if (!enumerator) {
        g_task_return_error(task, error);
        return;
    }

    GPtrArray *items = g_ptr_array_new_with_free_func(g_object_unref);

    while (!g_cancellable_set_error_if_cancelled(cancellable, &error)) {
        GFileInfo *info = g_file_enumerator_next_file(enumerator, cancellable, &error);
        if (error) {
            g_ptr_array_unref(items);
            g_file_enumerator_close(enumerator, NULL, NULL);
            g_task_return_error(task, error);
            return;
        }
        if (!info)
            break;

        KajoFileItem *item = kajo_file_item_new_from_info(d->dir, info);
        if (item)
            g_ptr_array_add(items, item);
        g_object_unref(info);
    }

    g_file_enumerator_close(enumerator, NULL, NULL);

    if (error) {
        g_ptr_array_unref(items);
        g_task_return_error(task, error);
        return;
    }

    g_task_return_pointer(task, items, (GDestroyNotify)g_ptr_array_unref);
}

static void
on_enumerate_task_completed(GObject *source G_GNUC_UNUSED,
                            GAsyncResult *res,
                            gpointer user_data)
{
    EnumTaskData *d = user_data;
    GError *error = NULL;
    GPtrArray *items = g_task_propagate_pointer(G_TASK(res), &error);

    if (d->callback) {
        d->callback(items, error, d->user_data);
    } else if (items) {
        g_ptr_array_unref(items);
    }

    g_clear_error(&error);
    enum_task_data_free(d);
}

void
kajo_files_enumerate_async(GFile *dir,
                           GCancellable *cancellable,
                           KajoDirEnumCallback callback,
                           gpointer user_data)
{
    g_return_if_fail(G_IS_FILE(dir));

    EnumTaskData *d = g_new0(EnumTaskData, 1);
    d->dir = g_object_ref(dir);
    if (g_file_has_uri_scheme(dir, "network"))
        d->mounted_snapshot = kajo_files_network_snapshot_active_mounts();
    d->callback = callback;
    d->user_data = user_data;

    g_autoptr(GTask) task = g_task_new(NULL, cancellable, on_enumerate_task_completed, d);
    g_task_set_task_data(task, d, NULL);
    g_task_run_in_thread(task, enumerate_thread_cb);
}

/* ─── Async Recursive Subfolder Search ─── */

typedef struct {
    GFile                      *root_dir;
    char                       *query;
    gboolean                    show_hidden;
    guint                       max_results;
    KajoRecursiveSearchCallback callback;
    gpointer                    user_data;
    gboolean                    truncated;
} RecursiveSearchTaskData;

static void
recursive_search_task_data_free(RecursiveSearchTaskData *d)
{
    if (!d) return;
    g_clear_object(&d->root_dir);
    g_free(d->query);
    g_free(d);
}

typedef struct {
    GFile *dir;
    char  *rel_prefix; /* "" for root_dir, "sub/dir" for nested dirs */
} SearchQueueNode;

static void
search_queue_node_free(gpointer data)
{
    SearchQueueNode *n = data;
    if (!n) return;
    g_clear_object(&n->dir);
    g_free(n->rel_prefix);
    g_free(n);
}

static gboolean
archive_rel_should_skip(const char *rel_parent, gboolean show_hidden)
{
    if (!rel_parent || rel_parent[0] == '\0')
        return FALSE;
    g_auto(GStrv) parts = g_strsplit(rel_parent, "/", -1);
    for (int i = 0; parts && parts[i]; i++) {
        if (g_strcmp0(parts[i], ".git") == 0)
            return TRUE;
        if (!show_hidden && parts[i][0] == '.')
            return TRUE;
    }
    return FALSE;
}

static GPtrArray *
search_archive_recursive_sync(const char *archive_path,
                              const char *inner_path,
                              const char *query,
                              gboolean show_hidden,
                              guint max_results,
                              gboolean *out_truncated,
                              GCancellable *cancellable,
                              GError **error)
{
    ArchiveIndex *idx = archive_index_get(archive_path, cancellable, error);
    if (!idx)
        return NULL;

    GPtrArray *items = g_ptr_array_new_with_free_func(g_object_unref);
    g_autoptr(GHashTable) seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    gsize inner_len = inner_path ? strlen(inner_path) : 0;

    for (guint i = 0; i < idx->entries->len; i++) {
        if (g_cancellable_set_error_if_cancelled(cancellable, error)) {
            g_ptr_array_unref(items);
            archive_index_unref(idx);
            return NULL;
        }
        const ArchiveIndexEntry *e = g_ptr_array_index(idx->entries, i);
        const char *rel = e->norm;
        if (inner_len > 0) {
            if (strncmp(e->norm, inner_path, inner_len) != 0 || e->norm[inner_len] != '/')
                continue;
            rel = e->norm + inner_len + 1;
            if (rel[0] == '\0')
                continue;
        }

        const char *last_slash = strrchr(rel, '/');
        g_autofree char *rel_parent = last_slash ? g_strndup(rel, (gsize)(last_slash - rel)) : g_strdup("");
        const char *base = last_slash ? (last_slash + 1) : rel;
        if (base[0] == '\0' || archive_rel_should_skip(rel_parent, show_hidden))
            continue;
        if (g_strcmp0(base, ".git") == 0)
            continue;

        g_autofree char *key = g_strdup(rel);
        if (g_hash_table_contains(seen, key))
            continue;
        g_hash_table_add(seen, g_steal_pointer(&key));

        g_autofree char *full_inner = (inner_len > 0)
            ? g_strdup_printf("%s/%s", inner_path, rel)
            : g_strdup(rel);
        g_autofree char *uri = kajo_files_build_archive_uri(archive_path, full_inner);
        g_autoptr(GFile) child_file = g_file_new_for_uri(uri ? uri : "archive:///!/");
        g_autofree char *disp = g_utf8_make_valid(base, -1);
        g_autofree char *guessed_ct = e->is_dir ? NULL : g_content_type_guess(base, NULL, 0, NULL);
        const char *ctype = e->is_dir
            ? "inode/directory"
            : ((guessed_ct && guessed_ct[0] != '\0') ? guessed_ct : "application/octet-stream");

        g_autoptr(KajoFileItem) item = kajo_file_item_new_manual(
            child_file, base, disp, ctype,
            e->is_dir ? 0 : e->size,
            e->mtime, e->mode, e->is_dir, base[0] == '.'
        );
        if (e->is_symlink) {
            item->is_symlink = TRUE;
            if (e->symlink_target)
                item->symlink_target = g_strdup(e->symlink_target);
        }
        if (kajo_file_item_matches_filter(item, show_hidden, query)) {
            kajo_file_item_set_rel_path(item, rel_parent);
            g_ptr_array_add(items, g_object_ref(item));
            if (max_results > 0 && items->len >= max_results) {
                if (out_truncated)
                    *out_truncated = TRUE;
                break;
            }
        }
    }

    archive_index_unref(idx);
    return items;
}

static void
search_recursive_thread_cb(GTask *task,
                           gpointer source_object G_GNUC_UNUSED,
                           gpointer task_data,
                           GCancellable *cancellable)
{
    RecursiveSearchTaskData *d = task_data;
    GError *error = NULL;

    g_autofree char *root_uri = d->root_dir ? g_file_get_uri(d->root_dir) : NULL;
    g_autofree char *arch_path = NULL;
    g_autofree char *inner_path = NULL;
    if (root_uri && kajo_files_parse_archive_uri(root_uri, &arch_path, &inner_path)) {
        GPtrArray *arch_items = search_archive_recursive_sync(
            arch_path, inner_path, d->query, d->show_hidden, d->max_results,
            &d->truncated, cancellable, &error
        );
        if (!arch_items) {
            g_task_return_error(task, error);
            return;
        }
        g_task_return_pointer(task, arch_items, (GDestroyNotify)g_ptr_array_unref);
        return;
    }

    GPtrArray *results = g_ptr_array_new_with_free_func(g_object_unref);
    GQueue queue = G_QUEUE_INIT;

    SearchQueueNode *root_node = g_new0(SearchQueueNode, 1);
    root_node->dir = g_object_ref(d->root_dir);
    root_node->rel_prefix = g_strdup("");
    g_queue_push_tail(&queue, root_node);

    gboolean root_failed = FALSE;

    while (!g_queue_is_empty(&queue)) {
        if (g_cancellable_set_error_if_cancelled(cancellable, &error)) {
            g_queue_clear_full(&queue, search_queue_node_free);
            g_ptr_array_unref(results);
            g_task_return_error(task, error);
            return;
        }
        if (d->max_results > 0 && results->len >= d->max_results) {
            d->truncated = TRUE;
            break;
        }

        SearchQueueNode *node = g_queue_pop_head(&queue);
        gboolean is_root_node = (node->rel_prefix[0] == '\0');
        g_autoptr(GError) dir_err = NULL;
        g_autoptr(GFileEnumerator) enumerator = g_file_enumerate_children(
            node->dir,
            KAJO_ENUM_ATTRIBUTES,
            G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS,
            cancellable,
            &dir_err
        );

        if (!enumerator) {
            if (g_cancellable_is_cancelled(cancellable) ||
                g_error_matches(dir_err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
                search_queue_node_free(node);
                g_queue_clear_full(&queue, search_queue_node_free);
                g_ptr_array_unref(results);
                g_task_return_error(task, g_steal_pointer(&dir_err));
                return;
            }
            if (is_root_node) {
                error = g_steal_pointer(&dir_err);
                root_failed = TRUE;
                search_queue_node_free(node);
                break;
            }
            /* Skip unreadable nested subdirectories cleanly instead of aborting search */
            search_queue_node_free(node);
            continue;
        }

        while (!g_cancellable_set_error_if_cancelled(cancellable, &error)) {
            GFileInfo *info = g_file_enumerator_next_file(enumerator, cancellable, &error);
            if (error) {
                g_file_enumerator_close(enumerator, NULL, NULL);
                search_queue_node_free(node);
                g_queue_clear_full(&queue, search_queue_node_free);
                g_ptr_array_unref(results);
                g_task_return_error(task, error);
                return;
            }
            if (!info)
                break;

            g_autoptr(KajoFileItem) item = kajo_file_item_new_from_info(node->dir, info);
            g_object_unref(info);
            if (!item)
                continue;

            const char *nm = kajo_file_item_get_name(item);
            if (g_strcmp0(nm, ".git") == 0)
                continue;

            if (kajo_file_item_is_dir(item) && !kajo_file_item_is_symlink(item) &&
                (d->show_hidden || !kajo_file_item_is_hidden(item))) {
                GFile *child_dir = kajo_file_item_get_file(item);
                if (child_dir) {
                    SearchQueueNode *sub = g_new0(SearchQueueNode, 1);
                    sub->dir = g_object_ref(child_dir);
                    sub->rel_prefix = (node->rel_prefix[0] != '\0')
                        ? g_strdup_printf("%s/%s", node->rel_prefix, nm)
                        : g_strdup(nm);
                    g_queue_push_tail(&queue, sub);
                }
            }

            if (kajo_file_item_matches_filter(item, d->show_hidden, d->query)) {
                kajo_file_item_set_rel_path(item, node->rel_prefix);
                g_ptr_array_add(results, g_object_ref(item));
                if (d->max_results > 0 && results->len >= d->max_results) {
                    d->truncated = TRUE;
                    break;
                }
            }
        }

        g_file_enumerator_close(enumerator, NULL, NULL);
        search_queue_node_free(node);

        if (error) {
            g_queue_clear_full(&queue, search_queue_node_free);
            g_ptr_array_unref(results);
            g_task_return_error(task, error);
            return;
        }
        if (d->truncated)
            break;
    }

    g_queue_clear_full(&queue, search_queue_node_free);

    if (root_failed) {
        g_ptr_array_unref(results);
        g_task_return_error(task, error);
        return;
    }

    g_task_return_pointer(task, results, (GDestroyNotify)g_ptr_array_unref);
}

static void
on_recursive_search_completed(GObject *source G_GNUC_UNUSED,
                              GAsyncResult *res,
                              gpointer user_data)
{
    RecursiveSearchTaskData *d = user_data;
    GError *error = NULL;
    GPtrArray *items = g_task_propagate_pointer(G_TASK(res), &error);

    if (d->callback) {
        d->callback(items, d->truncated, error, d->user_data);
    } else if (items) {
        g_ptr_array_unref(items);
    }

    g_clear_error(&error);
    recursive_search_task_data_free(d);
}

void
kajo_files_search_recursive_async(GFile *root_dir,
                                  const char *query,
                                  gboolean show_hidden,
                                  guint max_results,
                                  GCancellable *cancellable,
                                  KajoRecursiveSearchCallback callback,
                                  gpointer user_data)
{
    g_return_if_fail(G_IS_FILE(root_dir));

    RecursiveSearchTaskData *d = g_new0(RecursiveSearchTaskData, 1);
    d->root_dir = g_object_ref(root_dir);
    d->query = g_strdup(query ? query : "");
    d->show_hidden = show_hidden;
    d->max_results = (max_results > 0) ? max_results : 2000;
    d->callback = callback;
    d->user_data = user_data;

    g_autoptr(GTask) task = g_task_new(NULL, cancellable, on_recursive_search_completed, d);
    g_task_set_task_data(task, d, NULL);
    g_task_run_in_thread(task, search_recursive_thread_cb);
}
