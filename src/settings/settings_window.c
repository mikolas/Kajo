#include "settings_window.h"
#include "settings_common.h"
#include "settings_pages.h"
#include "../compositor/compositor.h"
#include "../config/kajo_config_schema.h"
#include "../common/kajo_match.h"
#include <math.h>
#include <sys/utsname.h>
#include <string.h>

typedef struct {
    const char *key;
    const char *num_short;
    const char *hdr_badge;
    const char *title;
    const char *subtitle;
    const char *badge1;
    const char *badge2;
    const char *c_keys[4];
    const char *c_vals[4];
} SettingsPageMeta;

static const SettingsPageMeta k_page_meta[] = {
    {
        "displays", "01 / 15", "01 / 15 • DISPLAYS",
        "DISPLAYS, IDLE SCREENSAVER & 360° FOLDABLE POSTURE",
        "Compositor output management (outputs.toml), ext-idle-notify-v1 & IIO hinge sensors",
        "COMPOSITOR IPC", "OUTPUTS.TOML",
        { "BACKEND", "CONFIG", "IDLE", "POSTURE" },
        { "Compositor IPC", "outputs.toml", "ext-idle-v1", "IIO Sensor" }
    },
    {
        "network", "02 / 15", "02 / 15 • NETWORK",
        "NETWORKMANAGER WI-FI & ACTIVE INTERFACES",
        "Live D-Bus org.freedesktop.NetworkManager access point scanning & inline WPA auth",
        "LIVE D-BUS", "NETWORKMANAGER",
        { "BACKEND", "D-BUS", "WIFI", "STATE" },
        { "NetworkManager", "System Bus", "802.11", "Live Query" }
    },
    {
        "bluetooth", "03 / 15", "03 / 15 • BLUETOOTH",
        "BLUEZ 5 BLUETOOTH ADAPTER & PERIPHERALS",
        "Live GDBusObjectManager org.bluez adapter power, pairing & audio profiles",
        "LIVE D-BUS", "ORG.BLUEZ",
        { "BACKEND", "ADAPTER", "PAIRED", "DISCOVERY" },
        { "BlueZ 5", "org.bluez", "Live Query", "Idle" }
    },
    {
        "audio", "04 / 15", "04 / 15 • AUDIO",
        "PIPEWIRE / PULSEAUDIO ROUTING & CHANNEL MAPS",
        "Multi-channel sink preservation (sink_channels), default routing & auto-reconnect",
        "PIPEWIRE", "LIBPULSE",
        { "SERVER", "ROUTING", "CHANNELS", "MONITOR" },
        { "PipeWire-Pulse", "Default Sink", "Preserved", "Auto-Reconnect" }
    },
    {
        "input", "05 / 15", "05 / 15 • INPUT",
        "KEYBOARD, TOUCHPAD & MOUSE INPUT",
        "Compositor XKB layouts, key repeat & libinput device tuning (comp.toml)",
        "COMP.TOML", "LIVE RELOAD",
        { "LAYOUT", "REPEAT", "TOUCHPAD", "POINTER" },
        { "US", "35 CPS / 250MS", "TAP + DWT", "FLAT (0.00)" }
    },
    {
        "theme", "06 / 15", "06 / 15 • THEME",
        "AERO + METRO ACCENT PALETTE & TYPOGRAPHY",
        "Live CSS token generation (~/.config/kajo/style.d/00-accent.css) & 4 font categories",
        "00-ACCENT.CSS", "FIRA CODE",
        { "ACCENT", "BODY", "HEADING", "BADGES" },
        { "#0078D4 COBALT", "14PX", "13PX", "11PX" }
    },
    {
        "panel", "07 / 15", "07 / 15 • PANEL & OSK",
        "WAYLAND PANEL, TOUCH GESTURES & VIRTUAL KEYBOARD",
        "Layer-shell anchor geometry, bezel swipe gestures & zwp_input_method_v2 ShellOSK",
        "LAYER-SHELL", "SHELLOSK",
        { "EDGE", "AUTOHIDE", "SWIPES", "OSK" },
        { "TOP (32PX)", "DISABLED", "ENABLED", "260PX" }
    },
    {
        "widgets", "08 / 15", "08 / 15 • WIDGETS",
        "PANEL BAR WIDGET SECTIONS (LEFT / CENTER / RIGHT)",
        "Configure and reorder the 22 built-in ShellWidget modules across panel zones",
        "22 MODULES", "SHELL.TOML",
        { "LEFT", "CENTER", "RIGHT", "TOTAL" },
        { "0 WIDGETS", "0 WIDGETS", "0 WIDGETS", "0 ACTIVE" }
    },
    {
        "notifications", "09 / 15", "09 / 15 • NOTIFICATIONS",
        "NOTIFICATION TOASTS & FREEDESKTOP DAEMON",
        "Toast timeout, source-window focus activation & Notification Center ring buffer",
        "DBUS DAEMON", "SHELL.TOML",
        { "DND", "TIMEOUT", "HISTORY", "CLICK" },
        { "OFF", "5000MS (5S)", "50 ITEMS", "FOCUS WINDOW" }
    },
    {
        "niri", "10 / 16", "10 / 16 • COMPOSITOR & EFFECTS",
        "COMPOSITOR LAYOUT, EFFECTS & TRANSITIONS",
        "Unified compositor settings (comp.toml / rules.toml + Niri KDL compatibility)",
        "COMP.TOML", "RULES.TOML",
        { "NAMESPACE", "GAPS", "OPEN", "CLOSE" },
        { "kajo (85%)", "12PX", "DEFAULT", "DEFAULT" }
    },
    {
        "search", "11 / 16", "11 / 16 • SEARCH & INDEX",
        "UNIFIED FILE INDEX (KAJO-INDEXD) & SEARCH",
        "Event-driven inotify file index (~/.cache/kajo/index.db), exclusions & Launcher '/' search",
        "INOTIFY + FTS5", "SEARCH.TOML",
        { "DAEMON", "FILES INDEXED", "DOMAIN ENTRIES", "WATCHES" },
        { "Checking...", "—", "—", "—" }
    },
    {
        "ide", "12 / 16", "12 / 16 • KAJO IDE",
        "KAJO IDE — MODAL CODE EDITOR & CAIRO GUTTER",
        "GtkSourceView-5 color schemes, Tree-sitter queries, 6-column gutter & live preview",
        "ORG.KAJO.IDE", "TREE-SITTER",
        { "SCHEME", "FONT", "TAB WIDTH", "GUTTER" },
        { "METRO DARK", "FIRA CODE 13PX", "4 SPACES", "6-COL CAIRO" }
    },
    {
        "mod", "13 / 16", "13 / 16 • KAJO MOD",
        "KAJO MOD — RETRO AMIGA, C64 SID & TRACKER ENGINE",
        "Persistent global defaults in ~/.config/kajo/mod.toml • Live monitor in org.kajo.Mod",
        "LIBUADE + RESIDFP", "MOD.TOML",
        { "PAULA", "SID CHIP", "STEREO", "TIMEOUT" },
        { "A500 + AUTO", "AUTO (PSID)", "70% SEP", "180S" }
    },
    {
        "web", "14 / 16", "14 / 16 • KAJO WEB",
        "KAJO WEB — CHROMIUM BROWSER, PRIVACY & PERFORMANCE",
        "Persistent browser defaults in ~/.config/kajo/web.toml • Live hot-reload in org.kajo.Web",
        "CHROMIUM / CEF", "WEB.TOML",
        { "RAIL", "GPU", "BLOCKER", "SEARCH" },
        { "AUTOHIDE", "VA-API GPU", "SHIELD ON", "DDG" }
    },
    {
        "amiga", "15 / 16", "15 / 16 • KAJO AMIGA",
        "KAJO AMIGA — 68000 / C / OCS-AGA STUDIO",
        "Amiberry >= 8.5.0 GDB RSP, Option D toolchain & in-process ADFlib (~/.config/kajo/amiga.toml)",
        "AMIBERRY RSP", "AMIGA.TOML",
        { "PROFILE", "TOOLCHAIN", "ADFLIB", "GDB RSP" },
        { "A500_OCS", "ELF2HUNK", "0.10.7", "127.0.0.1:2345" }
    },
    {
        "about", "16 / 16", "16 / 16 • ABOUT",
        "ABOUT KAJO // OS & DESKTOP SUITE INVENTORY",
        "System kernel, CPU, memory & native C17 / GTK4 / Wayland application suite",
        "KAJO SUITE 0.1", "GTK4 WAYLAND",
        { "KERNEL", "TOOLKIT", "COMPOSITOR", "SUITE" },
        { "Linux", "GTK4 + Layer", "Wayland / kajo-comp", "11 Binaries" }
    }
};

static const SettingsPageMeta *
lookup_page_meta(const gchar *page_name)
{
    if (!page_name)
        return &k_page_meta[0];
    for (gsize i = 0; i < G_N_ELEMENTS(k_page_meta); i++) {
        if (g_strcmp0(k_page_meta[i].key, page_name) == 0)
            return &k_page_meta[i];
    }
    return &k_page_meta[0];
}

static void select_sidebar_row_by_name(SettingsApp *app_ctx, const gchar *target_page);
static void apply_responsive_state(SettingsApp *app_ctx, KajoColTier tier, int width);
static void apply_sidebar_visibility_and_filter(SettingsApp *app_ctx);

static void
settings_app_free(gpointer data)
{
    SettingsApp *app_ctx = data;
    if (!app_ctx)
        return;
    kajo_responsive_detach(app_ctx->responsive_ctrl);
    app_ctx->responsive_ctrl = NULL;
    g_clear_pointer(&app_ctx->nav_history, g_ptr_array_unref);
    g_free(app_ctx->active_page);
    g_free(app_ctx);
}

