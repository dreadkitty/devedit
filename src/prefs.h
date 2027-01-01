#ifndef DEVEDIT_PREFS_H
#define DEVEDIT_PREFS_H

#include <glib.h>

typedef struct {
    gboolean dark;
    gint theme;
    gboolean line_numbers;
    gboolean highlight_line;
    gboolean right_margin;
    guint margin_pos;
    gboolean insert_spaces;
    guint tab_width;
    gboolean whitespace;
    gboolean indent_guides;
    gboolean wrap;
    gboolean bracket_match;
    gboolean auto_indent;
    gint font_delta;
    gint win_w, win_h;
    gboolean backup_on_save;
    gboolean trim_trailing;
    gboolean final_newline;
    gboolean auto_save;
    gboolean minimap;
} DevPrefs;

/* Fill `prefs` with the application default values. */
void dev_prefs_init(DevPrefs *prefs);

/* Load the [view] group from an opened key file into `prefs`.
 * Missing or invalid values keep their current settings; out-of-range
 * numbers fall back to the current value. */
void dev_prefs_load_view(DevPrefs *prefs, GKeyFile *kf);

/* Write the [view] group of `prefs` into an opened key file. */
void dev_prefs_save_view(const DevPrefs *prefs, GKeyFile *kf);

#endif
