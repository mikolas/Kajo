#include "../kajo_config_schema.h"

static const KajoEnumMap k_files_view_map[] = {
    { "grid", KAJO_FILES_VIEW_GRID },
    { "list", KAJO_FILES_VIEW_LIST },
    { NULL, 0 }
};

static const KajoEnumMap k_files_sort_map[] = {
    { "name",     KAJO_FILES_SORT_NAME },
    { "size",     KAJO_FILES_SORT_SIZE },
    { "modified", KAJO_FILES_SORT_MODIFIED },
    { "type",     KAJO_FILES_SORT_TYPE },
    { NULL, 0 }
};

static const KajoFieldSpec k_files_fields[] = {
    {
        .section  = NULL,
        .key      = KAJO_CFG_KEY_FILES_VIEW_MODE,
        .type     = KAJO_FIELD_ENUM,
        .offset   = offsetof(KajoFilesCfg, view_mode),
        .def.e    = KAJO_FILES_VIEW_GRID,
        .enum_map = k_files_view_map,
    },
    {
        .section  = NULL,
        .key      = KAJO_CFG_KEY_FILES_SORT_FIELD,
        .type     = KAJO_FIELD_ENUM,
        .offset   = offsetof(KajoFilesCfg, sort_field),
        .def.e    = KAJO_FILES_SORT_NAME,
        .enum_map = k_files_sort_map,
    },
    {
        .section = NULL,
        .key     = KAJO_CFG_KEY_FILES_SORT_ASC,
        .type    = KAJO_FIELD_BOOL,
        .offset  = offsetof(KajoFilesCfg, sort_ascending),
        .def.b   = TRUE,
    },
    {
        .section = NULL,
        .key     = KAJO_CFG_KEY_FILES_FOLDERS_FIRST,
        .type    = KAJO_FIELD_BOOL,
        .offset  = offsetof(KajoFilesCfg, sort_folders_first),
        .def.b   = TRUE,
    },
    {
        .section = NULL,
        .key     = KAJO_CFG_KEY_FILES_SHOW_HIDDEN,
        .type    = KAJO_FIELD_BOOL,
        .offset  = offsetof(KajoFilesCfg, show_hidden),
        .def.b   = FALSE,
    },
    {
        .section = NULL,
        .key     = KAJO_CFG_KEY_FILES_SHOW_INSPECTOR,
        .type    = KAJO_FIELD_BOOL,
        .offset  = offsetof(KajoFilesCfg, show_inspector),
        .def.b   = TRUE,
    },
};

static GPtrArray *
clone_string_array(const GPtrArray *src)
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
string_array_contains(const GPtrArray *arr, const char *needle)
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

static void
files_init_custom_defaults(void *struct_ptr)
{
    KajoFilesCfg *cfg = (KajoFilesCfg *)struct_ptr;
    if (!cfg->pinned_folders)
        cfg->pinned_folders = g_ptr_array_new_with_free_func(g_free);
}

static void
files_parse_custom_toml(void *struct_ptr, toml_datum_t root_table, gboolean is_overlay G_GNUC_UNUSED)
{
    KajoFilesCfg *cfg = (KajoFilesCfg *)struct_ptr;
    toml_datum_t pinned_tab = toml_get(root_table, KAJO_CFG_SEC_FILES_PINNED);
    if (pinned_tab.type != TOML_TABLE)
        return;

    toml_datum_t folders_d = toml_get(pinned_tab, KAJO_CFG_KEY_FILES_PINNED_FOLDERS);
    if (folders_d.type != TOML_ARRAY)
        return;

    GPtrArray *parsed = g_ptr_array_new_with_free_func(g_free);
    for (int i = 0; i < folders_d.u.arr.size; i++) {
        toml_datum_t elem = folders_d.u.arr.elem[i];
        if (elem.type == TOML_STRING && elem.u.s && elem.u.s[0] != '\0') {
            if (!string_array_contains(parsed, elem.u.s))
                g_ptr_array_add(parsed, g_strdup(elem.u.s));
        }
    }

    if (cfg->pinned_folders)
        g_ptr_array_free(cfg->pinned_folders, TRUE);
    cfg->pinned_folders = parsed;
}

static void
files_write_custom_toml(const void *struct_ptr, GString *out)
{
    const KajoFilesCfg *cfg = (const KajoFilesCfg *)struct_ptr;
    g_string_append(out, "\n[" KAJO_CFG_SEC_FILES_PINNED "]\n");
    if (!cfg->pinned_folders || cfg->pinned_folders->len == 0) {
        g_string_append(out, KAJO_CFG_KEY_FILES_PINNED_FOLDERS " = []\n");
        return;
    }
    g_string_append(out, KAJO_CFG_KEY_FILES_PINNED_FOLDERS " = [\n");
    for (guint i = 0; i < cfg->pinned_folders->len; i++) {
        const char *uri = (const char *)g_ptr_array_index(cfg->pinned_folders, i);
        if (!uri || !*uri)
            continue;
        g_string_append(out, "    ");
        kajo_toml_append_quoted_string(out, uri);
        g_string_append(out, ",\n");
    }
    g_string_append(out, "]\n");
}

static void
files_copy_custom_fields(void *dst_ptr, const void *src_ptr)
{
    KajoFilesCfg *dst = (KajoFilesCfg *)dst_ptr;
    const KajoFilesCfg *src = (const KajoFilesCfg *)src_ptr;
    dst->pinned_folders = clone_string_array(src->pinned_folders);
}

static gboolean
files_equal_custom_fields(const void *a_ptr, const void *b_ptr)
{
    const KajoFilesCfg *a = (const KajoFilesCfg *)a_ptr;
    const KajoFilesCfg *b = (const KajoFilesCfg *)b_ptr;
    guint na = a->pinned_folders ? a->pinned_folders->len : 0;
    guint nb = b->pinned_folders ? b->pinned_folders->len : 0;
    if (na != nb)
        return FALSE;
    for (guint i = 0; i < na; i++) {
        const char *sa = (const char *)g_ptr_array_index(a->pinned_folders, i);
        const char *sb = (const char *)g_ptr_array_index(b->pinned_folders, i);
        if (g_strcmp0(sa, sb) != 0)
            return FALSE;
    }
    return TRUE;
}

static void
files_free_custom_fields(void *struct_ptr)
{
    KajoFilesCfg *cfg = (KajoFilesCfg *)struct_ptr;
    if (cfg->pinned_folders) {
        g_ptr_array_free(cfg->pinned_folders, TRUE);
        cfg->pinned_folders = NULL;
    }
}

static const KajoDomainSchema k_files_schema = {
    .domain               = KAJO_CONFIG_DOMAIN_FILES,
    .filename             = KAJO_CFG_FILE_FILES,
    .domain_table_name    = KAJO_CFG_DOMAIN_FILES,
    .struct_size          = sizeof(KajoFilesCfg),
    .fields               = k_files_fields,
    .n_fields             = G_N_ELEMENTS(k_files_fields),
    .init_custom_defaults = files_init_custom_defaults,
    .parse_custom_toml    = files_parse_custom_toml,
    .write_custom_toml    = files_write_custom_toml,
    .copy_custom_fields   = files_copy_custom_fields,
    .equal_custom_fields  = files_equal_custom_fields,
    .free_custom_fields   = files_free_custom_fields,
};

const KajoDomainSchema *
kajo_schema_get_files(void)
{
    return &k_files_schema;
}
