#include "../src/config.h"
#include "../src/config/kajo_config_schema.h"
#include "../src/config/kajo_config_migrate.h"
#include <glib.h>
#include <glib/gstdio.h>
#include <gio/gio.h>
#include <string.h>

static void
rm_rf(const gchar *path)
{
    if (!path || !g_file_test(path, G_FILE_TEST_EXISTS))
        return;
    if (g_file_test(path, G_FILE_TEST_IS_DIR)) {
        GDir *dir = g_dir_open(path, 0, NULL);
        if (dir) {
            const gchar *name;
            while ((name = g_dir_read_name(dir)) != NULL) {
                g_autofree gchar *child = g_build_filename(path, name, NULL);
                rm_rf(child);
            }
            g_dir_close(dir);
        }
        g_rmdir(path);
    } else {
        g_unlink(path);
    }
}

/* 1. Shipped Default TOML Asset vs Compiled C Schema Parity */
static void
test_defaults_file_parity(void)
{
    const gchar *src_root = g_getenv("KAJO_SOURCE_ROOT");
    if (!src_root || !src_root[0])
        src_root = KAJO_SOURCE_DIR;

    const KajoDomainSchema *domains[] = {
        kajo_schema_get_theme(),
        kajo_schema_get_shell(),
        kajo_schema_get_ide(),
        kajo_schema_get_files(),
        kajo_schema_get_mod(),
        kajo_schema_get_web(),
        kajo_schema_get_amiga(),
        kajo_schema_get_search(),
    };

    for (size_t i = 0; i < G_N_ELEMENTS(domains); i++) {
        const KajoDomainSchema *d = domains[i];
        g_autofree gchar *toml_path = g_build_filename(src_root, "data", "defaults", d->filename, NULL);
        g_assert_true(g_file_test(toml_path, G_FILE_TEST_EXISTS));

        gpointer c_def = kajo_cfg_domain_new_rc_default(d);
        gpointer parsed = kajo_cfg_domain_new_rc_default(d);
        g_assert_true(kajo_cfg_domain_parse_toml_file(d, parsed, toml_path, FALSE));

        g_assert_true(kajo_cfg_domain_equal(d, c_def, parsed));

        kajo_cfg_domain_unref_rc(d, c_def);
        kajo_cfg_domain_unref_rc(d, parsed);
    }
}

/* 2. Per-Domain Round-Trip, Clamping, Malformed Input & Literal Exec Preservation */
static void
test_domain_theme(void)
{
    const KajoDomainSchema *s_theme = kajo_schema_get_theme();
    KajoThemeCfg *cfg = kajo_theme_cfg_new_default();
    g_assert_cmpstr(cfg->accent_color, ==, "#0078d4");
    g_assert_cmpint(cfg->ui_font_size_px, ==, 14);

    /* Out-of-range and invalid hex fallback */
    const gchar *bad_toml =
        "accent_color = \"not-a-color\"\n"
        "ui_font_size_px = 999\n"
        "font_heading_size_px = 2\n"
        "font_subtitle_size_px = \"wrong-type\"\n";
    g_test_expect_message(G_LOG_DOMAIN, G_LOG_LEVEL_WARNING, "*invalid hex color*");
    g_test_expect_message(G_LOG_DOMAIN, G_LOG_LEVEL_WARNING, "*expected integer*");
    g_assert_true(kajo_cfg_domain_parse_toml_str(s_theme, cfg, bad_toml, -1, FALSE, "theme.toml"));
    g_test_assert_expected_messages();
    g_assert_cmpstr(cfg->accent_color, ==, "#0078d4");
    g_assert_cmpint(cfg->ui_font_size_px, ==, 20);
    g_assert_cmpint(cfg->font_heading_size_px, ==, 10);
    g_assert_cmpint(cfg->font_subtitle_size_px, ==, 12);

    /* Round-trip serialization */
    g_free(cfg->accent_color);
    cfg->accent_color = g_strdup("#ffb900");
    cfg->ui_font_size_px = 16;

    g_autofree gchar *serialized = kajo_cfg_domain_serialize_toml(s_theme, cfg);
    KajoThemeCfg *reloaded = kajo_theme_cfg_new_default();
    g_assert_true(kajo_cfg_domain_parse_toml_str(s_theme, reloaded, serialized, -1, FALSE, "theme.toml"));
    g_assert_true(kajo_cfg_domain_equal(s_theme, cfg, reloaded));

    kajo_theme_cfg_free(reloaded);
    kajo_theme_cfg_free(cfg);
}

static void
test_domain_shell(void)
{
    const KajoDomainSchema *s_shell = kajo_schema_get_shell();
    KajoShellCfg *cfg = kajo_shell_cfg_new_default();
    g_assert_cmpint(cfg->panel_position, ==, PANEL_POSITION_BOTTOM);
    g_assert_cmpint(cfg->panel_height, ==, 39);
    g_assert_true(cfg->autohide_enabled);
    g_assert_cmpint(cfg->autohide_hide_duration, ==, 200);

    /* Verify single-quoted literal exec string with backslashes and quotes round-trips losslessly */
    const gchar *custom_toml =
        "[panel]\n"
        "position = \"top\"\n"
        "height = 44\n"
        "[autohide]\n"
        "enabled = false\n"
        "hide_duration = 320\n"
        "[[layout.left]]\n"
        "id = \"launcher\"\n"
        "mode = \"icon\"\n"
        "[[layout.right]]\n"
        "id = \"custom-script\"\n"
        "mode = \"label\"\n"
        "interval = 5\n"
        "exec = 'printf \"%s\\n\" $((1+1))'\n"
        "click_left = 'notify-send \"GPU\"'\n";

    g_assert_true(kajo_cfg_domain_parse_toml_str(s_shell, cfg, custom_toml, -1, FALSE, "shell.toml"));
    g_assert_cmpint(cfg->panel_position, ==, PANEL_POSITION_TOP);
    g_assert_cmpint(cfg->panel_height, ==, 44);
    g_assert_false(cfg->autohide_enabled);
    g_assert_cmpint(cfg->autohide_hide_duration, ==, 320);
    g_assert_cmpuint(cfg->layout_left->len, ==, 1);
    g_assert_cmpuint(cfg->layout_right->len, ==, 1);

    ShellWidgetConfig *wp = g_ptr_array_index(cfg->layout_right, 0);
    g_assert_cmpstr(wp->id, ==, "custom-script");
    g_assert_cmpint(wp->mode, ==, WIDGET_MODE_LABEL);
    g_assert_cmpint(wp->interval_sec, ==, 5);
    g_assert_cmpstr(wp->exec_cmd, ==, "printf \"%s\\n\" $((1+1))");
    g_assert_cmpstr(wp->click_left_cmd, ==, "notify-send \"GPU\"");

    g_autofree gchar *serialized = kajo_cfg_domain_serialize_toml(s_shell, cfg);
    KajoShellCfg *reloaded = kajo_shell_cfg_new_default();
    g_assert_true(kajo_cfg_domain_parse_toml_str(s_shell, reloaded, serialized, -1, FALSE, "shell.toml"));
    g_assert_true(kajo_cfg_domain_equal(s_shell, cfg, reloaded));

    kajo_shell_cfg_free(reloaded);
    kajo_shell_cfg_free(cfg);
}

