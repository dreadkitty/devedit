#include "prefs.h"

#include "themes.h"

static gboolean kf_bool(GKeyFile *kf, const char *key, gboolean def)
{
    g_autoptr(GError) e = NULL;
    gboolean v = g_key_file_get_boolean(kf, "view", key, &e);
    return e == NULL ? v : def;
}

static guint kf_uint(GKeyFile *kf, const char *key, guint def, guint lo, guint hi)
{
    g_autoptr(GError) e = NULL;
    guint64 v = g_key_file_get_uint64(kf, "view", key, &e);
    if (e != NULL || v < (guint64)lo || v > (guint64)hi) return def;
    return (guint)v;
}

static gint kf_int(GKeyFile *kf, const char *key, gint def, gint lo, gint hi)
{
    g_autoptr(GError) e = NULL;
    gint v = g_key_file_get_integer(kf, "view", key, &e);
    if (e != NULL || v < lo || v > hi) return def;
    return v;
}

void dev_prefs_init(DevPrefs *p)
{
    p->dark           = TRUE;
    p->theme          = 0;
    p->line_numbers   = TRUE;
    p->highlight_line = TRUE;
    p->right_margin   = TRUE;
    p->margin_pos     = 80u;
    p->insert_spaces  = TRUE;
    p->tab_width      = 4u;
    p->whitespace     = FALSE;
    p->indent_guides  = TRUE;
    p->wrap           = TRUE;
    p->bracket_match  = TRUE;
    p->auto_indent    = TRUE;
    p->font_delta     = 0;
    p->win_w          = 1100;
    p->win_h          = 750;
    p->backup_on_save = FALSE;
    p->trim_trailing  = FALSE;
    p->final_newline  = FALSE;
    p->auto_save      = FALSE;
    p->minimap        = TRUE;
}

void dev_prefs_load_view(DevPrefs *p, GKeyFile *kf)
{
    p->dark           = kf_bool(kf, "dark", p->dark);
    p->theme          = kf_int(kf, "theme", p->theme, 0, DEV_N_THEMES - 1);
    p->line_numbers   = kf_bool(kf, "line-numbers", p->line_numbers);
    p->highlight_line = kf_bool(kf, "highlight-line", p->highlight_line);
    p->right_margin   = kf_bool(kf, "right-margin", p->right_margin);
    p->margin_pos     = kf_uint(kf, "margin-pos", p->margin_pos, 1u, 1000u);
    p->insert_spaces  = kf_bool(kf, "insert-spaces", p->insert_spaces);
    p->tab_width      = kf_uint(kf, "tab-width", p->tab_width, 1u, 16u);
    p->whitespace     = kf_bool(kf, "whitespace", p->whitespace);
    p->indent_guides  = kf_bool(kf, "indent-guides", p->indent_guides);
    p->wrap           = kf_bool(kf, "wrap", p->wrap);
    p->bracket_match  = kf_bool(kf, "bracket-match", p->bracket_match);
    p->auto_indent    = kf_bool(kf, "auto-indent", p->auto_indent);
    p->font_delta     = kf_int(kf, "font-delta", p->font_delta, -5, 24);
    p->win_w          = kf_int(kf, "win-w", p->win_w, 400, 10000);
    p->win_h          = kf_int(kf, "win-h", p->win_h, 300, 10000);
    p->backup_on_save = kf_bool(kf, "backup-on-save", p->backup_on_save);
    p->trim_trailing  = kf_bool(kf, "trim-trailing", p->trim_trailing);
    p->final_newline  = kf_bool(kf, "final-newline", p->final_newline);
    p->auto_save      = kf_bool(kf, "auto-save", p->auto_save);
    p->minimap        = kf_bool(kf, "minimap", p->minimap);
}

void dev_prefs_save_view(const DevPrefs *p, GKeyFile *kf)
{
    g_key_file_set_boolean(kf, "view", "dark", p->dark);
    g_key_file_set_integer(kf, "view", "theme", p->theme);
    g_key_file_set_boolean(kf, "view", "line-numbers", p->line_numbers);
    g_key_file_set_boolean(kf, "view", "highlight-line", p->highlight_line);
    g_key_file_set_boolean(kf, "view", "right-margin", p->right_margin);
    g_key_file_set_uint64(kf, "view", "margin-pos", p->margin_pos);
    g_key_file_set_boolean(kf, "view", "insert-spaces", p->insert_spaces);
    g_key_file_set_uint64(kf, "view", "tab-width", p->tab_width);
    g_key_file_set_boolean(kf, "view", "whitespace", p->whitespace);
    g_key_file_set_boolean(kf, "view", "indent-guides", p->indent_guides);
    g_key_file_set_boolean(kf, "view", "wrap", p->wrap);
    g_key_file_set_boolean(kf, "view", "bracket-match", p->bracket_match);
    g_key_file_set_boolean(kf, "view", "auto-indent", p->auto_indent);
    g_key_file_set_integer(kf, "view", "font-delta", p->font_delta);
    g_key_file_set_integer(kf, "view", "win-w", p->win_w);
    g_key_file_set_integer(kf, "view", "win-h", p->win_h);
    g_key_file_set_boolean(kf, "view", "backup-on-save", p->backup_on_save);
    g_key_file_set_boolean(kf, "view", "trim-trailing", p->trim_trailing);
    g_key_file_set_boolean(kf, "view", "final-newline", p->final_newline);
    g_key_file_set_boolean(kf, "view", "auto-save", p->auto_save);
    g_key_file_set_boolean(kf, "view", "minimap", p->minimap);
}
