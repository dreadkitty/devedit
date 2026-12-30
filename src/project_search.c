#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif

#include "project_search.h"

#include <string.h>
#include <sys/stat.h>
#include <glib/gstdio.h>

#define SEARCH_MAX_RESULTS 500u
#define SEARCH_MAX_ENTRIES 20000u
#define SEARCH_MAX_FILE_BYTES (2u * 1024u * 1024u)
#define SEARCH_MAX_DEPTH 32u

enum { COL_LABEL, COL_PATH, COL_LINE, N_COLUMNS };

typedef struct {
    gchar *path;
    gchar *preview;
    gint line;
} SearchMatch;

typedef struct {
    gchar *root;
    gchar *query;
    GPtrArray *snapshots;
    gboolean match_case;
    gboolean regex;
    guint serial;
} SearchRequest;

typedef struct {
    gchar *path;
    gchar *text;
} SearchSnapshot;

typedef struct {
    GPtrArray *matches;
    guint entries;
    gboolean truncated;
    gboolean result_cap_reached;
    gboolean scan_limit_reached;
} SearchResults;

typedef struct {
    GtkWidget *entry;
    GtkWidget *case_button;
    GtkWidget *regex_button;
    GtkWidget *run_button;
    GtkWidget *status;
    GtkWidget *tree;
    GtkTreeStore *store;
    gchar *root;
    GPtrArray *snapshots;
    GCancellable *cancel;
    guint timeout_id;
    guint serial;
    gboolean destroyed;
    DevEditProjectSearchOpen callback;
    gpointer user_data;
} ProjectSearch;

static const char *const state_key = "devedit-project-search-state";

static void match_free(gpointer data)
{
    SearchMatch *match = data;
    g_free(match->path);
    g_free(match->preview);
    g_free(match);
}

static void request_free(gpointer data)
{
    SearchRequest *request = data;
    g_free(request->root);
    g_free(request->query);
    g_ptr_array_unref(request->snapshots);
    g_free(request);
}

static void snapshot_free(gpointer data)
{
    SearchSnapshot *snapshot = data;
    g_free(snapshot->path);
    g_free(snapshot->text);
    g_free(snapshot);
}

static void results_free(gpointer data)
{
    SearchResults *results = data;
    g_ptr_array_unref(results->matches);
    g_free(results);
}

static gint compare_names(gconstpointer a, gconstpointer b)
{
    return g_strcmp0(*(const gchar *const *)a, *(const gchar *const *)b);
}

static void search_text(const gchar *path, const gchar *text, gsize length,
                        const gchar *needle, gboolean match_case, GRegex *regex,
                        SearchResults *results, GCancellable *cancel)
{
    if (length == 0 || length > SEARCH_MAX_FILE_BYTES ||
        memchr(text, 0, length) != NULL ||
        !g_utf8_validate(text, (gssize)length, NULL)) return;
    const gchar *line = text;
    const gchar *end = text + length;
    gint line_number = 1;
    while (line < end && !g_cancellable_is_cancelled(cancel)) {
        const gchar *next = memchr(line, '\n', (gsize)(end - line));
        const gchar *line_end = next != NULL ? next : end;
        g_autofree gchar *line_text = g_strndup(line, (gsize)(line_end - line));
        gboolean matched = FALSE;
        if (regex != NULL) {
            matched = g_regex_match(regex, line_text, 0, NULL);
        } else {
            g_autofree gchar *folded = match_case ? NULL : g_utf8_casefold(line_text, -1);
            const gchar *haystack = match_case ? line_text : folded;
            matched = haystack != NULL && strstr(haystack, needle) != NULL;
        }
        if (matched) {
            SearchMatch *match = g_new0(SearchMatch, 1);
            match->path = g_strdup(path);
            match->line = line_number;
            g_strstrip(line_text);
            match->preview = g_utf8_substring(line_text, 0,
                MIN((glong)180, g_utf8_strlen(line_text, -1)));
            g_ptr_array_add(results->matches, match);
            if (results->matches->len >= SEARCH_MAX_RESULTS) {
                results->truncated = TRUE;
                results->result_cap_reached = TRUE;
                return;
            }
        }
        if (next == NULL) break;
        line = next + 1;
        line_number++;
    }
}

