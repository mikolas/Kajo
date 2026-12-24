#include <glib.h>

#include "../src/common/kajo_match.h"

static void
test_empty_and_trim(void)
{
    KajoMatchResult r = kajo_match_text(NULL, "Wizball.sid", KAJO_MATCH_SUBSTRING);
    g_assert_true(r.matched);
    g_assert_cmpint(r.score, ==, 1);

    r = kajo_match_text("   \t  ", "Wizball.sid", KAJO_MATCH_SUBSTRING);
    g_assert_true(r.matched);
    g_assert_cmpint(r.score, ==, 1);

    r = kajo_match_text("  report  ", "annual_report_2026.pdf", KAJO_MATCH_SUBSTRING);
    g_assert_true(r.matched);
    g_assert_cmpint(r.score, >=, 500);
}

static void
test_utf8_folding_and_invalid(void)
{
    KajoMatchResult r = kajo_match_text("HÜLSBECK", "Chris Hülsbeck - Turrican II", KAJO_MATCH_SUBSTRING);
    g_assert_true(r.matched);

    r = kajo_match_text("äöå", "ÄÖÅ_Track.mod", KAJO_MATCH_SUBSTRING);
    g_assert_true(r.matched);

    r = kajo_match_text("bad_", "bad_\xff\xfe.dat", KAJO_MATCH_SUBSTRING);
    g_assert_true(r.matched);

    r = kajo_match_text("nonexistent", "bad_\xff\xfe.dat", KAJO_MATCH_SUBSTRING);
    g_assert_false(r.matched);
}

static void
test_multi_token_and_fields(void)
{
    const char *fields[2] = { "Wizball", "Martin Galway • 1987 Ocean Software" };
    KajoMatchResult r = kajo_match_fields("ocean 1987", fields, 2, KAJO_MATCH_SUBSTRING);
    g_assert_true(r.matched);
    g_assert_cmpint(r.score, >=, 300);
    g_assert_cmpint(r.score, <, 500);

    r = kajo_match_fields("wizball ocean", fields, 2, KAJO_MATCH_SUBSTRING);
    g_assert_true(r.matched);

    r = kajo_match_fields("ocean konami", fields, 2, KAJO_MATCH_SUBSTRING);
    g_assert_false(r.matched);
}

static void
test_globs(void)
{
    KajoMatchResult r = kajo_match_text("*.sid", "Ocean_Loader_1.SID", KAJO_MATCH_SUBSTRING);
    g_assert_true(r.matched);

    r = kajo_match_text("track_?.mod", "TRACK_4.mod", KAJO_MATCH_SUBSTRING);
    g_assert_true(r.matched);

    /* Non-matching glob must not silently succeed via fuzzy fallback */
    r = kajo_match_text("*.mod", "Wizball.sid", KAJO_MATCH_FUZZY);
    g_assert_false(r.matched);
}

static void
test_ranking_and_fuzzy(void)
{
    KajoMatchResult s_exact = kajo_match_text("kajo-viewer", "kajo-viewer", KAJO_MATCH_FUZZY);
    KajoMatchResult s_prefix = kajo_match_text("kajo", "kajo-viewer", KAJO_MATCH_FUZZY);
    KajoMatchResult s_word_sub = kajo_match_text("viewer", "kajo-viewer", KAJO_MATCH_FUZZY);
    KajoMatchResult s_mid_sub = kajo_match_text("iewe", "kajo-viewer", KAJO_MATCH_FUZZY);
    KajoMatchResult s_multi = kajo_match_text("viewer kajo", "kajo-viewer", KAJO_MATCH_FUZZY);
    KajoMatchResult s_fuzzy = kajo_match_text("kvw", "kajo-viewer", KAJO_MATCH_FUZZY);
    KajoMatchResult s_strict_no = kajo_match_text("kvw", "kajo-viewer", KAJO_MATCH_SUBSTRING);

    g_assert_true(s_exact.matched && s_prefix.matched && s_word_sub.matched);
    g_assert_true(s_mid_sub.matched && s_multi.matched && s_fuzzy.matched);
    g_assert_false(s_strict_no.matched);

    g_assert_cmpint(s_exact.score, >, s_prefix.score);
    g_assert_cmpint(s_prefix.score, >, s_word_sub.score);
    g_assert_cmpint(s_word_sub.score, >, s_mid_sub.score);
    g_assert_cmpint(s_mid_sub.score, >, s_multi.score);
    g_assert_cmpint(s_multi.score, >, s_fuzzy.score);

    /* Matches existing ide_fuzzy_score expectation */
    KajoMatchResult s_ide_win = kajo_match_text("ide_win", "src/ide/ide_window.c", KAJO_MATCH_FUZZY);
    KajoMatchResult s_ide_sparse = kajo_match_text("ide_win", "src/index_de_winter.c", KAJO_MATCH_FUZZY);
    g_assert_true(s_ide_win.matched && s_ide_sparse.matched);
    g_assert_cmpint(s_ide_win.score, >, s_ide_sparse.score);
}

int
main(int argc, char *argv[])
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/kajo-match/empty-and-trim", test_empty_and_trim);
    g_test_add_func("/kajo-match/utf8-folding-and-invalid", test_utf8_folding_and_invalid);
    g_test_add_func("/kajo-match/multi-token-and-fields", test_multi_token_and_fields);
    g_test_add_func("/kajo-match/globs", test_globs);
    g_test_add_func("/kajo-match/ranking-and-fuzzy", test_ranking_and_fuzzy);
    return g_test_run();
}
