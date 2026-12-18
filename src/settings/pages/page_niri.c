#include "page_niri_private.h"

#include <math.h>

static const char *const NIRI_NS_IDS[N_NIRI_NAMESPACES] = {
    "kajo",
    "kajo-launcher",
    "kajo-notification",
    "kajo-osk",
    "kajo-osd"
};

static const char *const NIRI_NS_LABELS[] = {
    "kajo (Panel & Popovers)",
    "kajo-launcher (App Launcher)",
    "kajo-notification (Toasts)",
    "kajo-osk (Virtual Keyboard)",
    "kajo-osd (Volume / Brightness HUD)",
    NULL
};

typedef struct _SettingsPageNiriClass {
    GtkBoxClass parent_class;
} SettingsPageNiriClass;

G_DEFINE_TYPE(SettingsPageNiri, settings_page_niri, GTK_TYPE_BOX)

/* ─── 5-Tier Shader File Source Loader ─── */

static gchar *
load_shader_source(const char *category, const char *preset_id)
{
    if (!category || !preset_id || g_strcmp0(preset_id, "default") == 0)
        return NULL;

    g_autofree gchar *filename = g_strdup_printf("%s.frag", preset_id);
    g_autofree gchar *cwd = g_get_current_dir();

    gchar *candidates[5] = {
        g_build_filename(g_get_user_data_dir(), "kajo", "shaders", category, filename, NULL),
        g_build_filename("/usr/local/share/kajo/shaders", category, filename, NULL),
        g_build_filename("/usr/share/kajo/shaders", category, filename, NULL),
        g_build_filename(cwd, "data", "shaders", category, filename, NULL),
#ifdef KAJO_SOURCE_DIR
        g_build_filename(KAJO_SOURCE_DIR, "data", "shaders", category, filename, NULL),
#else
        NULL,
#endif
    };

    gchar *contents = NULL;
    for (guint i = 0; i < G_N_ELEMENTS(candidates); i++) {
        if (candidates[i] && !contents && g_file_test(candidates[i], G_FILE_TEST_EXISTS)) {
            g_file_get_contents(candidates[i], &contents, NULL, NULL);
        }
        g_free(candidates[i]);
    }

    return contents;
}

/* ─── String-Aware KDL Brace Matcher & Config Parsing Helpers ─── */

static const char *
find_matching_kdl_brace(const char *open_brace)
{
    if (!open_brace || *open_brace != '{')
        return NULL;

    int depth = 0;
    const char *p = open_brace;
    gboolean in_string = FALSE;
    gboolean raw_string = FALSE;

    while (*p) {
        if (in_string) {
            if (!raw_string && *p == '\\' && p[1] != '\0') {
                p += 2;
                continue;
            }
            if (*p == '"')
                in_string = FALSE;
            p++;
            continue;
        }

        if (*p == '/' && p[1] == '/') {
            while (*p && *p != '\n')
                p++;
            continue;
        }

        if (*p == '"') {
            in_string = TRUE;
            raw_string = (p > open_brace && p[-1] == 'r');
            p++;
            continue;
        }

        if (*p == '{') {
            depth++;
        } else if (*p == '}') {
            depth--;
            if (depth == 0)
                return p;
        }
        p++;
    }

    return NULL;
}

static void
parse_anim_subblock(const char         *anim_block,
                    const char         *subblock_name,
                    const ShaderPreset *presets,
                    guint               n_presets,
                    guint              *out_preset_idx,
                    int                *out_duration_ms,
                    guint              *out_curve_idx)
{
    if (!anim_block || !subblock_name)
        return;

    const char *p = strstr(anim_block, subblock_name);
    if (!p)
        return;

    const char *open_brace = strchr(p, '{');
    if (!open_brace)
        return;

    const char *close_brace = find_matching_kdl_brace(open_brace);
    if (!close_brace)
        return;

    g_autofree gchar *section = g_strndup(open_brace, (gsize)(close_brace - open_brace));

    if (out_duration_ms) {
        const char *dur = strstr(section, "duration-ms ");
        if (dur) {
            int val = (int)g_ascii_strtoll(dur + 12, NULL, 10);
            if (val >= 50 && val <= 2000)
                *out_duration_ms = val;
        }
    }

    if (out_curve_idx) {
        const char *crv = strstr(section, "curve \"");
        if (crv) {
            crv += 7;
            for (guint i = 0; i < N_CURVES; i++) {
                gsize len = strlen(PAGE_NIRI_CURVE_NAMES[i]);
                if (strncmp(crv, PAGE_NIRI_CURVE_NAMES[i], len) == 0 && crv[len] == '"') {
                    *out_curve_idx = i;
                    break;
                }
            }
        }
    }

    if (out_preset_idx) {
        *out_preset_idx = 0;
        const char *sh = strstr(section, "custom-shader");
        if (sh) {
            for (guint i = 1; i < n_presets; i++) {
                g_autofree gchar *tag_token = g_strdup_printf("kajo-shader: %s", presets[i].id);
                g_autofree gchar *frag_token = g_strdup_printf("/%s.frag", presets[i].id);
                if (strstr(sh, tag_token) || strstr(sh, frag_token)) {
                    *out_preset_idx = i;
                    break;
                }
            }
        }
    }
}