/* Search a bounded amount of text from each regular file on the worker thread. */
static void search_file(const gchar *path, const gchar *needle, gboolean match_case,
                        GRegex *regex, SearchResults *results, GCancellable *cancel)
{
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_autoptr(GFileInputStream) stream = g_file_read(file, cancel, NULL);
    if (stream == NULL) return;

    g_autoptr(GByteArray) bytes = g_byte_array_new();
    guint8 chunk[8192];
    for (;;) {
        gssize count = g_input_stream_read(G_INPUT_STREAM(stream), chunk, sizeof chunk,
                                          cancel, NULL);
        if (count < 0) return;
        if (count == 0) break;
        if ((gsize)count > SEARCH_MAX_FILE_BYTES - bytes->len) return;
        g_byte_array_append(bytes, chunk, (guint)count);
    }
    if (bytes->len != 0)
        search_text(path, (const gchar *)bytes->data, bytes->len, needle, match_case,
                    regex, results, cancel);
}

static void search_directory(const gchar *dir, guint depth, const gchar *needle,
                             gboolean match_case, GRegex *regex,
                             SearchResults *results,
                             GCancellable *cancel, GHashTable *snapshots)
{
    if (g_cancellable_is_cancelled(cancel) || results->result_cap_reached) return;
    if (depth >= SEARCH_MAX_DEPTH || results->entries >= SEARCH_MAX_ENTRIES) {
        results->truncated = TRUE;
        results->scan_limit_reached = TRUE;
        return;
    }
    g_autoptr(GDir) directory = g_dir_open(dir, 0, NULL);
    if (directory == NULL) return;
    g_autoptr(GPtrArray) names = g_ptr_array_new_with_free_func(g_free);
    const gchar *name;
    while ((name = g_dir_read_name(directory)) != NULL) {
        if (g_cancellable_is_cancelled(cancel)) return;
        if (results->entries >= SEARCH_MAX_ENTRIES) {
            results->truncated = TRUE;
            results->scan_limit_reached = TRUE;
            break;
        }
        results->entries++;
        if (name[0] == '.' || g_str_equal(name, "node_modules")) continue;
        g_ptr_array_add(names, g_strdup(name));
    }
    g_ptr_array_sort(names, compare_names);
    for (guint i = 0; i < names->len && !g_cancellable_is_cancelled(cancel); i++) {
        if (results->result_cap_reached) break;
        g_autofree gchar *path = g_build_filename(dir, g_ptr_array_index(names, i), NULL);
        if (g_file_test(path, G_FILE_TEST_IS_SYMLINK)) continue;
        if (g_file_test(path, G_FILE_TEST_IS_DIR))
            search_directory(path, depth + 1, needle, match_case, regex, results,
                             cancel, snapshots);
        else if (!g_hash_table_contains(snapshots, path) &&
                 g_file_test(path, G_FILE_TEST_IS_REGULAR))
            search_file(path, needle, match_case, regex, results, cancel);
        if (results->result_cap_reached) break;
    }
}

static void search_worker(GTask *task, gpointer source, gpointer task_data,
                          GCancellable *cancel)
{
    (void)source;
    SearchRequest *request = task_data;
    SearchResults *results = g_new0(SearchResults, 1);
    results->matches = g_ptr_array_new_with_free_func(match_free);
    GRegex *regex = NULL;
    const gchar *needle = request->query;
    g_autofree gchar *folded = NULL;
    if (request->regex) {
        GError *regex_error = NULL;
        regex = g_regex_new(request->query,
            request->match_case ? 0 : G_REGEX_CASELESS, 0, &regex_error);
        if (regex == NULL) {
            g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                "Invalid regular expression: %s", regex_error->message);
            g_error_free(regex_error);
            g_ptr_array_unref(results->matches);
            g_free(results);
            return;
        }
    } else {
        folded = request->match_case ? NULL : g_utf8_casefold(request->query, -1);
        needle = request->match_case ? request->query : folded;
    }
    g_autoptr(GHashTable) snapshots = g_hash_table_new(g_str_hash, g_str_equal);
    g_autoptr(GFile) root = g_file_new_for_path(request->root);
    for (guint i = 0; i < request->snapshots->len &&
         !g_cancellable_is_cancelled(cancel); i++) {
        SearchSnapshot *snapshot = g_ptr_array_index(request->snapshots, i);
        g_autoptr(GFile) file = g_file_new_for_path(snapshot->path);
        g_autofree gchar *relative = g_file_get_relative_path(root, file);
        if (relative == NULL || g_hash_table_contains(snapshots, snapshot->path)) continue;
        g_hash_table_add(snapshots, snapshot->path);
        search_text(snapshot->path, snapshot->text, strlen(snapshot->text), needle,
                    request->match_case, regex, results, cancel);
        if (results->result_cap_reached) break;
    }
    search_directory(request->root, 0, needle, request->match_case, regex, results,
                     cancel, snapshots);
    if (regex != NULL) g_regex_unref(regex);
    g_task_return_pointer(task, results, results_free);
}

