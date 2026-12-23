#include <glib.h>
#include <glib/gstdio.h>
#include <archive.h>
#include <archive_entry.h>
#include <string.h>
#include <stdio.h>
#include "../src/mod/mod_engine.h"
#include "../src/mod/mod_audio.h"
#include "../src/mod/mod_archive.h"
#include "../src/mod/mod_playlist.h"
#include "../src/mod/mod_library_model.h"

/* Build a minimal valid 4-channel ProTracker M.K. module in memory */
static GBytes *
build_synthetic_amiga_mod(void)
{
    /* 1084-byte header + 1 pattern (1024 bytes) + 64 bytes sample data = 2172 bytes */
    gsize total = 1084 + 1024 + 64;
    guint8 *buf = g_malloc0(total);

    /* Song title (20 bytes) */
    memcpy(buf, "TURRICAN TEST MOD", 17);

    /* Sample 1 at offset 20 (30 bytes) */
    memcpy(buf + 20, "PAULA LEAD SYNTH", 16);
    buf[20 + 22] = 0x00;
    buf[20 + 23] = 32;   /* 32 words = 64 bytes */
    buf[20 + 24] = 0;    /* finetune */
    buf[20 + 25] = 64;   /* volume 64 */
    buf[20 + 26] = 0x00;
    buf[20 + 27] = 4;    /* repeat offset = 4 words = 8 bytes */
    buf[20 + 28] = 0x00;
    buf[20 + 29] = 28;   /* repeat len = 28 words = 56 bytes */

    /* Sample 2 at offset 50 (30 bytes) */
    memcpy(buf + 50, "BASS DRUM PUNCH", 15);
    buf[50 + 22] = 0x00;
    buf[50 + 23] = 0;    /* 0 words (metadata-only slot) */
    buf[50 + 25] = 48;
    buf[50 + 29] = 1;

    /* Song length = 1 order at offset 950, restart = 127 at 951 */
    buf[950] = 1;
    buf[951] = 127;
    buf[952] = 0; /* Order 0 -> Pattern 0 */

    /* Magic "M.K." at offset 1080 */
    memcpy(buf + 1080, "M.K.", 4);

    /* Pattern 0 row 0 channel 0: Sample 1, Period 428 (C-2), Effect 0 */
    guint8 *row0 = buf + 1084;
    row0[0] = 0x10 | ((428 >> 8) & 0x0F);
    row0[1] = 428 & 0xFF;
    row0[2] = 0x10;
    row0[3] = 0x00;

    /* Sample 1 waveform (64 bytes square/saw wave) */
    for (int i = 0; i < 64; i++) {
        buf[1084 + 1024 + i] = (guint8)((i < 32) ? 60 : -60);
    }

    return g_bytes_new_take(buf, total);
}

/* Build a minimal valid C64 PSID v2 file with a real 6502 init/play routine */
static GBytes *
build_synthetic_c64_sid(void)
{
    /* 124-byte PSID v2 header + 2-byte load addr ($1000) + 32 bytes 6502 code */
    gsize total = 124 + 2 + 32;
    guint8 *buf = g_malloc0(total);

    memcpy(buf, "PSID", 4);
    buf[4] = 0x00; buf[5] = 0x02; /* version 2 */
    buf[6] = 0x00; buf[7] = 0x7C; /* data offset 124 */
    buf[8] = 0x00; buf[9] = 0x00; /* load addr 0 (in data) */
    buf[10] = 0x10; buf[11] = 0x00; /* init addr $1000 */
    buf[12] = 0x10; buf[13] = 0x12; /* play addr $1012 */
    buf[14] = 0x00; buf[15] = 0x02; /* 2 subsongs */
    buf[16] = 0x00; buf[17] = 0x01; /* start song 1 */

    strcpy((char *)(buf + 0x16), "Commando Test Tune");
    strcpy((char *)(buf + 0x36), "Rob Hubbard");
    strcpy((char *)(buf + 0x56), "1985 Elite");

    /* Flags at 0x76..0x77: PAL (bit 2 = 1 -> 0x04) + MOS 6581 (bit 4 = 1 -> 0x10) = 0x14 */
    buf[0x76] = 0x00;
    buf[0x77] = 0x14;

    /* Little-endian load address $1000 */
    buf[124] = 0x00;
    buf[125] = 0x10;

    /* 6502 Init routine at $1000:
     * A9 0F       LDA #$0F
     * 8D 18 D4    STA $D418  (Volume 15)
     * A9 1C       LDA #$1C
     * 8D 01 D4    STA $D401  (Voice 1 Freq Hi = $1C)
     * A9 F0       LDA #$F0
     * 8D 06 D4    STA $D406  (Voice 1 SR = $F0)
     * A9 21       LDA #$21
     * 8D 04 D4    STA $D404  (Voice 1 Sawtooth + Gate)
     * 60          RTS
     * Play routine at $1012:
     * EE 00 D4    INC $D400  (Modulate Voice 1 Freq Lo)
     * 60          RTS
     */
    static const guint8 k_6502_code[] = {
        0xA9, 0x0F, 0x8D, 0x18, 0xD4,
        0xA9, 0x1C, 0x8D, 0x01, 0xD4,
        0xA9, 0xF0, 0x8D, 0x06, 0xD4,
        0xA9, 0x21, 0x8D, 0x04, 0xD4,
        0x60, 0xEA,
        /* $1012: */
        0xEE, 0x00, 0xD4, 0x60
    };
    memcpy(buf + 126, k_6502_code, sizeof(k_6502_code));

    return g_bytes_new_take(buf, total);
}

static void
test_priority_routing_and_disambiguation(void)
{
    gchar *tmp_dir = g_dir_make_tmp("kajo-mod-test-XXXXXX", NULL);
    g_assert_nonnull(tmp_dir);

    /* 1. Companion & NFO classification */
    g_assert_true(kajo_mod_filename_is_companion("smpl.turrican2"));
    g_assert_true(kajo_mod_filename_is_companion("smp.wings_of_death"));
    g_assert_true(kajo_mod_filename_is_companion("ins.song"));
    g_assert_false(kajo_mod_filename_is_companion("mdat.turrican2"));
    g_assert_true(kajo_mod_filename_is_nfo("FILE_ID.DIZ"));
    g_assert_true(kajo_mod_filename_is_nfo("turrican2.readme"));

    /* 2. Amiga ProTracker MOD -> Priority 1 (UADE) */
    g_autoptr(GBytes) mod_bytes = build_synthetic_amiga_mod();
    g_autofree gchar *mod_path = g_build_filename(tmp_dir, "mod.turrican_test", NULL);
    gsize mod_len = 0;
    const guint8 *mod_data = g_bytes_get_data(mod_bytes, &mod_len);
    g_assert_true(g_file_set_contents(mod_path, (const gchar *)mod_data, (gssize)mod_len, NULL));
    g_assert_cmpint(kajo_mod_probe_file(mod_path, NULL), ==, KAJO_MOD_ENGINE_UADE);

    /* 3. C64 PSID .sid -> Priority 2 (libsidplayfp) */
    g_autoptr(GBytes) sid_bytes = build_synthetic_c64_sid();
    g_autofree gchar *sid_path = g_build_filename(tmp_dir, "Commando.sid", NULL);
    gsize sid_len = 0;
    const guint8 *sid_data = g_bytes_get_data(sid_bytes, &sid_len);
    g_assert_true(g_file_set_contents(sid_path, (const gchar *)sid_data, (gssize)sid_len, NULL));
    g_assert_cmpint(kajo_mod_probe_file(sid_path, NULL), ==, KAJO_MOD_ENGINE_SIDPLAYFP);

    /* 4. Amiga SidMon file (sid.monster without PSID/RSID magic) -> Priority 1 (UADE) */
    g_autofree gchar *sidmon_path = g_build_filename(tmp_dir, "sid.monster_beat", NULL);
    const char sidmon_hdr[] = "SIDMON II - THE MIDI VERSION";
    g_assert_true(g_file_set_contents(sidmon_path, sidmon_hdr, sizeof(sidmon_hdr), NULL));
    g_assert_cmpint(kajo_mod_probe_file(sidmon_path, NULL), ==, KAJO_MOD_ENGINE_UADE);

    /* 5. Console Chiptune (SPC700 magic) -> Priority 3 (libgme) */
    g_autofree gchar *spc_path = g_build_filename(tmp_dir, "bramble.spc", NULL);
    const char spc_hdr[] = "SNES-SPC700 Sound File Data v0.30";
    g_assert_true(g_file_set_contents(spc_path, spc_hdr, sizeof(spc_hdr), NULL));
    g_assert_cmpint(kajo_mod_probe_file(spc_path, NULL), ==, KAJO_MOD_ENGINE_GME);

    /* 6. PC FastTracker II (.xm) -> Priority 4 (libopenmpt) */
    g_autofree gchar *xm_path = g_build_filename(tmp_dir, "doskpop.xm", NULL);
    char xm_hdr[64];
    memset(xm_hdr, 0, sizeof(xm_hdr));
    memcpy(xm_hdr, "Extended Module: Doskpop", 24);
    g_assert_true(g_file_set_contents(xm_path, xm_hdr, sizeof(xm_hdr), NULL));
    g_assert_cmpint(kajo_mod_probe_file(xm_path, NULL), ==, KAJO_MOD_ENGINE_OPENMPT);

    g_unlink(mod_path);
    g_unlink(sid_path);
    g_unlink(sidmon_path);
    g_unlink(spc_path);
    g_unlink(xm_path);
    g_rmdir(tmp_dir);
    g_free(tmp_dir);
}