static void
reset_niri_defaults_in_memory(SettingsPageNiri *self)
{
    for (int i = 0; i < N_NIRI_NAMESPACES; i++) {
        self->ns_opacity[i] = 100;
        self->ns_xray[i]    = (i == 0);
    }
    self->gap_px            = 12;
    self->open_preset_idx   = 0;
    self->open_duration_ms  = 150;
    self->open_curve_idx    = 0;
    self->close_preset_idx  = 0;
    self->close_duration_ms = 200;
    self->close_curve_idx   = 2;
    self->resize_preset_idx = 0;

    self->overview_preset_idx       = 0;
    self->overview_mode_idx         = 0;
    self->overview_damping_ratio    = 0.62;
    self->overview_stiffness        = 380.0;
    self->overview_curve_idx        = 0;
    self->overview_duration_ms      = 260;
    self->overview_close_bounce_pct = 60;

    self->fx_cfg.border_px                  = 1;
    self->fx_cfg.glass_enabled              = TRUE;
    g_strlcpy(self->fx_cfg.glass_style, "frosted", sizeof(self->fx_cfg.glass_style));
    self->fx_cfg.glass_passes               = 3;
    self->fx_cfg.glass_offset               = 2.0;
    self->fx_cfg.glass_brightness_pct       = 90;
    self->fx_cfg.glass_saturation_pct       = 115;
    g_strlcpy(self->fx_cfg.glass_tint, "#141414", sizeof(self->fx_cfg.glass_tint));
    self->fx_cfg.glass_tint_alpha_pct       = 35;
    self->fx_cfg.glass_refraction_pct       = 45;
    self->fx_cfg.glass_dispersion_pct       = 25;
    self->fx_cfg.glass_bevel_px             = 14;
    self->fx_cfg.glass_specular_pct         = 55;
    self->fx_cfg.glass_grain_pct            = 35;
    self->fx_cfg.glass_flute_px             = 14;
    g_strlcpy(self->fx_cfg.glass_flute_axis, "vertical", sizeof(self->fx_cfg.glass_flute_axis));
    self->fx_cfg.shadow_enabled             = TRUE;
    self->fx_cfg.shadow_strength_pct        = 100;
    self->fx_cfg.shadow_unfocused_scale_pct = 60;
    self->fx_cfg.dim_enabled                = FALSE;
    self->fx_cfg.dim_opacity_pct            = 15;
    self->fx_cfg.dither_enabled             = TRUE;
    g_strlcpy(self->fx_cfg.color_filter, "none", sizeof(self->fx_cfg.color_filter));
    self->fx_cfg.color_filter_strength_pct  = 100;
    self->fx_cfg.night_light_temperature    = 4000;
    self->color_filter_idx                  = 0;
}

static void
load_existing_niri_config(SettingsPageNiri *self)
{
    reset_niri_defaults_in_memory(self);

    const gchar *cfg_dir = g_get_user_config_dir();

    /* 1. Read 40-layer-rules.kdl */
    g_autofree gchar *layer_path = g_build_filename(
        cfg_dir, "niri", "config.d", "40-layer-rules.kdl", NULL);
    g_autofree gchar *layer_contents = NULL;
    if (g_file_get_contents(layer_path, &layer_contents, NULL, NULL) && layer_contents) {
        for (int i = 0; i < N_NIRI_NAMESPACES; i++) {
            g_autofree gchar *needle = g_strdup_printf("namespace=\"%s\"", NIRI_NS_IDS[i]);
            const char *pos = strstr(layer_contents, needle);
            if (!pos)
                continue;

            const char *block_end = strstr(pos, "\n}");
            const char *op_pos = strstr(pos, "opacity ");
            if (op_pos && (!block_end || op_pos < block_end)) {
                double val = g_ascii_strtod(op_pos + 8, NULL);
                if (val > 0.0 && val <= 1.0)
                    self->ns_opacity[i] = (int)(val * 100.0 + 0.5);
            }
            const char *xray_pos = strstr(pos, "xray ");
            if (xray_pos && (!block_end || xray_pos < block_end))
                self->ns_xray[i] = g_str_has_prefix(xray_pos + 5, "true");
        }
    }

    /* 2. Read 00-kajo.kdl for gaps */
    g_autofree gchar *kajo_path = g_build_filename(
        cfg_dir, "niri", "config.d", "00-kajo.kdl", NULL);
    g_autofree gchar *kajo_contents = NULL;
    if (g_file_get_contents(kajo_path, &kajo_contents, NULL, NULL) && kajo_contents) {
        const char *gaps_pos = strstr(kajo_contents, "gaps ");
        if (gaps_pos) {
            int g = (int)g_ascii_strtoll(gaps_pos + 5, NULL, 10);
            if (g >= 0 && g <= 64)
                self->gap_px = g;
        }
    }

    /* 3. Read 30-layout-animations.kdl (or fallback to 00-kajo.kdl) for shader presets */
    g_autofree gchar *anim_path = g_build_filename(
        cfg_dir, "niri", "config.d", "30-layout-animations.kdl", NULL);
    g_autofree gchar *anim_contents = NULL;
    const char *anim_source = NULL;
    if (g_file_get_contents(anim_path, &anim_contents, NULL, NULL) && anim_contents) {
        anim_source = anim_contents;
    } else if (kajo_contents) {
        anim_source = kajo_contents;
    }

    if (anim_source) {
        const char *anim_block = strstr(anim_source, "animations {");
        if (anim_block) {
            parse_anim_subblock(anim_block, "window-open",
                                PAGE_NIRI_OPEN_PRESETS, N_OPEN_PRESETS,
                                &self->open_preset_idx,
                                &self->open_duration_ms,
                                &self->open_curve_idx);
            parse_anim_subblock(anim_block, "window-close",
                                PAGE_NIRI_CLOSE_PRESETS, N_CLOSE_PRESETS,
                                &self->close_preset_idx,
                                &self->close_duration_ms,
                                &self->close_curve_idx);
            parse_anim_subblock(anim_block, "window-resize",
                                PAGE_NIRI_RESIZE_PRESETS, N_RESIZE_PRESETS,
                                &self->resize_preset_idx,
                                NULL, NULL);
        }
    }

    /* 4. Read kajo-comp comp.toml & rules.toml (plus conf.d/ drop-ins) */
    gboolean use_kajo_comp = shell_compositor_is_kajo_comp();
    if (use_kajo_comp) {
        kajo_config_comp_read_layout_and_layers(
            NULL, &self->gap_px, NIRI_NS_IDS, self->ns_opacity, N_NIRI_NAMESPACES);
        kajo_config_comp_read_effects(
            NULL, &self->fx_cfg, NIRI_NS_IDS, self->ns_xray, N_NIRI_NAMESPACES);
    } else {
        /* Preserve Niri KDL values for gap_px, ns_opacity, ns_xray, and transition shaders;
         * only load comp.toml effects/overview defaults into fx_cfg. */
        kajo_config_comp_read_effects(NULL, &self->fx_cfg, NULL, NULL, 0);
    }
    self->color_filter_idx = page_niri_color_filter_index_from_id(self->fx_cfg.color_filter);

    if (use_kajo_comp) {
        /* Apply comp.toml [effects.transitions] when running kajo-comp */
        for (guint i = 0; i < N_OPEN_PRESETS; i++) {
            if (g_ascii_strcasecmp(PAGE_NIRI_OPEN_PRESETS[i].id, self->fx_cfg.open_preset) == 0) {
                self->open_preset_idx = i;
                break;
            }
        }
        if (self->fx_cfg.open_duration_ms >= 50 && self->fx_cfg.open_duration_ms <= 800)
            self->open_duration_ms = self->fx_cfg.open_duration_ms;
        for (guint i = 0; i < N_CURVES; i++) {
            if (g_ascii_strcasecmp(PAGE_NIRI_CURVE_NAMES[i], self->fx_cfg.open_curve) == 0) {
                self->open_curve_idx = i;
                break;
            }
        }
        for (guint i = 0; i < N_CLOSE_PRESETS; i++) {
            if (g_ascii_strcasecmp(PAGE_NIRI_CLOSE_PRESETS[i].id, self->fx_cfg.close_preset) == 0) {
                self->close_preset_idx = i;
                break;
            }
        }
        if (self->fx_cfg.close_duration_ms >= 50 && self->fx_cfg.close_duration_ms <= 800)
            self->close_duration_ms = self->fx_cfg.close_duration_ms;
        for (guint i = 0; i < N_CURVES; i++) {
            if (g_ascii_strcasecmp(PAGE_NIRI_CURVE_NAMES[i], self->fx_cfg.close_curve) == 0) {
                self->close_curve_idx = i;
                break;
            }
        }
        for (guint i = 0; i < N_RESIZE_PRESETS; i++) {
            if (g_ascii_strcasecmp(PAGE_NIRI_RESIZE_PRESETS[i].id, self->fx_cfg.resize_preset) == 0) {
                self->resize_preset_idx = i;
                break;
            }
        }
    }

    for (guint i = 0; i < N_OVERVIEW_PRESETS; i++) {
        if (g_ascii_strcasecmp(PAGE_NIRI_OVERVIEW_PRESETS[i].id, self->fx_cfg.overview_preset) == 0) {
            self->overview_preset_idx = i;
            break;
        }
    }
    for (guint i = 0; i < N_OVERVIEW_MODES; i++) {
        if (g_ascii_strcasecmp(PAGE_NIRI_OVERVIEW_MODE_IDS[i], self->fx_cfg.overview_mode) == 0) {
            self->overview_mode_idx = i;
            break;
        }
    }
    if (self->fx_cfg.overview_damping_ratio >= 0.35 && self->fx_cfg.overview_damping_ratio <= 1.30)
        self->overview_damping_ratio = self->fx_cfg.overview_damping_ratio;
    if (self->fx_cfg.overview_stiffness >= 150.0 && self->fx_cfg.overview_stiffness <= 900.0)
        self->overview_stiffness = self->fx_cfg.overview_stiffness;
    for (guint i = 0; i < N_OVERVIEW_CURVES; i++) {
        if (g_ascii_strcasecmp(PAGE_NIRI_OVERVIEW_CURVE_NAMES[i], self->fx_cfg.overview_curve) == 0) {
            self->overview_curve_idx = i;
            break;
        }
    }
    if (self->fx_cfg.overview_duration_ms >= 0 && self->fx_cfg.overview_duration_ms <= 2000)
        self->overview_duration_ms = self->fx_cfg.overview_duration_ms;
    self->overview_close_bounce_pct = CLAMP(self->fx_cfg.overview_close_bounce_pct, 0, 100);
}

