#ifndef KAJO_CONFIG_SCHEMA_H
#define KAJO_CONFIG_SCHEMA_H

#include "kajo_config_types.h"
#include "kajo_config_keys.h"
#include "../vendor/tomlc17/tomlc17.h"
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    KAJO_FIELD_BOOL = 0,
    KAJO_FIELD_INT,
    KAJO_FIELD_DOUBLE,
    KAJO_FIELD_STRING,
    KAJO_FIELD_HEX_COLOR,
    KAJO_FIELD_ENUM,
} KajoCfgFieldType;

typedef struct {
    const char *str;
    int         val;
} KajoEnumMap;

typedef struct {
    const char         *section;     /* NULL for top-level keys, or section name */
    const char         *key;         /* Key name from kajo_config_keys.h */
    KajoCfgFieldType    type;
    size_t              offset;      /* offsetof(DomainStruct, member) */
    union {
        gboolean    b;
        gint        i;
        gdouble     d;
        const char *s;
        gint        e;
    } def;
    gint                min_int;
    gint                max_int;
    gdouble             min_dbl;
    gdouble             max_dbl;
    const KajoEnumMap  *enum_map;    /* NULL-terminated { str, val } table */
    gint              (*normalize_int)(gint val, gint def_val);
} KajoFieldSpec;

typedef struct {
    KajoConfigDomain     domain;
    const char          *filename;           /* e.g. "shell.toml" */
    const char          *domain_table_name;  /* e.g. "shell" (for conf.d/ drop-ins) */
    size_t               struct_size;
    const KajoFieldSpec *fields;
    size_t               n_fields;
    void               (*init_custom_defaults)(void *struct_ptr);
    void               (*parse_custom_toml)(void *struct_ptr, toml_datum_t root_table, gboolean is_overlay);
    void               (*write_custom_toml)(const void *struct_ptr, GString *out);
    void               (*copy_custom_fields)(void *dst_ptr, const void *src_ptr);
    gboolean           (*equal_custom_fields)(const void *a_ptr, const void *b_ptr);
    void               (*free_custom_fields)(void *struct_ptr);
} KajoDomainSchema;

/* Individual domain schema getters */
const KajoDomainSchema *kajo_schema_get_theme(void);
const KajoDomainSchema *kajo_schema_get_shell(void);
const KajoDomainSchema *kajo_schema_get_ide(void);
const KajoDomainSchema *kajo_schema_get_files(void);
const KajoDomainSchema *kajo_schema_get_mod(void);
const KajoDomainSchema *kajo_schema_get_web(void);
const KajoDomainSchema *kajo_schema_get_amiga(void);
const KajoDomainSchema *kajo_schema_get_search(void);
const KajoDomainSchema *kajo_config_get_domain_schema(KajoConfigDomain domain);

/* Generic Schema Engine Operations */
void     kajo_cfg_domain_init_defaults(const KajoDomainSchema *schema, void *dst);
void     kajo_cfg_domain_clear(const KajoDomainSchema *schema, void *ptr);
void     kajo_cfg_domain_copy_into(const KajoDomainSchema *schema, void *dst, const void *src);

void    *kajo_cfg_domain_new_rc_default(const KajoDomainSchema *schema);
void    *kajo_cfg_domain_copy_rc(const KajoDomainSchema *schema, const void *src);
void     kajo_cfg_domain_unref_rc(const KajoDomainSchema *schema, const void *rc_ptr);

void     kajo_cfg_domain_apply_toml_table(const KajoDomainSchema *schema,
                                          void                   *dst,
                                          toml_datum_t            tab,
                                          gboolean                is_overlay,
                                          const char             *source_label);

gboolean kajo_cfg_domain_parse_toml_str(const KajoDomainSchema *schema,
                                        void                   *dst,
                                        const char             *toml_str,
                                        gssize                  len,
                                        gboolean                is_overlay,
                                        const char             *source_label);

gboolean kajo_cfg_domain_parse_toml_file(const KajoDomainSchema *schema,
                                         void                   *dst,
                                         const char             *filepath,
                                         gboolean                is_overlay);

gchar   *kajo_cfg_domain_serialize_toml(const KajoDomainSchema *schema,
                                        const void             *src);

gchar   *kajo_cfg_domain_patch_toml(const KajoDomainSchema *schema,
                                    const void             *old_base,
                                    const void             *new_draft,
                                    const char             *existing_toml);

gboolean kajo_cfg_domain_save_atomic(const KajoDomainSchema *schema,
                                     const void             *src,
                                     const char             *filepath,
                                     GError                **error);

gboolean kajo_cfg_domain_save_patched(const KajoDomainSchema *schema,
                                      const void             *old_base,
                                      const void             *new_draft,
                                      const char             *existing_toml,
                                      const char             *filepath,
                                      GError                **error);

gboolean kajo_cfg_domain_equal(const KajoDomainSchema *schema,
                               const void             *a,
                               const void             *b);

/* Resolves user configuration directory ($KAJO_CONFIG_DIR or $XDG_CONFIG_HOME/kajo) */
gchar   *kajo_config_resolve_user_dir(void);

/* Resolves shipped default asset path for a domain filename */
gchar   *kajo_config_find_default_file(const char *filename);

/* Shared helper to validate "#RRGGBB" hex strings */
gboolean kajo_config_is_valid_hex_color(const char *str);

