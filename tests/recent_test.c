#include "recent.h"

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
    dev_recent_clear();
    CHECK(dev_recent_count() == 0);

    /* Empty paths are ignored. */
    dev_recent_push(NULL);
    dev_recent_push("");
    CHECK(dev_recent_count() == 0);

    /* New entries go to the front, most recent first. */
    dev_recent_push("/a.txt");
    dev_recent_push("/b.txt");
    CHECK(dev_recent_count() == 2);
    CHECK(strcmp(dev_recent_paths()[0], "/b.txt") == 0);
    CHECK(strcmp(dev_recent_paths()[1], "/a.txt") == 0);

    /* Re-pushing an existing path moves it to the front, no duplicate. */
    dev_recent_push("/a.txt");
    CHECK(dev_recent_count() == 2);
    CHECK(strcmp(dev_recent_paths()[0], "/a.txt") == 0);
    CHECK(strcmp(dev_recent_paths()[1], "/b.txt") == 0);

    /* Capacity is capped; the oldest entry is evicted. */
    for (int i = 0; i < DEV_MAX_RECENT + 5; i++) {
        g_autofree gchar *p = g_strdup_printf("/f%d.txt", i);
        dev_recent_push(p);
    }
    CHECK(dev_recent_count() == DEV_MAX_RECENT);
    /* Newest first; the earliest pushes fell off the end. */
    CHECK(strcmp(dev_recent_paths()[0], "/f16.txt") == 0);
    CHECK(strcmp(dev_recent_paths()[DEV_MAX_RECENT - 1], "/f5.txt") == 0);

    /* Clear empties the list. */
    dev_recent_clear();
    CHECK(dev_recent_count() == 0);

    /* Save then load round trip. */
    dev_recent_push("/x.txt");
    dev_recent_push("/y.txt");
    GKeyFile *kf = g_key_file_new();
    dev_recent_save(kf);
    dev_recent_clear();
    CHECK(dev_recent_count() == 0);
    dev_recent_load(kf);
    CHECK(dev_recent_count() == 2);
    CHECK(strcmp(dev_recent_paths()[0], "/y.txt") == 0);
    CHECK(strcmp(dev_recent_paths()[1], "/x.txt") == 0);
    g_key_file_free(kf);

    /* Loading skips empty entries. */
    kf = g_key_file_new();
    const gchar *list[] = { "/p.txt", "", "/q.txt", NULL };
    g_key_file_set_string_list(kf, "recent", "files", list, 3);
    dev_recent_clear();
    dev_recent_load(kf);
    CHECK(dev_recent_count() == 2);
    CHECK(strcmp(dev_recent_paths()[0], "/p.txt") == 0);
    CHECK(strcmp(dev_recent_paths()[1], "/q.txt") == 0);
    g_key_file_free(kf);

    /* A second load replaces the previous snapshot instead of appending. */
    kf = g_key_file_new();
    const gchar *replacement_list[] = { "/replacement.txt", NULL };
    g_key_file_set_string_list(kf, "recent", "files", replacement_list, 1);
    dev_recent_load(kf);
    CHECK(dev_recent_count() == 1);
    CHECK(strcmp(dev_recent_paths()[0], "/replacement.txt") == 0);
    g_key_file_free(kf);

    /* Loading a key file with no recent group clears the previous snapshot. */
    kf = g_key_file_new();
    dev_recent_load(kf);
    CHECK(dev_recent_count() == 0);
    g_key_file_free(kf);

    dev_recent_clear();
    if (failures == 0) {
        printf("recent: all tests passed\n");
        return 0;
    }
    fprintf(stderr, "recent: %d failures\n", failures);
    return 1;
}
