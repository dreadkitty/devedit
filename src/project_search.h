#ifndef DEVEDIT_PROJECT_SEARCH_H
#define DEVEDIT_PROJECT_SEARCH_H

#include <gtk/gtk.h>

/* The path is valid during the callback. Lines start at 1. */
typedef void (*DevEditProjectSearchOpen)(const gchar *path, gint line,
                                        gpointer user_data);

/* A snapshot of a named, possibly unsaved, open document. */
typedef struct {
    const gchar *path;
    const gchar *text;
} DevEditProjectSearchSnapshot;

GtkWidget *devedit_project_search_new(DevEditProjectSearchOpen callback,
                                     gpointer user_data);
void devedit_project_search_set_root(GtkWidget *panel, const gchar *root);
/* Copies the supplied paths and UTF-8 text. NULL paths are ignored. */
void devedit_project_search_set_snapshots(GtkWidget *panel,
                                         const DevEditProjectSearchSnapshot *snapshots,
                                         gsize count);
/* Paths of currently open documents. Replace-all never modifies these files
 * on disk; the caller reloads or closes them to pick up replaced content. */
void devedit_project_search_set_open_paths(GtkWidget *panel,
                                          const gchar *const *paths, gsize count);
void devedit_project_search_focus(GtkWidget *panel);

/* Returns a newly allocated copy of text with every match of query replaced
 * by replacement. In plain mode query is a literal string (matched case
 * sensitively or per case folding); in regex mode query is a regular
 * expression and replacement may contain \\0-\\9 backreferences. Returns
 * NULL and sets error when the regular expression is invalid. */
gchar *devedit_project_replace_text(const gchar *text, const gchar *query,
                                    const gchar *replacement, gboolean match_case,
                                    gboolean regex, guint *count, GError **error);

/* Replaces every match of query in a single file on disk, rewriting it
 * atomically and preserving its permission bits. Returns TRUE when the file
 * was rewritten; count receives the number of replacements. skipped is set
 * when the file was left untouched because it is not a readable regular
 * text file or changed while being processed. error is set for invalid
 * regular expressions and write failures. */
gboolean devedit_project_replace_file(const gchar *path, const gchar *query,
                                      const gchar *replacement, gboolean match_case,
                                      gboolean regex, guint *count,
                                      gboolean *skipped, GError **error);

#endif
