#include "../kajo_config_schema.h"

static const char *const k_default_roots[] = {
    "~/Documents",
    "~/Downloads",
    "~/Music",
    "~/Pictures",
    "~/Videos",
    "~/Desktop",
};

static const char *const k_default_excludes[] = {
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

static const KajoFieldSpec k_search_fields[] = {
    {
        .section = NULL,
        .key     = KAJO_CFG_KEY_SEARCH_ENABLED,
        .type    = KAJO_FIELD_BOOL,
        .offset  = offsetof(KajoSearchCfg, enabled),
        .def.b   = TRUE,
    },
    {
        .section = NULL,
        .key     = KAJO_CFG_KEY_SEARCH_MAX_WATCHES,
        .type    = KAJO_FIELD_INT,
        .offset  = offsetof(KajoSearchCfg, max_watches),
        .def.i   = 131072,
        .min_int = 4096,
        .max_int = 524288,
    },
    {
        .section = NULL,
        .key     = KAJO_CFG_KEY_SEARCH_INDEX_SID_STIL,
        .type    = KAJO_FIELD_BOOL,
        .offset  = offsetof(KajoSearchCfg, index_sid_stil),
        .def.b   = FALSE,
    },
};

static GPtrArray *
clone_str_array(const GPtrArray *src)
{
    GPtrArray *dst = g_ptr_array_new_with_free_func(g_free);
    if (!src)
        return dst;
    for (guint i = 0; i < src->len; i++) {
        const char *s = (const char *)g_ptr_array_index(src, i);
        if (s && *s)
            g_ptr_array_add(dst, g_strdup(s));
    }
    return dst;
}

static gboolean
str_array_contains(const GPtrArray *arr, const char *needle)
{
    if (!arr || !needle)
        return FALSE;
    for (guint i = 0; i < arr->len; i++) {
        const char *s = (const char *)g_ptr_array_index(arr, i);
        if (g_strcmp0(s, needle) == 0)
            return TRUE;
    }
    return FALSE;
}

static gboolean
str_array_equal(const GPtrArray *a, const GPtrArray *b)
{
    guint na = a ? a->len : 0;
    guint nb = b ? b->len : 0;
    if (na != nb)
        return FALSE;
    for (guint i = 0; i < na; i++) {
        const char *sa = (const char *)g_ptr_array_index(a, i);
        const char *sb = (const char *)g_ptr_array_index(b, i);
        if (g_strcmp0(sa, sb) != 0)
            return FALSE;
    }
    return TRUE;
}

static GPtrArray *
make_default_array(const char *const *items, gsize count)
{
    GPtrArray *arr = g_ptr_array_new_with_free_func(g_free);
    for (gsize i = 0; i < count; i++)
        g_ptr_array_add(arr, g_strdup(items[i]));
    return arr;
}

static void
search_init_custom_defaults(void *struct_ptr)
{
    KajoSearchCfg *cfg = (KajoSearchCfg *)struct_ptr;
    if (!cfg->roots)
        cfg->roots = make_default_array(k_default_roots, G_N_ELEMENTS(k_default_roots));
    if (!cfg->exclude_patterns)
        cfg->exclude_patterns = make_default_array(k_default_excludes, G_N_ELEMENTS(k_default_excludes));
}

static void
parse_string_array_key(toml_datum_t tab, const char *key, GPtrArray **target)
{
    toml_datum_t d = toml_get(tab, key);
    if (d.type != TOML_ARRAY)
        return;

    GPtrArray *parsed = g_ptr_array_new_with_free_func(g_free);
    for (int i = 0; i < d.u.arr.size; i++) {
        toml_datum_t elem = d.u.arr.elem[i];
        if (elem.type == TOML_STRING && elem.u.s && elem.u.s[0] != '\0') {
            if (!str_array_contains(parsed, elem.u.s))
                g_ptr_array_add(parsed, g_strdup(elem.u.s));
        }
    }
    if (*target)
        g_ptr_array_free(*target, TRUE);
    *target = parsed;
}

static void
search_parse_custom_toml(void *struct_ptr, toml_datum_t root_table, gboolean is_overlay G_GNUC_UNUSED)
{
    KajoSearchCfg *cfg = (KajoSearchCfg *)struct_ptr;
    toml_datum_t tab = toml_get(root_table, KAJO_CFG_DOMAIN_SEARCH);
    if (tab.type != TOML_TABLE)
        tab = root_table;

    parse_string_array_key(tab, KAJO_CFG_KEY_SEARCH_ROOTS, &cfg->roots);
    parse_string_array_key(tab, KAJO_CFG_KEY_SEARCH_EXCLUDES, &cfg->exclude_patterns);
}

static void
write_string_array_key(GString *out, const char *key, const GPtrArray *arr)
{
    if (!arr || arr->len == 0) {
        g_string_append_printf(out, "%s = []\n", key);
        return;
    }
    g_string_append_printf(out, "%s = [\n", key);
    for (guint i = 0; i < arr->len; i++) {
        const char *s = (const char *)g_ptr_array_index(arr, i);
        if (!s || !*s)
            continue;
        g_string_append(out, "    ");
        kajo_toml_append_quoted_string(out, s);
        g_string_append(out, ",\n");
    }
    g_string_append(out, "]\n");
}

static void
search_write_custom_toml(const void *struct_ptr, GString *out)
{
    const KajoSearchCfg *cfg = (const KajoSearchCfg *)struct_ptr;
    g_string_append_c(out, '\n');
    write_string_array_key(out, KAJO_CFG_KEY_SEARCH_ROOTS, cfg->roots);
    g_string_append_c(out, '\n');
    write_string_array_key(out, KAJO_CFG_KEY_SEARCH_EXCLUDES, cfg->exclude_patterns);
}

static void
search_copy_custom_fields(void *dst_ptr, const void *src_ptr)
{
    KajoSearchCfg *dst = (KajoSearchCfg *)dst_ptr;
    const KajoSearchCfg *src = (const KajoSearchCfg *)src_ptr;
    dst->roots = clone_str_array(src->roots);
    dst->exclude_patterns = clone_str_array(src->exclude_patterns);
}

static gboolean
search_equal_custom_fields(const void *a_ptr, const void *b_ptr)
{
    const KajoSearchCfg *a = (const KajoSearchCfg *)a_ptr;
    const KajoSearchCfg *b = (const KajoSearchCfg *)b_ptr;
    return str_array_equal(a->roots, b->roots) &&
           str_array_equal(a->exclude_patterns, b->exclude_patterns);
}

static void
search_free_custom_fields(void *struct_ptr)
{
    KajoSearchCfg *cfg = (KajoSearchCfg *)struct_ptr;
    if (cfg->roots) {
        g_ptr_array_free(cfg->roots, TRUE);
        cfg->roots = NULL;
    }
    if (cfg->exclude_patterns) {
        g_ptr_array_free(cfg->exclude_patterns, TRUE);
        cfg->exclude_patterns = NULL;
    }
}

static const KajoDomainSchema k_search_schema = {
    .domain               = KAJO_CONFIG_DOMAIN_SEARCH,
    .filename             = KAJO_CFG_FILE_SEARCH,
    .domain_table_name    = KAJO_CFG_DOMAIN_SEARCH,
    .struct_size          = sizeof(KajoSearchCfg),
    .fields               = k_search_fields,
    .n_fields             = G_N_ELEMENTS(k_search_fields),
    .init_custom_defaults = search_init_custom_defaults,
    .parse_custom_toml    = search_parse_custom_toml,
    .write_custom_toml    = search_write_custom_toml,
    .copy_custom_fields   = search_copy_custom_fields,
    .equal_custom_fields  = search_equal_custom_fields,
    .free_custom_fields   = search_free_custom_fields,
};

const KajoDomainSchema *
kajo_schema_get_search(void)
{
    return &k_search_schema;
}