static void
test_protracker_sample_parser(void)
{
    g_autoptr(GBytes) mod_bytes = build_synthetic_amiga_mod();
    gsize len = 0;
    const guint8 *data = g_bytes_get_data(mod_bytes, &len);

    g_autoptr(GArray) samples = g_array_new(FALSE, TRUE, sizeof(KajoModSampleRow));
    g_autofree gchar *title = NULL;
    kajo_mod_parse_protracker_samples(data, len, samples, &title);

    g_assert_cmpstr(title, ==, "TURRICAN TEST MOD");
    g_assert_cmpuint(samples->len, ==, 2);

    const KajoModSampleRow *r0 = &g_array_index(samples, KajoModSampleRow, 0);
    g_assert_cmpstr(r0->idx_hex, ==, "01");
    g_assert_true(g_str_has_prefix(r0->ascii_name, "PAULA LEAD SYNTH"));
    g_assert_cmpstr(r0->length, ==, "00064");
    g_assert_cmpstr(r0->loop, ==, "0008..00064");
    g_assert_cmpstr(r0->vol, ==, "64");
}

static void
test_uade_and_sid_live_synthesis(void)
{
    gchar *tmp_dir = g_dir_make_tmp("kajo-mod-synth-XXXXXX", NULL);
    g_assert_nonnull(tmp_dir);

    /* Test 1: Open & synthesize Amiga ProTracker module via UADE (Priority 1) */
    g_autoptr(GBytes) mod_bytes = build_synthetic_amiga_mod();
    g_autofree gchar *mod_path = g_build_filename(tmp_dir, "test_amiga.mod", NULL);
    gsize mod_len = 0;
    const guint8 *mod_data = g_bytes_get_data(mod_bytes, &mod_len);
    g_assert_true(g_file_set_contents(mod_path, (const gchar *)mod_data, (gssize)mod_len, NULL));

    KajoModDspConfig dsp;
    kajo_mod_dsp_config_init(&dsp);

    g_autoptr(GError) err = NULL;
    g_autoptr(KajoModEngine) uade_eng = kajo_mod_engine_open(
        mod_path, 1, &dsp, "FILE_ID.DIZ", "Amiga Demo Rip", &err);
    g_assert_no_error(err);
    g_assert_nonnull(uade_eng);
    g_assert_cmpint(uade_eng->meta.engine, ==, KAJO_MOD_ENGINE_UADE);
    g_assert_true(strstr(uade_eng->meta.stil_text, "Amiga Demo Rip") != NULL);

    int16_t pcm[1024 * 2];
    gboolean ended = FALSE;
    int got = kajo_mod_engine_render(uade_eng, pcm, 1024, &ended);
    g_assert_cmpint(got, >, 0);

    /* Test 2: Open & synthesize C64 PSID tune via libsidplayfp + reSIDfp (Priority 2) */
    g_autoptr(GBytes) sid_bytes = build_synthetic_c64_sid();
    g_autofree gchar *sid_path = g_build_filename(tmp_dir, "Commando_Test.sid", NULL);
    gsize sid_len = 0;
    const guint8 *sid_data = g_bytes_get_data(sid_bytes, &sid_len);
    g_assert_true(g_file_set_contents(sid_path, (const gchar *)sid_data, (gssize)sid_len, NULL));

    g_autoptr(KajoModEngine) sid_eng = kajo_mod_engine_open(
        sid_path, 1, &dsp, NULL, NULL, &err);
    g_assert_no_error(err);
    g_assert_nonnull(sid_eng);
    g_assert_cmpint(sid_eng->meta.engine, ==, KAJO_MOD_ENGINE_SIDPLAYFP);
    g_assert_cmpint(sid_eng->meta.subsong_max, ==, 2);

    got = kajo_mod_engine_render(sid_eng, pcm, 1024, &ended);
    g_assert_cmpint(got, ==, 1024);
    gboolean has_nonzero_pcm = FALSE;
    for (int i = 0; i < 1024 * 2; i++) {
        if (pcm[i] != 0) { has_nonzero_pcm = TRUE; break; }
    }
    g_assert_true(has_nonzero_pcm);

    KajoModTelemetry tel;
    kajo_mod_engine_poll_telemetry(sid_eng, &tel);
    g_assert_true(tel.has_live_rows);
    g_assert_cmpint(tel.n_live_rows, ==, 4);
    g_assert_cmpstr(tel.live_rows[0].idx_hex, ==, "V1");

    g_unlink(mod_path);
    g_unlink(sid_path);
    g_rmdir(tmp_dir);
    g_free(tmp_dir);
}

static void
write_archive_entry(struct archive *a, const char *name, const guint8 *data, gsize len)
{
    struct archive_entry *entry = archive_entry_new();
    archive_entry_set_pathname(entry, name);
    archive_entry_set_size(entry, (la_int64_t)len);
    archive_entry_set_filetype(entry, AE_IFREG);
    archive_entry_set_perm(entry, 0644);
    g_assert_cmpint(archive_write_header(a, entry), ==, ARCHIVE_OK);
    g_assert_cmpint((int)archive_write_data(a, data, len), ==, (int)len);
    archive_entry_free(entry);
}

static void
test_archive_companion_and_nfo_extraction(void)
{
    gchar *tmp_dir = g_dir_make_tmp("kajo-mod-arch-XXXXXX", NULL);
    g_assert_nonnull(tmp_dir);

    g_autofree gchar *arch_path = g_build_filename(tmp_dir, "turrican2_pack.tar.gz", NULL);
    struct archive *a = archive_write_new();
    archive_write_add_filter_gzip(a);
    archive_write_set_format_pax_restricted(a);
    g_assert_cmpint(archive_write_open_filename(a, arch_path), ==, ARCHIVE_OK);

    g_autoptr(GBytes) mod_bytes = build_synthetic_amiga_mod();
    gsize mod_len = 0;
    const guint8 *mod_data = g_bytes_get_data(mod_bytes, &mod_len);

    const char companion_pcm[] = "TFMX SAMPLE DATA BANK";
    const char diz_content[]   = "Turrican II by Chris Huelsbeck (1991 Factor 5)";

    write_archive_entry(a, "turrican2/mdat.turrican2", mod_data, mod_len);
    write_archive_entry(a, "turrican2/smpl.turrican2", (const guint8 *)companion_pcm, sizeof(companion_pcm) - 1);
    write_archive_entry(a, "turrican2/FILE_ID.DIZ", (const guint8 *)diz_content, strlen(diz_content));

    archive_write_close(a);
    archive_write_free(a);

    g_assert_true(kajo_mod_path_is_archive(arch_path));

    g_autoptr(GError) err = NULL;
    g_autoptr(KajoModArchive) extracted = kajo_mod_archive_extract(arch_path, &err);
    g_assert_no_error(err);
    g_assert_nonnull(extracted);

    /* Only mdat.turrican2 is in module_paths; smpl.turrican2 is in companion_paths! */
    g_assert_cmpuint(extracted->module_paths->len, ==, 1);
    g_assert_cmpuint(extracted->companion_paths->len, ==, 1);
    g_assert_cmpstr(extracted->nfo_name, ==, "FILE_ID.DIZ");
    g_assert_cmpstr(extracted->nfo_text, ==, diz_content);

    /* Also verify KajoModPlaylist adds exactly 1 playable item from the archive */
    g_autoptr(KajoModPlaylist) pl = kajo_mod_playlist_new();
    int added = kajo_mod_playlist_add_path(pl, arch_path, &err);
    g_assert_no_error(err);
    g_assert_cmpint(added, ==, 1);
    g_assert_cmpuint(pl->items->len, ==, 1);

    /* Verify runtime preference auto_extract_archives = FALSE skips archives */
    kajo_mod_set_runtime_prefs(240.0, "  /tmp/hvsc-custom  ", FALSE);
    g_assert_cmpfloat_with_epsilon(kajo_mod_get_fallback_duration_sec(), 240.0, 0.01);
    g_autofree gchar *dup_hvsc = kajo_mod_dup_hvsc_path();
    g_assert_cmpstr(dup_hvsc, ==, "/tmp/hvsc-custom");
    g_assert_false(kajo_mod_get_auto_extract_archives());

    g_autoptr(KajoModPlaylist) pl_no_ext = kajo_mod_playlist_new();
    int added_disabled = kajo_mod_playlist_add_path(pl_no_ext, arch_path, &err);
    g_assert_no_error(err);
    g_assert_cmpint(added_disabled, ==, 0);
    g_assert_cmpuint(pl_no_ext->items->len, ==, 0);

    /* Clamping & empty-path clearing */
    kajo_mod_set_runtime_prefs(9999.0, "   ", TRUE);
    g_assert_cmpfloat_with_epsilon(kajo_mod_get_fallback_duration_sec(), 600.0, 0.01);
    g_assert_null(kajo_mod_dup_hvsc_path());
    g_assert_true(kajo_mod_get_auto_extract_archives());

    kajo_mod_set_runtime_prefs(180.0, NULL, TRUE);

    g_unlink(arch_path);
    g_rmdir(tmp_dir);
    g_free(tmp_dir);
}

