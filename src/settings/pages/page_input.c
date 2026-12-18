#include "../settings_common.h"
#include "../settings_pages.h"
#include "../../config/kajo_config_schema.h"
#include <math.h>
#include <string.h>

static const char *const XKB_QUICK_LAYOUT_IDS[] = {
    NULL, "us", "gb", "de", "fr", "es", "fi", "se", "no", "dk", "it", "pt", "pl", "ru", "jp", "kr"
};

static const char *const XKB_QUICK_LAYOUT_LABELS[] = {
    "+ Add…",
    "us (US)",
    "gb (UK)",
    "de (DE)",
    "fr (FR)",
    "es (ES)",
    "fi (FI)",
    "se (SE)",
    "no (NO)",
    "dk (DK)",
    "it (IT)",
    "pt (PT)",
    "pl (PL)",
    "ru (RU)",
    "jp (JP)",
    "kr (KR)",
    NULL
};

static const char *const XKB_OPT_PRESET_IDS[] = {
    "",
    "grp:alt_shift_toggle",
    "grp:win_space_toggle",
    "grp:ctrl_shift_toggle",
    "grp:caps_toggle",
    "grp:alt_caps_toggle",
    "grp:shifts_toggle",
};

static const char *const XKB_OPT_PRESET_LABELS[] = {
    "None (Default)",
    "Alt + Shift",
    "Super + Space",
    "Ctrl + Shift",
    "Caps Lock",
    "Alt + Caps Lock",
    "Both Shifts",
    "Custom (comp.toml)",
    NULL
};

#define XKB_OPT_CUSTOM_IDX ((guint)G_N_ELEMENTS(XKB_OPT_PRESET_IDS))

typedef struct _SettingsPageInput {
    GtkBox parent_instance;

    GtkWidget *card_keyboard;
    GtkWidget *entry_xkb_layout;
    GtkWidget *combo_add_layout;
    GtkWidget *combo_xkb_options;
    GtkWidget *scale_repeat_delay;
    GtkWidget *scale_repeat_rate;
    GtkWidget *sw_numlock;
    GtkWidget *entry_test_repeat;

    GtkWidget *card_touchpad;
    GtkWidget *sw_tp_tap;
    GtkWidget *sw_tp_natural_scroll;
    GtkWidget *sw_tp_dwt;

    GtkWidget *card_mouse;
    GtkWidget *seg_accel_profile;
    GtkWidget *scale_pointer_speed;
    GtkWidget *sw_mouse_natural_scroll;

    char       custom_xkb_options[256];
    gboolean   syncing_ui;
} SettingsPageInput;

typedef struct _SettingsPageInputClass {
    GtkBoxClass parent_class;
} SettingsPageInputClass;

G_DEFINE_TYPE(SettingsPageInput, settings_page_input, GTK_TYPE_BOX)

static gchar *
format_xkb_layout_badge(const char *raw)
{
    GString *out = g_string_new(NULL);
    if (raw && raw[0] != '\0') {
        g_auto(GStrv) parts = g_strsplit(raw, ",", -1);
        for (guint i = 0; parts && parts[i] != NULL; i++) {
            g_autofree gchar *tok = g_strstrip(g_strdup(parts[i]));
            if (!tok || tok[0] == '\0')
                continue;
            g_autofree gchar *up = g_ascii_strup(tok, -1);
            if (out->len > 0)
                g_string_append(out, ", ");
            g_string_append(out, up);
        }
    }
    if (out->len == 0)
        g_string_assign(out, "US");
    return g_string_free(out, FALSE);
}

static gchar *
format_touchpad_summary(gboolean tap, gboolean natural_scroll, gboolean dwt)
{
    if (tap && dwt)
        return g_strdup("TAP + DWT");
    if (tap)
        return g_strdup("TAP");
    if (dwt)
        return g_strdup("DWT");
    if (natural_scroll)
        return g_strdup("NAT SCROLL");
    return g_strdup("DISABLED");
}

