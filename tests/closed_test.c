#include "closed.h"

#include <stdio.h>
#include <string.h>

static int failures = 0;

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        failures++; \
    } \
} while (0)

int main(void)
{
    dev_closed_clear();
    CHECK(dev_closed_count() == 0);
    CHECK(dev_closed_pop() == NULL);

    /* NULL paths are ignored. */
    dev_closed_push(NULL);
    CHECK(dev_closed_count() == 0);

    /* Most recent first. */
    dev_closed_push("/a.txt");
    dev_closed_push("/b.txt");
    CHECK(dev_closed_count() == 2);

    /* Duplicates are ignored. */
    dev_closed_push("/a.txt");
    CHECK(dev_closed_count() == 2);

    /* Pop is LIFO and returns owned strings. */
    g_autofree gchar *p = dev_closed_pop();
    CHECK(p != NULL && strcmp(p, "/b.txt") == 0);
    CHECK(dev_closed_count() == 1);
    g_clear_pointer(&p, g_free);
    p = dev_closed_pop();
    CHECK(p != NULL && strcmp(p, "/a.txt") == 0);
    CHECK(dev_closed_pop() == NULL);

    /* Capacity is capped; the oldest entry is evicted. */
    for (int i = 0; i < DEV_MAX_CLOSED + 5; i++) {
        g_autofree gchar *path = g_strdup_printf("/c%d.txt", i);
        dev_closed_push(path);
    }
    CHECK(dev_closed_count() == DEV_MAX_CLOSED);
    g_clear_pointer(&p, g_free);
    p = dev_closed_pop();
    CHECK(p != NULL && strcmp(p, "/c24.txt") == 0);

    /* Clear empties the history. */
    dev_closed_clear();
    CHECK(dev_closed_count() == 0);
    CHECK(dev_closed_pop() == NULL);

    if (failures == 0) {
        printf("closed: all tests passed\n");
        return 0;
    }
    fprintf(stderr, "closed: %d failures\n", failures);
    return 1;
}
