#ifndef DEVEDIT_DIALOGS_H
#define DEVEDIT_DIALOGS_H

#include <gtk/gtk.h>

#define RESP_SAVE    1
#define RESP_DISCARD 2

void dev_show_error_dialog(GtkWindow *parent, const char *primary,
                           const char *secondary);
gboolean dev_confirm_dialog(GtkWindow *parent, const char *primary,
                            const char *secondary, const char *accept_label);
gint dev_save_confirm_dialog(GtkWindow *parent, const char *primary,
                             const char *secondary);

#endif