static void
update_input_badges_and_telemetry(SettingsPageInput *self)
{
    if (!self)
        return;

    const char *raw_layout = gtk_editable_get_text(GTK_EDITABLE(self->entry_xkb_layout));
    g_autofree gchar *layout_badge = format_xkb_layout_badge(raw_layout);

    int delay_ms = (int)llround(gtk_range_get_value(GTK_RANGE(self->scale_repeat_delay)));
    int rate_cps = (int)llround(gtk_range_get_value(GTK_RANGE(self->scale_repeat_rate)));
    g_autofree gchar *repeat_str = g_strdup_printf("%d CPS / %dMS", rate_cps, delay_ms);

    gboolean tp_tap = gtk_switch_get_active(GTK_SWITCH(self->sw_tp_tap));
    gboolean tp_ns  = gtk_switch_get_active(GTK_SWITCH(self->sw_tp_natural_scroll));
    gboolean tp_dwt = gtk_switch_get_active(GTK_SWITCH(self->sw_tp_dwt));
    g_autofree gchar *tp_str = format_touchpad_summary(tp_tap, tp_ns, tp_dwt);

    gboolean is_adaptive = (segmented_group_get_selected(self->seg_accel_profile) == 1);
    const char *prof_up  = is_adaptive ? "ADAPTIVE" : "FLAT";
    double spd = gtk_range_get_value(GTK_RANGE(self->scale_pointer_speed));
    if (fabs(spd) < 0.005)
        spd = 0.0;
    char spd_buf[32];
    g_ascii_formatd(spd_buf, sizeof(spd_buf), "%.2f", spd);
    g_autofree gchar *ptr_str = g_strdup_printf("%s (%s)", prof_up, spd_buf);

    section_card_set_badge(self->card_keyboard, layout_badge, "accent");
    section_card_set_badge(self->card_touchpad, "LIBINPUT", (tp_tap || tp_dwt || tp_ns) ? "accent" : NULL);
    section_card_set_badge(self->card_mouse, prof_up, "accent");

    settings_page_set_counter(GTK_WIDGET(self), 0, "LAYOUT", layout_badge, "accent");
    settings_page_set_counter(GTK_WIDGET(self), 1, "REPEAT", repeat_str, NULL);
    settings_page_set_counter(GTK_WIDGET(self), 2, "TOUCHPAD", tp_str, NULL);
    settings_page_set_counter(GTK_WIDGET(self), 3, "POINTER", ptr_str, NULL);
}

static void
apply_input_cfg_to_ui(SettingsPageInput *self, const KajoCompInputCfg *cfg)
{
    if (!self || !cfg)
        return;

    self->syncing_ui = TRUE;

    gtk_editable_set_text(GTK_EDITABLE(self->entry_xkb_layout),
                          cfg->xkb_layout[0] ? cfg->xkb_layout : "us");
    gtk_drop_down_set_selected(GTK_DROP_DOWN(self->combo_add_layout), 0);

    guint opt_idx = XKB_OPT_CUSTOM_IDX;
    for (guint i = 0; i < G_N_ELEMENTS(XKB_OPT_PRESET_IDS); i++) {
        if (g_strcmp0(cfg->xkb_options, XKB_OPT_PRESET_IDS[i]) == 0) {
            opt_idx = i;
            break;
        }
    }
    if (opt_idx == XKB_OPT_CUSTOM_IDX)
        g_strlcpy(self->custom_xkb_options, cfg->xkb_options, sizeof(self->custom_xkb_options));
    else
        self->custom_xkb_options[0] = '\0';
    gtk_drop_down_set_selected(GTK_DROP_DOWN(self->combo_xkb_options), opt_idx);

    gtk_range_set_value(GTK_RANGE(self->scale_repeat_delay), CLAMP(cfg->repeat_delay, 50, 2000));
    gtk_range_set_value(GTK_RANGE(self->scale_repeat_rate), CLAMP(cfg->repeat_rate, 1, 200));
    gtk_switch_set_active(GTK_SWITCH(self->sw_numlock), cfg->numlock_on_startup);

    gtk_switch_set_active(GTK_SWITCH(self->sw_tp_tap), cfg->touchpad_tap);
    gtk_switch_set_active(GTK_SWITCH(self->sw_tp_natural_scroll), cfg->touchpad_natural_scroll);
    gtk_switch_set_active(GTK_SWITCH(self->sw_tp_dwt), cfg->touchpad_dwt);

    gboolean is_adaptive = (g_ascii_strcasecmp(cfg->mouse_accel_profile, "adaptive") == 0);
    segmented_group_set_selected(self->seg_accel_profile, is_adaptive ? 1 : 0);
    gtk_range_set_value(GTK_RANGE(self->scale_pointer_speed), CLAMP(cfg->mouse_accel_speed, -1.0, 1.0));
    gtk_switch_set_active(GTK_SWITCH(self->sw_mouse_natural_scroll), cfg->mouse_natural_scroll);

    self->syncing_ui = FALSE;
    update_input_badges_and_telemetry(self);
}