static void
test_domain_ide_files_mod(void)
{
    const KajoDomainSchema *s_ide   = kajo_schema_get_ide();
    const KajoDomainSchema *s_files = kajo_schema_get_files();
    const KajoDomainSchema *s_mod   = kajo_schema_get_mod();

    /* IDE */
    KajoIdeCfg *ide = kajo_ide_cfg_new_default();
    g_assert_false(ide->relative_line_numbers);
    g_assert_false(ide->start_in_strip_mode);
    g_assert_true(ide->strip_magnetic_follow);
    g_assert_true(ide->hot_exit);
    g_assert_cmpint(ide->draft_autosave_ms, ==, 5000);
    g_assert_nonnull(ide->key_remaps);
    g_assert_cmpuint(ide->key_remaps->len, ==, 0);
    ide->tab_width = 5; /* Not in {2, 4, 8} -> normalized to 4 on parse */
    ide->relative_line_numbers = TRUE;
    ide->start_in_strip_mode = TRUE;
    ide->strip_magnetic_follow = FALSE;
    ide->hot_exit = FALSE;
    ide->draft_autosave_ms = 2500;
    g_autofree gchar *ide_str = kajo_cfg_domain_serialize_toml(s_ide, ide);
    g_assert_null(strstr(ide_str, "[keys."));
    KajoIdeCfg *ide2 = kajo_ide_cfg_new_default();
    g_assert_true(kajo_cfg_domain_parse_toml_str(s_ide, ide2, ide_str, -1, FALSE, "ide.toml"));
    g_assert_cmpint(ide2->tab_width, ==, 4);
    g_assert_true(ide2->relative_line_numbers);
    g_assert_true(ide2->start_in_strip_mode);
    g_assert_false(ide2->strip_magnetic_follow);
    g_assert_false(ide2->hot_exit);
    g_assert_cmpint(ide2->draft_autosave_ms, ==, 2500);
    ide->tab_width = 4;
    g_assert_true(kajo_cfg_domain_equal(s_ide, ide, ide2));
    kajo_ide_cfg_free(ide2);
    kajo_ide_cfg_free(ide);

    /* Files */
    KajoFilesCfg *files = kajo_files_cfg_new_default();
    g_assert_nonnull(files->pinned_folders);
    g_assert_cmpuint(files->pinned_folders->len, ==, 0);
    files->view_mode = KAJO_FILES_VIEW_LIST;
    files->show_hidden = TRUE;
    files->sort_field = KAJO_FILES_SORT_MODIFIED;
    files->sort_ascending = FALSE;
    g_ptr_array_add(files->pinned_folders, g_strdup("file:///home/user/Projects"));
    g_ptr_array_add(files->pinned_folders, g_strdup("file:///mnt/nas/Media"));
    g_autofree gchar *files_str = kajo_cfg_domain_serialize_toml(s_files, files);
    g_assert_nonnull(strstr(files_str, "[pinned]"));
    KajoFilesCfg *files2 = kajo_files_cfg_new_default();
    g_assert_true(kajo_cfg_domain_parse_toml_str(s_files, files2, files_str, -1, FALSE, "files.toml"));
    g_assert_true(kajo_cfg_domain_equal(s_files, files, files2));
    g_assert_cmpuint(files2->pinned_folders->len, ==, 2);
    g_assert_cmpstr(g_ptr_array_index(files2->pinned_folders, 0), ==, "file:///home/user/Projects");
    g_assert_cmpstr(g_ptr_array_index(files2->pinned_folders, 1), ==, "file:///mnt/nas/Media");
    /* Deduplication & clearing pinned folders via in-place TOML patch */
    g_assert_true(kajo_cfg_domain_parse_toml_str(
        s_files, files2,
        "[pinned]\nfolders = [\"file:///tmp/a\", \"file:///tmp/a\", \"\", \"file:///tmp/b\"]\n",
        -1, FALSE, "files.toml"));
    g_assert_cmpuint(files2->pinned_folders->len, ==, 2);
    KajoFilesCfg *files_empty = kajo_files_cfg_new_default();
    g_autofree gchar *patched_clear = kajo_cfg_domain_patch_toml(s_files, files, files_empty, files_str);
    KajoFilesCfg *files3 = kajo_files_cfg_new_default();
    g_assert_true(kajo_cfg_domain_parse_toml_str(s_files, files3, patched_clear, -1, FALSE, "files.toml"));
    g_assert_cmpuint(files3->pinned_folders->len, ==, 0);
    kajo_files_cfg_free(files3);
    kajo_files_cfg_free(files_empty);
    kajo_files_cfg_free(files2);
    kajo_files_cfg_free(files);

    /* Mod */
    KajoModCfg *mod = kajo_mod_cfg_new_default();
    g_assert_nonnull(mod->library_roots);
    g_assert_cmpuint(mod->library_roots->len, ==, 0);
    g_assert_cmpint(mod->external_open_mode, ==, KAJO_MOD_EXT_OPEN_APPEND_PLAY);
    mod->filter_mode = KAJO_MOD_FILTER_A1200;
    mod->sid_model = KAJO_MOD_SID_8580;
    mod->stereo_sep_pct = 50;
    mod->external_open_mode = KAJO_MOD_EXT_OPEN_REPLACE;
    g_ptr_array_add(mod->library_roots, g_strdup("/music/Modland"));
    g_ptr_array_add(mod->library_roots, g_strdup("/music/Amiga_Packs"));
    g_autofree gchar *mod_str = kajo_cfg_domain_serialize_toml(s_mod, mod);
    g_assert_nonnull(strstr(mod_str, "[library]"));
    KajoModCfg *mod2 = kajo_mod_cfg_new_default();
    g_assert_true(kajo_cfg_domain_parse_toml_str(s_mod, mod2, mod_str, -1, FALSE, "mod.toml"));
    g_assert_true(kajo_cfg_domain_equal(s_mod, mod, mod2));
    g_assert_cmpint(mod2->external_open_mode, ==, KAJO_MOD_EXT_OPEN_REPLACE);
    g_assert_cmpuint(mod2->library_roots->len, ==, 2);
    g_assert_cmpstr(g_ptr_array_index(mod2->library_roots, 0), ==, "/music/Modland");
    g_assert_cmpstr(g_ptr_array_index(mod2->library_roots, 1), ==, "/music/Amiga_Packs");
    /* Deduplication & clearing library roots via in-place TOML patch */
    g_assert_true(kajo_cfg_domain_parse_toml_str(
        s_mod, mod2,
        "[library]\nroots = [\"/music/a\", \"/music/a\", \"\", \"/music/b\"]\n",
        -1, FALSE, "mod.toml"));
    g_assert_cmpuint(mod2->library_roots->len, ==, 2);
    KajoModCfg *mod_empty = kajo_mod_cfg_new_default();
    g_autofree gchar *mod_patched_clear = kajo_cfg_domain_patch_toml(s_mod, mod, mod_empty, mod_str);
    KajoModCfg *mod3 = kajo_mod_cfg_new_default();
    g_assert_true(kajo_cfg_domain_parse_toml_str(s_mod, mod3, mod_patched_clear, -1, FALSE, "mod.toml"));
    g_assert_cmpuint(mod3->library_roots->len, ==, 0);
    kajo_mod_cfg_free(mod3);
    kajo_mod_cfg_free(mod_empty);
    kajo_mod_cfg_free(mod2);
    kajo_mod_cfg_free(mod);

    /* Web */
    const KajoDomainSchema *s_web = kajo_schema_get_web();
    KajoWebCfg *web = kajo_web_cfg_new_default();
    g_assert_cmpint(web->hardware_acceleration, ==, KAJO_WEB_HW_ALWAYS);
    g_assert_cmpint(web->rail_mode, ==, KAJO_WEB_RAIL_AUTOHIDE);
    g_assert_cmpint(web->memory_limit_mb, ==, 0);
    web->rail_mode = KAJO_WEB_RAIL_COMPACT;
    web->rail_side = KAJO_WEB_SIDE_RIGHT;
    web->rail_width_px = 280;
    web->adblock_enabled = FALSE;
    web->search_engine = KAJO_WEB_SEARCH_KAGI;
    g_autofree gchar *web_str = kajo_cfg_domain_serialize_toml(s_web, web);
    KajoWebCfg *web2 = kajo_web_cfg_new_default();
    g_assert_true(kajo_cfg_domain_parse_toml_str(s_web, web2, web_str, -1, FALSE, "web.toml"));
    g_assert_true(kajo_cfg_domain_equal(s_web, web, web2));
    /* memory_limit_mb normalization: 0 stays 0 (disabled), positive values clamp to [512..16384] */
    g_assert_true(kajo_cfg_domain_parse_toml_str(s_web, web2, "memory_limit_mb = 200\n", -1, FALSE, "web.toml"));
    g_assert_cmpint(web2->memory_limit_mb, ==, 512);
    g_assert_true(kajo_cfg_domain_parse_toml_str(s_web, web2, "memory_limit_mb = 99999\n", -1, FALSE, "web.toml"));
    g_assert_cmpint(web2->memory_limit_mb, ==, 16384);
    g_assert_true(kajo_cfg_domain_parse_toml_str(s_web, web2, "memory_limit_mb = 4096\n", -1, FALSE, "web.toml"));
    g_assert_cmpint(web2->memory_limit_mb, ==, 4096);
    g_assert_true(kajo_cfg_domain_parse_toml_str(s_web, web2, "memory_limit_mb = 0\n", -1, FALSE, "web.toml"));
    g_assert_cmpint(web2->memory_limit_mb, ==, 0);
    kajo_web_cfg_free(web2);
    kajo_web_cfg_free(web);

    /* Amiga */
    const KajoDomainSchema *s_amiga = kajo_schema_get_amiga();
    KajoAmigaCfg *amiga = kajo_amiga_cfg_new_default();
    g_assert_cmpstr(amiga->amiberry_bin, ==, "amiberry");
    g_assert_cmpstr(amiga->default_profile, ==, "a500_ocs");
    g_assert_cmpint(amiga->gdb_port, ==, 2345);
    g_assert_true(amiga->inherit_ide_editor_prefs);
    g_assert_false(amiga->trace_blitter_writes);
    amiga->default_video = KAJO_AMIGA_VIDEO_NTSC;
    amiga->default_boot_mode = KAJO_AMIGA_BOOT_ADF;
    amiga->default_toolchain = KAJO_AMIGA_TC_HUNK_VLINK;
    amiga->gdb_port = 99999; /* clamped to 65535 on parse */
    amiga->trace_blitter_writes = TRUE;
    g_autofree gchar *amiga_str = kajo_cfg_domain_serialize_toml(s_amiga, amiga);
    KajoAmigaCfg *amiga2 = kajo_amiga_cfg_new_default();
    g_assert_true(kajo_cfg_domain_parse_toml_str(s_amiga, amiga2, amiga_str, -1, FALSE, "amiga.toml"));
    g_assert_cmpint(amiga2->gdb_port, ==, 65535);
    amiga->gdb_port = 65535;
    g_assert_true(kajo_cfg_domain_equal(s_amiga, amiga, amiga2));
    kajo_amiga_cfg_free(amiga2);
    kajo_amiga_cfg_free(amiga);

    /* Search */
    const KajoDomainSchema *s_search = kajo_schema_get_search();
    KajoSearchCfg *sc = kajo_search_cfg_new_default();
    g_assert_true(sc->enabled);
    g_assert_cmpint(sc->max_watches, ==, 131072);
    g_assert_false(sc->index_sid_stil);
    g_assert_nonnull(sc->roots);
    g_assert_cmpuint(sc->roots->len, ==, 6);
    sc->enabled = FALSE;
    sc->max_watches = 999999; /* clamped to 524288 */
    sc->index_sid_stil = TRUE;
    g_ptr_array_add(sc->roots, g_strdup("/data/mods"));
    g_autofree gchar *sc_str = kajo_cfg_domain_serialize_toml(s_search, sc);
    KajoSearchCfg *sc2 = kajo_search_cfg_new_default();
    g_assert_true(kajo_cfg_domain_parse_toml_str(s_search, sc2, sc_str, -1, FALSE, "search.toml"));
    g_assert_cmpint(sc2->max_watches, ==, 524288);
    sc->max_watches = 524288;
    g_assert_true(kajo_cfg_domain_equal(s_search, sc, sc2));
    kajo_search_cfg_free(sc2);
    kajo_search_cfg_free(sc);
}

/* 3. conf.d/ Lexicographical Overlay & Base-Only Save Discipline */
static void
mutate_shell_pos_top(KajoShellCfg *draft, gpointer user_data G_GNUC_UNUSED)
{
    draft->panel_position = PANEL_POSITION_TOP;
    draft->panel_height = 40;
}

static void
test_confd_overlay_and_save(void)
{
    g_autofree gchar *tmpdir = g_dir_make_tmp("kajo-cfg-confd-XXXXXX", NULL);
    g_assert_nonnull(tmpdir);
    g_autofree gchar *confd = g_build_filename(tmpdir, "conf.d", NULL);
    g_mkdir_with_parents(confd, 0700);

    /* Write base shell.toml */
    g_autofree gchar *shell_path = g_build_filename(tmpdir, "shell.toml", NULL);
    g_assert_true(g_file_set_contents(shell_path,
        "[panel]\nposition = \"bottom\"\nheight = 39\n", -1, NULL));

    /* Write conf.d/10-first.toml and conf.d/20-second.toml */
    g_autofree gchar *drop1 = g_build_filename(confd, "10-first.toml", NULL);
    g_autofree gchar *drop2 = g_build_filename(confd, "20-second.toml", NULL);
    g_assert_true(g_file_set_contents(drop1,
        "[shell.panel]\nheight = 48\n[shell.autohide]\nreveal_delay = 350\n", -1, NULL));
    g_assert_true(g_file_set_contents(drop2,
        "[shell.panel]\nheight = 52\n", -1, NULL));

    g_autoptr(KajoConfigStore) store = kajo_config_store_new_for_dir(tmpdir);
    g_autoptr(KajoShellCfgRef) snap1 = kajo_config_store_acquire_shell(store);
    g_assert_cmpint(snap1->panel_position, ==, PANEL_POSITION_BOTTOM);
    g_assert_cmpint(snap1->panel_height, ==, 52); /* 20-second wins over 10-first and base */
    g_assert_cmpint(snap1->autohide_reveal_delay, ==, 350); /* from 10-first */

    /* Update via kajo_config_store_update_shell(): writes ONLY to base shell.toml */
    g_assert_true(kajo_config_store_update_shell(store, mutate_shell_pos_top, NULL, NULL));

    /* Base shell.toml on disk has height = 40 and default reveal_delay = 200 (did NOT bake 350 or 52 from conf.d!) */
    g_autoptr(KajoShellCfg) base_parsed = kajo_shell_cfg_new_default();
    g_assert_true(kajo_cfg_domain_parse_toml_file(kajo_schema_get_shell(), base_parsed, shell_path, FALSE));
    g_assert_cmpint(base_parsed->panel_position, ==, PANEL_POSITION_TOP);
    g_assert_cmpint(base_parsed->panel_height, ==, 40);
    g_assert_cmpint(base_parsed->autohide_reveal_delay, ==, 200);

    /* Meanwhile effective snapshot still applies conf.d/ overlays (height = 52, reveal_delay = 350) */
    g_autoptr(KajoShellCfgRef) snap2 = kajo_config_store_acquire_shell(store);
    g_assert_cmpint(snap2->panel_position, ==, PANEL_POSITION_TOP);
    g_assert_cmpint(snap2->panel_height, ==, 52);
    g_assert_cmpint(snap2->autohide_reveal_delay, ==, 350);

    rm_rf(tmpdir);
}

