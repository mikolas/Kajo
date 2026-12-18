#include "mod_archive.h"
#include <archive.h>
#include <archive_entry.h>
#include <errno.h>
#include <fcntl.h>
#include <gio/gio.h>
#include <glib/gstdio.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static gboolean
has_Case_prefix(const gchar *str, const gchar *prefix)
{
    gsize plen = strlen(prefix);
    return g_ascii_strncasecmp(str, prefix, plen) == 0;
}

static gboolean
has_case_suffix(const gchar *str, const gchar *suffix)
{
    gsize slen = strlen(str);
    gsize xlen = strlen(suffix);
    if (slen < xlen) return FALSE;
    return g_ascii_strcasecmp(str + (slen - xlen), suffix) == 0;
}

/* --- Reference-counted NFO --- */

KajoModNfo *
kajo_mod_nfo_new(const gchar *name, const gchar *text)
{
    if (!text || *text == '\0')
        return NULL;
    KajoModNfo *nfo = g_new0(KajoModNfo, 1);
    g_atomic_ref_count_init(&nfo->ref_count);
    nfo->name = g_strdup(name ? name : "README");
    nfo->text = g_strdup(text);
    return nfo;
}

KajoModNfo *
kajo_mod_nfo_load_from_file(const gchar *path, const gchar *display_name)
{
    if (!path || !*path)
        return NULL;
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return NULL;

    guint8 *buf = g_malloc(KAJO_MOD_NFO_MAX_BYTES);
    size_t n = fread(buf, 1, KAJO_MOD_NFO_MAX_BYTES, fp);
    fclose(fp);

    if (n == 0) {
        g_free(buf);
        return NULL;
    }

    g_autofree gchar *utf8 = kajo_mod_text_to_utf8(buf, n);
    g_free(buf);
    if (!utf8 || *utf8 == '\0')
        return NULL;

    g_autofree gchar *base = display_name ? NULL : g_path_get_basename(path);
    return kajo_mod_nfo_new(display_name ? display_name : base, utf8);
}

KajoModNfo *
kajo_mod_nfo_ref(KajoModNfo *nfo)
{
    if (!nfo)
        return NULL;
    g_atomic_ref_count_inc(&nfo->ref_count);
    return nfo;
}

void
kajo_mod_nfo_unref(KajoModNfo *nfo)
{
    if (!nfo)
        return;
    if (g_atomic_ref_count_dec(&nfo->ref_count)) {
        g_free(nfo->name);
        g_free(nfo->text);
        g_free(nfo);
    }
}

/* --- Classification helpers --- */

gboolean
kajo_mod_path_is_archive(const gchar *path)
{
    if (!path || !*path) return FALSE;

    /* .vgz is a gzipped Sega VGM handled directly by libgme */
    if (has_case_suffix(path, ".vgz"))
        return FALSE;

    static const char *const k_arch_exts[] = {
        ".lha", ".lzh", ".lzx", ".zip", ".7z", ".tar", ".tgz", ".tar.gz",
        ".tar.xz", ".tar.bz2", ".gz"
    };
    for (gsize i = 0; i < G_N_ELEMENTS(k_arch_exts); i++) {
        if (has_case_suffix(path, k_arch_exts[i]))
            return TRUE;
    }

    /* Check file magic signature for extensionless or Amiga-named archives */
    FILE *fp = fopen(path, "rb");
    if (!fp) return FALSE;
    guint8 hdr[16] = { 0 };
    size_t n = fread(hdr, 1, sizeof(hdr), fp);
    fclose(fp);
    if (n < 7) return FALSE;

    /* ZIP: PK\x03\x04 */
    if (hdr[0] == 'P' && hdr[1] == 'K' && hdr[2] == 0x03 && hdr[3] == 0x04)
        return TRUE;
    /* 7z: 7z\xBC\xAF\x27\x1C */
    if (hdr[0] == '7' && hdr[1] == 'z' && hdr[2] == 0xBC && hdr[3] == 0xAF &&
        hdr[4] == 0x27 && hdr[5] == 0x1C)
        return TRUE;
    /* LHA / LZH: -lh0- .. -lh7-, -lzs-, -lz4-, -lhd- at offset 2 */
    if (hdr[2] == '-' && (hdr[3] == 'l' || hdr[3] == 'L') &&
        (hdr[4] == 'h' || hdr[4] == 'H' || hdr[4] == 'z' || hdr[4] == 'Z') &&
        hdr[6] == '-')
        return TRUE;
    /* Amiga LZX: "LZX" */
    if (hdr[0] == 'L' && hdr[1] == 'Z' && hdr[2] == 'X')
        return TRUE;

    return FALSE;
}