/* ─── Non-Destructive KDL Animations Formatter ─── */

static gchar *
build_animations_kdl_block(SettingsPageNiri *self)
{
    GString *s = g_string_new("animations {\n");

    g_string_append(s,
        "    workspace-switch {\n"
        "        spring damping-ratio=0.80 stiffness=523 epsilon=0.0001\n"
        "    }\n");

    /* window-open */
    g_string_append_printf(s,
        "    window-open {\n"
        "        duration-ms %d\n"
        "        curve \"%s\"\n",
        self->open_duration_ms,
        PAGE_NIRI_CURVE_NAMES[self->open_curve_idx < N_CURVES ? self->open_curve_idx : 0]);
    if (self->open_preset_idx > 0 && self->open_preset_idx < N_OPEN_PRESETS) {
        const char *id = PAGE_NIRI_OPEN_PRESETS[self->open_preset_idx].id;
        g_autofree gchar *open_src = load_shader_source("open", id);
        if (open_src)
            g_string_append_printf(s, "        custom-shader r\"\n// kajo-shader: %s\n%s\"\n", id, open_src);
    }
    g_string_append(s, "    }\n");

    /* window-close */
    g_string_append_printf(s,
        "    window-close {\n"
        "        duration-ms %d\n"
        "        curve \"%s\"\n",
        self->close_duration_ms,
        PAGE_NIRI_CURVE_NAMES[self->close_curve_idx < N_CURVES ? self->close_curve_idx : 2]);
    if (self->close_preset_idx > 0 && self->close_preset_idx < N_CLOSE_PRESETS) {
        const char *id = PAGE_NIRI_CLOSE_PRESETS[self->close_preset_idx].id;
        g_autofree gchar *close_src = load_shader_source("close", id);
        if (close_src)
            g_string_append_printf(s, "        custom-shader r\"\n// kajo-shader: %s\n%s\"\n", id, close_src);
    }
    g_string_append(s, "    }\n");

    g_string_append(s,
        "    horizontal-view-movement {\n"
        "        spring damping-ratio=0.85 stiffness=423 epsilon=0.0001\n"
        "    }\n"
        "    window-movement {\n"
        "        spring damping-ratio=0.75 stiffness=323 epsilon=0.0001\n"
        "    }\n");

    /* window-resize */
    g_string_append(s,
        "    window-resize {\n"
        "        spring damping-ratio=0.85 stiffness=423 epsilon=0.0001\n");
    if (self->resize_preset_idx > 0 && self->resize_preset_idx < N_RESIZE_PRESETS) {
        const char *id = PAGE_NIRI_RESIZE_PRESETS[self->resize_preset_idx].id;
        g_autofree gchar *resize_src = load_shader_source("resize", id);
        if (resize_src)
            g_string_append_printf(s, "        custom-shader r\"\n// kajo-shader: %s\n%s\"\n", id, resize_src);
    }
    g_string_append(s, "    }\n");

    g_string_append(s,
        "    config-notification-open-close {\n"
        "        spring damping-ratio=0.65 stiffness=923 epsilon=0.001\n"
        "    }\n"
        "    screenshot-ui-open {\n"
        "        duration-ms 200\n"
        "        curve \"ease-out-quad\"\n"
        "    }\n");

    if (self->overview_mode_idx == 2) {
        g_string_append(s, "    overview-open-close {\n        off\n    }\n");
    } else if (self->overview_mode_idx == 1) {
        guint oc = self->overview_curve_idx < N_OVERVIEW_CURVES ? self->overview_curve_idx : 0;
        g_string_append_printf(s,
            "    overview-open-close {\n"
            "        duration-ms %d\n"
            "        curve \"%s\"\n"
            "    }\n",
            self->overview_duration_ms > 0 ? self->overview_duration_ms : 260,
            PAGE_NIRI_OVERVIEW_CURVE_NAMES[oc]);
    } else {
        char zeta_buf[32];
        g_ascii_formatd(zeta_buf, sizeof(zeta_buf), "%.2f", self->overview_damping_ratio);
        int stiff_i = (int)llround(self->overview_stiffness);
        if (stiff_i < 1)
            stiff_i = 1;
        g_string_append_printf(s,
            "    overview-open-close {\n"
            "        spring damping-ratio=%s stiffness=%d epsilon=0.0005\n"
            "    }\n",
            zeta_buf, stiff_i);
    }
    g_string_append(s, "}\n");

    return g_string_free(s, FALSE);
}

