#include "fuzzy.h"

#include <stdio.h>

static int failures = 0;

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        failures++; \
    } \
} while (0)

int main(void)
{
    /* Empty needle matches everything with score 0. */
    CHECK(dev_fuzzy_score("anything", "") == 0);
    CHECK(dev_fuzzy_score("anything", NULL) == 0);

    /* No match at all. */
    CHECK(dev_fuzzy_score("abc", "xyz") == -1);
    CHECK(dev_fuzzy_score("abc", "abcd") == -1);
    CHECK(dev_fuzzy_score(NULL, "a") == -1);

    /* Exact substring beats a subsequence-only match. */
    CHECK(dev_fuzzy_score("open file", "open") >
          dev_fuzzy_score("o_p_e_n something", "open"));

    /* Case insensitivity. */
    CHECK(dev_fuzzy_score("Open File", "open") ==
          dev_fuzzy_score("open file", "open"));
    CHECK(dev_fuzzy_score("OPEN", "open") >= 0);

    /* Word-boundary bonus: both are subsequence-only matches of "save";
     * "saxve" matches at index 0 (boundary) and must beat "xsaxve". */
    CHECK(dev_fuzzy_score("saxve", "save") > dev_fuzzy_score("xsaxve", "save"));

    /* Shorter haystack wins ties for the same exact substring. */
    CHECK(dev_fuzzy_score("save", "save") > dev_fuzzy_score("save all files", "save"));

    /* Earlier occurrence wins. */
    CHECK(dev_fuzzy_score("save x", "save") > dev_fuzzy_score("x save", "save"));

    /* Multibyte haystack must not crash; result is either a score or -1. */
    int mb = dev_fuzzy_score("h\xc3\xa9llo w\xc3\xb6rld", "hl");
    CHECK(mb >= -1);

    if (failures == 0) {
        printf("fuzzy: all tests passed\n");
        return 0;
    }
    fprintf(stderr, "fuzzy: %d failures\n", failures);
    return 1;
}