gboolean
kajo_mod_filename_is_companion(const gchar *filename)
{
    if (!filename || !*filename) return FALSE;
    g_autofree gchar *base = g_path_get_basename(filename);

    /* Amiga prefix conventions for external sample/instrument banks:
     * - TFMX: mdat.<song> + smpl.<song>
     * - Jason Page: jpn.<song> + smp.<song>
     * - Richard Joseph: rjp.<song> + smp.<song>
     * - Quartet / Sonix: qpa.<song> + smp.<song>, *.ins / ins.*
     */
    static const char *const k_comp_prefixes[] = {
        "smpl.", "smp.", "ins.", "sam."
    };
    for (gsize i = 0; i < G_N_ELEMENTS(k_comp_prefixes); i++) {
        if (has_Case_prefix(base, k_comp_prefixes[i]) && strlen(base) > strlen(k_comp_prefixes[i]))
            return TRUE;
    }

    static const char *const k_comp_suffixes[] = {
        ".smpl", ".smp", ".ins", ".str", ".sam", ".ss"
    };
    for (gsize i = 0; i < G_N_ELEMENTS(k_comp_suffixes); i++) {
        if (has_case_suffix(base, k_comp_suffixes[i]) && strlen(base) > strlen(k_comp_suffixes[i]))
            return TRUE;
    }

    return FALSE;
}

gboolean
kajo_mod_filename_is_nfo(const gchar *filename)
{
    if (!filename || !*filename) return FALSE;
    g_autofree gchar *base = g_path_get_basename(filename);

    static const char *const k_nfo_suffixes[] = {
        ".nfo", ".diz", ".txt", ".readme", ".doc", ".1st"
    };
    for (gsize i = 0; i < G_N_ELEMENTS(k_nfo_suffixes); i++) {
        if (has_case_suffix(base, k_nfo_suffixes[i]))
            return TRUE;
    }
    if (has_Case_prefix(base, "readme") ||
        g_ascii_strcasecmp(base, "file_id.diz") == 0)
        return TRUE;

    return FALSE;
}

static gboolean
filename_is_ignored_junk(const gchar *filename)
{
    if (!filename || !*filename) return TRUE;
    g_autofree gchar *base = g_path_get_basename(filename);
    if (base[0] == '.') return TRUE;
    if (has_case_suffix(base, ".info")) return TRUE; /* Amiga Workbench icon */
    return FALSE;
}

gchar *
kajo_mod_text_to_utf8(const guint8 *data, gsize len)
{
    if (!data || len == 0)
        return g_strdup("");

    if (g_utf8_validate((const gchar *)data, (gssize)len, NULL)) {
        return g_strndup((const gchar *)data, len);
    }

    /* Convert Amiga ISO-8859-1 / ASCII with control filtering to UTF-8 */
    GString *out = g_string_sized_new(len + 32);
    for (gsize i = 0; i < len; i++) {
        guint8 b = data[i];
        if (b == 0) break;
        if (b == '\r') continue;
        if (b == '\n' || b == '\t' || (b >= 0x20 && b <= 0x7E)) {
            g_string_append_c(out, (gchar)b);
        } else if (b >= 0xA0) {
            /* Latin-1 supplement codepoint U+00A0..U+00FF */
            g_string_append_unichar(out, (gunichar)b);
        } else {
            g_string_append_c(out, ' ');
        }
    }
    return g_string_free(out, FALSE);
}

static gchar *
sanitize_archive_relpath(const gchar *raw_path)
{
    if (!raw_path || !*raw_path) return NULL;
    g_auto(GStrv) parts = g_strsplit_set(raw_path, "/\\", -1);
    GPtrArray *safe = g_ptr_array_new();

    for (int i = 0; parts && parts[i] != NULL; i++) {
        const gchar *p = parts[i];
        if (!*p || g_strcmp0(p, ".") == 0 || g_strcmp0(p, "..") == 0)
            continue;
        g_ptr_array_add(safe, (gpointer)p);
    }
    if (safe->len == 0) {
        g_ptr_array_free(safe, TRUE);
        return NULL;
    }
    g_ptr_array_add(safe, NULL);
    gchar *joined = g_build_filenamev((gchar **)safe->pdata);
    g_ptr_array_free(safe, TRUE);
    return joined;
}

