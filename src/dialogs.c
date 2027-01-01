#include "dialogs.h"

void dev_show_error_dialog(GtkWindow *parent, const char *primary,
                           const char *secondary)
{
    GtkWidget *dlg = gtk_message_dialog_new(parent,
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "%s", primary);
    g_object_set(dlg, "secondary-text", secondary, NULL);
    gtk_dialog_run(GTK_DIALOG(dlg));
    gtk_widget_destroy(dlg);
}

gboolean dev_confirm_dialog(GtkWindow *parent, const char *primary,
                            const char *secondary, const char *accept_label)
{
    GtkWidget *dlg = gtk_message_dialog_new(parent,
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE, "%s", primary);
    g_object_set(dlg, "secondary-text", secondary, NULL);
    gtk_dialog_add_button(GTK_DIALOG(dlg), "_Cancel", GTK_RESPONSE_CANCEL);
    gtk_dialog_add_button(GTK_DIALOG(dlg), accept_label, GTK_RESPONSE_ACCEPT);
    gint r = gtk_dialog_run(GTK_DIALOG(dlg));
    gtk_widget_destroy(dlg);
    return r == GTK_RESPONSE_ACCEPT;
}

gint dev_save_confirm_dialog(GtkWindow *parent, const char *primary,
                             const char *secondary)
{
    GtkWidget *dlg = gtk_message_dialog_new(parent,
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE, "%s", primary);
    g_object_set(dlg, "secondary-text", secondary, NULL);
    gtk_dialog_add_button(GTK_DIALOG(dlg), "_Cancel", GTK_RESPONSE_CANCEL);
    gtk_dialog_add_button(GTK_DIALOG(dlg), "_Discard", RESP_DISCARD);
    gtk_dialog_add_button(GTK_DIALOG(dlg), "_Save", RESP_SAVE);
    gtk_dialog_set_default_response(GTK_DIALOG(dlg), RESP_SAVE);
    gint r = gtk_dialog_run(GTK_DIALOG(dlg));
    gtk_widget_destroy(dlg);
    return r;
}
