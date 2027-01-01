#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif

#include "project_search.h"

#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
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
    gboolean result_cap_reached;
    gboolean scan_limit_reached;
    guint directories_skipped;
    guint files_skipped;
} SearchResults;

typedef struct {
    gchar *root;
    gchar *query;
    gchar *replacement;
    gboolean match_case;
    gboolean regex;
    GHashTable *open_paths;
    GMutex *open_paths_lock; /* borrowed from ProjectSearch; task holds panel alive */
    guint serial;
} ReplaceRequest;

typedef struct {
    guint occurrences;
    guint files_modified;
    guint open_files_skipped;
    guint files_skipped;
    gboolean scan_limit_reached;
    guint directories_skipped;
    GPtrArray *errors;
} ReplaceResults;

typedef struct {
    GtkWidget *entry;
    GtkWidget *replace_entry;
    GtkWidget *case_button;
    GtkWidget *regex_button;
    GtkWidget *run_button;
    GtkWidget *replace_button;
    GtkWidget *status;
    GtkWidget *tree;
    GtkTreeStore *store;
    gchar *root;
    GPtrArray *snapshots;
    GHashTable *open_paths;
    GMutex open_paths_lock;
    GCancellable *cancel;
    GCancellable *replace_cancel;
    guint timeout_id;
    guint serial;
    guint replace_serial;
    gboolean replacing;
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

static void replace_request_free(gpointer data)
{
    ReplaceRequest *request = data;
    g_free(request->root);
    g_free(request->query);
    g_free(request->replacement);
    if (request->open_paths != NULL) g_hash_table_unref(request->open_paths);
    g_free(request);
}

static void replace_results_free(gpointer data)
{
    ReplaceResults *results = data;
    if (results->errors != NULL) g_ptr_array_unref(results->errors);
    g_free(results);
}

static gint compare_names(gconstpointer a, gconstpointer b)
{
    return g_strcmp0(*(const gchar *const *)a, *(const gchar *const *)b);
}

static GRegex *build_query_regex(const gchar *query, gboolean match_case,
                                 gboolean regex, GError **error)
{
    if (regex)
        return g_regex_new(query, match_case ? 0 : G_REGEX_CASELESS, 0, error);
    g_autofree gchar *escaped = g_regex_escape_string(query, -1);
    return g_regex_new(escaped, match_case ? 0 : G_REGEX_CASELESS, 0, error);
}

static guint count_regex_matches(GRegex *regex, const gchar *text)
{
    guint count = 0;
    g_autoptr(GMatchInfo) minfo = NULL;
    if (g_regex_match(regex, text, 0, &minfo)) {
        do {
            count++;
        } while (g_match_info_next(minfo, NULL));
    }
    return count;
}

static gchar *escape_literal_replacement(const gchar *replacement)
{
    GString *escaped = g_string_new(NULL);
    for (const gchar *p = replacement; *p != 0; p++) {
        if (*p == '\\') g_string_append_c(escaped, '\\');
        g_string_append_c(escaped, *p);
    }
    return g_string_free(escaped, FALSE);
}

gchar *devedit_project_replace_text(const gchar *text, const gchar *query,
                                    const gchar *replacement, gboolean match_case,
                                    gboolean regex, guint *count, GError **error)
{
    g_return_val_if_fail(text != NULL, NULL);
    g_return_val_if_fail(query != NULL, NULL);
    g_return_val_if_fail(replacement != NULL, NULL);
    g_autoptr(GError) local_error = NULL;
    g_autoptr(GRegex) compiled = build_query_regex(query, match_case, regex,
                                                   &local_error);
    if (compiled == NULL) {
        if (error != NULL) *error = g_steal_pointer(&local_error);
        return NULL;
    }
    g_autofree gchar *repl = regex ? g_strdup(replacement)
                                   : escape_literal_replacement(replacement);
    guint replacements = count_regex_matches(compiled, text);
    g_autoptr(GError) replace_error = NULL;
    gchar *result = g_regex_replace(compiled, text, -1, 0, repl, 0, &replace_error);
    if (result == NULL) {
        if (error != NULL) *error = g_steal_pointer(&replace_error);
        return NULL;
    }
    if (count != NULL) *count = replacements;
    return result;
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
static gboolean stat_same_file(const struct stat *a, const struct stat *b);

static void search_file(const gchar *path, const gchar *needle, gboolean match_case,
                        GRegex *regex, SearchResults *results, GCancellable *cancel)
{
    int fd = g_open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0);
    if (fd < 0) {
        if (!g_cancellable_is_cancelled(cancel)) results->files_skipped++;
        return;
    }
    struct stat before = {0};
    if (fstat(fd, &before) != 0 || !S_ISREG(before.st_mode) ||
        before.st_size < 0 || (guint64)before.st_size > SEARCH_MAX_FILE_BYTES) {
        close(fd);
        if (!g_cancellable_is_cancelled(cancel)) results->files_skipped++;
        return;
    }

    g_autoptr(GByteArray) bytes = g_byte_array_new();
    guint8 chunk[8192];
    gboolean skipped = FALSE;
    for (;;) {
        if (g_cancellable_is_cancelled(cancel)) break;
        ssize_t count = read(fd, chunk, sizeof chunk);
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) { skipped = TRUE; break; }
        if (count == 0) break;
        if ((gsize)count > SEARCH_MAX_FILE_BYTES - bytes->len) {
            skipped = TRUE;
            break;
        }
        g_byte_array_append(bytes, chunk, (guint)count);
    }
    struct stat after = {0}, path_after = {0};
    if (!g_cancellable_is_cancelled(cancel) &&
        (fstat(fd, &after) != 0 || lstat(path, &path_after) != 0 ||
         !stat_same_file(&before, &after) || !stat_same_file(&before, &path_after)))
        skipped = TRUE;
    close(fd);
    if (g_cancellable_is_cancelled(cancel)) return;
    if (skipped || (bytes->len > 0 &&
        (memchr(bytes->data, '\0', bytes->len) != NULL ||
         !g_utf8_validate((const gchar *)bytes->data, (gssize)bytes->len, NULL)))) {
        results->files_skipped++;
        return;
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
        results->scan_limit_reached = TRUE;
        return;
    }
    g_autoptr(GDir) directory = g_dir_open(dir, 0, NULL);
    if (directory == NULL) {
        if (!g_cancellable_is_cancelled(cancel)) results->directories_skipped++;
        return;
    }
    g_autoptr(GPtrArray) names = g_ptr_array_new_with_free_func(g_free);
    const gchar *name;
    while ((name = g_dir_read_name(directory)) != NULL) {
        if (g_cancellable_is_cancelled(cancel)) return;
        if (results->entries >= SEARCH_MAX_ENTRIES) {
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

/* Open documents use realpath-resolved names; workspace roots may have a
 * symlinked ancestor even when the selected root itself is not a symlink. */
static gchar *canonical_existing_path(const gchar *path)
{
    char *resolved = realpath(path, NULL);
    if (resolved != NULL) {
        gchar *copy = g_strdup(resolved);
        free(resolved);
        return copy;
    }
    return g_canonicalize_filename(path, NULL);
}

/* Keep snapshot paths under the lexical workspace root used by the
 * explorer, while resolving both sides to compare through symlinked parents. */
static gchar *snapshot_path_for_root(const gchar *root, const gchar *path)
{
    g_autofree gchar *real_path = canonical_existing_path(path);
    if (root == NULL) return g_steal_pointer(&real_path);
    g_autofree gchar *real_root = canonical_existing_path(root);
    GFile *root_file = g_file_new_for_path(real_root);
    GFile *path_file = g_file_new_for_path(real_path);
    gchar *relative = g_file_get_relative_path(root_file, path_file);
    g_object_unref(root_file);
    g_object_unref(path_file);
    if (relative == NULL) return g_steal_pointer(&real_path);
    gchar *mapped = g_build_filename(root, relative, NULL);
    g_free(relative);
    return mapped;
}

static gboolean stat_same_file(const struct stat *a, const struct stat *b)
{
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino &&
           a->st_size == b->st_size && a->st_mtime == b->st_mtime &&
           a->st_mtim.tv_nsec == b->st_mtim.tv_nsec &&
           a->st_ctime == b->st_ctime &&
           a->st_ctim.tv_nsec == b->st_ctim.tv_nsec;
}

static gboolean replace_file_with_regex(const gchar *path, GRegex *regex,
                                        const gchar *repl, guint *count,
                                        gboolean *skipped, GError **error)
{
    if (count != NULL) *count = 0;
    if (skipped != NULL) *skipped = FALSE;
    int fd = g_open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0);
    if (fd < 0) {
        if (skipped != NULL) *skipped = TRUE;
        return FALSE;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) ||
        (guint64)st.st_size > SEARCH_MAX_FILE_BYTES || st.st_size == 0) {
        close(fd);
        if (skipped != NULL) *skipped = TRUE;
        return FALSE;
    }
    g_autoptr(GByteArray) bytes = g_byte_array_new();
    guint8 chunk[8192];
    for (;;) {
        gssize n = read(fd, chunk, sizeof chunk);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) {
            close(fd);
            if (skipped != NULL) *skipped = TRUE;
            return FALSE;
        }
        if (n == 0) break;
        if ((gsize)n > SEARCH_MAX_FILE_BYTES - bytes->len) {
            close(fd);
            if (skipped != NULL) *skipped = TRUE;
            return FALSE;
        }
        g_byte_array_append(bytes, chunk, (guint)n);
    }
    close(fd);
    if (memchr(bytes->data, 0, bytes->len) != NULL ||
        !g_utf8_validate((const gchar *)bytes->data, bytes->len, NULL)) {
        if (skipped != NULL) *skipped = TRUE;
        return FALSE;
    }
    g_autofree gchar *text = g_strndup((const gchar *)bytes->data, bytes->len);
    guint matches = count_regex_matches(regex, text);
    if (matches == 0) return FALSE;
    g_autoptr(GError) replace_error = NULL;
    g_autofree gchar *new_text = g_regex_replace(regex, text, -1, 0, repl, 0,
                                                 &replace_error);
    if (new_text == NULL) {
        if (error != NULL) *error = g_steal_pointer(&replace_error);
        return FALSE;
    }
    g_autofree gchar *dir = g_path_get_dirname(path);
    g_autofree gchar *tmpl = g_build_filename(dir, ".devedit-replace-XXXXXX", NULL);
    int tmpfd = g_mkstemp(tmpl);
    if (tmpfd < 0) {
        if (error != NULL)
            g_set_error(error, G_IO_ERROR, g_io_error_from_errno(errno),
                        "Cannot create temporary file for %s", path);
        return FALSE;
    }
    gboolean ok = TRUE;
    gsize written = 0;
    gsize total = strlen(new_text);
    while (written < total) {
        gssize n = write(tmpfd, new_text + written, total - written);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { ok = FALSE; break; }
        written += (gsize)n;
    }
    if (ok && (st.st_uid != geteuid() || st.st_gid != getegid()) &&
        fchown(tmpfd, st.st_uid, st.st_gid) != 0) {
        gint saved_errno = errno;
        struct stat temp_st = {0};
        /* A setgid parent directory can make the temporary file inherit the
         * target's non-primary group already. EPERM is harmless only when
         * the temporary file has the exact original ownership. */
        if (saved_errno != EPERM || fstat(tmpfd, &temp_st) != 0 ||
            temp_st.st_uid != st.st_uid || temp_st.st_gid != st.st_gid) {
            close(tmpfd);
            g_unlink(tmpl);
            if (error != NULL)
                g_set_error(error, G_IO_ERROR, g_io_error_from_errno(saved_errno),
                            "Cannot preserve ownership of %s: %s",
                            path, g_strerror(saved_errno));
            return FALSE;
        }
    }
    if (ok && fchmod(tmpfd, st.st_mode & 07777) != 0) ok = FALSE;
    if (ok && fsync(tmpfd) != 0) ok = FALSE;
    if (close(tmpfd) != 0) ok = FALSE;
    struct stat st2;
    gboolean race_changed = g_lstat(path, &st2) != 0 || !stat_same_file(&st, &st2);
    if (race_changed && skipped != NULL) *skipped = TRUE;
    if (!ok || race_changed || g_rename(tmpl, path) != 0) {
        g_unlink(tmpl);
        if (error != NULL && !race_changed)
            g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED,
                        "Cannot write %s; file left unchanged", path);
        return FALSE;
    }
    if (count != NULL) *count = matches;
    return TRUE;
}