static gint
compare_paths_natural(gconstpointer a, gconstpointer b)
{
    const gchar *pa = *(const gchar *const *)a;
    const gchar *pb = *(const gchar *const *)b;
    g_autofree gchar *ka = g_utf8_collate_key_for_filename(pa ? pa : "", -1);
    g_autofree gchar *kb = g_utf8_collate_key_for_filename(pb ? pb : "", -1);
    return g_strcmp0(ka, kb);
}

static void
rmdir_recursive(const gchar *dir_path)
{
    if (!dir_path || !*dir_path) return;
    GDir *dir = g_dir_open(dir_path, 0, NULL);
    if (dir) {
        const gchar *name = NULL;
        while ((name = g_dir_read_name(dir)) != NULL) {
            g_autofree gchar *child = g_build_filename(dir_path, name, NULL);
            if (g_file_test(child, G_FILE_TEST_IS_SYMLINK)) {
                g_unlink(child);
            } else if (g_file_test(child, G_FILE_TEST_IS_DIR)) {
                rmdir_recursive(child);
            } else {
                g_unlink(child);
            }
        }
        g_dir_close(dir);
    }
    g_rmdir(dir_path);
}

static gchar *
resolve_cache_root_dir(void)
{
    const gchar *xdg_cache = g_getenv("XDG_CACHE_HOME");
    const gchar *base = (xdg_cache && *xdg_cache) ? xdg_cache : g_get_user_cache_dir();
    if (base && *base) {
        gchar *disk_root = g_build_filename(base, "kajo-mod", "archives", NULL);
        if (g_mkdir_with_parents(disk_root, 0700) == 0 &&
            g_access(disk_root, W_OK | X_OK) == 0) {
            return disk_root;
        }
        g_free(disk_root);
    }

    /* Fallback to runtime/tmp only if disk cache creation failed */
    const gchar *runtime_dir = g_get_user_runtime_dir();
    const gchar *fb_base = (runtime_dir && *runtime_dir) ? runtime_dir : g_get_tmp_dir();
    gchar *fb_root = g_build_filename(fb_base, "kajo-mod", "archives", NULL);
    g_mkdir_with_parents(fb_root, 0700);
    return fb_root;
}

static gchar *
create_extract_subdir(GError **error)
{
    g_autofree gchar *root = resolve_cache_root_dir();
    g_autofree gchar *prefix = g_strdup_printf("arch-%ld-XXXXXX", (long)getpid());
    g_autofree gchar *tmpl = g_build_filename(root, prefix, NULL);
    gchar *dir = g_mkdtemp_full(g_strdup(tmpl), 0700);
    if (!dir) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED,
                    "Failed to create archive extraction directory under %s", root);
    }
    return dir;
}

static KajoModNfo *
read_nfo_from_archive_entry(struct archive *a, const gchar *rel_path)
{
    GByteArray *raw = g_byte_array_new();
    guint8 buf[8192];
    la_ssize_t r;

    while (raw->len < KAJO_MOD_NFO_MAX_BYTES &&
           (r = archive_read_data(a, buf, MIN(sizeof(buf), KAJO_MOD_NFO_MAX_BYTES - raw->len))) > 0) {
        g_byte_array_append(raw, buf, (guint)r);
    }
    /* Skip any trailing bytes beyond the 1 MB NFO cap */
    if (raw->len >= KAJO_MOD_NFO_MAX_BYTES) {
        archive_read_data_skip(a);
    }

    KajoModNfo *nfo = NULL;
    if (raw->len > 0) {
        g_autofree gchar *base = g_path_get_basename(rel_path);
        g_autofree gchar *utf8 = kajo_mod_text_to_utf8(raw->data, raw->len);
        nfo = kajo_mod_nfo_new(base, utf8);
    }
    g_byte_array_unref(raw);
    return nfo;
}

/* --- Header-only archive scanner --- */