static void
load_input_ui_from_config(SettingsPageInput *self)
{
    if (!self)
        return;

    KajoCompInputCfg cfg;
    kajo_config_comp_read_input(NULL, &cfg);
    apply_input_cfg_to_ui(self, &cfg);
    settings_page_set_dirty(GTK_WIDGET(self), FALSE);
}

static void
collect_input_cfg_from_ui(SettingsPageInput *self, KajoCompInputCfg *out_cfg)
{
    kajo_config_comp_input_init_defaults(out_cfg);

    g_autofree gchar *layout_str = g_strstrip(g_strdup(gtk_editable_get_text(GTK_EDITABLE(self->entry_xkb_layout))));
    g_strlcpy(out_cfg->xkb_layout,
              (layout_str && layout_str[0] != '\0') ? layout_str : "us",
              sizeof(out_cfg->xkb_layout));

    guint opt_idx = gtk_drop_down_get_selected(GTK_DROP_DOWN(self->combo_xkb_options));
    if (opt_idx < G_N_ELEMENTS(XKB_OPT_PRESET_IDS))
        g_strlcpy(out_cfg->xkb_options, XKB_OPT_PRESET_IDS[opt_idx], sizeof(out_cfg->xkb_options));
    else
        g_strlcpy(out_cfg->xkb_options, self->custom_xkb_options, sizeof(out_cfg->xkb_options));

    out_cfg->numlock_on_startup = gtk_switch_get_active(GTK_SWITCH(self->sw_numlock));
    out_cfg->repeat_rate        = CLAMP((int)llround(gtk_range_get_value(GTK_RANGE(self->scale_repeat_rate))), 1, 200);
    out_cfg->repeat_delay       = CLAMP((int)llround(gtk_range_get_value(GTK_RANGE(self->scale_repeat_delay))), 50, 2000);

    out_cfg->touchpad_tap            = gtk_switch_get_active(GTK_SWITCH(self->sw_tp_tap));
    out_cfg->touchpad_natural_scroll = gtk_switch_get_active(GTK_SWITCH(self->sw_tp_natural_scroll));
    out_cfg->touchpad_dwt            = gtk_switch_get_active(GTK_SWITCH(self->sw_tp_dwt));

    gboolean is_adaptive = (segmented_group_get_selected(self->seg_accel_profile) == 1);
    g_strlcpy(out_cfg->mouse_accel_profile, is_adaptive ? "adaptive" : "flat",
              sizeof(out_cfg->mouse_accel_profile));
    double spd = CLAMP(gtk_range_get_value(GTK_RANGE(self->scale_pointer_speed)), -1.0, 1.0);
    out_cfg->mouse_accel_speed    = (fabs(spd) < 0.005) ? 0.0 : spd;
    out_cfg->mouse_natural_scroll = gtk_switch_get_active(GTK_SWITCH(self->sw_mouse_natural_scroll));
}

static void
mark_input_changed(SettingsPageInput *self)
{
    if (!self || self->syncing_ui)
        return;
    update_input_badges_and_telemetry(self);
    settings_page_set_dirty(GTK_WIDGET(self), TRUE);
}

static void
on_input_entry_changed(GtkEditable *editable G_GNUC_UNUSED, gpointer user_data)
{
    mark_input_changed((SettingsPageInput *)user_data);
}