/* 4. Multi-Threaded Reader / Reload Stress Test */
typedef struct {
    KajoConfigStore *store;
    gint             stop_flag;
} StressCtx;

static void
mutate_mod_stereo(KajoModCfg *draft, gpointer user_data)
{
    draft->stereo_sep_pct = GPOINTER_TO_INT(user_data);
}

static gpointer
reader_thread_fn(gpointer data)
{
    StressCtx *ctx = data;
    while (!g_atomic_int_get(&ctx->stop_flag)) {
        const KajoShellCfg *sh = kajo_config_store_acquire_shell(ctx->store);
        g_assert_nonnull(sh);
        g_assert_cmpint(sh->panel_height, >=, 24);
        g_assert_cmpint(sh->panel_height, <=, 96);
        kajo_shell_cfg_unref(sh);

        const KajoModCfg *md = kajo_config_store_acquire_mod(ctx->store);
        g_assert_nonnull(md);
        g_assert_cmpint(md->stereo_sep_pct, >=, 0);
        g_assert_cmpint(md->stereo_sep_pct, <=, 100);
        kajo_mod_cfg_unref(md);
    }
    return NULL;
}

static void
test_concurrent_readers_and_reload(void)
{
    g_autofree gchar *tmpdir = g_dir_make_tmp("kajo-cfg-mt-XXXXXX", NULL);
    g_autoptr(KajoConfigStore) store = kajo_config_store_new_for_dir(tmpdir);

    StressCtx ctx = { .store = store, .stop_flag = 0 };
    GThread *readers[4];
    for (int i = 0; i < 4; i++)
        readers[i] = g_thread_new("cfg-reader", reader_thread_fn, &ctx);

    for (int iter = 0; iter < 200; iter++) {
        kajo_config_store_update_mod(store, mutate_mod_stereo, GINT_TO_POINTER(iter % 101), NULL);
        kajo_config_store_reload(store, KAJO_CONFIG_DOMAIN_ALL);
    }

    g_atomic_int_set(&ctx.stop_flag, 1);
    for (int i = 0; i < 4; i++)
        g_thread_join(readers[i]);

    rm_rf(tmpdir);
}

/* 5. Legacy config.json -> *.toml One-Time Auto-Migration */
static void
test_legacy_json_migration(void)
{
    g_autofree gchar *tmpdir = g_dir_make_tmp("kajo-cfg-mig-XXXXXX", NULL);
    g_autofree gchar *json_path = g_build_filename(tmpdir, "config.json", NULL);

    const gchar *legacy_json =
        "{\n"
        "  \"accent_color\": \"#e81123\",\n"
        "  \"ui_font_size_px\": 16,\n"
        "  \"ide_color_scheme\": \"kajo-nord\",\n"
        "  \"ide_tab_width\": 8,\n"
        "  \"files_view_mode\": \"list\",\n"
        "  \"files_show_hidden\": true,\n"
        "  \"mod_filter_mode\": \"a1200\",\n"
        "  \"mod_stereo_sep_pct\": 45,\n"
        "  \"panel\": {\n"
        "    \"position\": \"top\",\n"
        "    \"height\": 42,\n"
        "    \"touch_gestures\": {\n"
        "      \"enabled\": true,\n"
        "      \"dwell_ms\": 3500,\n"
        "      \"swipe_center\": \"overview\",\n"
        "      \"swipe_right\": \"notifications\",\n"
        "      \"swipe_horizontal\": \"workspace\",\n"
        "      \"osk_auto_show_mode\": \"always\",\n"
        "      \"osk_push_windows\": false,\n"
        "      \"osk_height_px\": 280\n"
        "    }\n"
        "  },\n"
        "  \"autohide\": { \"enabled\": false, \"hide_duration\": 280 },\n"
        "  \"notifications\": {\n"
        "    \"toast_timeout_ms\": 6000,\n"
        "    \"max_notification_history\": 100,\n"
        "    \"toast_click_action\": \"dismiss\",\n"
        "    \"dnd_enabled\": true\n"
        "  },\n"
        "  \"idle\": {\n"
        "    \"screensaver_mode\": \"dpms\",\n"
        "    \"screensaver_timeout_sec\": 120,\n"
        "    \"dpms_timeout_sec\": 240,\n"
        "    \"lock_timeout_sec\": 360,\n"
        "    \"lock_on_suspend\": false\n"
        "  },\n"
        "  \"posture\": {\n"
        "    \"auto_rotate\": false,\n"
        "    \"disable_kbd_in_tablet\": false,\n"
        "    \"disable_touch_in_laptop\": true\n"
        "  },\n"
        "  \"keyboard_backlight\": {\n"
        "    \"level\": 1,\n"
        "    \"timeout_sec\": 30\n"
        "  },\n"
        "  \"layout\": {\n"
        "    \"left\": [ \"launcher\", { \"id\": \"window\", \"mode\": \"full\" } ],\n"
        "    \"center\": [ { \"id\": \"clock\", \"mode\": \"label\" } ],\n"
        "    \"right\": [\n"
        "      { \"id\": \"custom-script\", \"mode\": \"label\", \"interval_sec\": 15, \"exec_cmd\": \"echo ok\", \"click_left_cmd\": \"true\" },\n"
        "      \"power\"\n"
        "    ]\n"
        "  }\n"
        "}\n";
    g_assert_true(g_file_set_contents(json_path, legacy_json, -1, NULL));

    g_autoptr(KajoConfigStore) store = kajo_config_store_new_for_dir(tmpdir);

    g_autofree gchar *bak_path = g_build_filename(tmpdir, "config.json.bak", NULL);
    g_assert_true(g_file_test(bak_path, G_FILE_TEST_EXISTS));
    g_assert_false(g_file_test(json_path, G_FILE_TEST_EXISTS));

    g_autoptr(KajoThemeCfgRef) theme = kajo_config_store_acquire_theme(store);
    g_assert_cmpstr(theme->accent_color, ==, "#e81123");
    g_assert_cmpint(theme->ui_font_size_px, ==, 16);

    g_autoptr(KajoShellCfgRef) shell = kajo_config_store_acquire_shell(store);
    g_assert_cmpint(shell->panel_position, ==, PANEL_POSITION_TOP);
    g_assert_cmpint(shell->panel_height, ==, 42);
    g_assert_false(shell->autohide_enabled);
    g_assert_cmpint(shell->autohide_hide_duration, ==, 280);
    g_assert_cmpint(shell->touch_dwell_ms, ==, 3500);
    g_assert_cmpint(shell->touch_swipe_center, ==, SWIPE_CENTER_OVERVIEW);
    g_assert_cmpint(shell->touch_swipe_right, ==, SWIPE_RIGHT_NOTIFICATIONS);
    g_assert_cmpint(shell->touch_swipe_horizontal, ==, SWIPE_HORIZ_WORKSPACE);
    g_assert_cmpint(shell->osk_auto_show_mode, ==, OSK_AUTO_SHOW_ALWAYS);
    g_assert_false(shell->osk_push_windows);
    g_assert_cmpint(shell->osk_height_px, ==, 280);
    g_assert_cmpint(shell->toast_timeout_ms, ==, 6000);
    g_assert_cmpint(shell->max_notification_history, ==, 100);
    g_assert_cmpint(shell->toast_click_action, ==, TOAST_CLICK_DISMISS);
    g_assert_true(shell->dnd_enabled);
    g_assert_cmpint(shell->screensaver_mode, ==, SCREENSAVER_MODE_DPMS);
    g_assert_cmpint(shell->screensaver_timeout_sec, ==, 120);
    g_assert_cmpint(shell->dpms_timeout_sec, ==, 240);
    g_assert_cmpint(shell->lock_timeout_sec, ==, 360);
    g_assert_false(shell->lock_on_suspend);
    g_assert_false(shell->posture_auto_rotate);
    g_assert_false(shell->posture_disable_kbd_in_tablet);
    g_assert_true(shell->posture_disable_touch_in_laptop);
    g_assert_cmpint(shell->kbd_backlight_level, ==, 1);
    g_assert_cmpint(shell->kbd_backlight_timeout_sec, ==, 30);

    g_assert_cmpuint(shell->layout_left->len, ==, 2);
    ShellWidgetConfig *wl0 = g_ptr_array_index(shell->layout_left, 0);
    ShellWidgetConfig *wl1 = g_ptr_array_index(shell->layout_left, 1);
    g_assert_cmpstr(wl0->id, ==, "launcher");
    g_assert_cmpint(wl0->mode, ==, WIDGET_MODE_ICON);
    g_assert_cmpstr(wl1->id, ==, "window");
    g_assert_cmpint(wl1->mode, ==, WIDGET_MODE_FULL);

    g_assert_cmpuint(shell->layout_right->len, ==, 2);
    ShellWidgetConfig *wr0 = g_ptr_array_index(shell->layout_right, 0);
    g_assert_cmpstr(wr0->id, ==, "custom-script");
    g_assert_cmpint(wr0->mode, ==, WIDGET_MODE_LABEL);
    g_assert_cmpint(wr0->interval_sec, ==, 15);
    g_assert_cmpstr(wr0->exec_cmd, ==, "echo ok");
    g_assert_cmpstr(wr0->click_left_cmd, ==, "true");

    g_autoptr(KajoIdeCfgRef) ide = kajo_config_store_acquire_ide(store);
    g_assert_cmpstr(ide->color_scheme, ==, "kajo-nord");
    g_assert_cmpint(ide->tab_width, ==, 8);

    g_autoptr(KajoFilesCfgRef) files = kajo_config_store_acquire_files(store);
    g_assert_cmpint(files->view_mode, ==, KAJO_FILES_VIEW_LIST);
    g_assert_true(files->show_hidden);

    g_autoptr(KajoModCfgRef) mod = kajo_config_store_acquire_mod(store);
    g_assert_cmpint(mod->filter_mode, ==, KAJO_MOD_FILTER_A1200);
    g_assert_cmpint(mod->stereo_sep_pct, ==, 45);

    rm_rf(tmpdir);
}