KajoModArchiveIndex *
kajo_mod_archive_scan(const gchar  *archive_path,
                      GCancellable *cancellable,
                      GError      **error)
{
    if (!archive_path || !g_file_test(archive_path, G_FILE_TEST_IS_REGULAR)) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
                    "Archive file not found: %s", archive_path ? archive_path : "(null)");
        return NULL;
    }

    if (g_cancellable_set_error_if_cancelled(cancellable, error))
        return NULL;

    struct archive *a = archive_read_new();
    archive_read_support_format_all(a);
    archive_read_support_filter_all(a);

    if (archive_read_open_filename(a, archive_path, 65536) != ARCHIVE_OK) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED,
                    "libarchive open failed: %s", archive_error_string(a));
        archive_read_free(a);
        return NULL;
    }

    KajoModArchiveIndex *idx = g_new0(KajoModArchiveIndex, 1);
    idx->archive_path = g_strdup(archive_path);
    idx->member_paths = g_ptr_array_new_with_free_func(g_free);

    struct archive_entry *entry = NULL;
    while (archive_read_next_header(a, &entry) == ARCHIVE_OK) {
        if (g_cancellable_set_error_if_cancelled(cancellable, error)) {
            archive_read_free(a);
            kajo_mod_archive_index_free(idx);
            return NULL;
        }

        mode_t ftype = archive_entry_filetype(entry);
        const char *raw_name = archive_entry_pathname(entry);
        if (ftype != AE_IFREG || !raw_name) {
            archive_read_data_skip(a);
            continue;
        }

        g_autofree gchar *rel = sanitize_archive_relpath(raw_name);
        if (!rel || filename_is_ignored_junk(rel)) {
            archive_read_data_skip(a);
            continue;
        }

        if (kajo_mod_filename_is_nfo(rel)) {
            if (!idx->nfo) {
                idx->nfo = read_nfo_from_archive_entry(a, rel);
            } else {
                archive_read_data_skip(a);
            }
            continue;
        }

        /* Skip all non-NFO entry payloads during header-only indexing */
        archive_read_data_skip(a);

        if (kajo_mod_filename_is_companion(rel))
            continue;

        g_ptr_array_add(idx->member_paths, g_steal_pointer(&rel));
    }

    archive_read_free(a);
    g_ptr_array_sort(idx->member_paths, compare_paths_natural);
    return idx;
}

void
kajo_mod_archive_index_free(KajoModArchiveIndex *idx)
{
    if (!idx) return;
    g_free(idx->archive_path);
    if (idx->member_paths)
        g_ptr_array_unref(idx->member_paths);
    if (idx->nfo)
        kajo_mod_nfo_unref(idx->nfo);
    g_free(idx);
}

/* --- Core extraction helper with per-entry & per-archive byte caps --- */

static gboolean
extract_archive_to_dir(const gchar  *archive_path,
                       const gchar  *extract_dir,
                       gsize         max_archive_bytes,
                       GCancellable *cancellable,
                       GPtrArray    *out_module_paths,
                       GPtrArray    *out_companion_paths,
                       KajoModNfo  **out_nfo,
                       gsize        *out_total_bytes,
                       GError      **error)
{
    if (out_total_bytes) *out_total_bytes = 0;

    struct archive *a = archive_read_new();
    archive_read_support_format_all(a);
    archive_read_support_filter_all(a);

    if (archive_read_open_filename(a, archive_path, 65536) != ARCHIVE_OK) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED,
                    "libarchive open failed: %s", archive_error_string(a));
        archive_read_free(a);
        return FALSE;
    }

    gsize archive_bytes = 0;
    KajoModNfo *nfo = NULL;
    gboolean ok = TRUE;
    struct archive_entry *entry = NULL;

    while (archive_read_next_header(a, &entry) == ARCHIVE_OK) {
        if (g_cancellable_set_error_if_cancelled(cancellable, error)) {
            ok = FALSE;
            break;
        }

        mode_t ftype = archive_entry_filetype(entry);
        const char *raw_name = archive_entry_pathname(entry);
        if (ftype != AE_IFREG || !raw_name) {
            archive_read_data_skip(a);
            continue;
        }

        g_autofree gchar *rel = sanitize_archive_relpath(raw_name);
        if (!rel) {
            archive_read_data_skip(a);
            continue;
        }

        g_autofree gchar *dest = g_build_filename(extract_dir, rel, NULL);
        g_autofree gchar *parent = g_path_get_dirname(dest);
        g_mkdir_with_parents(parent, 0700);

        FILE *out_fp = fopen(dest, "wb");
        if (!out_fp) {
            archive_read_data_skip(a);
            continue;
        }

        guint8 buf[16384];
        la_ssize_t r;
        gsize entry_written = 0;
        gboolean cap_exceeded = FALSE;
        while ((r = archive_read_data(a, buf, sizeof(buf))) > 0) {
            if (g_cancellable_set_error_if_cancelled(cancellable, error)) {
                ok = FALSE;
                break;
            }
            if (entry_written + (gsize)r > KAJO_MOD_ARCHIVE_MAX_ENTRY_BYTES) {
                gsize allow = KAJO_MOD_ARCHIVE_MAX_ENTRY_BYTES - entry_written;
                if (allow > 0 && fwrite(buf, 1, allow, out_fp) == allow) {
                    entry_written += allow;
                    archive_bytes += allow;
                }
                break;
            }
            if (max_archive_bytes > 0 && archive_bytes + (gsize)r > max_archive_bytes) {
                cap_exceeded = TRUE;
                break;
            }
            if (fwrite(buf, 1, (size_t)r, out_fp) != (size_t)r)
                break;
            entry_written += (gsize)r;
            archive_bytes += (gsize)r;
        }
        fclose(out_fp);

        if (!ok)
            break;

        if (cap_exceeded) {
            g_set_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE,
                        "Archive exceeds maximum extracted size (%zu bytes): %s",
                        max_archive_bytes, archive_path);
            ok = FALSE;
            break;
        }

        if (filename_is_ignored_junk(dest))
            continue;

        if (kajo_mod_filename_is_nfo(dest)) {
            if (out_nfo && !nfo) {
                nfo = kajo_mod_nfo_load_from_file(dest, NULL);
            }
            continue;
        }

        if (kajo_mod_filename_is_companion(dest)) {
            if (out_companion_paths)
                g_ptr_array_add(out_companion_paths, g_strdup(dest));
            continue;
        }

        if (out_module_paths)
            g_ptr_array_add(out_module_paths, g_strdup(dest));
    }

    archive_read_free(a);

    if (!ok) {
        g_clear_pointer(&nfo, kajo_mod_nfo_unref);
        return FALSE;
    }

    if (out_module_paths)
        g_ptr_array_sort(out_module_paths, compare_paths_natural);
    if (out_companion_paths)
        g_ptr_array_sort(out_companion_paths, compare_paths_natural);
    if (out_nfo)
        *out_nfo = nfo;
    else
        g_clear_pointer(&nfo, kajo_mod_nfo_unref);
    if (out_total_bytes)
        *out_total_bytes = archive_bytes;

    return TRUE;
}