static void
save_animations_to_30_kdl(const gchar *dir, const gchar *anim_block_str)
{
    g_autofree gchar *anim_path = g_build_filename(dir, "30-layout-animations.kdl", NULL);
    g_autofree gchar *existing = NULL;

    if (g_file_get_contents(anim_path, &existing, NULL, NULL) && existing) {
        const char *start = strstr(existing, "animations {");
        if (start) {
            const char *open_brace = strchr(start, '{');
            const char *close_brace = find_matching_kdl_brace(open_brace);
            if (close_brace) {
                const char *end = close_brace + 1;
                if (*end == '\n')
                    end++;

                GString *merged = g_string_new_len(existing, (gssize)(start - existing));
                g_string_append(merged, anim_block_str);
                g_string_append(merged, end);
                g_file_set_contents(anim_path, merged->str, merged->len, NULL);
                g_string_free(merged, TRUE);
                return;
            }
        }

        g_autofree gchar *appended = g_strdup_printf("%s\n%s", existing, anim_block_str);
        g_file_set_contents(anim_path, appended, -1, NULL);
        return;
    }

    g_file_set_contents(anim_path, anim_block_str, -1, NULL);
}

/* ─── UI Sync & Telemetry ─── */

void
page_niri_update_subtitles_and_telemetry(SettingsPageNiri *self)
{
    if (!self)
        return;

    guint ns_idx = gtk_drop_down_get_selected(GTK_DROP_DOWN(self->combo_ns));
    if (ns_idx >= N_NIRI_NAMESPACES)
        ns_idx = 0;

    guint open_crv = self->open_curve_idx < N_CURVES ? self->open_curve_idx : 0;
    guint close_crv = self->close_curve_idx < N_CURVES ? self->close_curve_idx : 2;
    guint open_idx = self->open_preset_idx < N_OPEN_PRESETS ? self->open_preset_idx : 0;
    guint close_idx = self->close_preset_idx < N_CLOSE_PRESETS ? self->close_preset_idx : 0;
    guint resize_idx = self->resize_preset_idx < N_RESIZE_PRESETS ? self->resize_preset_idx : 0;

    if (self->row_open_shader) {
        g_autofree gchar *sub = g_strdup_printf("%dms • %s", self->open_duration_ms, PAGE_NIRI_CURVE_NAMES[open_crv]);
        boxed_row_set_subtitle(self->row_open_shader, sub);
    }
    if (self->row_close_shader) {
        g_autofree gchar *sub = g_strdup_printf("%dms • %s", self->close_duration_ms, PAGE_NIRI_CURVE_NAMES[close_crv]);
        boxed_row_set_subtitle(self->row_close_shader, sub);
    }
    if (self->row_overview_preset) {
        g_autofree gchar *ov_sub = NULL;
        if (self->overview_mode_idx == 2) {
            ov_sub = g_strdup("Instant 1-frame snap • animations disabled for overview");
        } else if (self->overview_mode_idx == 1) {
            guint oc = self->overview_curve_idx < N_OVERVIEW_CURVES ? self->overview_curve_idx : 0;
            ov_sub = g_strdup_printf("%dms • %s • close bounce %d%%",
                                     self->overview_duration_ms,
                                     PAGE_NIRI_OVERVIEW_CURVE_NAMES[oc],
                                     self->overview_close_bounce_pct);
        } else {
            ov_sub = g_strdup_printf("Spring (ζ=%.2f, k=%.0f) • close bounce %d%%",
                                     self->overview_damping_ratio,
                                     self->overview_stiffness,
                                     self->overview_close_bounce_pct);
        }
        boxed_row_set_subtitle(self->row_overview_preset, ov_sub);
    }

    guint cf_idx = self->color_filter_idx < N_COLOR_FILTERS ? self->color_filter_idx : 0;

    g_autofree gchar *c0 = g_strdup_printf("%s (%d%%)", NIRI_NS_IDS[ns_idx], self->ns_opacity[ns_idx]);
    g_autofree gchar *c1 = g_strdup_printf("%dPX", self->gap_px);
    g_autofree gchar *c2 = g_strdup_printf(
        "%s%s%s",
        self->fx_cfg.glass_enabled ? "GLASS " : "",
        self->fx_cfg.shadow_enabled ? "SHADOW " : "",
        self->fx_cfg.dither_enabled ? "DITHER" : (self->fx_cfg.dim_enabled ? "DIM" : "OFF"));
    g_strstrip(c2);
    if (c2[0] == '\0') {
        g_free(c2);
        c2 = g_strdup("OFF");
    }
    g_autofree gchar *cf_up = g_ascii_strup(PAGE_NIRI_COLOR_FILTER_IDS[cf_idx], -1);
    g_autofree gchar *c3 = (cf_idx == 2)
        ? g_strdup_printf("%s (%dK)", cf_up, self->fx_cfg.night_light_temperature)
        : g_strdup(cf_up);

    settings_page_set_counter(GTK_WIDGET(self), 0, "NAMESPACE", c0, "accent");
    settings_page_set_counter(GTK_WIDGET(self), 1, "GAPS", c1, NULL);
    settings_page_set_counter(GTK_WIDGET(self), 2, "EFFECTS", c2,
                              (self->fx_cfg.glass_enabled || self->fx_cfg.shadow_enabled) ? "accent" : NULL);
    settings_page_set_counter(GTK_WIDGET(self), 3, "COLOUR STAGE", c3,
                              cf_idx > 0 ? "accent" : NULL);

    gboolean has_glsl = (open_idx > 0 || close_idx > 0 || resize_idx > 0 || cf_idx > 0);
    settings_page_set_nav_badge(
        GTK_WIDGET(self), "niri", has_glsl ? "KFX" : "TOML", has_glsl ? "accent" : NULL);
}