/* 6. Syntax Error Preserves Previous Snapshot & Refuses to Clobber Broken File */
static void
mutate_theme_font_18(KajoThemeCfg *draft, gpointer user_data G_GNUC_UNUSED)
{
    draft->ui_font_size_px = 18;
}

static void
test_syntax_error_preservation_and_save_guard(void)
{
    g_autofree gchar *tmpdir = g_dir_make_tmp("kajo-cfg-synerr-XXXXXX", NULL);
    g_autofree gchar *theme_path = g_build_filename(tmpdir, "theme.toml", NULL);

    g_assert_true(g_file_set_contents(theme_path,
        "accent_color = \"#00ff00\"\nui_font_size_px = 16\n", -1, NULL));

    g_autoptr(KajoConfigStore) store = kajo_config_store_new_for_dir(tmpdir);
    g_autoptr(KajoThemeCfgRef) snap1 = kajo_config_store_acquire_theme(store);
    g_assert_cmpstr(snap1->accent_color, ==, "#00ff00");
    g_assert_cmpint(snap1->ui_font_size_px, ==, 16);

    /* Introduce a syntax error on disk */
    const gchar *broken_toml = "# user edit in progress\naccent_color = [unclosed\n";
    g_assert_true(g_file_set_contents(theme_path, broken_toml, -1, NULL));

    /* Reload must warn and retain the last known-good snapshot (#00ff00 / 16) */
    g_test_expect_message(G_LOG_DOMAIN, G_LOG_LEVEL_WARNING, "*TOML syntax error*");
    kajo_config_store_reload(store, KAJO_CONFIG_DOMAIN_THEME);
    g_test_assert_expected_messages();

    g_autoptr(KajoThemeCfgRef) snap2 = kajo_config_store_acquire_theme(store);
    g_assert_cmpstr(snap2->accent_color, ==, "#00ff00");
    g_assert_cmpint(snap2->ui_font_size_px, ==, 16);

    /* A GUI save while the on-disk file is broken must refuse to overwrite it */
    g_autoptr(GError) err = NULL;
    g_test_expect_message(G_LOG_DOMAIN, G_LOG_LEVEL_WARNING, "*TOML syntax error*");
    gboolean saved = kajo_config_store_update_theme(store, mutate_theme_font_18, NULL, &err);
    g_test_assert_expected_messages();
    g_assert_false(saved);
    g_assert_nonnull(err);

    g_autofree gchar *disk_after = NULL;
    g_assert_true(g_file_get_contents(theme_path, &disk_after, NULL, NULL));
    g_assert_cmpstr(disk_after, ==, broken_toml);

    rm_rf(tmpdir);
}

/* 7. Surgical Patching Preserves Comments, Unknown Keys, Datetimes & Avoids Freezing Defaults */
static void
mutate_theme_font_16(KajoThemeCfg *draft, gpointer user_data G_GNUC_UNUSED)
{
    draft->ui_font_size_px = 16;
}

static void
mutate_theme_accent_amber(KajoThemeCfg *draft, gpointer user_data G_GNUC_UNUSED)
{
    g_free(draft->accent_color);
    draft->accent_color = g_strdup("#ffb900");
}

static void
test_surgical_patch_preserves_comments_and_unknown_keys(void)
{
    g_autofree gchar *tmpdir = g_dir_make_tmp("kajo-cfg-patch-XXXXXX", NULL);
    g_autofree gchar *theme_path = g_build_filename(tmpdir, "theme.toml", NULL);

    const gchar *hand_edited =
        "# My custom header comment\n"
        "accent_color = \"#00ff00\" # inline green note\n"
        "my_experimental_key = \"keep-me\"\n"
        "last_edited = 2026-11-10T12:00:00Z\n";
    g_assert_true(g_file_set_contents(theme_path, hand_edited, -1, NULL));

    g_autoptr(KajoConfigStore) store = kajo_config_store_new_for_dir(tmpdir);
    g_autoptr(KajoThemeCfgRef) s0 = kajo_config_store_acquire_theme(store);
    g_assert_cmpstr(s0->accent_color, ==, "#00ff00");
    g_assert_cmpint(s0->ui_font_size_px, ==, 14);

    /* Save a font-size change: must preserve comments, unknown keys, datetime, and NOT freeze defaults */
    g_assert_true(kajo_config_store_update_theme(store, mutate_theme_font_16, NULL, NULL));

    g_autofree gchar *after1 = NULL;
    g_assert_true(g_file_get_contents(theme_path, &after1, NULL, NULL));
    g_assert_nonnull(strstr(after1, "# My custom header comment"));
    g_assert_nonnull(strstr(after1, "# inline green note"));
    g_assert_nonnull(strstr(after1, "my_experimental_key = \"keep-me\""));
    g_assert_nonnull(strstr(after1, "last_edited = 2026-11-10T12:00:00Z"));
    g_assert_nonnull(strstr(after1, "ui_font_size_px"));
    /* Untouched defaults must NOT be frozen into the user's file */
    g_assert_null(strstr(after1, "settings_width"));
    g_assert_null(strstr(after1, "font_badge_size_px"));

    /* Save an existing key (accent_color): must update value in-place and keep inline comment */
    g_assert_true(kajo_config_store_update_theme(store, mutate_theme_accent_amber, NULL, NULL));

    g_autofree gchar *after2 = NULL;
    g_assert_true(g_file_get_contents(theme_path, &after2, NULL, NULL));
    g_assert_nonnull(strstr(after2, "accent_color = \"#ffb900\" # inline green note"));
    g_assert_nonnull(strstr(after2, "my_experimental_key = \"keep-me\""));

    g_autoptr(KajoThemeCfgRef) s2 = kajo_config_store_acquire_theme(store);
    g_assert_cmpstr(s2->accent_color, ==, "#ffb900");
    g_assert_cmpint(s2->ui_font_size_px, ==, 16);

    rm_rf(tmpdir);
}

/* 8. In-place patcher must never write an unparsable file (quoted keys, dotted keys, inline tables) */
static void
mutate_theme_font_20(KajoThemeCfg *draft, gpointer user_data G_GNUC_UNUSED)
{
    draft->ui_font_size_px = 20;
}

static void
mutate_shell_panel_height_61(KajoShellCfg *draft, gpointer user_data G_GNUC_UNUSED)
{
    draft->panel_height = 61;
}

static void
check_unpatchable_syntax(const gchar *filename,
                         const gchar *original,
                         gboolean     use_shell)
{
    g_autofree gchar *tmpdir = g_dir_make_tmp("kajo-cfg-unpatchable-XXXXXX", NULL);
    g_autofree gchar *path = g_build_filename(tmpdir, filename, NULL);
    g_autofree gchar *bak = g_strconcat(path, ".bak", NULL);
    g_assert_true(g_file_set_contents(path, original, -1, NULL));

    g_autoptr(KajoConfigStore) store = kajo_config_store_new_for_dir(tmpdir);

    g_test_expect_message(G_LOG_DOMAIN, G_LOG_LEVEL_WARNING, "*could not update*in place*");
    g_autoptr(GError) err = NULL;
    gboolean ok = use_shell
        ? kajo_config_store_update_shell(store, mutate_shell_panel_height_61, NULL, &err)
        : kajo_config_store_update_theme(store, mutate_theme_font_20, NULL, &err);
    g_test_assert_expected_messages();
    g_assert_no_error(err);
    g_assert_true(ok);

    /* The original text is preserved verbatim in <file>.bak */
    g_autofree gchar *bak_text = NULL;
    g_assert_true(g_file_get_contents(bak, &bak_text, NULL, NULL));
    g_assert_cmpstr(bak_text, ==, original);

    /* The written file parses and holds the new value: a fresh store must see it */
    g_autoptr(KajoConfigStore) fresh = kajo_config_store_new_for_dir(tmpdir);
    if (use_shell) {
        g_autoptr(KajoShellCfgRef) c = kajo_config_store_acquire_shell(fresh);
        g_assert_cmpint(c->panel_height, ==, 61);
    } else {
        g_autoptr(KajoThemeCfgRef) c = kajo_config_store_acquire_theme(fresh);
        g_assert_cmpint(c->ui_font_size_px, ==, 20);
    }

    /* And a second save must not be refused */
    g_assert_true(use_shell
        ? kajo_config_store_update_shell(store, mutate_shell_panel_height_61, NULL, NULL)
        : kajo_config_store_update_theme(store, mutate_theme_font_20, NULL, NULL));

    rm_rf(tmpdir);
}

static void
test_patcher_never_writes_unparsable_file(void)
{
    check_unpatchable_syntax("theme.toml", "\"ui_font_size_px\" = 15\n", FALSE);
    check_unpatchable_syntax("shell.toml", "panel.height = 50\n", TRUE);
    check_unpatchable_syntax("shell.toml", "panel = { height = 50, position = \"top\" }\n", TRUE);
}

/* 9. Subscriber callbacks run on the subscriber's main context, not the writer's thread */
typedef struct {
    GThread *thread;
    guint    calls;
} SubProbe;

static void
on_probe_changed(KajoConfigStore *store G_GNUC_UNUSED,
                 KajoConfigDomain changed G_GNUC_UNUSED,
                 gpointer         user_data)
{
    SubProbe *probe = user_data;
    probe->thread = g_thread_self();
    probe->calls++;
}

static gpointer
worker_update_theme(gpointer data)
{
    KajoConfigStore *store = data;
    kajo_config_store_update_theme(store, mutate_theme_font_20, NULL, NULL);
    return NULL;
}

static void
drain_main_context(void)
{
    for (int i = 0; i < 20; i++)
        g_main_context_iteration(NULL, FALSE);
}