/* Build a minimal valid NES NSF v1 file for libgme synthesis tests */
static GBytes *
build_synthetic_nes_nsf(void)
{
    static const guint8 k_nes_code[] = {
        /* Init at $8000: enable pulse 1 and emit tone */
        0xA9, 0x01, 0x8D, 0x15, 0x40, /* LDA #$01; STA $4015 */
        0xA9, 0xBF, 0x8D, 0x00, 0x40, /* LDA #$BF; STA $4000 */
        0xA9, 0x80, 0x8D, 0x02, 0x40, /* LDA #$80; STA $4002 */
        0xA9, 0x08, 0x8D, 0x03, 0x40, /* LDA #$08; STA $4003 */
        0x60,                         /* RTS */
        /* Play at $8015: */
        0x60                          /* RTS */
    };
    gsize total = 128 + sizeof(k_nes_code);
    guint8 *buf = g_malloc0(total);

    memcpy(buf, "NESM\x1A", 5);
    buf[5] = 1;    /* version 1 */
    buf[6] = 1;    /* total songs */
    buf[7] = 1;    /* starting song */
    buf[8] = 0x00; buf[9]  = 0x80; /* load addr $8000 */
    buf[10] = 0x00; buf[11] = 0x80; /* init addr $8000 */
    buf[12] = 0x15; buf[13] = 0x80; /* play addr $8015 */
    strcpy((char *)(buf + 0x0E), "NES Test Tune");
    strcpy((char *)(buf + 0x2E), "Kajo Test");
    strcpy((char *)(buf + 0x4E), "2026 Kajo");
    buf[0x6E] = 0x1A; buf[0x6F] = 0x41; /* NTSC speed 16666 us */
    buf[0x7A] = 0x00; /* NTSC */
    memcpy(buf + 128, k_nes_code, sizeof(k_nes_code));
    return g_bytes_new_take(buf, total);
}

static void
verify_backend_vtable_render_and_telemetry(const KajoModEngineVTable *vt,
                                           KajoModEngineKind          expected_kind,
                                           const gchar               *path)
{
    g_assert_nonnull(vt);
    g_assert_cmpint(vt->kind, ==, expected_kind);

    KajoModEngine *eng = g_new0(KajoModEngine, 1);
    eng->vt = vt;
    kajo_mod_metadata_init(&eng->meta);
    kajo_mod_dsp_config_init(&eng->dsp);

    g_autoptr(GError) err = NULL;
    gboolean ok = vt->open(eng, path, 1, &eng->dsp, &eng->meta, &err);
    g_assert_no_error(err);
    g_assert_true(ok);
    g_assert_cmpint(eng->meta.engine, ==, expected_kind);

    int16_t pcm[512 * 2];
    gboolean ended = FALSE;
    int got = kajo_mod_engine_render(eng, pcm, 512, &ended);
    g_assert_cmpint(got, >, 0);

    KajoModTelemetry tel;
    kajo_mod_engine_poll_telemetry(eng, &tel);
    g_assert_cmpfloat(tel.pos_sec, >=, 0.0);
    g_assert_cmpfloat(tel.duration_sec, >=, 0.0);

    kajo_mod_engine_free(eng);
}

static void
test_all_five_backends_render_and_telemetry(void)
{
    gchar *tmp_dir = g_dir_make_tmp("kajo-mod-5be-XXXXXX", NULL);
    g_assert_nonnull(tmp_dir);

    g_autoptr(GBytes) mod_bytes = build_synthetic_amiga_mod();
    g_autofree gchar *mod_path = g_build_filename(tmp_dir, "all5.mod", NULL);
    gsize mod_len = 0;
    const guint8 *mod_data = g_bytes_get_data(mod_bytes, &mod_len);
    g_assert_true(g_file_set_contents(mod_path, (const gchar *)mod_data, (gssize)mod_len, NULL));

    g_autoptr(GBytes) sid_bytes = build_synthetic_c64_sid();
    g_autofree gchar *sid_path = g_build_filename(tmp_dir, "all5.sid", NULL);
    gsize sid_len = 0;
    const guint8 *sid_data = g_bytes_get_data(sid_bytes, &sid_len);
    g_assert_true(g_file_set_contents(sid_path, (const gchar *)sid_data, (gssize)sid_len, NULL));

    g_autoptr(GBytes) nsf_bytes = build_synthetic_nes_nsf();
    g_autofree gchar *nsf_path = g_build_filename(tmp_dir, "all5.nsf", NULL);
    gsize nsf_len = 0;
    const guint8 *nsf_data = g_bytes_get_data(nsf_bytes, &nsf_len);
    g_assert_true(g_file_set_contents(nsf_path, (const gchar *)nsf_data, (gssize)nsf_len, NULL));

    verify_backend_vtable_render_and_telemetry(kajo_mod_backend_uade_vtable(),
                                               KAJO_MOD_ENGINE_UADE, mod_path);
    verify_backend_vtable_render_and_telemetry(kajo_mod_backend_sid_vtable(),
                                               KAJO_MOD_ENGINE_SIDPLAYFP, sid_path);
    verify_backend_vtable_render_and_telemetry(kajo_mod_backend_gme_vtable(),
                                               KAJO_MOD_ENGINE_GME, nsf_path);
    verify_backend_vtable_render_and_telemetry(kajo_mod_backend_openmpt_vtable(),
                                               KAJO_MOD_ENGINE_OPENMPT, mod_path);
    verify_backend_vtable_render_and_telemetry(kajo_mod_backend_xmp_vtable(),
                                               KAJO_MOD_ENGINE_XMP, mod_path);

    g_unlink(mod_path);
    g_unlink(sid_path);
    g_unlink(nsf_path);
    g_rmdir(tmp_dir);
    g_free(tmp_dir);
}

typedef struct {
    int    chunks_remaining;
    double duration_sec;
    int    seek_calls;
} MockAudioEnginePriv;

static void
mock_engine_close(KajoModEngine *eng)
{
    g_clear_pointer(&eng->priv, g_free);
}

static int
mock_engine_render(KajoModEngine *eng,
                   int16_t       *stereo_frames,
                   int            max_frames,
                   gboolean      *out_song_ended)
{
    MockAudioEnginePriv *p = (MockAudioEnginePriv *)eng->priv;
    for (int i = 0; i < max_frames; i++) {
        int16_t s = (int16_t)(((i & 16) != 0) ? 4000 : -4000);
        stereo_frames[i * 2]     = s;
        stereo_frames[i * 2 + 1] = s;
    }
    if (p->chunks_remaining > 0) {
        p->chunks_remaining--;
    }
    if (p->chunks_remaining <= 0 && out_song_ended) {
        *out_song_ended = TRUE;
    }
    return max_frames;
}

static gboolean
mock_engine_seek(KajoModEngine *eng, double target_sec)
{
    MockAudioEnginePriv *p = (MockAudioEnginePriv *)eng->priv;
    p->seek_calls++;
    eng->pos_sec = CLAMP(target_sec, 0.0, p->duration_sec);
    return TRUE;
}

static void
mock_engine_poll_telemetry(KajoModEngine *eng, KajoModTelemetry *out_tel)
{
    MockAudioEnginePriv *p = (MockAudioEnginePriv *)eng->priv;
    out_tel->pos_sec      = eng->pos_sec;
    out_tel->duration_sec = p->duration_sec;
    g_strlcpy(out_tel->cnt_clock, "MOCK", sizeof(out_tel->cnt_clock));
    out_tel->ch_vu[0] = 0.5;
}

static const KajoModEngineVTable k_mock_engine_vt = {
    .kind           = KAJO_MOD_ENGINE_XMP,
    .name           = "mock",
    .open           = NULL,
    .close          = mock_engine_close,
    .render         = mock_engine_render,
    .seek           = mock_engine_seek,
    .set_subsong    = NULL,
    .apply_dsp      = NULL,
    .poll_telemetry = mock_engine_poll_telemetry,
};

static KajoModEngine *
create_mock_audio_engine(int chunks_remaining, double duration_sec)
{
    KajoModEngine *eng = g_new0(KajoModEngine, 1);
    eng->vt = &k_mock_engine_vt;
    kajo_mod_metadata_init(&eng->meta);
    kajo_mod_dsp_config_init(&eng->dsp);
    eng->meta.engine       = KAJO_MOD_ENGINE_XMP;
    eng->meta.duration_sec = duration_sec;

    MockAudioEnginePriv *p = g_new0(MockAudioEnginePriv, 1);
    p->chunks_remaining = chunks_remaining;
    p->duration_sec     = duration_sec;
    eng->priv           = p;
    return eng;
}

typedef struct {
    GMainLoop *loop;
    int        ended_count;
    guint      timeout_id;
} SongEndedTestCtx;

static void
on_test_audio_song_ended(gpointer user_data)
{
    SongEndedTestCtx *ctx = (SongEndedTestCtx *)user_data;
    ctx->ended_count++;
    g_main_loop_quit(ctx->loop);
}

static gboolean
on_test_loop_timeout(gpointer user_data)
{
    SongEndedTestCtx *ctx = (SongEndedTestCtx *)user_data;
    ctx->timeout_id = 0;
    g_main_loop_quit(ctx->loop);
    return G_SOURCE_REMOVE;
}

static void
test_audio_song_ended_callback_without_polling(void)
{
    KajoModAudio *audio = kajo_mod_audio_new();
    g_assert_nonnull(audio);

    GMainLoop *loop = g_main_loop_new(NULL, FALSE);
    SongEndedTestCtx ctx = { .loop = loop, .ended_count = 0, .timeout_id = 0 };
    kajo_mod_audio_set_song_ended_callback(audio, on_test_audio_song_ended, &ctx, NULL);

    /* Unmapped state: no UI tick polling, song_ended must still fire via g_idle_add */
    kajo_mod_audio_set_vis_mapped(audio, FALSE);
    kajo_mod_audio_set_engine(audio, create_mock_audio_engine(2, 1.0), TRUE);

    ctx.timeout_id = g_timeout_add(3000, on_test_loop_timeout, &ctx);
    g_main_loop_run(loop);
    g_clear_handle_id(&ctx.timeout_id, g_source_remove);

    g_assert_cmpint(ctx.ended_count, ==, 1);

    kajo_mod_audio_free(audio);
    g_main_loop_unref(loop);
}

