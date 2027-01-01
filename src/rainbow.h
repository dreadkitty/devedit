#ifndef DEVEDIT_RAINBOW_H
#define DEVEDIT_RAINBOW_H

#include <gtk/gtk.h>

G_BEGIN_DECLS

/* Rainbow bracket scanning: assigns each bracket character a nesting
 * depth so the editor can colorize pairs by depth. Pure logic,
 * unit-testable without a display. String literals (single, double,
 * backtick, with backslash escapes) and C-style comments are skipped. */

typedef struct {
    gint offset;  /* character offset in the scanned text */
    guint depth;  /* nesting depth; opening and matching closing share it */
    gunichar ch;  /* the bracket character */
} RainbowBracket;

/* Scans text (len in bytes, -1 for NUL-terminated) and returns a GArray
 * of RainbowBracket in increasing offset order. Offsets count
 * characters, not bytes. Free with g_array_unref(). */
GArray *rainbow_scan(const gchar *text, gssize len);

G_END_DECLS

#endif