gboolean devedit_project_replace_file(const gchar *path, const gchar *query,
                                      const gchar *replacement, gboolean match_case,
                                      gboolean regex, guint *count,
                                      gboolean *skipped, GError **error)
{
    g_return_val_if_fail(path != NULL, FALSE);
    g_return_val_if_fail(query != NULL, FALSE);
    g_return_val_if_fail(replacement != NULL, FALSE);
    g_autoptr(GError) local_error = NULL;
    g_autoptr(GRegex) compiled = build_query_regex(query, match_case, regex,
                                                   &local_error);
    if (compiled == NULL) {
        if (error != NULL) *error = g_steal_pointer(&local_error);
        return FALSE;
    }
    g_autofree gchar *repl = regex ? g_strdup(replacement)
                                   : escape_literal_replacement(replacement);
    return replace_file_with_regex(path, compiled, repl, count, skipped, error);
}

static void replace_file(const gchar *path, GRegex *regex, const gchar *repl,
                         GHashTable *open_paths, GMutex *open_paths_lock,
                         ReplaceResults *results, GCancellable *cancel)
{
    (void)cancel;
    /* Keep the open-path set stable through the atomic rewrite. Opening or
     * closing a tab updates this set on the UI thread under the same lock. */
    g_mutex_lock(open_paths_lock);
    g_autofree gchar *canonical = canonical_existing_path(path);
    if (g_hash_table_contains(open_paths, canonical)) {
        g_mutex_unlock(open_paths_lock);
        results->open_files_skipped++;
        return;
    }
    guint count = 0;
    gboolean skipped = FALSE;
    g_autoptr(GError) error = NULL;
    gboolean replaced = replace_file_with_regex(path, regex, repl, &count,
                                                  &skipped, &error);
    g_mutex_unlock(open_paths_lock);
    if (replaced) {
        results->files_modified++;
        results->occurrences += count;
    } else if (error != NULL) {
        g_ptr_array_add(results->errors,
                        g_strdup_printf("%s: %s", path, error->message));
    } else if (skipped) {
        results->files_skipped++;
    }
}