static void
sync_niri_widgets_from_state(SettingsPageNiri *self)
{
    if (!self)
        return;

    guint ns_idx = gtk_drop_down_get_selected(GTK_DROP_DOWN(self->combo_ns));
    if (ns_idx >= N_NIRI_NAMESPACES)
        ns_idx = 0;

    self->syncing_ui = TRUE;
    gtk_range_set_value(GTK_RANGE(self->scale_op), self->ns_opacity[ns_idx]);
    gtk_switch_set_active(GTK_SWITCH(self->sw_xray), self->ns_xray[ns_idx]);
    gtk_range_set_value(GTK_RANGE(self->scale_gap), self->gap_px);
    if (self->scale_border_px)
        gtk_range_set_value(GTK_RANGE(self->scale_border_px), self->fx_cfg.border_px);

    page_niri_effects_sync_widgets(self);
    self->syncing_ui = FALSE;

    page_niri_update_subtitles_and_telemetry(self);
}

static void
save_and_reload_niri_config(SettingsPageNiri *self)
{
    guint active_idx = gtk_drop_down_get_selected(GTK_DROP_DOWN(self->combo_ns));
    if (active_idx >= N_NIRI_NAMESPACES)
        active_idx = 0;

    self->ns_opacity[active_idx] = (int)gtk_range_get_value(GTK_RANGE(self->scale_op));
    self->ns_xray[active_idx]    = gtk_switch_get_active(GTK_SWITCH(self->sw_xray));
    self->gap_px                 = (int)gtk_range_get_value(GTK_RANGE(self->scale_gap));

    page_niri_effects_collect_state(self);

    const gchar *xdg_config = g_get_user_config_dir();
    g_autofree gchar *dir = g_build_filename(xdg_config, "niri", "config.d", NULL);
    g_mkdir_with_parents(dir, 0755);

    /* 1. Write 40-layer-rules.kdl */
    g_autofree gchar *layer_path = g_build_filename(dir, "40-layer-rules.kdl", NULL);
    GString *layer_kdl = g_string_new(
        "// Layer Surface Rules (Managed by kajo-settings)\n");

    for (int i = 0; i < N_NIRI_NAMESPACES; i++) {
        char op_buf[32];
        g_ascii_formatd(op_buf, sizeof(op_buf), "%.2f", self->ns_opacity[i] / 100.0);
        g_string_append_printf(
            layer_kdl,
            "\nlayer-rule {\n"
            "    match namespace=\"%s\"\n"
            "    opacity %s\n\n"
            "    background-effect {\n"
            "        blur true\n"
            "        xray %s\n"
            "    }\n\n"
            "    popups {\n"
            "        opacity %s\n"
            "        background-effect {\n"
            "            blur true\n"
            "        }\n"
            "    }\n"
            "}\n",
            NIRI_NS_IDS[i],
            op_buf,
            self->ns_xray[i] ? "true" : "false",
            op_buf);
    }

    g_autoptr(GError) kdl_err = NULL;
    gboolean use_kajo_comp = shell_compositor_is_kajo_comp();
    gboolean kdl_ok = g_file_set_contents(layer_path, layer_kdl->str, layer_kdl->len, &kdl_err);
    g_string_free(layer_kdl, TRUE);
    if (!kdl_ok && !use_kajo_comp) {
        settings_page_set_dirty(GTK_WIDGET(self), TRUE);
        settings_page_set_live_status(GTK_WIDGET(self), "SAVE FAILED",
                                      kdl_err ? kdl_err->message : "Failed to save 40-layer-rules.kdl");
        return;
    }
    g_clear_error(&kdl_err);

    /* 2. Update 30-layout-animations.kdl */
    g_autofree gchar *anim_block_str = build_animations_kdl_block(self);
    save_animations_to_30_kdl(dir, anim_block_str);

    /* 3. Write 00-kajo.kdl */
    g_autofree gchar *kajo_path = g_build_filename(dir, "00-kajo.kdl", NULL);
    char active_op_buf[32];
    g_ascii_formatd(active_op_buf, sizeof(active_op_buf), "%.2f", self->ns_opacity[active_idx] / 100.0);

    g_autoptr(KajoThemeCfgRef) cfg = kajo_config_store_acquire_theme(NULL);
    const char *accent_hex = (cfg && cfg->accent_color && cfg->accent_color[0] != '\0')
        ? cfg->accent_color
        : "#0078d4";

    g_autofree gchar *kdl_content = g_strdup_printf(
        "// Managed by kajo-settings — DO NOT EDIT DIRECTLY\n\n"
        "layer-rule {\n"
        "    match namespace=\"%s\"\n"
        "    opacity %s\n"
        "    background-effect {\n"
        "        blur true\n"
        "        xray %s\n"
        "    }\n"
        "}\n\n"
        "layout {\n"
        "    gaps %d\n"
        "    focus-ring {\n"
        "        width 2\n"
        "        active-color \"%s\"\n"
        "    }\n"
        "}\n\n"
        "%s\n",
        NIRI_NS_IDS[active_idx],
        active_op_buf,
        self->ns_xray[active_idx] ? "true" : "false",
        self->gap_px,
        accent_hex,
        anim_block_str);

    if (!g_file_set_contents(kajo_path, kdl_content, -1, &kdl_err) && !use_kajo_comp) {
        settings_page_set_dirty(GTK_WIDGET(self), TRUE);
        settings_page_set_live_status(GTK_WIDGET(self), "SAVE FAILED",
                                      kdl_err ? kdl_err->message : "Failed to save 00-kajo.kdl");
        return;
    }

    /* 4. Patch kajo-comp comp.toml ([layout], [effects], [effects.transitions]) and rules.toml in one pass */
    guint op_i = self->open_preset_idx < N_OPEN_PRESETS ? self->open_preset_idx : 0;
    guint oc_i = self->open_curve_idx < N_CURVES ? self->open_curve_idx : 0;
    guint cp_i = self->close_preset_idx < N_CLOSE_PRESETS ? self->close_preset_idx : 0;
    guint cc_i = self->close_curve_idx < N_CURVES ? self->close_curve_idx : 2;
    guint rp_i = self->resize_preset_idx < N_RESIZE_PRESETS ? self->resize_preset_idx : 0;

    g_strlcpy(self->fx_cfg.open_preset, PAGE_NIRI_OPEN_PRESETS[op_i].id, sizeof(self->fx_cfg.open_preset));
    self->fx_cfg.open_duration_ms = self->open_duration_ms;
    g_strlcpy(self->fx_cfg.open_curve, PAGE_NIRI_CURVE_NAMES[oc_i], sizeof(self->fx_cfg.open_curve));
    g_strlcpy(self->fx_cfg.close_preset, PAGE_NIRI_CLOSE_PRESETS[cp_i].id, sizeof(self->fx_cfg.close_preset));
    self->fx_cfg.close_duration_ms = self->close_duration_ms;
    g_strlcpy(self->fx_cfg.close_curve, PAGE_NIRI_CURVE_NAMES[cc_i], sizeof(self->fx_cfg.close_curve));
    g_strlcpy(self->fx_cfg.resize_preset, PAGE_NIRI_RESIZE_PRESETS[rp_i].id, sizeof(self->fx_cfg.resize_preset));

    guint ovp_i = self->overview_preset_idx < N_OVERVIEW_PRESETS ? self->overview_preset_idx : 0;
    guint ovm_i = self->overview_mode_idx < N_OVERVIEW_MODES ? self->overview_mode_idx : 0;
    guint ovc_i = self->overview_curve_idx < N_OVERVIEW_CURVES ? self->overview_curve_idx : 0;
    g_strlcpy(self->fx_cfg.overview_preset, PAGE_NIRI_OVERVIEW_PRESETS[ovp_i].id, sizeof(self->fx_cfg.overview_preset));
    g_strlcpy(self->fx_cfg.overview_mode, PAGE_NIRI_OVERVIEW_MODE_IDS[ovm_i], sizeof(self->fx_cfg.overview_mode));
    self->fx_cfg.overview_damping_ratio    = self->overview_damping_ratio;
    self->fx_cfg.overview_stiffness        = self->overview_stiffness;
    g_strlcpy(self->fx_cfg.overview_curve, PAGE_NIRI_OVERVIEW_CURVE_NAMES[ovc_i], sizeof(self->fx_cfg.overview_curve));
    self->fx_cfg.overview_duration_ms      = self->overview_duration_ms;
    self->fx_cfg.overview_close_bounce_pct = self->overview_close_bounce_pct;

    g_autoptr(GError) comp_err = NULL;
    if (!kajo_config_comp_save_all(NULL, self->gap_px, &self->fx_cfg,
                                   NIRI_NS_IDS, self->ns_opacity, self->ns_xray,
                                   N_NIRI_NAMESPACES, &comp_err)) {
        settings_page_set_dirty(GTK_WIDGET(self), TRUE);
        settings_page_set_live_status(GTK_WIDGET(self), "SAVE FAILED",
                                      comp_err ? comp_err->message : "Failed to save compositor TOML");
        return;
    }

    shell_compositor_reload_config();

    page_niri_update_subtitles_and_telemetry(self);
    settings_page_set_dirty(GTK_WIDGET(self), FALSE);
}