static void
test_audio_pause_seek_stop_snapshots(void)
{
    KajoModAudio *audio = kajo_mod_audio_new();
    g_assert_nonnull(audio);

    kajo_mod_audio_set_engine(audio, create_mock_audio_engine(10000, 120.0), TRUE);

    KajoModAudioSnapshot snap;
    memset(&snap, 0, sizeof(snap));
    gboolean progressed = FALSE;
    for (int i = 0; i < 100; i++) {
        if (kajo_mod_audio_get_snapshot(audio, &snap) && snap.pos_sec > 0.0) {
            progressed = TRUE;
            break;
        }
        g_usleep(10000);
    }
    g_assert_true(progressed);
    g_assert_true(snap.playing);
    g_assert_false(snap.paused);

    /* Pause and verify snapshot state */
    kajo_mod_audio_set_paused(audio, TRUE);
    g_assert_true(kajo_mod_audio_get_snapshot(audio, &snap));
    g_assert_false(snap.playing);
    g_assert_true(snap.paused);

    /* Seek while paused updates snapshot position and telemetry immediately */
    kajo_mod_audio_seek(audio, 42.5);
    g_assert_true(kajo_mod_audio_get_snapshot(audio, &snap));
    g_assert_cmpfloat_with_epsilon(snap.pos_sec, 42.5, 0.01);
    g_assert_false(snap.playing);
    g_assert_true(snap.paused);
    g_assert_false(snap.song_ended);
    g_assert_cmpstr(snap.telemetry.cnt_clock, ==, "MOCK");

    /* Resume */
    kajo_mod_audio_set_paused(audio, FALSE);
    g_assert_true(kajo_mod_audio_get_snapshot(audio, &snap));
    g_assert_true(snap.playing);
    g_assert_false(snap.paused);

    /* Stop resets position and playback flags */
    kajo_mod_audio_stop(audio);
    g_assert_true(kajo_mod_audio_get_snapshot(audio, &snap));
    g_assert_false(snap.playing);
    g_assert_false(snap.paused);
    g_assert_cmpfloat_with_epsilon(snap.pos_sec, 0.0, 0.01);

    kajo_mod_audio_free(audio);
}

static guint
count_dir_entries(const gchar *dir_path)
{
    GDir *d = g_dir_open(dir_path, 0, NULL);
    if (!d) return 0;
    guint n = 0;
    while (g_dir_read_name(d) != NULL) n++;
    g_dir_close(d);
    return n;
}

static gchar *
create_test_tar_gz(const gchar *dir,
                   const gchar *filename,
                   const gchar *mod1_name,
                   const gchar *mod2_name,
                   const gchar *comp_name,
                   const gchar *nfo_name,
                   const gchar *nfo_body,
                   gsize        nfo_len)
{
    gchar *arch_path = g_build_filename(dir, filename, NULL);
    struct archive *a = archive_write_new();
    archive_write_add_filter_gzip(a);
    archive_write_set_format_pax_restricted(a);
    g_assert_cmpint(archive_write_open_filename(a, arch_path), ==, ARCHIVE_OK);

    g_autoptr(GBytes) mod_bytes = build_synthetic_amiga_mod();
    gsize mod_len = 0;
    const guint8 *mod_data = g_bytes_get_data(mod_bytes, &mod_len);

    if (mod1_name)
        write_archive_entry(a, mod1_name, mod_data, mod_len);
    if (mod2_name)
        write_archive_entry(a, mod2_name, mod_data, mod_len);
    if (comp_name) {
        const char comp[] = "TFMX COMPANION SAMPLE BANK";
        write_archive_entry(a, comp_name, (const guint8 *)comp, sizeof(comp) - 1);
    }
    if (nfo_name && nfo_body)
        write_archive_entry(a, nfo_name, (const guint8 *)nfo_body, nfo_len);

    archive_write_close(a);
    archive_write_free(a);
    return arch_path;
}

static void
test_lazy_indexing_nfo_sharing_and_no_upfront_extract(void)
{
    gchar *tmp_dir = g_dir_make_tmp("kajo-mod-lazy-XXXXXX", NULL);
    g_assert_nonnull(tmp_dir);

    g_autofree gchar *cache_home = g_build_filename(tmp_dir, "cache", NULL);
    g_autofree gchar *runtime_dir = g_build_filename(tmp_dir, "runtime", NULL);
    g_assert_cmpint(g_mkdir_with_parents(cache_home, 0700), ==, 0);
    g_assert_cmpint(g_mkdir_with_parents(runtime_dir, 0700), ==, 0);

    g_autofree gchar *old_cache = g_strdup(g_getenv("XDG_CACHE_HOME"));
    g_autofree gchar *old_rt    = g_strdup(g_getenv("XDG_RUNTIME_DIR"));
    g_setenv("XDG_CACHE_HOME", cache_home, TRUE);
    g_setenv("XDG_RUNTIME_DIR", runtime_dir, TRUE);
    kajo_mod_archive_cache_clear_unpinned();

    const char diz[] = "Shared Archive NFO Content (Factor 5)";
    g_autofree gchar *arch_path = create_test_tar_gz(
        tmp_dir, "multi_track.tar.gz",
        "pack/mdat.track1", "pack/mdat.track2",
        "pack/smpl.track1", "pack/FILE_ID.DIZ", diz, strlen(diz));

    /* Adding archive to playlist must be header-only: zero extracted payloads */
    g_autoptr(KajoModPlaylist) pl = kajo_mod_playlist_new();
    g_autoptr(GError) err = NULL;
    int added = kajo_mod_playlist_add_path(pl, arch_path, &err);
    g_assert_no_error(err);
    g_assert_cmpint(added, ==, 2);
    g_assert_cmpuint(pl->items->len, ==, 2);

    g_autofree gchar *cache_archives = g_build_filename(cache_home, "kajo-mod", "archives", NULL);
    g_assert_cmpuint(count_dir_entries(cache_archives), ==, 0);
    g_assert_cmpuint(count_dir_entries(runtime_dir), ==, 0);

    KajoModPlaylistItem *it0 = g_ptr_array_index(pl->items, 0);
    KajoModPlaylistItem *it1 = g_ptr_array_index(pl->items, 1);
    g_assert_true(kajo_mod_playlist_item_is_archive(it0));
    g_assert_true(kajo_mod_playlist_item_is_archive(it1));
    g_assert_null(it0->file_path);
    g_assert_cmpstr(it0->archive_path, ==, arch_path);
    g_assert_cmpstr(it0->archive_member, ==, "pack/mdat.track1");
    g_assert_cmpstr(it1->archive_member, ==, "pack/mdat.track2");

    /* Both items must share a single KajoModNfo allocation */
    g_assert_nonnull(it0->nfo);
    g_assert_true(it0->nfo == it1->nfo);
    g_assert_true(kajo_mod_playlist_item_get_nfo_text(it0) == kajo_mod_playlist_item_get_nfo_text(it1));
    g_assert_cmpstr(kajo_mod_playlist_item_get_nfo_name(it0), ==, "FILE_ID.DIZ");
    g_assert_cmpstr(kajo_mod_playlist_item_get_nfo_text(it0), ==, diz);

    /* Directory-level NFO sharing across standalone files */
    g_autofree gchar *folder = g_build_filename(tmp_dir, "folder_mods", NULL);
    g_assert_cmpint(g_mkdir_with_parents(folder, 0700), ==, 0);
    g_autoptr(GBytes) mod_bytes = build_synthetic_amiga_mod();
    gsize mod_len = 0;
    const guint8 *mod_data = g_bytes_get_data(mod_bytes, &mod_len);
    g_autofree gchar *m1 = g_build_filename(folder, "mod.one", NULL);
    g_autofree gchar *m2 = g_build_filename(folder, "mod.two", NULL);
    g_autofree gchar *dnfo = g_build_filename(folder, "README.nfo", NULL);
    g_assert_true(g_file_set_contents(m1, (const gchar *)mod_data, (gssize)mod_len, NULL));
    g_assert_true(g_file_set_contents(m2, (const gchar *)mod_data, (gssize)mod_len, NULL));
    g_assert_true(g_file_set_contents(dnfo, "Dir NFO", 7, NULL));

    g_autoptr(KajoModPlaylist) pl_dir = kajo_mod_playlist_new();
    g_assert_cmpint(kajo_mod_playlist_add_path(pl_dir, folder, &err), ==, 2);
    g_assert_no_error(err);
    KajoModPlaylistItem *d0 = g_ptr_array_index(pl_dir->items, 0);
    KajoModPlaylistItem *d1 = g_ptr_array_index(pl_dir->items, 1);
    g_assert_nonnull(d0->nfo);
    g_assert_true(d0->nfo == d1->nfo);

    /* Verify oversized NFO (> 1 MB) is capped at KAJO_MOD_NFO_MAX_BYTES */
    gsize big_len = KAJO_MOD_NFO_MAX_BYTES + 4096;
    gchar *big_buf = g_malloc(big_len);
    memset(big_buf, 'A', big_len);
    g_autofree gchar *big_arch = create_test_tar_gz(
        tmp_dir, "big_nfo.tar.gz", "big/mdat.one", NULL, NULL, "big/BIG.NFO", big_buf, big_len);
    g_free(big_buf);
    g_autoptr(KajoModArchiveIndex) big_idx = kajo_mod_archive_scan(big_arch, NULL, &err);
    g_assert_no_error(err);
    g_assert_nonnull(big_idx);
    g_assert_nonnull(big_idx->nfo);
    g_assert_cmpuint(strlen(big_idx->nfo->text), <=, KAJO_MOD_NFO_MAX_BYTES);
    g_unlink(big_arch);

    /* Restore env */
    if (old_cache) g_setenv("XDG_CACHE_HOME", old_cache, TRUE);
    else g_unsetenv("XDG_CACHE_HOME");
    if (old_rt) g_setenv("XDG_RUNTIME_DIR", old_rt, TRUE);
    else g_unsetenv("XDG_RUNTIME_DIR");

    g_unlink(m1);
    g_unlink(m2);
    g_unlink(dnfo);
    g_rmdir(folder);
    g_unlink(arch_path);
    g_rmdir(cache_home);
    g_rmdir(runtime_dir);
    g_rmdir(tmp_dir);
    g_free(tmp_dir);
}