static void
on_input_add_layout_selected(GObject *obj, GParamSpec *pspec G_GNUC_UNUSED, gpointer user_data)
{
    SettingsPageInput *self = (SettingsPageInput *)user_data;
    if (!self || self->syncing_ui)
        return;

    guint idx = gtk_drop_down_get_selected(GTK_DROP_DOWN(obj));
    if (idx == 0 || idx >= G_N_ELEMENTS(XKB_QUICK_LAYOUT_IDS) || !XKB_QUICK_LAYOUT_IDS[idx])
        return;

    const char *code = XKB_QUICK_LAYOUT_IDS[idx];
    g_autofree gchar *cur = g_strstrip(g_strdup(gtk_editable_get_text(GTK_EDITABLE(self->entry_xkb_layout))));

    gboolean already_present = FALSE;
    if (cur && cur[0] != '\0') {
        g_auto(GStrv) parts = g_strsplit(cur, ",", -1);
        for (guint i = 0; parts && parts[i] != NULL; i++) {
            g_autofree gchar *tok = g_strstrip(g_strdup(parts[i]));
            if (g_ascii_strcasecmp(tok, code) == 0) {
                already_present = TRUE;
                break;
            }
        }
    }

    self->syncing_ui = TRUE;
    gtk_drop_down_set_selected(GTK_DROP_DOWN(obj), 0);
    if (!already_present) {
        g_autofree gchar *next = (cur && cur[0] != '\0')
            ? g_strdup_printf("%s,%s", cur, code)
            : g_strdup(code);
        gtk_editable_set_text(GTK_EDITABLE(self->entry_xkb_layout), next);
    }
    self->syncing_ui = FALSE;

    if (!already_present)
        mark_input_changed(self);
}

static void
on_input_switch_or_combo_changed(GObject *obj G_GNUC_UNUSED, GParamSpec *pspec G_GNUC_UNUSED, gpointer user_data)
{
    mark_input_changed((SettingsPageInput *)user_data);
}

static void
on_input_range_changed(GtkRange *range G_GNUC_UNUSED, gpointer user_data)
{
    mark_input_changed((SettingsPageInput *)user_data);
}

static void
on_input_seg_changed(GtkWidget *group G_GNUC_UNUSED, guint selected G_GNUC_UNUSED, gpointer user_data)
{
    mark_input_changed((SettingsPageInput *)user_data);
}

static void
action_reset_defaults_input(gpointer user_data)
{
    SettingsPageInput *self = (SettingsPageInput *)user_data;
    if (!self)
        return;

    KajoCompInputCfg def;
    kajo_config_comp_input_init_defaults(&def);
    apply_input_cfg_to_ui(self, &def);
    settings_page_set_dirty(GTK_WIDGET(self), TRUE);
}

static void
action_revert_input(gpointer user_data)
{
    load_input_ui_from_config((SettingsPageInput *)user_data);
}

static void
action_save_input(gpointer user_data)
{
    SettingsPageInput *self = (SettingsPageInput *)user_data;
    if (!self)
        return;

    KajoCompInputCfg cfg;
    collect_input_cfg_from_ui(self, &cfg);

    /* Reflect normalized layout fallback ("us") back into entry if cleared */
    self->syncing_ui = TRUE;
    gtk_editable_set_text(GTK_EDITABLE(self->entry_xkb_layout), cfg.xkb_layout);
    self->syncing_ui = FALSE;

    g_autoptr(GError) err = NULL;
    if (!kajo_config_comp_save_input(NULL, &cfg, &err)) {
        settings_page_set_dirty(GTK_WIDGET(self), TRUE);
        settings_page_set_live_status(GTK_WIDGET(self), "SAVE FAILED",
                                      err ? err->message : "Failed to save comp.toml");
        return;
    }

    shell_compositor_reload_config();
    update_input_badges_and_telemetry(self);
    settings_page_set_dirty(GTK_WIDGET(self), FALSE);
}

static void
on_input_page_mapped(GtkWidget *widget, gpointer user_data G_GNUC_UNUSED)
{
    update_input_badges_and_telemetry((SettingsPageInput *)widget);
}