/* ─── UI Signal Handlers (Layout & Layers) ─── */

static void
on_combo_ns_changed(GtkDropDown *dropdown, GParamSpec *pspec G_GNUC_UNUSED, gpointer user_data)
{
    SettingsPageNiri *self = (SettingsPageNiri *)user_data;
    if (self->syncing_ui)
        return;

    guint idx = gtk_drop_down_get_selected(dropdown);
    if (idx >= N_NIRI_NAMESPACES)
        idx = 0;

    self->syncing_ui = TRUE;
    gtk_range_set_value(GTK_RANGE(self->scale_op), self->ns_opacity[idx]);
    gtk_switch_set_active(GTK_SWITCH(self->sw_xray), self->ns_xray[idx]);
    self->syncing_ui = FALSE;

    page_niri_update_subtitles_and_telemetry(self);
}

static void
on_scale_op_changed(GtkRange *range, gpointer user_data)
{
    SettingsPageNiri *self = (SettingsPageNiri *)user_data;
    if (self->syncing_ui)
        return;

    guint idx = gtk_drop_down_get_selected(GTK_DROP_DOWN(self->combo_ns));
    if (idx < N_NIRI_NAMESPACES)
        self->ns_opacity[idx] = (int)gtk_range_get_value(range);

    page_niri_update_subtitles_and_telemetry(self);
    settings_page_set_dirty(GTK_WIDGET(self), TRUE);
}

