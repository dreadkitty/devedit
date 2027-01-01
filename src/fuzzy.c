#include "fuzzy.h"

#include <ctype.h>
#include <string.h>

#define SCORE_EXACT_SUBSTRING 100
#define SCORE_WORD_BOUNDARY 20
#define SCORE_CONSECUTIVE 8
#define SCORE_CHAR_MATCH 2
#define SCORE_GAP_PENALTY 1

static int is_boundary(const char *h, int i)
{
    if (i == 0) return 1;
    unsigned char prev = (unsigned char)h[i - 1];
    if (prev == ' ' || prev == '_' || prev == '-' || prev == '/' || prev == '.')
        return 1;
    /* camelCase: previous is lower/digit, current is upper */
    unsigned char cur = (unsigned char)h[i];
    if (islower(prev) && isupper(cur)) return 1;
    return 0;
}

int dev_fuzzy_score(const char *haystack, const char *needle)
{
    if (needle == NULL || needle[0] == '\0') return 0;
    if (haystack == NULL) return -1;

    size_t hlen = strlen(haystack);
    size_t nlen = strlen(needle);
    if (nlen > hlen) return -1;

    /* Exact (case-insensitive) substring: best possible match.
     * Earlier occurrences and shorter haystacks score slightly higher. */
    for (size_t i = 0; i + nlen <= hlen; i++) {
        size_t j = 0;
        while (j < nlen &&
               tolower((unsigned char)haystack[i + j]) ==
               tolower((unsigned char)needle[j]))
            j++;
        if (j == nlen) {
            /* A match must never become indistinguishable from "no match"
             * merely because it appears late in a long path or filename. */
            size_t penalty = i + (hlen - nlen) / 4;
            return penalty >= SCORE_EXACT_SUBSTRING
                ? 0 : SCORE_EXACT_SUBSTRING - (int)penalty;
        }
    }

    /* Subsequence match with scoring. Greedy left-to-right with bonuses. */
    int score = 0;
    size_t j = 0;
    int prev_match = -2; /* index of previous matched char, -2 = none */
    for (size_t i = 0; i < hlen && j < nlen; i++) {
        if (tolower((unsigned char)haystack[i]) != tolower((unsigned char)needle[j]))
            continue;
        score += SCORE_CHAR_MATCH;
        if (is_boundary(haystack, (int)i)) score += SCORE_WORD_BOUNDARY;
        if ((int)i == prev_match + 1) score += SCORE_CONSECUTIVE;
        else if (prev_match >= 0) score -= (int)(i - (size_t)prev_match - 1) * SCORE_GAP_PENALTY;
        prev_match = (int)i;
        j++;
    }
    if (j < nlen) return -1; /* not a full subsequence */
    /* Prefer shorter haystacks slightly for ties. */
    score -= (int)(hlen - nlen) / 4;
    /* Negative scores are reserved for non-matches by the public contract. */
    return score > 0 ? score : 0;
}