static void replace_directory(const gchar *dir, guint depth, GRegex *regex,
                              const gchar *repl, GHashTable *open_paths,
                              GMutex *open_paths_lock, ReplaceResults *results,
                              GCancellable *cancel, guint *entries)
{
    if (g_cancellable_is_cancelled(cancel)) return;
    if (depth >= SEARCH_MAX_DEPTH) {
        results->scan_limit_reached = TRUE;
        return;
    }
    g_autoptr(GDir) directory = g_dir_open(dir, 0, NULL);
    if (directory == NULL) {
        if (!g_cancellable_is_cancelled(cancel)) results->directories_skipped++;
        return;
    }
    g_autoptr(GPtrArray) names = g_ptr_array_new_with_free_func(g_free);
    const gchar *name;
    while ((name = g_dir_read_name(directory)) != NULL) {
        if (g_cancellable_is_cancelled(cancel)) return;
        if (*entries >= SEARCH_MAX_ENTRIES) {
            results->scan_limit_reached = TRUE;
            break;
        }
        (*entries)++;
        if (name[0] == '.' || g_str_equal(name, "node_modules")) continue;
        g_ptr_array_add(names, g_strdup(name));
    }
    g_ptr_array_sort(names, compare_names);
    for (guint i = 0; i < names->len && !g_cancellable_is_cancelled(cancel); i++) {
        g_autofree gchar *path = g_build_filename(dir, g_ptr_array_index(names, i), NULL);
        if (g_file_test(path, G_FILE_TEST_IS_SYMLINK)) continue;
        if (g_file_test(path, G_FILE_TEST_IS_DIR))
            replace_directory(path, depth + 1, regex, repl, open_paths,
                              open_paths_lock, results, cancel, entries);
        else if (g_file_test(path, G_FILE_TEST_IS_REGULAR))
            replace_file(path, regex, repl, open_paths, open_paths_lock,
                         results, cancel);
    }
}