static void
on_sw_xray_changed(GObject *obj G_GNUC_UNUSED, GParamSpec *pspec G_GNUC_UNUSED, gpointer user_data)
{
    SettingsPageNiri *self = (SettingsPageNiri *)user_data;
    if (self->syncing_ui)
        return;

    guint idx = gtk_drop_down_get_selected(GTK_DROP_DOWN(self->combo_ns));
    if (idx < N_NIRI_NAMESPACES)
        self->ns_xray[idx] = gtk_switch_get_active(GTK_SWITCH(self->sw_xray));

    settings_page_set_dirty(GTK_WIDGET(self), TRUE);
}

static void
on_scale_gap_changed(GtkRange *range, gpointer user_data)
{
    SettingsPageNiri *self = (SettingsPageNiri *)user_data;
    if (self->syncing_ui)
        return;

    self->gap_px = (int)gtk_range_get_value(range);
    page_niri_update_subtitles_and_telemetry(self);
    settings_page_set_dirty(GTK_WIDGET(self), TRUE);
}

static void
on_scale_border_px_changed(GtkRange *range, gpointer user_data)
{
    SettingsPageNiri *self = (SettingsPageNiri *)user_data;
    if (self->syncing_ui)
        return;
    self->fx_cfg.border_px = (int)gtk_range_get_value(range);
    settings_page_set_dirty(GTK_WIDGET(self), TRUE);
}

/* ─── Live Transition Preview Window (Open -> Resize -> Close) ─── */

typedef struct {
    GtkWindow *win;
    guint      resize_timer_id;
    guint      close_timer_id;
} PreviewWindowCtx;

static void
on_preview_window_destroy(GtkWidget *widget G_GNUC_UNUSED, gpointer user_data)
{
    PreviewWindowCtx *ctx = (PreviewWindowCtx *)user_data;
    if (!ctx)
        return;
    if (ctx->resize_timer_id > 0)
        g_source_remove(ctx->resize_timer_id);
    if (ctx->close_timer_id > 0)
        g_source_remove(ctx->close_timer_id);
    g_free(ctx);
}

static gboolean
on_preview_resize_timeout(gpointer user_data)
{
    PreviewWindowCtx *ctx = (PreviewWindowCtx *)user_data;
    ctx->resize_timer_id = 0;
    if (ctx->win && GTK_IS_WINDOW(ctx->win)) {
        gtk_window_set_default_size(ctx->win, 580, 340);
        gtk_widget_set_size_request(GTK_WIDGET(ctx->win), 580, 340);
    }
    return G_SOURCE_REMOVE;
}

static gboolean
on_preview_close_timeout(gpointer user_data)
{
    PreviewWindowCtx *ctx = (PreviewWindowCtx *)user_data;
    ctx->close_timer_id = 0;
    if (ctx->win && GTK_IS_WINDOW(ctx->win)) {
        gtk_window_close(ctx->win);
    }
    return G_SOURCE_REMOVE;
}

