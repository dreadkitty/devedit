#include "prefs.h"
#include "themes.h"

#include <stdio.h>

static int failures = 0;

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        failures++; \
    } \
} while (0)

static gboolean prefs_equal(const DevPrefs *a, const DevPrefs *b)
{
    /* Compare members, not the struct representation: padding bytes are
     * unspecified and must not affect whether two preferences are equal. */
    return a->dark == b->dark &&
        a->theme == b->theme &&
        a->line_numbers == b->line_numbers &&
        a->highlight_line == b->highlight_line &&
        a->right_margin == b->right_margin &&
        a->margin_pos == b->margin_pos &&
        a->insert_spaces == b->insert_spaces &&
        a->tab_width == b->tab_width &&
        a->whitespace == b->whitespace &&
        a->indent_guides == b->indent_guides &&
        a->wrap == b->wrap &&
        a->bracket_match == b->bracket_match &&
        a->auto_indent == b->auto_indent &&
        a->font_delta == b->font_delta &&
        a->win_w == b->win_w &&
        a->win_h == b->win_h &&
        a->backup_on_save == b->backup_on_save &&
        a->trim_trailing == b->trim_trailing &&
        a->final_newline == b->final_newline &&
        a->auto_save == b->auto_save &&
        a->minimap == b->minimap;
}

int main(void)
{
    /* Defaults match the documented application defaults. */
    DevPrefs d;
    dev_prefs_init(&d);
    CHECK(d.dark == TRUE && d.theme == 0);
    CHECK(d.line_numbers && d.highlight_line && d.right_margin);
    CHECK(d.margin_pos == 80u && d.tab_width == 4u);
    CHECK(d.insert_spaces && d.indent_guides && d.wrap);
    CHECK(d.bracket_match && d.auto_indent && d.minimap);
    CHECK(!d.whitespace && !d.backup_on_save && !d.trim_trailing);
    CHECK(!d.final_newline && !d.auto_save);
    CHECK(d.font_delta == 0 && d.win_w == 1100 && d.win_h == 750);

    /* Loading an empty key file keeps defaults. */
    GKeyFile *kf = g_key_file_new();
    DevPrefs p = d;
    dev_prefs_load_view(&p, kf);
    CHECK(prefs_equal(&p, &d));
    g_key_file_free(kf);

    /* Valid values are applied. */
    kf = g_key_file_new();
    g_key_file_set_boolean(kf, "view", "dark", FALSE);
    g_key_file_set_integer(kf, "view", "theme", 3);
    g_key_file_set_boolean(kf, "view", "wrap", FALSE);
    g_key_file_set_uint64(kf, "view", "tab-width", 8);
    g_key_file_set_integer(kf, "view", "font-delta", 2);
    g_key_file_set_boolean(kf, "view", "auto-save", TRUE);
    p = d;
    dev_prefs_load_view(&p, kf);
    CHECK(p.dark == FALSE && p.theme == 3);
    CHECK(p.wrap == FALSE && p.tab_width == 8u);
    CHECK(p.font_delta == 2 && p.auto_save == TRUE);
    /* Untouched keys keep defaults. */
    CHECK(p.line_numbers == d.line_numbers && p.win_w == d.win_w);
    g_key_file_free(kf);

    /* Out-of-range and malformed values fall back to current settings. */
    kf = g_key_file_new();
    g_key_file_set_integer(kf, "view", "theme", 999);
    g_key_file_set_integer(kf, "view", "font-delta", -99);
    g_key_file_set_uint64(kf, "view", "tab-width", 0);
    g_key_file_set_string(kf, "view", "wrap", "not-a-bool");
    g_key_file_set_integer(kf, "view", "win-w", 10);
    p = d;
    dev_prefs_load_view(&p, kf);
    CHECK(p.theme == d.theme);
    CHECK(p.font_delta == d.font_delta);
    CHECK(p.tab_width == d.tab_width);
    CHECK(p.wrap == d.wrap);
    CHECK(p.win_w == d.win_w);
    /* Theme upper bound is the theme count. */
    g_key_file_set_integer(kf, "view", "theme", (gint)DEV_N_THEMES);
    dev_prefs_load_view(&p, kf);
    CHECK(p.theme == d.theme);
    g_key_file_set_integer(kf, "view", "theme", (gint)DEV_N_THEMES - 1);
    dev_prefs_load_view(&p, kf);
    CHECK(p.theme == (gint)DEV_N_THEMES - 1);
    g_key_file_free(kf);

    /* Round trip: save then load preserves every field. */
    DevPrefs a, b;
    dev_prefs_init(&a);
    a.theme = 2;
    a.tab_width = 8u;
    a.wrap = FALSE;
    a.font_delta = -3;
    a.auto_save = TRUE;
    a.win_w = 1440;
    kf = g_key_file_new();
    dev_prefs_save_view(&a, kf);
    dev_prefs_init(&b);
    dev_prefs_load_view(&b, kf);
    CHECK(prefs_equal(&a, &b));
    g_key_file_free(kf);

    if (failures == 0) {
        printf("prefs: all tests passed\n");
        return 0;
    }
    fprintf(stderr, "prefs: %d failures\n", failures);
    return 1;
}