static void
populate_live_config_telemetry_defaults(const gchar *page_name,
                                        gchar       *out_vals[4])
{
    for (int i = 0; i < 4; i++)
        out_vals[i] = NULL;

    if (g_strcmp0(page_name, "about") == 0) {
        struct utsname uts;
        if (uname(&uts) == 0)
            out_vals[0] = g_strdup_printf("Linux %s", uts.release);
        out_vals[1] = g_strdup_printf("GTK %d.%d", GTK_MAJOR_VERSION, GTK_MINOR_VERSION);
        const gchar *niri_sock = g_getenv("NIRI_SOCKET");
        gboolean has_kc = shell_compositor_is_kajo_comp();
        out_vals[2] = g_strdup(has_kc ? "kajo-comp IPC Active"
                                      : ((niri_sock && niri_sock[0]) ? "Niri IPC Active" : "Wayland"));
        out_vals[3] = g_strdup("11 Binaries");
        return;
    }

    if (g_strcmp0(page_name, "input") == 0) {
        KajoCompInputCfg icfg;
        kajo_config_comp_read_input(NULL, &icfg);
        out_vals[0] = g_ascii_strup(icfg.xkb_layout[0] ? icfg.xkb_layout : "us", -1);
        out_vals[1] = g_strdup_printf("%d CPS / %dMS", icfg.repeat_rate, icfg.repeat_delay);
        if (icfg.touchpad_tap && icfg.touchpad_dwt)
            out_vals[2] = g_strdup("TAP + DWT");
        else if (icfg.touchpad_tap)
            out_vals[2] = g_strdup("TAP");
        else if (icfg.touchpad_dwt)
            out_vals[2] = g_strdup("DWT");
        else if (icfg.touchpad_natural_scroll)
            out_vals[2] = g_strdup("NAT SCROLL");
        else
            out_vals[2] = g_strdup("DISABLED");
        double spd = fabs(icfg.mouse_accel_speed) < 0.005 ? 0.0 : icfg.mouse_accel_speed;
        char spd_buf[32];
        g_ascii_formatd(spd_buf, sizeof(spd_buf), "%.2f", spd);
        const char *prof_up = (g_ascii_strcasecmp(icfg.mouse_accel_profile, "adaptive") == 0)
            ? "ADAPTIVE" : "FLAT";
        out_vals[3] = g_strdup_printf("%s (%s)", prof_up, spd_buf);
        return;
    }

    if (g_strcmp0(page_name, "theme") == 0) {
        g_autoptr(KajoThemeCfgRef) tcfg = kajo_config_store_acquire_theme(NULL);
        const gchar *hex = (tcfg && tcfg->accent_color) ? tcfg->accent_color : "#0078d4";
        out_vals[0] = g_strdup_printf("%s %s", hex, settings_accent_short_name(hex));
        out_vals[1] = g_strdup_printf("%dPX", tcfg ? tcfg->ui_font_size_px : 14);
        out_vals[2] = g_strdup_printf("%dPX", tcfg ? tcfg->font_heading_size_px : 13);
        out_vals[3] = g_strdup_printf("%dPX", tcfg ? tcfg->font_badge_size_px : 11);
    } else if (g_strcmp0(page_name, "panel") == 0) {
        g_autoptr(KajoShellCfgRef) scfg = kajo_config_store_acquire_shell(NULL);
        const gchar *edge = (scfg && scfg->panel_position == PANEL_POSITION_BOTTOM) ? "BOTTOM" : "TOP";
        out_vals[0] = g_strdup_printf("%s (%dPX)", edge, scfg ? scfg->panel_height : 39);
        out_vals[1] = g_strdup((scfg && scfg->autohide_enabled) ? "ENABLED" : "DISABLED");
        out_vals[2] = g_strdup((scfg && scfg->touch_gestures_enabled) ? "ENABLED" : "DISABLED");
        out_vals[3] = g_strdup_printf("%dPX", scfg ? scfg->osk_height_px : 260);
    } else if (g_strcmp0(page_name, "widgets") == 0) {
        g_autoptr(KajoShellCfgRef) scfg = kajo_config_store_acquire_shell(NULL);
        guint nl = (scfg && scfg->layout_left) ? scfg->layout_left->len : 0;
        guint nc = (scfg && scfg->layout_center) ? scfg->layout_center->len : 0;
        guint nr = (scfg && scfg->layout_right) ? scfg->layout_right->len : 0;
        out_vals[0] = g_strdup_printf("%u WIDGETS", nl);
        out_vals[1] = g_strdup_printf("%u WIDGETS", nc);
        out_vals[2] = g_strdup_printf("%u WIDGETS", nr);
        out_vals[3] = g_strdup_printf("%u ACTIVE", nl + nc + nr);
    } else if (g_strcmp0(page_name, "notifications") == 0) {
        g_autoptr(KajoShellCfgRef) scfg = kajo_config_store_acquire_shell(NULL);
        gint tout = scfg ? scfg->toast_timeout_ms : 8000;
        out_vals[0] = g_strdup((scfg && scfg->dnd_enabled) ? "ACTIVE" : "OFF");
        out_vals[1] = g_strdup_printf("%dMS (%dS)", tout, MAX(1, tout / 1000));
        out_vals[2] = g_strdup_printf("%d ITEMS", scfg ? scfg->max_notification_history : 50);
        out_vals[3] = g_strdup((scfg && scfg->toast_click_action == TOAST_CLICK_DISMISS) ? "DISMISS ONLY" : "FOCUS WINDOW");
    } else if (g_strcmp0(page_name, "search") == 0) {
        g_autoptr(KajoSearchCfgRef) scfg = kajo_config_store_acquire_search(NULL);
        out_vals[0] = g_strdup((!scfg || scfg->enabled) ? "ENABLED" : "DISABLED");
        out_vals[1] = g_strdup_printf("%u ROOTS", (scfg && scfg->roots) ? scfg->roots->len : 0);
        out_vals[2] = g_strdup((scfg && scfg->index_sid_stil) ? "SID STIL ON" : "SID STIL OFF");
        out_vals[3] = g_strdup_printf("%d MAX", scfg ? scfg->max_watches : 32768);
    } else if (g_strcmp0(page_name, "ide") == 0) {
        g_autoptr(KajoIdeCfgRef) icfg = kajo_config_store_acquire_ide(NULL);
        out_vals[0] = g_ascii_strup((icfg && icfg->color_scheme) ? icfg->color_scheme : "kajo-dark", -1);
        out_vals[1] = g_strdup_printf("%s %dPX",
                                      (icfg && icfg->font_family) ? icfg->font_family : "Fira Code",
                                      icfg ? icfg->font_size_px : 13);
        out_vals[2] = g_strdup_printf("%d %s",
                                      icfg ? icfg->tab_width : 4,
                                      (icfg && icfg->insert_spaces) ? "SPACES" : "TABS");
        out_vals[3] = g_strdup((icfg && icfg->show_line_numbers) ? "6-COL CAIRO" : "COMPACT");
    } else if (g_strcmp0(page_name, "mod") == 0) {
        g_autoptr(KajoModCfgRef) mcfg = kajo_config_store_acquire_mod(NULL);
        g_autofree gchar *flt = g_ascii_strup(kajo_mod_filter_mode_to_string(mcfg ? mcfg->filter_mode : KAJO_MOD_FILTER_A500), -1);
        g_autofree gchar *led = g_ascii_strup(kajo_mod_led_mode_to_string(mcfg ? mcfg->led_mode : KAJO_MOD_LED_AUTO), -1);
        out_vals[0] = g_strdup_printf("%s + LED %s", flt, led);
        out_vals[1] = g_ascii_strup(kajo_mod_sid_model_to_string(mcfg ? mcfg->sid_model : KAJO_MOD_SID_AUTO), -1);
        out_vals[2] = g_strdup_printf("%d%% SEP", mcfg ? mcfg->stereo_sep_pct : 70);
        out_vals[3] = (mcfg && mcfg->uade_timeout_sec == 0)
            ? g_strdup("INFINITE")
            : g_strdup_printf("%dS MAX", mcfg ? mcfg->uade_timeout_sec : 180);
    } else if (g_strcmp0(page_name, "web") == 0) {
        g_autoptr(KajoWebCfgRef) wcfg = kajo_config_store_acquire_web(NULL);
        out_vals[0] = g_ascii_strup(kajo_web_rail_mode_to_string(wcfg ? wcfg->rail_mode : KAJO_WEB_RAIL_AUTOHIDE), -1);
        out_vals[1] = g_strdup((!wcfg || wcfg->hardware_acceleration == KAJO_WEB_HW_ALWAYS) ? "GPU ALWAYS"
                               : (wcfg->hardware_acceleration == KAJO_WEB_HW_ON_DEMAND ? "ON DEMAND" : "⚠ SW ONLY"));
        out_vals[2] = g_strdup((!wcfg || wcfg->adblock_enabled) ? "SHIELD ON" : "SHIELD OFF");
        out_vals[3] = g_ascii_strup(kajo_web_search_engine_to_string(wcfg ? wcfg->search_engine : KAJO_WEB_SEARCH_DUCKDUCKGO), -1);
    } else if (g_strcmp0(page_name, "amiga") == 0) {
        g_autoptr(KajoAmigaCfgRef) acfg = kajo_config_store_acquire_amiga(NULL);
        out_vals[0] = g_ascii_strup((acfg && acfg->default_profile) ? acfg->default_profile : "a500_ocs", -1);
        out_vals[1] = g_ascii_strup(kajo_amiga_toolchain_to_string(acfg ? acfg->default_toolchain : KAJO_AMIGA_TC_ELF2HUNK), -1);
        out_vals[2] = g_strdup("IN-PROCESS");
        out_vals[3] = g_strdup_printf("%s:%d",
                                      (acfg && acfg->gdb_host) ? acfg->gdb_host : "127.0.0.1",
                                      acfg ? acfg->gdb_port : 2345);
    }
}

static void
apply_counter_val_style(GtkWidget *lbl, const gchar *style_class, gboolean default_accent)
{
    gtk_widget_remove_css_class(lbl, "accent");
    gtk_widget_remove_css_class(lbl, "warn");
    gtk_widget_remove_css_class(lbl, "success");
    if (style_class && style_class[0] != '\0')
        gtk_widget_add_css_class(lbl, style_class);
    else if (default_accent)
        gtk_widget_add_css_class(lbl, "accent");
}

static void
set_shrinkable_button_label(GtkWidget *btn, const gchar *text, int min_chars)
{
    gtk_button_set_label(GTK_BUTTON(btn), text);
    GtkWidget *lbl = gtk_button_get_child(GTK_BUTTON(btn));
    if (lbl && GTK_IS_LABEL(lbl)) {
        gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);
        gtk_label_set_width_chars(GTK_LABEL(lbl), min_chars);
    }
}