static void
test_subscriber_runs_on_subscriber_thread(void)
{
    g_autofree gchar *tmpdir = g_dir_make_tmp("kajo-cfg-subthread-XXXXXX", NULL);
    g_autoptr(KajoConfigStore) store = kajo_config_store_new_for_dir(tmpdir);

    /* A running GTK main loop owns the default context; emulate that so that a
     * writer thread cannot acquire it and run the callback itself. */
    g_assert_true(g_main_context_acquire(g_main_context_default()));

    SubProbe probe = { NULL, 0 };
    guint id = kajo_config_store_subscribe(store, KAJO_CONFIG_DOMAIN_THEME,
                                           on_probe_changed, &probe, NULL);
    g_assert_cmpuint(id, !=, 0);

    /* Writer on another thread: callback must not run on that thread, and must arrive here */
    GThread *w = g_thread_new("cfg-writer", worker_update_theme, store);
    g_thread_join(w);
    drain_main_context();
    g_assert_cmpuint(probe.calls, ==, 1);
    g_assert_true(probe.thread == g_thread_self());

    /* Writer on this thread: synchronous, as before */
    probe.calls = 0;
    g_assert_true(kajo_config_store_update_theme(store, mutate_theme_font_16, NULL, NULL));
    g_assert_cmpuint(probe.calls, ==, 1);

    /* Unsubscribe while a notification is queued: it must be dropped, not delivered */
    probe.calls = 0;
    w = g_thread_new("cfg-writer2", worker_update_theme, store);
    g_thread_join(w);
    kajo_config_store_unsubscribe(store, id);
    drain_main_context();
    g_assert_cmpuint(probe.calls, ==, 0);

    g_main_context_release(g_main_context_default());
    rm_rf(tmpdir);
}

/* 10. Compositor TOML Helpers (comp.toml, rules.toml, outputs.toml) Round-Trip & Non-Destructive Saves */
static void
test_comp_toml_helpers_roundtrip(void)
{
    g_autofree gchar *tmpdir = g_dir_make_tmp("kajo-cfg-comp-XXXXXX", NULL);
    g_autofree gchar *comp_path = g_build_filename(tmpdir, "comp.toml", NULL);
    g_autofree gchar *rules_path = g_build_filename(tmpdir, "rules.toml", NULL);
    g_autofree gchar *out_path = g_build_filename(tmpdir, "outputs.toml", NULL);

    g_assert_true(g_file_set_contents(comp_path,
        "# Custom comp.toml\n"
        "[layout]\n"
        "default_column_width = 0.75\n"
        "gap_px = 6 # inline comment\n"
        "[input.keyboard]\n"
        "xkb_layout = \"us,fi\"\n", -1, NULL));

    g_assert_true(g_file_set_contents(rules_path,
        "reset_rules = true\n"
        "[[rule]]\n"
        "app_id = [\"^org\\\\.kajo\\\\.Settings$\"]\n"
        "title = [\"Settings \\\"Main\\\"\"]\n"
        "width = 0.65\n"
        "floating = true\n"
        "anchor_corner = \"top-right\"\n"
        "anchor_margin_x = 24\n"
        "anchor_margin_y = 32\n"
        "opacity = 0.95\n"
        "[[layer_rule]]\n"
        "namespace = [\"^kajo$\"]\n"
        "opacity = 0.80\n", -1, NULL));

    const char *const ns_ids[] = { "kajo", "kajo-launcher" };
    int opacities[2] = { 0, 0 };
    int gap = 0;
    g_assert_true(kajo_config_comp_read_layout_and_layers(
        tmpdir, &gap, ns_ids, opacities, G_N_ELEMENTS(ns_ids)));
    g_assert_cmpint(gap, ==, 6);
    g_assert_cmpint(opacities[0], ==, 80);
    /* kajo-launcher was not in user rules.toml, so it inherited 100% from data/defaults/rules.toml */
    g_assert_cmpint(opacities[1], ==, 100);

    const int new_opacities[2] = { 88, 92 };
    g_assert_true(kajo_config_comp_save_layout_and_layers(
        tmpdir, 14, ns_ids, new_opacities, G_N_ELEMENTS(ns_ids), NULL));

    g_autofree gchar *comp_after = NULL;
    g_assert_true(g_file_get_contents(comp_path, &comp_after, NULL, NULL));
    g_assert_nonnull(strstr(comp_after, "# Custom comp.toml"));
    g_assert_nonnull(strstr(comp_after, "default_column_width = 0.75"));
    g_assert_nonnull(strstr(comp_after, "gap_px = 14 # inline comment"));
    g_assert_nonnull(strstr(comp_after, "xkb_layout = \"us,fi\""));

    g_autofree gchar *rules_after = NULL;
    g_assert_true(g_file_get_contents(rules_path, &rules_after, NULL, NULL));
    g_assert_nonnull(strstr(rules_after, "reset_rules = true"));
    g_assert_nonnull(strstr(rules_after, "[[rule]]"));
    g_assert_nonnull(strstr(rules_after, "anchor_corner = \"top-right\""));
    g_assert_nonnull(strstr(rules_after, "namespace = [\"^kajo$\"]"));
    g_assert_nonnull(strstr(rules_after, "namespace = [\"^kajo-launcher$\"]"));
    g_assert_nonnull(strstr(rules_after, "popup_opacity = 0.88"));
    g_assert_nonnull(strstr(rules_after, "blur = true"));
    g_assert_nonnull(strstr(rules_after, "blur_popups = true"));
    g_assert_nonnull(strstr(rules_after, "xray = true"));

    KajoCompEffectsCfg fx_in = {
        .border_px                  = 2,
        .glass_enabled              = FALSE,
        .glass_passes               = 4,
        .glass_offset               = 2.5,
        .glass_brightness_pct       = 85,
        .glass_saturation_pct       = 130,
        .glass_tint                 = "#1a202c",
        .glass_tint_alpha_pct       = 45,
        .shadow_enabled             = TRUE,
        .shadow_strength_pct        = 145,
        .shadow_unfocused_scale_pct = 50,
        .dim_enabled                = TRUE,
        .dim_opacity_pct            = 25,
        .dither_enabled             = FALSE,
        .color_filter               = "night-light",
        .color_filter_strength_pct  = 75,
        .night_light_temperature    = 3400,
        .open_preset                = "metro-flip",
        .open_duration_ms           = 250,
        .open_curve                 = "ease-out-cubic",
        .close_preset               = "crt-off",
        .close_duration_ms          = 360,
        .close_curve                = "linear",
        .resize_preset              = "glitch-morph",
        .overview_preset            = "spring-elastic",
        .overview_mode              = "spring",
        .overview_damping_ratio     = 0.48,
        .overview_stiffness         = 320.0,
        .overview_curve             = "ease-out-back",
        .overview_duration_ms       = 320,
        .overview_close_bounce_pct  = 85,
    };
    const gboolean new_xray[2] = { FALSE, TRUE };
    g_assert_true(kajo_config_comp_save_effects(
        tmpdir, &fx_in, ns_ids, new_xray, G_N_ELEMENTS(ns_ids), NULL));

    KajoCompEffectsCfg fx_out = {0};
    gboolean read_xray[2] = { TRUE, FALSE };
    g_assert_true(kajo_config_comp_read_effects(
        tmpdir, &fx_out, ns_ids, read_xray, G_N_ELEMENTS(ns_ids)));
    g_assert_cmpint(fx_out.border_px, ==, 2);
    g_assert_false(fx_out.glass_enabled);
    g_assert_cmpint(fx_out.glass_passes, ==, 4);
    g_assert_cmpfloat_with_epsilon(fx_out.glass_offset, 2.5, 1e-4);
    g_assert_cmpint(fx_out.glass_brightness_pct, ==, 85);
    g_assert_cmpint(fx_out.glass_saturation_pct, ==, 130);
    g_assert_cmpstr(fx_out.glass_tint, ==, "#1a202c");
    g_assert_cmpint(fx_out.glass_tint_alpha_pct, ==, 45);
    g_assert_true(fx_out.shadow_enabled);
    g_assert_cmpint(fx_out.shadow_strength_pct, ==, 145);
    g_assert_cmpint(fx_out.shadow_unfocused_scale_pct, ==, 50);
    g_assert_true(fx_out.dim_enabled);
    g_assert_cmpint(fx_out.dim_opacity_pct, ==, 25);
    g_assert_false(fx_out.dither_enabled);
    g_assert_cmpstr(fx_out.color_filter, ==, "night-light");
    g_assert_cmpint(fx_out.color_filter_strength_pct, ==, 75);
    g_assert_cmpint(fx_out.night_light_temperature, ==, 3400);
    g_assert_cmpstr(fx_out.open_preset, ==, "metro-flip");
    g_assert_cmpint(fx_out.open_duration_ms, ==, 250);
    g_assert_cmpstr(fx_out.open_curve, ==, "ease-out-cubic");
    g_assert_cmpstr(fx_out.close_preset, ==, "crt-off");
    g_assert_cmpint(fx_out.close_duration_ms, ==, 360);
    g_assert_cmpstr(fx_out.close_curve, ==, "linear");
    g_assert_cmpstr(fx_out.resize_preset, ==, "glitch-morph");
    g_assert_cmpstr(fx_out.overview_preset, ==, "spring-elastic");
    g_assert_cmpstr(fx_out.overview_mode, ==, "spring");
    g_assert_cmpfloat_with_epsilon(fx_out.overview_damping_ratio, 0.48, 1e-3);
    g_assert_cmpfloat_with_epsilon(fx_out.overview_stiffness, 320.0, 1e-1);
    g_assert_cmpstr(fx_out.overview_curve, ==, "ease-out-back");
    g_assert_cmpint(fx_out.overview_duration_ms, ==, 320);
    g_assert_cmpint(fx_out.overview_close_bounce_pct, ==, 85);
    g_assert_false(read_xray[0]);
    g_assert_true(read_xray[1]);

    g_assert_true(kajo_config_comp_save_inactive_border_color(tmpdir, "#333842", NULL));
    g_assert_true(kajo_config_comp_save_glass_tint(tmpdir, "#101824", NULL));
    g_autofree gchar *comp_after_bdr = NULL;
    g_assert_true(g_file_get_contents(comp_path, &comp_after_bdr, NULL, NULL));
    g_assert_nonnull(strstr(comp_after_bdr, "inactive_border_color"));
    g_assert_nonnull(strstr(comp_after_bdr, "\"#333842\""));
    g_assert_nonnull(strstr(comp_after_bdr, "\"#101824\""));

    opacities[0] = 0;
    opacities[1] = 0;
    g_assert_true(kajo_config_comp_read_layout_and_layers(
        tmpdir, &gap, ns_ids, opacities, G_N_ELEMENTS(ns_ids)));
    g_assert_cmpint(gap, ==, 14);
    g_assert_cmpint(opacities[0], ==, 88);
    g_assert_cmpint(opacities[1], ==, 92);

    /* outputs.toml: preserve unset fields on non-matching rules and quote special chars */
    g_assert_true(g_file_set_contents(out_path,
        "[[output]]\n"
        "match = \"HDMI-A-1\"\n"
        "enabled = false\n"
        "vrr = \"on-demand\"\n"
        "scale_filter = \"nearest\"\n", -1, NULL));

    g_assert_true(kajo_config_comp_save_output_rule(
        tmpdir,
        "Dell \"UltraSharp\" 27",
        "DP-1",
        "2560x1440@144.000",
        "1.50",
        "90",
        "on",
        "auto",
        617,
        NULL));

    g_autofree gchar *out_after = NULL;
    g_assert_true(g_file_get_contents(out_path, &out_after, NULL, NULL));
    /* HDMI-A-1 kept enabled = false, vrr = "on-demand", scale_filter = "nearest", and no injected x/y */
    g_assert_nonnull(strstr(out_after, "match = \"HDMI-A-1\""));
    g_assert_nonnull(strstr(out_after, "enabled = false"));
    g_assert_nonnull(strstr(out_after, "vrr = \"on-demand\""));
    g_assert_nonnull(strstr(out_after, "scale_filter = \"nearest\""));
    /* Newly added rule escaped quotes in match */
    g_assert_nonnull(strstr(out_after, "match = \"Dell \\\"UltraSharp\\\" 27\""));
    g_assert_nonnull(strstr(out_after, "mode = \"2560x1440@144.000\""));
    g_assert_nonnull(strstr(out_after, "hdr = \"auto\""));
    g_assert_nonnull(strstr(out_after, "hdr_peak_nits = 617"));

    g_assert_false(kajo_config_comp_save_sdr_white_nits(tmpdir, 50, NULL));
    g_assert_true(kajo_config_comp_save_sdr_white_nits(tmpdir, 260, NULL));
    g_assert_cmpint(kajo_config_comp_read_sdr_white_nits(tmpdir), ==, 260);
    g_autofree gchar *comp_after_sdr = NULL;
    g_assert_true(g_file_get_contents(comp_path, &comp_after_sdr, NULL, NULL));
    g_assert_nonnull(strstr(comp_after_sdr, "sdr_white_nits"));
    g_assert_nonnull(strstr(comp_after_sdr, "= 260.0"));
    g_assert_nonnull(strstr(comp_after_sdr, "inactive_border_color"));
    g_assert_nonnull(strstr(comp_after_sdr, "\"#101824\""));

    rm_rf(tmpdir);
}