static ProjectSearch *get_state(GtkWidget *panel)
{
    return g_object_get_data(G_OBJECT(panel), state_key);
}

static void cancel_search(ProjectSearch *state)
{
    state->serial++;
    if (state->timeout_id != 0) {
        g_source_remove(state->timeout_id);
        state->timeout_id = 0;
    }
    if (state->cancel != NULL) g_cancellable_cancel(state->cancel);
    g_clear_object(&state->cancel);
}

static void show_idle(ProjectSearch *state)
{
    gtk_button_set_label(GTK_BUTTON(state->run_button), "Search");
    gtk_label_set_text(GTK_LABEL(state->status), state->root != NULL
                       ? "Enter a search term" : "Open a folder to search");
}

static void search_finished(GObject *source, GAsyncResult *result, gpointer data)
{
    (void)data;
    GtkWidget *panel = GTK_WIDGET(source);
    ProjectSearch *state = get_state(panel);
    SearchRequest *request = g_task_get_task_data(G_TASK(result));
    g_autoptr(GError) error = NULL;
    SearchResults *results = g_task_propagate_pointer(G_TASK(result), &error);
    if (state->destroyed || request->serial != state->serial) {
        if (results != NULL) results_free(results);
        return;
    }
    g_clear_object(&state->cancel);
    gtk_button_set_label(GTK_BUTTON(state->run_button), "Search");
    if (results == NULL) {
        gtk_label_set_text(GTK_LABEL(state->status), error != NULL ? error->message : "Search stopped");
        return;
    }

    gtk_tree_store_clear(state->store);
    GtkTreeIter parent;
    const gchar *previous = NULL;
    guint files = 0;
    for (guint i = 0; i < results->matches->len; i++) {
        SearchMatch *match = g_ptr_array_index(results->matches, i);
        if (g_strcmp0(previous, match->path) != 0) {
            g_autoptr(GFile) root = g_file_new_for_path(request->root);
            g_autoptr(GFile) file = g_file_new_for_path(match->path);
            g_autofree gchar *relative = g_file_get_relative_path(root, file);
            g_autofree gchar *display = g_filename_display_name(relative != NULL ? relative : match->path);
            gtk_tree_store_append(state->store, &parent, NULL);
            gtk_tree_store_set(state->store, &parent, COL_LABEL, display, COL_PATH,
                               match->path, COL_LINE, 0, -1);
            previous = match->path;
            files++;
        }
        GtkTreeIter child;
        g_autofree gchar *label = g_strdup_printf("%d  %s", match->line, match->preview);
        gtk_tree_store_append(state->store, &child, &parent);
        gtk_tree_store_set(state->store, &child, COL_LABEL, label, COL_PATH, match->path,
                           COL_LINE, match->line, -1);
    }
    gtk_tree_view_expand_all(GTK_TREE_VIEW(state->tree));
    const gchar *limit_note = results->result_cap_reached
        ? " (500-result display cap)"
        : results->scan_limit_reached ? " (workspace scan limit reached)" : "";
    g_autofree gchar *summary = results->matches->len == 0
        ? g_strdup_printf("No matches%s", limit_note)
        : g_strdup_printf("%u lines in %u files%s",
            results->matches->len, files, limit_note);
    gtk_label_set_text(GTK_LABEL(state->status), summary);
    results_free(results);
}

static void start_search(GtkWidget *panel)
{
    ProjectSearch *state = get_state(panel);
    cancel_search(state);
    gtk_tree_store_clear(state->store);
    const gchar *query = gtk_entry_get_text(GTK_ENTRY(state->entry));
    if (state->root == NULL || *query == 0) {
        show_idle(state);
        return;
    }
    SearchRequest *request = g_new0(SearchRequest, 1);
    request->root = g_strdup(state->root);
    request->query = g_strdup(query);
    request->snapshots = g_ptr_array_ref(state->snapshots);
    request->match_case = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(state->case_button));
    request->regex = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(state->regex_button));
    request->serial = state->serial;
    state->cancel = g_cancellable_new();
    gtk_button_set_label(GTK_BUTTON(state->run_button), "Cancel");
    gtk_label_set_text(GTK_LABEL(state->status), "Searching…");
    GTask *task = g_task_new(panel, state->cancel, search_finished, NULL);
    g_task_set_task_data(task, request, request_free);
    g_task_run_in_thread(task, search_worker);
    g_object_unref(task);
}