static void replace_worker(GTask *task, gpointer source, gpointer task_data,
                           GCancellable *cancel)
{
    (void)source;
    ReplaceRequest *request = task_data;
    ReplaceResults *results = g_new0(ReplaceResults, 1);
    results->errors = g_ptr_array_new_with_free_func(g_free);
    g_autoptr(GError) error = NULL;
    g_autoptr(GRegex) regex = build_query_regex(request->query, request->match_case,
                                                request->regex, &error);
    if (regex == NULL) {
        g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                                "Invalid regular expression: %s", error->message);
        g_ptr_array_unref(results->errors);
        g_free(results);
        return;
    }
    g_autofree gchar *repl = request->regex ? g_strdup(request->replacement)
                                            : escape_literal_replacement(request->replacement);
    guint entries = 0;
    replace_directory(request->root, 0, regex, repl, request->open_paths,
                      request->open_paths_lock, results, cancel, &entries);
    g_task_return_pointer(task, results, replace_results_free);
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
    if (results->files_skipped > 0) {
        guint n = results->files_skipped;
        g_autofree gchar *partial = g_strdup_printf(
            "%s; %u file%s skipped", summary, n, n == 1 ? "" : "s");
        g_free(g_steal_pointer(&summary));
        summary = g_steal_pointer(&partial);
    }
    if (results->directories_skipped > 0) {
        guint n = results->directories_skipped;
        g_autofree gchar *partial = g_strdup_printf(
            "%s; %u director%s could not be scanned",
            summary, n, n == 1 ? "y" : "ies");
        g_free(g_steal_pointer(&summary));
        summary = g_steal_pointer(&partial);
    }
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