static void
settings_page_input_init(SettingsPageInput *self)
{
    gtk_orientable_set_orientation(GTK_ORIENTABLE(self), GTK_ORIENTATION_VERTICAL);
    gtk_box_set_spacing(GTK_BOX(self), 10);
    gtk_widget_add_css_class(GTK_WIDGET(self), "settings-bento-canvas");
    gtk_widget_set_hexpand(GTK_WIDGET(self), TRUE);
    g_object_set_data(G_OBJECT(self), "is-bento-canvas", GINT_TO_POINTER(1));
}

static void
settings_page_input_class_init(SettingsPageInputClass *klass G_GNUC_UNUSED)
{
}

GtkWidget *
build_page_input(void)
{
    SettingsPageInput *self = g_object_new(settings_page_input_get_type(), NULL);

    /* ─── Card 1: Keyboard Layouts & Repeat ─── */
    self->card_keyboard = create_section_card(
        SETTINGS_CARD_LEFT,
        "1. KEYBOARD LAYOUTS & REPEAT",
        "US",
        "accent",
        NULL);

    GtkWidget *layout_ctrl = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_valign(layout_ctrl, GTK_ALIGN_CENTER);

    self->entry_xkb_layout = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(self->entry_xkb_layout), "us,de");
    gtk_editable_set_width_chars(GTK_EDITABLE(self->entry_xkb_layout), 8);
    gtk_widget_set_size_request(self->entry_xkb_layout, 100, -1);
    gtk_widget_set_valign(self->entry_xkb_layout, GTK_ALIGN_CENTER);

    self->combo_add_layout = create_string_dropdown(XKB_QUICK_LAYOUT_LABELS);
    gtk_widget_set_size_request(self->combo_add_layout, 82, -1);
    gtk_widget_set_valign(self->combo_add_layout, GTK_ALIGN_CENTER);

    gtk_box_append(GTK_BOX(layout_ctrl), self->entry_xkb_layout);
    gtk_box_append(GTK_BOX(layout_ctrl), self->combo_add_layout);

    gtk_box_append(GTK_BOX(self->card_keyboard), create_boxed_row(
        "⌨",
        "XKB Layouts",
        "Comma-separated list (e.g. us,de)",
        layout_ctrl));

    self->combo_xkb_options = create_string_dropdown(XKB_OPT_PRESET_LABELS);
    gtk_box_append(GTK_BOX(self->card_keyboard), create_boxed_row(
        "⇄",
        "Layout Switch Shortcut",
        "XKB group toggle (xkb_options)",
        self->combo_xkb_options));

    GtkWidget *w_delay = create_scale_with_badge(
        50, 2000, 10, 250, "%.0fms", &self->scale_repeat_delay, NULL);
    gtk_box_append(GTK_BOX(self->card_keyboard), create_boxed_row(
        "⏱",
        "Repeat Delay",
        "Hold delay before repeat (50..2000ms)",
        w_delay));

    GtkWidget *w_rate = create_scale_with_badge(
        1, 200, 1, 35, "%.0f cps", &self->scale_repeat_rate, NULL);
    gtk_box_append(GTK_BOX(self->card_keyboard), create_boxed_row(
        "⚡",
        "Repeat Rate",
        "Repeat speed while held (1..200 cps)",
        w_rate));

    self->sw_numlock = gtk_switch_new();
    gtk_box_append(GTK_BOX(self->card_keyboard), create_boxed_row(
        "#",
        "NumLock on Startup",
        "Applies to new keyboards & next session",
        self->sw_numlock));

    self->entry_test_repeat = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(self->entry_test_repeat), "Hold a key to test...");
    gtk_editable_set_width_chars(GTK_EDITABLE(self->entry_test_repeat), 14);
    gtk_widget_set_size_request(self->entry_test_repeat, 178, -1);
    gtk_widget_set_valign(self->entry_test_repeat, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(self->card_keyboard), create_boxed_row(
        "▸",
        "Test Key Repeat",
        "Scratch box (not saved)",
        self->entry_test_repeat));

    /* ─── Card 2: Touchpad Behavior ─── */
    self->card_touchpad = create_section_card(
        SETTINGS_CARD_CENTER,
        "2. TOUCHPAD BEHAVIOR",
        "LIBINPUT",
        "accent",
        NULL);

    self->sw_tp_tap = gtk_switch_new();
    gtk_box_append(GTK_BOX(self->card_touchpad), create_boxed_row(
        "👆",
        "Tap-to-Click",
        "Single, double, and triple finger taps trigger clicks",
        self->sw_tp_tap));

    self->sw_tp_natural_scroll = gtk_switch_new();
    gtk_box_append(GTK_BOX(self->card_touchpad), create_boxed_row(
        "⇅",
        "Natural Scrolling",
        "Scroll content in the direction of finger movement",
        self->sw_tp_natural_scroll));

    self->sw_tp_dwt = gtk_switch_new();
    gtk_box_append(GTK_BOX(self->card_touchpad), create_boxed_row(
        "✋",
        "Disable While Typing",
        "Suppress accidental palm touches during keyboard input",
        self->sw_tp_dwt));

    settings_bento_add_pair(GTK_WIDGET(self), self->card_keyboard, self->card_touchpad);

    /* ─── Card 3: Mouse & Pointer ─── */
    self->card_mouse = create_section_card(
        SETTINGS_CARD_RIGHT,
        "3. MOUSE & POINTER",
        "FLAT",
        "accent",
        NULL);

    static const char *const accel_items[] = { "FLAT", "ADAPTIVE", NULL };
    self->seg_accel_profile = create_segmented_group(accel_items, 0);
    gtk_box_append(GTK_BOX(self->card_mouse), create_boxed_row(
        "⌖",
        "Acceleration Profile",
        "Flat 1:1 linear response or adaptive pointer acceleration",
        self->seg_accel_profile));

    GtkWidget *w_speed = create_scale_with_badge(
        -1.0, 1.0, 0.05, 0.0, "%.2f", &self->scale_pointer_speed, NULL);
    gtk_box_append(GTK_BOX(self->card_mouse), create_boxed_row(
        "⇢",
        "Pointer Speed",
        "libinput pointer sensitivity (-1.00 slow .. +1.00 fast)",
        w_speed));

    self->sw_mouse_natural_scroll = gtk_switch_new();
    gtk_box_append(GTK_BOX(self->card_mouse), create_boxed_row(
        "⇅",
        "Natural Scrolling",
        "Invert mouse scroll wheel direction",
        self->sw_mouse_natural_scroll));

    settings_bento_add_full(GTK_WIDGET(self), self->card_mouse);

    /* Load saved config and wire signals */
    load_input_ui_from_config(self);

    g_signal_connect(self->entry_xkb_layout, "changed", G_CALLBACK(on_input_entry_changed), self);
    g_signal_connect(self->combo_add_layout, "notify::selected", G_CALLBACK(on_input_add_layout_selected), self);
    g_signal_connect(self->combo_xkb_options, "notify::selected", G_CALLBACK(on_input_switch_or_combo_changed), self);
    g_signal_connect(self->scale_repeat_delay, "value-changed", G_CALLBACK(on_input_range_changed), self);
    g_signal_connect(self->scale_repeat_rate, "value-changed", G_CALLBACK(on_input_range_changed), self);
    g_signal_connect(self->sw_numlock, "notify::active", G_CALLBACK(on_input_switch_or_combo_changed), self);

    g_signal_connect(self->sw_tp_tap, "notify::active", G_CALLBACK(on_input_switch_or_combo_changed), self);
    g_signal_connect(self->sw_tp_natural_scroll, "notify::active", G_CALLBACK(on_input_switch_or_combo_changed), self);
    g_signal_connect(self->sw_tp_dwt, "notify::active", G_CALLBACK(on_input_switch_or_combo_changed), self);

    segmented_group_connect(self->seg_accel_profile, on_input_seg_changed, self);
    g_signal_connect(self->scale_pointer_speed, "value-changed", G_CALLBACK(on_input_range_changed), self);
    g_signal_connect(self->sw_mouse_natural_scroll, "notify::active", G_CALLBACK(on_input_switch_or_combo_changed), self);

    g_signal_connect(self, "map", G_CALLBACK(on_input_page_mapped), NULL);

    settings_page_bind_actions(
        GTK_WIDGET(self),
        "RESET DEFAULTS", action_reset_defaults_input,
        action_revert_input,
        action_save_input,
        self);

    return GTK_WIDGET(self);
}
