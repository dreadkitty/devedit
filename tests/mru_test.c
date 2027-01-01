#include "mru.h"

#include <stdio.h>

static int failures = 0;

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        failures++; \
    } \
} while (0)

/* Fake items: addresses of static ints. */
static int a, b, c, d;

static void reset(DevMru *m)
{
    dev_mru_clear(m);
}

int main(void)
{
    DevMru m = { 0 };

    /* Empty list. */
    CHECK(dev_mru_head(&m) == NULL);
    CHECK(dev_mru_cycle(&m, +1, 0) == NULL);
    CHECK(!dev_mru_cycling(&m, 0));

    /* Touch ordering: head is most recent. */
    dev_mru_touch(&m, &a);
    dev_mru_touch(&m, &b);
    dev_mru_touch(&m, &c);
    CHECK(dev_mru_head(&m) == &c);

    /* Re-touch moves existing item to head without duplicating. */
    dev_mru_touch(&m, &a);
    CHECK(dev_mru_head(&m) == &a);
    CHECK(g_list_length(m.items) == 3);
    /* Order now: a, c, b. */
    CHECK(dev_mru_cycle(&m, +1, 100) == &c);

    /* Fresh cycle starts at depth 1 (MRU[1]). */
    reset(&m);
    dev_mru_touch(&m, &a);
    dev_mru_touch(&m, &b);
    dev_mru_touch(&m, &c);
    /* Order: c, b, a. Current = c (head). */
    CHECK(dev_mru_cycle(&m, +1, 1000) == &b);
    CHECK(dev_mru_cycling(&m, 1000));

    /* Rapid second step goes deeper. */
    CHECK(dev_mru_cycle(&m, +1, 1100) == &a);

    /* Idle timeout restarts at depth 1. */
    CHECK(dev_mru_cycle(&m, +1, 1100 + 1001) == &b);

    /* Backward step from fresh cycle wraps to the oldest item. */
    reset(&m);
    dev_mru_touch(&m, &a);
    dev_mru_touch(&m, &b);
    dev_mru_touch(&m, &c);
    /* Order: c, b, a. dir=-1 from head wraps to index 2 = a. */
    CHECK(dev_mru_cycle(&m, -1, 5000) == &a);
    /* Again backward: index 1 = b. */
    CHECK(dev_mru_cycle(&m, -1, 5100) == &b);
    /* Forward from here: index 2 = a. */
    CHECK(dev_mru_cycle(&m, +1, 5200) == &a);
    /* Forward wraps to head (index 0) = c. */
    CHECK(dev_mru_cycle(&m, +1, 5300) == &c);

    /* stop() ends the cycle; next step starts fresh at depth 1. */
    dev_mru_stop(&m);
    CHECK(!dev_mru_cycling(&m, 5300));
    CHECK(dev_mru_cycle(&m, +1, 5400) == &b);

    /* A normal activation (touch) also ends the cycle. */
    dev_mru_touch(&m, &c);
    CHECK(!dev_mru_cycling(&m, 5400));
    /* Order now: c, b, a again (c was head). Cycle fresh: depth1 = b. */
    CHECK(dev_mru_cycle(&m, +1, 5500) == &b);

    /* Closing any tab invalidates the active cycle, even when the
     * removed item was before the currently selected depth. */
    reset(&m);
    dev_mru_touch(&m, &a);
    dev_mru_touch(&m, &b);
    dev_mru_touch(&m, &c);
    CHECK(dev_mru_cycle(&m, +1, 2000) == &b);
    CHECK(dev_mru_cycling(&m, 2000));
    dev_mru_forget(&m, &c); /* remove the head before the current depth */
    CHECK(!dev_mru_cycling(&m, 2000));
    CHECK(dev_mru_cycle(&m, +1, 2100) == &a);
    CHECK(g_list_length(m.items) == 2);

    /* Keep the following removal checks independent of the cycle test. */
    reset(&m);
    dev_mru_touch(&m, &a);
    dev_mru_touch(&m, &b);
    dev_mru_touch(&m, &c);

    /* Forget removes items and never crashes on missing ones. */
    dev_mru_forget(&m, &b);
    CHECK(g_list_length(m.items) == 2);
    dev_mru_forget(&m, &b); /* already gone */
    CHECK(g_list_length(m.items) == 2);
    dev_mru_forget(&m, NULL);
    CHECK(g_list_length(m.items) == 2);

    /* Fewer than two items: cycle returns NULL. */
    reset(&m);
    dev_mru_touch(&m, &a);
    CHECK(dev_mru_cycle(&m, +1, 0) == NULL);
    dev_mru_touch(&m, &a); /* still one item */
    CHECK(dev_mru_cycle(&m, +1, 1) == NULL);

    /* Full wraparound visits every item exactly once. */
    reset(&m);
    dev_mru_touch(&m, &a);
    dev_mru_touch(&m, &b);
    dev_mru_touch(&m, &c);
    dev_mru_touch(&m, &d);
    /* Order: d, c, b, a. Depths 1,2,3,0. */
    CHECK(dev_mru_cycle(&m, +1, 10000) == &c);
    CHECK(dev_mru_cycle(&m, +1, 10100) == &b);
    CHECK(dev_mru_cycle(&m, +1, 10200) == &a);
    CHECK(dev_mru_cycle(&m, +1, 10300) == &d);

    dev_mru_clear(&m);
    CHECK(dev_mru_head(&m) == NULL);

    if (failures == 0) {
        printf("mru: all tests passed\n");
        return 0;
    }
    fprintf(stderr, "mru: %d failures\n", failures);
    return 1;
}