static void
test_archive_cache_eviction_pinning_and_removal_cleanup(void)
{
    gchar *tmp_dir = g_dir_make_tmp("kajo-mod-cache-XXXXXX", NULL);
    g_assert_nonnull(tmp_dir);

    g_autofree gchar *cache_home = g_build_filename(tmp_dir, "cache", NULL);
    g_assert_cmpint(g_mkdir_with_parents(cache_home, 0700), ==, 0);
    g_autofree gchar *old_cache = g_strdup(g_getenv("XDG_CACHE_HOME"));
    g_setenv("XDG_CACHE_HOME", cache_home, TRUE);

    kajo_mod_archive_cache_clear_unpinned();
    kajo_mod_archive_cache_set_limits(KAJO_MOD_ARCHIVE_CACHE_DEFAULT_BYTES, 2);

    g_autofree gchar *a1 = create_test_tar_gz(tmp_dir, "a1.tar.gz", "a1/mdat.one", "a1/mdat.two", "a1/smpl.one", "a1/FILE_ID.DIZ", "NFO1", 4);
    g_autofree gchar *a2 = create_test_tar_gz(tmp_dir, "a2.tar.gz", "a2/mdat.one", NULL, NULL, NULL, NULL, 0);
    g_autofree gchar *a3 = create_test_tar_gz(tmp_dir, "a3.tar.gz", "a3/mdat.one", NULL, NULL, NULL, NULL, 0);

    /* Materialize a1 and pin it on an active KajoModEngine */
    g_autoptr(GError) err = NULL;
    KajoModArchiveCacheEntry *pin1 = kajo_mod_archive_cache_acquire(a1, NULL, &err);
    g_assert_no_error(err);
    g_assert_nonnull(pin1);

    g_autofree gchar *dir1 = g_strdup(kajo_mod_archive_cache_entry_get_extract_dir(pin1));
    g_assert_true(g_str_has_prefix(dir1, cache_home));
    g_autofree gchar *member1 = kajo_mod_archive_cache_entry_resolve(pin1, "a1/mdat.one");
    g_autofree gchar *comp1   = kajo_mod_archive_cache_entry_resolve(pin1, "a1/smpl.one");
    g_assert_true(g_file_test(member1, G_FILE_TEST_IS_REGULAR));
    g_assert_true(g_file_test(comp1, G_FILE_TEST_IS_REGULAR));

    KajoModEngine *eng1 = create_mock_audio_engine(10, 60.0);
    kajo_mod_engine_attach_archive_pin(eng1, pin1);

    /* Acquire and release a2 (unpinned) */
    KajoModArchiveCacheEntry *pin2 = kajo_mod_archive_cache_acquire(a2, NULL, &err);
    g_assert_no_error(err);
    g_assert_nonnull(pin2);
    g_autofree gchar *dir2 = g_strdup(kajo_mod_archive_cache_entry_get_extract_dir(pin2));
    kajo_mod_archive_cache_release(pin2);

    gsize bytes = 0;
    guint entries = 0;
    kajo_mod_archive_cache_get_stats(&bytes, &entries);
    g_assert_cmpuint(entries, ==, 2);

    /* Acquire a3 with max_entries=2: must evict unpinned a2, NEVER pinned a1 */
    KajoModArchiveCacheEntry *pin3 = kajo_mod_archive_cache_acquire(a3, NULL, &err);
    g_assert_no_error(err);
    g_assert_nonnull(pin3);
    g_autofree gchar *dir3 = g_strdup(kajo_mod_archive_cache_entry_get_extract_dir(pin3));

    kajo_mod_archive_cache_get_stats(&bytes, &entries);
    g_assert_cmpuint(entries, ==, 2);
    g_assert_true(g_file_test(dir1, G_FILE_TEST_IS_DIR));  /* Pinned a1 preserved */
    g_assert_false(g_file_test(dir2, G_FILE_TEST_IS_DIR)); /* Unpinned a2 evicted */
    g_assert_true(g_file_test(dir3, G_FILE_TEST_IS_DIR));  /* Newly acquired a3 present */
    kajo_mod_archive_cache_release(pin3);

    /* Now test playlist single-item removal while a1 is still pinned by eng1 */
    g_autoptr(KajoModPlaylist) pl = kajo_mod_playlist_new();
    g_assert_cmpint(kajo_mod_playlist_add_path(pl, a1, &err), ==, 2);
    g_assert_cmpint(kajo_mod_playlist_add_path(pl, a3, &err), ==, 1);

    /* Remove a3 (unpinned) -> its cache directory is deleted immediately */
    kajo_mod_playlist_remove_at(pl, 2);
    g_assert_false(g_file_test(dir3, G_FILE_TEST_IS_DIR));

    /* Remove first track of a1 -> 1 track still references a1, dir1 stays */
    kajo_mod_playlist_remove_at(pl, 0);
    g_assert_true(g_file_test(dir1, G_FILE_TEST_IS_DIR));

    /* Remove second (last) track of a1 while eng1 is still playing -> dir1 stays pinned! */
    kajo_mod_playlist_remove_at(pl, 0);
    g_assert_true(g_file_test(dir1, G_FILE_TEST_IS_DIR));

    /* Release playback (kajo_mod_engine_free) -> dir1 is deleted immediately! */
    kajo_mod_engine_free(eng1);
    g_assert_false(g_file_test(dir1, G_FILE_TEST_IS_DIR));

    /* Test stale cache directory sweep (dead PID directory gets removed) */
    g_autofree gchar *stale_dir = g_build_filename(cache_home, "kajo-mod", "archives", "arch-99999999-stale", NULL);
    g_assert_cmpint(g_mkdir_with_parents(stale_dir, 0700), ==, 0);
    g_assert_true(g_file_test(stale_dir, G_FILE_TEST_IS_DIR));
    kajo_mod_archive_cache_sweep_stale();
    g_assert_false(g_file_test(stale_dir, G_FILE_TEST_IS_DIR));

    /* Test global byte budget enforcement: cap to 5000 bytes (each archive ~2.2 KB) */
    kajo_mod_archive_cache_set_limits(5000, 8);
    KajoModArchiveCacheEntry *bp1 = kajo_mod_archive_cache_acquire(a1, NULL, &err);
    g_assert_no_error(err);
    g_assert_nonnull(bp1);
    kajo_mod_archive_cache_release(bp1);

    KajoModArchiveCacheEntry *bp2 = kajo_mod_archive_cache_acquire(a2, NULL, &err);
    g_assert_no_error(err);
    g_assert_nonnull(bp2);
    kajo_mod_archive_cache_release(bp2);

    KajoModArchiveCacheEntry *bp3 = kajo_mod_archive_cache_acquire(a3, NULL, &err);
    g_assert_no_error(err);
    g_assert_nonnull(bp3);
    kajo_mod_archive_cache_release(bp3);

    kajo_mod_archive_cache_get_stats(&bytes, &entries);
    g_assert_cmpuint(bytes, <=, 5000);

    kajo_mod_archive_cache_set_limits(KAJO_MOD_ARCHIVE_CACHE_DEFAULT_BYTES,
                                      KAJO_MOD_ARCHIVE_CACHE_DEFAULT_COUNT);
    kajo_mod_archive_cache_clear_unpinned();

    if (old_cache) g_setenv("XDG_CACHE_HOME", old_cache, TRUE);
    else g_unsetenv("XDG_CACHE_HOME");

    g_unlink(a1);
    g_unlink(a2);
    g_unlink(a3);
    g_autofree gchar *ca = g_build_filename(cache_home, "kajo-mod", "archives", NULL);
    g_autofree gchar *ck = g_build_filename(cache_home, "kajo-mod", NULL);
    g_rmdir(ca);
    g_rmdir(ck);
    g_rmdir(cache_home);
    g_rmdir(tmp_dir);
    g_free(tmp_dir);
}

static gboolean
quit_main_loop_cb(gpointer user_data)
{
    g_main_loop_quit((GMainLoop *)user_data);
    return G_SOURCE_REMOVE;
}

static void
test_uade_probe_idle_and_shutdown_teardown(void)
{
    gchar *tmp_dir = g_dir_make_tmp("kajo-mod-uade-tmo-XXXXXX", NULL);
    g_assert_nonnull(tmp_dir);

    g_autoptr(GBytes) mod_bytes = build_synthetic_amiga_mod();
    gsize mod_len = 0;
    const guint8 *mod_data = g_bytes_get_data(mod_bytes, &mod_len);
    g_autofree gchar *mod_path = g_build_filename(tmp_dir, "mod.uade_probe_test", NULL);
    g_assert_true(g_file_set_contents(mod_path, (const gchar *)mod_data, (gssize)mod_len, NULL));

    /* Start clean */
    kajo_mod_uade_probe_shutdown();
    g_assert_false(kajo_mod_uade_probe_is_alive());

    /* Use a short idle timeout for testing */
    kajo_mod_uade_probe_set_idle_timeout_ms(60);
    g_assert_true(kajo_mod_uade_probe_file(mod_path, NULL));
    g_assert_true(kajo_mod_uade_probe_is_alive());

    /* Run main loop past the idle timeout and verify automatic reaping */
    GMainLoop *loop = g_main_loop_new(NULL, FALSE);
    g_timeout_add(200, quit_main_loop_cb, loop);
    g_main_loop_run(loop);
    g_main_loop_unref(loop);

    g_assert_false(kajo_mod_uade_probe_is_alive());

    /* Probe again and verify explicit shutdown tears down immediately */
    kajo_mod_uade_probe_set_idle_timeout_ms(10000);
    g_assert_true(kajo_mod_uade_probe_file(mod_path, NULL));
    g_assert_true(kajo_mod_uade_probe_is_alive());
    kajo_mod_uade_probe_shutdown();
    g_assert_false(kajo_mod_uade_probe_is_alive());

    g_unlink(mod_path);
    g_rmdir(tmp_dir);
    g_free(tmp_dir);
}