static gboolean
spawn_shader_preview_window(gpointer user_data)
{
    SettingsPageNiri *self = (SettingsPageNiri *)user_data;
    self->preview_spawn_timer_id = 0;

    GtkWidget *win = gtk_window_new();
    gtk_window_set_title(GTK_WINDOW(win), "KAJO SHADER PREVIEW");
    gtk_window_set_default_size(GTK_WINDOW(win), 420, 240);
    gtk_window_set_decorated(GTK_WINDOW(win), FALSE);
    gtk_widget_add_css_class(win, "shell-settings-window");

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_valign(vbox, GTK_ALIGN_CENTER);
    gtk_widget_set_halign(vbox, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_top(vbox, 24);
    gtk_widget_set_margin_bottom(vbox, 24);
    gtk_widget_set_margin_start(vbox, 24);
    gtk_widget_set_margin_end(vbox, 24);

    GtkWidget *title = gtk_label_new("✦ WINDOW TRANSITION TEST");
    gtk_widget_add_css_class(title, "settings-header-title");

    guint open_idx   = self->open_preset_idx < N_OPEN_PRESETS ? self->open_preset_idx : 0;
    guint resize_idx = self->resize_preset_idx < N_RESIZE_PRESETS ? self->resize_preset_idx : 0;
    guint close_idx  = self->close_preset_idx < N_CLOSE_PRESETS ? self->close_preset_idx : 0;

    g_autofree gchar *info_text = g_strdup_printf(
        "Open: %s (%dms)\nResize: %s\nClose: %s (%dms)",
        PAGE_NIRI_OPEN_PRESETS[open_idx].label, self->open_duration_ms,
        PAGE_NIRI_RESIZE_PRESETS[resize_idx].label,
        PAGE_NIRI_CLOSE_PRESETS[close_idx].label, self->close_duration_ms);
    GtkWidget *sub = gtk_label_new(info_text);
    gtk_label_set_justify(GTK_LABEL(sub), GTK_JUSTIFY_CENTER);

    gtk_box_append(GTK_BOX(vbox), title);
    gtk_box_append(GTK_BOX(vbox), sub);
    gtk_window_set_child(GTK_WINDOW(win), vbox);

    PreviewWindowCtx *ctx = g_new0(PreviewWindowCtx, 1);
    ctx->win = GTK_WINDOW(win);
    guint resize_delay_ms = (guint)MAX(self->open_duration_ms + 350, 750);
    guint close_delay_ms  = resize_delay_ms + 850;
    ctx->resize_timer_id = g_timeout_add(resize_delay_ms, on_preview_resize_timeout, ctx);
    ctx->close_timer_id  = g_timeout_add(close_delay_ms, on_preview_close_timeout, ctx);
    g_signal_connect(win, "destroy", G_CALLBACK(on_preview_window_destroy), ctx);

    gtk_window_present(GTK_WINDOW(win));
    return G_SOURCE_REMOVE;
}

static void
action_test_niri_transition(gpointer user_data)
{
    SettingsPageNiri *self = (SettingsPageNiri *)user_data;
    if (!self)
        return;

    save_and_reload_niri_config(self);

    g_clear_handle_id(&self->preview_spawn_timer_id, g_source_remove);
    self->preview_spawn_timer_id = g_timeout_add(120, spawn_shader_preview_window, self);
}

static void
action_revert_niri(gpointer user_data)
{
    SettingsPageNiri *self = (SettingsPageNiri *)user_data;
    if (!self)
        return;
    load_existing_niri_config(self);
    sync_niri_widgets_from_state(self);
    settings_page_set_dirty(GTK_WIDGET(self), FALSE);
}

static void
action_save_niri(gpointer user_data)
{
    SettingsPageNiri *self = (SettingsPageNiri *)user_data;
    if (!self)
        return;
    save_and_reload_niri_config(self);
}

static void
on_niri_page_mapped(GtkWidget *widget, gpointer user_data G_GNUC_UNUSED)
{
    page_niri_update_subtitles_and_telemetry((SettingsPageNiri *)widget);
}

static void
settings_page_niri_dispose(GObject *object)
{
    SettingsPageNiri *self = (SettingsPageNiri *)object;
    self->syncing_ui = TRUE;
    g_clear_handle_id(&self->preview_spawn_timer_id, g_source_remove);
    G_OBJECT_CLASS(settings_page_niri_parent_class)->dispose(object);
}

static void
settings_page_niri_init(SettingsPageNiri *self)
{
    reset_niri_defaults_in_memory(self);
    gtk_orientable_set_orientation(GTK_ORIENTABLE(self), GTK_ORIENTATION_VERTICAL);
    gtk_box_set_spacing(GTK_BOX(self), 10);
    gtk_widget_add_css_class(GTK_WIDGET(self), "settings-bento-canvas");
    gtk_widget_set_hexpand(GTK_WIDGET(self), TRUE);
    g_object_set_data(G_OBJECT(self), "is-bento-canvas", GINT_TO_POINTER(1));
}

static void
settings_page_niri_class_init(SettingsPageNiriClass *klass)
{
    GObjectClass *object_class = G_OBJECT_CLASS(klass);
    object_class->dispose = settings_page_niri_dispose;
}

static GtkWidget *
build_card_layer_layout(SettingsPageNiri *self)
{
    /* ─── Card 1: Layer Surface Rules & Layout ─── */
    GtkWidget *card_layer = create_section_card(
        SETTINGS_CARD_LEFT,
        "1. LAYER SURFACE RULES & LAYOUT",
        "rules.toml",
        "accent",
        NULL);

    self->combo_ns = create_string_dropdown(NIRI_NS_LABELS);
    gtk_box_append(GTK_BOX(card_layer), create_boxed_row(
        "🗔",
        "Target Layer Namespace",
        "Wayland layer-shell surface namespace",
        self->combo_ns));

    GtkWidget *w_op = create_scale_with_badge(20, 100, 1, 100, "%.0f%%", &self->scale_op, NULL);
    gtk_box_append(GTK_BOX(card_layer), create_boxed_row(
        "◐",
        "Surface Layer Opacity",
        "Whole-surface alpha (text + bg); keep 100% & use Theme opacity for crisp glass text",
        w_op));

    GtkWidget *w_gap = create_scale_with_badge(0, 32, 1, 12, "%.0fpx", &self->scale_gap, NULL);
    gtk_box_append(GTK_BOX(card_layer), create_boxed_row(
        "⊞",
        "Workspace Window Gaps",
        "Compositor [layout] gap_px in pixels",
        w_gap));

    GtkWidget *w_bpx = create_scale_with_badge(0, 4, 1, 1, "%.0fpx", &self->scale_border_px, NULL);
    gtk_box_append(GTK_BOX(card_layer), create_boxed_row(
        "▢",
        "Window Border Width",
        "Compositor [layout] border_px (0–4px, default 1px)",
        w_bpx));

    self->sw_xray = gtk_switch_new();
    gtk_box_append(GTK_BOX(card_layer), create_boxed_row(
        "✨",
        "Blur XRay (Wallpaper Through Blur)",
        "Sample desktop backdrop behind translucent surfaces",
        self->sw_xray));

    return card_layer;
}

GtkWidget *
build_page_niri(void)
{
    SettingsPageNiri *self = g_object_new(settings_page_niri_get_type(), NULL);
    load_existing_niri_config(self);

    GtkWidget *card_layer   = build_card_layer_layout(self);
    GtkWidget *card_fx      = page_niri_build_card_effects(self);
    settings_bento_add_pair(GTK_WIDGET(self), card_layer, card_fx);

    GtkWidget *card_shaders = page_niri_build_card_shaders(self);
    settings_bento_add_full(GTK_WIDGET(self), card_shaders);

    GtkWidget *card_overview = page_niri_build_card_overview(self);
    settings_bento_add_full(GTK_WIDGET(self), card_overview);

    sync_niri_widgets_from_state(self);
    settings_page_set_dirty(GTK_WIDGET(self), FALSE);

    g_signal_connect(self->combo_ns, "notify::selected", G_CALLBACK(on_combo_ns_changed), self);
    g_signal_connect(self->scale_op, "value-changed", G_CALLBACK(on_scale_op_changed), self);
    g_signal_connect(self->scale_gap, "value-changed", G_CALLBACK(on_scale_gap_changed), self);
    g_signal_connect(self->scale_border_px, "value-changed", G_CALLBACK(on_scale_border_px_changed), self);
    g_signal_connect(self->sw_xray, "notify::active", G_CALLBACK(on_sw_xray_changed), self);
    page_niri_effects_connect_signals(self);
    g_signal_connect(self, "map", G_CALLBACK(on_niri_page_mapped), NULL);

    settings_page_bind_actions(
        GTK_WIDGET(self),
        "▶ TEST TRANSITION",
        action_test_niri_transition,
        action_revert_niri,
        action_save_niri,
        self);

    return GTK_WIDGET(self);
}
