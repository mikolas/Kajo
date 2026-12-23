#include "../kajo_config_schema.h"

static const KajoEnumMap k_mod_filter_map[] = {
    { "a500",   KAJO_MOD_FILTER_A500 },
    { "a1200",  KAJO_MOD_FILTER_A1200 },
    { "near",   KAJO_MOD_FILTER_NEAR },
    { "linear", KAJO_MOD_FILTER_LINEAR },
    { "lin",    KAJO_MOD_FILTER_LINEAR },
    { "sinc",   KAJO_MOD_FILTER_SINC },
    { NULL, 0 }
};

static const KajoEnumMap k_mod_led_map[] = {
    { "auto", KAJO_MOD_LED_AUTO },
    { "on",   KAJO_MOD_LED_ON },
    { "off",  KAJO_MOD_LED_OFF },
    { NULL, 0 }
};

static const KajoEnumMap k_mod_end_map[] = {
    { "next-sub", KAJO_MOD_END_NEXT_SUB },
    { "loop",     KAJO_MOD_END_LOOP },
    { "next-mod", KAJO_MOD_END_NEXT_MOD },
    { NULL, 0 }
};

static const KajoEnumMap k_mod_sid_map[] = {
    { "auto", KAJO_MOD_SID_AUTO },
    { "6581", KAJO_MOD_SID_6581 },
    { "8580", KAJO_MOD_SID_8580 },
    { NULL, 0 }
};

static const KajoEnumMap k_mod_ext_open_map[] = {
    { "append-play", KAJO_MOD_EXT_OPEN_APPEND_PLAY },
    { "replace",     KAJO_MOD_EXT_OPEN_REPLACE },
    { NULL, 0 }
};

static gint
normalize_uade_timeout(gint val, gint def_val G_GNUC_UNUSED)
{
    if (val == 0)
        return 0;
    return CLAMP(val, 60, 600);
}