/* ---- Concurrency & single-owner worker regression tests ---- */

typedef struct {
    GMutex           lock;
    GCond            cond;
    gboolean         block_next_render;
    gboolean         in_render;
    gboolean         release_render;
    int              render_calls;
    int              seek_calls;
    double           last_seek_target;
    int              dsp_calls;
    KajoModDspConfig last_dsp;
    int              subsong_calls;
    int              last_subsong;
    double           duration_sec;
} GatedMockState;

static void
gated_mock_state_free(GatedMockState *st)
{
    if (!st) return;
    g_mutex_clear(&st->lock);
    g_cond_clear(&st->cond);
    g_free(st);
}

typedef struct {
    GatedMockState *st; /* borrowed by engine, owned by test */
} GatedMockPriv;

static void
gated_mock_close(KajoModEngine *eng)
{
    g_clear_pointer(&eng->priv, g_free);
}

static int
gated_mock_render(KajoModEngine *eng,
                  int16_t       *stereo_frames,
                  int            max_frames,
                  gboolean      *out_song_ended)
{
    GatedMockPriv *p = (GatedMockPriv *)eng->priv;
    GatedMockState *st = p->st;

    g_mutex_lock(&st->lock);
    st->render_calls++;
    if (st->block_next_render) {
        st->block_next_render = FALSE;
        st->in_render = TRUE;
        g_cond_broadcast(&st->cond);
        while (!st->release_render) {
            g_cond_wait(&st->cond, &st->lock);
        }
        st->in_render = FALSE;
    }
    g_mutex_unlock(&st->lock);

    memset(stereo_frames, 0, (size_t)max_frames * 2 * sizeof(int16_t));
    if (out_song_ended) *out_song_ended = FALSE;
    return max_frames;
}

static gboolean
gated_mock_seek(KajoModEngine *eng, double target_sec)
{
    GatedMockPriv *p = (GatedMockPriv *)eng->priv;
    GatedMockState *st = p->st;
    g_mutex_lock(&st->lock);
    st->seek_calls++;
    st->last_seek_target = target_sec;
    g_cond_broadcast(&st->cond);
    g_mutex_unlock(&st->lock);
    eng->pos_sec = CLAMP(target_sec, 0.0, st->duration_sec);
    return TRUE;
}

static gboolean
gated_mock_set_subsong(KajoModEngine *eng, int subsong_1based, KajoModMetadata *meta)
{
    GatedMockPriv *p = (GatedMockPriv *)eng->priv;
    GatedMockState *st = p->st;
    g_mutex_lock(&st->lock);
    st->subsong_calls++;
    st->last_subsong = subsong_1based;
    g_cond_broadcast(&st->cond);
    g_mutex_unlock(&st->lock);

    if (meta) {
        meta->subsong_cur  = subsong_1based;
        meta->subsong_max  = 8;
        meta->duration_sec = st->duration_sec;
        g_free(meta->title);
        meta->title = g_strdup_printf("GATED SUB %d", subsong_1based);
    }
    return TRUE;
}

static void
gated_mock_apply_dsp(KajoModEngine *eng, const KajoModDspConfig *dsp)
{
    GatedMockPriv *p = (GatedMockPriv *)eng->priv;
    GatedMockState *st = p->st;
    g_mutex_lock(&st->lock);
    st->dsp_calls++;
    st->last_dsp = *dsp;
    g_cond_broadcast(&st->cond);
    g_mutex_unlock(&st->lock);
}

static void
gated_mock_poll_telemetry(KajoModEngine *eng, KajoModTelemetry *out_tel)
{
    GatedMockPriv *p = (GatedMockPriv *)eng->priv;
    out_tel->pos_sec      = eng->pos_sec;
    out_tel->duration_sec = p->st->duration_sec;
    g_strlcpy(out_tel->cnt_clock, "GATED", sizeof(out_tel->cnt_clock));
}

static const KajoModEngineVTable k_gated_mock_vt = {
    .kind           = KAJO_MOD_ENGINE_XMP,
    .name           = "gated-mock",
    .open           = NULL,
    .close          = gated_mock_close,
    .render         = gated_mock_render,
    .seek           = gated_mock_seek,
    .set_subsong    = gated_mock_set_subsong,
    .apply_dsp      = gated_mock_apply_dsp,
    .poll_telemetry = gated_mock_poll_telemetry,
};

static KajoModEngine *
create_gated_mock_engine(GatedMockState *st)
{
    KajoModEngine *eng = g_new0(KajoModEngine, 1);
    eng->vt = &k_gated_mock_vt;
    kajo_mod_metadata_init(&eng->meta);
    kajo_mod_dsp_config_init(&eng->dsp);
    eng->meta.engine       = KAJO_MOD_ENGINE_XMP;
    eng->meta.duration_sec = st->duration_sec;
    eng->meta.subsong_max  = 8;

    GatedMockPriv *p = g_new0(GatedMockPriv, 1);
    p->st = st;
    eng->priv = p;
    return eng;
}

static gboolean
wait_for_gated_render_entry(GatedMockState *st, gint64 timeout_us)
{
    gint64 deadline = g_get_monotonic_time() + timeout_us;
    g_mutex_lock(&st->lock);
    while (!st->in_render) {
        if (!g_cond_wait_until(&st->cond, &st->lock, deadline)) {
            g_mutex_unlock(&st->lock);
            return FALSE;
        }
    }
    g_mutex_unlock(&st->lock);
    return TRUE;
}

static void
release_gated_render(GatedMockState *st)
{
    g_mutex_lock(&st->lock);
    st->release_render = TRUE;
    g_cond_broadcast(&st->cond);
    g_mutex_unlock(&st->lock);
}

static void
test_audio_nonblocking_snapshot_during_slow_render(void)
{
    GatedMockState *st = g_new0(GatedMockState, 1);
    g_mutex_init(&st->lock);
    g_cond_init(&st->cond);
    st->block_next_render = TRUE;
    st->duration_sec      = 120.0;

    KajoModAudio *audio = kajo_mod_audio_new();
    g_assert_nonnull(audio);
    kajo_mod_audio_set_engine(audio, create_gated_mock_engine(st), TRUE);

    /* Wait until the worker is blocked inside render() */
    g_assert_true(wait_for_gated_render_entry(st, 3 * G_USEC_PER_SEC));

    /* Snapshot and control enqueues must return immediately while render() is blocked */
    gint64 t0 = g_get_monotonic_time();
    KajoModAudioSnapshot snap;
    memset(&snap, 0, sizeof(snap));
    g_assert_true(kajo_mod_audio_get_snapshot(audio, &snap));
    kajo_mod_audio_seek(audio, 25.0);
    KajoModDspConfig dsp;
    kajo_mod_dsp_config_init(&dsp);
    dsp.stereo_sep_pct = 55.0;
    kajo_mod_audio_apply_dsp(audio, &dsp);
    kajo_mod_audio_set_volume(audio, 0.5);
    kajo_mod_audio_set_vis_mapped(audio, FALSE);
    gint64 elapsed_us = g_get_monotonic_time() - t0;

    /* Must complete well under 100ms (typically <1ms) even while render is blocked */
    g_assert_cmpint(elapsed_us, <, 100000);

    release_gated_render(st);
    kajo_mod_audio_free(audio);
    gated_mock_state_free(st);
}

static void
test_audio_seek_and_dsp_coalescing(void)
{
    GatedMockState *st = g_new0(GatedMockState, 1);
    g_mutex_init(&st->lock);
    g_cond_init(&st->cond);
    st->block_next_render = TRUE;
    st->duration_sec      = 180.0;

    KajoModAudio *audio = kajo_mod_audio_new();
    g_assert_nonnull(audio);
    kajo_mod_audio_set_engine(audio, create_gated_mock_engine(st), TRUE);

    g_assert_true(wait_for_gated_render_entry(st, 3 * G_USEC_PER_SEC));

    /* Enqueue 40 rapid seeks and 40 rapid DSP updates while worker is busy in render() */
    KajoModDspConfig dsp;
    kajo_mod_dsp_config_init(&dsp);
    for (int i = 1; i <= 40; i++) {
        kajo_mod_audio_seek(audio, (double)i * 1.5);
        dsp.stereo_sep_pct = (double)i;
        dsp.tempo_pct      = 80.0 + (double)i;
        kajo_mod_audio_apply_dsp(audio, &dsp);
    }
    kajo_mod_audio_seek(audio, 77.5);
    dsp.stereo_sep_pct = 33.0;
    dsp.tempo_pct      = 125.0;
    kajo_mod_audio_apply_dsp(audio, &dsp);

    /* Release render and wait for coalesced commands to execute */
    release_gated_render(st);

    gint64 deadline = g_get_monotonic_time() + 3 * G_USEC_PER_SEC;
    g_mutex_lock(&st->lock);
    while (st->seek_calls < 1 || st->dsp_calls < 1) {
        if (!g_cond_wait_until(&st->cond, &st->lock, deadline)) break;
    }
    int              seek_calls  = st->seek_calls;
    double           last_target = st->last_seek_target;
    int              dsp_calls   = st->dsp_calls;
    KajoModDspConfig last_dsp    = st->last_dsp;
    g_mutex_unlock(&st->lock);

    g_assert_cmpint(seek_calls, ==, 1);
    g_assert_cmpfloat_with_epsilon(last_target, 77.5, 0.01);
    g_assert_cmpint(dsp_calls, ==, 1);
    g_assert_cmpfloat_with_epsilon(last_dsp.stereo_sep_pct, 33.0, 0.01);
    g_assert_cmpfloat_with_epsilon(last_dsp.tempo_pct, 125.0, 0.01);

    kajo_mod_audio_free(audio);
    gated_mock_state_free(st);
}