KajoModArchive *
kajo_mod_archive_extract(const gchar *archive_path, GError **error)
{
    if (!archive_path || !g_file_test(archive_path, G_FILE_TEST_IS_REGULAR)) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
                    "Archive file not found: %s", archive_path ? archive_path : "(null)");
        return NULL;
    }

    gchar *extract_dir = create_extract_subdir(error);
    if (!extract_dir)
        return NULL;

    GPtrArray *module_paths    = g_ptr_array_new_with_free_func(g_free);
    GPtrArray *companion_paths = g_ptr_array_new_with_free_func(g_free);
    KajoModNfo *nfo            = NULL;
    gsize total_bytes          = 0;

    if (!extract_archive_to_dir(archive_path, extract_dir,
                                KAJO_MOD_ARCHIVE_MAX_ARCHIVE_BYTES,
                                NULL, module_paths, companion_paths,
                                &nfo, &total_bytes, error)) {
        g_ptr_array_unref(module_paths);
        g_ptr_array_unref(companion_paths);
        rmdir_recursive(extract_dir);
        g_free(extract_dir);
        return NULL;
    }

    KajoModArchive *res = g_new0(KajoModArchive, 1);
    res->archive_path    = g_strdup(archive_path);
    res->extract_dir     = extract_dir;
    res->module_paths    = module_paths;
    res->companion_paths = companion_paths;
    if (nfo) {
        res->nfo_name = g_strdup(nfo->name);
        res->nfo_text = g_strdup(nfo->text);
        kajo_mod_nfo_unref(nfo);
    }
    return res;
}

void
kajo_mod_archive_free(KajoModArchive *arch)
{
    if (!arch) return;
    if (arch->extract_dir) {
        rmdir_recursive(arch->extract_dir);
        g_free(arch->extract_dir);
    }
    if (arch->module_paths)
        g_ptr_array_unref(arch->module_paths);
    if (arch->companion_paths)
        g_ptr_array_unref(arch->companion_paths);
    g_free(arch->archive_path);
    g_free(arch->nfo_name);
    g_free(arch->nfo_text);
    g_free(arch);
}

/* --- Bounded disk-backed LRU archive cache --- */

struct _KajoModArchiveCacheEntry {
    gatomicrefcount ref_count;
    gchar          *archive_path;
    gchar          *extract_dir;
    gsize           total_bytes;
    guint           pin_count;
    gboolean        marked_for_removal;
    gboolean        in_cache;
    gint64          last_used_us;
};

