#ifndef DEVEDIT_FUZZY_H
#define DEVEDIT_FUZZY_H

/* Score a fuzzy match of `needle` against `haystack`.
 *
 * Returns a non-negative score where higher is a better match, or -1 when
 * the needle is not a subsequence of the haystack. Matching is ASCII
 * case-insensitive. Scoring rewards:
 *   - exact substring occurrences (largest bonus)
 *   - matches at word boundaries (start, after space, _ - / . and camelCase)
 *   - consecutive runs of matched characters
 * and penalises gaps between matched characters.
 *
 * The empty needle matches everything with score 0.
 */
int dev_fuzzy_score(const char *haystack, const char *needle);

#endif