static const KajoFieldSpec k_mod_fields[] = {
    {
        .section  = NULL,
        .key      = KAJO_CFG_KEY_MOD_FILTER_MODE,
        .type     = KAJO_FIELD_ENUM,
        .offset   = offsetof(KajoModCfg, filter_mode),
        .def.e    = KAJO_MOD_FILTER_A500,
        .enum_map = k_mod_filter_map,
    },
    {
        .section  = NULL,
        .key      = KAJO_CFG_KEY_MOD_LED_MODE,
        .type     = KAJO_FIELD_ENUM,
        .offset   = offsetof(KajoModCfg, led_mode),
        .def.e    = KAJO_MOD_LED_AUTO,
        .enum_map = k_mod_led_map,
    },
    {
        .section = NULL,
        .key     = KAJO_CFG_KEY_MOD_STEREO_SEP_PCT,
        .type    = KAJO_FIELD_INT,
        .offset  = offsetof(KajoModCfg, stereo_sep_pct),
        .def.i   = 70,
        .min_int = 0,
        .max_int = 100,
    },
    {
        .section  = NULL,
        .key      = KAJO_CFG_KEY_MOD_END_ACTION,
        .type     = KAJO_FIELD_ENUM,
        .offset   = offsetof(KajoModCfg, end_action),
        .def.e    = KAJO_MOD_END_NEXT_SUB,
        .enum_map = k_mod_end_map,
    },
    {
        .section  = NULL,
        .key      = KAJO_CFG_KEY_MOD_SID_MODEL,
        .type     = KAJO_FIELD_ENUM,
        .offset   = offsetof(KajoModCfg, sid_model),
        .def.e    = KAJO_MOD_SID_AUTO,
        .enum_map = k_mod_sid_map,
    },
    {
        .section       = NULL,
        .key           = KAJO_CFG_KEY_MOD_UADE_TIMEOUT_SEC,
        .type          = KAJO_FIELD_INT,
        .offset        = offsetof(KajoModCfg, uade_timeout_sec),
        .def.i         = 180,
        .normalize_int = normalize_uade_timeout,
    },
    {
        .section = NULL,
        .key     = KAJO_CFG_KEY_MOD_AUTO_EXTRACT,
        .type    = KAJO_FIELD_BOOL,
        .offset  = offsetof(KajoModCfg, auto_extract_archives),
        .def.b   = TRUE,
    },
    {
        .section = NULL,
        .key     = KAJO_CFG_KEY_MOD_HVSC_PATH,
        .type    = KAJO_FIELD_STRING,
        .offset  = offsetof(KajoModCfg, hvsc_path),
        .def.s   = "",
    },
    {
        .section  = NULL,
        .key      = KAJO_CFG_KEY_MOD_EXTERNAL_OPEN,
        .type     = KAJO_FIELD_ENUM,
        .offset   = offsetof(KajoModCfg, external_open_mode),
        .def.e    = KAJO_MOD_EXT_OPEN_APPEND_PLAY,
        .enum_map = k_mod_ext_open_map,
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
mod_init_custom_defaults(void *struct_ptr)
{
    KajoModCfg *cfg = (KajoModCfg *)struct_ptr;
    if (!cfg->library_roots)
        cfg->library_roots = g_ptr_array_new_with_free_func(g_free);
}

static void
mod_parse_custom_toml(void *struct_ptr, toml_datum_t root_table, gboolean is_overlay G_GNUC_UNUSED)
{
    KajoModCfg *cfg = (KajoModCfg *)struct_ptr;
    toml_datum_t lib_tab = toml_get(root_table, KAJO_CFG_SEC_MOD_LIBRARY);
    if (lib_tab.type != TOML_TABLE)
        return;

    toml_datum_t roots_d = toml_get(lib_tab, KAJO_CFG_KEY_MOD_LIBRARY_ROOTS);
    if (roots_d.type != TOML_ARRAY)
        return;

    GPtrArray *parsed = g_ptr_array_new_with_free_func(g_free);
    for (int i = 0; i < roots_d.u.arr.size; i++) {
        toml_datum_t elem = roots_d.u.arr.elem[i];
        if (elem.type == TOML_STRING && elem.u.s && elem.u.s[0] != '\0') {
            if (!string_array_contains(parsed, elem.u.s))
                g_ptr_array_add(parsed, g_strdup(elem.u.s));
        }
    }

    if (cfg->library_roots)
        g_ptr_array_free(cfg->library_roots, TRUE);
    cfg->library_roots = parsed;
}

static void
mod_write_custom_toml(const void *struct_ptr, GString *out)
{
    const KajoModCfg *cfg = (const KajoModCfg *)struct_ptr;
    g_string_append(out, "\n[" KAJO_CFG_SEC_MOD_LIBRARY "]\n");
    if (!cfg->library_roots || cfg->library_roots->len == 0) {
        g_string_append(out, KAJO_CFG_KEY_MOD_LIBRARY_ROOTS " = []\n");
        return;
    }
    g_string_append(out, KAJO_CFG_KEY_MOD_LIBRARY_ROOTS " = [\n");
    for (guint i = 0; i < cfg->library_roots->len; i++) {
        const char *path = (const char *)g_ptr_array_index(cfg->library_roots, i);
        if (!path || !*path)
            continue;
        g_string_append(out, "    ");
        kajo_toml_append_quoted_string(out, path);
        g_string_append(out, ",\n");
    }
    g_string_append(out, "]\n");
}

static void
mod_copy_custom_fields(void *dst_ptr, const void *src_ptr)
{
    KajoModCfg *dst = (KajoModCfg *)dst_ptr;
    const KajoModCfg *src = (const KajoModCfg *)src_ptr;
    dst->library_roots = clone_string_array(src->library_roots);
}

static gboolean
mod_equal_custom_fields(const void *a_ptr, const void *b_ptr)
{
    const KajoModCfg *a = (const KajoModCfg *)a_ptr;
    const KajoModCfg *b = (const KajoModCfg *)b_ptr;
    guint na = a->library_roots ? a->library_roots->len : 0;
    guint nb = b->library_roots ? b->library_roots->len : 0;
    if (na != nb)
        return FALSE;
    for (guint i = 0; i < na; i++) {
        const char *sa = (const char *)g_ptr_array_index(a->library_roots, i);
        const char *sb = (const char *)g_ptr_array_index(b->library_roots, i);
        if (g_strcmp0(sa, sb) != 0)
            return FALSE;
    }
    return TRUE;
}

static void
mod_free_custom_fields(void *struct_ptr)
{
    KajoModCfg *cfg = (KajoModCfg *)struct_ptr;
    if (cfg->library_roots) {
        g_ptr_array_free(cfg->library_roots, TRUE);
        cfg->library_roots = NULL;
    }
}

static const KajoDomainSchema k_mod_schema = {
    .domain               = KAJO_CONFIG_DOMAIN_MOD,
    .filename             = KAJO_CFG_FILE_MOD,
    .domain_table_name    = KAJO_CFG_DOMAIN_MOD,
    .struct_size          = sizeof(KajoModCfg),
    .fields               = k_mod_fields,
    .n_fields             = G_N_ELEMENTS(k_mod_fields),
    .init_custom_defaults = mod_init_custom_defaults,
    .parse_custom_toml    = mod_parse_custom_toml,
    .write_custom_toml    = mod_write_custom_toml,
    .copy_custom_fields   = mod_copy_custom_fields,
    .equal_custom_fields  = mod_equal_custom_fields,
    .free_custom_fields   = mod_free_custom_fields,
};

const KajoDomainSchema *
kajo_schema_get_mod(void)
{
    return &k_mod_schema;
}