static GMutex     s_cache_mutex;
static GPtrArray *s_cache_entries     = NULL; /* Element: KajoModArchiveCacheEntry * */
static gsize      s_cache_total_bytes = 0;
static gsize      s_cache_max_bytes   = KAJO_MOD_ARCHIVE_CACHE_DEFAULT_BYTES;
static guint      s_cache_max_entries = KAJO_MOD_ARCHIVE_CACHE_DEFAULT_COUNT;

static void
cache_entry_unref(KajoModArchiveCacheEntry *entry)
{
    if (!entry) return;
    if (g_atomic_ref_count_dec(&entry->ref_count)) {
        if (entry->extract_dir) {
            rmdir_recursive(entry->extract_dir);
            g_free(entry->extract_dir);
        }
        g_free(entry->archive_path);
        g_free(entry);
    }
}

static void
ensure_cache_init_locked(void)
{
    if (!s_cache_entries) {
        s_cache_entries = g_ptr_array_new();
    }
}

static KajoModArchiveCacheEntry *
find_cache_entry_locked(const gchar *archive_path, guint *out_idx)
{
    if (!s_cache_entries || !archive_path) return NULL;
    for (guint i = 0; i < s_cache_entries->len; i++) {
        KajoModArchiveCacheEntry *e = g_ptr_array_index(s_cache_entries, i);
        if (g_strcmp0(e->archive_path, archive_path) == 0) {
            if (out_idx) *out_idx = i;
            return e;
        }
    }
    return NULL;
}

/* Collects unpinned LRU victims into @victims so rmdir_recursive runs outside s_cache_mutex. */
static void
evict_lru_locked(gsize reserve_bytes, guint reserve_slots, GPtrArray *victims)
{
    if (!s_cache_entries) return;

    while ((s_cache_total_bytes + reserve_bytes > s_cache_max_bytes) ||
           (s_cache_entries->len + reserve_slots > s_cache_max_entries)) {
        gint victim_idx = -1;
        gint64 oldest_us = G_MAXINT64;

        for (guint i = 0; i < s_cache_entries->len; i++) {
            KajoModArchiveCacheEntry *e = g_ptr_array_index(s_cache_entries, i);
            if (e->pin_count > 0)
                continue;
            if (e->last_used_us < oldest_us) {
                oldest_us = e->last_used_us;
                victim_idx = (gint)i;
            }
        }

        if (victim_idx < 0)
            break; /* All remaining entries are pinned */

        KajoModArchiveCacheEntry *victim = g_ptr_array_index(s_cache_entries, (guint)victim_idx);
        g_ptr_array_remove_index_fast(s_cache_entries, (guint)victim_idx);
        victim->in_cache = FALSE;
        if (s_cache_total_bytes >= victim->total_bytes)
            s_cache_total_bytes -= victim->total_bytes;
        else
            s_cache_total_bytes = 0;
        g_ptr_array_add(victims, victim);
    }
}

static void
unref_victims(GPtrArray *victims)
{
    if (!victims) return;
    for (guint i = 0; i < victims->len; i++) {
        cache_entry_unref(g_ptr_array_index(victims, i));
    }
    g_ptr_array_unref(victims);
}

static gboolean
pid_is_alive(pid_t pid)
{
    if (pid <= 0) return FALSE;
    if (pid == getpid()) return TRUE;
    if (kill(pid, 0) == 0) return TRUE;
    return errno == EPERM;
}

void
kajo_mod_archive_cache_sweep_stale(void)
{
    g_autofree gchar *root = resolve_cache_root_dir();
    GDir *dir = g_dir_open(root, 0, NULL);
    if (!dir) return;

    const gchar *name = NULL;
    while ((name = g_dir_read_name(dir)) != NULL) {
        gboolean stale = FALSE;
        if (g_str_has_prefix(name, "arch-")) {
            char *endp = NULL;
            long pid = strtol(name + 5, &endp, 10);
            if (endp && *endp == '-' && pid > 0) {
                if (!pid_is_alive((pid_t)pid))
                    stale = TRUE;
            } else {
                stale = TRUE;
            }
        } else if (g_str_has_prefix(name, "kajo-mod-")) {
            stale = TRUE;
        }

        if (stale) {
            g_autofree gchar *child = g_build_filename(root, name, NULL);
            if (g_file_test(child, G_FILE_TEST_IS_DIR)) {
                rmdir_recursive(child);
            }
        }
    }
    g_dir_close(dir);
}