static void
test_domain_ide_key_remaps(void)
{
    const KajoDomainSchema *s_ide = kajo_schema_get_ide();

    const gchar *base_toml =
        "relative_line_numbers = true\n"
        "\n"
        "[keys.select]\n"
        "\"x\" = \"delete_selection\"\n"
        "\n"
        "[keys.normal]\n"
        "\"k\" = \"move_up\"\n"
        "\"j\" = \"move_down\"\n"
        "\"Ctrl+k\" = \"focus_up\"\n";

    g_autoptr(KajoIdeCfg) cfg = kajo_ide_cfg_new_default();
    g_assert_true(kajo_cfg_domain_parse_toml_str(s_ide, cfg, base_toml, -1, FALSE, "ide.toml"));
    g_assert_true(cfg->relative_line_numbers);
    g_assert_nonnull(cfg->key_remaps);
    g_assert_cmpuint(cfg->key_remaps->len, ==, 4);

    /* Deterministically sorted by (state, key) */
    const KajoIdeKeyRemap *r0 = g_ptr_array_index(cfg->key_remaps, 0);
    const KajoIdeKeyRemap *r1 = g_ptr_array_index(cfg->key_remaps, 1);
    const KajoIdeKeyRemap *r2 = g_ptr_array_index(cfg->key_remaps, 2);
    const KajoIdeKeyRemap *r3 = g_ptr_array_index(cfg->key_remaps, 3);
    g_assert_cmpstr(r0->state, ==, "normal");
    g_assert_cmpstr(r0->key, ==, "Ctrl+k");
    g_assert_cmpstr(r0->action, ==, "focus_up");
    g_assert_cmpstr(r1->state, ==, "normal");
    g_assert_cmpstr(r1->key, ==, "j");
    g_assert_cmpstr(r1->action, ==, "move_down");
    g_assert_cmpstr(r2->state, ==, "normal");
    g_assert_cmpstr(r2->key, ==, "k");
    g_assert_cmpstr(r2->action, ==, "move_up");
    g_assert_cmpstr(r3->state, ==, "select");
    g_assert_cmpstr(r3->key, ==, "x");
    g_assert_cmpstr(r3->action, ==, "delete_selection");

    /* Serialize -> parse roundtrip & equality */
    g_autofree gchar *serialized = kajo_cfg_domain_serialize_toml(s_ide, cfg);
    g_assert_nonnull(strstr(serialized, "[keys.normal]"));
    g_assert_nonnull(strstr(serialized, "[keys.select]"));
    g_assert_nonnull(strstr(serialized, "\"j\" = \"move_down\""));

    g_autoptr(KajoIdeCfg) reloaded = kajo_ide_cfg_new_default();
    g_assert_true(kajo_cfg_domain_parse_toml_str(s_ide, reloaded, serialized, -1, FALSE, "ide.toml"));
    g_assert_true(kajo_cfg_domain_equal(s_ide, cfg, reloaded));

    /* Deep copy independence */
    g_autoptr(KajoIdeCfg) copy = kajo_ide_cfg_copy(cfg);
    g_assert_true(kajo_cfg_domain_equal(s_ide, cfg, copy));
    KajoIdeKeyRemap *copy_r1 = g_ptr_array_index(copy->key_remaps, 1);
    g_free(copy_r1->action);
    copy_r1->action = g_strdup("custom_action");
    g_assert_false(kajo_cfg_domain_equal(s_ide, cfg, copy));
    g_assert_cmpstr(((KajoIdeKeyRemap *)g_ptr_array_index(cfg->key_remaps, 1))->action, ==, "move_down");

    /* Overlay override + empty-string removal + addition */
    const gchar *overlay_toml =
        "[ide.keys.normal]\n"
        "\"j\" = \"page_down\"\n"
        "\"Space\" = \"leader\"\n"
        "[ide.keys.select]\n"
        "\"x\" = \"\"\n";
    g_assert_true(kajo_cfg_domain_parse_toml_str(s_ide, reloaded, overlay_toml, -1, TRUE, "10-keys.toml"));
    g_assert_cmpuint(reloaded->key_remaps->len, ==, 4);

    const KajoIdeKeyRemap *o0 = g_ptr_array_index(reloaded->key_remaps, 0);
    const KajoIdeKeyRemap *o1 = g_ptr_array_index(reloaded->key_remaps, 1);
    const KajoIdeKeyRemap *o2 = g_ptr_array_index(reloaded->key_remaps, 2);
    const KajoIdeKeyRemap *o3 = g_ptr_array_index(reloaded->key_remaps, 3);
    g_assert_cmpstr(o0->state, ==, "normal");
    g_assert_cmpstr(o0->key, ==, "Ctrl+k");
    g_assert_cmpstr(o0->action, ==, "focus_up");
    g_assert_cmpstr(o1->state, ==, "normal");
    g_assert_cmpstr(o1->key, ==, "Space");
    g_assert_cmpstr(o1->action, ==, "leader");
    g_assert_cmpstr(o2->state, ==, "normal");
    g_assert_cmpstr(o2->key, ==, "j");
    g_assert_cmpstr(o2->action, ==, "page_down");
    g_assert_cmpstr(o3->state, ==, "normal");
    g_assert_cmpstr(o3->key, ==, "k");
    g_assert_cmpstr(o3->action, ==, "move_up");
}

static void
test_comp_toml_hdr_roundtrip(void)
{
    g_autofree gchar *tmpdir = g_dir_make_tmp("kajo-cfg-hdr-XXXXXX", NULL);
    g_assert_nonnull(tmpdir);

    g_autofree gchar *comp_path = g_build_filename(tmpdir, "comp.toml", NULL);
    g_autofree gchar *out_path  = g_build_filename(tmpdir, "outputs.toml", NULL);

    g_assert_true(g_file_set_contents(comp_path,
        "# Preserve header\n"
        "[layout]\n"
        "inactive_border_color = \"#333842\"\n"
        "[effects]\n"
        "dither = true\n"
        "[effects.glass]\n"
        "tint = \"#101824\"\n", -1, NULL));

    g_assert_true(g_file_set_contents(out_path,
        "[[output]]\n"
        "match = \"HDMI-A-1\"\n"
        "enabled = false\n"
        "vrr = \"on-demand\"\n", -1, NULL));

    g_assert_true(kajo_config_comp_save_output_rule(
        tmpdir,
        "eDP-1",
        "Samsung Display Corp. 0x41AA",
        "2880x1800@120.000",
        "2.00",
        "normal",
        "off",
        "auto",
        617,
        NULL));

    g_autofree gchar *out_after = NULL;
    g_assert_true(g_file_get_contents(out_path, &out_after, NULL, NULL));
    g_assert_nonnull(strstr(out_after, "match = \"HDMI-A-1\""));
    g_assert_nonnull(strstr(out_after, "enabled = false"));
    g_assert_nonnull(strstr(out_after, "match = \"eDP-1\""));
    g_assert_nonnull(strstr(out_after, "hdr = \"auto\""));
    g_assert_nonnull(strstr(out_after, "hdr_peak_nits = 617"));

    g_assert_cmpint(kajo_config_comp_read_sdr_white_nits(tmpdir), ==, 203);
    g_assert_false(kajo_config_comp_save_sdr_white_nits(tmpdir, 50, NULL));
    g_assert_false(kajo_config_comp_save_sdr_white_nits(tmpdir, 1200, NULL));
    g_assert_true(kajo_config_comp_save_sdr_white_nits(tmpdir, 260, NULL));
    g_assert_cmpint(kajo_config_comp_read_sdr_white_nits(tmpdir), ==, 260);

    g_autofree gchar *comp_after = NULL;
    g_assert_true(g_file_get_contents(comp_path, &comp_after, NULL, NULL));
    g_assert_nonnull(strstr(comp_after, "# Preserve header"));
    g_assert_nonnull(strstr(comp_after, "sdr_white_nits"));
    g_assert_nonnull(strstr(comp_after, "= 260.0"));
    g_assert_nonnull(strstr(comp_after, "inactive_border_color = \"#333842\""));
    g_assert_nonnull(strstr(comp_after, "tint = \"#101824\""));

    /* In-place update preserves existing scalar layout */
    g_assert_true(kajo_config_comp_save_sdr_white_nits(tmpdir, 300, NULL));
    g_assert_cmpint(kajo_config_comp_read_sdr_white_nits(tmpdir), ==, 300);

    rm_rf(tmpdir);
}