void
settings_window_sync_active_page_chrome(SettingsApp *app_ctx)
{
    if (!app_ctx || !app_ctx->stack)
        return;

    const gchar *page_name = app_ctx->active_page ? app_ctx->active_page : "displays";
    const SettingsPageMeta *meta = lookup_page_meta(page_name);
    GtkWidget *vis_page = gtk_stack_get_visible_child(GTK_STACK(app_ctx->stack));
    SettingsPageState *st = vis_page ? g_object_get_data(G_OBJECT(vis_page), "settings-page-state") : NULL;

    /* Zone 1: Active Page Index Badge */
    if (app_ctx->hdr_page_badge) {
        gtk_label_set_text(GTK_LABEL(app_ctx->hdr_page_badge),
                           (app_ctx->col_tier == KAJO_COL_M) ? meta->num_short : meta->hdr_badge);
        gtk_widget_set_visible(app_ctx->hdr_page_badge, app_ctx->col_tier >= KAJO_COL_M);
    }

    /* Zone 2: Pinned Page Header & 4-Cell Live Telemetry Strip */
    if (app_ctx->deck_title_lbl)
        gtk_label_set_text(GTK_LABEL(app_ctx->deck_title_lbl), meta->title);
    if (app_ctx->deck_sub_lbl)
        gtk_label_set_text(GTK_LABEL(app_ctx->deck_sub_lbl), meta->subtitle);
    if (app_ctx->deck_badge1_lbl)
        gtk_label_set_text(GTK_LABEL(app_ctx->deck_badge1_lbl),
                           (st && st->deck_badge1) ? st->deck_badge1 : meta->badge1);
    if (app_ctx->deck_badge2_lbl) {
        gtk_label_set_text(GTK_LABEL(app_ctx->deck_badge2_lbl),
                           (st && st->deck_badge2) ? st->deck_badge2 : meta->badge2);
        gtk_widget_set_visible(app_ctx->deck_badge2_lbl, app_ctx->col_tier >= KAJO_COL_M);
    }

    gchar *dyn_vals[4] = { NULL, NULL, NULL, NULL };
    populate_live_config_telemetry_defaults(page_name, dyn_vals);

    for (int i = 0; i < 4; i++) {
        const gchar *k = (st && st->cnt_keys[i]) ? st->cnt_keys[i] : meta->c_keys[i];
        const gchar *v = (st && st->cnt_vals[i]) ? st->cnt_vals[i]
                       : (dyn_vals[i] ? dyn_vals[i] : meta->c_vals[i]);
        const gchar *sc = (st && st->cnt_styles[i]) ? st->cnt_styles[i] : NULL;

        if (app_ctx->cnt_key_lbls[i])
            gtk_label_set_text(GTK_LABEL(app_ctx->cnt_key_lbls[i]), k);
        if (app_ctx->cnt_val_lbls[i]) {
            gtk_label_set_text(GTK_LABEL(app_ctx->cnt_val_lbls[i]), v);
            apply_counter_val_style(app_ctx->cnt_val_lbls[i], sc, i == 0);
        }
        g_free(dyn_vals[i]);
    }

    /* Zone 4: Docked Action & Persistence Footer Bar */
    if (!app_ctx->footer_bar)
        return;

    gtk_widget_remove_css_class(app_ctx->footer_state_badge, "accent");
    gtk_widget_remove_css_class(app_ctx->footer_state_badge, "success");

    if (!st || (!st->on_secondary && !st->has_save_revert)) {
        /* Page still carries inline controls prior to Stage 2-4 migration */
        gtk_widget_add_css_class(app_ctx->footer_state_badge, "success");
        gtk_label_set_text(GTK_LABEL(app_ctx->footer_state_badge),
                           app_ctx->is_narrow_mode ? "✓ READY" : "✓ LIVE / INLINE CONTROLS");
        gtk_label_set_text(GTK_LABEL(app_ctx->footer_status_lbl),
                           "~/.config/kajo/*.toml • Live IPC ready");
        gtk_widget_set_visible(app_ctx->footer_actions_box, FALSE);
        if (app_ctx->ov_btn_save)
            gtk_widget_set_sensitive(app_ctx->ov_btn_save, FALSE);
        if (app_ctx->ov_btn_revert)
            gtk_widget_set_sensitive(app_ctx->ov_btn_revert, FALSE);
        return;
    }

    gtk_widget_set_visible(app_ctx->footer_actions_box, TRUE);

    if (st->has_save_revert) {
        if (st->is_dirty) {
            gboolean is_err = (g_strcmp0(st->live_badge_text, "SAVE FAILED") == 0);
            gtk_widget_add_css_class(app_ctx->footer_state_badge, is_err ? "warn" : "accent");
            if (is_err) {
                gtk_label_set_text(GTK_LABEL(app_ctx->footer_state_badge),
                                   app_ctx->is_narrow_mode ? "⚠ FAILED" : "⚠ SAVE FAILED");
                gtk_label_set_text(GTK_LABEL(app_ctx->footer_status_lbl),
                                   st->live_status_text
                                       ? st->live_status_text
                                       : "Failed to save configuration");
            } else {
                gtk_label_set_text(GTK_LABEL(app_ctx->footer_state_badge),
                                   app_ctx->is_narrow_mode
                                       ? "● UNSAVED"
                                       : "● UNSAVED CHANGES — PREVIEW ONLY");
                gtk_label_set_text(GTK_LABEL(app_ctx->footer_status_lbl),
                                   "Click SAVE & APPLY to write ~/.config/kajo/*.toml");
            }
        } else {
            gtk_widget_add_css_class(app_ctx->footer_state_badge, "success");
            gtk_label_set_text(GTK_LABEL(app_ctx->footer_state_badge),
                               app_ctx->is_narrow_mode
                                   ? "✓ SAVED"
                                   : (st->live_badge_text ? st->live_badge_text : "✓ ALL CHANGES SAVED"));
            gtk_label_set_text(GTK_LABEL(app_ctx->footer_status_lbl),
                               st->live_status_text
                                   ? st->live_status_text
                                   : "~/.config/kajo/*.toml • Live IPC ready");
        }
        gtk_widget_set_visible(app_ctx->btn_revert, st->on_revert != NULL);
        gtk_widget_set_sensitive(app_ctx->btn_revert, st->is_dirty);
        gtk_widget_set_visible(app_ctx->btn_save, TRUE);
        set_shrinkable_button_label(
            app_ctx->btn_save,
            app_ctx->is_narrow_mode
                ? (st->is_dirty ? "✓ SAVE" : "✓ SAVED")
                : (st->is_dirty ? "✓ SAVE & APPLY" : "✓ SAVED"),
            6);
        if (app_ctx->ov_btn_save)
            gtk_widget_set_sensitive(app_ctx->ov_btn_save, st->on_save != NULL);
        if (app_ctx->ov_btn_revert)
            gtk_widget_set_sensitive(app_ctx->ov_btn_revert, st->on_revert != NULL && st->is_dirty);
    } else {
        gtk_widget_add_css_class(app_ctx->footer_state_badge, "success");
        gtk_label_set_text(GTK_LABEL(app_ctx->footer_state_badge),
                           st->live_badge_text
                               ? st->live_badge_text
                               : (app_ctx->is_narrow_mode ? "✓ LIVE" : "✓ LIVE SYSTEM DAEMON"));
        gtk_label_set_text(GTK_LABEL(app_ctx->footer_status_lbl),
                           st->live_status_text
                               ? st->live_status_text
                               : "Changes apply immediately via system daemon");
        gtk_widget_set_visible(app_ctx->btn_revert, FALSE);
        gtk_widget_set_visible(app_ctx->btn_save, FALSE);
        if (app_ctx->ov_btn_save)
            gtk_widget_set_sensitive(app_ctx->ov_btn_save, FALSE);
        if (app_ctx->ov_btn_revert)
            gtk_widget_set_sensitive(app_ctx->ov_btn_revert, FALSE);
    }

    if (st->secondary_label && st->on_secondary) {
        set_shrinkable_button_label(app_ctx->btn_secondary, st->secondary_label, 4);
        gtk_widget_set_visible(app_ctx->btn_secondary, TRUE);
    } else {
        gtk_widget_set_visible(app_ctx->btn_secondary, FALSE);
    }
}

static void
ensure_settings_page(SettingsApp *app_ctx, const gchar *page_name)
{
    if (!app_ctx || !app_ctx->stack || !page_name)
        return;

    if (gtk_stack_get_child_by_name(GTK_STACK(app_ctx->stack), page_name) != NULL)
        return;

    GtkWidget *page = NULL;
    if (g_strcmp0(page_name, "displays") == 0)
        page = build_page_displays();
    else if (g_strcmp0(page_name, "network") == 0)
        page = build_page_network();
    else if (g_strcmp0(page_name, "bluetooth") == 0)
        page = build_page_bluetooth();
    else if (g_strcmp0(page_name, "audio") == 0)
        page = build_page_audio();
    else if (g_strcmp0(page_name, "input") == 0)
        page = build_page_input();
    else if (g_strcmp0(page_name, "theme") == 0)
        page = build_page_theme();
    else if (g_strcmp0(page_name, "panel") == 0)
        page = build_page_panel();
    else if (g_strcmp0(page_name, "widgets") == 0)
        page = build_page_widgets();
    else if (g_strcmp0(page_name, "notifications") == 0)
        page = build_page_notifications();
    else if (g_strcmp0(page_name, "niri") == 0)
        page = build_page_niri();
    else if (g_strcmp0(page_name, "search") == 0)
        page = build_page_search();
    else if (g_strcmp0(page_name, "ide") == 0)
        page = build_page_ide();
    else if (g_strcmp0(page_name, "mod") == 0)
        page = build_page_mod();
    else if (g_strcmp0(page_name, "web") == 0)
        page = build_page_web();
    else if (g_strcmp0(page_name, "amiga") == 0)
        page = build_page_amiga();
    else if (g_strcmp0(page_name, "about") == 0)
        page = build_page_about();

    if (page != NULL)
        gtk_stack_add_named(GTK_STACK(app_ctx->stack), page, page_name);
}

static void
rearrange_counter_grid(SettingsApp *app_ctx, gboolean use_2x2)
{
    if (!app_ctx || !app_ctx->counter_grid)
        return;

    gpointer cur_flag = g_object_get_data(G_OBJECT(app_ctx->counter_grid), "grid-is-2x2");
    gboolean cur_2x2 = (cur_flag != NULL) && (GPOINTER_TO_INT(cur_flag) == 2);
    gboolean initialized = (cur_flag != NULL);
    if (initialized && cur_2x2 == use_2x2)
        return;

    for (int i = 0; i < 4; i++) {
        g_object_ref(app_ctx->cnt_cells[i]);
        if (gtk_widget_get_parent(app_ctx->cnt_cells[i]) == app_ctx->counter_grid)
            gtk_grid_remove(GTK_GRID(app_ctx->counter_grid), app_ctx->cnt_cells[i]);
    }

    if (use_2x2) {
        gtk_grid_attach(GTK_GRID(app_ctx->counter_grid), app_ctx->cnt_cells[0], 0, 0, 1, 1);
        gtk_grid_attach(GTK_GRID(app_ctx->counter_grid), app_ctx->cnt_cells[1], 1, 0, 1, 1);
        gtk_grid_attach(GTK_GRID(app_ctx->counter_grid), app_ctx->cnt_cells[2], 0, 1, 1, 1);
        gtk_grid_attach(GTK_GRID(app_ctx->counter_grid), app_ctx->cnt_cells[3], 1, 1, 1, 1);
    } else {
        for (int i = 0; i < 4; i++)
            gtk_grid_attach(GTK_GRID(app_ctx->counter_grid), app_ctx->cnt_cells[i], i, 0, 1, 1);
    }

    for (int i = 0; i < 4; i++)
        g_object_unref(app_ctx->cnt_cells[i]);

    g_object_set_data(G_OBJECT(app_ctx->counter_grid),
                      "grid-is-2x2",
                      GINT_TO_POINTER(use_2x2 ? 2 : 1));
}

static int
sidebar_width_for_state(const SettingsApp *app_ctx)
{
    if (!app_ctx || app_ctx->is_compact_rail)
        return 46;
    return (app_ctx->col_tier == KAJO_COL_M) ? 196 : 224;
}

