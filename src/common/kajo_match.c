#include "kajo_match.h"

#include <string.h>

static char *
fold_clean(const char *str, gboolean strip_ws)
{
    if (!str || *str == '\0')
        return g_strdup("");

    g_autofree char *repaired = NULL;
    const char *src = str;
    if (!g_utf8_validate(str, -1, NULL)) {
        repaired = g_utf8_make_valid(str, -1);
        src = repaired;
    }

    char *work = NULL;
    const char *target = src;
    if (strip_ws) {
        work = g_strdup(src);
        g_strstrip(work);
        target = work;
    }

    char *folded = (*target != '\0') ? g_utf8_casefold(target, -1) : g_strdup("");
    g_free(work);
    return folded ? folded : g_strdup("");
}

char *
kajo_match_fold(const char *str)
{
    return fold_clean(str, TRUE);
}

static gboolean
is_word_sep(char ch)
{
    return ch == '/' || ch == '_' || ch == '-' || ch == '.' ||
           ch == ' ' || ch == '\t' || ch == ':' || ch == '(' || ch == '[';
}

static gboolean
is_at_word_boundary(const char *field, const char *pos)
{
    if (!field || !pos || pos <= field)
        return TRUE;
    return is_word_sep(pos[-1]);
}

static int
score_substring_in_field(const char *q, const char *field)
{
    if (!q || !*q || !field || !*field)
        return 0;

    if (strcmp(field, q) == 0)
        return 2000;

    if (g_str_has_prefix(field, q)) {
        gsize flen = strlen(field);
        gsize qlen = strlen(q);
        int diff = (flen > qlen) ? (int)MIN(flen - qlen, (gsize)100) : 0;
        return 1200 + (100 - diff);
    }

    int best = 0;
    const char *scan = field;
    while ((scan = strstr(scan, q)) != NULL) {
        int off_pen = (int)MIN((gsize)(scan - field), (gsize)200);
        int s = is_at_word_boundary(field, scan) ? (800 - off_pen) : (550 - off_pen);
        if (s > best)
            best = s;
        if (is_at_word_boundary(field, scan))
            break;
        scan++;
    }
    return best;
}

static int
score_subsequence_in_field(const char *q, const char *field)
{
    if (!q || !*q || !field || !*field)
        return 0;

    /* Compact query by removing whitespace, validating UTF-8 codepoint sequence. */
    g_autoptr(GArray) q_chars = g_array_new(FALSE, FALSE, sizeof(gunichar));
    for (const char *p = q; *p != '\0'; p = g_utf8_next_char(p)) {
        gunichar ch = g_utf8_get_char(p);
        if (g_unichar_isspace(ch))
            continue;
        g_array_append_val(q_chars, ch);
    }
    if (q_chars->len == 0)
        return 1;

    guint qi = 0;
    int score = 100;
    const char *prev_ptr = NULL;

    for (const char *fp = field; *fp != '\0' && qi < q_chars->len; fp = g_utf8_next_char(fp)) {
        gunichar fc = g_utf8_get_char(fp);
        gunichar qc = g_array_index(q_chars, gunichar, qi);
        if (fc == qc) {
            score += 12;
            if (prev_ptr && g_utf8_next_char(prev_ptr) == fp)
                score += 12;
            if (fp == field || is_word_sep(fp[-1]))
                score += 10;
            prev_ptr = fp;
            qi++;
        } else {
            score -= 1;
        }
    }

    if (qi < q_chars->len)
        return 0;

    /* Clamp strictly below multi-token / substring tiers so sparse fuzzy loses ties. */
    return CLAMP(score, 1, 290);
}

static gboolean
match_multi_token(const char *q,
                  GPtrArray  *folded_fields,
                  int        *out_score)
{
    g_auto(GStrv) raw_tokens = g_strsplit_set(q, " \t\r\n", -1);
    g_autoptr(GPtrArray) tokens = g_ptr_array_new();
    for (int i = 0; raw_tokens && raw_tokens[i]; i++) {
        if (raw_tokens[i][0] != '\0')
            g_ptr_array_add(tokens, raw_tokens[i]);
    }
    if (tokens->len < 2)
        return FALSE;

    int boundary_bonus = 0;
    int earliest_field = (int)folded_fields->len;

    for (guint ti = 0; ti < tokens->len; ti++) {
        const char *tok = g_ptr_array_index(tokens, ti);
        gboolean tok_hit = FALSE;
        gboolean tok_boundary = FALSE;

        for (guint fi = 0; fi < folded_fields->len; fi++) {
            const char *f = g_ptr_array_index(folded_fields, fi);
            const char *hit = strstr(f, tok);
            if (hit) {
                tok_hit = TRUE;
                if ((int)fi < earliest_field)
                    earliest_field = (int)fi;
                if (is_at_word_boundary(f, hit)) {
                    tok_boundary = TRUE;
                    break;
                }
            }
        }
        if (!tok_hit)
            return FALSE;
        if (tok_boundary)
            boundary_bonus += 20;
    }

    int field_pen = MIN(earliest_field * 8, 40);
    int total = 350 + MIN(boundary_bonus, 100) - field_pen;
    *out_score = CLAMP(total, 300, 490);
    return TRUE;
}