/* 11. P0-10: Patcher inserting into final section lacking trailing newline + comp.toml validation */
static void
test_toml_patch_no_trailing_newline_and_validation(void)
{
    g_autofree gchar *tmpdir = g_dir_make_tmp("kajo-cfg-nonl-XXXXXX", NULL);
    g_autofree gchar *comp_path = g_build_filename(tmpdir, "comp.toml", NULL);

    /* Deliberately omit trailing '\n' at EOF inside [effects] */
    g_assert_true(g_file_set_contents(comp_path,
        "[effects]\n"
        "dither = true", -1, NULL));

    g_autoptr(GError) err = NULL;
    g_assert_true(kajo_config_comp_save_sdr_white_nits(tmpdir, 203, &err));
    g_assert_no_error(err);

    g_autofree gchar *after = NULL;
    g_assert_true(g_file_get_contents(comp_path, &after, NULL, NULL));
    toml_result_t parsed = toml_parse(after, (int)strlen(after));
    g_assert_true(parsed.ok);
    toml_free(parsed);
    g_assert_nonnull(strstr(after, "dither = true\n"));
    g_assert_cmpint(kajo_config_comp_read_sdr_white_nits(tmpdir), ==, 203);

    /* Corrupt existing comp.toml syntax: comp save must refuse to write invalid TOML */
    g_assert_true(g_file_set_contents(comp_path, "[effects\nbroken = ===", -1, NULL));
    g_assert_false(kajo_config_comp_save_sdr_white_nits(tmpdir, 250, &err));
    g_assert_nonnull(err);
    g_clear_error(&err);

    rm_rf(tmpdir);
}

/* 12. P1-32/33 + P2-20: sdr_white_nits=0 + conf.d overlay + preserve popup_opacity, epsilon & extra layer_rule keys */
static void
test_comp_sdr_zero_confd_and_preserved_fields(void)
{
    g_autofree gchar *tmpdir = g_dir_make_tmp("kajo-cfg-preserve-XXXXXX", NULL);
    g_autofree gchar *comp_path = g_build_filename(tmpdir, "comp.toml", NULL);
    g_autofree gchar *rules_path = g_build_filename(tmpdir, "rules.toml", NULL);
    g_autofree gchar *confd_dir = g_build_filename(tmpdir, "conf.d", NULL);
    g_mkdir_with_parents(confd_dir, 0755);

    g_assert_true(g_file_set_contents(comp_path,
        "[layout]\n"
        "gap_px = 6\n"
        "[effects]\n"
        "dither = true\n"
        "[animations.overview]\n"
        "epsilon = 0.0025\n", -1, NULL));

    g_assert_true(g_file_set_contents(rules_path,
        "[[layer_rule]]\n"
        "namespace = [\"^kajo$\"]\n"
        "opacity = 0.80\n"
        "popup_opacity = 0.95\n"
        "blur = true\n"
        "corner_radius = 12\n", -1, NULL));

    /* sdr_white_nits = 0 (auto) round-trips cleanly */
    g_autoptr(GError) err = NULL;
    g_assert_true(kajo_config_comp_save_sdr_white_nits(tmpdir, 0, &err));
    g_assert_no_error(err);
    g_assert_cmpint(kajo_config_comp_read_sdr_white_nits(tmpdir), ==, 0);

    /* conf.d overlay overrides comp.toml for sdr_white_nits */
    g_autofree gchar *dropin = g_build_filename(confd_dir, "50-sdr.toml", NULL);
    g_assert_true(g_file_set_contents(dropin, "[effects]\nsdr_white_nits = 310.0\n", -1, NULL));
    g_assert_cmpint(kajo_config_comp_read_sdr_white_nits(tmpdir), ==, 310);

    /* Combined save preserves custom popup_opacity, extra layer_rule keys, and overview epsilon */
    KajoCompEffectsCfg fx = {0};
    const char *const ns_ids[] = { "kajo" };
    gboolean xray_in[1] = { TRUE };
    g_assert_true(kajo_config_comp_read_effects(tmpdir, &fx, ns_ids, xray_in, 1));
    fx.overview_duration_ms = 0;
    g_strlcpy(fx.overview_mode, "instant", sizeof(fx.overview_mode));
    g_strlcpy(fx.overview_preset, "instant", sizeof(fx.overview_preset));

    const int new_op[1] = { 70 };
    const gboolean new_xray[1] = { FALSE };
    g_assert_true(kajo_config_comp_save_all(tmpdir, 12, &fx, ns_ids, new_op, new_xray, 1, &err));
    g_assert_no_error(err);

    g_autofree gchar *comp_after = NULL;
    g_assert_true(g_file_get_contents(comp_path, &comp_after, NULL, NULL));
    g_assert_nonnull(strstr(comp_after, "gap_px = 12"));
    g_assert_nonnull(strstr(comp_after, "epsilon = 0.0025"));
    g_assert_null(strstr(comp_after, "epsilon = 0.0005"));

    g_autofree gchar *rules_after = NULL;
    g_assert_true(g_file_get_contents(rules_path, &rules_after, NULL, NULL));
    g_assert_nonnull(strstr(rules_after, "opacity = 0.70"));
    g_assert_nonnull(strstr(rules_after, "popup_opacity = 0.95"));
    g_assert_nonnull(strstr(rules_after, "xray = false"));
    g_assert_nonnull(strstr(rules_after, "corner_radius = 12"));

    rm_rf(tmpdir);
}

typedef struct {
    KajoConfigStore *store;
    gboolean         destroyed;
} ReentrantDestroyCtx;

static void
on_reentrant_sub_destroy(gpointer data)
{
    ReentrantDestroyCtx *ctx = data;
    /* Calling back into store under destroy_notify must NOT deadlock */
    g_autoptr(KajoThemeCfgRef) snap = kajo_config_store_acquire_theme(ctx->store);
    g_assert_nonnull(snap);
    ctx->destroyed = TRUE;
}

static void
noop_cfg_cb(KajoConfigStore *store G_GNUC_UNUSED,
            KajoConfigDomain domains G_GNUC_UNUSED,
            gpointer         user_data G_GNUC_UNUSED)
{
}

typedef struct {
    KajoConfigStore *store;
    gint             calls;
} DestroyRaceProbe;

static void
destroy_race_cb(KajoConfigStore *store,
                KajoConfigDomain domains G_GNUC_UNUSED,
                gpointer         user_data)
{
    DestroyRaceProbe *p = user_data;
    g_autoptr(KajoThemeCfgRef) snap = kajo_config_store_acquire_theme(store);
    g_assert_nonnull(snap);
    g_atomic_int_inc(&p->calls);
}

/* 13. P0-11: unsubscribe() must not deadlock on re-entrant destroy_notify; destroy() safe with queued PendingNotify */
static void
test_store_unsubscribe_reentrant_and_destroy_pending_notify(void)
{
    g_autofree gchar *tmpdir = g_dir_make_tmp("kajo-cfg-lock-XXXXXX", NULL);
    KajoConfigStore *store = kajo_config_store_new_for_dir(tmpdir);

    /* (a) Re-entrant destroy_notify in unsubscribe() */
    ReentrantDestroyCtx rctx = { .store = store, .destroyed = FALSE };
    guint id = kajo_config_store_subscribe(
        store, KAJO_CONFIG_DOMAIN_THEME, noop_cfg_cb, &rctx, on_reentrant_sub_destroy);
    g_assert_cmpuint(id, !=, 0);
    kajo_config_store_unsubscribe(store, id);
    g_assert_true(rctx.destroyed);

    /* (b) Queued cross-thread PendingNotify survives kajo_config_store_destroy() without UAF */
    GMainContext *sub_ctx = g_main_context_new();
    g_main_context_push_thread_default(sub_ctx);
    DestroyRaceProbe probe = { .store = store, .calls = 0 };
    guint id2 = kajo_config_store_subscribe(
        store, KAJO_CONFIG_DOMAIN_THEME, destroy_race_cb, &probe, NULL);
    g_assert_cmpuint(id2, !=, 0);
    g_main_context_pop_thread_default(sub_ctx);

    /* Update from a worker thread so notification is queued onto sub_ctx */
    GThread *w = g_thread_new("cfg-race-writer", worker_update_theme, store);
    g_thread_join(w);

    /* Destroy store BEFORE draining sub_ctx */
    kajo_config_store_destroy(store);

    /* Drain sub_ctx: must not UAF store, and inactive subscriber callback must be skipped */
    while (g_main_context_iteration(sub_ctx, FALSE)) {}
    g_assert_cmpint(g_atomic_int_get(&probe.calls), ==, 0);

    g_main_context_unref(sub_ctx);
    rm_rf(tmpdir);
}

/* 14. P2-19: Quoted section headers with spaces and triple-quoted multiline strings */
static void
test_toml_patcher_quoted_sections_and_multiline_strings(void)
{
    g_autofree gchar *tmpdir = g_dir_make_tmp("kajo-cfg-quotes-XXXXXX", NULL);
    g_autofree gchar *ide_path = g_build_filename(tmpdir, "ide.toml", NULL);

    /* Quoted section [keys."my state"] must terminate previous section cleanly */
    GString *doc = g_string_new(
        "[editor]\n"
        "tab_width = 4\n"
        "[keys.\"my state\"]\n"
        "tab_width = 99\n");
    kajo_toml_patch_or_insert_scalar(doc, "editor", "font_size_px", "16");
    g_assert_nonnull(strstr(doc->str, "tab_width = 4\nfont_size_px"));
    g_assert_nonnull(strstr(doc->str, "[keys.\"my state\"]\ntab_width = 99"));
    g_string_free(doc, TRUE);

    /* Triple-quoted multiline string triggers safe .bak fallback instead of corrupting TOML */
    const char *ml_toml =
        "font_family = \"\"\"\n"
        "Fira Code\"\"\"\n"
        "tab_width = 4\n";
    g_assert_true(g_file_set_contents(ide_path, ml_toml, -1, NULL));

    const KajoDomainSchema *s = kajo_schema_get_ide();
    g_autoptr(KajoIdeCfg) old_base = kajo_ide_cfg_new_default();
    g_assert_true(kajo_cfg_domain_parse_toml_str(s, old_base, ml_toml, -1, FALSE, ide_path));
    g_autoptr(KajoIdeCfg) draft = kajo_ide_cfg_copy(old_base);
    g_free(draft->font_family);
    draft->font_family = g_strdup("JetBrains Mono");

    g_autoptr(GError) err = NULL;
    g_test_expect_message(G_LOG_DOMAIN, G_LOG_LEVEL_WARNING, "*could not update*");
    g_assert_true(kajo_cfg_domain_save_patched(s, old_base, draft, ml_toml, ide_path, &err));
    g_test_assert_expected_messages();
    g_assert_no_error(err);

    g_autofree gchar *after = NULL;
    g_assert_true(g_file_get_contents(ide_path, &after, NULL, NULL));
    g_autoptr(KajoIdeCfg) reloaded = kajo_ide_cfg_new_default();
    g_assert_true(kajo_cfg_domain_parse_toml_str(s, reloaded, after, -1, FALSE, ide_path));
    g_assert_cmpstr(reloaded->font_family, ==, "JetBrains Mono");

    rm_rf(tmpdir);
}

static void
mutate_ide_wrap_true(KajoIdeCfg *draft, gpointer ud G_GNUC_UNUSED)
{
    draft->word_wrap = TRUE;
}