static void replace_finished(GObject *source, GAsyncResult *result, gpointer data)
{
    (void)data;
    GtkWidget *panel = GTK_WIDGET(source);
    ProjectSearch *state = get_state(panel);
    ReplaceRequest *request = g_task_get_task_data(G_TASK(result));
    g_autoptr(GError) error = NULL;
    ReplaceResults *results = g_task_propagate_pointer(G_TASK(result), &error);
    if (state->destroyed || request->serial != state->replace_serial) {
        if (results != NULL) replace_results_free(results);
        return;
    }
    state->replacing = FALSE;
    g_clear_object(&state->replace_cancel);
    gtk_button_set_label(GTK_BUTTON(state->replace_button), "Replace All");
    gtk_widget_set_sensitive(state->replace_button, TRUE);
    if (results == NULL) {
        gtk_label_set_text(GTK_LABEL(state->status),
                           error != NULL ? error->message : "Replace stopped");
        return;
    }
    g_autofree gchar *summary = NULL;
    if (results->files_modified == 0) {
        if (results->open_files_skipped > 0 && results->files_skipped > 0)
            summary = g_strdup("No files changed; open documents and other files were skipped");
        else if (results->open_files_skipped > 0)
            summary = g_strdup("No files changed; open documents were skipped");
        else if (results->files_skipped > 0)
            summary = g_strdup("No files changed; other files were skipped");
        else
            summary = g_strdup("No matches to replace");
    } else {
        GString *message = g_string_new(NULL);
        g_string_append_printf(message, "Replaced %u occurrence(s) in %u file(s)",
                               results->occurrences, results->files_modified);
        if (results->open_files_skipped > 0)
            g_string_append(message, "; open documents skipped");
        if (results->files_skipped > 0)
            g_string_append(message, "; other files skipped");
        summary = g_string_free(message, FALSE);
    }
    if (results->scan_limit_reached) {
        g_autofree gchar *limited = g_strdup_printf(
            "%s; workspace scan limit reached", summary);
        g_free(g_steal_pointer(&summary));
        summary = g_steal_pointer(&limited);
    }
    if (results->directories_skipped > 0) {
        guint n = results->directories_skipped;
        g_autofree gchar *partial = g_strdup_printf(
            "%s; %u director%s could not be scanned",
            summary, n, n == 1 ? "y" : "ies");
        g_free(g_steal_pointer(&summary));
        summary = g_steal_pointer(&partial);
    }
    if (results->errors->len > 0) {
        g_autofree gchar *with_errors = g_strdup_printf(
            "%s (%u file(s) failed)", summary, results->errors->len);
        gtk_label_set_text(GTK_LABEL(state->status), with_errors);
    } else {
        gtk_label_set_text(GTK_LABEL(state->status), summary);
    }
    replace_results_free(results);
    query_changed(NULL, panel);
}