KajoMatchResult
kajo_match_folded_fields(const char        *query_folded,
                         const char *const *fields,
                         gsize              n_fields,
                         KajoMatchMode      mode)
{
    if (!query_folded || *query_folded == '\0')
        return (KajoMatchResult){ TRUE, 1 };

    if (!fields || n_fields == 0)
        return (KajoMatchResult){ FALSE, 0 };

    g_autoptr(GPtrArray) folded = g_ptr_array_new_with_free_func(g_free);
    for (gsize i = 0; i < n_fields; i++) {
        if (!fields[i] || fields[i][0] == '\0')
            continue;
        char *cf = fold_clean(fields[i], FALSE);
        if (cf && *cf != '\0')
            g_ptr_array_add(folded, cf);
        else
            g_free(cf);
    }

    if (folded->len == 0)
        return (KajoMatchResult){ FALSE, 0 };

    /* Glob fast-path when query contains wildcard characters */
    if (strchr(query_folded, '*') != NULL || strchr(query_folded, '?') != NULL) {
        GPatternSpec *spec = g_pattern_spec_new(query_folded);
        gboolean any = FALSE;
        for (guint i = 0; i < folded->len; i++) {
            const char *f = g_ptr_array_index(folded, i);
            if (g_pattern_spec_match_string(spec, f)) {
                any = TRUE;
                break;
            }
        }
        g_pattern_spec_free(spec);
        return any ? (KajoMatchResult){ TRUE, 800 } : (KajoMatchResult){ FALSE, 0 };
    }

    /* Tier 1 & 2: Exact / Prefix / Contiguous Substring */
    int best_score = 0;
    for (guint i = 0; i < folded->len; i++) {
        const char *f = g_ptr_array_index(folded, i);
        int s = score_substring_in_field(query_folded, f);
        if (s > 0) {
            int adj = MAX(1, s - MIN((int)i * 8, 40));
            if (adj > best_score)
                best_score = adj;
        }
    }

    /* Tier 3: Unordered multi-token AND across candidate fields */
    int tok_score = 0;
    if (match_multi_token(query_folded, folded, &tok_score)) {
        if (tok_score > best_score)
            best_score = tok_score;
    }

    if (best_score > 0)
        return (KajoMatchResult){ TRUE, best_score };

    /* Tier 4: Ordered UTF-8 subsequence fuzzy fallback */
    if (mode == KAJO_MATCH_FUZZY) {
        int fuzzy_best = 0;
        for (guint i = 0; i < folded->len; i++) {
            const char *f = g_ptr_array_index(folded, i);
            int fs = score_subsequence_in_field(query_folded, f);
            if (fs > 0) {
                int adj = MAX(1, fs - MIN((int)i * 4, 20));
                if (adj > fuzzy_best)
                    fuzzy_best = adj;
            }
        }
        if (fuzzy_best > 0)
            return (KajoMatchResult){ TRUE, fuzzy_best };
    }

    return (KajoMatchResult){ FALSE, 0 };
}

KajoMatchResult
kajo_match_fields(const char        *query,
                  const char *const *fields,
                  gsize              n_fields,
                  KajoMatchMode      mode)
{
    g_autofree char *q_folded = kajo_match_fold(query);
    return kajo_match_folded_fields(q_folded, fields, n_fields, mode);
}

KajoMatchResult
kajo_match_text(const char    *query,
                const char    *candidate,
                KajoMatchMode  mode)
{
    if (!query || *query == '\0')
        return (KajoMatchResult){ TRUE, 1 };
    if (!candidate || *candidate == '\0') {
        g_autofree char *qf = kajo_match_fold(query);
        return (*qf == '\0') ? (KajoMatchResult){ TRUE, 1 } : (KajoMatchResult){ FALSE, 0 };
    }
    const char *fields[1] = { candidate };
    return kajo_match_fields(query, fields, 1, mode);
}