static gboolean delayed_search(gpointer data)
{
    GtkWidget *panel = data;
    ProjectSearch *state = get_state(panel);
    state->timeout_id = 0;
    if (!state->destroyed) start_search(panel);
    return G_SOURCE_REMOVE;
}

static void query_changed(GtkWidget *widget, gpointer data)
{
    (void)widget;
    GtkWidget *panel = data;
    ProjectSearch *state = get_state(panel);
    cancel_search(state);
    gtk_tree_store_clear(state->store);
    show_idle(state);
    if (state->root != NULL && *gtk_entry_get_text(GTK_ENTRY(state->entry)) != 0)
        state->timeout_id = g_timeout_add_full(G_PRIORITY_DEFAULT, 300, delayed_search,
                                               g_object_ref(panel), g_object_unref);
}

static void run_clicked(GtkButton *button, gpointer data)
{
    (void)button;
    GtkWidget *panel = data;
    ProjectSearch *state = get_state(panel);
    if (state->cancel != NULL) {
        cancel_search(state);
        show_idle(state);
    } else {
        start_search(panel);
    }
}

static void entry_activated(GtkEntry *entry, gpointer data)
{
    (void)entry;
    start_search(GTK_WIDGET(data));
}

static void row_activated(GtkTreeView *tree, GtkTreePath *path,
                          GtkTreeViewColumn *column, gpointer data)
{
    (void)tree; (void)column;
    ProjectSearch *state = get_state(GTK_WIDGET(data));
    GtkTreeIter iter;
    if (!gtk_tree_model_get_iter(GTK_TREE_MODEL(state->store), &iter, path)) return;
    g_autofree gchar *filename = NULL;
    gint line = 0;
    gtk_tree_model_get(GTK_TREE_MODEL(state->store), &iter, COL_PATH, &filename,
                       COL_LINE, &line, -1);
    if (line > 0 && filename != NULL && state->callback != NULL)
        state->callback(filename, line, state->user_data);
}

static void panel_destroyed(GtkWidget *panel, gpointer data)
{
    (void)panel;
    ProjectSearch *state = data;
    state->destroyed = TRUE;
    cancel_search(state);
}

static void state_free(gpointer data)
{
    ProjectSearch *state = data;
    g_free(state->root);
    g_ptr_array_unref(state->snapshots);
    g_clear_object(&state->cancel);
    g_clear_object(&state->store);
    g_free(state);
}