static void start_replace(GtkWidget *panel)
{
    ProjectSearch *state = get_state(panel);
    const gchar *query = gtk_entry_get_text(GTK_ENTRY(state->entry));
    const gchar *replacement = gtk_entry_get_text(GTK_ENTRY(state->replace_entry));
    if (state->root == NULL || *query == 0) {
        gtk_label_set_text(GTK_LABEL(state->status),
                           state->root != NULL ? "Enter a search term"
                                               : "Open a folder to search");
        return;
    }
    g_autoptr(GError) error = NULL;
    g_autoptr(GRegex) probe = build_query_regex(query,
        gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(state->case_button)),
        gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(state->regex_button)),
        &error);
    if (probe == NULL) {
        gtk_label_set_text(GTK_LABEL(state->status), error->message);
        return;
    }
    ReplaceRequest *request = g_new0(ReplaceRequest, 1);
    request->root = g_strdup(state->root);
    request->query = g_strdup(query);
    request->replacement = g_strdup(replacement);
    request->match_case = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(state->case_button));
    request->regex = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(state->regex_button));
    request->open_paths = g_hash_table_ref(state->open_paths);
    request->open_paths_lock = &state->open_paths_lock;
    request->serial = ++state->replace_serial;
    state->replace_cancel = g_cancellable_new();
    state->replacing = TRUE;
    gtk_button_set_label(GTK_BUTTON(state->replace_button), "Cancel");
    gtk_label_set_text(GTK_LABEL(state->status), "Replacing…");
    GTask *task = g_task_new(panel, state->replace_cancel, replace_finished, NULL);
    g_task_set_task_data(task, request, replace_request_free);
    g_task_run_in_thread(task, replace_worker);
    g_object_unref(task);
}

static void replace_clicked(GtkButton *button, gpointer data)
{
    (void)button;
    GtkWidget *panel = GTK_WIDGET(data);
    ProjectSearch *state = get_state(panel);
    if (state->replacing) {
        state->replace_serial++;
        if (state->replace_cancel != NULL) g_cancellable_cancel(state->replace_cancel);
        state->replacing = FALSE;
        g_clear_object(&state->replace_cancel);
        gtk_button_set_label(GTK_BUTTON(state->replace_button), "Replace All");
        show_idle(state);
        return;
    }
    const gchar *query = gtk_entry_get_text(GTK_ENTRY(state->entry));
    const gchar *replacement = gtk_entry_get_text(GTK_ENTRY(state->replace_entry));
    if (state->root == NULL || *query == 0) {
        show_idle(state);
        return;
    }
    GtkWidget *toplevel = gtk_widget_get_toplevel(panel);
    GtkWidget *dialog = gtk_message_dialog_new(
        GTK_WINDOW(toplevel), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        GTK_MESSAGE_WARNING, GTK_BUTTONS_YES_NO,
        "Replace all matches of \u201C%s\u201D with \u201C%s\u201D?", query, replacement);
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog),
        "Files in the workspace are rewritten atomically. Open documents and "
        "files changed externally are skipped.");
    gint response = gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
    if (response == GTK_RESPONSE_YES) start_replace(panel);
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
    state->replace_serial++;
    if (state->replace_cancel != NULL) g_cancellable_cancel(state->replace_cancel);
}