static void
sync_active_page_bento(SettingsApp *app_ctx)
{
    if (!app_ctx || !app_ctx->stack)
        return;

    GtkWidget *vis = gtk_stack_get_visible_child(GTK_STACK(app_ctx->stack));
    if (!vis)
        return;

    int sidebar_w = sidebar_width_for_state(app_ctx);
    int avail_w = MAX(0, app_ctx->current_width - sidebar_w - 28);

    if (g_object_get_data(G_OBJECT(vis), "is-bento-canvas"))
        settings_bento_update_columns(vis, app_ctx->is_wide_mode, avail_w);

    settings_update_descendant_scales(vis, app_ctx->is_narrow_mode);
}

static void
apply_sidebar_visibility_and_filter(SettingsApp *app_ctx)
{
    if (!app_ctx || !app_ctx->sidebar_list)
        return;

    const gchar *text = app_ctx->search_entry
        ? gtk_editable_get_text(GTK_EDITABLE(app_ctx->search_entry))
        : "";
    g_autofree gchar *q_fold = kajo_match_fold(text);
    gboolean empty_query = (q_fold[0] == '\0');

    GtkWidget *current_header_row = NULL;
    gboolean header_has_visible_child = FALSE;
    guint visible_items = 0;

    for (GtkWidget *child = gtk_widget_get_first_child(app_ctx->sidebar_list);
         child != NULL;
         child = gtk_widget_get_next_sibling(child)) {
        if (!GTK_IS_LIST_BOX_ROW(child))
            continue;
        if (g_object_get_data(G_OBJECT(child), "empty-hint"))
            continue;

        GtkWidget *row_child = gtk_list_box_row_get_child(GTK_LIST_BOX_ROW(child));
        if (gtk_widget_has_css_class(child, "sidebar-header-row")) {
            if (current_header_row) {
                gtk_widget_set_visible(
                    current_header_row,
                    !app_ctx->is_compact_rail && (empty_query || header_has_visible_child));
            }
            current_header_row = child;
            header_has_visible_child = FALSE;
            gtk_widget_set_visible(child, !app_ctx->is_compact_rail && empty_query);
        } else if (row_child) {
            GtkWidget *nav_icon  = g_object_get_data(G_OBJECT(row_child), "nav-icon");
            GtkWidget *nav_lbl   = g_object_get_data(G_OBJECT(row_child), "nav-label");
            GtkWidget *nav_badge = g_object_get_data(G_OBJECT(row_child), "nav-badge");
            if (nav_icon)
                gtk_widget_set_hexpand(nav_icon, app_ctx->is_compact_rail);
            if (nav_lbl)
                gtk_widget_set_visible(nav_lbl, !app_ctx->is_compact_rail);
            if (nav_badge) {
                const gchar *bt = gtk_label_get_text(GTK_LABEL(nav_badge));
                gtk_widget_set_visible(nav_badge, !app_ctx->is_compact_rail && bt && bt[0] != '\0');
            }

            if (empty_query) {
                gtk_widget_set_visible(child, TRUE);
                header_has_visible_child = TRUE;
                visible_items++;
            } else {
                const gchar *page_name  = g_object_get_data(G_OBJECT(row_child), "page-name");
                const gchar *label_text = g_object_get_data(G_OBJECT(row_child), "label-text");
                const gchar *sub_text   = g_object_get_data(G_OBJECT(row_child), "subtitle-text");
                const gchar *keywords   = g_object_get_data(G_OBJECT(row_child), "keywords");
                const char *fields[4] = { label_text, sub_text, keywords, page_name };
                gboolean match = kajo_match_folded_fields(
                    q_fold, fields, 4, KAJO_MATCH_FUZZY).matched;
                gtk_widget_set_visible(child, match);
                if (match) {
                    header_has_visible_child = TRUE;
                    visible_items++;
                }
            }
        }
    }

    if (current_header_row) {
        gtk_widget_set_visible(
            current_header_row,
            !app_ctx->is_compact_rail && (empty_query || header_has_visible_child));
    }

    if (app_ctx->sidebar_empty_row) {
        gtk_widget_set_visible(app_ctx->sidebar_empty_row,
                               !app_ctx->is_compact_rail && !empty_query && visible_items == 0);
    }
}

static void
apply_rail_ui_and_layout(SettingsApp *app_ctx)
{
    if (!app_ctx || !app_ctx->window)
        return;

    if (app_ctx->is_compact_rail)
        gtk_widget_add_css_class(app_ctx->window, "compact-rail");
    else
        gtk_widget_remove_css_class(app_ctx->window, "compact-rail");

    if (app_ctx->btn_rail) {
        if (!app_ctx->is_compact_rail)
            gtk_widget_add_css_class(app_ctx->btn_rail, "active");
        else
            gtk_widget_remove_css_class(app_ctx->btn_rail, "active");
    }

    int sidebar_w = sidebar_width_for_state(app_ctx);
    if (app_ctx->main_paned)
        gtk_paned_set_position(GTK_PANED(app_ctx->main_paned), sidebar_w);

    /* Zone 2 counter strip: 4x1 on L/XL, 2x2 on M/S so telemetry never truncates */
    int avail_w = MAX(0, app_ctx->current_width - sidebar_w - 28);
    rearrange_counter_grid(app_ctx, avail_w < 660);

    apply_sidebar_visibility_and_filter(app_ctx);
    settings_window_sync_active_page_chrome(app_ctx);
    sync_active_page_bento(app_ctx);
}

static void
apply_responsive_state(SettingsApp *app_ctx, KajoColTier tier, int width)
{
    if (!app_ctx || !app_ctx->window || width <= 0)
        return;

    app_ctx->col_tier       = tier;
    app_ctx->current_width  = width;
    app_ctx->is_narrow_mode = (tier == KAJO_COL_S);
    app_ctx->is_wide_mode   = (tier >= KAJO_COL_L);

    if (!app_ctx->rail_state_init) {
        app_ctx->rail_user_expanded  = TRUE;
        app_ctx->rail_auto_compacted = FALSE;
        app_ctx->rail_state_init     = TRUE;
    }

    gboolean should_auto_compact = (tier == KAJO_COL_S);
    if (should_auto_compact) {
        if (!app_ctx->is_compact_rail) {
            app_ctx->is_compact_rail = TRUE;
            app_ctx->rail_auto_compacted = TRUE;
        }
    } else if (app_ctx->rail_auto_compacted) {
        app_ctx->is_compact_rail = !app_ctx->rail_user_expanded;
        app_ctx->rail_auto_compacted = FALSE;
    } else {
        app_ctx->is_compact_rail = !app_ctx->rail_user_expanded;
    }

    if (app_ctx->is_wide_mode)
        gtk_widget_add_css_class(app_ctx->window, "wide-col");
    else
        gtk_widget_remove_css_class(app_ctx->window, "wide-col");

    /* Zone 1 responsive chrome */
    if (app_ctx->hdr_icon)
        gtk_widget_set_visible(app_ctx->hdr_icon, tier >= KAJO_COL_M);
    if (app_ctx->search_entry) {
        gtk_search_entry_set_placeholder_text(
            GTK_SEARCH_ENTRY(app_ctx->search_entry),
            (tier >= KAJO_COL_L) ? "Filter settings (Ctrl+F)…" : "Filter…");
    }

    /* Zone 4 status text visibility */
    if (app_ctx->footer_status_lbl)
        gtk_widget_set_visible(app_ctx->footer_status_lbl, tier >= KAJO_COL_L);

    apply_rail_ui_and_layout(app_ctx);
}

static void
on_responsive_tier_changed(KajoColTier tier, int width, gpointer user_data)
{
    apply_responsive_state((SettingsApp *)user_data, tier, width);
}

typedef struct {
    int w;
    int h;
} SaveWinSizeCtx;

static void
mutate_save_win_size(KajoThemeCfg *draft, gpointer user_data)
{
    const SaveWinSizeCtx *ctx = (const SaveWinSizeCtx *)user_data;
    draft->settings_width  = ctx->w;
    draft->settings_height = ctx->h;
}

static gboolean
on_window_close_request(GtkWindow *win, gpointer user_data G_GNUC_UNUSED)
{
    int w = gtk_widget_get_width(GTK_WIDGET(win));
    int h = gtk_widget_get_height(GTK_WIDGET(win));
    if (w >= 460 && w <= 3840 && h >= 360 && h <= 2160) {
        g_autoptr(KajoThemeCfgRef) tcfg = kajo_config_store_acquire_theme(NULL);
        int cur_w = tcfg ? tcfg->settings_width : 900;
        int cur_h = tcfg ? tcfg->settings_height : 640;
        if (w != cur_w || h != cur_h) {
            SaveWinSizeCtx ctx = { w, h };
            kajo_config_store_update_theme(NULL, mutate_save_win_size, &ctx, NULL);
        }
    }
    return FALSE;
}

static void
toggle_sidebar_rail(SettingsApp *app_ctx)
{
    if (!app_ctx)
        return;
    gboolean next_expanded = app_ctx->is_compact_rail;
    app_ctx->is_compact_rail = !next_expanded;
    if (app_ctx->col_tier == KAJO_COL_S) {
        app_ctx->rail_auto_compacted = !next_expanded;
    } else {
        app_ctx->rail_user_expanded  = next_expanded;
        app_ctx->rail_auto_compacted = FALSE;
    }
    apply_rail_ui_and_layout(app_ctx);
}

static void
on_rail_toggle_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    toggle_sidebar_rail((SettingsApp *)user_data);
}

static void
on_sidebar_row_selected(GtkListBox *box G_GNUC_UNUSED, GtkListBoxRow *row, gpointer user_data)
{
    if (!row)
        return;
    SettingsApp *app_ctx = user_data;
    GtkWidget *child = gtk_list_box_row_get_child(row);
    if (!child)
        return;

    const gchar *page_name = g_object_get_data(G_OBJECT(child), "page-name");
    if (!page_name || !app_ctx->stack)
        return;

    ensure_settings_page(app_ctx, page_name);
    if (!gtk_stack_get_child_by_name(GTK_STACK(app_ctx->stack), page_name))
        return;

    g_free(app_ctx->active_page);
    app_ctx->active_page = g_strdup(page_name);

    if (!app_ctx->nav_suppress_history && app_ctx->nav_history) {
        const char *cur = (app_ctx->nav_pos >= 0 &&
                           app_ctx->nav_pos < (int)app_ctx->nav_history->len)
            ? g_ptr_array_index(app_ctx->nav_history, (guint)app_ctx->nav_pos)
            : NULL;
        if (g_strcmp0(cur, page_name) != 0) {
            if (app_ctx->nav_pos >= 0 &&
                app_ctx->nav_pos + 1 < (int)app_ctx->nav_history->len) {
                g_ptr_array_set_size(app_ctx->nav_history, (guint)(app_ctx->nav_pos + 1));
            }
            g_ptr_array_add(app_ctx->nav_history, g_strdup(page_name));
            if (app_ctx->nav_history->len > 64)
                g_ptr_array_remove_index(app_ctx->nav_history, 0);
            app_ctx->nav_pos = (int)app_ctx->nav_history->len - 1;
        }
    }

    gtk_stack_set_visible_child_name(GTK_STACK(app_ctx->stack), page_name);
    if (app_ctx->stack_scroll) {
        GtkAdjustment *vadj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(app_ctx->stack_scroll));
        if (vadj)
            gtk_adjustment_set_value(vadj, 0.0);
    }

    settings_window_sync_active_page_chrome(app_ctx);
    sync_active_page_bento(app_ctx);
}

