#include "index_private.h"

#include <string.h>

static const char *const k_hard_excludes[] = {
    ".git",
    "node_modules",
    "builddir",
    "build",
    "target",
    ".cache",
    ".local/share/Trash",
    ".wine",
    ".steam",
    "SteamLibrary",
    "*.tmp",
    "*.part",
    "*.crdownload",
};

char *
index_expand_path(const char *raw_path)
{
    if (!raw_path || !*raw_path)
        return NULL;

    g_autofree char *copy = g_strdup(raw_path);
    g_strstrip(copy);
    if (!*copy)
        return NULL;

    g_autofree char *expanded = NULL;
    if (copy[0] == '~' && (copy[1] == '/' || copy[1] == '\0')) {
        expanded = g_build_filename(g_get_home_dir(), copy + 1, NULL);
    } else {
        expanded = g_strdup(copy);
    }

    char *norm = g_canonicalize_filename(expanded, NULL);
    gsize len = strlen(norm);
    while (len > 1 && norm[len - 1] == '/') {
        norm[len - 1] = '\0';
        len--;
    }
    return norm;
}

char *
index_extract_ext(const char *name)
{
    if (!name || !*name || name[0] == '.')
        return g_strdup("");
    const char *dot = strrchr(name, '.');
    if (!dot || dot[1] == '\0')
        return g_strdup("");
    return g_utf8_strdown(dot + 1, -1);
}

GPtrArray *
index_load_dir_ignore_patterns(const char *dir_path)
{
    g_autofree char *ig_path = g_build_filename(dir_path, ".kajoignore", NULL);
    if (!g_file_test(ig_path, G_FILE_TEST_IS_REGULAR))
        return NULL;

    g_autofree char *contents = NULL;
    if (!g_file_get_contents(ig_path, &contents, NULL, NULL) || !contents)
        return NULL;

    GPtrArray *arr = g_ptr_array_new_with_free_func(g_free);
    g_auto(GStrv) lines = g_strsplit(contents, "\n", -1);
    for (int i = 0; lines && lines[i]; i++) {
        g_autofree char *ln = g_strdup(lines[i]);
        g_strstrip(ln);
        if (!*ln || ln[0] == '#')
            continue;
        g_ptr_array_add(arr, g_steal_pointer(&ln));
    }
    return arr;
}

static gboolean
match_pattern(const char *pattern, const char *name, const char *rel_path)
{
    if (!pattern || !*pattern)
        return FALSE;

    if (strchr(pattern, '*') || strchr(pattern, '?')) {
        if (name && g_pattern_match_simple(pattern, name))
            return TRUE;
        if (rel_path && g_pattern_match_simple(pattern, rel_path))
            return TRUE;
        return FALSE;
    }

    if (name && g_strcmp0(pattern, name) == 0)
        return TRUE;
    if (rel_path && (g_strcmp0(pattern, rel_path) == 0 || g_str_has_suffix(rel_path, pattern))) {
        /* Avoid false positives when pattern is e.g. ".cache" matching "my.cache" unless boundary matches */
        if (g_strcmp0(pattern, rel_path) == 0)
            return TRUE;
        gsize rlen = strlen(rel_path);
        gsize plen = strlen(pattern);
        if (rlen > plen && rel_path[rlen - plen - 1] == '/')
            return TRUE;
    }
    return FALSE;
}

gboolean
index_should_ignore(const KajoIndexDaemon *d,
                    const char            *name,
                    const char            *rel_path,
                    gboolean               is_dir G_GNUC_UNUSED,
                    const GPtrArray       *local_ignores)
{
    if (!name || !*name)
        return TRUE;
    if (g_strcmp0(name, ".") == 0 || g_strcmp0(name, "..") == 0)
        return TRUE;

    for (gsize i = 0; i < G_N_ELEMENTS(k_hard_excludes); i++) {
        if (match_pattern(k_hard_excludes[i], name, rel_path))
            return TRUE;
    }
    if (d && d->user_excludes) {
        for (guint i = 0; i < d->user_excludes->len; i++) {
            const char *pat = g_ptr_array_index(d->user_excludes, i);
            if (match_pattern(pat, name, rel_path))
                return TRUE;
        }
    }
    if (local_ignores) {
        for (guint i = 0; i < local_ignores->len; i++) {
            const char *pat = g_ptr_array_index(local_ignores, i);
            if (match_pattern(pat, name, rel_path))
                return TRUE;
        }
    }
    return FALSE;
}
