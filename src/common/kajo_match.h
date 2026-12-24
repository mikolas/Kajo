#pragma once

#include <glib.h>

G_BEGIN_DECLS

typedef enum {
    KAJO_MATCH_SUBSTRING = 0, /* Exact / prefix / contiguous substring + multi-token AND + glob */
    KAJO_MATCH_FUZZY     = 1, /* Substring tiers + ordered subsequence fuzzy fallback + glob */
} KajoMatchMode;

typedef struct {
    gboolean matched;
    int      score; /* Higher = better: exact > prefix > substring > multi-token > fuzzy */
} KajoMatchResult;

/**
 * kajo_match_fold:
 * @str: (nullable): input text
 *
 * Trims leading/trailing whitespace, repairs invalid UTF-8 bytes if needed,
 * and returns a freshly allocated UTF-8 casefolded string (never NULL).
 */
char *kajo_match_fold(const char *str);

/**
 * kajo_match_folded_fields:
 * @query_folded: pre-folded query from kajo_match_fold() (NULL/"" matches everything)
 * @fields: array of raw candidate strings (NULL elements skipped)
 * @n_fields: number of elements in @fields
 * @mode: KAJO_MATCH_SUBSTRING or KAJO_MATCH_FUZZY
 *
 * Matches a pre-folded query against one or more candidate fields.
 */
KajoMatchResult kajo_match_folded_fields(const char        *query_folded,
                                         const char *const *fields,
                                         gsize              n_fields,
                                         KajoMatchMode      mode);

/**
 * kajo_match_fields:
 * @query: (nullable): raw search query
 * @fields: array of raw candidate strings
 * @n_fields: number of elements in @fields
 * @mode: KAJO_MATCH_SUBSTRING or KAJO_MATCH_FUZZY
 */
KajoMatchResult kajo_match_fields(const char        *query,
                                  const char *const *fields,
                                  gsize              n_fields,
                                  KajoMatchMode      mode);

/**
 * kajo_match_text:
 * @query: (nullable): raw search query
 * @candidate: (nullable): raw candidate string
 * @mode: KAJO_MATCH_SUBSTRING or KAJO_MATCH_FUZZY
 */
KajoMatchResult kajo_match_text(const char    *query,
                                const char    *candidate,
                                KajoMatchMode  mode);

G_END_DECLS