static void
on_search_changed(GtkSearchEntry *entry G_GNUC_UNUSED, gpointer user_data)
{
    SettingsApp *app_ctx = user_data;
    apply_sidebar_visibility_and_filter(app_ctx);
}

static void
on_footer_secondary_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    SettingsApp *app_ctx = user_data;
    GtkWidget *vis = app_ctx->stack ? gtk_stack_get_visible_child(GTK_STACK(app_ctx->stack)) : NULL;
    SettingsPageState *st = vis ? g_object_get_data(G_OBJECT(vis), "settings-page-state") : NULL;
    if (st && st->on_secondary)
        st->on_secondary(st->user_data);
}

static void
on_footer_revert_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    SettingsApp *app_ctx = user_data;
    GtkWidget *vis = app_ctx->stack ? gtk_stack_get_visible_child(GTK_STACK(app_ctx->stack)) : NULL;
    SettingsPageState *st = vis ? g_object_get_data(G_OBJECT(vis), "settings-page-state") : NULL;
    if (st && st->on_revert)
        st->on_revert(st->user_data);
}

static void
on_footer_save_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data)
{
    SettingsApp *app_ctx = user_data;
    GtkWidget *vis = app_ctx->stack ? gtk_stack_get_visible_child(GTK_STACK(app_ctx->stack)) : NULL;
    SettingsPageState *st = vis ? g_object_get_data(G_OBJECT(vis), "settings-page-state") : NULL;
    if (st && st->on_save)
        st->on_save(st->user_data);
}

static void
focus_settings_filter(SettingsApp *app_ctx)
{
    if (!app_ctx || !app_ctx->search_entry)
        return;
    gtk_widget_grab_focus(app_ctx->search_entry);
    gtk_editable_select_region(GTK_EDITABLE(app_ctx->search_entry), 0, -1);
}

static void
navigate_history(SettingsApp *app_ctx, int delta)
{
    if (!app_ctx || !app_ctx->nav_history || app_ctx->nav_history->len == 0)
        return;
    int next = app_ctx->nav_pos + delta;
    if (next < 0 || next >= (int)app_ctx->nav_history->len)
        return;

    const char *target = g_ptr_array_index(app_ctx->nav_history, (guint)next);
    if (!target)
        return;

    app_ctx->nav_pos = next;
    app_ctx->nav_suppress_history = TRUE;
    select_sidebar_row_by_name(app_ctx, target);
    app_ctx->nav_suppress_history = FALSE;
}

static void
navigate_adjacent_page(SettingsApp *app_ctx, int delta)
{
    if (!app_ctx || !app_ctx->sidebar_list)
        return;
    GtkListBox *lb = GTK_LIST_BOX(app_ctx->sidebar_list);
    GtkListBoxRow *cur = gtk_list_box_get_selected_row(lb);
    GtkWidget *w = cur ? GTK_WIDGET(cur) : gtk_widget_get_first_child(app_ctx->sidebar_list);
    if (!w)
        return;

    for (GtkWidget *step = cur
             ? ((delta < 0) ? gtk_widget_get_prev_sibling(w) : gtk_widget_get_next_sibling(w))
             : w;
         step != NULL;
         step = (delta < 0) ? gtk_widget_get_prev_sibling(step) : gtk_widget_get_next_sibling(step)) {
        if (GTK_IS_LIST_BOX_ROW(step) &&
            gtk_widget_get_visible(step) &&
            gtk_list_box_row_get_selectable(GTK_LIST_BOX_ROW(step))) {
            gtk_list_box_select_row(lb, GTK_LIST_BOX_ROW(step));
            return;
        }
    }
}

static void
show_shortcuts_dialog(SettingsApp *app_ctx)
{
    if (!app_ctx || !app_ctx->window)
        return;
    static const KajoShortcutEntry shortcuts[] = {
        { "NAVIGATION", "Ctrl+B",            "Toggle compact icon rail vs full category sidebar" },
        { "NAVIGATION", "Alt+Left / Right",  "Navigate settings page history Back / Forward" },
        { "NAVIGATION", "Ctrl+PgUp / PgDn",  "Previous / Next visible settings page" },
        { "SEARCH",     "Ctrl+F",            "Focus sidebar settings filter" },
        { "SEARCH",     "Esc",               "Clear filter query / return focus to page" },
        { "ACTIONS",    "Ctrl+S",            "Save & Apply pending changes on current page" },
        { "WINDOW",     "F1",                "Show / close this Keyboard Shortcuts reference" },
        { "WINDOW",     "Ctrl+W / Ctrl+Q",   "Close System Settings window" },
    };
    kajo_chrome_show_shortcuts_dialog(
        GTK_WINDOW(app_ctx->window),
        "KAJO SETTINGS",
        shortcuts,
        G_N_ELEMENTS(shortcuts));
}

static void on_ov_toggle_rail(GtkButton *b G_GNUC_UNUSED, gpointer ud) { toggle_sidebar_rail((SettingsApp *)ud); }
static void on_ov_filter(GtkButton *b G_GNUC_UNUSED, gpointer ud)      { focus_settings_filter((SettingsApp *)ud); }
static void on_ov_nav_back(GtkButton *b G_GNUC_UNUSED, gpointer ud)    { navigate_history((SettingsApp *)ud, -1); }
static void on_ov_nav_fwd(GtkButton *b G_GNUC_UNUSED, gpointer ud)     { navigate_history((SettingsApp *)ud, +1); }
static void on_ov_shortcuts(GtkButton *b G_GNUC_UNUSED, gpointer ud)   { show_shortcuts_dialog((SettingsApp *)ud); }

static gboolean
on_window_key_pressed(GtkEventControllerKey *ctrl G_GNUC_UNUSED,
                      guint                  keyval,
                      guint                  keycode G_GNUC_UNUSED,
                      GdkModifierType        state,
                      gpointer               user_data)
{
    SettingsApp *app_ctx = user_data;
    GdkModifierType mods = state & gtk_accelerator_get_default_mod_mask();

    if (mods == GDK_CONTROL_MASK) {
        if (keyval == GDK_KEY_f || keyval == GDK_KEY_F) {
            focus_settings_filter(app_ctx);
            return TRUE;
        }
        if (keyval == GDK_KEY_b || keyval == GDK_KEY_B) {
            toggle_sidebar_rail(app_ctx);
            return TRUE;
        }
        if (keyval == GDK_KEY_q || keyval == GDK_KEY_Q ||
            keyval == GDK_KEY_w || keyval == GDK_KEY_W) {
            gtk_window_close(GTK_WINDOW(app_ctx->window));
            return TRUE;
        }
        if (keyval == GDK_KEY_s || keyval == GDK_KEY_S) {
            GtkWidget *vis = app_ctx->stack ? gtk_stack_get_visible_child(GTK_STACK(app_ctx->stack)) : NULL;
            SettingsPageState *st = vis ? g_object_get_data(G_OBJECT(vis), "settings-page-state") : NULL;
            if (st && st->has_save_revert && st->on_save) {
                st->on_save(st->user_data);
                return TRUE;
            }
            return FALSE;
        }
        if (keyval == GDK_KEY_Page_Up || keyval == GDK_KEY_KP_Page_Up) {
            navigate_adjacent_page(app_ctx, -1);
            return TRUE;
        }
        if (keyval == GDK_KEY_Page_Down || keyval == GDK_KEY_KP_Page_Down) {
            navigate_adjacent_page(app_ctx, +1);
            return TRUE;
        }
    }

    if (mods == GDK_ALT_MASK &&
        !kajo_chrome_is_text_input_focused(GTK_WINDOW(app_ctx->window))) {
        if (keyval == GDK_KEY_Left || keyval == GDK_KEY_KP_Left) {
            navigate_history(app_ctx, -1);
            return TRUE;
        }
        if (keyval == GDK_KEY_Right || keyval == GDK_KEY_KP_Right) {
            navigate_history(app_ctx, +1);
            return TRUE;
        }
    }

    if (mods == 0 && keyval == GDK_KEY_F1) {
        show_shortcuts_dialog(app_ctx);
        return TRUE;
    }

    if (mods == 0 && keyval == GDK_KEY_Escape && app_ctx->search_entry) {
        const gchar *txt = gtk_editable_get_text(GTK_EDITABLE(app_ctx->search_entry));
        if (txt && txt[0] != '\0') {
            gtk_editable_set_text(GTK_EDITABLE(app_ctx->search_entry), "");
            return TRUE;
        }
        GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(app_ctx->window));
        if (focus && (focus == app_ctx->search_entry ||
                      gtk_widget_is_ancestor(focus, app_ctx->search_entry))) {
            GtkWidget *target = app_ctx->stack_scroll ? app_ctx->stack_scroll : app_ctx->sidebar_list;
            if (target)
                gtk_widget_grab_focus(target);
            return TRUE;
        }
    }
    return FALSE;
}

static void
add_sidebar_category(GtkListBox *box, const gchar *name)
{
    GtkWidget *lbl = create_sidebar_category_header(name);
    GtkWidget *row = gtk_list_box_row_new();
    gtk_widget_add_css_class(row, "sidebar-header-row");
    gtk_list_box_row_set_selectable(GTK_LIST_BOX_ROW(row), FALSE);
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), FALSE);
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), lbl);
    gtk_list_box_append(box, row);
}

static GtkListBoxRow *
append_nav_item(GtkListBox  *box,
                const gchar *glyph,
                const gchar *label_text,
                const gchar *badge_text,
                const gchar *badge_style,
                const gchar *tooltip_text,
                const gchar *page_name,
                const gchar *keywords)
{
    GtkWidget *inner = create_settings_nav_row(
        glyph, label_text, badge_text, badge_style, tooltip_text, page_name, keywords);
    GtkWidget *row = gtk_list_box_row_new();
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), inner);
    if (tooltip_text && tooltip_text[0] != '\0')
        gtk_widget_set_tooltip_text(row, tooltip_text);
    gtk_list_box_append(box, row);
    return GTK_LIST_BOX_ROW(row);
}

static void
select_sidebar_row_by_name(SettingsApp *app_ctx, const gchar *target_page)
{
    if (!app_ctx || !app_ctx->sidebar_list || !target_page)
        return;

    for (GtkWidget *child = gtk_widget_get_first_child(app_ctx->sidebar_list);
         child != NULL;
         child = gtk_widget_get_next_sibling(child)) {
        if (!GTK_IS_LIST_BOX_ROW(child))
            continue;
        if (!gtk_list_box_row_get_selectable(GTK_LIST_BOX_ROW(child)))
            continue;
        GtkWidget *row_child = gtk_list_box_row_get_child(GTK_LIST_BOX_ROW(child));
        if (!row_child)
            continue;

        const gchar *name = g_object_get_data(G_OBJECT(row_child), "page-name");
        if (g_strcmp0(name, target_page) == 0) {
            ensure_settings_page(app_ctx, target_page);
            gtk_list_box_select_row(GTK_LIST_BOX(app_ctx->sidebar_list), GTK_LIST_BOX_ROW(child));
            return;
        }
    }
}

