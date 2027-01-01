#ifndef DEVEDIT_PALETTE_H
#define DEVEDIT_PALETTE_H

#include <gtk/gtk.h>

typedef struct {
    const char *label, *category, *accel;
    void (*invoke)(void);
} DevPaletteCmd;

/* Run the modal command palette over `parent` with the given command
 * table. Blocks until the dialog closes, then invokes the chosen
 * command's callback. Results are ranked with ranked fuzzy matching. */
void dev_palette_run(GtkWindow *parent, const DevPaletteCmd *cmds,
                     gsize n_cmds);

#endif