void
kajo_mod_archive_cache_set_limits(gsize max_bytes, guint max_entries)
{
    GPtrArray *victims = g_ptr_array_new();
    g_mutex_lock(&s_cache_mutex);
    ensure_cache_init_locked();
    s_cache_max_bytes   = max_bytes > 0 ? max_bytes : KAJO_MOD_ARCHIVE_CACHE_DEFAULT_BYTES;
    s_cache_max_entries = max_entries > 0 ? max_entries : KAJO_MOD_ARCHIVE_CACHE_DEFAULT_COUNT;
    evict_lru_locked(0, 0, victims);
    g_mutex_unlock(&s_cache_mutex);
    unref_victims(victims);
}

void
kajo_mod_archive_cache_get_stats(gsize *out_bytes, guint *out_entries)
{
    g_mutex_lock(&s_cache_mutex);
    if (out_bytes)   *out_bytes   = s_cache_total_bytes;
    if (out_entries) *out_entries = s_cache_entries ? s_cache_entries->len : 0;
    g_mutex_unlock(&s_cache_mutex);
}

void
kajo_mod_archive_cache_clear_unpinned(void)
{
    GPtrArray *victims = g_ptr_array_new();
    g_mutex_lock(&s_cache_mutex);
    if (s_cache_entries) {
        for (guint i = s_cache_entries->len; i > 0; i--) {
            KajoModArchiveCacheEntry *e = g_ptr_array_index(s_cache_entries, i - 1);
            if (e->pin_count == 0) {
                g_ptr_array_remove_index_fast(s_cache_entries, i - 1);
                e->in_cache = FALSE;
                if (s_cache_total_bytes >= e->total_bytes)
                    s_cache_total_bytes -= e->total_bytes;
                else
                    s_cache_total_bytes = 0;
                g_ptr_array_add(victims, e);
            }
        }
    }
    g_mutex_unlock(&s_cache_mutex);
    unref_victims(victims);
}

KajoModArchiveCacheEntry *
kajo_mod_archive_cache_acquire(const gchar  *archive_path,
                               GCancellable *cancellable,
                               GError      **error)
{
    if (!archive_path || !g_file_test(archive_path, G_FILE_TEST_IS_REGULAR)) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
                    "Archive file not found: %s", archive_path ? archive_path : "(null)");
        return NULL;
    }

    if (g_cancellable_set_error_if_cancelled(cancellable, error))
        return NULL;

    /* Fast path: cache hit */
    g_mutex_lock(&s_cache_mutex);
    ensure_cache_init_locked();
    KajoModArchiveCacheEntry *hit = find_cache_entry_locked(archive_path, NULL);
    if (hit && !hit->marked_for_removal &&
        hit->extract_dir && g_file_test(hit->extract_dir, G_FILE_TEST_IS_DIR)) {
        hit->pin_count++;
        hit->last_used_us = g_get_monotonic_time();
        g_atomic_ref_count_inc(&hit->ref_count);
        g_mutex_unlock(&s_cache_mutex);
        return hit;
    }
    gsize extract_cap = MIN(KAJO_MOD_ARCHIVE_MAX_ARCHIVE_BYTES, s_cache_max_bytes);
    g_mutex_unlock(&s_cache_mutex);

    /* Slow path: extract outside lock */
    gchar *extract_dir = create_extract_subdir(error);
    if (!extract_dir)
        return NULL;

    gsize total_bytes = 0;
    if (!extract_archive_to_dir(archive_path, extract_dir, extract_cap,
                                cancellable, NULL, NULL, NULL, &total_bytes, error)) {
        rmdir_recursive(extract_dir);
        g_free(extract_dir);
        return NULL;
    }

    GPtrArray *victims = g_ptr_array_new();
    KajoModArchiveCacheEntry *result = NULL;
    gchar *redundant_dir = NULL;

    g_mutex_lock(&s_cache_mutex);
    ensure_cache_init_locked();

    /* Re-check in case another thread extracted the same archive concurrently */
    guint existing_idx = 0;
    KajoModArchiveCacheEntry *existing = find_cache_entry_locked(archive_path, &existing_idx);
    if (existing && !existing->marked_for_removal &&
        existing->extract_dir && g_file_test(existing->extract_dir, G_FILE_TEST_IS_DIR)) {
        existing->pin_count++;
        existing->last_used_us = g_get_monotonic_time();
        g_atomic_ref_count_inc(&existing->ref_count);
        result = existing;
        redundant_dir = extract_dir;
    } else {
        /* If an old marked_for_removal or broken entry existed and is unpinned, drop it first */
        if (existing && existing->pin_count == 0) {
            g_ptr_array_remove_index_fast(s_cache_entries, existing_idx);
            existing->in_cache = FALSE;
            if (s_cache_total_bytes >= existing->total_bytes)
                s_cache_total_bytes -= existing->total_bytes;
            else
                s_cache_total_bytes = 0;
            g_ptr_array_add(victims, existing);
        }

        evict_lru_locked(total_bytes, 1, victims);

        if (s_cache_total_bytes + total_bytes > s_cache_max_bytes) {
            /* Even after evicting all unpinned entries, pinned entries leave no room */
            g_set_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE,
                        "Archive cache budget (%zu bytes) exhausted by pinned entries",
                        s_cache_max_bytes);
            redundant_dir = extract_dir;
        } else {
            KajoModArchiveCacheEntry *entry = g_new0(KajoModArchiveCacheEntry, 1);
            g_atomic_ref_count_init(&entry->ref_count); /* 1 ref owned by cache */
            entry->archive_path       = g_strdup(archive_path);
            entry->extract_dir        = extract_dir;
            entry->total_bytes        = total_bytes;
            entry->pin_count          = 1;
            entry->marked_for_removal = FALSE;
            entry->in_cache           = TRUE;
            entry->last_used_us       = g_get_monotonic_time();

            g_ptr_array_add(s_cache_entries, entry);
            s_cache_total_bytes += total_bytes;

            /* +1 ref owned by caller's pin */
            g_atomic_ref_count_inc(&entry->ref_count);
            result = entry;
        }
    }

    g_mutex_unlock(&s_cache_mutex);

    if (redundant_dir) {
        rmdir_recursive(redundant_dir);
        g_free(redundant_dir);
    }
    unref_victims(victims);
    return result;
}