GtkWidget *
desktop_settings_window_new_with_page(GtkApplication *app, const char *initial_page)
{
    SettingsApp *app_ctx = g_new0(SettingsApp, 1);

    g_autoptr(KajoThemeCfgRef) tcfg = kajo_config_store_acquire_theme(NULL);
    g_autoptr(KajoShellCfgRef) scfg = kajo_config_store_acquire_shell(NULL);
    g_autoptr(KajoIdeCfgRef)   icfg = kajo_config_store_acquire_ide(NULL);
    g_autoptr(KajoModCfgRef)   mcfg = kajo_config_store_acquire_mod(NULL);

    int init_w = CLAMP(tcfg ? tcfg->settings_width : 900, 480, 3840);
    int init_h = CLAMP(tcfg ? tcfg->settings_height : 640, 360, 2160);

    const gchar *theme_badge = settings_accent_short_name(tcfg ? tcfg->accent_color : "#0078d4");
    const gchar *panel_badge = (scfg && scfg->panel_position == PANEL_POSITION_BOTTOM) ? "BTM" : "TOP";
    guint total_widgets = ((scfg && scfg->layout_left) ? scfg->layout_left->len : 0) +
                          ((scfg && scfg->layout_center) ? scfg->layout_center->len : 0) +
                          ((scfg && scfg->layout_right) ? scfg->layout_right->len : 0);
    g_autofree gchar *widgets_badge = g_strdup_printf("%u", total_widgets);
    gboolean dnd_on = scfg ? scfg->dnd_enabled : FALSE;
    gint tout_ms = scfg ? scfg->toast_timeout_ms : 8000;
    g_autofree gchar *notif_badge = dnd_on
        ? g_strdup("DND")
        : g_strdup_printf("%dS", MAX(1, tout_ms / 1000));
    const gchar *ide_badge = (icfg && icfg->color_scheme && strstr(icfg->color_scheme, "light"))
        ? "LIGHT" : "DARK";
    const gchar *mod_badge = "A500";
    if (mcfg) {
        switch (mcfg->filter_mode) {
        case KAJO_MOD_FILTER_A1200:  mod_badge = "A1200"; break;
        case KAJO_MOD_FILTER_NEAR:   mod_badge = "NEAR";  break;
        case KAJO_MOD_FILTER_LINEAR: mod_badge = "LIN";   break;
        case KAJO_MOD_FILTER_SINC:   mod_badge = "SINC";  break;
        case KAJO_MOD_FILTER_A500:
        default:                     mod_badge = "A500";  break;
        }
    }

    app_ctx->current_width = init_w;
    app_ctx->nav_history   = g_ptr_array_new_with_free_func(g_free);
    app_ctx->nav_pos       = -1;
    app_ctx->window = gtk_application_window_new(app);
    gtk_window_set_title(GTK_WINDOW(app_ctx->window), "SYSTEM SETTINGS");
    gtk_window_set_default_size(GTK_WINDOW(app_ctx->window), init_w, init_h);
    kajo_chrome_window_init(GTK_WINDOW(app_ctx->window), "shell-settings-app");

    app_ctx->root_vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_hexpand(app_ctx->root_vbox, TRUE);
    gtk_widget_set_vexpand(app_ctx->root_vbox, TRUE);

    /* ─── ZONE 1: Frameless Window Chrome Header Bar (.kajo-header-bar) ─── */
    GtkWidget *window_handle = gtk_window_handle_new();
    GtkWidget *header_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(header_bar, "kajo-header-bar");
    gtk_widget_set_valign(header_bar, GTK_ALIGN_CENTER);

    app_ctx->btn_rail = gtk_button_new_with_label("☰");
    gtk_widget_add_css_class(app_ctx->btn_rail, "flat");
    gtk_widget_add_css_class(app_ctx->btn_rail, "kajo-tool-btn");
    gtk_widget_set_valign(app_ctx->btn_rail, GTK_ALIGN_CENTER);
    gtk_widget_set_tooltip_text(app_ctx->btn_rail, "Toggle Compact Icon Rail vs Full Sidebar (Ctrl+B)");
    g_signal_connect(app_ctx->btn_rail, "clicked", G_CALLBACK(on_rail_toggle_clicked), app_ctx);

    app_ctx->hdr_icon = gtk_image_new_from_icon_name("emblem-system-symbolic");
    gtk_image_set_pixel_size(GTK_IMAGE(app_ctx->hdr_icon), 16);
    gtk_widget_set_valign(app_ctx->hdr_icon, GTK_ALIGN_CENTER);

    app_ctx->hdr_title_lbl = gtk_label_new("SYSTEM SETTINGS");
    gtk_widget_add_css_class(app_ctx->hdr_title_lbl, "kajo-header-title");
    gtk_widget_add_css_class(app_ctx->hdr_title_lbl, "settings-header-title");
    gtk_widget_set_halign(app_ctx->hdr_title_lbl, GTK_ALIGN_START);
    gtk_widget_set_valign(app_ctx->hdr_title_lbl, GTK_ALIGN_CENTER);

    app_ctx->hdr_page_badge = gtk_label_new("01 / 15 • DISPLAYS");
    gtk_widget_add_css_class(app_ctx->hdr_page_badge, "kajo-badge");
    gtk_widget_add_css_class(app_ctx->hdr_page_badge, "accent");
    gtk_widget_set_valign(app_ctx->hdr_page_badge, GTK_ALIGN_CENTER);
    gtk_label_set_ellipsize(GTK_LABEL(app_ctx->hdr_page_badge), PANGO_ELLIPSIZE_END);
    gtk_label_set_width_chars(GTK_LABEL(app_ctx->hdr_page_badge), 3);

    GtkWidget *search_center_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(search_center_box, TRUE);
    gtk_widget_set_halign(search_center_box, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(search_center_box, GTK_ALIGN_CENTER);

    app_ctx->search_entry = gtk_search_entry_new();
    gtk_widget_add_css_class(app_ctx->search_entry, "kajo-search-entry");
    gtk_editable_set_width_chars(GTK_EDITABLE(app_ctx->search_entry), 4);
    gtk_editable_set_max_width_chars(GTK_EDITABLE(app_ctx->search_entry), 26);
    gtk_widget_set_hexpand(app_ctx->search_entry, TRUE);
    gtk_widget_set_valign(app_ctx->search_entry, GTK_ALIGN_CENTER);
    gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(app_ctx->search_entry),
                                          "Filter settings (Ctrl+F)…");
    g_signal_connect(app_ctx->search_entry, "search-changed", G_CALLBACK(on_search_changed), app_ctx);
    gtk_box_append(GTK_BOX(search_center_box), app_ctx->search_entry);

    GtkWidget *ov_box = NULL;
    app_ctx->btn_overflow = kajo_chrome_overflow_button_new(&ov_box);
    GtkPopover *ov_pop = gtk_menu_button_get_popover(GTK_MENU_BUTTON(app_ctx->btn_overflow));
    kajo_chrome_overflow_add_item(ov_box, ov_pop, "Toggle Sidebar Rail", "Ctrl+B",
                                  G_CALLBACK(on_ov_toggle_rail), app_ctx);
    kajo_chrome_overflow_add_item(ov_box, ov_pop, "Filter Settings", "Ctrl+F",
                                  G_CALLBACK(on_ov_filter), app_ctx);
    kajo_chrome_overflow_add_item(ov_box, ov_pop, "Previous Page", "Alt+Left",
                                  G_CALLBACK(on_ov_nav_back), app_ctx);
    kajo_chrome_overflow_add_item(ov_box, ov_pop, "Next Page", "Alt+Right",
                                  G_CALLBACK(on_ov_nav_fwd), app_ctx);
    gtk_box_append(GTK_BOX(ov_box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    app_ctx->ov_btn_save = kajo_chrome_overflow_add_item(
        ov_box, ov_pop, "Save & Apply", "Ctrl+S",
        G_CALLBACK(on_footer_save_clicked), app_ctx);
    app_ctx->ov_btn_revert = kajo_chrome_overflow_add_item(
        ov_box, ov_pop, "Revert Changes", NULL,
        G_CALLBACK(on_footer_revert_clicked), app_ctx);
    gtk_box_append(GTK_BOX(ov_box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    kajo_chrome_overflow_add_item(ov_box, ov_pop, "Keyboard Shortcuts", "F1",
                                  G_CALLBACK(on_ov_shortcuts), app_ctx);

    app_ctx->btn_float = kajo_chrome_float_button_new();
    app_ctx->btn_close = kajo_chrome_close_button_new(GTK_WINDOW(app_ctx->window));

    gtk_box_append(GTK_BOX(header_bar), app_ctx->btn_rail);
    gtk_box_append(GTK_BOX(header_bar), app_ctx->hdr_icon);
    gtk_box_append(GTK_BOX(header_bar), app_ctx->hdr_title_lbl);
    gtk_box_append(GTK_BOX(header_bar), app_ctx->hdr_page_badge);
    gtk_box_append(GTK_BOX(header_bar), search_center_box);
    gtk_box_append(GTK_BOX(header_bar), app_ctx->btn_overflow);
    gtk_box_append(GTK_BOX(header_bar), app_ctx->btn_float);
    gtk_box_append(GTK_BOX(header_bar), app_ctx->btn_close);

    gtk_window_handle_set_child(GTK_WINDOW_HANDLE(window_handle), header_bar);
    gtk_box_append(GTK_BOX(app_ctx->root_vbox), window_handle);

    /* ─── MAIN SPLIT: Adaptive Navigation Sidebar + Right Page Viewport ─── */
    app_ctx->main_paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_widget_add_css_class(app_ctx->main_paned, "kajo-paned");
    gtk_paned_set_resize_start_child(GTK_PANED(app_ctx->main_paned), FALSE);
    gtk_paned_set_shrink_start_child(GTK_PANED(app_ctx->main_paned), TRUE);
    gtk_paned_set_shrink_end_child(GTK_PANED(app_ctx->main_paned), TRUE);
    gtk_paned_set_position(GTK_PANED(app_ctx->main_paned), 224);
    gtk_widget_set_hexpand(app_ctx->main_paned, TRUE);
    gtk_widget_set_vexpand(app_ctx->main_paned, TRUE);

    /* Left Sidebar VBox (224px/196px normal via paned position, 46px minimum icon rail) */
    app_ctx->sidebar_vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(app_ctx->sidebar_vbox, "kajo-sidebar");
    gtk_widget_add_css_class(app_ctx->sidebar_vbox, "settings-sidebar-vbox");
    gtk_widget_set_size_request(app_ctx->sidebar_vbox, 46, -1);

    app_ctx->sidebar_list = gtk_list_box_new();
    gtk_widget_add_css_class(app_ctx->sidebar_list, "navigation-sidebar");
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(app_ctx->sidebar_list), GTK_SELECTION_BROWSE);

    GtkListBox *nav = GTK_LIST_BOX(app_ctx->sidebar_list);

    /* Category 1: HARDWARE & SYSTEM */
    add_sidebar_category(nav, "HARDWARE & SYSTEM");
    append_nav_item(nav, "video-display-symbolic", "Displays & Posture", "OUT", NULL,
                    "Displays, Idle & Foldable Posture", "displays",
                    "display monitor screen resolution refresh scale scaling vrr orientation idle screensaver hinge posture foldable");
    append_nav_item(nav, "network-wireless-symbolic", "Network & Wi-Fi", "NM", NULL,
                    "Network & Wi-Fi (NetworkManager)", "network",
                    "network wifi wireless ethernet connection access point ssid internet ip wpa");
    append_nav_item(nav, "bluetooth-active-symbolic", "Bluetooth", "BT", NULL,
                    "Bluetooth Adapter & Devices (BlueZ 5)", "bluetooth",
                    "bluetooth devices paired pairing discovery scan controller connect bluez");
    append_nav_item(nav, "audio-volume-high-symbolic", "Audio & PipeWire", "PW", NULL,
                    "Audio Routing & PipeWire", "audio",
                    "audio sound volume speaker microphone mic headset pipewire pulse sink source mixer channels");
    append_nav_item(nav, "input-keyboard-symbolic", "Input", "XKB", NULL,
                    "Keyboard Layouts, Key Repeat, Touchpad & Mouse (comp.toml)", "input",
                    "input keyboard layout xkb options shortcut repeat rate delay numlock touchpad tap natural scroll dwt palm mouse pointer speed accel flat adaptive libinput");

    /* Category 2: SHELL & COMPOSITOR */
    add_sidebar_category(nav, "SHELL & COMPOSITOR");
    append_nav_item(nav, "preferences-desktop-appearance-symbolic", "Theme & Surfaces", theme_badge, "accent",
                    "Accent Palette, Glass Surfaces & Typography", "theme",
                    "theme accent color palette font typography css metro aero style appearance glass opacity surface darkness tint border preset");
    append_nav_item(nav, "view-continuous-symbolic", "Panel, Touch & OSK", panel_badge, NULL,
                    "Panel Geometry, Touch Gestures & Virtual Keyboard", "panel",
                    "panel geometry autohide height position top bottom edge bar touch gesture swipe osk keyboard virtual");
    append_nav_item(nav, "view-grid-symbolic", "Panel Widgets", widgets_badge, NULL,
                    "Panel Bar Widgets (Left / Center / Right)", "widgets",
                    "widgets layout ordering panel left center right items modules add remove");
    append_nav_item(nav, "preferences-system-notifications-symbolic", "Notifications", notif_badge, dnd_on ? "peak-warn" : NULL,
                    "Notification Daemon & Toast Popups", "notifications",
                    "notifications toast banner timeout history dnd do not disturb alert daemon focus");
    append_nav_item(nav, "view-paged-symbolic", "Compositor & Effects", "COMP", NULL,
                    "Compositor Layout, Glass, Shadows, Color Filters & Transitions", "niri",
                    "compositor niri kajo-comp rules layout gaps border blur glass shadow dim xray color filter night light window floating tiling kdl toml shader shaders glsl animation transitions overview spring bounce zoom");
    append_nav_item(nav, "system-search-symbolic", "Search & Indexing", "IDX", NULL,
                    "Real-Time File Indexer (kajo-indexd), Exclusions & Launcher '/' Search", "search",
                    "search index files inotify sqlite fts5 launcher roots exclude kajo-indexd sid stil search.toml");

    /* Category 3: KAJO SUITE APPS */
    add_sidebar_category(nav, "KAJO SUITE APPS");
    append_nav_item(nav, "utilities-terminal-symbolic", "Kajo IDE", ide_badge, NULL,
                    "Kajo IDE Modal Code Editor, Gutter & Color Schemes", "ide",
                    "ide editor code syntax color scheme theme font size monospace tab indent minimap gutter kajo-ide");
    append_nav_item(nav, "audio-x-generic-symbolic", "Kajo Mod", mod_badge, NULL,
                    "Kajo Mod — Amiga UADE, C64 SID & Tracker Defaults", "mod",
                    "mod uade amiga paula sid c64 residfp openmpt tracker hvsc stereo archive kajo-mod");
    append_nav_item(nav, "web-browser-symbolic", "Kajo Web", "WEB", NULL,
                    "Kajo Web — Browser Rail, GPU, Ad Blocker, Permissions & Downloads", "web",
                    "web browser chromium cef tabs rail autohide gpu vaapi hardware acceleration adblock privacy webrtc permissions downloads cookies user-agent kajo-web");
    append_nav_item(nav, "input-gaming-symbolic", "Kajo Amiga", "68K", NULL,
                    "Kajo Amiga — Amiberry 8.5+ RSP, 68000/C Toolchain & adflib", "amiga",
                    "amiga 68000 68020 amiberry vasmm68k elf2hunk vlink adflib kickstart hrm ocs aga gdb rsp kajo-amiga");

    /* Category 4: SYSTEM INFO */
    add_sidebar_category(nav, "SYSTEM INFO");
    append_nav_item(nav, "dialog-information-symbolic", "About Kajo // OS", "v0.1", NULL,
                    "About Kajo // OS & Suite Inventory", "about",
                    "about system hardware specs cpu memory ram kernel version os linux desktop suite");

    app_ctx->sidebar_empty_row = gtk_list_box_row_new();
    gtk_list_box_row_set_selectable(GTK_LIST_BOX_ROW(app_ctx->sidebar_empty_row), FALSE);
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(app_ctx->sidebar_empty_row), FALSE);
    g_object_set_data(G_OBJECT(app_ctx->sidebar_empty_row), "empty-hint", GINT_TO_POINTER(1));
    GtkWidget *empty_lbl = gtk_label_new("No matching settings");
    gtk_widget_add_css_class(empty_lbl, "kajo-muted-hint");
    gtk_label_set_xalign(GTK_LABEL(empty_lbl), 0.0f);
    gtk_label_set_wrap(GTK_LABEL(empty_lbl), TRUE);
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(app_ctx->sidebar_empty_row), empty_lbl);
    gtk_widget_set_visible(app_ctx->sidebar_empty_row, FALSE);
    gtk_list_box_append(nav, app_ctx->sidebar_empty_row);

    g_signal_connect(app_ctx->sidebar_list, "row-selected", G_CALLBACK(on_sidebar_row_selected), app_ctx);

    GtkWidget *sidebar_scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sidebar_scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sidebar_scroll), app_ctx->sidebar_list);
    gtk_widget_set_vexpand(sidebar_scroll, TRUE);
    gtk_box_append(GTK_BOX(app_ctx->sidebar_vbox), sidebar_scroll);

    /* Right Page Viewport: Zone 2 (Pinned Deck) + Zone 3 (Scroll Canvas) + Zone 4 (Footer) */
    app_ctx->right_viewport = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_hexpand(app_ctx->right_viewport, TRUE);
    gtk_widget_set_vexpand(app_ctx->right_viewport, TRUE);

    /* ZONE 2: Pinned Page Header & 4-Cell Live Telemetry Strip */
    app_ctx->deck_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_add_css_class(app_ctx->deck_box, "settings-page-deck");
    gtk_widget_set_hexpand(app_ctx->deck_box, TRUE);

    GtkWidget *deck_top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_valign(deck_top, GTK_ALIGN_CENTER);

    GtkWidget *deck_titles = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_hexpand(deck_titles, TRUE);
    gtk_widget_set_valign(deck_titles, GTK_ALIGN_CENTER);

    app_ctx->deck_title_lbl = gtk_label_new("");
    gtk_widget_add_css_class(app_ctx->deck_title_lbl, "shell-popover-title");
    gtk_widget_set_hexpand(app_ctx->deck_title_lbl, TRUE);
    gtk_widget_set_halign(app_ctx->deck_title_lbl, GTK_ALIGN_FILL);
    gtk_widget_set_valign(app_ctx->deck_title_lbl, GTK_ALIGN_CENTER);
    gtk_label_set_xalign(GTK_LABEL(app_ctx->deck_title_lbl), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(app_ctx->deck_title_lbl), PANGO_ELLIPSIZE_END);
    gtk_label_set_width_chars(GTK_LABEL(app_ctx->deck_title_lbl), 6);

    app_ctx->deck_sub_lbl = gtk_label_new("");
    gtk_widget_add_css_class(app_ctx->deck_sub_lbl, "shell-popover-subtitle");
    gtk_widget_set_hexpand(app_ctx->deck_sub_lbl, TRUE);
    gtk_widget_set_halign(app_ctx->deck_sub_lbl, GTK_ALIGN_FILL);
    gtk_widget_set_valign(app_ctx->deck_sub_lbl, GTK_ALIGN_CENTER);
    gtk_label_set_xalign(GTK_LABEL(app_ctx->deck_sub_lbl), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(app_ctx->deck_sub_lbl), PANGO_ELLIPSIZE_END);
    gtk_label_set_width_chars(GTK_LABEL(app_ctx->deck_sub_lbl), 6);

    gtk_box_append(GTK_BOX(deck_titles), app_ctx->deck_title_lbl);
    gtk_box_append(GTK_BOX(deck_titles), app_ctx->deck_sub_lbl);

    GtkWidget *deck_badges = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_valign(deck_badges, GTK_ALIGN_CENTER);

    app_ctx->deck_badge1_lbl = gtk_label_new("");
    gtk_widget_add_css_class(app_ctx->deck_badge1_lbl, "shell-popover-badge");
    gtk_widget_add_css_class(app_ctx->deck_badge1_lbl, "accent");
    gtk_widget_set_valign(app_ctx->deck_badge1_lbl, GTK_ALIGN_CENTER);
    gtk_label_set_ellipsize(GTK_LABEL(app_ctx->deck_badge1_lbl), PANGO_ELLIPSIZE_END);
    gtk_label_set_width_chars(GTK_LABEL(app_ctx->deck_badge1_lbl), 4);

    app_ctx->deck_badge2_lbl = gtk_label_new("");
    gtk_widget_add_css_class(app_ctx->deck_badge2_lbl, "shell-popover-badge");
    gtk_widget_add_css_class(app_ctx->deck_badge2_lbl, "success");
    gtk_widget_set_valign(app_ctx->deck_badge2_lbl, GTK_ALIGN_CENTER);
    gtk_label_set_ellipsize(GTK_LABEL(app_ctx->deck_badge2_lbl), PANGO_ELLIPSIZE_END);
    gtk_label_set_width_chars(GTK_LABEL(app_ctx->deck_badge2_lbl), 4);

    gtk_box_append(GTK_BOX(deck_badges), app_ctx->deck_badge1_lbl);
    gtk_box_append(GTK_BOX(deck_badges), app_ctx->deck_badge2_lbl);

    gtk_box_append(GTK_BOX(deck_top), deck_titles);
    gtk_box_append(GTK_BOX(deck_top), deck_badges);
    gtk_box_append(GTK_BOX(app_ctx->deck_box), deck_top);

    app_ctx->counter_grid = gtk_grid_new();
    gtk_widget_add_css_class(app_ctx->counter_grid, "settings-counter-strip");
    gtk_grid_set_column_homogeneous(GTK_GRID(app_ctx->counter_grid), TRUE);
    gtk_widget_set_hexpand(app_ctx->counter_grid, TRUE);

    for (int i = 0; i < 4; i++) {
        GtkWidget *cell = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_widget_add_css_class(cell, "settings-counter-cell");
        gtk_widget_set_hexpand(cell, TRUE);
        gtk_widget_set_valign(cell, GTK_ALIGN_CENTER);

        GtkWidget *lk = gtk_label_new("");
        gtk_widget_add_css_class(lk, "settings-counter-key");
        gtk_widget_set_valign(lk, GTK_ALIGN_CENTER);
        gtk_widget_set_halign(lk, GTK_ALIGN_START);

        GtkWidget *lv = gtk_label_new("");
        gtk_widget_add_css_class(lv, "settings-counter-val");
        gtk_widget_set_hexpand(lv, TRUE);
        gtk_widget_set_halign(lv, GTK_ALIGN_FILL);
        gtk_widget_set_valign(lv, GTK_ALIGN_CENTER);
        gtk_label_set_xalign(GTK_LABEL(lv), 0.0f);
        gtk_label_set_ellipsize(GTK_LABEL(lv), PANGO_ELLIPSIZE_END);
        gtk_label_set_width_chars(GTK_LABEL(lv), 4);

        gtk_box_append(GTK_BOX(cell), lk);
        gtk_box_append(GTK_BOX(cell), lv);

        app_ctx->cnt_cells[i]    = cell;
        app_ctx->cnt_key_lbls[i] = lk;
        app_ctx->cnt_val_lbls[i] = lv;
    }
    rearrange_counter_grid(app_ctx, FALSE);
    gtk_box_append(GTK_BOX(app_ctx->deck_box), settings_flex_bin_new(app_ctx->counter_grid));
    gtk_box_append(GTK_BOX(app_ctx->right_viewport), app_ctx->deck_box);

    /* ZONE 3: Scrollable Page Content Canvas (non-homogeneous GtkStack) */
    app_ctx->stack = gtk_stack_new();
    gtk_stack_set_hhomogeneous(GTK_STACK(app_ctx->stack), FALSE);
    gtk_stack_set_vhomogeneous(GTK_STACK(app_ctx->stack), FALSE);
    gtk_stack_set_transition_type(GTK_STACK(app_ctx->stack), GTK_STACK_TRANSITION_TYPE_CROSSFADE);
    gtk_stack_set_transition_duration(GTK_STACK(app_ctx->stack), 90);

    app_ctx->stack_scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(app_ctx->stack_scroll),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(app_ctx->stack_scroll),
                                  settings_flex_bin_new(app_ctx->stack));
    gtk_widget_set_hexpand(app_ctx->stack_scroll, TRUE);
    gtk_widget_set_vexpand(app_ctx->stack_scroll, TRUE);
    gtk_box_append(GTK_BOX(app_ctx->right_viewport), app_ctx->stack_scroll);

    /* ZONE 4: Docked Action & Persistence Footer Bar (.settings-footer-bar) */
    app_ctx->footer_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(app_ctx->footer_bar, "settings-footer-bar");
    gtk_widget_set_hexpand(app_ctx->footer_bar, TRUE);
    gtk_widget_set_valign(app_ctx->footer_bar, GTK_ALIGN_CENTER);

    GtkWidget *footer_left = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_hexpand(footer_left, TRUE);
    gtk_widget_set_valign(footer_left, GTK_ALIGN_CENTER);

    app_ctx->footer_state_badge = gtk_label_new("✓ ALL CHANGES SAVED");
    gtk_widget_add_css_class(app_ctx->footer_state_badge, "shell-popover-badge");
    gtk_widget_add_css_class(app_ctx->footer_state_badge, "success");
    gtk_widget_set_valign(app_ctx->footer_state_badge, GTK_ALIGN_CENTER);
    gtk_label_set_ellipsize(GTK_LABEL(app_ctx->footer_state_badge), PANGO_ELLIPSIZE_END);
    gtk_label_set_width_chars(GTK_LABEL(app_ctx->footer_state_badge), 4);

    app_ctx->footer_status_lbl = gtk_label_new("~/.config/kajo/*.toml • Live IPC ready");
    gtk_widget_add_css_class(app_ctx->footer_status_lbl, "row-subtitle");
    gtk_widget_set_hexpand(app_ctx->footer_status_lbl, TRUE);
    gtk_widget_set_halign(app_ctx->footer_status_lbl, GTK_ALIGN_FILL);
    gtk_widget_set_valign(app_ctx->footer_status_lbl, GTK_ALIGN_CENTER);
    gtk_label_set_xalign(GTK_LABEL(app_ctx->footer_status_lbl), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(app_ctx->footer_status_lbl), PANGO_ELLIPSIZE_END);
    gtk_label_set_width_chars(GTK_LABEL(app_ctx->footer_status_lbl), 1);

    gtk_box_append(GTK_BOX(footer_left), app_ctx->footer_state_badge);
    gtk_box_append(GTK_BOX(footer_left), app_ctx->footer_status_lbl);

    app_ctx->footer_actions_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_halign(app_ctx->footer_actions_box, GTK_ALIGN_END);
    gtk_widget_set_valign(app_ctx->footer_actions_box, GTK_ALIGN_CENTER);

    app_ctx->btn_secondary = gtk_button_new_with_label("↺ RESET DEFAULTS");
    gtk_widget_add_css_class(app_ctx->btn_secondary, "flat");
    gtk_widget_add_css_class(app_ctx->btn_secondary, "kajo-tool-btn");
    gtk_widget_set_valign(app_ctx->btn_secondary, GTK_ALIGN_CENTER);
    set_shrinkable_button_label(app_ctx->btn_secondary, "↺ RESET DEFAULTS", 4);
    g_signal_connect(app_ctx->btn_secondary, "clicked", G_CALLBACK(on_footer_secondary_clicked), app_ctx);

    app_ctx->btn_revert = gtk_button_new_with_label("↺ REVERT");
    gtk_widget_add_css_class(app_ctx->btn_revert, "flat");
    gtk_widget_add_css_class(app_ctx->btn_revert, "kajo-tool-btn");
    gtk_widget_set_valign(app_ctx->btn_revert, GTK_ALIGN_CENTER);
    set_shrinkable_button_label(app_ctx->btn_revert, "↺ REVERT", 3);
    g_signal_connect(app_ctx->btn_revert, "clicked", G_CALLBACK(on_footer_revert_clicked), app_ctx);

    app_ctx->btn_save = gtk_button_new_with_label("✓ SAVE & APPLY");
    gtk_widget_add_css_class(app_ctx->btn_save, "flat");
    gtk_widget_add_css_class(app_ctx->btn_save, "kajo-btn-primary");
    gtk_widget_set_valign(app_ctx->btn_save, GTK_ALIGN_CENTER);
    set_shrinkable_button_label(app_ctx->btn_save, "✓ SAVE & APPLY", 6);
    g_signal_connect(app_ctx->btn_save, "clicked", G_CALLBACK(on_footer_save_clicked), app_ctx);

    gtk_box_append(GTK_BOX(app_ctx->footer_actions_box), app_ctx->btn_secondary);
    gtk_box_append(GTK_BOX(app_ctx->footer_actions_box), app_ctx->btn_revert);
    gtk_box_append(GTK_BOX(app_ctx->footer_actions_box), app_ctx->btn_save);

    gtk_box_append(GTK_BOX(app_ctx->footer_bar), footer_left);
    gtk_box_append(GTK_BOX(app_ctx->footer_bar), app_ctx->footer_actions_box);
    gtk_box_append(GTK_BOX(app_ctx->right_viewport), settings_flex_bin_new(app_ctx->footer_bar));

    gtk_paned_set_start_child(GTK_PANED(app_ctx->main_paned), app_ctx->sidebar_vbox);
    gtk_paned_set_end_child(GTK_PANED(app_ctx->main_paned), app_ctx->right_viewport);
    for (GtkWidget *pc = gtk_widget_get_first_child(app_ctx->main_paned);
         pc != NULL;
         pc = gtk_widget_get_next_sibling(pc)) {
        if (pc != app_ctx->sidebar_vbox && pc != app_ctx->right_viewport)
            gtk_widget_set_can_target(pc, FALSE);
    }
    gtk_box_append(GTK_BOX(app_ctx->root_vbox), app_ctx->main_paned);

    gtk_window_set_child(GTK_WINDOW(app_ctx->window), app_ctx->root_vbox);
    g_object_set_data_full(G_OBJECT(app_ctx->window), "app-ctx", app_ctx, settings_app_free);

    /* Window Keyboard Shortcuts: Ctrl+F (search), Ctrl+Q (close), Esc (clear search) */
    GtkEventController *key_ctrl = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(key_ctrl, GTK_PHASE_CAPTURE);
    g_signal_connect(key_ctrl, "key-pressed", G_CALLBACK(on_window_key_pressed), app_ctx);
    gtk_widget_add_controller(app_ctx->window, key_ctrl);

    /* Select initial page (lazy-builds only the requested page) */
    const gchar *target = (initial_page && initial_page[0] != '\0') ? initial_page : "displays";
    select_sidebar_row_by_name(app_ctx, target);
    if (!gtk_list_box_get_selected_row(GTK_LIST_BOX(app_ctx->sidebar_list)))
        select_sidebar_row_by_name(app_ctx, "displays");

    app_ctx->responsive_ctrl = kajo_responsive_attach(
        GTK_WINDOW(app_ctx->window),
        KAJO_FOOTPRINT_A,
        on_responsive_tier_changed,
        app_ctx);
    kajo_responsive_bind_float_button(app_ctx->responsive_ctrl, app_ctx->btn_float);
    kajo_responsive_bind_title_label(app_ctx->responsive_ctrl, app_ctx->hdr_title_lbl,
                                     "SYSTEM SETTINGS", "SETTINGS", "SETTINGS");

    g_signal_connect(app_ctx->window, "close-request", G_CALLBACK(on_window_close_request), app_ctx);

    return app_ctx->window;
}

GtkWidget *
desktop_settings_window_new(GtkApplication *app)
{
    return desktop_settings_window_new_with_page(app, "displays");
}

void
desktop_settings_window_set_simulated_column_width(GtkWidget *window, int col_width)
{
    g_return_if_fail(GTK_IS_WINDOW(window));
    SettingsApp *app_ctx = g_object_get_data(G_OBJECT(window), "app-ctx");
    if (!app_ctx || !app_ctx->responsive_ctrl)
        return;

    kajo_responsive_set_simulated_width(app_ctx->responsive_ctrl, col_width);
}
