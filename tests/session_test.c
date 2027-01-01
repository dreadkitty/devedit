#include "session.h"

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
    dev_session_clear();
    CHECK(dev_session_count() == 0);
    CHECK(dev_session_path(0) == NULL);
    CHECK(dev_session_line(0) == 0);
    CHECK(dev_session_flags(0) == 0);

    /* Set and read back entries. */
    const gchar *sp[] = { "/a.txt", "/b.txt", "/c.txt" };
    gint sl[] = { 10, 20, 30 };
    gint sf[] = { 1, 2, 0 };
    dev_session_set(sp, sl, sf, 3);
    CHECK(dev_session_count() == 3);
    CHECK(strcmp(dev_session_path(0), "/a.txt") == 0);
    CHECK(strcmp(dev_session_path(2), "/c.txt") == 0);
    CHECK(dev_session_line(1) == 20);
    CHECK(dev_session_flags(0) == 1 && dev_session_flags(1) == 2);
    CHECK(dev_session_path(3) == NULL);

    /* Empty paths are skipped. */
    const gchar *sp2[] = { "/x.txt", "", "/y.txt" };
    dev_session_set(sp2, NULL, NULL, 3);
    CHECK(dev_session_count() == 2);
    CHECK(strcmp(dev_session_path(0), "/x.txt") == 0);
    CHECK(strcmp(dev_session_path(1), "/y.txt") == 0);
    CHECK(dev_session_line(0) == 0 && dev_session_flags(1) == 0);

    /* Capacity is capped. */
    const gchar *many[DEV_MAX_SESSION + 10];
    for (int i = 0; i < DEV_MAX_SESSION + 10; i++)
        many[i] = "/m.txt";
    dev_session_set(many, NULL, NULL, DEV_MAX_SESSION + 10);
    CHECK(dev_session_count() == DEV_MAX_SESSION);

    /* Save then load round trip. */
    dev_session_clear();
    dev_session_set(sp, sl, sf, 3);
    GKeyFile *kf = g_key_file_new();
    dev_session_save(kf);
    dev_session_clear();
    CHECK(dev_session_count() == 0);
    dev_session_load(kf);
    CHECK(dev_session_count() == 3);
    CHECK(strcmp(dev_session_path(0), "/a.txt") == 0);
    CHECK(dev_session_line(2) == 30);
    CHECK(dev_session_flags(1) == 2);
    g_key_file_free(kf);

    /* A second load replaces the previous state. */
    kf = g_key_file_new();
    const gchar *one[] = { "/only.txt", NULL };
    g_key_file_set_string_list(kf, "session", "files", one, 1);
    dev_session_load(kf);
    CHECK(dev_session_count() == 1);
    CHECK(strcmp(dev_session_path(0), "/only.txt") == 0);
    CHECK(dev_session_line(0) == 0 && dev_session_flags(0) == 0);
    g_key_file_free(kf);

    /* Loading a key file with no session group clears the state. */
    kf = g_key_file_new();
    dev_session_load(kf);
    CHECK(dev_session_count() == 0);
    g_key_file_free(kf);

    dev_session_clear();
    if (failures == 0) {
        printf("session: all tests passed\n");
        return 0;
    }
    fprintf(stderr, "session: %d failures\n", failures);
    return 1;
}