GtkWidget *devedit_project_search_new(DevEditProjectSearchOpen callback,
                                     gpointer user_data)
{
    GtkWidget *panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_style_context_add_class(gtk_widget_get_style_context(panel), "devedit-project-search");
    gtk_widget_set_margin_start(panel, 10);
    gtk_widget_set_margin_end(panel, 10);
    gtk_widget_set_margin_top(panel, 10);
    gtk_widget_set_margin_bottom(panel, 10);
    ProjectSearch *state = g_new0(ProjectSearch, 1);
    state->callback = callback;
    state->user_data = user_data;
    state->snapshots = g_ptr_array_new_with_free_func(snapshot_free);
    g_object_set_data_full(G_OBJECT(panel), state_key, state, state_free);
    g_signal_connect(panel, "destroy", G_CALLBACK(panel_destroyed), state);

    GtkWidget *heading = gtk_label_new("SEARCH WORKSPACE");
    gtk_widget_set_halign(heading, GTK_ALIGN_START);
    gtk_style_context_add_class(gtk_widget_get_style_context(heading), "devedit-explorer-heading");
    gtk_box_pack_start(GTK_BOX(panel), heading, FALSE, FALSE, 0);
    state->entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(state->entry), "Search workspace");
    gtk_entry_set_icon_from_icon_name(GTK_ENTRY(state->entry), GTK_ENTRY_ICON_PRIMARY, "edit-find-symbolic");
    gtk_box_pack_start(GTK_BOX(panel), state->entry, FALSE, FALSE, 0);
    GtkWidget *controls = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_pack_start(GTK_BOX(panel), controls, FALSE, FALSE, 0);
    state->case_button = gtk_toggle_button_new_with_label("Aa");
    gtk_widget_set_tooltip_text(state->case_button, "Match case");
    gtk_box_pack_start(GTK_BOX(controls), state->case_button, FALSE, FALSE, 0);
    state->regex_button = gtk_toggle_button_new_with_label(".*");
    gtk_widget_set_tooltip_text(state->regex_button, "Regular expression");
    gtk_box_pack_start(GTK_BOX(controls), state->regex_button, FALSE, FALSE, 0);
    g_signal_connect(state->regex_button, "toggled", G_CALLBACK(query_changed), panel);
    state->run_button = gtk_button_new_with_label("Search");
    gtk_box_pack_end(GTK_BOX(controls), state->run_button, FALSE, FALSE, 0);
    state->status = gtk_label_new(NULL);
    gtk_label_set_xalign(GTK_LABEL(state->status), 0.0f);
    gtk_label_set_line_wrap(GTK_LABEL(state->status), TRUE);
    gtk_box_pack_start(GTK_BOX(panel), state->status, FALSE, FALSE, 0);
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_box_pack_start(GTK_BOX(panel), scroll, TRUE, TRUE, 0);
    state->store = gtk_tree_store_new(N_COLUMNS, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_INT);
    state->tree = gtk_tree_view_new_with_model(GTK_TREE_MODEL(state->store));
    gtk_tree_view_set_headers_visible(GTK_TREE_VIEW(state->tree), FALSE);
    GtkCellRenderer *renderer = gtk_cell_renderer_text_new();
    g_object_set(renderer, "ellipsize", PANGO_ELLIPSIZE_END, NULL);
    GtkTreeViewColumn *column = gtk_tree_view_column_new_with_attributes("Result", renderer, "text", COL_LABEL, NULL);
    gtk_tree_view_column_set_expand(column, TRUE);
    gtk_tree_view_append_column(GTK_TREE_VIEW(state->tree), column);
    gtk_container_add(GTK_CONTAINER(scroll), state->tree);

    g_signal_connect(state->entry, "changed", G_CALLBACK(query_changed), panel);
    g_signal_connect(state->entry, "activate", G_CALLBACK(entry_activated), panel);
    g_signal_connect(state->case_button, "toggled", G_CALLBACK(query_changed), panel);
    g_signal_connect(state->run_button, "clicked", G_CALLBACK(run_clicked), panel);
    g_signal_connect(state->tree, "row-activated", G_CALLBACK(row_activated), panel);
    show_idle(state);
    return panel;
}

void devedit_project_search_set_root(GtkWidget *panel, const gchar *root)
{
    g_return_if_fail(GTK_IS_WIDGET(panel));
    ProjectSearch *state = get_state(panel);
    g_return_if_fail(state != NULL);
    g_autofree gchar *canonical = root != NULL && *root != 0
        ? g_canonicalize_filename(root, NULL) : NULL;
    if (canonical != NULL) {
        GStatBuf st;
        /* Keep search roots consistent with the workspace explorer and file
         * index: a symlink or non-directory cannot define a workspace. */
        if (g_lstat(canonical, &st) != 0 || !S_ISDIR(st.st_mode)) return;
    }
    if (g_strcmp0(state->root, canonical) == 0) return;
    cancel_search(state);
    g_free(state->root);
    state->root = g_steal_pointer(&canonical);
    query_changed(NULL, panel);
}

void devedit_project_search_set_snapshots(GtkWidget *panel,
                                         const DevEditProjectSearchSnapshot *snapshots,
                                         gsize count)
{
    g_return_if_fail(GTK_IS_WIDGET(panel));
    g_return_if_fail(snapshots != NULL || count == 0);
    ProjectSearch *state = get_state(panel);
    g_return_if_fail(state != NULL);
    GPtrArray *copies = g_ptr_array_new_with_free_func(snapshot_free);
    for (gsize i = 0; i < count; i++) {
        if (snapshots[i].path == NULL || *snapshots[i].path == 0 ||
            snapshots[i].text == NULL) continue;
        SearchSnapshot *copy = g_new0(SearchSnapshot, 1);
        copy->path = g_canonicalize_filename(snapshots[i].path, NULL);
        copy->text = g_strdup(snapshots[i].text);
        g_ptr_array_add(copies, copy);
    }
    g_ptr_array_unref(state->snapshots);
    state->snapshots = copies;
    /* Existing workers retain their immutable snapshot array until they finish. */
    query_changed(NULL, panel);
}

void devedit_project_search_focus(GtkWidget *panel)
{
    g_return_if_fail(GTK_IS_WIDGET(panel));
    ProjectSearch *state = get_state(panel);
    g_return_if_fail(state != NULL);
    gtk_widget_grab_focus(state->entry);
}