typedef struct {
    GMainLoop *loop;
    guint64    expected_gen;
    int        callbacks_fired;
    int        destroy_count;
    int        got_subsong;
    gchar     *got_title;
    gboolean   got_ok;
} AsyncGenTestCtx;

static void
on_async_gen_destroy(gpointer user_data)
{
    AsyncGenTestCtx *ctx = (AsyncGenTestCtx *)user_data;
    g_atomic_int_inc(&ctx->destroy_count);
}

static void
on_test_subsong_done(guint64                generation,
                     gboolean               ok,
                     const KajoModMetadata *meta,
                     gpointer               user_data)
{
    AsyncGenTestCtx *ctx = (AsyncGenTestCtx *)user_data;
    ctx->callbacks_fired++;
    g_assert_cmpuint(generation, ==, ctx->expected_gen);
    ctx->got_ok      = ok;
    ctx->got_subsong = meta ? meta->subsong_cur : -1;
    g_free(ctx->got_title);
    ctx->got_title   = meta ? g_strdup(meta->title) : NULL;
    g_main_loop_quit(ctx->loop);
}

static void
on_test_open_done(guint64                generation,
                  const KajoModMetadata *meta,
                  const GError          *error,
                  gpointer               user_data)
{
    AsyncGenTestCtx *ctx = (AsyncGenTestCtx *)user_data;
    ctx->callbacks_fired++;
    g_assert_cmpuint(generation, ==, ctx->expected_gen);
    g_assert_no_error(error);
    g_assert_nonnull(meta);
    ctx->got_ok = TRUE;
    g_free(ctx->got_title);
    ctx->got_title = g_strdup(meta->file_path);
    g_main_loop_quit(ctx->loop);
}

static gboolean
on_async_gen_timeout(gpointer user_data)
{
    GMainLoop *loop = (GMainLoop *)user_data;
    g_main_loop_quit(loop);
    return G_SOURCE_REMOVE;
}

static void
test_audio_async_open_and_subsong_generation_filtering(void)
{
    /* Part A: Rapid subsong switches while worker is blocked in render */
    GatedMockState *st = g_new0(GatedMockState, 1);
    g_mutex_init(&st->lock);
    g_cond_init(&st->cond);
    st->block_next_render = TRUE;
    st->duration_sec      = 120.0;

    KajoModAudio *audio = kajo_mod_audio_new();
    g_assert_nonnull(audio);
    kajo_mod_audio_set_engine(audio, create_gated_mock_engine(st), TRUE);
    g_assert_true(wait_for_gated_render_entry(st, 3 * G_USEC_PER_SEC));

    GMainLoop *loop = g_main_loop_new(NULL, FALSE);
    AsyncGenTestCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.loop = loop;

    guint64 g1 = kajo_mod_audio_set_subsong_async(audio, 2, on_test_subsong_done, &ctx, on_async_gen_destroy);
    guint64 g2 = kajo_mod_audio_set_subsong_async(audio, 3, on_test_subsong_done, &ctx, on_async_gen_destroy);
    guint64 g3 = kajo_mod_audio_set_subsong_async(audio, 4, on_test_subsong_done, &ctx, on_async_gen_destroy);
    g_assert_cmpuint(g1, <, g2);
    g_assert_cmpuint(g2, <, g3);
    ctx.expected_gen = g3;

    release_gated_render(st);

    guint tid = g_timeout_add(3000, on_async_gen_timeout, loop);
    g_main_loop_run(loop);
    g_source_remove(tid);

    g_assert_cmpint(ctx.callbacks_fired, ==, 1);
    g_assert_true(ctx.got_ok);
    g_assert_cmpint(ctx.got_subsong, ==, 4);
    g_assert_cmpstr(ctx.got_title, ==, "GATED SUB 4");
    g_assert_cmpint(g_atomic_int_get(&ctx.destroy_count), ==, 3);
    g_assert_cmpint(st->subsong_calls, ==, 1);
    g_clear_pointer(&ctx.got_title, g_free);

    /* Part B: Rapid async opens discard superseded track 1 and complete track 2 */
    gchar *tmp_dir = g_dir_make_tmp("kajo-mod-async-open-XXXXXX", NULL);
    g_assert_nonnull(tmp_dir);

    g_autoptr(GBytes) nsf_bytes = build_synthetic_nes_nsf();
    gsize nsf_len = 0;
    const guint8 *nsf_data = g_bytes_get_data(nsf_bytes, &nsf_len);
    g_autofree gchar *track1 = g_build_filename(tmp_dir, "track1.nsf", NULL);
    g_autofree gchar *track2 = g_build_filename(tmp_dir, "track2.nsf", NULL);
    g_assert_true(g_file_set_contents(track1, (const gchar *)nsf_data, (gssize)nsf_len, NULL));
    g_assert_true(g_file_set_contents(track2, (const gchar *)nsf_data, (gssize)nsf_len, NULL));

    KajoModDspConfig dsp;
    kajo_mod_dsp_config_init(&dsp);

    ctx.callbacks_fired = 0;
    ctx.destroy_count   = 0;
    ctx.got_ok          = FALSE;

    guint64 og1 = kajo_mod_audio_open_async(audio, track1, 1, &dsp, NULL, NULL, TRUE,
                                            on_test_open_done, &ctx, on_async_gen_destroy);
    guint64 og2 = kajo_mod_audio_open_async(audio, track2, 1, &dsp, NULL, NULL, TRUE,
                                            on_test_open_done, &ctx, on_async_gen_destroy);
    g_assert_cmpuint(og1, <, og2);
    ctx.expected_gen = og2;

    tid = g_timeout_add(3000, on_async_gen_timeout, loop);
    g_main_loop_run(loop);
    g_source_remove(tid);

    g_assert_cmpint(ctx.callbacks_fired, ==, 1);
    g_assert_true(ctx.got_ok);
    g_assert_cmpstr(ctx.got_title, ==, track2);
    g_assert_cmpint(g_atomic_int_get(&ctx.destroy_count), ==, 2);

    g_clear_pointer(&ctx.got_title, g_free);
    kajo_mod_audio_free(audio);
    g_main_loop_unref(loop);
    gated_mock_state_free(st);

    g_unlink(track1);
    g_unlink(track2);
    g_rmdir(tmp_dir);
    g_free(tmp_dir);
}