/* 15. P2-21: update_domain_generic() respects shipped KAJO_DEFAULTS_DIR when user file exists */
static void
test_store_update_respects_shipped_defaults_dir(void)
{
    g_autofree gchar *tmpdir = g_dir_make_tmp("kajo-cfg-shipdef-XXXXXX", NULL);
    g_autofree gchar *defdir = g_build_filename(tmpdir, "defaults", NULL);
    g_autofree gchar *usrdir = g_build_filename(tmpdir, "user", NULL);
    g_mkdir_with_parents(defdir, 0755);
    g_mkdir_with_parents(usrdir, 0755);

    g_autofree gchar *def_ide = g_build_filename(defdir, "ide.toml", NULL);
    g_assert_true(g_file_set_contents(def_ide, "tab_width = 8\n", -1, NULL));

    g_autofree gchar *usr_ide = g_build_filename(usrdir, "ide.toml", NULL);
    g_assert_true(g_file_set_contents(usr_ide, "# keep me\nfont_size_px = 15\n", -1, NULL));

    g_autofree gchar *prev_env = g_strdup(g_getenv("KAJO_DEFAULTS_DIR"));
    g_setenv("KAJO_DEFAULTS_DIR", defdir, TRUE);

    g_autoptr(KajoConfigStore) store = kajo_config_store_new_for_dir(usrdir);
    g_autoptr(GError) err = NULL;
    g_assert_true(kajo_config_store_update_ide(store, mutate_ide_wrap_true, NULL, &err));
    g_assert_no_error(err);

    g_autoptr(KajoIdeCfgRef) snap = kajo_config_store_acquire_ide(store);
    g_assert_cmpint(snap->tab_width, ==, 8);
    g_assert_cmpint(snap->font_size_px, ==, 15);
    g_assert_true(snap->word_wrap);

    g_autofree gchar *usr_after = NULL;
    g_assert_true(g_file_get_contents(usr_ide, &usr_after, NULL, NULL));
    g_assert_nonnull(strstr(usr_after, "# keep me"));
    g_autofree gchar *bak_path = g_strconcat(usr_ide, ".bak", NULL);
    g_assert_false(g_file_test(bak_path, G_FILE_TEST_EXISTS));

    if (prev_env)
        g_setenv("KAJO_DEFAULTS_DIR", prev_env, TRUE);
    else
        g_unsetenv("KAJO_DEFAULTS_DIR");

    rm_rf(tmpdir);
}

static void
test_comp_input_helpers(void)
{
    g_autofree gchar *tmpdir = g_dir_make_tmp("kajo-test-comp-input-XXXXXX", NULL);
    g_assert_nonnull(tmpdir);

    /* 1. Defaults when no user comp.toml exists */
    KajoCompInputCfg cfg;
    g_assert_true(kajo_config_comp_read_input(tmpdir, &cfg));
    g_assert_cmpstr(cfg.xkb_layout, ==, "us");
    g_assert_cmpstr(cfg.xkb_options, ==, "");
    g_assert_true(cfg.numlock_on_startup);
    g_assert_cmpint(cfg.repeat_rate, ==, 35);
    g_assert_cmpint(cfg.repeat_delay, ==, 250);
    g_assert_true(cfg.touchpad_tap);
    g_assert_true(cfg.touchpad_natural_scroll);
    g_assert_true(cfg.touchpad_dwt);
    g_assert_cmpstr(cfg.mouse_accel_profile, ==, "flat");
    g_assert_cmpfloat_with_epsilon(cfg.mouse_accel_speed, 0.0, 1e-6);
    g_assert_false(cfg.mouse_natural_scroll);

    /* 2. Save seeds comp.toml and round-trips all 11 keys */
    g_strlcpy(cfg.xkb_layout, "us,de", sizeof(cfg.xkb_layout));
    g_strlcpy(cfg.xkb_options, "grp:alt_shift_toggle", sizeof(cfg.xkb_options));
    cfg.numlock_on_startup      = FALSE;
    cfg.repeat_rate             = 60;
    cfg.repeat_delay            = 180;
    cfg.touchpad_tap            = FALSE;
    cfg.touchpad_natural_scroll = FALSE;
    cfg.touchpad_dwt            = FALSE;
    g_strlcpy(cfg.mouse_accel_profile, "adaptive", sizeof(cfg.mouse_accel_profile));
    cfg.mouse_accel_speed       = 0.35;
    cfg.mouse_natural_scroll    = TRUE;

    g_autoptr(GError) err = NULL;
    g_assert_true(kajo_config_comp_save_input(tmpdir, &cfg, &err));
    g_assert_no_error(err);

    KajoCompInputCfg read_back;
    g_assert_true(kajo_config_comp_read_input(tmpdir, &read_back));
    g_assert_cmpstr(read_back.xkb_layout, ==, "us,de");
    g_assert_cmpstr(read_back.xkb_options, ==, "grp:alt_shift_toggle");
    g_assert_false(read_back.numlock_on_startup);
    g_assert_cmpint(read_back.repeat_rate, ==, 60);
    g_assert_cmpint(read_back.repeat_delay, ==, 180);
    g_assert_false(read_back.touchpad_tap);
    g_assert_false(read_back.touchpad_natural_scroll);
    g_assert_false(read_back.touchpad_dwt);
    g_assert_cmpstr(read_back.mouse_accel_profile, ==, "adaptive");
    g_assert_cmpfloat_with_epsilon(read_back.mouse_accel_speed, 0.35, 1e-6);
    g_assert_true(read_back.mouse_natural_scroll);

    /* 3. Preserves custom comments and unrelated sections when patching */
    g_autofree gchar *comp_path = g_build_filename(tmpdir, "comp.toml", NULL);
    const char *custom_doc =
        "# My custom header comment\n"
        "[layout]\n"
        "gap_px = 14 # keep layout comment\n"
        "\n"
        "[input.keyboard]\n"
        "xkb_layout = \"us\" # inline comment\n"
        "repeat_rate = 35\n";
    g_assert_true(g_file_set_contents(comp_path, custom_doc, -1, NULL));

    /* 4. Clamping & validation: empty layout -> "us", out-of-range numerics clamped, invalid profile -> "flat" */
    KajoCompInputCfg bad;
    kajo_config_comp_input_init_defaults(&bad);
    g_strlcpy(bad.xkb_layout, "   ", sizeof(bad.xkb_layout));
    bad.repeat_rate       = 999;
    bad.repeat_delay      = 10;
    g_strlcpy(bad.mouse_accel_profile, "bogus", sizeof(bad.mouse_accel_profile));
    bad.mouse_accel_speed = -5.5;
    g_assert_true(kajo_config_comp_save_input(tmpdir, &bad, &err));
    g_assert_no_error(err);

    g_autofree gchar *patched = NULL;
    g_assert_true(g_file_get_contents(comp_path, &patched, NULL, NULL));
    g_assert_nonnull(strstr(patched, "# My custom header comment"));
    g_assert_nonnull(strstr(patched, "gap_px = 14 # keep layout comment"));

    KajoCompInputCfg clamped;
    g_assert_true(kajo_config_comp_read_input(tmpdir, &clamped));
    g_assert_cmpstr(clamped.xkb_layout, ==, "us");
    g_assert_cmpint(clamped.repeat_rate, ==, 200);
    g_assert_cmpint(clamped.repeat_delay, ==, 50);
    g_assert_cmpstr(clamped.mouse_accel_profile, ==, "flat");
    g_assert_cmpfloat_with_epsilon(clamped.mouse_accel_speed, -1.0, 1e-6);

    /* 5. conf.d drop-in overlay overrides comp.toml */
    g_autofree gchar *confd_dir = g_build_filename(tmpdir, "conf.d", NULL);
    g_assert_cmpint(g_mkdir_with_parents(confd_dir, 0755), ==, 0);
    g_autofree gchar *dropin = g_build_filename(confd_dir, "50-input.toml", NULL);
    g_assert_true(g_file_set_contents(dropin,
        "[input.keyboard]\n"
        "xkb_layout = \"us,fi\"\n"
        "repeat_rate = 50\n"
        "[input.mouse]\n"
        "accel_profile = \"adaptive\"\n"
        "accel_speed = 0.25\n", -1, NULL));

    KajoCompInputCfg overlaid;
    g_assert_true(kajo_config_comp_read_input(tmpdir, &overlaid));
    g_assert_cmpstr(overlaid.xkb_layout, ==, "us,fi");
    g_assert_cmpint(overlaid.repeat_rate, ==, 50);
    g_assert_cmpstr(overlaid.mouse_accel_profile, ==, "adaptive");
    g_assert_cmpfloat_with_epsilon(overlaid.mouse_accel_speed, 0.25, 1e-6);

    rm_rf(tmpdir);
}

int
main(int argc, char *argv[])
{
    g_test_init(&argc, &argv, NULL);

    g_test_add_func("/config/defaults-file-parity", test_defaults_file_parity);
    g_test_add_func("/config/domain/theme", test_domain_theme);
    g_test_add_func("/config/domain/shell", test_domain_shell);
    g_test_add_func("/config/domain/ide-files-mod", test_domain_ide_files_mod);
    g_test_add_func("/config/domain/ide-key-remaps", test_domain_ide_key_remaps);
    g_test_add_func("/config/store/confd-overlay-and-save", test_confd_overlay_and_save);
    g_test_add_func("/config/store/concurrent-readers-and-reload", test_concurrent_readers_and_reload);
    g_test_add_func("/config/migrate/legacy-json", test_legacy_json_migration);
    g_test_add_func("/config/store/syntax-error-preservation", test_syntax_error_preservation_and_save_guard);
    g_test_add_func("/config/store/surgical-patch-preserves-comments", test_surgical_patch_preserves_comments_and_unknown_keys);
    g_test_add_func("/config/store/patcher-never-writes-unparsable-file", test_patcher_never_writes_unparsable_file);
    g_test_add_func("/config/store/subscriber-runs-on-subscriber-thread", test_subscriber_runs_on_subscriber_thread);
    g_test_add_func("/config/comp-toml-helpers/roundtrip", test_comp_toml_helpers_roundtrip);
    g_test_add_func("/config/comp-toml-helpers/hdr-roundtrip", test_comp_toml_hdr_roundtrip);
    g_test_add_func("/config/patcher/no-trailing-newline-and-validation", test_toml_patch_no_trailing_newline_and_validation);
    g_test_add_func("/config/comp-toml-helpers/sdr-zero-confd-and-preserved-fields", test_comp_sdr_zero_confd_and_preserved_fields);
    g_test_add_func("/config/store/unsubscribe-reentrant-and-destroy-pending-notify", test_store_unsubscribe_reentrant_and_destroy_pending_notify);
    g_test_add_func("/config/patcher/quoted-sections-and-multiline-strings", test_toml_patcher_quoted_sections_and_multiline_strings);
    g_test_add_func("/config/store/update-respects-shipped-defaults-dir", test_store_update_respects_shipped_defaults_dir);
    g_test_add_func("/config/comp-toml-helpers/input", test_comp_input_helpers);

    return g_test_run();
}