/* Shared helper to append escaped TOML basic or literal strings */
void     kajo_toml_append_quoted_string(GString *out, const char *str);
void     kajo_toml_append_literal_or_quoted_string(GString *out, const char *str);

/* Shared helper to patch or insert a single scalar `key = rhs_val` inside `[section]` */
void     kajo_toml_patch_or_insert_scalar(GString    *doc,
                                          const char *section,
                                          const char *key,
                                          const char *rhs_val);

/* Compositor TOML read/patch helpers for comp.toml, rules.toml, and outputs.toml */
gboolean kajo_config_comp_read_layout_and_layers(const char        *config_dir,
                                                 int               *out_gap_px,
                                                 const char *const *ns_ids,
                                                 int               *inout_ns_opacity_pct,
                                                 size_t             n_ns);

gboolean kajo_config_comp_save_layout_and_layers(const char        *config_dir,
                                                 int                gap_px,
                                                 const char *const *ns_ids,
                                                 const int         *ns_opacity_pct,
                                                 size_t             n_ns,
                                                 GError           **error);

typedef struct {
    int      border_px;
    gboolean glass_enabled;
    char     glass_style[32];
    int      glass_passes;
    double   glass_offset;
    int      glass_brightness_pct;
    int      glass_saturation_pct;
    char     glass_tint[16];
    int      glass_tint_alpha_pct;
    int      glass_refraction_pct;
    int      glass_dispersion_pct;
    int      glass_bevel_px;
    int      glass_specular_pct;
    int      glass_grain_pct;
    int      glass_flute_px;
    char     glass_flute_axis[16];
    gboolean shadow_enabled;
    int      shadow_strength_pct;
    int      shadow_unfocused_scale_pct;
    gboolean dim_enabled;
    int      dim_opacity_pct;
    gboolean dither_enabled;
    char     color_filter[32];
    int      color_filter_strength_pct;
    int      night_light_temperature;
    char     open_preset[32];
    int      open_duration_ms;
    char     open_curve[32];
    char     close_preset[32];
    int      close_duration_ms;
    char     close_curve[32];
    char     resize_preset[32];

    char     overview_preset[32];        /* "spring-bounce" .. "instant" | "custom" */
    char     overview_mode[16];          /* "spring" | "curve" | "instant" */
    double   overview_damping_ratio;     /* 0.35..1.30 (default 0.62) */
    double   overview_stiffness;         /* 150..900 (default 380.0) */
    char     overview_curve[32];         /* "ease-out-back" | "ease-out-expo" | ... */
    int      overview_duration_ms;       /* 0..2000 (default 260) */
    int      overview_close_bounce_pct;  /* 0..100 (default 60) */
} KajoCompEffectsCfg;

gboolean kajo_config_comp_read_effects(const char         *config_dir,
                                       KajoCompEffectsCfg *out_fx,
                                       const char *const  *ns_ids,
                                       gboolean           *inout_ns_xray,
                                       size_t              n_ns);

gboolean kajo_config_comp_save_effects(const char               *config_dir,
                                       const KajoCompEffectsCfg *fx,
                                       const char *const        *ns_ids,
                                       const gboolean           *ns_xray,
                                       size_t                    n_ns,
                                       GError                  **error);

gboolean kajo_config_comp_save_all(const char               *config_dir,
                                   int                       gap_px,
                                   const KajoCompEffectsCfg *fx,
                                   const char *const        *ns_ids,
                                   const int                *ns_opacity_pct,
                                   const gboolean           *ns_xray,
                                   size_t                    n_ns,
                                   GError                  **error);

gboolean kajo_config_comp_save_inactive_border_color(const char *config_dir,
                                                     const char *hex_color,
                                                     GError    **error);

gboolean kajo_config_comp_save_glass_tint(const char *config_dir,
                                          const char *hex_color,
                                          GError    **error);

gboolean kajo_config_comp_save_output_rule(const char *config_dir,
                                           const char *out_name,
                                           const char *make_model,
                                           const char *mode_str,
                                           const char *scale_buf,
                                           const char *transform_str,
                                           const char *vrr_str,
                                           const char *hdr_str,
                                           int         hdr_peak_nits,
                                           GError    **error);

int      kajo_config_comp_read_sdr_white_nits(const char *config_dir);
gboolean kajo_config_comp_save_sdr_white_nits(const char *config_dir,
                                              int         sdr_white_nits,
                                              GError    **error);

typedef struct {
    char     xkb_layout[128];
    char     xkb_options[256];
    gboolean numlock_on_startup;
    int      repeat_rate;
    int      repeat_delay;

    gboolean touchpad_tap;
    gboolean touchpad_natural_scroll;
    gboolean touchpad_dwt;

    char     mouse_accel_profile[16];
    double   mouse_accel_speed;
    gboolean mouse_natural_scroll;
} KajoCompInputCfg;

void     kajo_config_comp_input_init_defaults(KajoCompInputCfg *out_input);
gboolean kajo_config_comp_read_input(const char       *config_dir,
                                     KajoCompInputCfg *out_input);
gboolean kajo_config_comp_save_input(const char             *config_dir,
                                     const KajoCompInputCfg *input,
                                     GError                **error);

#ifdef __cplusplus
}
#endif

#endif /* KAJO_CONFIG_SCHEMA_H */