void
kajo_mod_archive_cache_release(KajoModArchiveCacheEntry *entry)
{
    if (!entry) return;

    GPtrArray *victims = g_ptr_array_new();
    g_mutex_lock(&s_cache_mutex);
    if (entry->pin_count > 0)
        entry->pin_count--;
    entry->last_used_us = g_get_monotonic_time();

    if (entry->pin_count == 0 && entry->marked_for_removal && entry->in_cache && s_cache_entries) {
        guint idx = 0;
        if (g_ptr_array_find(s_cache_entries, entry, &idx)) {
            g_ptr_array_remove_index_fast(s_cache_entries, idx);
            entry->in_cache = FALSE;
            if (s_cache_total_bytes >= entry->total_bytes)
                s_cache_total_bytes -= entry->total_bytes;
            else
                s_cache_total_bytes = 0;
            g_ptr_array_add(victims, entry); /* Drop cache's ref */
        }
    } else if (entry->pin_count == 0) {
        evict_lru_locked(0, 0, victims);
    }
    g_mutex_unlock(&s_cache_mutex);

    unref_victims(victims);
    cache_entry_unref(entry); /* Drop caller's pin ref */
}

void
kajo_mod_archive_cache_drop(const gchar *archive_path)
{
    if (!archive_path || !*archive_path) return;

    GPtrArray *victims = g_ptr_array_new();
    g_mutex_lock(&s_cache_mutex);
    if (s_cache_entries) {
        for (guint i = s_cache_entries->len; i > 0; i--) {
            KajoModArchiveCacheEntry *e = g_ptr_array_index(s_cache_entries, i - 1);
            if (g_strcmp0(e->archive_path, archive_path) != 0)
                continue;
            e->marked_for_removal = TRUE;
            if (e->pin_count == 0) {
                g_ptr_array_remove_index_fast(s_cache_entries, i - 1);
                e->in_cache = FALSE;
                if (s_cache_total_bytes >= e->total_bytes)
                    s_cache_total_bytes -= e->total_bytes;
                else
                    s_cache_total_bytes = 0;
                g_ptr_array_add(victims, e);
            }
        }
    }
    g_mutex_unlock(&s_cache_mutex);
    unref_victims(victims);
}

const gchar *
kajo_mod_archive_cache_entry_get_extract_dir(const KajoModArchiveCacheEntry *entry)
{
    return entry ? entry->extract_dir : NULL;
}

gchar *
kajo_mod_archive_cache_entry_resolve(const KajoModArchiveCacheEntry *entry,
                                     const gchar                    *member_relpath)
{
    if (!entry || !entry->extract_dir || !member_relpath || !*member_relpath)
        return NULL;
    return g_build_filename(entry->extract_dir, member_relpath, NULL);
}