static void state_free(gpointer data)
{
    ProjectSearch *state = data;
    g_free(state->root);
    g_ptr_array_unref(state->snapshots);
    if (state->open_paths != NULL) g_hash_table_unref(state->open_paths);
    g_mutex_clear(&state->open_paths_lock);
    g_clear_object(&state->cancel);
    g_clear_object(&state->replace_cancel);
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
    state->open_paths = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    g_mutex_init(&state->open_paths_lock);
    g_object_set_data_full(G_OBJECT(panel), state_key, state, state_free);
    g_signal_connect(panel, "destroy", G_CALLBACK(panel_destroyed), state);

    GtkWidget *heading = gtk_label_new("SEARCH WORKSPACE");
    gtk_widget_set_halign(heading, GTK_ALIGN_START);
    gtk_style_context_add_class(gtk_widget_get_style_context(heading), "devedit-explorer-heading");
    gtk_box_pack_start(GTK_BOX(panel), heading, FALSE, FALSE, 0);
    state->entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(state->entry), "Search workspace");
    atk_object_set_name(gtk_widget_get_accessible(state->entry), "Search workspace files");
    gtk_widget_set_tooltip_text(state->entry, "Search file names and contents in the open workspace");
    gtk_entry_set_icon_from_icon_name(GTK_ENTRY(state->entry), GTK_ENTRY_ICON_PRIMARY, "edit-find-symbolic");
    gtk_box_pack_start(GTK_BOX(panel), state->entry, FALSE, FALSE, 0);
    GtkWidget *replace_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_pack_start(GTK_BOX(panel), replace_row, FALSE, FALSE, 0);
    state->replace_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(state->replace_entry), "Replace with");
    atk_object_set_name(gtk_widget_get_accessible(state->replace_entry), "Replace with text");
    gtk_widget_set_tooltip_text(state->replace_entry, "Text to insert for each match");
    gtk_box_pack_start(GTK_BOX(replace_row), state->replace_entry, TRUE, TRUE, 0);
    state->replace_button = gtk_button_new_with_label("Replace All");
    gtk_widget_set_tooltip_text(state->replace_button,
        "Replace all matches in workspace files (open documents are skipped)");
    atk_object_set_name(gtk_widget_get_accessible(state->replace_button),
                        "Replace all matches in workspace files");
    gtk_box_pack_end(GTK_BOX(replace_row), state->replace_button, FALSE, FALSE, 0);
    g_signal_connect(state->replace_button, "clicked", G_CALLBACK(replace_clicked), panel);
    g_signal_connect(state->replace_entry, "activate", G_CALLBACK(replace_clicked), panel);
    GtkWidget *controls = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_pack_start(GTK_BOX(panel), controls, FALSE, FALSE, 0);
    state->case_button = gtk_toggle_button_new_with_label("Aa");
    gtk_widget_set_tooltip_text(state->case_button, "Match case");
    atk_object_set_name(gtk_widget_get_accessible(state->case_button), "Match case");
    gtk_box_pack_start(GTK_BOX(controls), state->case_button, FALSE, FALSE, 0);
    state->regex_button = gtk_toggle_button_new_with_label(".*");
    gtk_widget_set_tooltip_text(state->regex_button, "Regular expression");
    atk_object_set_name(gtk_widget_get_accessible(state->regex_button), "Use regular expressions");
    gtk_box_pack_start(GTK_BOX(controls), state->regex_button, FALSE, FALSE, 0);
    g_signal_connect(state->regex_button, "toggled", G_CALLBACK(query_changed), panel);
    state->run_button = gtk_button_new_with_label("Search");
    gtk_widget_set_tooltip_text(state->run_button, "Search the open workspace");
    atk_object_set_name(gtk_widget_get_accessible(state->run_button), "Search workspace");
    gtk_box_pack_end(GTK_BOX(controls), state->run_button, FALSE, FALSE, 0);
    state->status = gtk_label_new(NULL);
    atk_object_set_name(gtk_widget_get_accessible(state->status), "Workspace search status");
    gtk_label_set_xalign(GTK_LABEL(state->status), 0.0f);
    gtk_label_set_line_wrap(GTK_LABEL(state->status), TRUE);
    gtk_box_pack_start(GTK_BOX(panel), state->status, FALSE, FALSE, 0);
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_box_pack_start(GTK_BOX(panel), scroll, TRUE, TRUE, 0);
    state->store = gtk_tree_store_new(N_COLUMNS, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_INT);
    state->tree = gtk_tree_view_new_with_model(GTK_TREE_MODEL(state->store));
    atk_object_set_name(gtk_widget_get_accessible(state->tree), "Workspace search results");
    gtk_widget_set_tooltip_text(state->tree, "Select a result to open its file");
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
        copy->path = snapshot_path_for_root(state->root, snapshots[i].path);
        copy->text = g_strdup(snapshots[i].text);
        g_ptr_array_add(copies, copy);
    }
    g_ptr_array_unref(state->snapshots);
    state->snapshots = copies;
    /* Existing workers retain their immutable snapshot array until they finish. */
    query_changed(NULL, panel);
}

void devedit_project_search_set_open_paths(GtkWidget *panel,
                                          const gchar *const *paths, gsize count)
{
    g_return_if_fail(GTK_IS_WIDGET(panel));
    ProjectSearch *state = get_state(panel);
    g_return_if_fail(state != NULL);
    g_mutex_lock(&state->open_paths_lock);
    g_hash_table_remove_all(state->open_paths);
    for (gsize i = 0; i < count; i++) {
        if (paths[i] == NULL || *paths[i] == 0) continue;
        g_hash_table_add(state->open_paths, canonical_existing_path(paths[i]));
    }
    g_mutex_unlock(&state->open_paths_lock);
}

void devedit_project_search_focus(GtkWidget *panel)
{
    g_return_if_fail(GTK_IS_WIDGET(panel));
    ProjectSearch *state = get_state(panel);
    g_return_if_fail(state != NULL);
    gtk_widget_grab_focus(state->entry);
}