static void
test_audio_shutdown_under_load(void)
{
    KajoModAudio *audio = kajo_mod_audio_new();
    g_assert_nonnull(audio);

    AsyncGenTestCtx ctx;
    memset(&ctx, 0, sizeof(ctx));

    kajo_mod_audio_set_engine(audio, create_mock_audio_engine(2, 60.0), TRUE);

    KajoModDspConfig dsp;
    kajo_mod_dsp_config_init(&dsp);
    for (int i = 0; i < 20; i++) {
        kajo_mod_audio_seek(audio, (double)i);
        dsp.stereo_sep_pct = (double)(i * 4);
        kajo_mod_audio_apply_dsp(audio, &dsp);
    }
    kajo_mod_audio_set_subsong_async(audio, 2, on_test_subsong_done, &ctx, on_async_gen_destroy);
    kajo_mod_audio_open_async(audio, "/nonexistent/load_test.mod", 1, &dsp,
                              "README.NFO", "test", TRUE,
                              on_test_open_done, &ctx, on_async_gen_destroy);

    /* Free immediately without running GMainLoop: must drain queue, remove idle
     * sources, join worker thread, and invoke all destroy notifies cleanly. */
    kajo_mod_audio_free(audio);
    g_assert_cmpint(g_atomic_int_get(&ctx.destroy_count), ==, 2);
}
static void
test_library_lazy_dir_and_archive(void)
{
    gchar *tmp_dir = g_dir_make_tmp("kajo-mod-libmodel-XXXXXX", NULL);
    g_assert_nonnull(tmp_dir);

    g_autofree gchar *sub_dir = g_build_filename(tmp_dir, "SubFolder", NULL);
    g_assert_cmpint(g_mkdir_with_parents(sub_dir, 0755), ==, 0);

    /* Nested file inside SubFolder must NOT appear in non-recursive root scan */
    g_autofree gchar *nested_mod = g_build_filename(sub_dir, "mod.nested_ignored", NULL);
    g_assert_true(g_file_set_contents(nested_mod, "M.K.", 4, NULL));

    g_autofree gchar *nfo_file = g_build_filename(tmp_dir, "PACK.NFO", NULL);
    g_autofree gchar *comp_file = g_build_filename(tmp_dir, "smpl.turrican2", NULL);
    g_autofree gchar *unknown_file = g_build_filename(tmp_dir, "notes.bin", NULL);
    g_autofree gchar *mod_file = g_build_filename(tmp_dir, "mod.doskpop", NULL);
    g_autofree gchar *sid_file = g_build_filename(tmp_dir, "Monty.sid", NULL);
    g_autofree gchar *cus_file = g_build_filename(tmp_dir, "turrican.cus", NULL);
    g_autofree gchar *cust_file = g_build_filename(tmp_dir, "beast.cust", NULL);
    g_autofree gchar *custom_file = g_build_filename(tmp_dir, "wings.custom", NULL);
    g_assert_true(g_file_set_contents(nfo_file, "info", 4, NULL));
    g_assert_true(g_file_set_contents(comp_file, "pcm", 3, NULL));
    g_assert_true(g_file_set_contents(unknown_file, "raw", 3, NULL));
    g_assert_true(g_file_set_contents(mod_file, "mod", 3, NULL));
    g_assert_true(g_file_set_contents(sid_file, "PSID", 4, NULL));
    g_assert_true(g_file_set_contents(cus_file, "CUS", 3, NULL));
    g_assert_true(g_file_set_contents(cust_file, "CUST", 4, NULL));
    g_assert_true(g_file_set_contents(custom_file, "CUSTOM", 6, NULL));

    g_assert_cmpint(kajo_mod_probe_filename("turrican.cus", NULL), ==, KAJO_MOD_ENGINE_UADE);
    g_assert_cmpint(kajo_mod_probe_filename("turrican.cust", NULL), ==, KAJO_MOD_ENGINE_UADE);
    g_assert_cmpint(kajo_mod_probe_filename("turrican.custom", NULL), ==, KAJO_MOD_ENGINE_UADE);
    g_assert_cmpint(kajo_mod_probe_filename("custom.turrican", NULL), ==, KAJO_MOD_ENGINE_UADE);
    g_assert_cmpint(kajo_mod_probe_filename("SONG.CUS", NULL), ==, KAJO_MOD_ENGINE_UADE);
    g_assert_cmpint(kajo_mod_probe_filename("Monty_on_the_Run.sid", NULL), ==, KAJO_MOD_ENGINE_SIDPLAYFP);
    g_assert_cmpint(kajo_mod_probe_filename("sid.amiga_tune", NULL), ==, KAJO_MOD_ENGINE_UADE);
    g_assert_cmpint(kajo_mod_probe_filename("song.mus", NULL), ==, KAJO_MOD_ENGINE_SIDPLAYFP);
    if (g_file_test("/usr/share/uade/eagleplayer.conf", G_FILE_TEST_EXISTS)) {
        g_assert_cmpint(kajo_mod_probe_filename("deltamusic.dm2", NULL), ==, KAJO_MOD_ENGINE_UADE);
        g_assert_cmpint(kajo_mod_probe_filename("future.fp", NULL), ==, KAJO_MOD_ENGINE_UADE);
    }

    const char diz[] = "Archive NFO Notes";
    g_autofree gchar *arch_path = create_test_tar_gz(
        tmp_dir, "pack.tar.gz",
        "dir/mdat.track1", "dir/mdat.track2",
        "dir/smpl.track1", "dir/README.NFO", diz, strlen(diz));

    g_autoptr(GError) err = NULL;
    g_autoptr(GPtrArray) entries = kajo_mod_library_list_dir(tmp_dir, NULL, &err);
    g_assert_no_error(err);
    g_assert_nonnull(entries);
    /* Expect: SubFolder (DIR), pack.tar.gz (ARCHIVE), then 5 files sorted case-insensitively */
    g_assert_cmpuint(entries->len, ==, 7);

    KajoModLibEntry *e0 = g_ptr_array_index(entries, 0);
    KajoModLibEntry *e1 = g_ptr_array_index(entries, 1);
    g_assert_cmpint(e0->kind, ==, KAJO_MOD_LIB_DIR);
    g_assert_cmpstr(e0->name, ==, "SubFolder");
    g_assert_cmpint(e1->kind, ==, KAJO_MOD_LIB_ARCHIVE);
    g_assert_cmpstr(e1->name, ==, "pack.tar.gz");
    g_assert_cmpint(((KajoModLibEntry *)g_ptr_array_index(entries, 2))->kind, ==, KAJO_MOD_LIB_FILE);

    /* Container-only listing for Explorer left tree: strictly DIR + ARCHIVE */
    g_autoptr(GPtrArray) containers = kajo_mod_library_list_containers(tmp_dir, NULL, &err);
    g_assert_no_error(err);
    g_assert_nonnull(containers);
    g_assert_cmpuint(containers->len, ==, 2);
    g_assert_cmpint(((KajoModLibEntry *)g_ptr_array_index(containers, 0))->kind, ==, KAJO_MOD_LIB_DIR);
    g_assert_cmpstr(((KajoModLibEntry *)g_ptr_array_index(containers, 0))->name, ==, "SubFolder");
    g_assert_cmpint(((KajoModLibEntry *)g_ptr_array_index(containers, 1))->kind, ==, KAJO_MOD_LIB_ARCHIVE);
    g_assert_cmpstr(((KajoModLibEntry *)g_ptr_array_index(containers, 1))->name, ==, "pack.tar.gz");

    /* Header-only archive member listing */
    g_autoptr(GPtrArray) members = kajo_mod_library_list_archive(arch_path, NULL, &err);
    g_assert_no_error(err);
    g_assert_nonnull(members);
    g_assert_cmpuint(members->len, ==, 2);

    KajoModLibEntry *m0 = g_ptr_array_index(members, 0);
    KajoModLibEntry *m1 = g_ptr_array_index(members, 1);
    g_assert_cmpint(m0->kind, ==, KAJO_MOD_LIB_ARCHIVE_MEMBER);
    g_assert_cmpint(m1->kind, ==, KAJO_MOD_LIB_ARCHIVE_MEMBER);
    g_assert_cmpstr(m0->path, ==, arch_path);
    g_assert_nonnull(m0->nfo);
    g_assert_true(m0->nfo == m1->nfo);
    g_assert_cmpstr(m0->nfo->text, ==, diz);

    g_unlink(nested_mod);
    g_rmdir(sub_dir);
    g_unlink(nfo_file);
    g_unlink(comp_file);
    g_unlink(unknown_file);
    g_unlink(mod_file);
    g_unlink(sid_file);
    g_unlink(cus_file);
    g_unlink(cust_file);
    g_unlink(custom_file);
    g_unlink(arch_path);
    g_rmdir(tmp_dir);
    g_free(tmp_dir);
}

static void
test_playlist_shuffle_and_find(void)
{
    g_autoptr(KajoModPlaylist) pl = kajo_mod_playlist_new();
    g_autoptr(KajoModNfo) nfo = kajo_mod_nfo_new("INFO.NFO", "Shared text");

    kajo_mod_playlist_append_item(pl,
        kajo_mod_playlist_item_new_file("/music/a.mod", KAJO_MOD_ENGINE_UADE, NULL));
    kajo_mod_playlist_append_item(pl,
        kajo_mod_playlist_item_new_file("/music/b.sid", KAJO_MOD_ENGINE_SIDPLAYFP, NULL));
    kajo_mod_playlist_append_item(pl,
        kajo_mod_playlist_item_new_archive_member("/music/pack.lha", "mdat.t1", KAJO_MOD_ENGINE_UADE, nfo));
    kajo_mod_playlist_append_item(pl,
        kajo_mod_playlist_item_new_file("/music/c.xm", KAJO_MOD_ENGINE_OPENMPT, NULL));

    g_assert_cmpint(kajo_mod_playlist_find_file(pl, "/music/b.sid"), ==, 1);
    g_assert_cmpint(kajo_mod_playlist_find_file(pl, "/music/missing.mod"), ==, -1);
    g_assert_cmpint(kajo_mod_playlist_find_archive_member(pl, "/music/pack.lha", "mdat.t1"), ==, 2);

    const KajoModPlaylistItem *active_item = g_ptr_array_index(pl->items, 2);
    int active_idx = 2;
    kajo_mod_playlist_shuffle(pl, &active_idx);
    g_assert_cmpint(active_idx, >=, 0);
    g_assert_cmpint(active_idx, <, (int)pl->items->len);
    g_assert_true(g_ptr_array_index(pl->items, (guint)active_idx) == active_item);
}

int
main(int argc, char *argv[])
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/mod/router/priority-and-disambiguation", test_priority_routing_and_disambiguation);
    g_test_add_func("/mod/router/protracker-sample-parser", test_protracker_sample_parser);
    g_test_add_func("/mod/router/uade-and-sid-live-synthesis", test_uade_and_sid_live_synthesis);
    g_test_add_func("/mod/archive/companion-and-nfo-extraction", test_archive_companion_and_nfo_extraction);
    g_test_add_func("/mod/archive/lazy-indexing-and-nfo-sharing", test_lazy_indexing_nfo_sharing_and_no_upfront_extract);
    g_test_add_func("/mod/archive/cache-eviction-pinning-and-removal", test_archive_cache_eviction_pinning_and_removal_cleanup);
    g_test_add_func("/mod/uade/probe-idle-and-shutdown-teardown", test_uade_probe_idle_and_shutdown_teardown);
    g_test_add_func("/mod/router/all-five-backends-render-and-telemetry", test_all_five_backends_render_and_telemetry);
    g_test_add_func("/mod/audio/song-ended-callback-without-polling", test_audio_song_ended_callback_without_polling);
    g_test_add_func("/mod/audio/pause-seek-stop-snapshots", test_audio_pause_seek_stop_snapshots);
    g_test_add_func("/mod/audio/nonblocking-snapshot-during-slow-render", test_audio_nonblocking_snapshot_during_slow_render);
    g_test_add_func("/mod/audio/seek-and-dsp-coalescing", test_audio_seek_and_dsp_coalescing);
    g_test_add_func("/mod/audio/async-open-and-subsong-generation-filtering", test_audio_async_open_and_subsong_generation_filtering);
    g_test_add_func("/mod/audio/shutdown-under-load", test_audio_shutdown_under_load);
    g_test_add_func("/mod/library/lazy-dir-and-archive-listing", test_library_lazy_dir_and_archive);
    g_test_add_func("/mod/playlist/shuffle-and-find", test_playlist_shuffle_and_find);
    return g_test_run();
}
