/* DevEdit 0.8.0 — native GTK code editor
 * C11, GTK 3 and GtkSourceView 4. Local workspaces and preferences.
 * Zero telemetry. Apache-2.0 license. Original authors: Qwen and DeepSeek.
 *
 * Build with:
 *   meson setup build
 *   meson compile -C build
 *   meson test -C build --print-errorlogs
 */

#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <glib.h>
#include <glib/gstdio.h>
#include <gio/gio.h>
#include <gio/gfiledescriptorbased.h>
#include <gio/gunixoutputstream.h>

#include <gtk/gtk.h>
#include <gtksourceview/gtksource.h>

#include "workspace.h"
#include "appearance.h"
#include "edit_commands.h"
#include "project_search.h"
#include "file_index.h"
#include "document_text.h"
#include "bookmarks.h"
#include "completion.h"
#include "minimap.h"
#include "rectsel.h"
#include "multicur.h"
#include "sticky.h"
#include "recovery.h"
#include "rainbow.h"
#include "fuzzy.h"
#include "mru.h"
#include "config.h"

#define DEVEDIT_MAX_FILE_SIZE ((gsize)50u * 1024u * 1024u)
#define DEVEDIT_HUGE_SIZE     ((gsize)5u * 1024u * 1024u)
#define DEVEDIT_LONG_LINE     ((gsize)10000u)
#define DEVEDIT_READ_CHUNK    65536u
#define N_THEMES              6
#define MAX_RECENT            12
#define MAX_SESSION           64
#define SESSION_PIN           1
#define SESSION_READONLY      2
#define QOPEN_MAX             1500u

#define DEVEDIT_ERROR (devedit_error_quark())
enum {
    DEV_ERR_NOT_REGULAR = 1,
    DEV_ERR_TOO_LARGE,
    DEV_ERR_BINARY,
    DEV_ERR_ENCODING,
    DEV_ERR_EXTERNAL_CHANGE,
    DEV_ERR_HARDLINK
};
enum { ENC_UTF8 = 0, ENC_UTF16LE, ENC_UTF16BE };
enum { NL_LF = 0, NL_CRLF, NL_CR };
#define RESP_SAVE    1
#define RESP_DISCARD 2

static GQuark devedit_error_quark(void)
{
    return g_quark_from_static_string("devedit-error");
}

static guint32 g_default_mode = 0644u;

static void set_errno_error(GError **error, int e, const char *what, const char *path)
{
    g_set_error(error, G_IO_ERROR, g_io_error_from_errno(e),
                "%s: %s (%s)", what, g_strerror(e), path);
}

typedef struct {
    GBytes *text;
    gint encoding;
    gboolean bom;
    gint newline;
    gboolean mixed_newline;
    guint64 mtime_sec, mtime_nsec, size;
    guint32 mode;
    guint64 nlink;
    gsize max_line_bytes;
    gboolean huge;
} LoadResult;

static void load_result_free(LoadResult *r)
{
    if (r == NULL) return;
    g_bytes_unref(r->text);
    g_free(r);
}
G_DEFINE_AUTOPTR_CLEANUP_FUNC(LoadResult, load_result_free)

typedef struct {
    char *path;
    char *text;
    gsize text_len;
    gint encoding;
    gboolean bom;
    gint newline;
    gboolean check_mtime;
    guint64 mtime_sec, mtime_nsec, fsize;
    gboolean allow_hardlink;
    gboolean backup;
    guint32 new_mode;
} SaveRequest;

static void save_request_free(SaveRequest *r)
{
    if (r == NULL) return;
    g_free(r->path);
    g_free(r->text);
    g_free(r);
}

typedef struct {
    guint64 mtime_sec, mtime_nsec, fsize;
    guint32 mode;
    guint64 nlink;
} SaveResult;

static gchar *resolve_path(const char *path, GError **error)
{
    if (path == NULL || path[0] == 0) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "%s", "Empty path");
        return NULL;
    }
    char *rp = realpath(path, NULL);
    if (rp != NULL) {
        gchar *ret = g_strdup(rp);
        free(rp);
        return ret;
    }
    int e = errno;
    if (e != ENOENT) {
        set_errno_error(error, e, "Cannot resolve path", path);
        return NULL;
    }
    g_autofree gchar *dir = g_path_get_dirname(path);
    g_autofree gchar *base = g_path_get_basename(path);
    char *rd = realpath(dir, NULL);
    if (rd == NULL) {
        set_errno_error(error, errno, "Cannot resolve parent directory", dir);
        return NULL;
    }
    gchar *ret = g_build_filename(rd, base, NULL);
    free(rd);
    return ret;
}

static guint64 stat_sec(const struct stat *st)
{
    return st->st_mtim.tv_sec >= 0 ? (guint64)st->st_mtim.tv_sec : 0u;
}

static void load_thread(GTask *task, gpointer source, gpointer task_data,
                        GCancellable *cancellable)
{
    (void)source;
    const char *path = task_data;
    GError *err = NULL;
    int fd = -1;
    GByteArray *raw = NULL, *norm = NULL;
    gchar *conv = NULL;
    struct stat st = {0};

    fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) { set_errno_error(&err, errno, "Cannot open", path); goto fail; }
    if (fstat(fd, &st) != 0) { set_errno_error(&err, errno, "Cannot stat", path); goto fail; }
    if (!S_ISREG(st.st_mode)) {
        g_set_error(&err, DEVEDIT_ERROR, DEV_ERR_NOT_REGULAR,
                    "Not a regular file (FIFO, device or socket refused): %s", path);
        goto fail;
    }
    if (st.st_size < 0 || (guint64)st.st_size > (guint64)DEVEDIT_MAX_FILE_SIZE) {
        g_set_error(&err, DEVEDIT_ERROR, DEV_ERR_TOO_LARGE,
                    "File is larger than the 50 MB limit: %s", path);
        goto fail;
    }

    raw = g_byte_array_new();
    {
        guint8 buf[DEVEDIT_READ_CHUNK];
        for (;;) {
            if (g_cancellable_set_error_if_cancelled(cancellable, &err)) goto fail;
            ssize_t n = read(fd, buf, sizeof buf);
            if (n < 0) {
                if (errno == EINTR) continue;
                set_errno_error(&err, errno, "Cannot read", path);
                goto fail;
            }
            if (n == 0) break;
            if ((gsize)n > DEVEDIT_MAX_FILE_SIZE - (gsize)raw->len) {
                g_set_error(&err, DEVEDIT_ERROR, DEV_ERR_TOO_LARGE,
                            "File exceeds the 50 MB limit while reading: %s", path);
                goto fail;
            }
            g_byte_array_append(raw, buf, (guint)n);
        }
    }
    if (close(fd) != 0) {
        set_errno_error(&err, errno, "Cannot close after reading", path);
        fd = -1;
        goto fail;
    }
    fd = -1;

    const guint8 *body = raw->data;
    gsize body_len = raw->len;
    gint encoding = ENC_UTF8;
    gboolean bom = FALSE;

    if (body_len >= 3 && body[0] == 0xEF && body[1] == 0xBB && body[2] == 0xBF) {
        bom = TRUE; body += 3; body_len -= 3;
    } else if (body_len >= 2 && body[0] == 0xFF && body[1] == 0xFE) {
        encoding = ENC_UTF16LE; bom = TRUE;
    } else if (body_len >= 2 && body[0] == 0xFE && body[1] == 0xFF) {
        encoding = ENC_UTF16BE; bom = TRUE;
    }

    if (encoding != ENC_UTF8) {
        gsize conv_len = 0;
        conv = g_convert((const gchar *)raw->data + 2, (gssize)(raw->len - 2),
                         "UTF-8",
                         encoding == ENC_UTF16LE ? "UTF-16LE" : "UTF-16BE",
                         NULL, &conv_len, &err);
        if (conv == NULL) goto fail;
        body = (const guint8 *)conv;
        body_len = conv_len;
    }

    if (body_len > 0) {
        if (memchr(body, 0, body_len) != NULL) {
            g_set_error(&err, DEVEDIT_ERROR, DEV_ERR_BINARY,
                        "Binary file (contains NUL bytes), refused: %s", path);
            goto fail;
        }
        if (encoding == ENC_UTF8 &&
            !g_utf8_validate((const gchar *)body, (gssize)body_len, NULL)) {
            g_set_error(&err, DEVEDIT_ERROR, DEV_ERR_ENCODING,
                        "Not valid UTF-8; refused to avoid lossy decoding: %s", path);
            goto fail;
        }
    }

    norm = g_byte_array_new();
    gint newline = NL_LF;
    gboolean seen = FALSE, mixed = FALSE;
    gsize maxline = 0, cur = 0, i = 0;
    while (i < body_len) {
        gsize j = i;
        while (j < body_len && body[j] != '\r' && body[j] != '\n') j++;
        if (j > i) {
            g_byte_array_append(norm, body + i, (guint)(j - i));
            cur += (j - i);
            if (cur > maxline) maxline = cur;
        }
        if (j >= body_len) break;
        gint style;
        gsize adv;
        if (body[j] == '\r') {
            gboolean crlf = (j + 1 < body_len && body[j + 1] == '\n');
            style = crlf ? NL_CRLF : NL_CR;
            adv = crlf ? 2u : 1u;
        } else { style = NL_LF; adv = 1u; }
        if (!seen) { newline = style; seen = TRUE; }
        else if (style != newline) mixed = TRUE;
        g_byte_array_append(norm, (const guint8 *)"\n", 1);
        cur = 0;
        i = j + adv;
    }

    {
        LoadResult *res = g_new0(LoadResult, 1);
        res->text = g_byte_array_free_to_bytes(norm);
        norm = NULL;
        res->encoding = encoding;
        res->bom = bom;
        res->newline = newline;
        res->mixed_newline = mixed;
        res->mtime_sec = stat_sec(&st);
        res->mtime_nsec = (guint64)st.st_mtim.tv_nsec;
        res->size = (guint64)st.st_size;
        res->mode = (guint32)(st.st_mode & 07777u);
        res->nlink = (guint64)st.st_nlink;
        res->max_line_bytes = maxline;
        res->huge = ((guint64)st.st_size > (guint64)DEVEDIT_HUGE_SIZE ||
                     maxline > DEVEDIT_LONG_LINE);
        g_clear_pointer(&raw, g_byte_array_unref);
        g_free(conv);
        g_task_return_pointer(task, res, (GDestroyNotify)load_result_free);
        return;
    }

fail:
    if (fd >= 0) close(fd);
    g_clear_pointer(&raw, g_byte_array_unref);
    g_clear_pointer(&norm, g_byte_array_unref);
    g_free(conv);
    g_task_return_error(task, err);
}

static void append_with_newline(GByteArray *dst, const char *text, gsize len, gint nl)
{
    const guint8 *seq = (const guint8 *)"\n";
    gsize seqlen = 1;
    if (nl == NL_CRLF) { seq = (const guint8 *)"\r\n"; seqlen = 2; }
    else if (nl == NL_CR) { seq = (const guint8 *)"\r"; }
    const guint8 *p = (const guint8 *)text;
    gsize i = 0;
    while (i < len) {
        gsize j = i;
        while (j < len && p[j] != '\r' && p[j] != '\n') j++;
        if (j > i) g_byte_array_append(dst, p + i, (guint)(j - i));
        i = j;
        if (i >= len) break;
        if (p[i] == '\r' && i + 1 < len && p[i + 1] == '\n') i += 2;
        else i++;
        g_byte_array_append(dst, seq, (guint)seqlen);
    }
}

/* A path can be replaced with a different regular file that happens to
 * have the same size and timestamps. Metadata checks alone do not detect
 * that replacement; keep the original filesystem object identity too. */
static gboolean same_file_identity(const struct stat *a, const struct stat *b)
{
    return a != NULL && b != NULL && a->st_dev == b->st_dev &&
           a->st_ino == b->st_ino;
}

/* Same-filesystem fallback for kernels/filesystems that do not support
 * renameat2(RENAME_NOREPLACE). link() fails with EEXIST rather than replacing
 * a competing target, and the temporary file is in the same directory. */
static int link_noreplace(const char *old_path, const char *new_path)
{
    if (link(old_path, new_path) != 0) return -1;
    while (unlink(old_path) != 0) {
        if (errno == EINTR) continue;
        if (errno != ENOENT)
            g_warning("temporary save link cleanup failed: %s: %s",
                      old_path, g_strerror(errno));
        break;
    }
    return 0;
}

/* Install a new file without replacing a path created concurrently. Prefer
 * Linux renameat2(RENAME_NOREPLACE); use link/unlink where unavailable.
 * The temporary file lives in the same directory, so both operations stay
 * on the same filesystem. */
static int rename_noreplace(const char *old_path, const char *new_path)
{
#ifdef SYS_renameat2
    if (syscall(SYS_renameat2, AT_FDCWD, old_path, AT_FDCWD, new_path,
                RENAME_NOREPLACE) == 0)
        return 0;
    if (errno != ENOSYS && errno != EINVAL && errno != EOPNOTSUPP && errno != EPERM)
        return -1;
#endif
    return link_noreplace(old_path, new_path);
}

/* Verify just before the rename that an existing target still matches the
 * request. req->check_mtime carries the user's overwrite consent (Save As,
 * or the _Overwrite retry after a conflict dialog): with consent, a replaced
 * inode is allowed, while the regular-file safety check is always enforced.
 * New targets are installed with rename_noreplace(), so there is nothing to
 * recheck for them here. */
static gboolean recheck_save_target(const SaveRequest *req, const struct stat *st,
                                    gboolean exists, gboolean backup_linked,
                                    GError **error)
{
    if (!exists) return TRUE;
    struct stat st2;
    if (lstat(req->path, &st2) != 0) {
        if (errno != ENOENT) {
            set_errno_error(error, errno, "Cannot re-stat save target", req->path);
            return FALSE;
        }
        if (req->check_mtime) {
            g_set_error(error, DEVEDIT_ERROR, DEV_ERR_EXTERNAL_CHANGE,
                        "File was removed by another program: %s", req->path);
            return FALSE;
        }
        return TRUE;
    }
    if (S_ISLNK(st2.st_mode) || !S_ISREG(st2.st_mode)) {
        g_set_error(error, DEVEDIT_ERROR, DEV_ERR_NOT_REGULAR,
                    "Save target is no longer a regular file (symlink race?): %s",
                    req->path);
        return FALSE;
    }
    if (req->check_mtime && !same_file_identity(st, &st2)) {
        g_set_error(error, DEVEDIT_ERROR, DEV_ERR_EXTERNAL_CHANGE,
                    "File was replaced by another program: %s", req->path);
        return FALSE;
    }
    if (req->check_mtime &&
        (stat_sec(&st2) != req->mtime_sec ||
         (guint64)st2.st_mtim.tv_nsec != req->mtime_nsec ||
         (guint64)st2.st_size != req->fsize ||
         (st2.st_mode & 07777u) != (st->st_mode & 07777u) ||
         st2.st_uid != st->st_uid || st2.st_gid != st->st_gid)) {
        g_set_error(error, DEVEDIT_ERROR, DEV_ERR_EXTERNAL_CHANGE,
                    "File was modified by another program: %s", req->path);
        return FALSE;
    }
    if (!req->allow_hardlink &&
        (guint64)st2.st_nlink > (backup_linked ? 2u : 1u)) {
        g_set_error(error, DEVEDIT_ERROR, DEV_ERR_HARDLINK,
                    "File gained hard links while saving: %s", req->path);
        return FALSE;
    }
    return TRUE;
}

static gboolean install_new_target(const char *tmp, const char *path, GError **error)
{
    if (rename_noreplace(tmp, path) == 0) return TRUE;
    if (errno == EEXIST) {
        g_set_error(error, DEVEDIT_ERROR, DEV_ERR_EXTERNAL_CHANGE,
                    "File was created by another program: %s", path);
        return FALSE;
    }
    set_errno_error(error, errno, "Cannot create new save target", path);
    return FALSE;
}

static gboolean readonly_save_target_allowed(gboolean read_only, gboolean is_as,
                                             const gchar *current_path,
                                             const gchar *target)
{
    return !read_only || (is_as && g_strcmp0(current_path, target) != 0);
}

/* Read-only Save As is an export, not an edit: keep the visible buffer
 * byte-for-byte unchanged instead of applying save-time cleanup in place. */
static gchar *prepare_save_text(const gchar *text, gboolean preserve_source,
                                gboolean trim_trailing, gboolean final_newline)
{
    return preserve_source ? g_strdup(text) :
        dev_document_transform_text(text, trim_trailing, final_newline);
}

static void save_thread(GTask *task, gpointer source, gpointer task_data,
                        GCancellable *cancellable)
{
    (void)source;
    SaveRequest *req = task_data;
    GError *err = NULL;
    gchar *tmpl = NULL, *conv = NULL;
    GByteArray *nlbuf = NULL, *out = NULL;
    GOutputStream *os = NULL;
    gboolean renamed = FALSE;
    gboolean backup_linked = FALSE;
    struct stat st = {0};
    gboolean exists = FALSE;
    guint32 mode = req->new_mode;
    g_autofree gchar *dir = g_path_get_dirname(req->path);

    if (lstat(req->path, &st) == 0) {
        exists = TRUE;
    } else if (errno != ENOENT) {
        set_errno_error(&err, errno, "Cannot stat save target", req->path);
        goto fail;
    }

    if (exists) {
        if (S_ISLNK(st.st_mode) || !S_ISREG(st.st_mode)) {
            g_set_error(&err, DEVEDIT_ERROR, DEV_ERR_NOT_REGULAR,
                        "Save target is no longer a regular file (symlink race?): %s",
                        req->path);
            goto fail;
        }
        if (st.st_nlink > 1 && !req->allow_hardlink) {
            g_set_error(&err, DEVEDIT_ERROR, DEV_ERR_HARDLINK,
                        "File has %" G_GUINT64_FORMAT " hard links: %s",
                        (guint64)st.st_nlink, req->path);
            goto fail;
        }
        if (req->check_mtime &&
            (stat_sec(&st) != req->mtime_sec ||
             (guint64)st.st_mtim.tv_nsec != req->mtime_nsec ||
             (guint64)st.st_size != req->fsize)) {
            g_set_error(&err, DEVEDIT_ERROR, DEV_ERR_EXTERNAL_CHANGE,
                        "File was modified by another program: %s", req->path);
            goto fail;
        }
        mode = (guint32)(st.st_mode & 07777u);
    }

    if (req->text_len > 0 && memchr(req->text, 0, req->text_len) != NULL) {
        g_set_error(&err, DEVEDIT_ERROR, DEV_ERR_BINARY,
                    "%s", "Buffer contains NUL bytes; refusing to write binary data");
        goto fail;
    }
    {
        gsize limit = (gsize)G_MAXUINT - 1u;
        if (req->text_len > (limit - 4u) / 4u) {
            g_set_error(&err, DEVEDIT_ERROR, DEV_ERR_TOO_LARGE,
                        "%s", "Converted size overflows; refusing to save");
            goto fail;
        }
    }

    nlbuf = g_byte_array_new();
    append_with_newline(nlbuf, req->text, req->text_len, req->newline);

    out = g_byte_array_new();
    if (req->bom) {
        static const guint8 bom8[]  = { 0xEF, 0xBB, 0xBF };
        static const guint8 bomle[] = { 0xFF, 0xFE };
        static const guint8 bombe[] = { 0xFE, 0xFF };
        if (req->encoding == ENC_UTF8) g_byte_array_append(out, bom8, 3);
        else if (req->encoding == ENC_UTF16LE) g_byte_array_append(out, bomle, 2);
        else g_byte_array_append(out, bombe, 2);
    }
    if (req->encoding == ENC_UTF8) {
        if (nlbuf->len > 0) g_byte_array_append(out, nlbuf->data, nlbuf->len);
    } else {
        gsize clen = 0;
        if (nlbuf->len == 0) {
            conv = g_strdup("");
        } else {
            conv = g_convert((const gchar *)nlbuf->data, (gssize)nlbuf->len,
                             req->encoding == ENC_UTF16LE ? "UTF-16LE" : "UTF-16BE",
                             "UTF-8", NULL, &clen, &err);
            if (conv == NULL) goto fail;
        }
        g_byte_array_append(out, (const guint8 *)conv, (guint)clen);
    }

    tmpl = g_build_filename(dir, ".devedit-tmp-XXXXXX", NULL);
    int fd = g_mkstemp_full(tmpl, O_WRONLY | O_CLOEXEC, 0600);
    if (fd < 0) {
        set_errno_error(&err, errno, "Cannot create temporary file in", dir);
        goto fail;
    }
    os = g_unix_output_stream_new(fd, TRUE);
    if (os == NULL) {
        close(fd);
        g_set_error(&err, G_IO_ERROR, G_IO_ERROR_FAILED,
                    "%s", "Cannot create output stream");
        goto fail;
    }
    {
        const guint8 *odata = out->len > 0 ? out->data : (const guint8 *)"";
        gsize written = 0;
        if (!g_output_stream_write_all(os, odata, out->len, &written, cancellable, &err))
            goto fail;
    }
    if (!G_IS_FILE_DESCRIPTOR_BASED(os)) {
        g_set_error(&err, G_IO_ERROR, G_IO_ERROR_FAILED,
                    "%s", "Output stream has no file descriptor");
        goto fail;
    }
    int sfd = g_file_descriptor_based_get_fd(G_FILE_DESCRIPTOR_BASED(os));
    while (fsync(sfd) != 0) {
        if (errno == EINTR) continue;
        set_errno_error(&err, errno, "Cannot fsync temporary file", tmpl);
        goto fail;
    }
    /* fchown() clears setuid/setgid bits on Linux even when the owner and
     * group do not change, so restore ownership before setting the mode. */
    if (exists && fchown(sfd, st.st_uid, st.st_gid) != 0) {
        gint saved_errno = errno;
        struct stat temp_st = {0};
        /* EPERM is harmless only when the temporary file already has the
         * exact owner and group. Never silently change either attribute. */
        if (saved_errno != EPERM || fstat(sfd, &temp_st) != 0 ||
            temp_st.st_uid != st.st_uid || temp_st.st_gid != st.st_gid) {
            if (saved_errno == EPERM)
                g_set_error(&err, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
                            "Cannot preserve owner/group of %s", req->path);
            else
                set_errno_error(&err, saved_errno, "Cannot preserve owner/group of", req->path);
            goto fail;
        }
    }
    if (fchmod(sfd, (mode_t)mode) != 0) {
        set_errno_error(&err, errno, "Cannot preserve permissions on", tmpl);
        goto fail;
    }
    if (!g_output_stream_close(os, cancellable, &err)) goto fail;

    if (req->backup && exists) {
        g_autofree gchar *bak = g_strdup_printf("%s~", req->path);
        if (g_unlink(bak) != 0 && errno != ENOENT)
            g_warning("backup: cannot remove old %s: %s", bak, g_strerror(errno));
        if (link(req->path, bak) == 0) {
            backup_linked = TRUE;
        } else {
            g_autoptr(GFile) gsrc = g_file_new_for_path(req->path);
            g_autoptr(GFile) dst = g_file_new_for_path(bak);
            g_autoptr(GError) ce = NULL;
            if (!g_file_copy(gsrc, dst, G_FILE_COPY_OVERWRITE,
                             cancellable, NULL, NULL, &ce))
                g_warning("backup: cannot copy %s: %s", req->path, ce->message);
        }
    }

    /* Re-check the target right before the rename: fsync and the backup can
     * take long enough for another program to change the file after the
     * initial check above. */
    if (!recheck_save_target(req, &st, exists, backup_linked, &err)) goto fail;
    if (g_cancellable_set_error_if_cancelled(cancellable, &err)) goto fail;
    if (exists) {
        if (g_rename(tmpl, req->path) != 0) {
            set_errno_error(&err, errno, "Cannot rename into place", req->path);
            goto fail;
        }
    } else if (!install_new_target(tmpl, req->path, &err)) {
        goto fail;
    }
    renamed = TRUE;
    {
        int dfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (dfd >= 0) {
            if (fsync(dfd) != 0)
                g_warning("directory fsync failed for %s: %s", dir, g_strerror(errno));
            if (close(dfd) != 0)
                g_warning("directory close failed for %s: %s", dir, g_strerror(errno));
        } else {
            g_warning("cannot open directory for fsync: %s", dir);
        }
    }
    {
        struct stat st2 = {0};
        if (lstat(req->path, &st2) != 0) {
            set_errno_error(&err, errno, "Saved, but cannot stat new file", req->path);
            goto fail;
        }
        SaveResult *sr = g_new0(SaveResult, 1);
        sr->mtime_sec = stat_sec(&st2);
        sr->mtime_nsec = (guint64)st2.st_mtim.tv_nsec;
        sr->fsize = st2.st_size >= 0 ? (guint64)st2.st_size : 0u;
        sr->mode = (guint32)(st2.st_mode & 07777u);
        sr->nlink = (guint64)st2.st_nlink;
        g_clear_pointer(&nlbuf, g_byte_array_unref);
        g_clear_pointer(&out, g_byte_array_unref);
        g_free(conv);
        g_free(tmpl);
        g_clear_object(&os);
        g_task_return_pointer(task, sr, g_free);
        return;
    }

fail:
    if (!renamed && tmpl != NULL) {
        if (g_unlink(tmpl) != 0 && errno != ENOENT)
            g_warning("temporary file cleanup failed: %s: %s", tmpl, g_strerror(errno));
    }
    g_clear_object(&os);
    g_clear_pointer(&nlbuf, g_byte_array_unref);
    g_clear_pointer(&out, g_byte_array_unref);
    g_free(conv);
    g_free(tmpl);
    g_task_return_error(task, err);
}

/* ---------------------------- selftest ---------------------------- */

static LoadResult *load_sync(const char *path, GError **error)
{
    g_autofree gchar *real = resolve_path(path, error);
    if (real == NULL) return NULL;
    GTask *t = g_task_new(NULL, NULL, NULL, NULL);
    g_task_set_task_data(t, g_strdup(real), g_free);
    g_task_run_in_thread_sync(t, load_thread);
    gpointer r = g_task_propagate_pointer(t, error);
    g_object_unref(t);
    return r;
}

static SaveResult *save_sync(SaveRequest *req, GError **error)
{
    GTask *t = g_task_new(NULL, NULL, NULL, NULL);
    g_task_set_task_data(t, req, (GDestroyNotify)save_request_free);
    g_task_run_in_thread_sync(t, save_thread);
    gpointer r = g_task_propagate_pointer(t, error);
    g_object_unref(t);
    return r;
}

static SaveRequest *mk_req(const char *path, const char *text, gint enc,
                           gboolean bom, gint nl, gboolean check_mtime,
                           const LoadResult *base, gboolean allow_hardlink)
{
    SaveRequest *r = g_new0(SaveRequest, 1);
    r->path = g_strdup(path);
    r->text = g_strdup(text);
    r->text_len = strlen(text);
    r->encoding = enc;
    r->bom = bom;
    r->newline = nl;
    r->check_mtime = check_mtime;
    if (base != NULL) {
        r->mtime_sec = base->mtime_sec;
        r->mtime_nsec = base->mtime_nsec;
        r->fsize = base->size;
    }
    r->allow_hardlink = allow_hardlink;
    r->new_mode = g_default_mode;
    return r;
}

static gboolean fixture_write(const char *path, const void *data, gsize len)
{
    g_autoptr(GError) e = NULL;
    if (!g_file_set_contents(path, (const gchar *)data, (gssize)len, &e)) {
        g_printerr("fixture write failed: %s\n", e->message);
        return FALSE;
    }
    return TRUE;
}

static gboolean bytes_equal_file(const char *path, const void *data, gsize len)
{
    g_autofree gchar *got = NULL;
    gsize gotlen = 0;
    g_autoptr(GError) e = NULL;
    if (!g_file_get_contents(path, &got, &gotlen, &e)) return FALSE;
    return gotlen == len && (len == 0 || memcmp(got, data, len) == 0);
}

static gboolean text_is(LoadResult *r, const char *expect)
{
    gsize n = 0;
    const char *s = g_bytes_get_data(r->text, &n);
    return n == strlen(expect) && (n == 0 || memcmp(s, expect, n) == 0);
}

#define CHECK(cond, msg) G_STMT_START { \
    if (!(cond)) { g_printerr("  [FAIL] %s: %s\n", name, (msg)); ok = FALSE; } \
} G_STMT_END

static gboolean t_lf(const char *dir)
{
    const char *name = "LF round trip"; gboolean ok = TRUE;
    g_autofree gchar *p = g_build_filename(dir, "lf.txt", NULL);
    g_autoptr(GError) e = NULL;
    CHECK(fixture_write(p, "a\nb\n", 4), "fixture");
    LoadResult *r = load_sync(p, &e);
    CHECK(r != NULL, e ? e->message : "load");
    if (r) {
        CHECK(text_is(r, "a\nb\n"), "text");
        CHECK(r->newline == NL_LF && !r->bom, "meta");
        g_clear_error(&e);
        g_autofree SaveResult *sr = save_sync(mk_req(p, "x\ny\n", ENC_UTF8, FALSE, NL_LF, FALSE, NULL, FALSE), &e);
        CHECK(sr != NULL, e ? e->message : "save");
        CHECK(bytes_equal_file(p, "x\ny\n", 4), "bytes");
        load_result_free(r);
    }
    g_unlink(p);
    return ok;
}

static gboolean t_crlf_nonl(const char *dir)
{
    const char *name = "CRLF, no final newline"; gboolean ok = TRUE;
    g_autofree gchar *p = g_build_filename(dir, "crlf.txt", NULL);
    g_autoptr(GError) e = NULL;
    CHECK(fixture_write(p, "a\r\nb", 4), "fixture");
    LoadResult *r = load_sync(p, &e);
    CHECK(r != NULL, e ? e->message : "load");
    if (r) {
        CHECK(text_is(r, "a\nb"), "normalized");
        CHECK(r->newline == NL_CRLF, "newline");
        g_clear_error(&e);
        g_autofree SaveResult *sr = save_sync(mk_req(p, "x\ny", ENC_UTF8, FALSE, NL_CRLF, FALSE, NULL, FALSE), &e);
        CHECK(sr != NULL, e ? e->message : "save");
        CHECK(bytes_equal_file(p, "x\r\ny", 4), "bytes");
        load_result_free(r);
    }
    g_unlink(p);
    return ok;
}

static gboolean t_cr(const char *dir)
{
    const char *name = "CR-only"; gboolean ok = TRUE;
    g_autofree gchar *p = g_build_filename(dir, "cr.txt", NULL);
    g_autoptr(GError) e = NULL;
    CHECK(fixture_write(p, "a\rb", 3), "fixture");
    LoadResult *r = load_sync(p, &e);
    CHECK(r != NULL, e ? e->message : "load");
    if (r) {
        CHECK(text_is(r, "a\nb") && r->newline == NL_CR, "meta");
        g_clear_error(&e);
        g_autofree SaveResult *sr = save_sync(mk_req(p, "x\ny", ENC_UTF8, FALSE, NL_CR, FALSE, NULL, FALSE), &e);
        CHECK(sr != NULL, e ? e->message : "save");
        CHECK(bytes_equal_file(p, "x\ry", 3), "bytes");
        load_result_free(r);
    }
    g_unlink(p);
    return ok;
}

static gboolean t_bom8(const char *dir)
{
    const char *name = "UTF-8 BOM"; gboolean ok = TRUE;
    g_autofree gchar *p = g_build_filename(dir, "bom8.txt", NULL);
    g_autoptr(GError) e = NULL;
    CHECK(fixture_write(p, "\xEF\xBB\xBFhello", 8), "fixture");
    LoadResult *r = load_sync(p, &e);
    CHECK(r != NULL, e ? e->message : "load");
    if (r) {
        CHECK(text_is(r, "hello") && r->bom && r->encoding == ENC_UTF8, "meta");
        g_clear_error(&e);
        g_autofree SaveResult *sr = save_sync(mk_req(p, "hello", ENC_UTF8, TRUE, NL_LF, FALSE, NULL, FALSE), &e);
        CHECK(sr != NULL, e ? e->message : "save");
        CHECK(bytes_equal_file(p, "\xEF\xBB\xBFhello", 8), "bytes");
        load_result_free(r);
    }
    g_unlink(p);
    return ok;
}

static gboolean t_bom16(const char *dir)
{
    const char *name = "UTF-16LE BOM"; gboolean ok = TRUE;
    g_autofree gchar *p = g_build_filename(dir, "bom16.txt", NULL);
    g_autoptr(GError) e = NULL;
    const guint8 raw[] = { 0xFF, 0xFE, 'h', 0, 'i', 0 };
    CHECK(fixture_write(p, raw, sizeof raw), "fixture");
    LoadResult *r = load_sync(p, &e);
    CHECK(r != NULL, e ? e->message : "load");
    if (r) {
        CHECK(text_is(r, "hi") && r->bom && r->encoding == ENC_UTF16LE, "meta");
        g_clear_error(&e);
        g_autofree SaveResult *sr = save_sync(mk_req(p, "hi", ENC_UTF16LE, TRUE, NL_LF, FALSE, NULL, FALSE), &e);
        CHECK(sr != NULL, e ? e->message : "save");
        CHECK(bytes_equal_file(p, raw, sizeof raw), "bytes");
        load_result_free(r);
    }
    g_unlink(p);
    return ok;
}

static gboolean t_symlink(const char *dir)
{
    const char *name = "symlink survives, mode kept"; gboolean ok = TRUE;
    g_autofree gchar *target = g_build_filename(dir, "real.txt", NULL);
    g_autofree gchar *linkp = g_build_filename(dir, "link.txt", NULL);
    g_autoptr(GError) e = NULL;
    CHECK(fixture_write(target, "one\n", 4), "fixture");
    CHECK(g_chmod(target, 0640) == 0, "chmod");
    CHECK(symlink(target, linkp) == 0, "symlink");
    g_autofree gchar *real = resolve_path(linkp, &e);
    CHECK(real != NULL && g_strcmp0(real, target) == 0, "resolve");
    if (real) {
        g_clear_error(&e);
        g_autofree SaveResult *sr = save_sync(mk_req(real, "two\n", ENC_UTF8, FALSE, NL_LF, FALSE, NULL, FALSE), &e);
        CHECK(sr != NULL, e ? e->message : "save");
        struct stat st = {0};
        CHECK(lstat(linkp, &st) == 0 && S_ISLNK(st.st_mode), "link intact");
        CHECK(bytes_equal_file(target, "two\n", 4), "target bytes");
        CHECK(lstat(target, &st) == 0 && (guint32)(st.st_mode & 07777u) == 0640u, "mode");
    }
    g_unlink(linkp); g_unlink(target);
    return ok;
}

static gboolean t_hardlink(const char *dir)
{
    const char *name = "hard link warning + deliberate detach"; gboolean ok = TRUE;
    g_autofree gchar *a = g_build_filename(dir, "hard-a.txt", NULL);
    g_autofree gchar *b = g_build_filename(dir, "hard-b.txt", NULL);
    g_autoptr(GError) e = NULL;
    CHECK(fixture_write(a, "old\n", 4), "fixture");
    CHECK(link(a, b) == 0, "link");
    g_autofree SaveResult *sr = save_sync(mk_req(a, "new\n", ENC_UTF8, FALSE, NL_LF, FALSE, NULL, FALSE), &e);
    CHECK(sr == NULL && g_error_matches(e, DEVEDIT_ERROR, DEV_ERR_HARDLINK), "warned");
    g_clear_error(&e);
    g_clear_pointer(&sr, g_free);
    sr = save_sync(mk_req(a, "new\n", ENC_UTF8, FALSE, NL_LF, FALSE, NULL, TRUE), &e);
    CHECK(sr != NULL, e ? e->message : "forced save");
    CHECK(bytes_equal_file(a, "new\n", 4), "new bytes");
    CHECK(bytes_equal_file(b, "old\n", 4), "other link keeps old bytes");
    g_unlink(a); g_unlink(b);
    return ok;
}

static gboolean t_mode0600(const char *dir)
{
    const char *name = "mode 0600 preserved"; gboolean ok = TRUE;
    g_autofree gchar *p = g_build_filename(dir, "secret.txt", NULL);
    g_autoptr(GError) e = NULL;
    CHECK(fixture_write(p, "s\n", 2), "fixture");
    CHECK(g_chmod(p, 0600) == 0, "chmod");
    g_autofree SaveResult *sr = save_sync(mk_req(p, "t\n", ENC_UTF8, FALSE, NL_LF, FALSE, NULL, FALSE), &e);
    CHECK(sr != NULL && sr->mode == 0600u, "mode");
    g_unlink(p);
    return ok;
}

static gboolean t_rodir(const char *dir)
{
    const char *name = "read-only directory"; gboolean ok = TRUE;
    if (geteuid() == 0) { g_print("  [skip] %s (root)\n", name); return TRUE; }
    g_autofree gchar *sub = g_build_filename(dir, "ro", NULL);
    g_autofree gchar *p = g_build_filename(sub, "f.txt", NULL);
    g_autoptr(GError) e = NULL;
    CHECK(g_mkdir_with_parents(sub, 0700) == 0, "mkdir");
    CHECK(fixture_write(p, "keep\n", 5), "fixture");
    CHECK(g_chmod(sub, 0500) == 0, "chmod dir");
    g_autofree SaveResult *sr = save_sync(mk_req(p, "x\n", ENC_UTF8, FALSE, NL_LF, FALSE, NULL, FALSE), &e);
    CHECK(sr == NULL && e != NULL, "save refused");
    CHECK(bytes_equal_file(p, "keep\n", 5), "original intact");
    GDir *d = g_dir_open(sub, 0, NULL);
    gboolean leftover = FALSE;
    if (d) {
        const gchar *n;
        while ((n = g_dir_read_name(d)) != NULL)
            if (g_str_has_prefix(n, ".devedit-tmp-")) leftover = TRUE;
        g_dir_close(d);
    }
    CHECK(!leftover, "no temp leftovers");
    CHECK(g_chmod(sub, 0700) == 0, "chmod back");
    g_unlink(p); g_rmdir(sub);
    return ok;
}

static gboolean t_badutf8(const char *dir)
{
    const char *name = "invalid UTF-8 refused"; gboolean ok = TRUE;
    g_autofree gchar *p = g_build_filename(dir, "bad.txt", NULL);
    g_autoptr(GError) e = NULL;
    CHECK(fixture_write(p, "a\xFF", 2), "fixture");
    LoadResult *r = load_sync(p, &e);
    CHECK(r == NULL && g_error_matches(e, DEVEDIT_ERROR, DEV_ERR_ENCODING), "refused");
    CHECK(bytes_equal_file(p, "a\xFF", 2), "untouched");
    if (r) load_result_free(r);
    g_unlink(p);
    return ok;
}

static gboolean t_nul(const char *dir)
{
    const char *name = "binary NUL refused"; gboolean ok = TRUE;
    g_autofree gchar *p = g_build_filename(dir, "bin.dat", NULL);
    g_autoptr(GError) e = NULL;
    CHECK(fixture_write(p, "a\0b", 3), "fixture");
    LoadResult *r = load_sync(p, &e);
    CHECK(r == NULL && g_error_matches(e, DEVEDIT_ERROR, DEV_ERR_BINARY), "refused");
    if (r) load_result_free(r);
    g_unlink(p);
    return ok;
}

static gboolean t_empty(const char *dir)
{
    const char *name = "empty file"; gboolean ok = TRUE;
    g_autofree gchar *p = g_build_filename(dir, "empty.txt", NULL);
    g_autoptr(GError) e = NULL;
    CHECK(fixture_write(p, "", 0), "fixture");
    LoadResult *r = load_sync(p, &e);
    CHECK(r != NULL && text_is(r, ""), "load");
    if (r) load_result_free(r);
    g_autofree SaveResult *sr = save_sync(mk_req(p, "", ENC_UTF8, FALSE, NL_LF, FALSE, NULL, FALSE), &e);
    CHECK(sr != NULL && sr->fsize == 0, "save empty");
    g_unlink(p);
    return ok;
}

static gboolean t_oversize(const char *dir)
{
    const char *name = "oversized refused"; gboolean ok = TRUE;
    g_autofree gchar *p = g_build_filename(dir, "big.bin", NULL);
    g_autoptr(GError) e = NULL;
    CHECK(fixture_write(p, "", 0), "fixture");
    CHECK(truncate(p, (off_t)(DEVEDIT_MAX_FILE_SIZE + 1u)) == 0, "sparse grow");
    LoadResult *r = load_sync(p, &e);
    CHECK(r == NULL && g_error_matches(e, DEVEDIT_ERROR, DEV_ERR_TOO_LARGE), "refused");
    if (r) load_result_free(r);
    g_unlink(p);
    return ok;
}

static gboolean t_fifo(const char *dir)
{
    const char *name = "FIFO refused without hang"; gboolean ok = TRUE;
    g_autofree gchar *p = g_build_filename(dir, "fifo", NULL);
    g_autoptr(GError) e = NULL;
    CHECK(mkfifo(p, 0600) == 0, "mkfifo");
    LoadResult *r = load_sync(p, &e);
    CHECK(r == NULL && g_error_matches(e, DEVEDIT_ERROR, DEV_ERR_NOT_REGULAR), "refused");
    if (r) load_result_free(r);
    g_unlink(p);
    return ok;
}

static gboolean t_external(const char *dir)
{
    const char *name = "external change detected"; gboolean ok = TRUE;
    g_autofree gchar *p = g_build_filename(dir, "ext.txt", NULL);
    g_autoptr(GError) e = NULL;
    CHECK(fixture_write(p, "one\n", 4), "fixture");
    LoadResult *r = load_sync(p, &e);
    CHECK(r != NULL, "load");
    if (r) {
        CHECK(fixture_write(p, "changed by someone else\n", 24), "external write");
        g_clear_error(&e);
        g_autofree SaveResult *sr = save_sync(mk_req(p, "mine\n", ENC_UTF8, FALSE, NL_LF, TRUE, r, FALSE), &e);
        CHECK(sr == NULL && g_error_matches(e, DEVEDIT_ERROR, DEV_ERR_EXTERNAL_CHANGE), "detected");
        g_clear_error(&e);
        g_clear_pointer(&sr, g_free);
        sr = save_sync(mk_req(p, "mine\n", ENC_UTF8, FALSE, NL_LF, FALSE, r, FALSE), &e);
        CHECK(sr != NULL, "forced overwrite");
        load_result_free(r);
    }
    g_unlink(p);
    return ok;
}

static gboolean t_mixed(const char *dir)
{
    const char *name = "mixed endings flagged"; gboolean ok = TRUE;
    g_autofree gchar *p = g_build_filename(dir, "mixed.txt", NULL);
    g_autoptr(GError) e = NULL;
    CHECK(fixture_write(p, "a\r\nb\nc", 6), "fixture");
    LoadResult *r = load_sync(p, &e);
    CHECK(r != NULL && r->mixed_newline && r->newline == NL_CRLF, "flag + first style");
    if (r) load_result_free(r);
    g_unlink(p);
    return ok;
}

static gboolean t_newfile(const char *dir)
{
    const char *name = "save to new file"; gboolean ok = TRUE;
    g_autofree gchar *p = g_build_filename(dir, "brand-new.txt", NULL);
    g_autoptr(GError) e = NULL;
    g_autofree SaveResult *sr = save_sync(mk_req(p, "n\n", ENC_UTF8, FALSE, NL_LF, FALSE, NULL, FALSE), &e);
    CHECK(sr != NULL, e ? e->message : "save");
    CHECK(bytes_equal_file(p, "n\n", 2), "bytes");
    g_unlink(p);
    return ok;
}

static gboolean t_backup(const char *dir)
{
    const char *name = "backup on save"; gboolean ok = TRUE;
    g_autofree gchar *p = g_build_filename(dir, "bk.txt", NULL);
    g_autoptr(GError) e = NULL;
    CHECK(fixture_write(p, "old\n", 4), "fixture");
    SaveRequest *rq = mk_req(p, "new\n", ENC_UTF8, FALSE, NL_LF, FALSE, NULL, FALSE);
    rq->backup = TRUE;
    g_autofree SaveResult *sr = save_sync(rq, &e);
    CHECK(sr != NULL, e ? e->message : "save");
    g_autofree gchar *bak = g_strdup_printf("%s~", p);
    CHECK(bytes_equal_file(p, "new\n", 4), "current bytes");
    CHECK(bytes_equal_file(bak, "old\n", 4), "backup bytes");
    g_unlink(p); g_unlink(bak);
    return ok;
}

static gboolean t_paste_eol(const char *dir)
{
    const char *name = "CRLF/CR in buffer normalized on save"; gboolean ok = TRUE;
    g_autofree gchar *p = g_build_filename(dir, "paste.txt", NULL);
    g_autoptr(GError) e = NULL;
    CHECK(fixture_write(p, "old\n", 4), "fixture");
    SaveResult *sr = save_sync(mk_req(p, "a\r\nb\rc\n", ENC_UTF8, FALSE, NL_CRLF, FALSE, NULL, FALSE), &e);
    CHECK(sr != NULL, e ? e->message : "save crlf");
    g_free(sr);
    CHECK(bytes_equal_file(p, "a\r\nb\r\nc\r\n", sizeof "a\r\nb\r\nc\r\n" - 1), "crlf bytes");
    g_clear_error(&e);
    sr = save_sync(mk_req(p, "a\r\nb\rc\n", ENC_UTF8, FALSE, NL_LF, FALSE, NULL, FALSE), &e);
    CHECK(sr != NULL, e ? e->message : "save lf");
    g_free(sr);
    CHECK(bytes_equal_file(p, "a\nb\nc\n", sizeof "a\nb\nc\n" - 1), "lf bytes");
    g_unlink(p);
    return ok;
}

static gboolean t_bom16be(const char *dir)
{
    const char *name = "UTF-16BE BOM"; gboolean ok = TRUE;
    g_autofree gchar *p = g_build_filename(dir, "bom16be.txt", NULL);
    g_autoptr(GError) e = NULL;
    const guint8 raw[] = { 0xFE, 0xFF, 0, 'h', 0, 'i' };
    CHECK(fixture_write(p, raw, sizeof raw), "fixture");
    LoadResult *r = load_sync(p, &e);
    CHECK(r != NULL, e ? e->message : "load");
    if (r) {
        CHECK(text_is(r, "hi") && r->bom && r->encoding == ENC_UTF16BE, "meta");
        g_clear_error(&e);
        g_autofree SaveResult *sr = save_sync(mk_req(p, "hi", ENC_UTF16BE, TRUE, NL_LF, FALSE, NULL, FALSE), &e);
        CHECK(sr != NULL, e ? e->message : "save");
        CHECK(bytes_equal_file(p, raw, sizeof raw), "bytes");
        load_result_free(r);
    }
    g_unlink(p);
    return ok;
}

static gboolean t_mtime_ok(const char *dir)
{
    const char *name = "mtime check passes when unchanged"; gboolean ok = TRUE;
    g_autofree gchar *p = g_build_filename(dir, "mtime.txt", NULL);
    g_autoptr(GError) e = NULL;
    CHECK(fixture_write(p, "one\n", 4), "fixture");
    LoadResult *r = load_sync(p, &e);
    CHECK(r != NULL, e ? e->message : "load");
    if (r) {
        g_clear_error(&e);
        g_autofree SaveResult *sr = save_sync(mk_req(p, "two\n", ENC_UTF8, FALSE, NL_LF, TRUE, r, FALSE), &e);
        CHECK(sr != NULL, e ? e->message : "save");
        CHECK(bytes_equal_file(p, "two\n", 4), "bytes");
        load_result_free(r);
    }
    g_unlink(p);
    return ok;
}

static gboolean transform_is(const char *input, gboolean trim, gboolean final_nl,
                             const char *expect)
{
    g_autofree gchar *out = dev_document_transform_text(input, trim, final_nl);
    return out != NULL && g_strcmp0(out, expect) == 0;
}

static gboolean t_transform(const char *dir)
{
    const char *name = "save transforms (trim trailing, final newline)"; gboolean ok = TRUE;
    (void)dir;
    CHECK(transform_is("a  \nb\t\n", TRUE, FALSE, "a\nb\n"), "trim trailing");
    CHECK(transform_is("a  \nb\t\n", FALSE, FALSE, "a  \nb\t\n"), "passthrough");
    CHECK(transform_is("a\nb", FALSE, TRUE, "a\nb\n"), "final newline added");
    CHECK(transform_is("a\nb\n", FALSE, TRUE, "a\nb\n"), "final newline not doubled");
    CHECK(transform_is("", FALSE, TRUE, ""), "empty stays empty");
    CHECK(transform_is("a  ", TRUE, TRUE, "a\n"), "trim plus final newline");
    return ok;
}

static gboolean t_word_count(const char *dir)
{
    const char *name = "word and character count"; gboolean ok = TRUE;
    (void)dir;
    gsize w = 0, c = 0;
    dev_document_count("hello world", &w, &c);
    CHECK(w == 2 && c == 11, "two words");
    dev_document_count("  one\ttwo\nthree  ", &w, &c);
    CHECK(w == 3 && c == 17, "whitespace handling");
    dev_document_count("", &w, &c);
    CHECK(w == 0 && c == 0, "empty input");
    return ok;
}

static gboolean t_mode_special(const char *dir)
{
    const char *name = "special bits and owner/group preserved"; gboolean ok = TRUE;
    g_autofree gchar *p = g_build_filename(dir, "special.txt", NULL);
    g_autoptr(GError) e = NULL;
    struct stat before = {0}, after = {0};
    CHECK(fixture_write(p, "s\n", 2), "fixture");
    CHECK(g_chmod(p, 02755) == 0, "chmod setgid");
    CHECK(g_stat(p, &before) == 0, "stat original owner/group");
    g_autofree SaveResult *sr = save_sync(mk_req(p, "t\n", ENC_UTF8, FALSE, NL_LF, FALSE, NULL, FALSE), &e);
    CHECK(sr != NULL && sr->mode == 02755u, "setgid mode");
    CHECK(g_stat(p, &after) == 0 && after.st_uid == before.st_uid &&
          after.st_gid == before.st_gid, "owner/group preserved");
    g_clear_error(&e);
    CHECK(g_chmod(p, 04755) == 0, "chmod setuid");
    g_clear_pointer(&sr, g_free);
    sr = save_sync(mk_req(p, "u\n", ENC_UTF8, FALSE, NL_LF, FALSE, NULL, FALSE), &e);
    CHECK(sr != NULL && sr->mode == 04755u, "setuid mode");
    g_unlink(p);
    return ok;
}

static gboolean t_save_target_identity(const char *dir)
{
    const char *name = "save target replacement detected by inode";
    gboolean ok = TRUE;
    g_autofree gchar *original = g_build_filename(dir, "identity-original.txt", NULL);
    g_autofree gchar *replacement = g_build_filename(dir, "identity-replacement.txt", NULL);
    struct stat a = {0}, b = {0};
    CHECK(fixture_write(original, "same\n", 5), "write original target");
    CHECK(fixture_write(replacement, "same\n", 5), "write replacement target");
    CHECK(g_stat(original, &a) == 0, "stat original target");
    CHECK(g_stat(replacement, &b) == 0, "stat replacement target");
    CHECK(a.st_size == b.st_size, "replacement has matching size");
    CHECK(!same_file_identity(&a, &b),
          "different inode is detected even when file metadata can match");
    CHECK(same_file_identity(&a, &a), "same inode identity is accepted");
    g_unlink(original);
    g_unlink(replacement);
    return ok;
}

static gboolean t_save_target_mode_race(const char *dir)
{
    const char *name = "save detects permission changes during write";
    gboolean ok = TRUE;
    g_autofree gchar *path = g_build_filename(dir, "mode-race.txt", NULL);
    g_autoptr(GError) error = NULL;
    struct stat initial = {0};
    CHECK(fixture_write(path, "same\n", 5), "write mode-race fixture");
    CHECK(g_stat(path, &initial) == 0, "stat initial mode");
    SaveRequest req = {0};
    req.path = path;
    req.check_mtime = TRUE;
    req.mtime_sec = stat_sec(&initial);
    req.mtime_nsec = (guint64)initial.st_mtim.tv_nsec;
    req.fsize = (guint64)initial.st_size;
    CHECK(g_chmod(path, 0600) == 0, "change target permissions mid-save");
    CHECK(!recheck_save_target(&req, &initial, TRUE, FALSE, &error),
          "permission change is detected before replacement");
    CHECK(g_error_matches(error, DEVEDIT_ERROR, DEV_ERR_EXTERNAL_CHANGE),
          "permission change uses external-change error");
    g_unlink(path);
    return ok;
}

static gboolean t_new_save_target_no_replace(const char *dir)
{
    const char *name = "new save target is installed without replacement";
    g_autoptr(GError) error = NULL;
    gboolean ok = TRUE;
    g_autofree gchar *tmp = g_build_filename(dir, "new-save-temp.txt", NULL);
    g_autofree gchar *path = g_build_filename(dir, "new-save-target.txt", NULL);
    g_autofree gchar *contents = NULL;
    gsize length = 0;
    CHECK(fixture_write(tmp, "ours\n", 5), "write temporary save file");
    CHECK(fixture_write(path, "theirs\n", 7), "create competing target");
    errno = 0;
    CHECK(!install_new_target(tmp, path, &error) &&
          g_error_matches(error, DEVEDIT_ERROR, DEV_ERR_EXTERNAL_CHANGE),
          "concurrent target creation is reported as external change");
    g_clear_error(&error);
    CHECK(g_file_get_contents(path, &contents, &length, NULL),
          "read competing target");
    CHECK(g_strcmp0(contents, "theirs\n") == 0,
          "competing target contents remain unchanged");
    g_clear_pointer(&contents, g_free);
    g_unlink(path);
    CHECK(install_new_target(tmp, path, &error),
          "new target is installed when destination is absent");
    CHECK(!g_file_test(tmp, G_FILE_TEST_EXISTS),
          "temporary path is removed after installation");
    CHECK(g_file_get_contents(path, &contents, &length, NULL),
          "read installed target");
    CHECK(g_strcmp0(contents, "ours\n") == 0,
          "installed target contains saved data");
    g_unlink(tmp);
    g_unlink(path);
    return ok;
}

static gboolean t_overwrite_consent(const char *dir)
{
    const char *name = "overwrite consent covers a replaced target";
    gboolean ok = TRUE;
    g_autofree gchar *p = g_build_filename(dir, "consent.txt", NULL);
    g_autofree gchar *repl = g_build_filename(dir, "consent-repl.txt", NULL);
    g_autoptr(GError) e = NULL;
    CHECK(fixture_write(p, "same\n", 5), "fixture");
    struct stat st = {0};
    CHECK(g_stat(p, &st) == 0, "stat target");
    CHECK(fixture_write(repl, "same\n", 5), "replacement");
    struct timespec ts[2];
    ts[0] = st.st_atim; ts[1] = st.st_mtim;
    CHECK(utimensat(AT_FDCWD, repl, ts, 0) == 0, "match replacement mtime");
    CHECK(g_rename(repl, p) == 0, "replace target");

    SaveRequest *req = mk_req(p, "new\n", ENC_UTF8, FALSE, NL_LF, TRUE, NULL, FALSE);
    req->mtime_sec = stat_sec(&st);
    req->mtime_nsec = (guint64)st.st_mtim.tv_nsec;
    req->fsize = (guint64)st.st_size;
    CHECK(!recheck_save_target(req, &st, TRUE, FALSE, &e) &&
          g_error_matches(e, DEVEDIT_ERROR, DEV_ERR_EXTERNAL_CHANGE),
          "replacement without consent is rejected");
    g_clear_error(&e);
    req->check_mtime = FALSE;
    CHECK(recheck_save_target(req, &st, TRUE, FALSE, &e),
          "replacement with consent is allowed");
    g_clear_error(&e);
    save_request_free(req);

    /* Consent never allows following a swapped-in symlink. */
    g_unlink(p);
    g_autofree gchar *lt = g_build_filename(dir, "consent-link-target.txt", NULL);
    CHECK(fixture_write(lt, "x\n", 2), "link target");
    CHECK(symlink(lt, p) == 0, "symlink swap");
    req = mk_req(p, "new\n", ENC_UTF8, FALSE, NL_LF, FALSE, NULL, FALSE);
    CHECK(!recheck_save_target(req, &st, TRUE, FALSE, &e) &&
          g_error_matches(e, DEVEDIT_ERROR, DEV_ERR_NOT_REGULAR),
          "consent does not allow symlink targets");
    g_clear_error(&e);
    save_request_free(req);
    g_unlink(p);
    g_unlink(lt);
    return ok;
}

static gboolean t_readonly_save_as_preserves_source(const char *dir)
{
    (void)dir;
    const char *name = "read-only Save As preserves source buffer text";
    gboolean ok = TRUE;
    const gchar *source = "keep trailing  ";
    g_autofree gchar *exported = prepare_save_text(source, TRUE, TRUE, TRUE);
    CHECK(g_strcmp0(exported, source) == 0,
          "read-only export preserves trailing whitespace and final-newline state");
    g_autofree gchar *normal = prepare_save_text(source, FALSE, TRUE, TRUE);
    CHECK(g_strcmp0(normal, "keep trailing\n") == 0,
          "ordinary save still applies configured text cleanup");
    return ok;
}

static gboolean t_mid_save_race(const char *dir)
{
    const char *name = "mid-save replacement race (preload)";
    gboolean ok = TRUE;
    if (g_getenv("DEVEDIT_RACE_TEST") == NULL) {
        g_print("  [skip] %s: exercised by the save-race meson test\n", name);
        return TRUE;
    }
    g_autofree gchar *p = g_build_filename(dir, "race.txt", NULL);
    g_autofree gchar *repl = g_build_filename(dir, "race-repl.txt", NULL);
    g_autoptr(GError) e = NULL;
    CHECK(fixture_write(p, "same\n", 5), "fixture");
    struct stat st = {0};
    CHECK(g_stat(p, &st) == 0, "stat target");
    CHECK(fixture_write(repl, "same\n", 5), "replacement fixture");
    struct timespec ts[2];
    ts[0] = st.st_atim; ts[1] = st.st_mtim;
    CHECK(utimensat(AT_FDCWD, repl, ts, 0) == 0, "match replacement mtime");

    /* The preload shim swaps in a different inode (same size and mtime)
     * during the temporary file's fsync, i.e. after the initial stat and
     * before the pre-rename recheck. */
    setenv("DEVEDIT_RACE_SRC", repl, 1);
    setenv("DEVEDIT_RACE_DST", p, 1);
    SaveRequest *req = mk_req(p, "new\n", ENC_UTF8, FALSE, NL_LF, TRUE, NULL, FALSE);
    req->mtime_sec = stat_sec(&st);
    req->mtime_nsec = (guint64)st.st_mtim.tv_nsec;
    req->fsize = (guint64)st.st_size;
    g_autofree SaveResult *sr = save_sync(req, &e);
    unsetenv("DEVEDIT_RACE_SRC");
    unsetenv("DEVEDIT_RACE_DST");
    CHECK(!g_file_test(repl, G_FILE_TEST_EXISTS), "race interposer fired");
    CHECK(sr == NULL && g_error_matches(e, DEVEDIT_ERROR, DEV_ERR_EXTERNAL_CHANGE),
          "mid-save replacement is rejected");
    g_clear_error(&e);

    /* The _Overwrite retry clears check_mtime. Arm the shim again so the
     * target is replaced once more during the retry itself: the retry's
     * fresh initial stat would otherwise mask the consent gating. */
    g_autofree gchar *repl2 = g_build_filename(dir, "race-repl2.txt", NULL);
    CHECK(fixture_write(repl2, "same\n", 5), "second replacement fixture");
    CHECK(utimensat(AT_FDCWD, repl2, ts, 0) == 0, "match second replacement mtime");
    setenv("DEVEDIT_RACE_SRC", repl2, 1);
    setenv("DEVEDIT_RACE_DST", p, 1);
    g_clear_pointer(&sr, g_free);
    sr = save_sync(mk_req(p, "new\n", ENC_UTF8, FALSE, NL_LF, FALSE, NULL, FALSE), &e);
    unsetenv("DEVEDIT_RACE_SRC");
    unsetenv("DEVEDIT_RACE_DST");
    CHECK(!g_file_test(repl2, G_FILE_TEST_EXISTS), "race interposer fired on retry");
    CHECK(sr != NULL, "overwrite retry succeeds after replacement");
    g_clear_error(&e);
    g_autofree gchar *content = NULL;
    gsize len = 0;
    CHECK(g_file_get_contents(p, &content, &len, NULL) && len == 4 &&
          memcmp(content, "new\n", 4) == 0, "retry wrote the buffer");
    g_unlink(p);
    g_unlink(repl);
    g_unlink(repl2);
    return ok;
}

static gboolean t_readonly_save_requires_new_target(const char *dir)
{
    (void)dir;
    const char *name = "read-only Save As requires a different target";
    gboolean ok = TRUE;
    CHECK(!readonly_save_target_allowed(TRUE, FALSE, "/tmp/source.txt", "/tmp/source.txt"),
          "read-only Save is rejected");
    CHECK(!readonly_save_target_allowed(TRUE, TRUE, "/tmp/source.txt", "/tmp/source.txt"),
          "read-only Save As cannot overwrite the source path");
    CHECK(readonly_save_target_allowed(TRUE, TRUE, "/tmp/source.txt", "/tmp/export.txt"),
          "read-only Save As can export to a different path");
    CHECK(readonly_save_target_allowed(FALSE, FALSE, "/tmp/source.txt", "/tmp/source.txt"),
          "editable documents can save in place");
    return ok;
}

static gboolean t_mid_save_delete_race(const char *dir)
{
    const char *name = "mid-save deletion race (preload)";
    gboolean ok = TRUE;
    if (g_getenv("DEVEDIT_RACE_TEST") == NULL) {
        g_print("  [skip] %s: exercised by the save-race meson test\n", name);
        return TRUE;
    }
    g_autofree gchar *p = g_build_filename(dir, "del-race.txt", NULL);
    g_autoptr(GError) e = NULL;
    CHECK(fixture_write(p, "same\n", 5), "fixture");
    struct stat st = {0};
    CHECK(g_stat(p, &st) == 0, "stat target");

    /* Without consent: a target removed mid-save is an external change. */
    setenv("DEVEDIT_RACE_MODE", "delete", 1);
    setenv("DEVEDIT_RACE_DST", p, 1);
    SaveRequest *req = mk_req(p, "new\n", ENC_UTF8, FALSE, NL_LF, TRUE, NULL, FALSE);
    req->mtime_sec = stat_sec(&st);
    req->mtime_nsec = (guint64)st.st_mtim.tv_nsec;
    req->fsize = (guint64)st.st_size;
    g_autofree SaveResult *sr = save_sync(req, &e);
    unsetenv("DEVEDIT_RACE_MODE");
    unsetenv("DEVEDIT_RACE_DST");
    CHECK(!g_file_test(p, G_FILE_TEST_EXISTS), "interposer removed the target");
    CHECK(sr == NULL && g_error_matches(e, DEVEDIT_ERROR, DEV_ERR_EXTERNAL_CHANGE),
          "mid-save deletion is rejected without consent");
    g_clear_error(&e);

    /* With consent: recreate the target, remove it mid-save again; the
     * _Overwrite retry must recreate the file from the buffer. */
    CHECK(fixture_write(p, "same\n", 5), "re-fixture");
    setenv("DEVEDIT_RACE_MODE", "delete", 1);
    setenv("DEVEDIT_RACE_DST", p, 1);
    g_clear_pointer(&sr, g_free);
    sr = save_sync(mk_req(p, "new\n", ENC_UTF8, FALSE, NL_LF, FALSE, NULL, FALSE), &e);
    unsetenv("DEVEDIT_RACE_MODE");
    unsetenv("DEVEDIT_RACE_DST");
    CHECK(sr != NULL, "overwrite retry recreates a deleted target");
    g_clear_error(&e);
    g_autofree gchar *content = NULL;
    gsize len = 0;
    CHECK(g_file_get_contents(p, &content, &len, NULL) && len == 4 &&
          memcmp(content, "new\n", 4) == 0, "retry wrote the buffer");
    g_unlink(p);
    return ok;
}

static gboolean t_mid_save_symlink_race(const char *dir)
{
    const char *name = "mid-save symlink swap race (preload)";
    gboolean ok = TRUE;
    if (g_getenv("DEVEDIT_RACE_TEST") == NULL) {
        g_print("  [skip] %s: exercised by the save-race meson test\n", name);
        return TRUE;
    }
    g_autofree gchar *p = g_build_filename(dir, "sym-race.txt", NULL);
    g_autofree gchar *lt = g_build_filename(dir, "sym-race-target.txt", NULL);
    g_autoptr(GError) e = NULL;
    CHECK(fixture_write(lt, "secret\n", 7), "link target fixture");

    /* A symlink swapped in mid-save must be refused even without consent. */
    CHECK(fixture_write(p, "same\n", 5), "fixture");
    struct stat st = {0};
    CHECK(g_stat(p, &st) == 0, "stat target");
    setenv("DEVEDIT_RACE_MODE", "symlink", 1);
    setenv("DEVEDIT_RACE_SRC", lt, 1);
    setenv("DEVEDIT_RACE_DST", p, 1);
    SaveRequest *req = mk_req(p, "new\n", ENC_UTF8, FALSE, NL_LF, TRUE, NULL, FALSE);
    req->mtime_sec = stat_sec(&st);
    req->mtime_nsec = (guint64)st.st_mtim.tv_nsec;
    req->fsize = (guint64)st.st_size;
    g_autofree SaveResult *sr = save_sync(req, &e);
    unsetenv("DEVEDIT_RACE_MODE");
    unsetenv("DEVEDIT_RACE_SRC");
    unsetenv("DEVEDIT_RACE_DST");
    CHECK(g_file_test(p, G_FILE_TEST_IS_SYMLINK), "interposer swapped in a symlink");
    CHECK(sr == NULL && g_error_matches(e, DEVEDIT_ERROR, DEV_ERR_NOT_REGULAR),
          "mid-save symlink swap is refused");
    g_clear_error(&e);
    g_unlink(p);

    /* Consent must NOT allow following the swapped-in symlink. */
    CHECK(fixture_write(p, "same\n", 5), "re-fixture");
    setenv("DEVEDIT_RACE_MODE", "symlink", 1);
    setenv("DEVEDIT_RACE_SRC", lt, 1);
    setenv("DEVEDIT_RACE_DST", p, 1);
    g_clear_pointer(&sr, g_free);
    sr = save_sync(mk_req(p, "new\n", ENC_UTF8, FALSE, NL_LF, FALSE, NULL, FALSE), &e);
    unsetenv("DEVEDIT_RACE_MODE");
    unsetenv("DEVEDIT_RACE_SRC");
    unsetenv("DEVEDIT_RACE_DST");
    CHECK(sr == NULL && g_error_matches(e, DEVEDIT_ERROR, DEV_ERR_NOT_REGULAR),
          "consent does not allow a symlink target");
    g_clear_error(&e);
    g_autofree gchar *content = NULL;
    gsize len = 0;
    CHECK(g_file_get_contents(lt, &content, &len, NULL) && len == 7 &&
          memcmp(content, "secret\n", 7) == 0, "link target was not written through");
    g_unlink(p);
    g_unlink(lt);
    return ok;
}

static gboolean t_link_noreplace_fallback(const char *dir)
{
    const char *name = "link fallback installs without replacement";
    gboolean ok = TRUE;
    g_autofree gchar *tmp = g_build_filename(dir, "link-fallback-temp.txt", NULL);
    g_autofree gchar *path = g_build_filename(dir, "link-fallback-target.txt", NULL);
    g_autofree gchar *contents = NULL;
    CHECK(fixture_write(tmp, "ours\n", 5), "write fallback temporary file");
    CHECK(fixture_write(path, "theirs\n", 7), "create fallback competing target");
    errno = 0;
    CHECK(link_noreplace(tmp, path) != 0 && errno == EEXIST,
          "link fallback refuses an existing destination");
    CHECK(g_file_get_contents(path, &contents, NULL, NULL),
          "read fallback competing target");
    CHECK(g_strcmp0(contents, "theirs\n") == 0,
          "fallback preserves competing target contents");
    g_clear_pointer(&contents, g_free);
    g_unlink(path);
    CHECK(link_noreplace(tmp, path) == 0,
          "link fallback installs absent destination");
    CHECK(!g_file_test(tmp, G_FILE_TEST_EXISTS),
          "link fallback removes temporary path");
    CHECK(g_file_get_contents(path, &contents, NULL, NULL),
          "read fallback installed target");
    CHECK(g_strcmp0(contents, "ours\n") == 0,
          "fallback installed the expected bytes");
    g_unlink(path);
    g_unlink(tmp);
    return ok;
}

static int run_selftests(void)
{
    g_autoptr(GError) e = NULL;
    gchar *dir = g_dir_make_tmp("devedit-selftest-XXXXXX", &e);
    if (dir == NULL) {
        g_printerr("selftest: cannot create temp dir: %s\n", e->message);
        return 1;
    }
    gboolean (*tests[])(const char *) = {
        t_lf, t_crlf_nonl, t_cr, t_bom8, t_bom16, t_symlink, t_hardlink,
        t_mode0600, t_rodir, t_badutf8, t_nul, t_empty, t_oversize,
        t_fifo, t_external, t_mixed, t_newfile, t_backup, t_paste_eol,
        t_bom16be, t_mtime_ok, t_transform, t_word_count, t_mode_special,
        t_save_target_identity, t_save_target_mode_race,
        t_new_save_target_no_replace,
        t_link_noreplace_fallback,
        t_overwrite_consent, t_readonly_save_as_preserves_source,
        t_mid_save_race, t_readonly_save_requires_new_target,
        t_mid_save_delete_race, t_mid_save_symlink_race
    };
    int passed = 0, failed = 0;
    for (gsize i = 0; i < G_N_ELEMENTS(tests); i++) {
        if (tests[i](dir)) { passed++; g_print("[ok] test %u\n", (guint)(i + 1u)); }
        else failed++;
    }
    if (g_rmdir(dir) != 0)
        g_warning("selftest cleanup: cannot remove %s: %s", dir, g_strerror(errno));
    g_free(dir);
    g_print("selftest: %d passed, %d failed\n", passed, failed);
    return failed == 0 ? 0 : 1;
}

/* --------------------------- preferences --------------------------- */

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
} Prefs;

static Prefs prefs = {
    TRUE, 0, TRUE, TRUE, TRUE, 80u, TRUE, 4u, FALSE, TRUE, TRUE, TRUE, TRUE, 0,
    1100, 750, FALSE, FALSE, FALSE, FALSE, TRUE
};
static gchar *workspace_root;

static gchar *recent_paths[MAX_RECENT];
static gint recent_count = 0;
static gchar *session_paths[MAX_SESSION];
static gint session_count = 0;
static gint session_lines[MAX_SESSION];
static gint session_flags[MAX_SESSION];

static gchar *prefs_path(void)
{
    return g_build_filename(g_get_user_config_dir(), "devedit", "devedit.conf", NULL);
}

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

static void prefs_load(void)
{
    g_autofree gchar *path = prefs_path();
    GKeyFile *kf = g_key_file_new();
    g_autoptr(GError) e = NULL;
    if (g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, &e)) {
        workspace_root = g_key_file_get_string(kf, "workspace", "root", NULL);
        prefs.dark            = kf_bool(kf, "dark", TRUE);
        prefs.theme           = kf_int(kf, "theme", 0, 0, N_THEMES - 1);
        prefs.line_numbers    = kf_bool(kf, "line-numbers", TRUE);
        prefs.highlight_line  = kf_bool(kf, "highlight-line", TRUE);
        prefs.right_margin    = kf_bool(kf, "right-margin", TRUE);
        prefs.margin_pos      = kf_uint(kf, "margin-pos", 80u, 1u, 1000u);
        prefs.insert_spaces   = kf_bool(kf, "insert-spaces", TRUE);
        prefs.tab_width       = kf_uint(kf, "tab-width", 4u, 1u, 16u);
        prefs.whitespace      = kf_bool(kf, "whitespace", FALSE);
        prefs.indent_guides   = kf_bool(kf, "indent-guides", TRUE);
        prefs.wrap            = kf_bool(kf, "wrap", TRUE);
        prefs.bracket_match   = kf_bool(kf, "bracket-match", TRUE);
        prefs.auto_indent     = kf_bool(kf, "auto-indent", TRUE);
        prefs.font_delta      = kf_int(kf, "font-delta", 0, -5, 24);
        prefs.win_w           = kf_int(kf, "win-w", 1100, 400, 10000);
        prefs.win_h           = kf_int(kf, "win-h", 750, 300, 10000);
        prefs.backup_on_save  = kf_bool(kf, "backup-on-save", FALSE);
        prefs.trim_trailing   = kf_bool(kf, "trim-trailing", FALSE);
        prefs.final_newline   = kf_bool(kf, "final-newline", FALSE);
        prefs.auto_save       = kf_bool(kf, "auto-save", FALSE);
        prefs.minimap         = kf_bool(kf, "minimap", TRUE);
        gsize rn = 0;
        g_auto(GStrv) rlist = g_key_file_get_string_list(kf, "recent", "files", &rn, NULL);
        if (rlist != NULL) {
            for (gsize i = 0; i < rn && recent_count < MAX_RECENT; i++) {
                if (rlist[i] != NULL && rlist[i][0] != 0)
                    recent_paths[recent_count++] = g_strdup(rlist[i]);
            }
        }
        gsize sn = 0;
        g_auto(GStrv) slist = g_key_file_get_string_list(kf, "session", "files", &sn, NULL);
        if (slist != NULL) {
            for (gsize i = 0; i < sn && session_count < MAX_SESSION; i++) {
                if (slist[i] != NULL && slist[i][0] != 0)
                    session_paths[session_count++] = g_strdup(slist[i]);
            }
        }
        gsize ln = 0;
        g_auto(GStrv) llist = g_key_file_get_string_list(kf, "session", "lines", &ln, NULL);
        if (llist != NULL) {
            for (gsize i = 0; i < ln && i < (gsize)session_count; i++)
                session_lines[i] = (gint)g_ascii_strtoll(llist[i], NULL, 10);
        }
        gsize fn = 0;
        g_auto(GStrv) flist = g_key_file_get_string_list(kf, "session", "flags", &fn, NULL);
        if (flist != NULL) {
            for (gsize i = 0; i < fn && i < (gsize)session_count; i++)
                session_flags[i] = (gint)g_ascii_strtoll(flist[i], NULL, 10);
        }
    }
    g_key_file_free(kf);
}

static void prefs_save(void)
{
    GKeyFile *kf = g_key_file_new();
    if (workspace_root != NULL)
        g_key_file_set_string(kf, "workspace", "root", workspace_root);
    g_key_file_set_boolean(kf, "view", "dark", prefs.dark);
    g_key_file_set_integer(kf, "view", "theme", prefs.theme);
    g_key_file_set_boolean(kf, "view", "line-numbers", prefs.line_numbers);
    g_key_file_set_boolean(kf, "view", "highlight-line", prefs.highlight_line);
    g_key_file_set_boolean(kf, "view", "right-margin", prefs.right_margin);
    g_key_file_set_uint64(kf, "view", "margin-pos", prefs.margin_pos);
    g_key_file_set_boolean(kf, "view", "insert-spaces", prefs.insert_spaces);
    g_key_file_set_uint64(kf, "view", "tab-width", prefs.tab_width);
    g_key_file_set_boolean(kf, "view", "whitespace", prefs.whitespace);
    g_key_file_set_boolean(kf, "view", "indent-guides", prefs.indent_guides);
    g_key_file_set_boolean(kf, "view", "wrap", prefs.wrap);
    g_key_file_set_boolean(kf, "view", "bracket-match", prefs.bracket_match);
    g_key_file_set_boolean(kf, "view", "auto-indent", prefs.auto_indent);
    g_key_file_set_integer(kf, "view", "font-delta", prefs.font_delta);
    g_key_file_set_integer(kf, "view", "win-w", prefs.win_w);
    g_key_file_set_integer(kf, "view", "win-h", prefs.win_h);
    g_key_file_set_boolean(kf, "view", "backup-on-save", prefs.backup_on_save);
    g_key_file_set_boolean(kf, "view", "trim-trailing", prefs.trim_trailing);
    g_key_file_set_boolean(kf, "view", "final-newline", prefs.final_newline);
    g_key_file_set_boolean(kf, "view", "auto-save", prefs.auto_save);
    g_key_file_set_boolean(kf, "view", "minimap", prefs.minimap);
    g_key_file_set_string_list(kf, "recent", "files",
                               (const gchar * const *)recent_paths,
                               (gsize)recent_count);
    g_key_file_set_string_list(kf, "session", "files",
                               (const gchar * const *)session_paths,
                               (gsize)session_count);
    g_auto(GStrv) session_line_list = g_new0(gchar *, session_count + 1);
    for (gint i = 0; i < session_count; i++)
        session_line_list[i] = g_strdup_printf("%d", session_lines[i]);
    g_key_file_set_string_list(kf, "session", "lines",
                               (const gchar * const *)session_line_list,
                               (gsize)session_count);
    g_auto(GStrv) session_flag_list = g_new0(gchar *, session_count + 1);
    for (gint i = 0; i < session_count; i++)
        session_flag_list[i] = g_strdup_printf("%d", session_flags[i]);
    g_key_file_set_string_list(kf, "session", "flags",
                               (const gchar * const *)session_flag_list,
                               (gsize)session_count);
    gsize len = 0;
    g_autofree gchar *data = g_key_file_to_data(kf, &len, NULL);
    g_autofree gchar *path = prefs_path();
    g_autofree gchar *dir = g_path_get_dirname(path);
    if (g_mkdir_with_parents(dir, 0700) == 0 && data != NULL) {
        g_autoptr(GError) e = NULL;
        if (!g_file_set_contents(path, data, (gssize)len, &e))
            g_warning("cannot save preferences: %s", e->message);
    }
    g_key_file_free(kf);
}

static void recent_push(const char *path)
{
    if (path == NULL || path[0] == 0) return;
    for (gint i = 0; i < recent_count; i++) {
        if (g_strcmp0(recent_paths[i], path) == 0) {
            g_free(recent_paths[i]);
            for (gint j = i; j < recent_count - 1; j++)
                recent_paths[j] = recent_paths[j + 1];
            recent_count--;
            break;
        }
    }
    if (recent_count >= MAX_RECENT) {
        g_free(recent_paths[recent_count - 1]);
        recent_count--;
    }
    for (gint i = recent_count; i > 0; i--)
        recent_paths[i] = recent_paths[i - 1];
    recent_paths[0] = g_strdup(path);
    recent_count++;
    prefs_save();
}

/* ------------------------------- Doc ------------------------------- */

typedef struct _Doc Doc;
typedef void (*SaveDoneCb)(Doc *doc, gboolean ok, gpointer user_data);

struct _Doc {
    gint refcount;
    GtkWidget *view;
    GtkSourceBuffer *buffer;
    GtkSourceFile *sfile;
    GtkSourceSearchContext *search;
    DevBookmarks *bookmarks;
    GtkSourceSearchSettings *sset;
    GCancellable *cancel;
    gboolean io_busy, saving, detached, huge, mixed_nl;
    gboolean read_only;   /* user choice; survives load, save and reload */
    gboolean bom;
    gint encoding, newline;
    gboolean indent_spaces;
    guint indent_width;
    guint64 edit_gen, save_gen;
    gboolean pinned;
    gchar *path;
    gchar *label;
    GtkWidget *tab_label;
    GtkWidget *tab_close;
    GtkWidget *breadcrumb;
    GtkWidget *page;
    GtkWidget *hint;
    GtkWidget *minimap;
    gboolean block_active, block_dragging, block_mutating;
    RectPos block_anchor, block_current;
    MultiCur *multicur;
    guint recovery_timer;
    gchar *recovery_file;
    guint rainbow_timer;
    guint64 mtime_sec, mtime_nsec, fsize;
    guint32 mode;
    guint64 nlink;
    gint jump_line;
    gboolean force_mtime_once, allow_hardlink_once, save_is_as;
    gboolean auto_save_attempt;
    gchar *save_target;
    SaveDoneCb save_cb;
    gpointer save_cb_data;
};

static Doc *doc_ref(Doc *d) { d->refcount++; return d; }
static void doc_unref(Doc *d);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(Doc, doc_unref)

typedef struct {
    GtkWidget *window, *notebook;
    GtkWidget *sidebar, *sidebar_stack, *project_search;
    GtkWidget *explore_button, *search_button;
    GtkWidget *editor_paned, *split_scroll;
    Doc *split_doc;
    GtkWidget *split_view;
    GtkWidget *split_minimap;
    WorkspaceExplorer *explorer;
    GtkWidget *pos_label, *enc_label, *nl_label, *ins_label, *lang_label, *indent_label;
    GtkWidget *position_control, *ins_control, *indent_control, *encoding_control, *newline_control, *language_control;
    GtkWidget *warn_bar, *warn_label;
    GtkWidget *save_item, *save_as_item, *save_btn;
    GtkWidget *wrap_item, *white_item, *guides_item, *ln_item, *hl_item, *marg_item;
    GtkWidget *minimap_item;
    GtkWidget *search_bar, *search_entry, *replace_row, *replace_entry;
    GtkWidget *s_case, *s_word, *s_regex, *s_wrap, *count_label, *search_msg;
    GtkWidget *theme_items[N_THEMES];
    gint n_theme_items;
    GList *closed_paths;
    GtkAccelGroup *accel;
    GtkCssProvider *font_css;
    gboolean quitting;
    gboolean save_all_active;
    gboolean ui_updating;
    gboolean project_focus;
    gboolean sidebar_updating;
    guint untitled_counter;
} App;

static App app;
static GList *all_docs;
static GPtrArray *saving_docs;

static Doc *current_doc(void);
static void refresh_ui(void);
static void update_tab_label(Doc *d);
static void new_untitled(void);
static void detach_doc(Doc *d);
static void start_save(Doc *d, const char *target, gboolean is_as,
                       SaveDoneCb cb, gpointer cb_data);
static gchar *save_as_choose(Doc *d);
static void show_error_dialog(const char *primary, const char *secondary);
static gboolean confirm_dialog(const char *primary, const char *secondary,
                               const char *accept_label);
static void open_file_flow(const char *raw, gint line);
static void apply_view_prefs(Doc *d);
static void apply_theme(void);
static void rebuild_font_css(void);
static void apply_doc_theme(Doc *d);
static void update_position_label(Doc *d);
static void set_status_accessible_description(GtkWidget *widget,
                                               const gchar *description);
static void on_occurrences_changed(GObject *o, GParamSpec *p, gpointer data);
static void closed_push(const char *path);
static void search_apply_settings(void);
static void search_update_count(void);
static void schedule_search_highlight(void);
static void search_show(gboolean with_replace);
static void search_hide(void);
static void search_go(gboolean backward);
static void search_replace_one(void);
static void search_replace_all(void);
static void cmd_duplicate_line(Doc *d);
static void cmd_move_line(Doc *d, gint dir);
static void cmd_indent(Doc *d, gboolean unindent);
static void cmd_toggle_comment(Doc *d);
static void cmd_goto_line(void);
static void cmd_reopen_closed(void);
static void cmd_reload(void);
static void show_shortcuts(void);
static void cmd_palette_open(void);
static void cmd_cycle_theme(void);
static void cmd_qopen(void);
static void cmd_delete_line(Doc *d);
static void cmd_kill_line(Doc *d);
static void cmd_join_lines(Doc *d);
static void cmd_trim_trailing(Doc *d);
static void cmd_complete(Doc *d);
static void cmd_delete_word_forward(Doc *d);
static void cmd_delete_word_backward(Doc *d);
static void cmd_move_word(Doc *d, gint direction);
static void cmd_change_case(Doc *d, DevEditCaseMode mode);
static void cmd_sort_lines(Doc *d);
static void cmd_kill_backward(Doc *d);
static void cmd_match_bracket(Doc *d);
static void cmd_toggle_readonly(Doc *d);
static void cmd_count_words(Doc *d);
static void cmd_select_all(Doc *d);
static void cmd_toggle_bookmark(Doc *d);
static void cmd_bookmark_next(Doc *d, gboolean forward);
static void cmd_show_bookmarks(Doc *d);
static void cmd_clear_bookmarks(Doc *d);
static void cmd_open_line(Doc *d, gboolean above);
static void cmd_search_word_at_cursor(void);
static void cmd_copy_path(Doc *d);
static void show_transient_message(const char *msg);
static void on_theme_selected(GtkCheckMenuItem *item, gpointer data);
static void recent_populate_menu(GtkWidget *menu);
static void on_recent_activate(GtkMenuItem *item, gpointer data);
static void on_recent_clear(GtkMenuItem *item, gpointer data);
static void zoom_by(gint delta);
static gboolean on_view_scroll(GtkWidget *view, GdkEventScroll *ev, gpointer data);
static gboolean on_ins_clicked(GtkWidget *w, GdkEventButton *ev, gpointer data);
static void build_ui(void);
static void build_search_bar(GtkWidget *vbox);
static void close_split(void);
static void on_open_folder(GtkWidget *widget, gpointer data);
static void on_refresh_workspace(GtkWidget *widget, gpointer data);
static void on_sidebar_toggle(GtkWidget *widget, gpointer data);
static void on_sidebar_page(GtkWidget *widget, gpointer data);
static void show_sidebar_page(gboolean search);
static void on_split(GtkWidget *widget, gpointer data);
static void recovery_schedule(Doc *d);
static void recovery_cancel_timer(Doc *d);
static void rainbow_schedule(Doc *d);
static void rainbow_cancel_timer(Doc *d);
static void rainbow_retheme(void);

static DevMru tab_mru; /* MRU tab order for Ctrl+Tab switching */

static gboolean on_pair_key(GtkWidget *view, GdkEventKey *event, gpointer data)
{
    (void)data;
    GtkSourceBuffer *buffer = GTK_SOURCE_BUFFER(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)));
    if (gtk_source_buffer_get_language(buffer) == NULL) return FALSE;
    return dev_edit_handle_pair_key(GTK_TEXT_VIEW(view), event);
}

static gboolean on_draw_indent_guides(GtkWidget *widget, cairo_t *cr,
                                           gpointer data)
{
    Doc *d = data;
    if (d == NULL || d->detached || d->huge || !prefs.indent_guides ||
        d->indent_width == 0)
        return FALSE;

    GtkTextView *view = GTK_TEXT_VIEW(widget);
    GdkRectangle visible;
    gtk_text_view_get_visible_rect(view, &visible);
    GtkTextIter line;
    gint line_top = 0;
    gtk_text_view_get_line_at_y(view, &line, visible.y, &line_top);
    (void)line_top;
    const gint visible_bottom = visible.y + visible.height;

    GdkRGBA guide;
    gtk_style_context_get_color(gtk_widget_get_style_context(widget),
                                GTK_STATE_FLAG_NORMAL, &guide);

    const guint tab_width = MAX(1u, d->indent_width);
    cairo_save(cr);
    cairo_set_source_rgba(cr, guide.red, guide.green, guide.blue, 0.55);
    cairo_set_line_width(cr, 1.0);

    do {
        gint line_y = 0, line_height = 0;
        gtk_text_view_get_line_yrange(view, &line, &line_y, &line_height);
        if (line_y > visible_bottom) break;

        GtkTextIter scan = line;
        guint columns = 0;
        while (!gtk_text_iter_ends_line(&scan)) {
            gunichar ch = gtk_text_iter_get_char(&scan);
            if (ch == ' ')
                columns++;
            else if (ch == '\t')
                columns += tab_width - (columns % tab_width);
            else
                break;
            if (!gtk_text_iter_forward_char(&scan)) break;
            if (columns >= 256u) break;
        }

        for (guint level = tab_width; level <= columns && level <= 256u;
             level += tab_width) {
            GtkTextIter guide_iter = line;
            guint column = 0;
            while (column < level && !gtk_text_iter_ends_line(&guide_iter)) {
                gunichar ch = gtk_text_iter_get_char(&guide_iter);
                if (ch == ' ')
                    column++;
                else if (ch == '\t')
                    column += tab_width - (column % tab_width);
                else
                    break;
                if (!gtk_text_iter_forward_char(&guide_iter)) break;
            }

            GdkRectangle location;
            gtk_text_view_get_iter_location(view, &guide_iter, &location);
            gint x1 = 0, y1 = 0, x2 = 0, y2 = 0;
            gtk_text_view_buffer_to_window_coords(view, GTK_TEXT_WINDOW_WIDGET,
                location.x, line_y, &x1, &y1);
            gtk_text_view_buffer_to_window_coords(view, GTK_TEXT_WINDOW_WIDGET,
                location.x, line_y + line_height, &x2, &y2);
            cairo_move_to(cr, (gdouble)x1 + 0.5, (gdouble)y1);
            cairo_line_to(cr, (gdouble)x2 + 0.5, (gdouble)y2);
        }
    } while (gtk_text_iter_forward_line(&line));

    cairo_stroke(cr);
    cairo_restore(cr);
    return FALSE;
}

static void doc_unref(Doc *d)
{
    if (d == NULL) return;
    g_assert(d->refcount > 0);
    d->refcount--;
    if (d->refcount > 0) return;
    if (d->buffer != NULL)
        g_signal_handlers_disconnect_by_data(d->buffer, d);
    if (d->view != NULL)
        g_signal_handlers_disconnect_by_data(d->view, d);
    if (d->search != NULL)
        g_signal_handlers_disconnect_by_data(d->search, d);
    all_docs = g_list_remove(all_docs, d);
    recovery_cancel_timer(d);
    rainbow_cancel_timer(d);
    dev_mru_forget(&tab_mru, d);
    g_clear_pointer(&d->recovery_file, g_free);
    if (d->minimap != NULL)
        g_object_remove_weak_pointer(G_OBJECT(d->minimap), (gpointer *)&d->minimap);
    multicur_free(d->multicur);
    d->multicur = NULL;
    g_clear_object(&d->view);
    dev_bookmarks_free(d->bookmarks);
    g_clear_object(&d->buffer);
    g_clear_object(&d->sfile);
    g_clear_object(&d->search);
    g_clear_object(&d->sset);
    g_clear_object(&d->cancel);
    g_free(d->path);
    g_free(d->label);
    g_free(d->save_target);
    g_free(d);
}

static void on_modified_changed(GtkTextBuffer *b, gpointer data)
{
    (void)b;
    Doc *d = data;
    if (d->detached) return;
    update_tab_label(d);
    if (current_doc() == d) refresh_ui();
}

static void update_doc_hint(Doc *d)
{
    if (d == NULL || d->hint == NULL || d->buffer == NULL) return;
    gboolean empty = gtk_text_buffer_get_char_count(GTK_TEXT_BUFFER(d->buffer)) == 0;
    gtk_widget_set_visible(d->hint, empty && !d->detached);
}

static void on_buffer_changed(GtkTextBuffer *b, gpointer data)
{
    (void)b;
    Doc *d = data;
    d->edit_gen++;
    if (d->block_active && !d->block_mutating)
        d->block_active = FALSE;
    recovery_schedule(d);
    rainbow_schedule(d);
    update_doc_hint(d);
    if (current_doc() == d && app.search_bar != NULL &&
        gtk_widget_get_visible(app.search_bar))
        schedule_search_highlight();
}

static void update_position_label(Doc *d)
{
    if (d->detached || app.pos_label == NULL) return;
    GtkTextBuffer *b = GTK_TEXT_BUFFER(d->buffer);
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_mark(b, &it, gtk_text_buffer_get_insert(b));
    GtkTextIter s, e;
    if (gtk_text_buffer_get_selection_bounds(b, &s, &e)) {
        g_autofree gchar *sel = gtk_text_buffer_get_text(b, &s, &e, FALSE);
        gsize words = 0, chars = 0;
        dev_document_count(sel, &words, &chars);
        g_autofree gchar *t = g_strdup_printf("Ln %d, Col %d  ·  %zu words, %zu chars selected",
            gtk_text_iter_get_line(&it) + 1,
            gtk_text_iter_get_line_offset(&it) + 1, words, chars);
        gtk_label_set_text(GTK_LABEL(app.pos_label), t);
        set_status_accessible_description(app.position_control, t);
    } else {
        g_autofree gchar *t = g_strdup_printf("Ln %d, Col %d",
            gtk_text_iter_get_line(&it) + 1,
            gtk_text_iter_get_line_offset(&it) + 1);
        gtk_label_set_text(GTK_LABEL(app.pos_label), t);
        set_status_accessible_description(app.position_control, t);
    }
}

static void on_mark_set(GtkTextBuffer *b, GtkTextIter *loc, GtkTextMark *mark,
                        gpointer data)
{
    (void)loc;
    Doc *d = data;
    if (d->detached || current_doc() != d) return;
    if (mark == gtk_text_buffer_get_insert(b) ||
        mark == gtk_text_buffer_get_selection_bound(b))
        update_position_label(d);
}

static void on_overwrite(GObject *obj, GParamSpec *pspec, gpointer data)
{
    (void)obj; (void)pspec;
    Doc *d = data;
    if (!d->detached && current_doc() == d) refresh_ui();
}

static void apply_view_prefs(Doc *d)
{
    GtkSourceView *v = GTK_SOURCE_VIEW(d->view);
    gtk_source_view_set_show_line_numbers(v, prefs.line_numbers);
    gtk_source_view_set_highlight_current_line(v, prefs.highlight_line);
    gtk_source_view_set_auto_indent(v, prefs.auto_indent);
    gtk_source_view_set_show_right_margin(v, prefs.right_margin);
    gtk_source_view_set_right_margin_position(v, prefs.margin_pos);
    gtk_source_view_set_insert_spaces_instead_of_tabs(v, d->indent_spaces);
    gtk_source_view_set_tab_width(v, d->indent_width);
    gtk_source_view_set_indent_width(v, d->indent_spaces ? (gint)d->indent_width : -1);
    gtk_source_buffer_set_highlight_matching_brackets(d->buffer, prefs.bracket_match);
    GtkSourceSpaceDrawer *sd = gtk_source_view_get_space_drawer(v);
    gtk_source_space_drawer_set_types_for_locations(sd, GTK_SOURCE_SPACE_LOCATION_ALL,
        prefs.whitespace ? GTK_SOURCE_SPACE_TYPE_ALL : GTK_SOURCE_SPACE_TYPE_NONE);
    gtk_source_space_drawer_set_enable_matrix(sd, prefs.whitespace);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(d->view),
        (prefs.wrap && !d->huge) ? GTK_WRAP_WORD_CHAR : GTK_WRAP_NONE);
    gtk_widget_queue_draw(d->view);
    GtkSourceLanguage *lang = gtk_source_buffer_get_language(d->buffer);
    gtk_source_buffer_set_highlight_syntax(d->buffer, lang != NULL && !d->huge);
    if (d->huge) {
        gtk_source_view_set_highlight_current_line(v, FALSE);
        gtk_source_buffer_set_highlight_matching_brackets(d->buffer, FALSE);
        gtk_source_space_drawer_set_enable_matrix(
            gtk_source_view_get_space_drawer(v), FALSE);
    }
}

/* ------------------------------ themes ----------------------------- */
/* Six curated dark palettes. Each theme ships its own GtkSourceView style
 * scheme (data/styles/) so the editor canvas, gutter, current line and
 * selection match the chrome exactly. Scheme ids are resolved from
 * DEEDIT_STYLES_DIR; unknown ids fall back to oblivion. */

typedef struct {
    const char *name, *scheme;
    gboolean dark;
    const char *bg, *surface, *overlay, *border, *hover;
    const char *text, *muted;
    const char *accent, *accent2;
    const char *ok, *warn, *danger, *info;
} ThemeDef;

static const ThemeDef themes[N_THEMES] = {
  { "DevEdit Graphite", "devedit-graphite", TRUE,
    "#2e3436", "#252831", "#303440", "#424758", "#383d4d",
    "#e0e1eb", "#a2a6bc",
    "#8b9dff", "#4ec9b0",
    "#89d185", "#e5c07b", "#e06c75", "#61afef" },
  { "Dracula", "devedit-dracula", TRUE,
    "#282a36", "#21222c", "#383b4d", "#44475a", "#44475a",
    "#f8f8f2", "#6272a4",
    "#bd93f9", "#ff79c6",
    "#50fa7b", "#f1fa8c", "#ff5555", "#8be9fd" },
  { "Catppuccin Mocha", "devedit-catppuccin-mocha", TRUE,
    "#1e1e2e", "#181825", "#313244", "#45475a", "#45475a",
    "#cdd6f4", "#9399b2",
    "#89b4fa", "#cba6f7",
    "#a6e3a1", "#f9e2af", "#f38ba8", "#89dceb" },
  { "Nord", "devedit-nord", TRUE,
    "#2e3440", "#272c36", "#3b4252", "#434c5e", "#434c5e",
    "#d8dee9", "#7b88a1",
    "#88c0d0", "#81a1c1",
    "#a3be8c", "#ebcb8b", "#bf616a", "#81a1c1" },
  { "Tokyo Night", "devedit-tokyo-night", TRUE,
    "#1a1b26", "#16161e", "#24283b", "#3b4261", "#2f3548",
    "#c0caf5", "#7982a9",
    "#7aa2f7", "#bb9af7",
    "#9ece6a", "#e0af68", "#f7768e", "#7dcfff" },
  { "One Dark", "devedit-one-dark", TRUE,
    "#282c34", "#21252b", "#2c313c", "#3e4451", "#3e4451",
    "#abb2bf", "#7f848e",
    "#61afef", "#c678dd",
    "#98c379", "#e5c07b", "#e06c75", "#56b6c2" },
};

static const ThemeDef *cur_theme(void)
{
    return &themes[CLAMP(prefs.theme, 0, N_THEMES - 1)];
}

static gchar *theme_css(void)
{
    const ThemeDef *t = cur_theme();
    gint size = 11 + prefs.font_delta;
    if (size < 6) size = 6;
    GString *s = g_string_new(NULL);
    g_string_append_printf(s,
        "textview, sourceview { font-family: monospace; font-size: %dpt; }\n"
        "window { background-color: %s; color: %s; }\n",
        size, t->bg, t->text);
    g_string_append_printf(s,
        "menubar { background-color: %s; border-bottom: 1px solid %s; padding: 0; }\n"
        "menubar > menuitem { color: %s; padding: 6px 12px; border-radius: 0; }\n"
        "menubar > menuitem:hover { background-color: %s; color: %s; }\n",
        t->surface, t->border, t->muted, t->overlay, t->text);
    g_string_append_printf(s,
        "menu { background-color: %s; border: 1px solid %s; padding: 6px; }\n"
        "menu menuitem { color: %s; padding: 6px 12px; border-radius: 6px; }\n"
        "menu menuitem:hover { background-color: %s; color: %s; }\n"
        "menu menuitem:disabled { color: %s; }\n"
        "menu separator { background-color: %s; min-height: 1px; margin: 4px 8px; }\n",
        t->overlay, t->border, t->text, t->accent, t->bg, t->muted, t->border);
    g_string_append_printf(s,
        "toolbar { background-color: %s; border-bottom: 1px solid %s; padding: 4px 8px; }\n"
        "toolbar button, toolbar toolbutton { background-image: none;"
        " background-color: transparent; border: 1px solid transparent;"
        " border-radius: 6px; padding: 4px 6px; color: %s; }\n"
        "toolbar button:hover, toolbar toolbutton:hover { background-color: %s;"
        " border-color: %s; color: %s; }\n",
        t->surface, t->border, t->muted, t->overlay, t->border, t->text);
    /* Tabs: the active tab uses the editor background so it merges with the
     * text area; a 2px accent strip on top marks it (VS Code / Codium style). */
    g_string_append_printf(s,
        "notebook header { background-color: %s; border-bottom: 1px solid %s; }\n"
        "notebook tab { background-color: %s; border-radius: 0;"
        " border-top: 2px solid transparent; padding: 7px 14px; margin: 0; }\n"
        "notebook tab:hover { background-color: %s; }\n"
        "notebook tab:checked { background-color: %s; border-top: 2px solid %s; }\n"
        "notebook tab label { color: %s; }\n"
        "notebook tab:checked label { color: %s; font-weight: 600; }\n",
        t->surface, t->border, t->overlay, t->hover, t->bg, t->accent,
        t->muted, t->text);
    g_string_append_printf(s,
        "notebook tab button { background: transparent; border: none;"
        " border-radius: 4px; padding: 2px; min-width: 18px; min-height: 18px;"
        " color: %s; }\n"
        "notebook tab button:hover { background-color: %s; color: %s; }\n",
        t->muted, t->border, t->text);
    g_string_append_printf(s,
        "notebook > stack { background-color: %s; }\n"
        "viewport { background-color: %s; }\n"
        "list { background-color: %s; color: %s; }\n"
        "frame, .frame { border: 1px solid %s; }\n"
        "selection { background-color: %s; color: %s; }\n",
        t->bg, t->bg, t->surface, t->text, t->border, t->accent, t->bg);
    g_string_append_printf(s,
        "button { background-image: none; background-color: %s; color: %s;"
        " border: 1px solid %s; border-radius: 6px; padding: 5px 12px; }\n"
        "button:hover { background-color: %s; border-color: %s; color: %s; }\n"
        "button:active { background-color: %s; }\n"
        "button:checked { background-color: %s; border-color: %s; color: %s; }\n"
        "button:disabled { background-color: %s; color: %s;"
        " border-color: %s; opacity: 0.55; }\n",
        t->overlay, t->text, t->border, t->hover, t->accent, t->text,
        t->border, t->accent, t->accent, t->bg,
        t->surface, t->muted, t->border);
    g_string_append_printf(s,
        "entry { background-color: %s; color: %s; border: 1px solid %s;"
        " border-radius: 6px; padding: 5px 8px; }\n"
        "entry:focus { border-color: %s; }\n"
        "entry:disabled { color: %s; }\n"
        "entry selection { background-color: %s; color: %s; }\n",
        t->overlay, t->text, t->border, t->accent, t->muted, t->accent, t->bg);
    g_string_append_printf(s,
        "combobox button { padding: 4px 8px; }\n"
        "combobox arrow { color: %s; }\n"
        "checkbutton { color: %s; }\n"
        "checkbutton check { background-color: %s; border: 1px solid %s;"
        " border-radius: 4px; }\n"
        "checkbutton check:checked { background-color: %s;"
        " border-color: %s; color: %s; }\n"
        "radiobutton { color: %s; }\n",
        t->muted, t->muted, t->bg, t->border, t->accent, t->accent, t->bg, t->muted);
    g_string_append_printf(s,
        "scrollbar { background-color: transparent; border: none; }\n"
        "scrollbar trough { background-color: transparent; }\n"
        "scrollbar slider { background-color: %s; border-radius: 8px;"
        " min-width: 8px; min-height: 8px; margin: 2px; }\n"
        "scrollbar slider:hover { background-color: %s; }\n"
        "scrollbar slider:active { background-color: %s; }\n",
        t->border, t->muted, t->accent);
    g_string_append_printf(s,
        ".devedit-status { background-color: %s; border-top: 2px solid %s;"
        " padding: 4px 10px; }\n"
        ".devedit-status label { color: %s; font-size: 9pt; }\n"
        ".devedit-status .pos { font-family: monospace; color: %s; }\n"
        ".devedit-search { background-color: %s; border-bottom: 1px solid %s;"
        " padding: 8px 10px; }\n"
        ".devedit-search entry { min-width: 220px; }\n"
        ".devedit-count { color: %s; font-size: 9pt; font-family: monospace; }\n"
        ".devedit-err { color: %s; font-size: 9pt; }\n",
        t->overlay, t->accent, t->muted, t->text, t->surface, t->border,
        t->accent2, t->danger);
    g_string_append_printf(s,
        ".devedit-palette { background-color: %s; border: 1px solid %s;"
        " border-radius: 10px; }\n"
        ".devedit-palette entry { border-radius: 8px; margin: 8px; }\n"
        ".devedit-palette list { background-color: transparent; }\n"
        ".devedit-palette row { padding: 8px 12px; border-radius: 6px; }\n"
        ".devedit-palette row:hover { background-color: %s; }\n"
        ".devedit-palette row:selected { background-color: %s; color: %s; }\n"
        ".devedit-palette .accel { color: %s; font-size: 9pt; }\n",
        t->overlay, t->border, t->hover, t->accent, t->bg, t->muted);
    g_string_append_printf(s,
        "infobar.warning { background-color: %s; }\n"
        "infobar.warning label { color: #1b1b1b; }\n"
        "infobar.error { background-color: %s; }\n"
        "infobar.error label { color: #ffffff; }\n",
        t->warn, t->danger);
    g_string_append_printf(s,
        "tooltip { background-color: %s; color: %s; border: 1px solid %s;"
        " border-radius: 6px; padding: 6px 8px; }\n",
        t->overlay, t->text, t->border);
    g_string_append_printf(s,
        "dialog { background-color: %s; }\n"
        "dialog label { color: %s; }\n",
        t->bg, t->text);
    DevEditAppearancePalette palette = {
        t->bg, t->surface, t->overlay, t->border,
        t->hover, t->text, t->muted, t->accent
    };
    devedit_appearance_append_css(s, &palette);
    g_string_append_printf(s,
        ".devedit-topbar { background-color: %s; border-bottom: 1px solid %s; padding: 5px 12px; }\n"
        ".devedit-brand { background-image: none; background-color: transparent;"
        " border: none; box-shadow: none; color: %s; font-size: 12pt;"
        " font-weight: 700; padding: 3px 9px; border-radius: 6px; }\n"
        ".devedit-brand:hover { background-color: %s; }\n"
        ".devedit-topbar button { padding: 3px 9px; border-radius: 6px; }\n"
        ".devedit-hint { color: %s; font-size: 12pt; }\n",
        t->surface, t->border, t->accent, t->hover, t->muted);
    g_string_append_printf(s,
        ".devedit-minimap { border-left: 1px solid %s; }\n", t->border);
    return g_string_free(s, FALSE);
}

static void cairo_rounded_rect(cairo_t *cr, double x, double y,
                               double w, double h, double r)
{
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -G_PI_2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, G_PI_2);
    cairo_arc(cr, x + r, y + h - r, r, G_PI_2, G_PI);
    cairo_arc(cr, x + r, y + r, r, G_PI, G_PI + G_PI_2);
    cairo_close_path(cr);
}

static void cairo_set_rgba(cairo_t *cr, const char *color)
{
    GdkRGBA rgba;
    if (gdk_rgba_parse(&rgba, color))
        cairo_set_source_rgba(cr, rgba.red, rgba.green, rgba.blue, rgba.alpha);
}

static void update_window_icon(void)
{
    if (app.window == NULL) return;
    const ThemeDef *t = cur_theme();
    cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 64, 64);
    cairo_t *cr = cairo_create(surface);
    cairo_rounded_rect(cr, 3, 3, 58, 58, 14);
    cairo_set_rgba(cr, t->bg);
    cairo_fill_preserve(cr);
    cairo_set_rgba(cr, t->border);
    cairo_set_line_width(cr, 2);
    cairo_stroke(cr);
    cairo_set_line_width(cr, 5);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    const double ys[] = { 21.5, 32.5, 43.5 };
    const double x2s[] = { 49, 39, 45 };
    const char *colors[] = { t->accent, t->muted, t->text };
    for (guint i = 0; i < G_N_ELEMENTS(ys); i++) {
        cairo_set_rgba(cr, colors[i]);
        cairo_move_to(cr, 15, ys[i]);
        cairo_line_to(cr, x2s[i], ys[i]);
        cairo_stroke(cr);
    }
    cairo_destroy(cr);
    GdkPixbuf *pix = gdk_pixbuf_get_from_surface(surface, 0, 0, 64, 64);
    cairo_surface_destroy(surface);
    if (pix != NULL) {
        gtk_window_set_icon(GTK_WINDOW(app.window), pix);
        g_object_unref(pix);
    } else {
        gtk_window_set_icon_name(GTK_WINDOW(app.window), "accessories-text-editor");
    }
}

static void apply_doc_theme(Doc *d)
{
    const ThemeDef *t = cur_theme();
    GtkSourceStyleSchemeManager *m = gtk_source_style_scheme_manager_get_default();
    GtkSourceStyleScheme *s = gtk_source_style_scheme_manager_get_scheme(m, t->scheme);
    if (s == NULL)
        s = gtk_source_style_scheme_manager_get_scheme(m, "oblivion");
    if (s != NULL) gtk_source_buffer_set_style_scheme(d->buffer, s);
    if (d->minimap != NULL)
        devedit_minimap_set_palette(d->minimap, t->bg, t->muted, t->accent,
                                    t->overlay);
}

static void apply_theme(void)
{
    const ThemeDef *t = cur_theme();
    prefs.dark = t->dark;
    g_object_set(gtk_settings_get_default(),
                 "gtk-theme-name", "Adwaita",
                 "gtk-application-prefer-dark-theme", t->dark,
                 NULL);
    g_autofree gchar *css = theme_css();
    g_autoptr(GError) e = NULL;
    if (!gtk_css_provider_load_from_data(app.font_css, css, -1, &e))
        g_warning("CSS failed: %s", e->message);
    gint n = gtk_notebook_get_n_pages(GTK_NOTEBOOK(app.notebook));
    for (gint i = 0; i < n; i++) {
        GtkWidget *page = gtk_notebook_get_nth_page(GTK_NOTEBOOK(app.notebook), i);
        Doc *d = g_object_get_data(G_OBJECT(page), "devedit-doc");
        if (d != NULL && !d->detached) apply_doc_theme(d);
    }
    if (app.split_minimap != NULL)
        devedit_minimap_set_palette(app.split_minimap, t->bg, t->muted,
                                    t->accent, t->overlay);
    rainbow_retheme();
    update_window_icon();
}

static void rebuild_font_css(void)
{
    g_autofree gchar *css = theme_css();
    g_autoptr(GError) e = NULL;
    if (!gtk_css_provider_load_from_data(app.font_css, css, -1, &e))
        g_warning("font CSS failed: %s", e->message);
}

static void guess_language(Doc *d, GBytes *text)
{
    gsize n = 0;
    const guint8 *data = g_bytes_get_data(text, &n);
    g_autofree gchar *ct = g_content_type_guess(d->path, data, n, NULL);
    GtkSourceLanguage *lang = gtk_source_language_manager_guess_language(
        gtk_source_language_manager_get_default(), d->path, ct);
    gtk_source_buffer_set_language(d->buffer, lang);
    gtk_source_buffer_set_highlight_syntax(d->buffer, lang != NULL && !d->huge);
}

static gchar *document_breadcrumb(const Doc *d)
{
    if (d->path == NULL) return g_strdup(d->label);
    const gchar *path = d->path;
    if (workspace_root != NULL) {
        g_autofree gchar *prefix = g_strconcat(workspace_root,
            g_str_has_suffix(workspace_root, G_DIR_SEPARATOR_S) ? "" : G_DIR_SEPARATOR_S, NULL);
        if (g_str_has_prefix(path, prefix)) path += strlen(prefix);
    }
    g_autofree gchar *display = g_filename_display_name(path);
    g_auto(GStrv) parts = g_strsplit(display, G_DIR_SEPARATOR_S, -1);
    return g_strjoinv("  ›  ", parts);
}

/* --------------------- rectangular (block) selection ------------------ */
/* Ctrl+Shift+drag selects a column block. Copy/cut/paste/delete operate on
 * the block while it is active; Escape or any ordinary click cancels it.
 * Columns are character offsets; short lines clamp to their end. */

static guint view_iter_column(GtkTextView *view, GdkWindow *event_window,
                              gint x, gint y, GtkTextIter *out)
{
    gint bx, by;
    GtkTextWindowType window_type = event_window != NULL
        ? gtk_text_view_get_window_type(view, event_window)
        : GTK_TEXT_WINDOW_WIDGET;
    gtk_text_view_window_to_buffer_coords(view, window_type, x, y, &bx, &by);
    gtk_text_view_get_iter_at_location(view, out, bx, by);
    return (guint)gtk_text_iter_get_line_offset(out);
}

static gboolean on_view_button_press(GtkWidget *widget, GdkEventButton *ev,
                                     gpointer data)
{
    Doc *d = data;
    if (ev->button != 1) return FALSE;
    dev_mru_stop(&tab_mru);
    gboolean multi_cursor_click =
        (ev->state & GDK_CONTROL_MASK) &&
        !(ev->state & (GDK_SHIFT_MASK | GDK_MOD1_MASK | GDK_SUPER_MASK | GDK_META_MASK));
    if (multi_cursor_click) {
        if (d->block_active || d->block_dragging) {
            d->block_active = FALSE;
            d->block_dragging = FALSE;
        }
        GtkTextIter iter;
        guint col = view_iter_column(GTK_TEXT_VIEW(widget), ev->window, ev->x, ev->y, &iter);
        multicur_toggle_at(d->multicur, gtk_text_iter_get_line(&iter), col);
        gtk_widget_queue_draw(widget);
        return TRUE;
    }
    gboolean block_select =
        (ev->state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK)) ==
        (GDK_CONTROL_MASK | GDK_SHIFT_MASK) &&
        !(ev->state & (GDK_MOD1_MASK | GDK_SUPER_MASK | GDK_META_MASK));
    if (!block_select) {
        gboolean changed = FALSE;
        if (d->block_active) {
            d->block_active = FALSE;
            changed = TRUE;
        }
        if (multicur_count(d->multicur) > 0) {
            multicur_clear(d->multicur);
            changed = TRUE;
        }
        if (changed) gtk_widget_queue_draw(widget);
        return FALSE;
    }
    if (multicur_count(d->multicur) > 0)
        multicur_clear(d->multicur);
    GtkTextIter iter;
    guint col = view_iter_column(GTK_TEXT_VIEW(widget), ev->window, ev->x, ev->y, &iter);
    d->block_anchor.line = gtk_text_iter_get_line(&iter);
    d->block_anchor.col = col;
    d->block_current = d->block_anchor;
    d->block_active = TRUE;
    d->block_dragging = TRUE;
    gtk_widget_queue_draw(widget);
    return TRUE;
}

static gboolean on_view_motion(GtkWidget *widget, GdkEventMotion *ev,
                               gpointer data)
{
    Doc *d = data;
    if (!d->block_dragging) return FALSE;
    GtkTextIter iter;
    guint col = view_iter_column(GTK_TEXT_VIEW(widget), ev->window, ev->x, ev->y, &iter);
    d->block_current.line = gtk_text_iter_get_line(&iter);
    d->block_current.col = col;
    gtk_widget_queue_draw(widget);
    return TRUE;
}

static gboolean on_view_button_release(GtkWidget *widget, GdkEventButton *ev,
                                       gpointer data)
{
    Doc *d = data;
    if (ev->button != 1 || !d->block_dragging) return FALSE;
    d->block_dragging = FALSE;
    GtkTextIter iter;
    guint col = view_iter_column(GTK_TEXT_VIEW(widget), ev->window, ev->x, ev->y, &iter);
    d->block_current.line = gtk_text_iter_get_line(&iter);
    d->block_current.col = col;
    gtk_widget_queue_draw(widget);
    return TRUE;
}

static gboolean on_view_key_press_block(GtkWidget *view, GdkEventKey *ev,
                                        gpointer data)
{
    Doc *d = data;
    if (!d->block_active) return FALSE;
    guint keyval = gdk_keyval_to_lower(ev->keyval);
    if (keyval == GDK_KEY_Escape) {
        d->block_active = FALSE;
        gtk_widget_queue_draw(view);
        return TRUE;
    }
    gboolean editable = gtk_text_view_get_editable(GTK_TEXT_VIEW(view));
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
    gint top, bottom;
    guint left, right;
    rect_normalize(d->block_anchor, d->block_current, &top, &bottom,
                   &left, &right);
    if (ev->state & GDK_CONTROL_MASK) {
        if (keyval == GDK_KEY_c || (keyval == GDK_KEY_x && editable)) {
            g_autofree gchar *text =
                rect_extract(buffer, top, bottom, left, right);
            GtkClipboard *clipboard =
                gtk_widget_get_clipboard(view, GDK_SELECTION_CLIPBOARD);
            gtk_clipboard_set_text(clipboard, text, -1);
            if (keyval == GDK_KEY_x) {
                d->block_mutating = TRUE;
                rect_replace(buffer, top, bottom, left, right, "");
                d->block_mutating = FALSE;
            }
            return TRUE;
        }
        if (keyval == GDK_KEY_v && editable) {
            GtkClipboard *clipboard =
                gtk_widget_get_clipboard(view, GDK_SELECTION_CLIPBOARD);
            g_autofree gchar *text = gtk_clipboard_wait_for_text(clipboard);
            if (text != NULL) {
                d->block_mutating = TRUE;
                rect_replace(buffer, top, bottom, left, right, text);
                d->block_mutating = FALSE;
            }
            return TRUE;
        }
    }
    if (keyval == GDK_KEY_Delete && editable) {
        d->block_mutating = TRUE;
        rect_replace(buffer, top, bottom, left, right, "");
        d->block_mutating = FALSE;
        return TRUE;
    }
    return FALSE;
}

static void on_draw_block_selection(GtkWidget *widget, cairo_t *cr,
                                    gpointer data)
{
    Doc *d = data;
    if (!d->block_active) return;
    GtkTextView *view = GTK_TEXT_VIEW(widget);
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
    gint top, bottom;
    guint left, right;
    rect_normalize(d->block_anchor, d->block_current, &top, &bottom,
                   &left, &right);

    /* Only paint lines inside the visible range. */
    GdkRectangle visible;
    gtk_text_view_get_visible_rect(view, &visible);
    GtkTextIter vtop, vbottom;
    gint dummy = 0;
    gtk_text_view_get_line_at_y(view, &vtop, visible.y, &dummy);
    gtk_text_view_get_line_at_y(view, &vbottom, visible.y + visible.height,
                                &dummy);
    gint vtop_line = gtk_text_iter_get_line(&vtop);
    gint vbottom_line = gtk_text_iter_get_line(&vbottom);
    if (top < vtop_line) top = vtop_line;
    if (bottom > vbottom_line) bottom = vbottom_line;
    if (bottom < top) return;

    GdkRGBA color;
    if (!gdk_rgba_parse(&color, cur_theme()->accent)) return;
    cairo_set_source_rgba(cr, color.red, color.green, color.blue, 0.28);
    for (gint line = top; line <= bottom; line++) {
        guint len = rect_line_length(buffer, line);
        guint l = left < len ? left : len;
        guint r = right < len ? right : len;
        if (r < l) r = l;
        if (r == l) continue;
        GtkTextIter ss, ee;
        gtk_text_buffer_get_iter_at_line(buffer, &ss, line);
        gtk_text_iter_forward_chars(&ss, l);
        ee = ss;
        gtk_text_iter_forward_chars(&ee, r - l);
        GdkRectangle rs, re;
        gtk_text_view_get_iter_location(view, &ss, &rs);
        gtk_text_view_get_iter_location(view, &ee, &re);
        gint y = 0, h = 0;
        gtk_text_view_get_line_yrange(view, &ss, &y, &h);
        gint x1, wy1, x2, wy2;
        gtk_text_view_buffer_to_window_coords(view, GTK_TEXT_WINDOW_WIDGET,
                                              rs.x, y, &x1, &wy1);
        gtk_text_view_buffer_to_window_coords(view, GTK_TEXT_WINDOW_WIDGET,
                                              re.x, y, &x2, &wy2);
        if (x2 > x1) {
            cairo_rectangle(cr, x1, wy1, x2 - x1, h);
            cairo_fill(cr);
        }
    }
}

/* ------------------------ multi-cursor editing ------------------------ */
/* Extra cursors are GtkTextMarks (see src/multicur.c). Ctrl+click
 * adds or removes a cursor; input is mirrored to every extra cursor
 * while the primary cursor keeps its native behavior. Escape or an
 * ordinary click collapses back to one cursor. */

static void multicur_remove_primary_if_present(Doc *d, GtkWidget *view)
{
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
    GtkTextIter primary;
    gtk_text_buffer_get_iter_at_mark(buffer, &primary,
                                     gtk_text_buffer_get_insert(buffer));
    multicur_remove_at(d->multicur, gtk_text_iter_get_line(&primary),
                       (guint)gtk_text_iter_get_line_offset(&primary));
}

static gboolean on_view_key_press_multicur(GtkWidget *view, GdkEventKey *ev,
                                           gpointer data)
{
    Doc *d = data;
    if (multicur_count(d->multicur) == 0) return FALSE;
    guint lower_keyval = gdk_keyval_to_lower(ev->keyval);
    if (lower_keyval == GDK_KEY_Escape) {
        multicur_clear(d->multicur);
        gtk_widget_queue_draw(view);
        return TRUE;
    }
    gboolean editable = gtk_text_view_get_editable(GTK_TEXT_VIEW(view));
    if ((ev->state & GDK_CONTROL_MASK) &&
        !(ev->state & (GDK_MOD1_MASK | GDK_SUPER_MASK | GDK_META_MASK)) &&
        lower_keyval == GDK_KEY_v && editable) {
        GtkClipboard *clipboard =
            gtk_widget_get_clipboard(view, GDK_SELECTION_CLIPBOARD);
        g_autofree gchar *text = gtk_clipboard_wait_for_text(clipboard);
        if (text != NULL) {
            multicur_remove_primary_if_present(d, view);
            multicur_insert_text(d->multicur, text);
            gtk_widget_queue_draw(view);
        }
        return FALSE;
    }
    if (ev->state & (GDK_CONTROL_MASK | GDK_MOD1_MASK | GDK_SUPER_MASK |
                     GDK_META_MASK))
        return FALSE;
    switch (ev->keyval) {
    case GDK_KEY_Left:
        multicur_move(d->multicur, MC_LEFT);
        break;
    case GDK_KEY_Right:
        multicur_move(d->multicur, MC_RIGHT);
        break;
    case GDK_KEY_Up:
        multicur_move(d->multicur, MC_UP);
        break;
    case GDK_KEY_Down:
        multicur_move(d->multicur, MC_DOWN);
        break;
    case GDK_KEY_BackSpace:
        if (editable) {
            multicur_remove_primary_if_present(d, view);
            multicur_backspace(d->multicur);
        }
        break;
    case GDK_KEY_Delete:
        if (editable) {
            multicur_remove_primary_if_present(d, view);
            multicur_delete_forward(d->multicur);
        }
        break;
    case GDK_KEY_Return:
    case GDK_KEY_KP_Enter:
        if (editable) {
            multicur_remove_primary_if_present(d, view);
            multicur_insert_text(d->multicur, "\n");
        }
        break;
    default: {
        gunichar uc = gdk_keyval_to_unicode(ev->keyval);
        if (uc != 0 && g_unichar_isprint(uc) && editable) {
            multicur_remove_primary_if_present(d, view);
            gchar buf[8];
            gint n = g_unichar_to_utf8(uc, buf);
            buf[n] = '\0';
            multicur_insert_text(d->multicur, buf);
        }
        break;
    }
    }
    gtk_widget_queue_draw(view);
    return FALSE;
}

static void on_draw_multicur(GtkWidget *widget, cairo_t *cr, gpointer data)
{
    Doc *d = data;
    guint n = multicur_count(d->multicur);
    if (n == 0) return;
    GtkTextView *view = GTK_TEXT_VIEW(widget);
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);

    GdkRectangle visible;
    gtk_text_view_get_visible_rect(view, &visible);
    GtkTextIter vtop, vbottom;
    gint dummy = 0;
    gtk_text_view_get_line_at_y(view, &vtop, visible.y, &dummy);
    gtk_text_view_get_line_at_y(view, &vbottom, visible.y + visible.height,
                                &dummy);
    gint vtop_line = gtk_text_iter_get_line(&vtop);
    gint vbottom_line = gtk_text_iter_get_line(&vbottom);

    GdkRGBA color;
    if (!gdk_rgba_parse(&color, cur_theme()->accent)) return;
    cairo_set_source_rgba(cr, color.red, color.green, color.blue, 0.9);
    for (guint i = 0; i < n; i++) {
        GtkTextMark *mark = multicur_mark_at(d->multicur, i);
        if (mark == NULL) continue;
        GtkTextIter it;
        gtk_text_buffer_get_iter_at_mark(buffer, &it, mark);
        gint line = gtk_text_iter_get_line(&it);
        if (line < vtop_line || line > vbottom_line) continue;
        GdkRectangle r;
        gtk_text_view_get_iter_location(view, &it, &r);
        gint y = 0, h = 0;
        gtk_text_view_get_line_yrange(view, &it, &y, &h);
        gint x, wy;
        gtk_text_view_buffer_to_window_coords(view, GTK_TEXT_WINDOW_WIDGET,
                                              r.x, y, &x, &wy);
        cairo_rectangle(cr, x, wy, 2, h);
        cairo_fill(cr);
    }
}

/* --------------------------- sticky scroll --------------------------- */
/* Pins the enclosing scope's header line at the top of the viewport
 * when scrolled past it, so the current function or block stays in
 * context. Detection lives in src/sticky.c. */

#define STICKY_LOOKBACK 200u

static void on_draw_sticky(GtkWidget *widget, cairo_t *cr, gpointer data)
{
    Doc *d = data;
    if (d == NULL || d->buffer == NULL) return;
    GtkTextView *view = GTK_TEXT_VIEW(widget);
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);

    GdkRectangle visible;
    gtk_text_view_get_visible_rect(view, &visible);
    GtkTextIter first;
    gint dummy = 0;
    gtk_text_view_get_line_at_y(view, &first, visible.y, &dummy);
    gint first_line = gtk_text_iter_get_line(&first);
    if (first_line <= 0) return;

    guint tab_width = d->indent_width > 0 ? d->indent_width : prefs.tab_width;
    gint header = sticky_header_line(buffer, first_line, tab_width,
                                     STICKY_LOOKBACK);
    if (header < 0 || header >= first_line) return;

    GtkTextIter hs, he;
    gtk_text_buffer_get_iter_at_line(buffer, &hs, header);
    he = hs;
    while (!gtk_text_iter_ends_line(&he)) {
        if (!gtk_text_iter_forward_char(&he)) break;
    }
    g_autofree gchar *text = gtk_text_buffer_get_text(buffer, &hs, &he, TRUE);
    if (text == NULL || *text == 0) return;

    GdkRGBA bg, border, accent;
    const ThemeDef *t = cur_theme();
    if (!gdk_rgba_parse(&bg, t->bg) || !gdk_rgba_parse(&border, t->border) ||
        !gdk_rgba_parse(&accent, t->accent))
        return;

    gint hy = 0, hh = 0;
    gtk_text_view_get_line_yrange(view, &hs, &hy, &hh);
    gint top_y, bottom_y;
    gtk_text_view_buffer_to_window_coords(view, GTK_TEXT_WINDOW_WIDGET,
                                          0, hy, &top_y, &bottom_y);
    (void)bottom_y;
    GtkAllocation alloc;
    gtk_widget_get_allocation(widget, &alloc);
    gint y = top_y < 0 ? 0 : top_y;
    if (y + hh > alloc.height) return;

    cairo_save(cr);
    cairo_set_source_rgba(cr, bg.red, bg.green, bg.blue, 1.0);
    cairo_rectangle(cr, 0, y, alloc.width, hh);
    cairo_fill(cr);
    cairo_set_source_rgba(cr, accent.red, accent.green, accent.blue, 1.0);
    cairo_rectangle(cr, 0, y, 3, hh);
    cairo_fill(cr);
    cairo_set_source_rgba(cr, border.red, border.green, border.blue, 1.0);
    cairo_rectangle(cr, 0, y + hh - 1, alloc.width, 1);
    cairo_fill(cr);

    GdkRGBA fg;
    if (gdk_rgba_parse(&fg, t->text)) {
        cairo_set_source_rgba(cr, fg.red, fg.green, fg.blue, 1.0);
        PangoLayout *layout = gtk_widget_create_pango_layout(widget, text);
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
        pango_layout_set_width(layout, (alloc.width - 16) * PANGO_SCALE);
        gint lw = 0, lh = 0;
        pango_layout_get_pixel_size(layout, &lw, &lh);
        (void)lw;
        cairo_move_to(cr, 10, y + (hh - lh) / 2);
        pango_cairo_show_layout(cr, layout);
        g_object_unref(layout);
    }
    cairo_restore(cr);
}

static Doc *doc_new(const char *path, const char *label)
{
    Doc *d = g_new0(Doc, 1);
    d->refcount = 1;
    d->encoding = ENC_UTF8;
    d->newline = NL_LF;
    d->mode = g_default_mode;
    d->nlink = 1;
    d->path = path ? g_strdup(path) : NULL;
    d->label = g_strdup(label);
    d->buffer = gtk_source_buffer_new(NULL);
    d->bookmarks = dev_bookmarks_new(GTK_TEXT_BUFFER(d->buffer));
    gtk_source_buffer_set_implicit_trailing_newline(d->buffer, FALSE);
    d->sfile = gtk_source_file_new();
    d->sset = gtk_source_search_settings_new();
    gtk_source_search_settings_set_wrap_around(d->sset, TRUE);
    d->search = gtk_source_search_context_new(d->buffer, d->sset);
    gtk_source_search_context_set_highlight(d->search, TRUE);
    g_signal_connect(d->search, "notify::occurrences-count",
                     G_CALLBACK(on_occurrences_changed), d);
    d->indent_spaces = prefs.insert_spaces;
    d->indent_width = prefs.tab_width;
    d->view = gtk_source_view_new_with_buffer(d->buffer);
    g_object_ref_sink(d->view);
    d->multicur = multicur_new(GTK_TEXT_BUFFER(d->buffer));
    d->page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    g_autofree gchar *crumb = document_breadcrumb(d);
    d->breadcrumb = gtk_label_new(crumb);
    gtk_label_set_xalign(GTK_LABEL(d->breadcrumb), 0.0);
    gtk_label_set_ellipsize(GTK_LABEL(d->breadcrumb), PANGO_ELLIPSIZE_MIDDLE);
    devedit_appearance_add_class(d->breadcrumb, "devedit-breadcrumb");
    gtk_box_pack_start(GTK_BOX(d->page), d->breadcrumb, FALSE, FALSE, 0);
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
                                   GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(scroll), d->view);
    GtkWidget *editor_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_box_pack_start(GTK_BOX(editor_row), scroll, TRUE, TRUE, 0);
    d->minimap = devedit_minimap_new(GTK_TEXT_VIEW(d->view));
    gtk_box_pack_end(GTK_BOX(editor_row), d->minimap, FALSE, FALSE, 0);
    g_object_add_weak_pointer(G_OBJECT(d->minimap), (gpointer *)&d->minimap);
    gtk_widget_set_no_show_all(d->minimap, TRUE);
    gtk_widget_set_visible(d->minimap, prefs.minimap);
    all_docs = g_list_prepend(all_docs, d);
    GtkWidget *overlay = gtk_overlay_new();
    gtk_container_add(GTK_CONTAINER(overlay), editor_row);
    d->hint = gtk_label_new("Start typing\u2026\n\nCtrl+O  open a file    Ctrl+P  go to file");
    devedit_appearance_add_class(d->hint, "devedit-hint");
    gtk_label_set_justify(GTK_LABEL(d->hint), GTK_JUSTIFY_CENTER);
    gtk_widget_set_sensitive(d->hint, FALSE);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), d->hint);
    gtk_box_pack_start(GTK_BOX(d->page), overlay, TRUE, TRUE, 0);
    apply_view_prefs(d);
    apply_doc_theme(d);
    g_signal_connect(d->buffer, "modified-changed",
                     G_CALLBACK(on_modified_changed), d);
    g_signal_connect(d->buffer, "changed",
                     G_CALLBACK(on_buffer_changed), d);
    g_signal_connect(d->buffer, "mark-set", G_CALLBACK(on_mark_set), d);
    g_signal_connect(d->view, "notify::overwrite", G_CALLBACK(on_overwrite), d);
    gtk_widget_add_events(d->view, GDK_BUTTON_MOTION_MASK);
    g_signal_connect(d->view, "button-press-event",
                     G_CALLBACK(on_view_button_press), d);
    g_signal_connect(d->view, "button-release-event",
                     G_CALLBACK(on_view_button_release), d);
    g_signal_connect(d->view, "motion-notify-event",
                     G_CALLBACK(on_view_motion), d);
    g_signal_connect(d->view, "key-press-event",
                     G_CALLBACK(on_view_key_press_multicur), d);
    g_signal_connect(d->view, "key-press-event",
                     G_CALLBACK(on_view_key_press_block), d);
    g_signal_connect(d->view, "key-press-event", G_CALLBACK(on_pair_key), NULL);
    g_signal_connect(d->view, "scroll-event", G_CALLBACK(on_view_scroll), NULL);
    g_signal_connect_after(d->view, "draw", G_CALLBACK(on_draw_indent_guides), d);
    g_signal_connect_after(d->view, "draw", G_CALLBACK(on_draw_block_selection), d);
    g_signal_connect_after(d->view, "draw", G_CALLBACK(on_draw_multicur), d);
    g_signal_connect_after(d->view, "draw", G_CALLBACK(on_draw_sticky), d);
    return d;
}

static void on_tab_close_clicked(GtkButton *btn, gpointer data);
static void close_request(Doc *d);
static gboolean on_tab_button_press(GtkWidget *w, GdkEventButton *ev, gpointer data);

static void update_open_paths(void)
{
    if (app.project_search == NULL || app.notebook == NULL) return;
    g_autoptr(GArray) paths = g_array_new(FALSE, FALSE, sizeof(gchar *));
    gint pages = gtk_notebook_get_n_pages(GTK_NOTEBOOK(app.notebook));
    for (gint i = 0; i < pages; i++) {
        GtkWidget *page = gtk_notebook_get_nth_page(GTK_NOTEBOOK(app.notebook), i);
        Doc *d = g_object_get_data(G_OBJECT(page), "devedit-doc");
        if (d == NULL || d->detached) continue;
        if (d->path != NULL) {
            const gchar *path = d->path;
            g_array_append_val(paths, path);
        }
        /* Reserve a Save As destination before its worker starts so a
         * concurrent workspace Replace All cannot rewrite that file. */
        if (d->saving && d->save_target != NULL) {
            const gchar *path = d->save_target;
            g_array_append_val(paths, path);
        }
    }
    /* A tab may be detached while its save worker is still in the final
     * fsync/rename window. Keep those in-flight targets reserved too. */
    for (guint i = 0; saving_docs != NULL && i < saving_docs->len; i++) {
        Doc *d = g_ptr_array_index(saving_docs, i);
        if (d != NULL && d->saving && d->save_target != NULL) {
            const gchar *path = d->save_target;
            g_array_append_val(paths, path);
        }
    }
    devedit_project_search_set_open_paths(app.project_search,
        (const gchar *const *)paths->data, paths->len);
}

static void add_doc_page(Doc *d)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    devedit_appearance_add_class(box, "devedit-tab-label");
    gtk_widget_set_margin_start(box, 3);
    gtk_widget_set_margin_end(box, 2);
    gtk_widget_set_margin_top(box, 1);
    gtk_widget_set_margin_bottom(box, 1);
    d->tab_label = gtk_label_new(d->label);
    gtk_label_set_ellipsize(GTK_LABEL(d->tab_label), PANGO_ELLIPSIZE_END);
    gtk_label_set_width_chars(GTK_LABEL(d->tab_label), 12);
    gtk_label_set_max_width_chars(GTK_LABEL(d->tab_label), 24);
    gtk_widget_set_hexpand(d->tab_label, FALSE);
    GtkWidget *btn = gtk_button_new_from_icon_name("window-close-symbolic",
                                                    GTK_ICON_SIZE_MENU);
    gtk_button_set_relief(GTK_BUTTON(btn), GTK_RELIEF_NONE);
    gtk_widget_set_focus_on_click(btn, FALSE);
    gtk_widget_set_tooltip_text(btn, "Close tab");
    atk_object_set_name(gtk_widget_get_accessible(btn), "Close tab");
    g_signal_connect(btn, "clicked", G_CALLBACK(on_tab_close_clicked), d);
    gtk_box_pack_start(GTK_BOX(box), d->tab_label, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(box), btn, FALSE, FALSE, 0);
    gtk_widget_show_all(box);
    GtkWidget *tab_event = gtk_event_box_new();
    gtk_container_add(GTK_CONTAINER(tab_event), box);
    g_signal_connect(tab_event, "button-press-event",
                     G_CALLBACK(on_tab_button_press), d);
    gtk_widget_show_all(tab_event);
    gint idx = gtk_notebook_append_page(GTK_NOTEBOOK(app.notebook), d->page, tab_event);
    gtk_notebook_set_tab_reorderable(GTK_NOTEBOOK(app.notebook), d->page, TRUE);
    d->tab_close = btn;
    g_object_set_data_full(G_OBJECT(d->page), "devedit-doc", d,
                           (GDestroyNotify)doc_unref);
    gtk_widget_show_all(d->page);
    gtk_notebook_set_current_page(GTK_NOTEBOOK(app.notebook), idx);
    update_tab_label(d);
    gtk_widget_grab_focus(d->view);
    update_doc_hint(d);
    update_open_paths();
}

static Doc *current_doc(void)
{
    gint i = gtk_notebook_get_current_page(GTK_NOTEBOOK(app.notebook));
    if (i < 0) return NULL;
    GtkWidget *page = gtk_notebook_get_nth_page(GTK_NOTEBOOK(app.notebook), i);
    return g_object_get_data(G_OBJECT(page), "devedit-doc");
}

static gboolean doc_editable(Doc *d)
{
    return d->view != NULL && gtk_text_view_get_editable(GTK_TEXT_VIEW(d->view));
}

static Doc *find_doc_by_path(const char *path)
{
    gint n = gtk_notebook_get_n_pages(GTK_NOTEBOOK(app.notebook));
    for (gint i = 0; i < n; i++) {
        GtkWidget *page = gtk_notebook_get_nth_page(GTK_NOTEBOOK(app.notebook), i);
        Doc *d = g_object_get_data(G_OBJECT(page), "devedit-doc");
        if (d != NULL && !d->detached && g_strcmp0(d->path, path) == 0)
            return d;
    }
    return NULL;
}

static void update_tab_label(Doc *d)
{
    if (d->detached || d->tab_label == NULL) return;
    gboolean mod = gtk_text_buffer_get_modified(GTK_TEXT_BUFFER(d->buffer));
    if (d->io_busy && !d->saving) mod = FALSE;
    g_autofree gchar *short_name = NULL;
    if (g_utf8_strlen(d->label, -1) > 28) {
        g_autofree gchar *head = g_utf8_substring(d->label, 0, 13);
        glong length = g_utf8_strlen(d->label, -1);
        g_autofree gchar *tail = g_utf8_substring(d->label, length - 13, length);
        short_name = g_strconcat(head, "…", tail, NULL);
    } else short_name = g_strdup(d->label);
    g_autofree gchar *t = g_strdup_printf("%s%s%s", d->pinned ? "\u2605 " : "",
                                          mod ? "\u25CF " : "", short_name);
    gtk_label_set_text(GTK_LABEL(d->tab_label), t);
    gtk_widget_set_tooltip_text(d->tab_label,
                                d->path ? d->path : "Unsaved document");
    /* A pinned tab is protected from closing, so its close button lies. */
    if (d->tab_close != NULL)
        gtk_widget_set_visible(d->tab_close, !d->pinned);
}

static const char *enc_name(const Doc *d)
{
    if (d->encoding == ENC_UTF16LE) return "UTF-16LE";
    if (d->encoding == ENC_UTF16BE) return "UTF-16BE";
    return d->bom ? "UTF-8 (BOM)" : "UTF-8";
}

static const char *nl_name(gint nl)
{
    return nl == NL_CRLF ? "CRLF" : (nl == NL_CR ? "CR" : "LF");
}

static guint transient_msg_source = 0;

static gboolean transient_msg_clear(gpointer data)
{
    (void)data;
    transient_msg_source = 0;
    refresh_ui();
    return G_SOURCE_REMOVE;
}

static void show_transient_message(const char *msg)
{
    if (transient_msg_source != 0) g_source_remove(transient_msg_source);
    gtk_label_set_text(GTK_LABEL(app.warn_label), msg);
    gtk_widget_show(app.warn_bar);
    transient_msg_source = g_timeout_add_seconds(3, transient_msg_clear, NULL);
}

static void refresh_ui(void)
{
    Doc *d = current_doc();
    if (d == NULL || d->detached) {
        gtk_window_set_title(GTK_WINDOW(app.window), "DevEdit");
        gtk_label_set_text(GTK_LABEL(app.pos_label), "");
        gtk_label_set_text(GTK_LABEL(app.enc_label), "");
        gtk_label_set_text(GTK_LABEL(app.nl_label), "");
        gtk_label_set_text(GTK_LABEL(app.ins_label), "");
        gtk_label_set_text(GTK_LABEL(app.lang_label), "");
        gtk_label_set_text(GTK_LABEL(app.indent_label), "");
        if (transient_msg_source == 0) gtk_widget_hide(app.warn_bar);
        gtk_widget_set_sensitive(app.save_item, FALSE);
        gtk_widget_set_sensitive(app.save_as_item, FALSE);
        gtk_widget_set_sensitive(app.save_btn, FALSE);
        GtkWidget *status_controls[] = {
            app.position_control, app.ins_control, app.indent_control,
            app.encoding_control, app.newline_control, app.language_control
        };
        for (guint i = 0; i < G_N_ELEMENTS(status_controls); i++) {
            if (status_controls[i] != NULL) {
                gtk_widget_set_sensitive(status_controls[i], FALSE);
                set_status_accessible_description(status_controls[i],
                                                  "No active document");
            }
        }
        if (app.position_control != NULL)
            gtk_widget_set_tooltip_text(app.position_control, "No active document");
        if (app.ins_control != NULL)
            gtk_widget_set_tooltip_text(app.ins_control, "No active document");
        return;
    }
    if (d->breadcrumb != NULL) {
        g_autofree gchar *display = document_breadcrumb(d);
        gtk_label_set_text(GTK_LABEL(d->breadcrumb), display);
        gtk_widget_set_tooltip_text(d->breadcrumb, d->path);
    }
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_mark(GTK_TEXT_BUFFER(d->buffer), &it,
                                     gtk_text_buffer_get_insert(GTK_TEXT_BUFFER(d->buffer)));
    g_autofree gchar *pos = g_strdup_printf("Ln %d, Col %d",
        gtk_text_iter_get_line(&it) + 1,
        gtk_text_iter_get_line_offset(&it) + 1);
    gtk_label_set_text(GTK_LABEL(app.pos_label), pos);
    gtk_label_set_text(GTK_LABEL(app.enc_label), enc_name(d));
    gtk_label_set_text(GTK_LABEL(app.nl_label), nl_name(d->newline));
    set_status_accessible_description(app.position_control, pos);
    set_status_accessible_description(app.encoding_control, enc_name(d));
    set_status_accessible_description(app.newline_control, nl_name(d->newline));
    g_autofree gchar *indent = d->indent_spaces
        ? g_strdup_printf("Spaces: %u", d->indent_width) : g_strdup_printf("Tab: %u", d->indent_width);
    gtk_label_set_text(GTK_LABEL(app.indent_label), indent);
    set_status_accessible_description(app.indent_control, indent);
    gboolean can_edit = gtk_text_view_get_editable(GTK_TEXT_VIEW(d->view));
    gboolean status_available = !d->io_busy;
    gtk_label_set_text(GTK_LABEL(app.ins_label),
        !can_edit ? "RO" :
        (gtk_text_view_get_overwrite(GTK_TEXT_VIEW(d->view)) ? "OVR" : "INS"));
    if (app.ins_control != NULL) {
        gtk_widget_set_sensitive(app.ins_control, can_edit && status_available);
        gtk_widget_set_tooltip_text(app.ins_control,
            !status_available ? "Unavailable while document I/O is in progress" :
            can_edit ? "Click to toggle insert/overwrite" :
                       "Insert/overwrite mode is unavailable for a read-only document");
        set_status_accessible_description(app.ins_control,
            !can_edit ? "Read-only document" :
            gtk_text_view_get_overwrite(GTK_TEXT_VIEW(d->view))
                ? "Overwrite mode" : "Insert mode");
    }
    if (app.position_control != NULL) {
        gtk_widget_set_sensitive(app.position_control, status_available);
        gtk_widget_set_tooltip_text(app.position_control,
            status_available ? "Click to go to line" :
                               "Unavailable while document I/O is in progress");
    }
    GtkWidget *status_controls[] = {
        app.indent_control, app.encoding_control, app.newline_control,
        app.language_control
    };
    for (guint i = 0; i < G_N_ELEMENTS(status_controls); i++)
        if (status_controls[i] != NULL)
            gtk_widget_set_sensitive(status_controls[i], status_available);
    GtkSourceLanguage *lang = gtk_source_buffer_get_language(d->buffer);
    const gchar *language_name =
        lang != NULL ? gtk_source_language_get_name(lang) : "Plain Text";
    gtk_label_set_text(GTK_LABEL(app.lang_label), language_name);
    set_status_accessible_description(app.language_control, language_name);
    gboolean mod = gtk_text_buffer_get_modified(GTK_TEXT_BUFFER(d->buffer));
    g_autofree gchar *title = g_strdup_printf("%s%s \u2014 DevEdit",
                                              mod ? "\u25CF " : "", d->label);
    gtk_window_set_title(GTK_WINDOW(app.window), title);
    if (transient_msg_source == 0) {
        if (d->huge && d->mixed_nl)
            gtk_label_set_text(GTK_LABEL(app.warn_label),
                "Large file or very long lines: highlighting and wrap disabled. "
                "Mixed line endings: saving uses the first-seen style.");
        else if (d->huge)
            gtk_label_set_text(GTK_LABEL(app.warn_label),
                "Large file or very long lines: highlighting and wrap disabled.");
        else if (d->mixed_nl)
            gtk_label_set_text(GTK_LABEL(app.warn_label),
                "Mixed line endings: saving uses the first-seen style.");
        if (d->huge || d->mixed_nl) gtk_widget_show(app.warn_bar);
        else gtk_widget_hide(app.warn_bar);
    }
    /* Read-only documents cannot save in place, so the Save entry would
     * do nothing; Save As stays available as an export. */
    gboolean can_save = !d->io_busy && !(d->read_only && d->path != NULL);
    gtk_widget_set_sensitive(app.save_item, can_save);
    gtk_widget_set_sensitive(app.save_as_item, !d->io_busy);
    gtk_widget_set_sensitive(app.save_btn, can_save);
    app.ui_updating = TRUE;
    if (app.wrap_item != NULL)
        gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(app.wrap_item), prefs.wrap);
    if (app.white_item != NULL)
        gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(app.white_item), prefs.whitespace);
    if (app.guides_item != NULL)
        gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(app.guides_item), prefs.indent_guides);
    if (app.ln_item != NULL)
        gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(app.ln_item), prefs.line_numbers);
    if (app.hl_item != NULL)
        gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(app.hl_item), prefs.highlight_line);
    if (app.marg_item != NULL)
        gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(app.marg_item), prefs.right_margin);
    if (app.minimap_item != NULL)
        gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(app.minimap_item), prefs.minimap);
    for (gint i = 0; i < app.n_theme_items; i++)
        if (app.theme_items[i] != NULL)
            gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(app.theme_items[i]),
                                           i == prefs.theme);
    app.ui_updating = FALSE;
    search_update_count();
}

static void activate_doc(Doc *d)
{
    if (d == NULL || d->detached || d->page == NULL) return;
    gint num = gtk_notebook_page_num(GTK_NOTEBOOK(app.notebook), d->page);
    if (num >= 0) gtk_notebook_set_current_page(GTK_NOTEBOOK(app.notebook), num);
}

static void on_switch_page(GtkNotebook *nb, GtkWidget *page, guint num, gpointer data)
{
    (void)nb; (void)page; (void)num; (void)data;
    close_split();
    Doc *d = current_doc();
    if (d != NULL) {
        guint64 now = g_get_monotonic_time() / 1000;
        if (!dev_mru_cycling(&tab_mru, now))
            dev_mru_touch(&tab_mru, d);
    }
    if (d != NULL && app.explorer != NULL)
        workspace_explorer_reveal(app.explorer, d->path);
    if (app.search_bar != NULL && gtk_widget_get_visible(app.search_bar))
        search_apply_settings();
    refresh_ui();
}

static void apply_jump(Doc *d)
{
    if (d->jump_line <= 0 || d->detached) return;
    GtkTextBuffer *buffer = GTK_TEXT_BUFFER(d->buffer);
    GtkTextIter it;
    gint last = gtk_text_buffer_get_line_count(buffer) - 1;
    (void)gtk_text_buffer_get_iter_at_line(buffer, &it,
                                           CLAMP(d->jump_line - 1, 0, last));
    gtk_text_buffer_place_cursor(GTK_TEXT_BUFFER(d->buffer), &it);
    gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(d->view),
        gtk_text_buffer_get_insert(GTK_TEXT_BUFFER(d->buffer)),
        0.25, FALSE, 0.0, 0.0);
    d->jump_line = 0;
}

/* ------------------------------ dialogs ---------------------------- */

static void show_error_dialog(const char *primary, const char *secondary)
{
    GtkWidget *dlg = gtk_message_dialog_new(GTK_WINDOW(app.window),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "%s", primary);
    g_object_set(dlg, "secondary-text", secondary, NULL);
    gtk_dialog_run(GTK_DIALOG(dlg));
    gtk_widget_destroy(dlg);
}

static gboolean confirm_dialog(const char *primary, const char *secondary,
                               const char *accept_label)
{
    GtkWidget *dlg = gtk_message_dialog_new(GTK_WINDOW(app.window),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE, "%s", primary);
    g_object_set(dlg, "secondary-text", secondary, NULL);
    gtk_dialog_add_button(GTK_DIALOG(dlg), "_Cancel", GTK_RESPONSE_CANCEL);
    gtk_dialog_add_button(GTK_DIALOG(dlg), accept_label, GTK_RESPONSE_ACCEPT);
    gint r = gtk_dialog_run(GTK_DIALOG(dlg));
    gtk_widget_destroy(dlg);
    return r == GTK_RESPONSE_ACCEPT;
}

static gint save_confirm_dialog(const char *primary, const char *secondary)
{
    GtkWidget *dlg = gtk_message_dialog_new(GTK_WINDOW(app.window),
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

/* ------------------------------ load flow -------------------------- */

typedef struct {
    Doc *doc;
    LoadResult *res;
    GtkSourceFileLoader *loader;
    GInputStream *stream;
    GSList *encs;
} LoadOp;

static void load_op_free(LoadOp *op)
{
    g_clear_object(&op->loader);
    g_clear_object(&op->stream);
    if (op->encs != NULL) g_slist_free(op->encs);
    if (op->res != NULL) load_result_free(op->res);
    doc_unref(op->doc);
    g_free(op);
}

/* ---------------------- crash recovery snapshots ---------------------- */
/* Modified documents are snapshotted to the user cache directory a
 * short delay after each edit, so a crash or kill does not lose work.
 * Snapshots are consumed when a document is recovered on startup, and
 * removed when the document is saved or its tab is closed. */

/* -------------------------- rainbow brackets -------------------------- */
/* Colorizes bracket pairs by nesting depth using text tags, cycling
 * through theme colors. Scanning is debounced and bounded; huge
 * documents are skipped. */

#define RAINBOW_COLOR_COUNT 6u
#define RAINBOW_MAX_CHARS   200000u

static gboolean rainbow_enabled = TRUE; /* false in test modes */

static const char *rainbow_color_at(const ThemeDef *t, guint depth)
{
    const char *colors[RAINBOW_COLOR_COUNT] = {
        t->accent, t->accent2, t->ok, t->warn, t->info, t->danger
    };
    return colors[depth % RAINBOW_COLOR_COUNT];
}

static void rainbow_ensure_tags(GtkTextBuffer *buffer)
{
    GtkTextTagTable *table = gtk_text_buffer_get_tag_table(buffer);
    const ThemeDef *t = cur_theme();
    for (guint i = 0; i < RAINBOW_COLOR_COUNT; i++) {
        g_autofree gchar *name = g_strdup_printf("rainbow-%u", i);
        if (gtk_text_tag_table_lookup(table, name) != NULL) continue;
        GtkTextTag *tag = gtk_text_tag_new(name);
        GdkRGBA c;
        if (gdk_rgba_parse(&c, rainbow_color_at(t, i)))
            g_object_set(tag, "foreground-gdk", &c, "priority", 100, NULL);
        gtk_text_tag_table_add(table, tag);
        g_object_unref(tag);
    }
}

static void rainbow_apply(Doc *d)
{
    if (d->detached || d->buffer == NULL || d->huge) return;
    GtkTextBuffer *buffer = GTK_TEXT_BUFFER(d->buffer);
    rainbow_ensure_tags(buffer);
    GtkTextIter s, e;
    gtk_text_buffer_get_bounds(buffer, &s, &e);
    if (gtk_text_iter_get_offset(&e) > (gint)RAINBOW_MAX_CHARS) return;
    g_autofree gchar *text = gtk_text_buffer_get_text(buffer, &s, &e, TRUE);
    GtkSourceLanguage *language = gtk_source_buffer_get_language(d->buffer);
    const gchar *line_comment = language != NULL
        ? gtk_source_language_get_metadata(language, "line-comment-start") : NULL;
    const gchar *block_start = language != NULL
        ? gtk_source_language_get_metadata(language, "block-comment-start") : NULL;
    const gchar *block_end = language != NULL
        ? gtk_source_language_get_metadata(language, "block-comment-end") : NULL;
    GArray *brackets = rainbow_scan_with_comments(
        text, -1, line_comment, block_start, block_end);

    GtkTextTagTable *table = gtk_text_buffer_get_tag_table(buffer);
    for (guint i = 0; i < RAINBOW_COLOR_COUNT; i++) {
        g_autofree gchar *name = g_strdup_printf("rainbow-%u", i);
        GtkTextTag *tag = gtk_text_tag_table_lookup(table, name);
        if (tag != NULL)
            gtk_text_buffer_remove_tag(buffer, tag, &s, &e);
    }

    GtkTextIter bit = s;
    gint current = 0;
    for (guint i = 0; i < brackets->len; i++) {
        RainbowBracket *b = &g_array_index(brackets, RainbowBracket, i);
        while (current < b->offset) {
            if (!gtk_text_iter_forward_char(&bit)) break;
            current++;
        }
        g_autofree gchar *name =
            g_strdup_printf("rainbow-%u", b->depth % RAINBOW_COLOR_COUNT);
        GtkTextTag *tag = gtk_text_tag_table_lookup(table, name);
        if (tag == NULL) continue;
        GtkTextIter bend = bit;
        gtk_text_iter_forward_char(&bend);
        gtk_text_buffer_apply_tag(buffer, tag, &bit, &bend);
    }
    g_array_unref(brackets);
}

static gboolean rainbow_write_cb(gpointer data)
{
    Doc *d = data;
    d->rainbow_timer = 0;
    rainbow_apply(d);
    return G_SOURCE_REMOVE;
}

static void rainbow_schedule(Doc *d)
{
    if (!rainbow_enabled) return;
    if (d->rainbow_timer != 0) {
        g_source_remove(d->rainbow_timer);
        d->rainbow_timer = 0;
    }
    if (d->detached || d->buffer == NULL || d->huge) return;
    d->rainbow_timer = g_timeout_add(500, rainbow_write_cb, d);
}

static void rainbow_cancel_timer(Doc *d)
{
    if (d->rainbow_timer != 0) {
        g_source_remove(d->rainbow_timer);
        d->rainbow_timer = 0;
    }
}

static void rainbow_retheme(void)
{
    const ThemeDef *t = cur_theme();
    for (GList *l = all_docs; l != NULL; l = l->next) {
        Doc *d = l->data;
        if (d->buffer == NULL) continue;
        GtkTextTagTable *table =
            gtk_text_buffer_get_tag_table(GTK_TEXT_BUFFER(d->buffer));
        for (guint i = 0; i < RAINBOW_COLOR_COUNT; i++) {
            g_autofree gchar *name = g_strdup_printf("rainbow-%u", i);
            GtkTextTag *tag = gtk_text_tag_table_lookup(table, name);
            if (tag == NULL) continue;
            GdkRGBA c;
            if (gdk_rgba_parse(&c, rainbow_color_at(t, i)))
                g_object_set(tag, "foreground-gdk", &c, NULL);
        }
        if (d->view != NULL) gtk_widget_queue_draw(d->view);
    }
}

static GHashTable *pending_recovery; /* doc path -> recovered text */
static gboolean recovery_enabled = TRUE; /* false in test modes */

static void recovery_clear_snapshot(Doc *d)
{
    if (!recovery_enabled) return;
    if (d->recovery_file != NULL) {
        recovery_remove_file(d->recovery_file, NULL);
        g_clear_pointer(&d->recovery_file, g_free);
    } else if (d->path != NULL) {
        recovery_remove(d->path, NULL);
    }
}

static gboolean recovery_write_cb(gpointer data)
{
    Doc *d = data;
    d->recovery_timer = 0;
    if (d->detached || d->buffer == NULL) return G_SOURCE_REMOVE;
    if (!gtk_text_buffer_get_modified(GTK_TEXT_BUFFER(d->buffer)))
        return G_SOURCE_REMOVE;
    GtkTextIter s, e;
    gtk_text_buffer_get_bounds(GTK_TEXT_BUFFER(d->buffer), &s, &e);
    g_autofree gchar *text =
        gtk_text_buffer_get_text(GTK_TEXT_BUFFER(d->buffer), &s, &e, TRUE);
    g_autoptr(GError) err = NULL;
    if (d->path != NULL) {
        if (recovery_write(d->path, text, &err)) {
            g_free(d->recovery_file);
            d->recovery_file = recovery_file_path(d->path);
        } else {
            g_warning("recovery snapshot failed: %s", err->message);
        }
    } else {
        gchar *file = NULL;
        if (recovery_write_untitled(text, d->recovery_file, &file, &err)) {
            g_free(d->recovery_file);
            d->recovery_file = file;
        } else {
            g_warning("recovery snapshot failed: %s", err->message);
        }
    }
    return G_SOURCE_REMOVE;
}

static void recovery_schedule(Doc *d)
{
    if (!recovery_enabled) return;
    if (d->recovery_timer != 0) {
        g_source_remove(d->recovery_timer);
        d->recovery_timer = 0;
    }
    if (d->detached || d->buffer == NULL) return;
    if (!gtk_text_buffer_get_modified(GTK_TEXT_BUFFER(d->buffer))) {
        recovery_clear_snapshot(d);
        return;
    }
    d->recovery_timer = g_timeout_add(2000, recovery_write_cb, d);
}

static void recovery_cancel_timer(Doc *d)
{
    if (d->recovery_timer != 0) {
        g_source_remove(d->recovery_timer);
        d->recovery_timer = 0;
    }
}

static void recovery_apply_text(Doc *d, const gchar *text)
{
    GtkTextBuffer *buffer = GTK_TEXT_BUFFER(d->buffer);
    GtkTextIter s, e;
    gtk_text_buffer_get_bounds(buffer, &s, &e);
    gtk_text_buffer_delete(buffer, &s, &e);
    gtk_text_buffer_insert(buffer, &s, text, -1);
    gtk_text_buffer_set_modified(buffer, TRUE);
}

static void recovery_apply_if_pending(Doc *d)
{
    if (pending_recovery == NULL || d->path == NULL) return;
    const gchar *text = g_hash_table_lookup(pending_recovery, d->path);
    if (text == NULL) return;
    recovery_apply_text(d, text);
    g_hash_table_remove(pending_recovery, d->path);
    recovery_clear_snapshot(d);
    show_transient_message("Recovered unsaved changes");
}

/* If the original file disappeared or can no longer be opened, keep
 * the recovered buffer available in a new untitled tab instead of leaving
 * its pending snapshot stranded. */
static gboolean recovery_restore_as_untitled(Doc *d)
{
    if (!recovery_enabled || pending_recovery == NULL || d->path == NULL)
        return FALSE;
    const gchar *pending = g_hash_table_lookup(pending_recovery, d->path);
    if (pending == NULL) return FALSE;

    g_autofree gchar *text = g_strdup(pending);
    new_untitled();
    Doc *restored = current_doc();
    if (restored == NULL || restored->buffer == NULL) return FALSE;
    g_hash_table_remove(pending_recovery, d->path);
    recovery_clear_snapshot(d);
    recovery_apply_text(restored, text);
    show_transient_message("Original file unavailable; recovered changes in a new tab");
    return TRUE;
}

static void recovery_startup(void)
{
    if (!recovery_enabled) return;
    GList *entries = recovery_scan(NULL);
    if (entries == NULL) return;
    if (pending_recovery == NULL)
        pending_recovery = g_hash_table_new_full(g_str_hash, g_str_equal,
                                                 g_free, g_free);
    for (GList *l = entries; l != NULL; l = l->next) {
        RecoveryEntry *e = l->data;
        gchar *doc_path = NULL, *text = NULL;
        if (!recovery_read(e->file_path, &doc_path, &text, NULL)) continue;
        if (doc_path == NULL) {
            /* Untitled snapshot: recover into a fresh untitled tab. */
            new_untitled();
            Doc *fresh = current_doc();
            if (fresh != NULL && fresh->buffer != NULL) {
                recovery_apply_text(fresh, text);
                recovery_remove_file(e->file_path, NULL);
                show_transient_message("Recovered unsaved changes");
            }
            g_free(text);
            continue;
        }
        Doc *open = find_doc_by_path(doc_path);
        if (open != NULL && !open->io_busy && open->buffer != NULL) {
            recovery_apply_text(open, text);
            recovery_clear_snapshot(open);
            g_free(text);
            show_transient_message("Recovered unsaved changes");
        } else {
            g_hash_table_replace(pending_recovery, g_strdup(doc_path),
                                 g_steal_pointer(&text));
            if (open == NULL) open_file_flow(doc_path, 0);
        }
        g_free(doc_path);
    }
    recovery_entries_free(entries);
}

static void load_done_cb(GObject *source, GAsyncResult *result, gpointer data)
{
    LoadOp *op = data;
    Doc *d = op->doc;
    g_autoptr(GError) err = NULL;
    gboolean ok = gtk_source_file_loader_load_finish(GTK_SOURCE_FILE_LOADER(source),
                                                     result, &err);
    if (!d->detached) {
        if (ok) {
            gtk_text_buffer_set_modified(GTK_TEXT_BUFFER(d->buffer), FALSE);
            gtk_text_view_set_editable(GTK_TEXT_VIEW(d->view), !d->read_only);
            apply_jump(d);
            recovery_apply_if_pending(d);
        } else if (!g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
            g_autofree gchar *sec = g_strdup_printf("%s\n%s", d->label, err->message);
            gboolean recovered = recovery_restore_as_untitled(d);
            show_error_dialog(recovered ? "Original file could not be reopened" :
                                         "Could not load file", sec);
            detach_doc(d);
        }
        if (!d->detached) {
            d->io_busy = FALSE;
            g_clear_object(&d->cancel);
            update_tab_label(d);
            refresh_ui();
        }
    }
    load_op_free(op);
}

static void load_stage1_cb(GObject *source, GAsyncResult *result, gpointer data)
{
    (void)source;
    LoadOp *op = data;
    Doc *d = op->doc;
    g_autoptr(GError) err = NULL;
    op->res = g_task_propagate_pointer(G_TASK(result), &err);
    if (op->res == NULL) {
        if (!d->detached) {
            if (!g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
                g_autofree gchar *sec = g_strdup_printf("%s\n%s", d->label, err->message);
                gboolean recovered = recovery_restore_as_untitled(d);
                show_error_dialog(recovered ? "Original file could not be reopened" :
                                             "Could not open file", sec);
            }
            detach_doc(d);
        }
        load_op_free(op);
        return;
    }
    if (d->detached || g_cancellable_is_cancelled(d->cancel)) {
        load_op_free(op);
        return;
    }
    d->encoding = op->res->encoding;
    d->bom = op->res->bom;
    d->newline = op->res->newline;
    d->mixed_nl = op->res->mixed_newline;
    d->mtime_sec = op->res->mtime_sec;
    d->mtime_nsec = op->res->mtime_nsec;
    d->fsize = op->res->size;
    d->mode = op->res->mode;
    d->nlink = op->res->nlink;
    d->huge = op->res->huge;
    guess_language(d, op->res->text);
    apply_view_prefs(d);
    g_autoptr(GFile) gf = g_file_new_for_path(d->path);
    gtk_source_file_set_location(d->sfile, gf);
    op->stream = g_memory_input_stream_new_from_bytes(op->res->text);
    op->loader = gtk_source_file_loader_new_from_stream(d->buffer, d->sfile, op->stream);
    op->encs = g_slist_append(NULL, (gpointer)gtk_source_encoding_get_utf8());
    gtk_source_file_loader_set_candidate_encodings(op->loader, op->encs);
    gtk_source_file_loader_load_async(op->loader, G_PRIORITY_DEFAULT, d->cancel,
                                      NULL, NULL, NULL, load_done_cb, op);
    refresh_ui();
}

static void start_load(Doc *d)
{
    d->io_busy = TRUE;
    d->cancel = g_cancellable_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(d->view), FALSE);
    LoadOp *op = g_new0(LoadOp, 1);
    op->doc = doc_ref(d);
    GTask *t = g_task_new(NULL, d->cancel, load_stage1_cb, op);
    g_task_set_task_data(t, g_strdup(d->path), g_free);
    g_task_run_in_thread(t, load_thread);
    g_object_unref(t);
    refresh_ui();
}

static Doc *find_doc_by_save_target(const char *path)
{
    for (guint i = 0; saving_docs != NULL && i < saving_docs->len; i++) {
        Doc *d = g_ptr_array_index(saving_docs, i);
        if (d != NULL && d->saving && g_strcmp0(d->save_target, path) == 0)
            return d;
    }
    return NULL;
}

static void open_file_flow(const char *raw, gint line)
{
    g_autoptr(GError) err = NULL;
    g_autofree gchar *real = resolve_path(raw, &err);
    if (real == NULL) {
        show_error_dialog("Could not open file",
            err != NULL ? err->message : "Unknown error");
        return;
    }
    Doc *existing = find_doc_by_path(real);
    if (existing != NULL) {
        gtk_notebook_set_current_page(GTK_NOTEBOOK(app.notebook),
            gtk_notebook_page_num(GTK_NOTEBOOK(app.notebook), existing->page));
        if (line > 0) {
            if (existing->io_busy) existing->jump_line = line;
            else { existing->jump_line = line; apply_jump(existing); refresh_ui(); }
        }
        return;
    }
    Doc *pending = find_doc_by_save_target(real);
    if (pending != NULL) {
        if (!pending->detached && pending->page != NULL) {
            gtk_notebook_set_current_page(GTK_NOTEBOOK(app.notebook),
                gtk_notebook_page_num(GTK_NOTEBOOK(app.notebook), pending->page));
        } else {
            show_transient_message("This file is still being saved; try opening it again shortly");
        }
        return;
    }
    g_autofree gchar *base = g_path_get_basename(raw);
    g_autofree gchar *disp = g_filename_display_name(base);
    Doc *d = doc_new(real, disp);
    d->jump_line = line;
    add_doc_page(d);
    recent_push(real);
    start_load(d);
}

static void new_untitled(void)
{
    app.untitled_counter++;
    g_autofree gchar *label = g_strdup_printf("Untitled %u", app.untitled_counter);
    Doc *d = doc_new(NULL, label);
    add_doc_page(d);
    refresh_ui();
}

/* ------------------------------ save flow -------------------------- */

static void finish_save_attempt(Doc *d)
{
    d->saving = FALSE;
    d->io_busy = FALSE;
    g_clear_object(&d->cancel);
    g_free(d->save_target);
    d->save_target = NULL;
    d->save_cb = NULL;
    d->save_cb_data = NULL;
    d->auto_save_attempt = FALSE;
    if (!d->detached) {
        gtk_text_view_set_editable(GTK_TEXT_VIEW(d->view), !d->read_only);
        update_tab_label(d);
        refresh_ui();
    }
    for (guint i = 0; saving_docs != NULL && i < saving_docs->len; i++) {
        if (g_ptr_array_index(saving_docs, i) == d) {
            g_ptr_array_remove_index(saving_docs, i);
            break;
        }
    }
    doc_unref(d);
}

static void save_done_cb(GObject *source, GAsyncResult *result, gpointer data)
{
    (void)source;
    Doc *d = data;
    g_autoptr(GError) err = NULL;
    g_autofree SaveResult *sr = g_task_propagate_pointer(G_TASK(result), &err);
    gboolean ok = sr != NULL;
    if (ok) {
        recovery_cancel_timer(d);
        recovery_clear_snapshot(d);
        if (!d->detached && d->buffer != NULL &&
            gtk_text_buffer_get_modified(GTK_TEXT_BUFFER(d->buffer)))
            recovery_schedule(d); /* typed during the save: keep snapshotting */
        d->mtime_sec = sr->mtime_sec;
        d->mtime_nsec = sr->mtime_nsec;
        d->fsize = sr->fsize;
        d->mode = sr->mode;
        d->nlink = sr->nlink;
        if (!d->detached) {
            if (d->save_is_as && g_strcmp0(d->save_target, d->path) != 0) {
                g_free(d->path);
                d->path = g_strdup(d->save_target);
                g_autofree gchar *base = g_path_get_basename(d->path);
                g_free(d->label);
                d->label = g_filename_display_name(base);
                g_autoptr(GFile) gf = g_file_new_for_path(d->path);
                gtk_source_file_set_location(d->sfile, gf);
                recent_push(d->path);
            }
            if (d->edit_gen == d->save_gen)
                gtk_text_buffer_set_modified(GTK_TEXT_BUFFER(d->buffer), FALSE);
            update_open_paths();
        }
    } else if (!d->detached &&
               !g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        if (d->auto_save_attempt) {
            if (g_error_matches(err, DEVEDIT_ERROR, DEV_ERR_EXTERNAL_CHANGE)) {
                show_transient_message("Auto-save skipped: file changed on disk");
            } else if (g_error_matches(err, DEVEDIT_ERROR, DEV_ERR_HARDLINK)) {
                show_transient_message("Auto-save skipped: file has multiple hard links");
            } else {
                g_autofree gchar *msg = g_strdup_printf("Auto-save failed: %s", err->message);
                show_transient_message(msg);
            }
        } else {
            gboolean retry = FALSE;
            if (g_error_matches(err, DEVEDIT_ERROR, DEV_ERR_EXTERNAL_CHANGE)) {
                g_autofree gchar *sec = g_strdup_printf(
                    "%s\nAnother program changed this file since it was opened or saved. "
                    "Overwrite it?", d->save_target);
                retry = confirm_dialog("File changed on disk", sec, "_Overwrite");
                if (retry) d->force_mtime_once = TRUE;
            } else if (g_error_matches(err, DEVEDIT_ERROR, DEV_ERR_HARDLINK)) {
                g_autofree gchar *sec = g_strdup_printf(
                    "%s\nThis file has multiple hard links. Saving atomically detaches this "
                    "name from the shared inode; the other links keep the old content. "
                    "Continue?", d->save_target);
                retry = confirm_dialog("Multiple hard links", sec, "_Save anyway");
                if (retry) d->allow_hardlink_once = TRUE;
            } else {
                g_autofree gchar *sec = g_strdup_printf("%s\n%s", d->save_target, err->message);
                show_error_dialog("Could not save file", sec);
            }
            if (retry && !d->detached) {
                g_autofree gchar *target = g_strdup(d->save_target);
                gboolean is_as = d->save_is_as;
                SaveDoneCb cb = d->save_cb;
                gpointer cd = d->save_cb_data;
                finish_save_attempt(d);
                start_save(d, target, is_as, cb, cd);
                return;
            }
        }
    }
    SaveDoneCb cb = d->save_cb;
    gpointer cd = d->save_cb_data;
    doc_ref(d);
    finish_save_attempt(d);
    update_open_paths();
    if (cb != NULL) cb(d, ok, cd);
    doc_unref(d);
}

static void start_save(Doc *d, const char *target, gboolean is_as,
                       SaveDoneCb cb, gpointer cb_data)
{
    if (d->io_busy) {
        g_warning("save requested while I/O busy; ignored");
        if (cb != NULL) cb(d, FALSE, cb_data);
        return;
    }
    /* Read-only documents may be exported with Save As, but must never
     * overwrite their original path through Save, Save All, or auto-save. */
    if (!readonly_save_target_allowed(d->read_only, is_as, d->path, target)) {
        show_transient_message(is_as
            ? "Read-only document: choose a different path to export"
            : "Read-only document: saving in place is disabled");
        if (cb != NULL) cb(d, FALSE, cb_data);
        return;
    }
    if (app.split_doc == d) close_split();
    GtkTextIter s, e;
    gtk_text_buffer_get_bounds(GTK_TEXT_BUFFER(d->buffer), &s, &e);
    gchar *text = gtk_text_buffer_get_text(GTK_TEXT_BUFFER(d->buffer), &s, &e, FALSE);
    /* Keep the visible buffer and the saved snapshot in sync. */
    gchar *transformed = prepare_save_text(text, d->read_only && is_as,
                                             prefs.trim_trailing, prefs.final_newline);
    if (g_strcmp0(text, transformed) != 0) {
        GtkTextBuffer *buffer = GTK_TEXT_BUFFER(d->buffer);
        GtkTextIter cursor;
        gtk_text_buffer_get_iter_at_mark(buffer, &cursor, gtk_text_buffer_get_insert(buffer));
        gint offset = gtk_text_iter_get_offset(&cursor);
        gtk_text_buffer_begin_user_action(buffer);
        gtk_text_buffer_delete(buffer, &s, &e);
        gtk_text_buffer_insert(buffer, &s, transformed, -1);
        gtk_text_buffer_get_iter_at_offset(buffer, &cursor,
            MIN(offset, gtk_text_buffer_get_char_count(buffer)));
        gtk_text_buffer_place_cursor(buffer, &cursor);
        gtk_text_buffer_end_user_action(buffer);
    }
    g_free(text);
    text = transformed;
    d->save_gen = d->edit_gen;
    SaveRequest *req = g_new0(SaveRequest, 1);
    req->path = g_strdup(target);
    req->text = text;
    req->text_len = strlen(text);
    req->encoding = d->encoding;
    req->bom = d->bom;
    req->newline = d->newline;
    req->check_mtime = !is_as && !d->force_mtime_once;
    req->mtime_sec = d->mtime_sec;
    req->mtime_nsec = d->mtime_nsec;
    req->fsize = d->fsize;
    req->allow_hardlink = d->allow_hardlink_once;
    req->backup = prefs.backup_on_save;
    req->new_mode = g_default_mode;
    d->force_mtime_once = FALSE;
    d->allow_hardlink_once = FALSE;
    d->save_target = g_strdup(target);
    d->save_is_as = is_as;
    d->save_cb = cb;
    d->save_cb_data = cb_data;
    d->saving = TRUE;
    d->io_busy = TRUE;
    d->cancel = g_cancellable_new();
    if (saving_docs != NULL) g_ptr_array_add(saving_docs, doc_ref(d));
    update_open_paths();
    if (!d->detached)
        gtk_text_view_set_editable(GTK_TEXT_VIEW(d->view), FALSE);
    GTask *t = g_task_new(NULL, d->cancel, save_done_cb, doc_ref(d));
    g_task_set_task_data(t, req, (GDestroyNotify)save_request_free);
    g_task_run_in_thread(t, save_thread);
    g_object_unref(t);
    refresh_ui();
}

static gchar *save_as_choose(Doc *d)
{
    GtkWidget *dlg = gtk_file_chooser_dialog_new("Save As", GTK_WINDOW(app.window),
        GTK_FILE_CHOOSER_ACTION_SAVE,
        "_Cancel", GTK_RESPONSE_CANCEL, "_Save", GTK_RESPONSE_ACCEPT, NULL);
    gtk_file_chooser_set_local_only(GTK_FILE_CHOOSER(dlg), TRUE);
    gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(dlg), TRUE);
    gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(dlg), d->label);
    gint r = gtk_dialog_run(GTK_DIALOG(dlg));
    g_autofree gchar *raw = NULL;
    if (r == GTK_RESPONSE_ACCEPT)
        raw = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dlg));
    gtk_widget_destroy(dlg);
    if (raw == NULL) return NULL;
    g_autoptr(GError) err = NULL;
    gchar *real = resolve_path(raw, &err);
    if (real == NULL) {
        show_error_dialog("Could not resolve save target",
            err != NULL ? err->message : "Unknown error");
        return NULL;
    }
    Doc *other = find_doc_by_path(real);
    Doc *pending = find_doc_by_save_target(real);
    if ((other != NULL && other != d) || (pending != NULL && pending != d)) {
        g_free(real);
        show_error_dialog("File already open or being saved",
            "That file is already open or is the destination of another save. "
            "Saving it twice could lose data.");
        return NULL;
    }
    return real;
}

/* ------------------------------ close / quit ----------------------- */

static void detach_doc(Doc *d)
{
    if (d->detached) return;
    if (app.split_doc == d) close_split();
    if (!app.quitting && d->path != NULL) closed_push(d->path);
    d->detached = TRUE;
    recovery_cancel_timer(d);
    rainbow_cancel_timer(d);
    dev_mru_forget(&tab_mru, d);
    recovery_clear_snapshot(d);
    if (d->cancel != NULL) g_cancellable_cancel(d->cancel);
    g_signal_handlers_disconnect_by_data(d->buffer, d);
    g_signal_handlers_disconnect_by_data(d->view, d);
    GtkWidget *page = d->page;
    d->page = NULL;
    g_clear_object(&d->view);
    d->tab_label = NULL;
    d->tab_close = NULL;
    d->breadcrumb = NULL;
    if (page != NULL) {
        gint num = gtk_notebook_page_num(GTK_NOTEBOOK(app.notebook), page);
        if (num >= 0)
            gtk_notebook_remove_page(GTK_NOTEBOOK(app.notebook), num);
    }
    if (!app.quitting &&
        gtk_notebook_get_n_pages(GTK_NOTEBOOK(app.notebook)) == 0)
        new_untitled();
    refresh_ui();
    update_open_paths();
}

static void close_save_cb(Doc *d, gboolean ok, gpointer data)
{
    (void)data;
    if (ok) detach_doc(d);
}

static gboolean doc_needs_confirm(Doc *d)
{
    return gtk_text_buffer_get_modified(GTK_TEXT_BUFFER(d->buffer)) || d->saving;
}

static void close_request(Doc *d)
{
    if (d == NULL || d->detached) return;
    if (d->pinned) {
        show_transient_message("Tab is pinned — unpin it from the tab menu first");
        return;
    }
    if (d->saving) {
        g_autofree gchar *sec = g_strdup_printf(
            "A save is still running for \u201C%s\u201D. Cancel it and discard changes?",
            d->label);
        if (confirm_dialog("Save in progress", sec, "_Discard and close"))
            detach_doc(d);
        return;
    }
    if (d->io_busy) { detach_doc(d); return; }
    if (!doc_needs_confirm(d)) { detach_doc(d); return; }
    g_autofree gchar *sec = g_strdup_printf("\u201C%s\u201D has unsaved changes.", d->label);
    gint r = save_confirm_dialog("Save changes before closing?", sec);
    if (r == RESP_DISCARD) { detach_doc(d); return; }
    if (r != RESP_SAVE) return;
    if (d->path != NULL) {
        start_save(d, d->path, FALSE, close_save_cb, NULL);
    } else {
        gchar *target = save_as_choose(d);
        if (target == NULL) return;
        start_save(d, target, TRUE, close_save_cb, NULL);
        g_free(target);
    }
}

static void on_tab_close_clicked(GtkButton *btn, gpointer data)
{
    (void)btn;
    close_request(data);
}

static void close_other_tabs(Doc *keep)
{
    GList *docs = NULL;
    gint n = gtk_notebook_get_n_pages(GTK_NOTEBOOK(app.notebook));
    for (gint i = 0; i < n; i++) {
        GtkWidget *page = gtk_notebook_get_nth_page(GTK_NOTEBOOK(app.notebook), i);
        Doc *d = g_object_get_data(G_OBJECT(page), "devedit-doc");
        if (d != NULL && d != keep)
            docs = g_list_append(docs, doc_ref(d));
    }
    for (GList *l = docs; l != NULL; l = l->next) {
        Doc *d = l->data;
        if (!d->detached) close_request(d);
        doc_unref(d);
    }
    g_list_free(docs);
}

static void on_tab_menu_close(GtkMenuItem *item, gpointer data)
{
    (void)data;
    Doc *d = g_object_get_data(G_OBJECT(item), "tab-doc");
    if (d != NULL) close_request(d);
}

static void on_tab_menu_close_others(GtkMenuItem *item, gpointer data)
{
    (void)item;
    close_other_tabs(data);
}

static void on_tab_menu_close_all(GtkMenuItem *item, gpointer data)
{
    (void)item; (void)data;
    close_other_tabs(NULL);
}

static void close_tabs_in_direction(Doc *current, gint direction)
{
    gint current_idx = -1;
    gint n = gtk_notebook_get_n_pages(GTK_NOTEBOOK(app.notebook));
    for (gint i = 0; i < n; i++) {
        GtkWidget *page = gtk_notebook_get_nth_page(GTK_NOTEBOOK(app.notebook), i);
        if (g_object_get_data(G_OBJECT(page), "devedit-doc") == current) {
            current_idx = i;
            break;
        }
    }
    if (current_idx < 0) return;
    GList *docs = NULL;
    for (gint i = 0; i < n; i++) {
        if (direction > 0 ? i <= current_idx : i >= current_idx) continue;
        GtkWidget *page = gtk_notebook_get_nth_page(GTK_NOTEBOOK(app.notebook), i);
        Doc *d = g_object_get_data(G_OBJECT(page), "devedit-doc");
        if (d != NULL) docs = g_list_append(docs, doc_ref(d));
    }
    for (GList *l = docs; l != NULL; l = l->next) {
        Doc *d = l->data;
        if (!d->detached) close_request(d);
        doc_unref(d);
    }
    g_list_free(docs);
}

static void on_tab_menu_close_right(GtkMenuItem *item, gpointer data)
{
    (void)item;
    close_tabs_in_direction((Doc *)data, +1);
}

static void on_tab_menu_close_left(GtkMenuItem *item, gpointer data)
{
    (void)item;
    close_tabs_in_direction((Doc *)data, -1);
}

static void cmd_copy_path(Doc *d)
{
    if (d == NULL) return;
    if (d->path == NULL) {
        show_transient_message("Untitled document has no file path");
        return;
    }
    gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), d->path, -1);
    g_autofree gchar *msg = g_strdup_printf("Copied path: %s", d->path);
    show_transient_message(msg);
}

static void on_tab_menu_copy_path(GtkMenuItem *item, gpointer data)
{
    (void)item;
    cmd_copy_path((Doc *)data);
}

static void toggle_pin(Doc *d)
{
    if (d == NULL || d->detached) return;
    d->pinned = !d->pinned;
    update_tab_label(d);
}

static void on_tab_menu_pin(GtkMenuItem *item, gpointer data)
{
    (void)item;
    toggle_pin((Doc *)data);
}

static gboolean on_tab_button_press(GtkWidget *w, GdkEventButton *ev, gpointer data)
{
    (void)w;
    Doc *d = data;
    dev_mru_stop(&tab_mru);
    if (ev->button == 2) {
        close_request(d);
        return TRUE;
    }
    if (ev->button != 3) return FALSE;
    GtkWidget *menu = gtk_menu_new();
    GtkWidget *item = gtk_menu_item_new_with_label("Copy Full Path");
    g_signal_connect(item, "activate", G_CALLBACK(on_tab_menu_copy_path), d);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
    item = gtk_menu_item_new_with_label(d->pinned ? "Unpin Tab" : "Pin Tab");
    g_signal_connect(item, "activate", G_CALLBACK(on_tab_menu_pin), d);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
    item = gtk_menu_item_new_with_label("Close");
    g_object_set_data(G_OBJECT(item), "tab-doc", d);
    g_signal_connect(item, "activate", G_CALLBACK(on_tab_menu_close), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
    item = gtk_menu_item_new_with_label("Close Other Tabs");
    g_signal_connect(item, "activate", G_CALLBACK(on_tab_menu_close_others), d);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
    item = gtk_menu_item_new_with_label("Close Tabs to the Right");
    g_signal_connect(item, "activate", G_CALLBACK(on_tab_menu_close_right), d);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
    item = gtk_menu_item_new_with_label("Close Tabs to the Left");
    g_signal_connect(item, "activate", G_CALLBACK(on_tab_menu_close_left), d);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
    item = gtk_menu_item_new_with_label("Close All Tabs");
    g_signal_connect(item, "activate", G_CALLBACK(on_tab_menu_close_all), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
    g_signal_connect_swapped(menu, "deactivate", G_CALLBACK(gtk_widget_destroy), menu);
    gtk_widget_show_all(menu);
    gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)ev);
    return TRUE;
}

typedef struct {
    GList *pending;
    GPtrArray *paths;
    GPtrArray *lines;
    GPtrArray *flags;
} QuitCtx;

static void quit_remember(QuitCtx *ctx, Doc *d)
{
    if (d->path == NULL || ctx->paths->len >= MAX_SESSION) return;
    g_ptr_array_add(ctx->paths, g_strdup(d->path));
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_mark(GTK_TEXT_BUFFER(d->buffer), &it,
        gtk_text_buffer_get_insert(GTK_TEXT_BUFFER(d->buffer)));
    g_ptr_array_add(ctx->lines, GINT_TO_POINTER(gtk_text_iter_get_line(&it) + 1));
    gint flags = (d->pinned ? SESSION_PIN : 0) | (d->read_only ? SESSION_READONLY : 0);
    g_ptr_array_add(ctx->flags, GINT_TO_POINTER(flags));
}

static void quit_abort(QuitCtx *ctx)
{
    for (GList *l = ctx->pending; l != NULL; l = l->next)
        doc_unref(l->data);
    g_list_free(ctx->pending);
    g_ptr_array_unref(ctx->paths);
    g_ptr_array_unref(ctx->lines);
    g_ptr_array_unref(ctx->flags);
    g_free(ctx);
    app.quitting = FALSE;
    gtk_widget_set_sensitive(app.window, TRUE);
}

static void quit_step(QuitCtx *ctx);

static void quit_save_cb(Doc *d, gboolean ok, gpointer data)
{
    QuitCtx *ctx = data;
    gtk_widget_set_sensitive(app.window, TRUE);
    if (ok) {
        quit_remember(ctx, d);
        quit_step(ctx);
    } else {
        quit_abort(ctx);
    }
}

static void quit_step(QuitCtx *ctx)
{
    while (ctx->pending != NULL) {
        Doc *d = ctx->pending->data;
        ctx->pending = g_list_delete_link(ctx->pending, ctx->pending);
        if (d->detached) { doc_unref(d); continue; }
        if (!doc_needs_confirm(d)) {
            quit_remember(ctx, d);
            doc_unref(d);
            continue;
        }
        g_autofree gchar *sec = g_strdup_printf("\u201C%s\u201D has unsaved changes.", d->label);
        gint r = save_confirm_dialog("Save changes before quitting?", sec);
        if (r == RESP_DISCARD) {
            quit_remember(ctx, d);
            doc_unref(d);
            continue;
        }
        if (r != RESP_SAVE) { doc_unref(d); quit_abort(ctx); return; }
        gchar *target = NULL;
        gboolean is_as = FALSE;
        if (d->path != NULL) {
            target = g_strdup(d->path);
        } else {
            target = save_as_choose(d);
            is_as = TRUE;
            if (target == NULL) { doc_unref(d); quit_abort(ctx); return; }
        }
        gtk_widget_set_sensitive(app.window, FALSE);
        start_save(d, target, is_as, quit_save_cb, ctx);
        g_free(target);
        doc_unref(d);
        return;
    }
    /* Commit the session only after the quit flow has completed. */
    for (gint i = 0; i < MAX_SESSION; i++) {
        g_free(session_paths[i]);
        session_paths[i] = NULL;
        session_lines[i] = 0;
        session_flags[i] = 0;
    }
    session_count = 0;
    for (guint i = 0; i < ctx->paths->len; i++) {
        session_paths[session_count] = g_strdup(g_ptr_array_index(ctx->paths, i));
        session_lines[session_count] = GPOINTER_TO_INT(g_ptr_array_index(ctx->lines, i));
        session_flags[session_count] = GPOINTER_TO_INT(g_ptr_array_index(ctx->flags, i));
        session_count++;
    }
    g_ptr_array_unref(ctx->paths);
    g_ptr_array_unref(ctx->lines);
    g_ptr_array_unref(ctx->flags);
    g_free(ctx);
    gint w = 0, h = 0;
    gtk_window_get_size(GTK_WINDOW(app.window), &w, &h);
    prefs.win_w = w;
    prefs.win_h = h;
    prefs_save();
    gtk_widget_destroy(app.window);
}

static void quit_request(void)
{
    if (app.quitting) return;
    if (app.save_all_active) {
        show_error_dialog("Save All in progress", "Wait for Save All to finish before quitting.");
        return;
    }
    gint n = gtk_notebook_get_n_pages(GTK_NOTEBOOK(app.notebook));
    for (gint i = 0; i < n; i++) {
        GtkWidget *page = gtk_notebook_get_nth_page(GTK_NOTEBOOK(app.notebook), i);
        Doc *d = g_object_get_data(G_OBJECT(page), "devedit-doc");
        if (d != NULL && d->io_busy) {
            show_error_dialog("File operation in progress", "Wait for file operations to finish before quitting.");
            return;
        }
    }
    app.quitting = TRUE;
    QuitCtx *ctx = g_new0(QuitCtx, 1);
    ctx->paths = g_ptr_array_new_with_free_func(g_free);
    ctx->lines = g_ptr_array_new();
    ctx->flags = g_ptr_array_new();
    for (gint i = 0; i < n; i++) {
        GtkWidget *page = gtk_notebook_get_nth_page(GTK_NOTEBOOK(app.notebook), i);
        Doc *d = g_object_get_data(G_OBJECT(page), "devedit-doc");
        if (d != NULL) ctx->pending = g_list_append(ctx->pending, doc_ref(d));
    }
    quit_step(ctx);
}

static gboolean on_delete_event(GtkWidget *w, GdkEvent *ev, gpointer data)
{
    (void)w; (void)ev; (void)data;
    quit_request();
    return TRUE;
}

static void on_window_destroy(GtkWidget *w, gpointer data)
{
    (void)w; (void)data;
    if (app.closed_paths != NULL) {
        g_list_free_full(app.closed_paths, g_free);
        app.closed_paths = NULL;
    }
    for (gint i = 0; i < recent_count; i++) {
        g_free(recent_paths[i]);
        recent_paths[i] = NULL;
    }
    recent_count = 0;
    for (gint i = 0; i < MAX_SESSION; i++) {
        g_free(session_paths[i]);
        session_paths[i] = NULL;
    }
    session_count = 0;
    gtk_main_quit();
}

/* --------------------------- view / prefs commands ----------------- */

static guint auto_save_source = 0;

static gboolean auto_save_tick(gpointer data)
{
    (void)data;
    if (app.quitting) return G_SOURCE_CONTINUE;
    gint n = gtk_notebook_get_n_pages(GTK_NOTEBOOK(app.notebook));
    for (gint i = 0; i < n; i++) {
        GtkWidget *page = gtk_notebook_get_nth_page(GTK_NOTEBOOK(app.notebook), i);
        Doc *d = g_object_get_data(G_OBJECT(page), "devedit-doc");
        if (d == NULL || d->detached || d->read_only || d->io_busy || d->path == NULL) continue;
        if (!gtk_text_buffer_get_modified(GTK_TEXT_BUFFER(d->buffer))) continue;
        d->auto_save_attempt = TRUE;
        start_save(d, d->path, FALSE, NULL, NULL);
    }
    return G_SOURCE_CONTINUE;
}

static void auto_save_update(void)
{
    if (auto_save_source != 0) {
        g_source_remove(auto_save_source);
        auto_save_source = 0;
    }
    if (prefs.auto_save)
        auto_save_source = g_timeout_add_seconds(60, auto_save_tick, NULL);
}

static void apply_prefs_to_all(void)
{
    gint n = gtk_notebook_get_n_pages(GTK_NOTEBOOK(app.notebook));
    for (gint i = 0; i < n; i++) {
        GtkWidget *page = gtk_notebook_get_nth_page(GTK_NOTEBOOK(app.notebook), i);
        Doc *d = g_object_get_data(G_OBJECT(page), "devedit-doc");
        if (d != NULL && !d->detached) apply_view_prefs(d);
    }
    apply_theme();
    rebuild_font_css();
    auto_save_update();
    refresh_ui();
    prefs_save();
}

static void on_toggle_wrap(GtkCheckMenuItem *item, gpointer data)
{
    (void)data;
    if (app.ui_updating) return;
    prefs.wrap = gtk_check_menu_item_get_active(item);
    apply_prefs_to_all();
}

static void on_toggle_white(GtkCheckMenuItem *item, gpointer data)
{
    (void)data;
    if (app.ui_updating) return;
    prefs.whitespace = gtk_check_menu_item_get_active(item);
    apply_prefs_to_all();
}

static void on_toggle_indent_guides(GtkCheckMenuItem *item, gpointer data)
{
    (void)data;
    if (app.ui_updating) return;
    prefs.indent_guides = gtk_check_menu_item_get_active(item);
    apply_prefs_to_all();
}

static void on_toggle_line_numbers(GtkCheckMenuItem *item, gpointer data)
{
    (void)data;
    if (app.ui_updating) return;
    prefs.line_numbers = gtk_check_menu_item_get_active(item);
    apply_prefs_to_all();
}

static void on_toggle_highlight_line(GtkCheckMenuItem *item, gpointer data)
{
    (void)data;
    if (app.ui_updating) return;
    prefs.highlight_line = gtk_check_menu_item_get_active(item);
    apply_prefs_to_all();
}

static void on_toggle_right_margin(GtkCheckMenuItem *item, gpointer data)
{
    (void)data;
    if (app.ui_updating) return;
    prefs.right_margin = gtk_check_menu_item_get_active(item);
    apply_prefs_to_all();
}

static void apply_minimap_visibility(gboolean visible)
{
    prefs.minimap = visible;
    for (GList *l = all_docs; l != NULL; l = l->next) {
        Doc *d = l->data;
        if (d->minimap != NULL)
            gtk_widget_set_visible(d->minimap, visible);
    }
    if (app.split_minimap != NULL)
        gtk_widget_set_visible(app.split_minimap, visible);
}

static void on_toggle_minimap(GtkCheckMenuItem *item, gpointer data)
{
    (void)data;
    if (app.ui_updating) return;
    apply_minimap_visibility(gtk_check_menu_item_get_active(item));
    prefs_save();
}

static void on_theme_selected(GtkCheckMenuItem *item, gpointer data)
{
    (void)data;
    if (app.ui_updating || !gtk_check_menu_item_get_active(item)) return;
    gint idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(item), "theme-idx"));
    if (idx >= 0 && idx < N_THEMES && idx != prefs.theme) {
        prefs.theme = idx;
        apply_theme();
        prefs_save();
        refresh_ui();
    }
}

static void cmd_cycle_theme(void)
{
    prefs.theme = (prefs.theme + 1) % N_THEMES;
    apply_theme();
    prefs_save();
    refresh_ui();
}

static void zoom_by(gint delta)
{
    prefs.font_delta = CLAMP(prefs.font_delta + delta, -5, 24);
    rebuild_font_css();
    prefs_save();
}

static gboolean on_view_scroll(GtkWidget *view, GdkEventScroll *ev, gpointer data)
{
    (void)view; (void)data;
    if ((ev->state & GDK_CONTROL_MASK) == 0) return FALSE;
    if (ev->direction == GDK_SCROLL_UP) { zoom_by(1); return TRUE; }
    if (ev->direction == GDK_SCROLL_DOWN) { zoom_by(-1); return TRUE; }
    return FALSE;
}

static void on_zoom_in(GtkWidget *w, gpointer data)  { (void)w; (void)data; zoom_by(1); }
static void on_zoom_out(GtkWidget *w, gpointer data) { (void)w; (void)data; zoom_by(-1); }
static void on_zoom_reset(GtkWidget *w, gpointer data)
{
    (void)w; (void)data;
    prefs.font_delta = 0;
    rebuild_font_css();
    prefs_save();
}

static void on_fullscreen(GtkWidget *w, gpointer data)
{
    (void)w; (void)data;
    /* Decide by the actual window state: pressing F11 while already
     * fullscreen must leave fullscreen, and a maximized window is not
     * fullscreen. */
    GdkWindow *gdk = gtk_widget_get_window(app.window);
    gboolean fullscreen = gdk != NULL &&
        (gdk_window_get_state(gdk) & GDK_WINDOW_STATE_FULLSCREEN) != 0;
    if (fullscreen)
        gtk_window_unfullscreen(GTK_WINDOW(app.window));
    else
        gtk_window_fullscreen(GTK_WINDOW(app.window));
}

static GtkWidget *preferences_page(GtkWidget *notebook, const char *title)
{
    GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_margin_start(page, 16);
    gtk_widget_set_margin_end(page, 16);
    gtk_widget_set_margin_top(page, 14);
    gtk_widget_set_margin_bottom(page, 14);
    gtk_notebook_append_page(GTK_NOTEBOOK(notebook), page, gtk_label_new(title));
    return page;
}

static GtkWidget *preferences_grid(GtkWidget *page)
{
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 9);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 14);
    gtk_box_pack_start(GTK_BOX(page), grid, FALSE, FALSE, 0);
    return grid;
}

static GtkWidget *preferences_check(GtkWidget *grid, const char *label,
                                    gboolean active, gint row)
{
    GtkWidget *check = gtk_check_button_new_with_label(label);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(check), active);
    gtk_grid_attach(GTK_GRID(grid), check, 0, row, 2, 1);
    return check;
}

static GtkWidget *preferences_spin(GtkWidget *grid, const char *label,
                                   gdouble value, gdouble min, gdouble max,
                                   gint row)
{
    GtkWidget *caption = gtk_label_new_with_mnemonic(label);
    gtk_label_set_xalign(GTK_LABEL(caption), 0.0);
    GtkWidget *spin = gtk_spin_button_new_with_range(min, max, 1.0);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(spin), value);
    gtk_label_set_mnemonic_widget(GTK_LABEL(caption), spin);
    gtk_widget_set_hexpand(spin, FALSE);
    gtk_grid_attach(GTK_GRID(grid), caption, 0, row, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), spin, 1, row, 1, 1);
    return spin;
}

static void on_preferences(GtkWidget *w, gpointer data)
{
    (void)w; (void)data;
    GtkWidget *dlg = gtk_dialog_new_with_buttons("Preferences", GTK_WINDOW(app.window),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        "_Cancel", GTK_RESPONSE_CANCEL, "_Save", GTK_RESPONSE_OK, NULL);
    gtk_window_set_default_size(GTK_WINDOW(dlg), 520, 480);
    gtk_window_set_resizable(GTK_WINDOW(dlg), TRUE);

    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
    GtkWidget *notebook = gtk_notebook_new();
    gtk_widget_set_margin_start(notebook, 8);
    gtk_widget_set_margin_end(notebook, 8);
    gtk_widget_set_margin_top(notebook, 8);
    gtk_widget_set_margin_bottom(notebook, 8);
    gtk_box_pack_start(GTK_BOX(content), notebook, TRUE, TRUE, 0);

    GtkWidget *editor_grid = preferences_grid(
        preferences_page(notebook, "Editor"));
    GtkWidget *c_line = preferences_check(editor_grid, "Show line numbers",
                                           prefs.line_numbers, 0);
    GtkWidget *c_hl = preferences_check(editor_grid, "Highlight current line",
                                         prefs.highlight_line, 1);
    GtkWidget *c_marg = preferences_check(editor_grid, "Show right margin",
                                           prefs.right_margin, 2);
    GtkWidget *c_wr = preferences_check(editor_grid, "Wrap long lines",
                                         prefs.wrap, 3);
    GtkWidget *c_ws = preferences_check(editor_grid, "Show whitespace characters",
                                         prefs.whitespace, 4);
    GtkWidget *c_guides = preferences_check(editor_grid, "Show indentation guides",
                                             prefs.indent_guides, 5);
    GtkWidget *c_br = preferences_check(editor_grid, "Highlight matching brackets",
                                         prefs.bracket_match, 6);
    GtkWidget *s_mar = preferences_spin(editor_grid, "Right margin _column",
                                         prefs.margin_pos, 1.0, 1000.0, 7);
    GtkWidget *c_minimap = preferences_check(editor_grid, "Show minimap",
                                              prefs.minimap, 8);

    GtkWidget *indent_grid = preferences_grid(
        preferences_page(notebook, "Indentation"));
    GtkWidget *c_sp = preferences_check(indent_grid, "Insert spaces instead of tabs",
                                         prefs.insert_spaces, 0);
    GtkWidget *c_ai = preferences_check(indent_grid, "Automatically indent new lines",
                                         prefs.auto_indent, 1);
    GtkWidget *s_tab = preferences_spin(indent_grid, "Tab _width",
                                         prefs.tab_width, 1.0, 16.0, 2);

    GtkWidget *files_grid = preferences_grid(
        preferences_page(notebook, "Files"));
    GtkWidget *c_bak = preferences_check(files_grid,
        "Keep a backup of the previous version when saving", prefs.backup_on_save, 0);
    GtkWidget *c_tr = preferences_check(files_grid,
        "Trim trailing whitespace when saving", prefs.trim_trailing, 1);
    GtkWidget *c_nl = preferences_check(files_grid,
        "Ensure files end with a newline", prefs.final_newline, 2);
    GtkWidget *c_as = preferences_check(files_grid,
        "Auto-save modified files every minute", prefs.auto_save, 3);

    gtk_widget_show_all(notebook);
    if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_OK) {
        prefs.line_numbers   = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(c_line));
        prefs.highlight_line = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(c_hl));
        prefs.right_margin   = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(c_marg));
        prefs.wrap           = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(c_wr));
        prefs.whitespace     = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(c_ws));
        prefs.indent_guides  = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(c_guides));
        prefs.bracket_match  = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(c_br));
        prefs.insert_spaces  = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(c_sp));
        prefs.auto_indent    = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(c_ai));
        prefs.backup_on_save = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(c_bak));
        prefs.trim_trailing  = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(c_tr));
        prefs.final_newline  = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(c_nl));
        prefs.auto_save      = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(c_as));
        apply_minimap_visibility(
            gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(c_minimap)));
        prefs.tab_width      = (guint)gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(s_tab));
        prefs.margin_pos     = (guint)gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(s_mar));
        gint npages = gtk_notebook_get_n_pages(GTK_NOTEBOOK(app.notebook));
        for (gint i = 0; i < npages; i++) {
            GtkWidget *page = gtk_notebook_get_nth_page(GTK_NOTEBOOK(app.notebook), i);
            Doc *doc = g_object_get_data(G_OBJECT(page), "devedit-doc");
            if (doc != NULL) {
                doc->indent_spaces = prefs.insert_spaces;
                doc->indent_width = prefs.tab_width;
            }
        }
        apply_prefs_to_all();
    }
    gtk_widget_destroy(dlg);
}

/* ------------------------ file / edit commands --------------------- */

static void on_new(GtkWidget *w, gpointer data) { (void)w; (void)data; new_untitled(); }

static void on_open(GtkWidget *w, gpointer data)
{
    (void)w; (void)data;
    GtkWidget *dlg = gtk_file_chooser_dialog_new("Open Files", GTK_WINDOW(app.window),
        GTK_FILE_CHOOSER_ACTION_OPEN,
        "_Cancel", GTK_RESPONSE_CANCEL, "_Open", GTK_RESPONSE_ACCEPT, NULL);
    gtk_file_chooser_set_local_only(GTK_FILE_CHOOSER(dlg), TRUE);
    gtk_file_chooser_set_select_multiple(GTK_FILE_CHOOSER(dlg), TRUE);
    if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
        GSList *files = gtk_file_chooser_get_filenames(GTK_FILE_CHOOSER(dlg));
        for (GSList *l = files; l != NULL; l = l->next)
            open_file_flow(l->data, 0);
        g_slist_free_full(files, g_free);
    }
    gtk_widget_destroy(dlg);
}

static void on_save(GtkWidget *w, gpointer data)
{
    (void)w; (void)data;
    Doc *d = current_doc();
    if (d == NULL || d->io_busy) return;
    if (d->path != NULL) start_save(d, d->path, FALSE, NULL, NULL);
    else {
        gchar *t = save_as_choose(d);
        if (t != NULL) { start_save(d, t, TRUE, NULL, NULL); g_free(t); }
    }
}

static void on_save_as(GtkWidget *w, gpointer data)
{
    (void)w; (void)data;
    Doc *d = current_doc();
    if (d == NULL || d->io_busy) return;
    gchar *t = save_as_choose(d);
    if (t != NULL) { start_save(d, t, TRUE, NULL, NULL); g_free(t); }
}

typedef struct { GList *remaining; } SaveAllCtx;

static void save_all_free(SaveAllCtx *ctx)
{
    g_list_free_full(ctx->remaining, (GDestroyNotify)doc_unref);
    g_free(ctx);
    app.save_all_active = FALSE;
}

static void save_all_step(SaveAllCtx *ctx);

static void save_all_done(Doc *d, gboolean ok, gpointer data)
{
    (void)d;
    SaveAllCtx *ctx = data;
    if (ok) save_all_step(ctx);
    else save_all_free(ctx);
}

static void save_all_step(SaveAllCtx *ctx)
{
    while (ctx->remaining != NULL) {
        Doc *d = ctx->remaining->data;
        ctx->remaining = g_list_delete_link(ctx->remaining, ctx->remaining);
        if (d->detached || d->read_only || !gtk_text_buffer_get_modified(GTK_TEXT_BUFFER(d->buffer))) {
            doc_unref(d);
            continue;
        }
        if (d->io_busy) {
            show_error_dialog("File operation in progress",
                              "Wait for the operation to finish, then run Save All again.");
            doc_unref(d);
            save_all_free(ctx);
            return;
        }
        g_autofree gchar *target = d->path ? g_strdup(d->path) : save_as_choose(d);
        if (target == NULL) {
            doc_unref(d);
            save_all_free(ctx);
            return;
        }
        start_save(d, target, d->path == NULL, save_all_done, ctx);
        doc_unref(d);
        return;
    }
    save_all_free(ctx);
}

static void on_save_all(GtkWidget *w, gpointer data)
{
    (void)w; (void)data;
    if (app.save_all_active || app.quitting) return;
    app.save_all_active = TRUE;
    SaveAllCtx *ctx = g_new0(SaveAllCtx, 1);
    gint n = gtk_notebook_get_n_pages(GTK_NOTEBOOK(app.notebook));
    for (gint i = 0; i < n; i++) {
        GtkWidget *page = gtk_notebook_get_nth_page(GTK_NOTEBOOK(app.notebook), i);
        Doc *d = g_object_get_data(G_OBJECT(page), "devedit-doc");
        if (d != NULL && !d->detached)
            ctx->remaining = g_list_append(ctx->remaining, doc_ref(d));
    }
    save_all_step(ctx);
}

static void on_close(GtkWidget *w, gpointer data)
{
    (void)w; (void)data;
    close_request(current_doc());
}

static void on_quit(GtkWidget *w, gpointer data) { (void)w; (void)data; quit_request(); }

static void on_undo(GtkWidget *w, gpointer data)
{
    (void)w; (void)data;
    Doc *d = current_doc();
    if (d != NULL && !d->io_busy && doc_editable(d) &&
        gtk_source_buffer_can_undo(d->buffer))
        gtk_source_buffer_undo(d->buffer);
}

static void on_redo(GtkWidget *w, gpointer data)
{
    (void)w; (void)data;
    Doc *d = current_doc();
    if (d != NULL && !d->io_busy && doc_editable(d) &&
        gtk_source_buffer_can_redo(d->buffer))
        gtk_source_buffer_redo(d->buffer);
}

static void on_clipboard(GtkWidget *w, gpointer data)
{
    (void)w;
    Doc *d = current_doc();
    if (d != NULL && !d->io_busy) {
        if (!doc_editable(d) && g_strcmp0(data, "copy-clipboard") != 0) return;
        g_signal_emit_by_name(d->view, (const gchar *)data);
    }
}

static void on_about(GtkWidget *w, gpointer data)
{
    (void)w; (void)data;
    static const gchar *const authors[] = {
        "ChatGPT", "Qwen", "DeepSeek", "Mistral Vibe", "Z.AI (GLM)", NULL
    };
    gtk_show_about_dialog(GTK_WINDOW(app.window),
        "program-name", "DevEdit",
        "version", "0.8.0",
        "comments", "A fast, safety-first, zero-telemetry text and code editor.\n"
                    "Local files only: no networking, no shell execution, no telemetry.",
        "copyright", "Copyright \u00A9 2026 DevEdit contributors",
        "license-type", GTK_LICENSE_CUSTOM,
        "license", "Licensed under the Apache License, Version 2.0. "
                   "See the LICENSE file for the complete license text.",
        "authors", (gchar **)authors,
        "logo-icon-name", "accessories-text-editor",
        "title", "About DevEdit",
        NULL);
}

static gboolean on_key_press(GtkWidget *w, GdkEventKey *ev, gpointer data)
{
    (void)w; (void)data;
    GdkModifierType mods = ev->state & gtk_accelerator_get_default_mod_mask();
    if (mods == GDK_CONTROL_MASK && ev->keyval == GDK_KEY_Tab) {
        guint64 now = g_get_monotonic_time() / 1000;
        Doc *cur = current_doc();
        if (cur != NULL && !dev_mru_cycling(&tab_mru, now))
            dev_mru_touch(&tab_mru, cur);
        Doc *target = dev_mru_cycle(&tab_mru, +1, now);
        if (target != NULL && target != cur) activate_doc(target);
        return TRUE;
    }
    if (mods == (GDK_CONTROL_MASK | GDK_SHIFT_MASK) &&
        (ev->keyval == GDK_KEY_Tab || ev->keyval == GDK_KEY_ISO_Left_Tab)) {
        guint64 now = g_get_monotonic_time() / 1000;
        Doc *cur = current_doc();
        if (cur != NULL && !dev_mru_cycling(&tab_mru, now))
            dev_mru_touch(&tab_mru, cur);
        Doc *target = dev_mru_cycle(&tab_mru, -1, now);
        if (target != NULL && target != cur) activate_doc(target);
        return TRUE;
    }
    if (mods == GDK_CONTROL_MASK && ev->keyval == GDK_KEY_Page_Up) {
        gtk_notebook_prev_page(GTK_NOTEBOOK(app.notebook));
        return TRUE;
    }
    if (mods == GDK_CONTROL_MASK && ev->keyval == GDK_KEY_Page_Down) {
        gtk_notebook_next_page(GTK_NOTEBOOK(app.notebook));
        return TRUE;
    }
    GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(app.window));
    if (focus != NULL && GTK_IS_TEXT_VIEW(focus) && mods == GDK_CONTROL_MASK) {
        Doc *d = current_doc();
        if (ev->keyval == GDK_KEY_Delete) {
            if (d) cmd_delete_word_forward(d);
            return TRUE;
        }
        if (ev->keyval == GDK_KEY_BackSpace) {
            if (d) cmd_delete_word_backward(d);
            return TRUE;
        }
        if (ev->keyval == GDK_KEY_Left) {
            if (d) cmd_move_word(d, -1);
            return TRUE;
        }
        if (ev->keyval == GDK_KEY_Right) {
            if (d) cmd_move_word(d, +1);
            return TRUE;
        }
    }
    if (ev->keyval == GDK_KEY_Escape) {
        guint64 now = g_get_monotonic_time() / 1000;
        if (dev_mru_cycling(&tab_mru, now)) {
            dev_mru_stop(&tab_mru);
            return TRUE;
        }
    }
    if (ev->keyval == GDK_KEY_Escape && app.search_bar != NULL &&
        gtk_widget_get_visible(app.search_bar)) {
        search_hide();
        return TRUE;
    }
    return FALSE;
}

static void on_drag_data_received(GtkWidget *w, GdkDragContext *ctx, gint x, gint y,
                                  GtkSelectionData *sel, guint info, guint time,
                                  gpointer data)
{
    (void)w; (void)x; (void)y; (void)info; (void)data;
    gchar **uris = gtk_selection_data_get_uris(sel);
    gboolean ok = FALSE;
    if (uris != NULL) {
        for (gsize i = 0; uris[i] != NULL; i++) {
            g_autofree gchar *path = g_filename_from_uri(uris[i], NULL, NULL);
            if (path != NULL) { open_file_flow(path, 0); ok = TRUE; }
        }
        g_strfreev(uris);
    }
    gtk_drag_finish(ctx, ok, FALSE, time);
}

static GtkWidget *add_menu_item(GtkWidget *menu, const char *label,
                                guint key, GdkModifierType mods,
                                GCallback cb, gpointer cb_data)
{
    GtkWidget *item = gtk_menu_item_new_with_mnemonic(label);
    g_signal_connect(item, "activate", cb, cb_data);
    if (key != 0)
        gtk_widget_add_accelerator(item, "activate", app.accel, key, mods,
                                   GTK_ACCEL_VISIBLE);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
    return item;
}

static GtkWidget *add_check_item(GtkWidget *menu, const char *label,
                                 GCallback cb, gboolean active)
{
    GtkWidget *item = gtk_check_menu_item_new_with_mnemonic(label);
    gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(item), active);
    g_signal_connect(item, "toggled", cb, NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
    return item;
}

/* ----------------------------- closed tabs ------------------------- */

static void closed_push(const char *path)
{
    if (path == NULL) return;
    for (GList *l = app.closed_paths; l != NULL; l = l->next)
        if (g_strcmp0(l->data, path) == 0) return;
    app.closed_paths = g_list_prepend(app.closed_paths, g_strdup(path));
    while (g_list_length(app.closed_paths) > 20u) {
        GList *last = g_list_last(app.closed_paths);
        g_free(last->data);
        app.closed_paths = g_list_delete_link(app.closed_paths, last);
    }
}

static void cmd_reopen_closed(void)
{
    if (app.closed_paths == NULL) return;
    g_autofree gchar *path = g_strdup(app.closed_paths->data);
    g_free(app.closed_paths->data);
    app.closed_paths = g_list_delete_link(app.closed_paths, app.closed_paths);
    open_file_flow(path, 0);
}

static void reload_done(GObject *source, GAsyncResult *result, gpointer data)
{
    (void)source;
    Doc *d = data;
    g_autoptr(GError) error = NULL;
    g_autoptr(LoadResult) loaded = g_task_propagate_pointer(G_TASK(result), &error);
    if (!d->detached) {
        d->io_busy = FALSE;
        g_clear_object(&d->cancel);
        gtk_text_view_set_editable(GTK_TEXT_VIEW(d->view), !d->read_only);
        if (loaded != NULL) {
            GtkTextBuffer *buffer = GTK_TEXT_BUFFER(d->buffer);
            GtkTextIter cursor;
            gtk_text_buffer_get_iter_at_mark(buffer, &cursor, gtk_text_buffer_get_insert(buffer));
            gint line = gtk_text_iter_get_line(&cursor);
            gsize length = 0;
            const gchar *text = g_bytes_get_data(loaded->text, &length);
            gtk_source_buffer_begin_not_undoable_action(d->buffer);
            gtk_text_buffer_set_text(buffer, text ? text : "", (gint)length);
            gtk_source_buffer_end_not_undoable_action(d->buffer);
            d->encoding = loaded->encoding;
            d->bom = loaded->bom;
            d->newline = loaded->newline;
            d->mixed_nl = loaded->mixed_newline;
            d->mtime_sec = loaded->mtime_sec;
            d->mtime_nsec = loaded->mtime_nsec;
            d->fsize = loaded->size;
            d->mode = loaded->mode;
            d->nlink = loaded->nlink;
            d->huge = loaded->huge;
            guess_language(d, loaded->text);
            apply_view_prefs(d);
            line = CLAMP(line, 0, gtk_text_buffer_get_line_count(buffer) - 1);
            gtk_text_buffer_get_iter_at_line(buffer, &cursor, line);
            gtk_text_buffer_place_cursor(buffer, &cursor);
            gtk_text_buffer_set_modified(buffer, FALSE);
        } else if (error != NULL && !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
            show_error_dialog("Could not reload file", error->message);
        }
        update_tab_label(d);
        refresh_ui();
    }
    doc_unref(d);
}

static void cmd_reload(void)
{
    Doc *d = current_doc();
    if (d == NULL || d->path == NULL || d->io_busy) return;
    if (gtk_text_buffer_get_modified(GTK_TEXT_BUFFER(d->buffer))) {
        g_autofree gchar *sec = g_strdup_printf(
            "\u201C%s\u201D has unsaved changes that reload will discard.", d->label);
        if (!confirm_dialog("Reload from disk?", sec, "_Reload")) return;
    }
    if (app.split_doc == d) close_split();
    d->io_busy = TRUE;
    d->cancel = g_cancellable_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(d->view), FALSE);
    GTask *task = g_task_new(NULL, d->cancel, reload_done, doc_ref(d));
    g_task_set_task_data(task, g_strdup(d->path), g_free);
    g_task_run_in_thread(task, load_thread);
    g_object_unref(task);
    refresh_ui();
}

/* --------------------------- editing commands ---------------------- */

static void line_span(Doc *d, gint *l1, gint *l2)
{
    GtkTextBuffer *b = GTK_TEXT_BUFFER(d->buffer);
    GtkTextIter s, e;
    if (!gtk_text_buffer_get_selection_bounds(b, &s, &e)) {
        gtk_text_buffer_get_iter_at_mark(b, &s, gtk_text_buffer_get_insert(b));
        e = s;
    }
    *l1 = gtk_text_iter_get_line(&s);
    *l2 = gtk_text_iter_get_line(&e);
    if (*l2 > *l1 && gtk_text_iter_get_line_offset(&e) == 0) (*l2)--;
}

static void cmd_duplicate_line(Doc *d)
{
    if (d->io_busy || !doc_editable(d)) return;
    GtkTextBuffer *b = GTK_TEXT_BUFFER(d->buffer);
    gint l1, l2;
    line_span(d, &l1, &l2);
    GtkTextIter a, z;
    gtk_text_buffer_get_iter_at_line(b, &a, l1);
    gtk_text_buffer_get_iter_at_line(b, &z, l2);
    if (!gtk_text_iter_ends_line(&z)) gtk_text_iter_forward_to_line_end(&z);
    g_autofree gchar *text = gtk_text_buffer_get_text(b, &a, &z, FALSE);
    gboolean last = (l2 == gtk_text_buffer_get_line_count(b) - 1);
    if (!last) gtk_text_iter_forward_char(&z);
    g_autofree gchar *ins = last ? g_strdup_printf("\n%s", text)
                                 : g_strdup_printf("%s\n", text);
    gtk_text_buffer_begin_user_action(b);
    gtk_text_buffer_insert(b, &z, ins, -1);
    gtk_text_buffer_end_user_action(b);
}

static void cmd_delete_line(Doc *d)
{
    if (!d->io_busy && doc_editable(d)) dev_edit_delete_lines(GTK_TEXT_BUFFER(d->buffer));
}

static void cmd_kill_line(Doc *d)
{
    if (!d->io_busy && doc_editable(d)) dev_edit_kill_line(GTK_TEXT_BUFFER(d->buffer));
}

static void cmd_join_lines(Doc *d)
{
    if (!d->io_busy && doc_editable(d)) dev_edit_join_lines(GTK_TEXT_BUFFER(d->buffer));
}

static void cmd_trim_trailing(Doc *d)
{
    if (!d->io_busy && doc_editable(d)) dev_edit_trim_trailing(GTK_TEXT_BUFFER(d->buffer));
}

static void cmd_delete_word_forward(Doc *d)
{
    if (!d->io_busy && doc_editable(d)) dev_edit_delete_word_forward(GTK_TEXT_BUFFER(d->buffer));
}

static void cmd_delete_word_backward(Doc *d)
{
    if (!d->io_busy && doc_editable(d)) dev_edit_delete_word_backward(GTK_TEXT_BUFFER(d->buffer));
}

static void cmd_move_word(Doc *d, gint direction)
{
    if (!d->io_busy) dev_edit_move_word(GTK_TEXT_BUFFER(d->buffer), direction);
}

#define COMPLETION_MENU_MAX 30

static void cb_completion_pick(GtkWidget *item, gpointer word)
{
    GtkWidget *menu = gtk_widget_get_ancestor(item, GTK_TYPE_MENU);
    Doc *d = menu != NULL
        ? g_object_get_data(G_OBJECT(menu), "completion-doc") : NULL;
    if (d != NULL && !d->detached && !d->io_busy && doc_editable(d))
        dev_completion_apply(GTK_TEXT_BUFFER(d->buffer), (const gchar *)word);
}

static void cb_completion_menu_closed(GtkMenuShell *shell, gpointer data)
{
    (void)data;
    gtk_widget_destroy(GTK_WIDGET(shell));
}

static void cmd_complete(Doc *d)
{
    if (d == NULL || d->io_busy || d->detached) return;
    if (!gtk_text_view_get_editable(GTK_TEXT_VIEW(d->view))) return;
    GtkTextBuffer *buffer = GTK_TEXT_BUFFER(d->buffer);
    GtkTextIter cursor;
    gtk_text_buffer_get_iter_at_mark(buffer, &cursor,
                                     gtk_text_buffer_get_insert(buffer));
    gchar *prefix = dev_completion_prefix_at(buffer, &cursor);
    GtkTextIter word_end = cursor;
    while (!gtk_text_iter_is_end(&word_end) &&
           dev_completion_is_word_char(gtk_text_iter_get_char(&word_end)))
        gtk_text_iter_forward_char(&word_end);
    g_autofree gchar *suffix = gtk_text_buffer_get_text(buffer, &cursor, &word_end, FALSE);
    g_autofree gchar *current_word = g_strconcat(prefix, suffix, NULL);
    gchar **candidates;
    {
        guint n_docs = g_list_length(all_docs);
        GtkTextBuffer **buffers = g_new(GtkTextBuffer *, n_docs + 1);
        guint n = 0;
        buffers[n++] = GTK_TEXT_BUFFER(d->buffer);
        for (GList *l = all_docs; l != NULL; l = l->next) {
            Doc *other = l->data;
            if (other == d || other->detached || other->buffer == NULL)
                continue;
            buffers[n++] = GTK_TEXT_BUFFER(other->buffer);
        }
        candidates = dev_completion_candidates_multi(buffers, n, prefix,
                                                     current_word);
        g_free(buffers);
    }
    g_free(prefix);
    if (candidates == NULL || candidates[0] == NULL) {
        g_strfreev(candidates);
        show_transient_message("No word completions found");
        return;
    }
    GtkWidget *menu = gtk_menu_new();
    g_object_set_data_full(G_OBJECT(menu), "completion-doc", doc_ref(d),
                            (GDestroyNotify)doc_unref);
    g_object_set_data_full(G_OBJECT(menu), "completion-candidates",
                           candidates, (GDestroyNotify)g_strfreev);
    guint n = 0;
    for (gchar **c = candidates; *c != NULL; c++) {
        if (n >= COMPLETION_MENU_MAX) {
            g_autofree gchar *more = g_strdup_printf("… and %u more",
                (guint)g_strv_length(candidates) - n);
            GtkWidget *item = gtk_menu_item_new_with_label(more);
            gtk_widget_set_sensitive(item, FALSE);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
            break;
        }
        GtkWidget *item = gtk_menu_item_new_with_label(*c);
        g_signal_connect(item, "activate", G_CALLBACK(cb_completion_pick), *c);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
        n++;
    }
    g_signal_connect(menu, "deactivate", G_CALLBACK(cb_completion_menu_closed), NULL);
    gtk_widget_show_all(menu);
    gtk_menu_popup_at_widget(GTK_MENU(menu), d->view,
                             GDK_GRAVITY_SOUTH_WEST, GDK_GRAVITY_NORTH_WEST, NULL);
}

static void cmd_change_case(Doc *d, DevEditCaseMode mode)
{
    if (!d->io_busy && doc_editable(d)) dev_edit_change_case(GTK_TEXT_BUFFER(d->buffer), mode);
}

static void cmd_sort_lines(Doc *d)
{
    if (!d->io_busy && doc_editable(d)) dev_edit_sort_lines(GTK_TEXT_BUFFER(d->buffer));
}

static void cmd_kill_backward(Doc *d)
{
    if (!d->io_busy && doc_editable(d)) dev_edit_kill_line_backward(GTK_TEXT_BUFFER(d->buffer));
}

static void cmd_match_bracket(Doc *d)
{
    if (d->io_busy) return;
    GtkTextIter match;
    if (dev_edit_find_matching_bracket(GTK_TEXT_BUFFER(d->buffer), &match)) {
        gtk_text_buffer_place_cursor(GTK_TEXT_BUFFER(d->buffer), &match);
        gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(d->view),
            gtk_text_buffer_get_insert(GTK_TEXT_BUFFER(d->buffer)),
            0.25, FALSE, 0.0, 0.0);
    }
}

static void cmd_toggle_readonly(Doc *d)
{
    if (d->io_busy || d->view == NULL) return;
    d->read_only = !d->read_only;
    gtk_text_view_set_editable(GTK_TEXT_VIEW(d->view), !d->read_only);
    if (app.split_doc == d && app.split_view != NULL)
        gtk_text_view_set_editable(GTK_TEXT_VIEW(app.split_view), !d->read_only);
    refresh_ui();
}

static void cmd_count_words(Doc *d)
{
    if (d == NULL) return;
    GtkTextBuffer *b = GTK_TEXT_BUFFER(d->buffer);
    GtkTextIter s, e;
    gboolean selected = gtk_text_buffer_get_selection_bounds(b, &s, &e);
    if (!selected) gtk_text_buffer_get_bounds(b, &s, &e);
    g_autofree gchar *text = gtk_text_buffer_get_text(b, &s, &e, FALSE);
    gsize words = 0, chars = 0;
    dev_document_count(text, &words, &chars);
    g_autofree gchar *msg = g_strdup_printf("%s%" G_GSIZE_FORMAT
        " words, %" G_GSIZE_FORMAT " characters",
        selected ? "Selection: " : "", words, chars);
    GtkWidget *dlg = gtk_message_dialog_new(GTK_WINDOW(app.window),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        GTK_MESSAGE_INFO, GTK_BUTTONS_CLOSE, "%s", "Word Count");
    g_object_set(dlg, "secondary-text", msg, NULL);
    gtk_dialog_run(GTK_DIALOG(dlg));
    gtk_widget_destroy(dlg);
}

static void cmd_select_all(Doc *d)
{
    if (d == NULL || d->io_busy) return;
    GtkTextBuffer *b = GTK_TEXT_BUFFER(d->buffer);
    GtkTextIter s, e;
    gtk_text_buffer_get_bounds(b, &s, &e);
    gtk_text_buffer_select_range(b, &s, &e);
}

static void cmd_toggle_bookmark(Doc *d)
{
    if (d == NULL || d->io_busy) return;
    dev_bookmarks_toggle(d->bookmarks);
}

static void cmd_bookmark_next(Doc *d, gboolean forward)
{
    if (d == NULL || d->io_busy) return;
    if (dev_bookmarks_next(d->bookmarks, forward)) {
        gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(d->view),
            gtk_text_buffer_get_insert(GTK_TEXT_BUFFER(d->buffer)),
            0.25, FALSE, 0.0, 0.0);
    }
}

static void cmd_clear_bookmarks(Doc *d)
{
    if (d == NULL || d->io_busy) return;
    dev_bookmarks_clear(d->bookmarks);
}

static void on_bookmark_row_activated(GtkListBox *box, GtkListBoxRow *row,
                                      gpointer data)
{
    (void)box;
    GtkWidget *dlg = GTK_WIDGET(data);
    Doc *d = current_doc();
    if (row != NULL && d != NULL) {
        gint line = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "bookmark-line"));
        d->jump_line = line;
        apply_jump(d);
        update_position_label(d);
    }
    gtk_dialog_response(GTK_DIALOG(dlg), GTK_RESPONSE_CLOSE);
}

static void cmd_show_bookmarks(Doc *d)
{
    if (d == NULL) return;
    GArray *lines = g_array_new(FALSE, FALSE, sizeof(gint));
    dev_bookmarks_lines(d->bookmarks, lines);
    if (lines->len == 0) {
        g_array_free(lines, TRUE);
        show_error_dialog("No Bookmarks", "Toggle a bookmark with F2 first.");
        return;
    }
    GtkWidget *dlg = gtk_dialog_new_with_buttons("Bookmarks", GTK_WINDOW(app.window),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        "_Close", GTK_RESPONSE_CLOSE, NULL);
    GtkWidget *list = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_BROWSE);
    for (guint i = 0; i < lines->len; i++) {
        gint line = g_array_index(lines, gint, i);
        g_autofree gchar *label = g_strdup_printf("Line %d", line);
        GtkWidget *row = gtk_list_box_row_new();
        GtkWidget *l = gtk_label_new(label);
        gtk_label_set_xalign(GTK_LABEL(l), 0.0f);
        gtk_widget_set_margin_start(l, 12);
        gtk_widget_set_margin_end(l, 12);
        gtk_widget_set_margin_top(l, 6);
        gtk_widget_set_margin_bottom(l, 6);
        gtk_container_add(GTK_CONTAINER(row), l);
        g_object_set_data(G_OBJECT(row), "bookmark-line", GINT_TO_POINTER(line));
        gtk_container_add(GTK_CONTAINER(list), row);
    }
    g_array_free(lines, TRUE);
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_container_add(GTK_CONTAINER(scroll), list);
    gtk_widget_set_size_request(scroll, 240, 160);
    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dlg))),
                       scroll, TRUE, TRUE, 0);
    g_signal_connect(list, "row-activated", G_CALLBACK(on_bookmark_row_activated), dlg);
    gtk_widget_show_all(dlg);
    gtk_dialog_run(GTK_DIALOG(dlg));
    gtk_widget_destroy(dlg);
}

static void cmd_open_line(Doc *d, gboolean above)
{
    if (d->io_busy || !doc_editable(d)) return;
    GtkTextBuffer *b = GTK_TEXT_BUFFER(d->buffer);
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_mark(b, &it, gtk_text_buffer_get_insert(b));
    gtk_text_buffer_begin_user_action(b);
    if (above) {
        gint line = gtk_text_iter_get_line(&it);
        GtkTextIter s;
        gtk_text_buffer_get_iter_at_line(b, &s, line);
        gtk_text_buffer_insert(b, &s, "\n", -1);
        gtk_text_iter_backward_char(&s);
        gtk_text_buffer_place_cursor(b, &s);
    } else {
        if (!gtk_text_iter_ends_line(&it)) gtk_text_iter_forward_to_line_end(&it);
        gtk_text_buffer_insert(b, &it, "\n", -1);
        gtk_text_buffer_place_cursor(b, &it);
    }
    gtk_text_buffer_end_user_action(b);
    gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(d->view),
        gtk_text_buffer_get_insert(b), 0.25, FALSE, 0.0, 0.0);
}

static void cmd_move_line(Doc *d, gint dir)
{
    if (d->io_busy || !doc_editable(d)) return;
    dev_edit_move_lines(GTK_TEXT_BUFFER(d->buffer), dir);
    gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(d->view),
        gtk_text_buffer_get_insert(GTK_TEXT_BUFFER(d->buffer)),
        0.25, FALSE, 0.0, 0.0);
}

static void cmd_indent(Doc *d, gboolean unindent)
{
    if (d->io_busy || !doc_editable(d)) return;
    GtkTextBuffer *b = GTK_TEXT_BUFFER(d->buffer);
    gint l1, l2;
    line_span(d, &l1, &l2);
    gtk_text_buffer_begin_user_action(b);
    for (gint l = l1; l <= l2; l++) {
        GtkTextIter a;
        gtk_text_buffer_get_iter_at_line(b, &a, l);
        if (unindent) {
            gint removed = 0;
            while (removed < (gint)d->indent_width) {
                gunichar c = gtk_text_iter_get_char(&a);
                if (c != ' ' && c != '\t') break;
                GtkTextIter n = a;
                gtk_text_iter_forward_char(&n);
                gtk_text_buffer_delete(b, &a, &n);
                removed++;
                if (c == '\t') break;
            }
        } else {
            g_autofree gchar *pad = d->indent_spaces
                ? g_strnfill(d->indent_width, ' ') : g_strdup("\t");
            gtk_text_buffer_insert(b, &a, pad, -1);
        }
    }
    gtk_text_buffer_end_user_action(b);
}

static void cmd_toggle_comment(Doc *d)
{
    if (d->io_busy || !doc_editable(d)) return;
    GtkSourceLanguage *lang = gtk_source_buffer_get_language(d->buffer);
    const gchar *marker = lang ?
        gtk_source_language_get_metadata(lang, "line-comment-start") : NULL;
    if (marker == NULL || *marker == 0) {
        show_error_dialog("No comment marker",
            "This language defines no line comment. Save the file with a "
            "recognized extension so its type can be detected.");
        return;
    }
    GtkTextBuffer *b = GTK_TEXT_BUFFER(d->buffer);
    gint l1, l2;
    line_span(d, &l1, &l2);
    gsize mlen = strlen(marker);
    gboolean all = TRUE;
    for (gint l = l1; l <= l2 && all; l++) {
        GtkTextIter a, z;
        gtk_text_buffer_get_iter_at_line(b, &a, l);
        z = a;
        if (!gtk_text_iter_ends_line(&z)) gtk_text_iter_forward_to_line_end(&z);
        g_autofree gchar *t = gtk_text_buffer_get_text(b, &a, &z, FALSE);
        const char *p = t;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == 0) continue;
        if (strncmp(p, marker, mlen) != 0) all = FALSE;
    }
    gtk_text_buffer_begin_user_action(b);
    for (gint l = l1; l <= l2; l++) {
        GtkTextIter a, z;
        gtk_text_buffer_get_iter_at_line(b, &a, l);
        z = a;
        if (!gtk_text_iter_ends_line(&z)) gtk_text_iter_forward_to_line_end(&z);
        g_autofree gchar *t = gtk_text_buffer_get_text(b, &a, &z, FALSE);
        gint skip = 0;
        while (t[skip] == ' ' || t[skip] == '\t') skip++;
        if (t[skip] == 0) continue;
        GtkTextIter at;
        gtk_text_buffer_get_iter_at_line_offset(b, &at, l, skip);
        if (all) {
            if (strncmp(t + skip, marker, mlen) == 0) {
                gint n = (gint)mlen;
                if (t[skip + n] == ' ') n++;
                GtkTextIter en = at;
                gtk_text_iter_forward_chars(&en, n);
                gtk_text_buffer_delete(b, &at, &en);
            }
        } else {
            g_autofree gchar *ins = g_strdup_printf("%s ", marker);
            gtk_text_buffer_insert(b, &at, ins, -1);
        }
    }
    gtk_text_buffer_end_user_action(b);
}

static void cmd_goto_line(void)
{
    Doc *d = current_doc();
    if (d == NULL) return;
    GtkWidget *dlg = gtk_dialog_new_with_buttons("Go to Line", GTK_WINDOW(app.window),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        "_Cancel", GTK_RESPONSE_CANCEL, "_Go", GTK_RESPONSE_OK, NULL);
    GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
    GtkWidget *e = gtk_entry_new();
    gtk_entry_set_activates_default(GTK_ENTRY(e), TRUE);
    gtk_entry_set_placeholder_text(GTK_ENTRY(e), "Line number");
    atk_object_set_name(gtk_widget_get_accessible(e), "Line number");
    gtk_widget_set_margin_start(e, 12);
    gtk_widget_set_margin_end(e, 12);
    gtk_widget_set_margin_top(e, 12);
    gtk_widget_set_margin_bottom(e, 12);
    gtk_box_pack_start(GTK_BOX(box), e, FALSE, FALSE, 0);
    gtk_dialog_set_default_response(GTK_DIALOG(dlg), GTK_RESPONSE_OK);
    gtk_widget_show_all(box);
    if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_OK) {
        const gchar *txt = gtk_entry_get_text(GTK_ENTRY(e));
        errno = 0;
        char *end = NULL;
        guint64 v = g_ascii_strtoull(txt, &end, 10);
        if (errno != ERANGE && end != NULL && *end == 0 && v > 0) {
            d->jump_line = (gint)MIN(v, (guint64)G_MAXINT);
            apply_jump(d);
            update_position_label(d);
        }
    }
    gtk_widget_destroy(dlg);
    if (d->view != NULL) gtk_widget_grab_focus(d->view);
}

static void cmd_search_word_at_cursor(void)
{
    Doc *d = current_doc();
    if (d == NULL) return;
    search_show(FALSE);
    GtkTextIter it, s, e;
    gtk_text_buffer_get_iter_at_mark(GTK_TEXT_BUFFER(d->buffer), &it,
        gtk_text_buffer_get_insert(GTK_TEXT_BUFFER(d->buffer)));
    if (gtk_text_iter_inside_word(&it)) {
        s = it;
        e = it;
        gtk_text_iter_backward_word_start(&s);
        gtk_text_iter_forward_word_end(&e);
        g_autofree gchar *w = gtk_text_buffer_get_text(GTK_TEXT_BUFFER(d->buffer),
                                                       &s, &e, FALSE);
        gtk_entry_set_text(GTK_ENTRY(app.search_entry), w);
        search_apply_settings();
    }
}

static gboolean on_pos_clicked(GtkWidget *w, GdkEventButton *ev, gpointer data)
{
    (void)w; (void)data;
    if (ev == NULL || ev->button == 1) {
        cmd_goto_line();
        return TRUE;
    }
    return FALSE;
}

static gboolean on_pos_key_press(GtkWidget *widget, GdkEventKey *event,
                                  gpointer data)
{
    (void)widget;
    (void)data;
    if (event->keyval != GDK_KEY_Return && event->keyval != GDK_KEY_KP_Enter &&
        event->keyval != GDK_KEY_space) return FALSE;
    return on_pos_clicked(widget, NULL, NULL);
}

static gboolean on_ins_clicked(GtkWidget *w, GdkEventButton *ev, gpointer data)
{
    (void)w; (void)data;
    if (ev != NULL && ev->button != 1) return FALSE;
    Doc *d = current_doc();
    if (d != NULL && d->view != NULL && !d->io_busy &&
        gtk_text_view_get_editable(GTK_TEXT_VIEW(d->view))) {
        gtk_text_view_set_overwrite(GTK_TEXT_VIEW(d->view),
            !gtk_text_view_get_overwrite(GTK_TEXT_VIEW(d->view)));
        refresh_ui();
    }
    return TRUE;
}

static gboolean on_ins_key_press(GtkWidget *widget, GdkEventKey *event,
                                  gpointer data)
{
    (void)widget;
    (void)data;
    if (event->keyval != GDK_KEY_Return && event->keyval != GDK_KEY_KP_Enter &&
        event->keyval != GDK_KEY_space) return FALSE;
    return on_ins_clicked(widget, NULL, NULL);
}

/* Quick Open (Ctrl+P): fuzzy picker over recent files and the current
 * document's directory. Local regular files only; capped for safety. */
static GtkWidget *qopen_dialog = NULL;
static GtkWidget *qopen_list = NULL;
static GtkWidget *qopen_entry = NULL;
static gboolean qopen_flag = FALSE;
static GPtrArray *qopen_files = NULL;   /* owned gchar* paths */
static GPtrArray *workspace_files = NULL;
static GCancellable *index_cancel = NULL;
static gchar *qopen_chosen = NULL;

static void qopen_destroyed(GtkWidget *w, gpointer data)
{
    (void)w; (void)data;
    qopen_dialog = NULL;
    qopen_list = NULL;
    qopen_entry = NULL;
}

static void qopen_collect(void)
{
    if (qopen_files != NULL) g_ptr_array_unref(qopen_files);
    qopen_files = g_ptr_array_new_with_free_func(g_free);
    for (gint i = 0; i < recent_count && qopen_files->len < QOPEN_MAX; i++)
        g_ptr_array_add(qopen_files, g_strdup(recent_paths[i]));
    if (workspace_root != NULL) {
        g_autoptr(GHashTable) seen = g_hash_table_new(g_str_hash, g_str_equal);
        for (guint i = 0; i < qopen_files->len; i++)
            g_hash_table_add(seen, g_ptr_array_index(qopen_files, i));
        if (workspace_files != NULL) {
            for (guint i = 0; i < workspace_files->len; i++) {
                const gchar *path = g_ptr_array_index(workspace_files, i);
                if (!g_hash_table_contains(seen, path)) {
                    gchar *copy = g_strdup(path);
                    g_ptr_array_add(qopen_files, copy);
                    g_hash_table_add(seen, copy);
                }
            }
        }
        return;
    }
    Doc *d = current_doc();
    g_autofree gchar *dir = (d != NULL && d->path != NULL)
        ? g_path_get_dirname(d->path) : g_get_current_dir();
    GDir *gd = g_dir_open(dir, 0, NULL);
    if (gd != NULL) {
        const gchar *name;
        while ((name = g_dir_read_name(gd)) != NULL && qopen_files->len < QOPEN_MAX) {
            if (name[0] == '.') continue;
            g_autofree gchar *full = g_build_filename(dir, name, NULL);
            if (!g_file_test(full, G_FILE_TEST_IS_REGULAR)) continue;
            gboolean dup = FALSE;
            for (gint i = 0; i < recent_count && i < (gint)qopen_files->len; i++) {
                if (g_strcmp0((const char *)g_ptr_array_index(qopen_files, i), full) == 0) {
                    dup = TRUE;
                    break;
                }
            }
            if (!dup) g_ptr_array_add(qopen_files, g_steal_pointer(&full));
        }
        g_dir_close(gd);
    }
}

static void qopen_execute(GtkWidget *dlg, const char *path)
{
    g_free(qopen_chosen);
    qopen_chosen = g_strdup(path);
    gtk_dialog_response(GTK_DIALOG(dlg), GTK_RESPONSE_ACCEPT);
}

static void qopen_row_activated(GtkListBox *box, GtkListBoxRow *row, gpointer data)
{
    (void)box;
    if (row == NULL) return;
    qopen_execute(GTK_WIDGET(data), g_object_get_data(G_OBJECT(row), "qopen-path"));
}

static void qopen_move_selection(gint dir)
{
    GList *children = gtk_container_get_children(GTK_CONTAINER(qopen_list));
    gint total = (gint)g_list_length(children);
    g_list_free(children);
    GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(qopen_list));
    gint idx = row ? gtk_list_box_row_get_index(row) : (dir > 0 ? -1 : 0);
    gint i = idx + dir;
    while (i >= 0 && i < total) {
        GtkListBoxRow *r = gtk_list_box_get_row_at_index(GTK_LIST_BOX(qopen_list), i);
        if (r != NULL && gtk_widget_get_visible(GTK_WIDGET(r))) {
            gtk_list_box_select_row(GTK_LIST_BOX(qopen_list), r);
            return;
        }
        i += dir;
    }
}

static gboolean qopen_key_cb(GtkWidget *w, GdkEventKey *ev, gpointer data)
{
    GtkWidget *dlg = GTK_WIDGET(data);
    (void)w;
    switch (ev->keyval) {
    case GDK_KEY_Escape:
        gtk_dialog_response(GTK_DIALOG(dlg), GTK_RESPONSE_CANCEL);
        return TRUE;
    case GDK_KEY_Return:
    case GDK_KEY_KP_Enter: {
        GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(qopen_list));
        if (row == NULL) row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(qopen_list), 0);
        if (row != NULL)
            qopen_execute(dlg, g_object_get_data(G_OBJECT(row), "qopen-path"));
        return TRUE;
    }
    case GDK_KEY_Down:
        qopen_move_selection(+1);
        return TRUE;
    case GDK_KEY_Up:
        qopen_move_selection(-1);
        return TRUE;
    default:
        return FALSE;
    }
}

typedef struct { gint score; const gchar *path; } QOpenMatch;

static gint qopen_match_cmp(gconstpointer a, gconstpointer b)
{
    const QOpenMatch *ma = a, *mb = b;
    return (ma->score < mb->score) - (ma->score > mb->score); /* descending */
}

static void qopen_filter_cb(GtkEditable *e, gpointer data)
{
    (void)data;
    const gchar *query = gtk_entry_get_text(GTK_ENTRY(e));
    GList *children = gtk_container_get_children(GTK_CONTAINER(qopen_list));
    for (GList *l = children; l != NULL; l = l->next)
        gtk_widget_destroy(GTK_WIDGET(l->data));
    g_list_free(children);

    GArray *matches = g_array_new(FALSE, FALSE, sizeof(QOpenMatch));
    for (guint i = 0; qopen_files != NULL && i < qopen_files->len; i++) {
        const gchar *path = g_ptr_array_index(qopen_files, i);
        g_autofree gchar *raw_base = g_path_get_basename(path);
        g_autofree gchar *base = g_filename_display_name(raw_base);
        g_autofree gchar *raw_dir = g_path_get_dirname(path);
        g_autofree gchar *dir = g_filename_display_name(raw_dir);
        gint score = dev_fuzzy_score(base, query);
        gint dir_score = dev_fuzzy_score(dir, query);
        if (dir_score > score) score = dir_score;
        if (score < 0) continue;
        QOpenMatch m = { score, path };
        g_array_append_val(matches, m);
    }
    g_array_sort(matches, qopen_match_cmp);

    guint shown = 0;
    for (guint i = 0; i < matches->len && shown < 150; i++) {
        const gchar *path = g_array_index(matches, QOpenMatch, i).path;
        g_autofree gchar *raw_base = g_path_get_basename(path);
        g_autofree gchar *base = g_filename_display_name(raw_base);
        g_autofree gchar *raw_dir = g_path_get_dirname(path);
        g_autofree gchar *dir = g_filename_display_name(raw_dir);
        GtkWidget *row = gtk_list_box_row_new();
        GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_widget_set_margin_start(box, 10);
        gtk_widget_set_margin_end(box, 10);
        gtk_widget_set_margin_top(box, 5);
        gtk_widget_set_margin_bottom(box, 5);
        GtkWidget *name = gtk_label_new(base);
        gtk_label_set_xalign(GTK_LABEL(name), 0.0);
        gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_MIDDLE);
        GtkWidget *location = gtk_label_new(dir);
        gtk_label_set_ellipsize(GTK_LABEL(location), PANGO_ELLIPSIZE_MIDDLE);
        gtk_label_set_max_width_chars(GTK_LABEL(location), 30);
        gtk_style_context_add_class(gtk_widget_get_style_context(location), "dim-label");
        gtk_box_pack_start(GTK_BOX(box), name, TRUE, TRUE, 0);
        gtk_box_pack_end(GTK_BOX(box), location, FALSE, FALSE, 0);
        gtk_container_add(GTK_CONTAINER(row), box);
        g_object_set_data_full(G_OBJECT(row), "qopen-path", g_strdup(path), g_free);
        gtk_container_add(GTK_CONTAINER(qopen_list), row);
        gtk_widget_show_all(row);
        if (shown++ == 0) gtk_list_box_select_row(GTK_LIST_BOX(qopen_list), GTK_LIST_BOX_ROW(row));
    }
    g_array_unref(matches);
}

static void cmd_qopen(void)
{
    if (qopen_flag) return;
    qopen_flag = TRUE;

    if (qopen_dialog == NULL) {
        qopen_dialog = gtk_dialog_new();
        gtk_window_set_transient_for(GTK_WINDOW(qopen_dialog), GTK_WINDOW(app.window));
        gtk_window_set_modal(GTK_WINDOW(qopen_dialog), TRUE);
        gtk_window_set_destroy_with_parent(GTK_WINDOW(qopen_dialog), TRUE);
        gtk_window_set_title(GTK_WINDOW(qopen_dialog), "Go to File");
        gtk_window_set_default_size(GTK_WINDOW(qopen_dialog), 460, 420);
        gtk_style_context_add_class(gtk_widget_get_style_context(qopen_dialog),
                                    "devedit-palette");
        g_signal_connect(qopen_dialog, "destroy", G_CALLBACK(qopen_destroyed), NULL);

        GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(qopen_dialog));
        gtk_container_set_border_width(GTK_CONTAINER(content), 0);
        gtk_box_set_spacing(GTK_BOX(content), 0);

        qopen_entry = gtk_entry_new();
        gtk_entry_set_placeholder_text(GTK_ENTRY(qopen_entry), "Search files by name...");
        atk_object_set_name(gtk_widget_get_accessible(qopen_entry), "Search files by name");
        gtk_widget_set_margin_start(qopen_entry, 8);
        gtk_widget_set_margin_end(qopen_entry, 8);
        gtk_widget_set_margin_top(qopen_entry, 8);
        gtk_box_pack_start(GTK_BOX(content), qopen_entry, FALSE, FALSE, 0);

        GtkWidget *scroller = gtk_scrolled_window_new(NULL, NULL);
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller),
                                       GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
        qopen_list = gtk_list_box_new();
        gtk_list_box_set_selection_mode(GTK_LIST_BOX(qopen_list), GTK_SELECTION_BROWSE);
        gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(qopen_list), TRUE);
        g_signal_connect(qopen_list, "row-activated",
                         G_CALLBACK(qopen_row_activated), qopen_dialog);
        gtk_container_add(GTK_CONTAINER(scroller), qopen_list);
        gtk_box_pack_start(GTK_BOX(content), scroller, TRUE, TRUE, 0);

        g_signal_connect(qopen_entry, "changed", G_CALLBACK(qopen_filter_cb), NULL);
        g_signal_connect(qopen_entry, "key-press-event", G_CALLBACK(qopen_key_cb),
                         qopen_dialog);
        gtk_widget_show_all(content);
    }

    qopen_collect();

    gtk_entry_set_text(GTK_ENTRY(qopen_entry), "");
    qopen_filter_cb(GTK_EDITABLE(qopen_entry), NULL);
    gtk_window_set_focus(GTK_WINDOW(qopen_dialog), qopen_entry);
    gint resp = gtk_dialog_run(GTK_DIALOG(qopen_dialog));
    gtk_widget_hide(qopen_dialog);
    qopen_flag = FALSE;
    if (resp == GTK_RESPONSE_ACCEPT && qopen_chosen != NULL) {
        g_autofree gchar *path = qopen_chosen;
        qopen_chosen = NULL;
        open_file_flow(path, 0);
    }
}

/* ----------------------------- find / replace ---------------------- */

static void on_occurrences_changed(GObject *o, GParamSpec *p, gpointer data)
{
    (void)o; (void)p;
    Doc *d = data;
    if (!d->detached && current_doc() == d) search_update_count();
}

static void search_update_count(void)
{
    if (app.count_label == NULL) return;
    Doc *d = current_doc();
    if (d == NULL) { gtk_label_set_text(GTK_LABEL(app.count_label), ""); return; }
    g_autoptr(GError) rerr = gtk_source_search_context_get_regex_error(d->search);
    if (rerr != NULL) {
        gtk_label_set_text(GTK_LABEL(app.search_msg), rerr->message);
        gtk_label_set_text(GTK_LABEL(app.count_label), "bad regex");
        return;
    }
    gint n = gtk_source_search_context_get_occurrences_count(d->search);
    if (n < 0) { gtk_label_set_text(GTK_LABEL(app.count_label), "counting\u2026"); return; }
    GtkTextIter s, e;
    gint pos = 0;
    if (gtk_text_buffer_get_selection_bounds(GTK_TEXT_BUFFER(d->buffer), &s, &e))
        pos = gtk_source_search_context_get_occurrence_position(d->search, &s, &e);
    g_autofree gchar *t = pos > 0
        ? g_strdup_printf("%d of %d", pos, n)
        : g_strdup_printf("%d matches", n);
    gtk_label_set_text(GTK_LABEL(app.count_label), t);
}

#define SEARCH_HL_TAG "devedit-search-highlight"
#define SEARCH_HL_MAX 2000u

static guint search_hl_timeout = 0;
static gboolean search_hl_in_delayed = FALSE;

static void clear_search_highlight(Doc *d)
{
    if (d == NULL || d->buffer == NULL) return;
    GtkTextBuffer *b = GTK_TEXT_BUFFER(d->buffer);
    if (gtk_text_tag_table_lookup(gtk_text_buffer_get_tag_table(b),
                                  SEARCH_HL_TAG) == NULL) return;
    GtkTextIter s, e;
    gtk_text_buffer_get_bounds(b, &s, &e);
    gtk_text_buffer_remove_tag_by_name(b, SEARCH_HL_TAG, &s, &e);
}

static void highlight_search_matches(Doc *d)
{
    clear_search_highlight(d);
    if (d == NULL || d->detached || d->buffer == NULL) return;
    const gchar *needle = gtk_entry_get_text(GTK_ENTRY(app.search_entry));
    if (needle == NULL || needle[0] == 0) return;
    g_autoptr(GError) rerr = gtk_source_search_context_get_regex_error(d->search);
    if (rerr != NULL) return;
    GtkTextBuffer *b = GTK_TEXT_BUFFER(d->buffer);
    if (gtk_text_tag_table_lookup(gtk_text_buffer_get_tag_table(b),
                                  SEARCH_HL_TAG) == NULL) {
        GdkRGBA rgba;
        gdk_rgba_parse(&rgba, "rgba(255, 213, 79, 0.35)");
        gtk_text_buffer_create_tag(b, SEARCH_HL_TAG, "background-rgba", &rgba, NULL);
    }
    GtkTextIter pos, end;
    gtk_text_buffer_get_bounds(b, &pos, &end);
    guint count = 0;
    while (count < SEARCH_HL_MAX) {
        GtkTextIter ms, me;
        gboolean wrapped = FALSE;
        if (!gtk_source_search_context_forward(d->search, &pos, &ms, &me, &wrapped))
            break;
        /* Search settings may wrap; stop before revisiting the first match. */
        if (wrapped) break;
        if (gtk_text_iter_equal(&ms, &me)) {
            if (!gtk_text_iter_forward_char(&me)) break;
            pos = me;
            continue;
        }
        gtk_text_buffer_apply_tag_by_name(b, SEARCH_HL_TAG, &ms, &me);
        count++;
        pos = me;
    }
}

static void clear_all_search_highlights(void)
{
    if (search_hl_timeout != 0) {
        g_source_remove(search_hl_timeout);
        search_hl_timeout = 0;
    }
    gint pages = gtk_notebook_get_n_pages(GTK_NOTEBOOK(app.notebook));
    for (gint i = 0; i < pages; i++) {
        GtkWidget *page = gtk_notebook_get_nth_page(GTK_NOTEBOOK(app.notebook), i);
        Doc *doc = g_object_get_data(G_OBJECT(page), "devedit-doc");
        if (doc != NULL) clear_search_highlight(doc);
    }
}

static gboolean search_hl_delayed(gpointer data)
{
    (void)data;
    search_hl_timeout = 0;
    if (app.search_bar != NULL && gtk_widget_get_visible(app.search_bar)) {
        Doc *d = current_doc();
        if (d != NULL) {
            search_hl_in_delayed = TRUE;
            search_apply_settings();
            search_hl_in_delayed = FALSE;
            clear_all_search_highlights();
            highlight_search_matches(d);
        }
    }
    return G_SOURCE_REMOVE;
}

static void schedule_search_highlight(void)
{
    if (search_hl_timeout != 0) g_source_remove(search_hl_timeout);
    search_hl_timeout = g_timeout_add(250, search_hl_delayed, NULL);
}

static void search_apply_settings(void)
{
    Doc *d = current_doc();
    if (d == NULL) return;
    gtk_label_set_text(GTK_LABEL(app.search_msg), "");
    gtk_source_search_settings_set_case_sensitive(d->sset,
        gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(app.s_case)));
    gtk_source_search_settings_set_at_word_boundaries(d->sset,
        gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(app.s_word)));
    gtk_source_search_settings_set_regex_enabled(d->sset,
        gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(app.s_regex)));
    gtk_source_search_settings_set_wrap_around(d->sset,
        gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(app.s_wrap)));
    const gchar *needle = gtk_entry_get_text(GTK_ENTRY(app.search_entry));
    gtk_source_search_settings_set_search_text(d->sset,
        (needle != NULL && needle[0] != 0) ? needle : NULL);
    search_update_count();
    if (!search_hl_in_delayed) schedule_search_highlight();
}

static void search_show(gboolean with_replace)
{
    Doc *d = current_doc();
    if (d == NULL) return;
    gtk_widget_show(app.search_bar);
    if (with_replace) gtk_widget_show(app.replace_row);
    else gtk_widget_hide(app.replace_row);
    gtk_widget_grab_focus(app.search_entry);
    GtkTextIter s, e;
    if (gtk_text_buffer_get_selection_bounds(GTK_TEXT_BUFFER(d->buffer), &s, &e)) {
        g_autofree gchar *sel = gtk_text_buffer_get_text(GTK_TEXT_BUFFER(d->buffer),
                                                         &s, &e, FALSE);
        if (sel != NULL && sel[0] != 0 && strchr(sel, '\n') == NULL)
            gtk_entry_set_text(GTK_ENTRY(app.search_entry), sel);
    }
    search_apply_settings();
}

static void search_hide(void)
{
    if (app.search_bar != NULL) gtk_widget_hide(app.search_bar);
    clear_all_search_highlights();
    Doc *d = current_doc();
    gint pages = gtk_notebook_get_n_pages(GTK_NOTEBOOK(app.notebook));
    for (gint i = 0; i < pages; i++) {
        GtkWidget *page = gtk_notebook_get_nth_page(GTK_NOTEBOOK(app.notebook), i);
        Doc *doc = g_object_get_data(G_OBJECT(page), "devedit-doc");
        if (doc != NULL && !doc->detached)
            gtk_source_search_settings_set_search_text(doc->sset, NULL);
    }
    if (d != NULL && !d->detached && d->view != NULL) gtk_widget_grab_focus(d->view);
}

static void search_go(gboolean backward)
{
    Doc *d = current_doc();
    if (d == NULL) return;
    search_apply_settings();
    GtkTextIter s, e;
    GtkTextBuffer *buffer = GTK_TEXT_BUFFER(d->buffer);
    if (!gtk_text_buffer_get_selection_bounds(buffer, &s, &e)) {
        gtk_text_buffer_get_iter_at_mark(buffer, &e,
            gtk_text_buffer_get_insert(buffer));
        s = e;
    }
    GtkTextIter mstart, mend;
    gboolean wrapped = FALSE;
    gboolean found;
    if (backward)
        found = gtk_source_search_context_backward(d->search, &s, &mstart, &mend, &wrapped);
    else
        found = gtk_source_search_context_forward(d->search, &e, &mstart, &mend, &wrapped);
    if (found) {
        gtk_text_buffer_select_range(GTK_TEXT_BUFFER(d->buffer), &mstart, &mend);
        gtk_text_view_scroll_to_iter(GTK_TEXT_VIEW(d->view), &mstart, 0.25, FALSE, 0, 0);
        gtk_label_set_text(GTK_LABEL(app.search_msg), "");
    } else {
        gtk_label_set_text(GTK_LABEL(app.search_msg),
            wrapped ? "Wrapped around, no matches" : "No matches");
    }
    search_update_count();
}

static void search_replace_one(void)
{
    Doc *d = current_doc();
    if (d == NULL || d->io_busy || !doc_editable(d)) return;
    search_apply_settings();
    const gchar *repl = gtk_entry_get_text(GTK_ENTRY(app.replace_entry));
    GtkTextIter s, e;
    if (!gtk_text_buffer_get_selection_bounds(GTK_TEXT_BUFFER(d->buffer), &s, &e))
        return;
    g_autoptr(GError) err = NULL;
    gboolean ok = gtk_source_search_context_replace(d->search, &s, &e, repl, -1, &err);
    if (!ok) {
        if (err != NULL) gtk_label_set_text(GTK_LABEL(app.search_msg), err->message);
        return;
    }
    search_go(FALSE);
}

static void search_replace_all(void)
{
    Doc *d = current_doc();
    if (d == NULL || d->io_busy || !doc_editable(d)) return;
    search_apply_settings();
    const gchar *repl = gtk_entry_get_text(GTK_ENTRY(app.replace_entry));
    g_autoptr(GError) err = NULL;
    guint count = gtk_source_search_context_replace_all(d->search, repl, -1, &err);
    if (err != NULL) {
        gtk_label_set_text(GTK_LABEL(app.search_msg), err->message);
    } else {
        g_autofree gchar *m = g_strdup_printf("Replaced %u", count);
        gtk_label_set_text(GTK_LABEL(app.search_msg), m);
    }
    search_update_count();
}

static void on_search_changed(GtkEditable *e, gpointer data)
{ (void)e; (void)data; search_apply_settings(); }
static void on_search_entry_activate(GtkEntry *e, gpointer data)
{ (void)e; (void)data; search_go(FALSE); }
static void on_search_next(GtkWidget *w, gpointer data)
{ (void)w; (void)data; search_go(FALSE); }
static void on_search_prev(GtkWidget *w, gpointer data)
{ (void)w; (void)data; search_go(TRUE); }
static void on_search_close(GtkWidget *w, gpointer data)
{ (void)w; (void)data; search_hide(); }
static void on_replace_one(GtkWidget *w, gpointer data)
{ (void)w; (void)data; search_replace_one(); }
static void on_replace_all_clicked(GtkWidget *w, gpointer data)
{ (void)w; (void)data; search_replace_all(); }
static void on_search_toggle(GtkToggleButton *b, gpointer data)
{ (void)b; (void)data; search_apply_settings(); }

/* --------------------------- shortcuts overlay --------------------- */

static void show_shortcuts(void)
{
    static const char *const rows[][2] = {
        { "Ctrl+N", "New file" },
        { "Ctrl+O", "Open file" },
        { "Ctrl+P", "Quick open file" },
        { "Ctrl+B", "Toggle sidebar" },
        { "Ctrl+Shift+drag", "Rectangular selection (Ctrl+C/V block-wise)" },
        { "Ctrl+click", "Add/remove cursor (multi-cursor)" },
        { "Ctrl+Shift+E", "Focus Explorer" },
        { "Ctrl+Shift+F", "Search workspace" },
        { "Ctrl+\\", "Toggle split view" },
        { "Ctrl+S", "Save" },
        { "Ctrl+Shift+S", "Save as" },
        { "Ctrl+Alt+S", "Save all" },
        { "Ctrl+Shift+T", "Reopen closed tab" },
        { "Ctrl+W", "Close tab" },
        { "Ctrl+Q", "Quit" },
        { "Ctrl+Z / Ctrl+Y", "Undo / Redo" },
        { "Ctrl+A", "Select all" },
        { "Ctrl+F", "Find" },
        { "Ctrl+H", "Find and replace" },
        { "F3 / Shift+F3", "Find next / previous" },
        { "Ctrl+F2", "Highlight word at cursor" },
        { "Ctrl+G", "Go to line" },
        { "Ctrl+D", "Duplicate line" },
        { "Ctrl+Shift+K", "Delete line" },
        { "Ctrl+K", "Kill line to end" },
        { "Ctrl+J", "Join lines" },
        { "Ctrl+Space", "Word completion" },
        { "Ctrl+Delete / Ctrl+Backspace", "Delete word forward / backward" },
        { "Ctrl+Left / Ctrl+Right", "Move by word" },
        { "Ctrl+Enter / Ctrl+Shift+Enter", "Insert line below / above" },
        { "Alt+Up / Alt+Down", "Move line" },
        { "Ctrl+/", "Toggle comment" },
        { "Ctrl+Shift+M", "Toggle minimap" },
        { "Ctrl+Shift+P", "Command palette" },
        { "Ctrl+Alt+T", "Cycle theme" },
        { "Ctrl+Tab / Ctrl+Shift+Tab", "Next / previous tab" },
        { "Ctrl+PageUp / Ctrl+PageDown", "Previous / next tab" },
        { "Ctrl++ / Ctrl+- / Ctrl+0", "Zoom in / out / reset" },
        { "Ctrl+Scroll", "Zoom in / out" },
        { "F2", "Toggle bookmark" },
        { "F5", "Reload from disk" },
        { "F11", "Toggle fullscreen" },
        { "F1", "This help" },
    };
    GtkWidget *dlg = gtk_dialog_new_with_buttons("Keyboard Shortcuts",
        GTK_WINDOW(app.window),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        "_Close", GTK_RESPONSE_CLOSE, NULL);
    gtk_window_set_default_size(GTK_WINDOW(dlg), 440, 560);
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 6);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 18);
    gtk_widget_set_margin_start(grid, 16);
    gtk_widget_set_margin_end(grid, 16);
    gtk_widget_set_margin_top(grid, 16);
    gtk_widget_set_margin_bottom(grid, 16);
    for (gsize i = 0; i < G_N_ELEMENTS(rows); i++) {
        GtkWidget *k = gtk_label_new(rows[i][0]);
        gtk_style_context_add_class(gtk_widget_get_style_context(k), "accel");
        gtk_label_set_xalign(GTK_LABEL(k), 0.0);
        GtkWidget *v = gtk_label_new(rows[i][1]);
        gtk_label_set_xalign(GTK_LABEL(v), 0.0);
        gtk_grid_attach(GTK_GRID(grid), k, 0, (gint)i, 1, 1);
        gtk_grid_attach(GTK_GRID(grid), v, 1, (gint)i, 1, 1);
    }
    GtkWidget *scroller = gtk_scrolled_window_new(NULL, NULL);
    gtk_container_add(GTK_CONTAINER(scroller), grid);
    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dlg))),
                       scroller, TRUE, TRUE, 0);
    gtk_widget_show_all(dlg);
    gtk_dialog_run(GTK_DIALOG(dlg));
    gtk_widget_destroy(dlg);
}

/* --------------------------- command palette ----------------------- */

typedef struct {
    const char *label, *category, *accel;
    void (*invoke)(void);
} PaletteCmd;

static void p_new(void)        { on_new(NULL, NULL); }
static void p_open(void)       { on_open(NULL, NULL); }
static void p_save(void)       { on_save(NULL, NULL); }
static void p_save_as(void)    { on_save_as(NULL, NULL); }
static void p_save_all(void)   { on_save_all(NULL, NULL); }
static void p_close(void)      { on_close(NULL, NULL); }
static void p_quit(void)       { on_quit(NULL, NULL); }
static void p_undo(void)       { on_undo(NULL, NULL); }
static void p_redo(void)       { on_redo(NULL, NULL); }
static void p_cut(void)        { on_clipboard(NULL, (gpointer)"cut-clipboard"); }
static void p_copy(void)       { on_clipboard(NULL, (gpointer)"copy-clipboard"); }
static void p_paste(void)      { on_clipboard(NULL, (gpointer)"paste-clipboard"); }
static void p_prefs(void)      { on_preferences(NULL, NULL); }
static void p_about(void)      { on_about(NULL, NULL); }
static void p_reload(void)     { cmd_reload(); }
static void p_reopen(void)     { cmd_reopen_closed(); }
static void p_goto(void)       { cmd_goto_line(); }
static void p_qopen(void)      { cmd_qopen(); }
static void p_dup(void)        { Doc *d = current_doc(); if (d) cmd_duplicate_line(d); }
static void p_del_line(void)   { Doc *d = current_doc(); if (d) cmd_delete_line(d); }
static void p_kill_line(void)  { Doc *d = current_doc(); if (d) cmd_kill_line(d); }
static void p_join_lines(void) { Doc *d = current_doc(); if (d) cmd_join_lines(d); }
static void p_trim_trailing(void){ Doc *d = current_doc(); if (d) cmd_trim_trailing(d); }
static void p_complete(void)   { Doc *d = current_doc(); if (d) cmd_complete(d); }
static void p_del_word_fwd(void)  { Doc *d = current_doc(); if (d) cmd_delete_word_forward(d); }
static void p_del_word_back(void) { Doc *d = current_doc(); if (d) cmd_delete_word_backward(d); }
static void p_word_left(void)  { Doc *d = current_doc(); if (d) cmd_move_word(d, -1); }
static void p_word_right(void) { Doc *d = current_doc(); if (d) cmd_move_word(d, +1); }
static void p_copy_path(void)  { cmd_copy_path(current_doc()); }
static void p_close_right(void) { close_tabs_in_direction(current_doc(), +1); }
static void p_close_left(void)  { close_tabs_in_direction(current_doc(), -1); }
static void p_pin_tab(void)     { toggle_pin(current_doc()); }
static void p_fullscreen(void) { on_fullscreen(NULL, NULL); }
static void p_upper(void)   { Doc *d = current_doc(); if (d) cmd_change_case(d, DEV_EDIT_CASE_UPPER); }
static void p_lower(void)   { Doc *d = current_doc(); if (d) cmd_change_case(d, DEV_EDIT_CASE_LOWER); }
static void p_title(void)   { Doc *d = current_doc(); if (d) cmd_change_case(d, DEV_EDIT_CASE_TITLE); }
static void p_sort(void)    { Doc *d = current_doc(); if (d) cmd_sort_lines(d); }
static void p_kill_back(void){ Doc *d = current_doc(); if (d) cmd_kill_backward(d); }
static void p_match(void)   { Doc *d = current_doc(); if (d) cmd_match_bracket(d); }
static void p_readonly(void){ Doc *d = current_doc(); if (d) cmd_toggle_readonly(d); }
static void p_count_words(void){ Doc *d = current_doc(); if (d) cmd_count_words(d); }
static void p_select_all(void) { Doc *d = current_doc(); if (d) cmd_select_all(d); }
static void p_toggle_bookmark(void) { Doc *d = current_doc(); if (d) cmd_toggle_bookmark(d); }
static void p_bookmark_next(void)   { Doc *d = current_doc(); if (d) cmd_bookmark_next(d, TRUE); }
static void p_bookmark_prev(void)   { Doc *d = current_doc(); if (d) cmd_bookmark_next(d, FALSE); }
static void p_show_bookmarks(void)  { Doc *d = current_doc(); if (d) cmd_show_bookmarks(d); }
static void p_clear_bookmarks(void) { Doc *d = current_doc(); if (d) cmd_clear_bookmarks(d); }
static void p_open_above(void) { Doc *d = current_doc(); if (d) cmd_open_line(d, TRUE); }
static void p_open_below(void) { Doc *d = current_doc(); if (d) cmd_open_line(d, FALSE); }
static void p_up(void)         { Doc *d = current_doc(); if (d) cmd_move_line(d, -1); }
static void p_dn(void)         { Doc *d = current_doc(); if (d) cmd_move_line(d, +1); }
static void p_indent(void)     { Doc *d = current_doc(); if (d) cmd_indent(d, FALSE); }
static void p_unindent(void)   { Doc *d = current_doc(); if (d) cmd_indent(d, TRUE); }
static void p_comment(void)    { Doc *d = current_doc(); if (d) cmd_toggle_comment(d); }
static void p_hl_word(void)    { cmd_search_word_at_cursor(); }
static void p_find(void)       { search_show(FALSE); }
static void p_replace(void)    { search_show(TRUE); }
static void p_zoom_in(void)    { zoom_by(1); }
static void p_zoom_out(void)   { zoom_by(-1); }
static void p_zoom_rst(void)   { prefs.font_delta = 0; rebuild_font_css(); prefs_save(); }
static void p_shortcuts(void)  { show_shortcuts(); }
static void p_theme_cycle(void){ cmd_cycle_theme(); }
static void p_open_folder(void) { on_open_folder(NULL, NULL); }
static void p_refresh_workspace(void) { on_refresh_workspace(NULL, NULL); }
static void p_toggle_sidebar(void) { on_sidebar_toggle(NULL, NULL); }
static void p_explorer(void) { show_sidebar_page(FALSE); }
static void p_workspace_search(void) { show_sidebar_page(TRUE); }
static void p_split(void) { on_split(NULL, NULL); }

static const PaletteCmd palette_cmds[] = {
    { "New File",            "File",   "Ctrl+N",       p_new },
    { "Open File\u2026",     "File",   "Ctrl+O",       p_open },
    { "Open Folder\u2026",   "File",   "",             p_open_folder },
    { "Refresh Workspace",   "File",   "",             p_refresh_workspace },
    { "Go to File\u2026",    "File",   "Ctrl+P",       p_qopen },
    { "Save",                "File",   "Ctrl+S",       p_save },
    { "Save As\u2026",       "File",   "Ctrl+Shift+S", p_save_as },
    { "Save All",            "File",   "Ctrl+Alt+S",   p_save_all },
    { "Close Tab",           "File",   "Ctrl+W",       p_close },
    { "Reload from Disk",    "File",   "F5",           p_reload },
    { "Reopen Closed Tab",   "File",   "Ctrl+Shift+T", p_reopen },
    { "Copy Full Path",      "File",   "",             p_copy_path },
    { "Close Tabs to the Right", "File", "",           p_close_right },
    { "Close Tabs to the Left",  "File", "",           p_close_left },
    { "Pin / Unpin Tab",     "File",   "",             p_pin_tab },
    { "Quit",                "File",   "Ctrl+Q",       p_quit },
    { "Undo",                "Edit",   "Ctrl+Z",       p_undo },
    { "Redo",                "Edit",   "Ctrl+Y",       p_redo },
    { "Cut",                 "Edit",   "Ctrl+X",       p_cut },
    { "Copy",                "Edit",   "Ctrl+C",       p_copy },
    { "Paste",               "Edit",   "Ctrl+V",       p_paste },
    { "Duplicate Line",      "Edit",   "Ctrl+D",       p_dup },
    { "Delete Line",         "Edit",   "Ctrl+Shift+K", p_del_line },
    { "Kill Line to End",    "Edit",   "Ctrl+K", p_kill_line },
    { "Join Lines",          "Edit",   "Ctrl+J", p_join_lines },
    { "Trim Trailing Whitespace", "Edit", "", p_trim_trailing },
    { "Word Completion",     "Edit",   "Ctrl+Space",   p_complete },
    { "Delete Word Forward", "Edit",   "Ctrl+Delete",  p_del_word_fwd },
    { "Delete Word Backward","Edit",   "Ctrl+Backspace", p_del_word_back },
    { "Move Word Left",      "Edit",   "Ctrl+Left",    p_word_left },
    { "Move Word Right",     "Edit",   "Ctrl+Right",   p_word_right },
    { "Convert to UPPERCASE", "Edit", "", p_upper },
    { "Convert to lowercase", "Edit", "", p_lower },
    { "Convert to Title Case", "Edit", "", p_title },
    { "Sort Lines", "Edit", "", p_sort },
    { "Kill Line to Start", "Edit", "", p_kill_back },
    { "Go to Matching Bracket", "Edit", "", p_match },
    { "Count Words", "Edit", "", p_count_words },
    { "Select All", "Edit", "Ctrl+A", p_select_all },
    { "Toggle Bookmark", "Edit", "F2", p_toggle_bookmark },
    { "Next Bookmark", "Edit", "", p_bookmark_next },
    { "Previous Bookmark", "Edit", "", p_bookmark_prev },
    { "Show Bookmarks", "Edit", "", p_show_bookmarks },
    { "Clear Bookmarks", "Edit", "", p_clear_bookmarks },
    { "Insert Line Above",   "Edit",   "Ctrl+Shift+Enter", p_open_above },
    { "Insert Line Below",   "Edit",   "Ctrl+Enter",   p_open_below },
    { "Move Line Up",        "Edit",   "Alt+Up",       p_up },
    { "Move Line Down",      "Edit",   "Alt+Down",     p_dn },
    { "Indent",              "Edit",   "Ctrl+]",       p_indent },
    { "Unindent",            "Edit",   "Ctrl+[",       p_unindent },
    { "Toggle Comment",      "Edit",   "Ctrl+/",       p_comment },
    { "Go to Line\u2026",    "Edit",   "Ctrl+G",       p_goto },
    { "Find",                "Search", "Ctrl+F",       p_find },
    { "Find & Replace",      "Search", "Ctrl+H",       p_replace },
    { "Search Workspace",    "Search", "Ctrl+Shift+F", p_workspace_search },
    { "Highlight Word",      "Search", "Ctrl+F2",      p_hl_word },
    { "Cycle Theme",         "View",   "Ctrl+Alt+T",   p_theme_cycle },
    { "Toggle Sidebar",      "View",   "Ctrl+B",       p_toggle_sidebar },
    { "Focus Explorer",      "View",   "Ctrl+Shift+E", p_explorer },
    { "Toggle Split View",   "View",   "Ctrl+\\",     p_split },
    { "Zoom In",             "View",   "Ctrl++",       p_zoom_in },
    { "Zoom Out",            "View",   "Ctrl+-",       p_zoom_out },
    { "Reset Zoom",          "View",   "Ctrl+0",       p_zoom_rst },
    { "Toggle Fullscreen",   "View",   "F11",          p_fullscreen },
    { "Toggle Read-Only",    "View",   "",             p_readonly },
    { "Preferences",         "View",   "",             p_prefs },
    { "Keyboard Shortcuts",  "Help",   "F1",           p_shortcuts },
    { "About DevEdit",       "Help",   "",             p_about },
};

/* Palette as a modal dialog driven by gtk_dialog_run. This cannot wedge
 * the way a popover can. */
static GtkWidget *palette_dialog = NULL;
static GtkWidget *palette_list = NULL;
static GtkWidget *palette_entry = NULL;
static const PaletteCmd *palette_chosen = NULL;
static gboolean palette_open_flag = FALSE;

static void palette_destroyed(GtkWidget *w, gpointer data)
{
    (void)w; (void)data;
    palette_dialog = NULL;
    palette_list = NULL;
    palette_entry = NULL;
}

static void palette_execute(GtkWidget *dlg, const PaletteCmd *cmd)
{
    palette_chosen = cmd;
    gtk_dialog_response(GTK_DIALOG(dlg), GTK_RESPONSE_ACCEPT);
}

static void palette_row_activated(GtkListBox *box, GtkListBoxRow *row, gpointer data)
{
    (void)box;
    if (row == NULL) return;
    palette_execute(GTK_WIDGET(data), g_object_get_data(G_OBJECT(row), "palette-cmd"));
}

static void palette_move_selection(gint dir)
{
    GList *children = gtk_container_get_children(GTK_CONTAINER(palette_list));
    gint total = (gint)g_list_length(children);
    g_list_free(children);
    GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(palette_list));
    gint idx = row ? gtk_list_box_row_get_index(row) : (dir > 0 ? -1 : 0);
    gint i = idx + dir;
    while (i >= 0 && i < total) {
        GtkListBoxRow *r = gtk_list_box_get_row_at_index(GTK_LIST_BOX(palette_list), i);
        if (r != NULL && gtk_widget_get_visible(GTK_WIDGET(r))) {
            gtk_list_box_select_row(GTK_LIST_BOX(palette_list), r);
            return;
        }
        i += dir;
    }
}

static gboolean palette_key_cb(GtkWidget *w, GdkEventKey *ev, gpointer data)
{
    GtkWidget *dlg = GTK_WIDGET(data);
    (void)w;
    switch (ev->keyval) {
    case GDK_KEY_Escape:
        gtk_dialog_response(GTK_DIALOG(dlg), GTK_RESPONSE_CANCEL);
        return TRUE;
    case GDK_KEY_Return:
    case GDK_KEY_KP_Enter: {
        /* Never run a row the current filter has hidden. */
        GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(palette_list));
        if (row != NULL && !gtk_widget_get_visible(GTK_WIDGET(row))) row = NULL;
        if (row == NULL)
            for (gint i = 0; row == NULL; i++) {
                GtkListBoxRow *candidate =
                    gtk_list_box_get_row_at_index(GTK_LIST_BOX(palette_list), i);
                if (candidate == NULL) break;
                if (gtk_widget_get_visible(GTK_WIDGET(candidate))) row = candidate;
            }
        if (row != NULL)
            palette_execute(dlg, g_object_get_data(G_OBJECT(row), "palette-cmd"));
        return TRUE;
    }
    case GDK_KEY_Down:
        palette_move_selection(+1);
        return TRUE;
    case GDK_KEY_Up:
        palette_move_selection(-1);
        return TRUE;
    default:
        return FALSE;
    }
}

typedef struct { gint score; gsize idx; const PaletteCmd *cmd; } PaletteMatch;

static gint palette_match_cmp(gconstpointer a, gconstpointer b)
{
    const PaletteMatch *ma = a, *mb = b;
    if (ma->score != mb->score)
        return (ma->score < mb->score) - (ma->score > mb->score); /* descending */
    return (ma->idx > mb->idx) - (ma->idx < mb->idx); /* stable: original order */
}

static GtkWidget *palette_build_row(const PaletteCmd *cmd)
{
    GtkWidget *row = gtk_list_box_row_new();
    GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_margin_start(hbox, 8);
    gtk_widget_set_margin_end(hbox, 8);
    gtk_widget_set_margin_top(hbox, 4);
    gtk_widget_set_margin_bottom(hbox, 4);
    GtkWidget *cat = gtk_label_new(cmd->category);
    gtk_style_context_add_class(gtk_widget_get_style_context(cat), "accel");
    gtk_label_set_xalign(GTK_LABEL(cat), 0.0);
    gtk_widget_set_size_request(cat, 56, -1);
    GtkWidget *lbl = gtk_label_new(cmd->label);
    gtk_label_set_xalign(GTK_LABEL(lbl), 0.0);
    gtk_box_pack_start(GTK_BOX(hbox), cat, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(hbox), lbl, TRUE, TRUE, 0);
    if (cmd->accel[0] != 0) {
        GtkWidget *acc = gtk_label_new(cmd->accel);
        gtk_style_context_add_class(gtk_widget_get_style_context(acc), "accel");
        gtk_box_pack_end(GTK_BOX(hbox), acc, FALSE, FALSE, 0);
    }
    gtk_container_add(GTK_CONTAINER(row), hbox);
    g_object_set_data(G_OBJECT(row), "palette-cmd", (gpointer)cmd);
    return row;
}

static void palette_filter_cb(GtkEditable *e, gpointer data)
{
    (void)data;
    const char *q = gtk_entry_get_text(GTK_ENTRY(e));
    GList *children = gtk_container_get_children(GTK_CONTAINER(palette_list));
    for (GList *l = children; l != NULL; l = l->next)
        gtk_widget_destroy(GTK_WIDGET(l->data));
    g_list_free(children);

    GArray *matches = g_array_new(FALSE, FALSE, sizeof(PaletteMatch));
    for (gsize i = 0; i < G_N_ELEMENTS(palette_cmds); i++) {
        const PaletteCmd *cmd = &palette_cmds[i];
        gint score = dev_fuzzy_score(cmd->label, q);
        gint cat = dev_fuzzy_score(cmd->category, q);
        if (cat > score) score = cat;
        if (score < 0) continue;
        PaletteMatch m = { score, i, cmd };
        g_array_append_val(matches, m);
    }
    g_array_sort(matches, palette_match_cmp);

    for (guint i = 0; i < matches->len; i++) {
        GtkWidget *row =
            palette_build_row(g_array_index(matches, PaletteMatch, i).cmd);
        gtk_container_add(GTK_CONTAINER(palette_list), row);
        gtk_widget_show_all(row);
        if (i == 0)
            gtk_list_box_select_row(GTK_LIST_BOX(palette_list),
                                    GTK_LIST_BOX_ROW(row));
    }
    g_array_unref(matches);
}

static void cmd_palette_open(void)
{
    if (palette_open_flag) return;
    palette_open_flag = TRUE;

    if (palette_dialog == NULL) {
        palette_dialog = gtk_dialog_new();
        gtk_window_set_transient_for(GTK_WINDOW(palette_dialog), GTK_WINDOW(app.window));
        gtk_window_set_modal(GTK_WINDOW(palette_dialog), TRUE);
        gtk_window_set_destroy_with_parent(GTK_WINDOW(palette_dialog), TRUE);
        gtk_window_set_title(GTK_WINDOW(palette_dialog), "Command Palette");
        gtk_window_set_default_size(GTK_WINDOW(palette_dialog), 460, 420);
        gtk_style_context_add_class(gtk_widget_get_style_context(palette_dialog),
                                    "devedit-palette");
        g_signal_connect(palette_dialog, "destroy", G_CALLBACK(palette_destroyed), NULL);

        GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(palette_dialog));
        gtk_container_set_border_width(GTK_CONTAINER(content), 0);
        gtk_box_set_spacing(GTK_BOX(content), 0);

        palette_entry = gtk_entry_new();
        gtk_entry_set_placeholder_text(GTK_ENTRY(palette_entry), "Type a command...");
        atk_object_set_name(gtk_widget_get_accessible(palette_entry), "Search commands");
        gtk_widget_set_margin_start(palette_entry, 8);
        gtk_widget_set_margin_end(palette_entry, 8);
        gtk_widget_set_margin_top(palette_entry, 8);
        gtk_box_pack_start(GTK_BOX(content), palette_entry, FALSE, FALSE, 0);

        GtkWidget *scroller = gtk_scrolled_window_new(NULL, NULL);
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller),
                                       GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
        palette_list = gtk_list_box_new();
        gtk_list_box_set_selection_mode(GTK_LIST_BOX(palette_list), GTK_SELECTION_BROWSE);
        gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(palette_list), TRUE);
        g_signal_connect(palette_list, "row-activated",
                         G_CALLBACK(palette_row_activated), palette_dialog);
        gtk_container_add(GTK_CONTAINER(scroller), palette_list);
        gtk_box_pack_start(GTK_BOX(content), scroller, TRUE, TRUE, 0);

        g_signal_connect(palette_entry, "changed", G_CALLBACK(palette_filter_cb), NULL);
        g_signal_connect(palette_entry, "key-press-event", G_CALLBACK(palette_key_cb),
                         palette_dialog);
        gtk_widget_show_all(content);
    }

    palette_chosen = NULL;
    gtk_entry_set_text(GTK_ENTRY(palette_entry), "");
    palette_filter_cb(GTK_EDITABLE(palette_entry), NULL);
    gtk_window_set_focus(GTK_WINDOW(palette_dialog), palette_entry);
    gint resp = gtk_dialog_run(GTK_DIALOG(palette_dialog));
    gtk_widget_hide(palette_dialog);
    palette_open_flag = FALSE;
    if (resp == GTK_RESPONSE_ACCEPT && palette_chosen != NULL &&
        palette_chosen->invoke != NULL) {
        palette_chosen->invoke();
    }
}

/* ------------------------------ recent files ----------------------- */

static void on_recent_activate(GtkMenuItem *item, gpointer data)
{
    (void)data;
    const char *p = g_object_get_data(G_OBJECT(item), "recent-path");
    if (p != NULL) open_file_flow(p, 0);
}

static void on_recent_clear(GtkMenuItem *item, gpointer data)
{
    (void)item; (void)data;
    for (gint i = 0; i < recent_count; i++) {
        g_free(recent_paths[i]);
        recent_paths[i] = NULL;
    }
    recent_count = 0;
    prefs_save();
}

static void recent_populate_menu(GtkWidget *menu)
{
    GList *children = gtk_container_get_children(GTK_CONTAINER(menu));
    for (GList *l = children; l != NULL; l = l->next)
        gtk_widget_destroy(GTK_WIDGET(l->data));
    g_list_free(children);
    if (recent_count == 0) {
        GtkWidget *empty = gtk_menu_item_new_with_label("No recent files");
        gtk_widget_set_sensitive(empty, FALSE);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), empty);
    } else {
        for (gint i = 0; i < recent_count; i++) {
            g_autofree gchar *base = g_path_get_basename(recent_paths[i]);
            g_autofree gchar *disp = g_filename_display_name(base);
            GtkWidget *it = gtk_menu_item_new_with_label(disp);
            g_object_set_data_full(G_OBJECT(it), "recent-path",
                                   g_strdup(recent_paths[i]), g_free);
            g_signal_connect(it, "activate", G_CALLBACK(on_recent_activate), NULL);
            gtk_widget_set_tooltip_text(it, recent_paths[i]);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), it);
        }
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
        GtkWidget *clear = gtk_menu_item_new_with_mnemonic("_Clear Recent");
        g_signal_connect(clear, "activate", G_CALLBACK(on_recent_clear), NULL);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), clear);
    }
    gtk_widget_show_all(menu);
}

/* ------------------------- menu callback wrappers ------------------ */

static void cb_reload(GtkWidget *w, gpointer d)     { (void)w; (void)d; cmd_reload(); }
static void cb_reopen(GtkWidget *w, gpointer d)     { (void)w; (void)d; cmd_reopen_closed(); }
static void cb_goto(GtkWidget *w, gpointer d)       { (void)w; (void)d; cmd_goto_line(); }
static void cb_shortcuts(GtkWidget *w, gpointer d)  { (void)w; (void)d; show_shortcuts(); }
static void cb_palette(GtkWidget *w, gpointer d)    { (void)w; (void)d; cmd_palette_open(); }
static void cb_theme_cycle(GtkWidget *w, gpointer d){ (void)w; (void)d; cmd_cycle_theme(); }
static void cb_qopen(GtkWidget *w, gpointer d)      { (void)w; (void)d; cmd_qopen(); }
static void cb_hl_word(GtkWidget *w, gpointer d)    { (void)w; (void)d; cmd_search_word_at_cursor(); }
static void cb_dup(GtkWidget *w, gpointer d)        { (void)w; (void)d; Doc *doc = current_doc(); if (doc) cmd_duplicate_line(doc); }
static void cb_delete_line(GtkWidget *w, gpointer d){ (void)w; (void)d; Doc *doc = current_doc(); if (doc) cmd_delete_line(doc); }
static void cb_kill_line(GtkWidget *w, gpointer d)  { (void)w; (void)d; Doc *doc = current_doc(); if (doc) cmd_kill_line(doc); }
static void cb_join_lines(GtkWidget *w, gpointer d) { (void)w; (void)d; Doc *doc = current_doc(); if (doc) cmd_join_lines(doc); }
static void cb_trim_trailing(GtkWidget *w, gpointer d){ (void)w; (void)d; Doc *doc = current_doc(); if (doc) cmd_trim_trailing(doc); }
static void cb_complete(GtkWidget *w, gpointer d)     { (void)w; (void)d; Doc *doc = current_doc(); if (doc) cmd_complete(doc); }
static void cb_del_word_fwd(GtkWidget *w, gpointer d) { (void)w; (void)d; Doc *doc = current_doc(); if (doc) cmd_delete_word_forward(doc); }
static void cb_del_word_back(GtkWidget *w, gpointer d){ (void)w; (void)d; Doc *doc = current_doc(); if (doc) cmd_delete_word_backward(doc); }
static void cb_upper(GtkWidget *w, gpointer d)        { (void)w; (void)d; Doc *doc = current_doc(); if (doc) cmd_change_case(doc, DEV_EDIT_CASE_UPPER); }
static void cb_lower(GtkWidget *w, gpointer d)        { (void)w; (void)d; Doc *doc = current_doc(); if (doc) cmd_change_case(doc, DEV_EDIT_CASE_LOWER); }
static void cb_title(GtkWidget *w, gpointer d)        { (void)w; (void)d; Doc *doc = current_doc(); if (doc) cmd_change_case(doc, DEV_EDIT_CASE_TITLE); }
static void cb_sort_lines(GtkWidget *w, gpointer d)   { (void)w; (void)d; Doc *doc = current_doc(); if (doc) cmd_sort_lines(doc); }
static void cb_kill_backward(GtkWidget *w, gpointer d){ (void)w; (void)d; Doc *doc = current_doc(); if (doc) cmd_kill_backward(doc); }
static void cb_match_bracket(GtkWidget *w, gpointer d){ (void)w; (void)d; Doc *doc = current_doc(); if (doc) cmd_match_bracket(doc); }
static void cb_readonly(GtkWidget *w, gpointer d)     { (void)w; (void)d; Doc *doc = current_doc(); if (doc) cmd_toggle_readonly(doc); }
static void cb_count_words(GtkWidget *w, gpointer d)  { (void)w; (void)d; Doc *doc = current_doc(); if (doc) cmd_count_words(doc); }
static void cb_select_all(GtkWidget *w, gpointer d)   { (void)w; (void)d; Doc *doc = current_doc(); if (doc) cmd_select_all(doc); }
static void cb_toggle_bookmark(GtkWidget *w, gpointer d)  { (void)w; (void)d; Doc *doc = current_doc(); if (doc) cmd_toggle_bookmark(doc); }
static void cb_bookmark_next(GtkWidget *w, gpointer d)    { (void)w; (void)d; Doc *doc = current_doc(); if (doc) cmd_bookmark_next(doc, TRUE); }
static void cb_bookmark_prev(GtkWidget *w, gpointer d)    { (void)w; (void)d; Doc *doc = current_doc(); if (doc) cmd_bookmark_next(doc, FALSE); }
static void cb_show_bookmarks(GtkWidget *w, gpointer d)   { (void)w; (void)d; Doc *doc = current_doc(); if (doc) cmd_show_bookmarks(doc); }
static void cb_clear_bookmarks(GtkWidget *w, gpointer d)  { (void)w; (void)d; Doc *doc = current_doc(); if (doc) cmd_clear_bookmarks(doc); }
static void cb_open_above(GtkWidget *w, gpointer d) { (void)w; (void)d; Doc *doc = current_doc(); if (doc) cmd_open_line(doc, TRUE); }
static void cb_open_below(GtkWidget *w, gpointer d) { (void)w; (void)d; Doc *doc = current_doc(); if (doc) cmd_open_line(doc, FALSE); }
static void cb_move_up(GtkWidget *w, gpointer d)    { (void)w; (void)d; Doc *doc = current_doc(); if (doc) cmd_move_line(doc, -1); }
static void cb_move_down(GtkWidget *w, gpointer d)  { (void)w; (void)d; Doc *doc = current_doc(); if (doc) cmd_move_line(doc, 1); }
static void cb_indent(GtkWidget *w, gpointer d)     { (void)w; (void)d; Doc *doc = current_doc(); if (doc) cmd_indent(doc, FALSE); }
static void cb_unindent(GtkWidget *w, gpointer d)   { (void)w; (void)d; Doc *doc = current_doc(); if (doc) cmd_indent(doc, TRUE); }
static void cb_comment(GtkWidget *w, gpointer d)    { (void)w; (void)d; Doc *doc = current_doc(); if (doc) cmd_toggle_comment(doc); }
static void cb_find(GtkWidget *w, gpointer d)       { (void)w; (void)d; search_show(FALSE); }
static void cb_replace(GtkWidget *w, gpointer d)    { (void)w; (void)d; search_show(TRUE); }
static void cb_find_next(GtkWidget *w, gpointer d)  { (void)w; (void)d; search_go(FALSE); }
static void cb_find_prev(GtkWidget *w, gpointer d)  { (void)w; (void)d; search_go(TRUE); }

/* ------------------------- workspace shell ------------------------- */

static void index_worker(GTask *task, gpointer source, gpointer task_data,
                         GCancellable *cancel)
{
    (void)source;
    g_autoptr(GError) error = NULL;
    GPtrArray *files = dev_file_index_collect(task_data, 0, FALSE, cancel, NULL, &error);
    if (files != NULL) g_task_return_pointer(task, files, (GDestroyNotify)g_ptr_array_unref);
    else if (error != NULL) g_task_return_error(task, g_steal_pointer(&error));
    else g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_FAILED, "Index failed");
}

static void index_done(GObject *source, GAsyncResult *result, gpointer data)
{
    (void)source; (void)data;
    GTask *task = G_TASK(result);
    g_autoptr(GError) error = NULL;
    GPtrArray *files = g_task_propagate_pointer(task, &error);
    if (files == NULL) return;
    if (!g_cancellable_is_cancelled(g_task_get_cancellable(task)) &&
        g_strcmp0(g_task_get_task_data(task), workspace_root) == 0) {
        g_clear_pointer(&workspace_files, g_ptr_array_unref);
        workspace_files = files;
    } else g_ptr_array_unref(files);
}

static void on_workspace_root(const gchar *root, gpointer data)
{
    (void)data;
    g_autofree gchar *new_root = g_strdup(root);
    if (index_cancel != NULL) g_cancellable_cancel(index_cancel);
    g_clear_object(&index_cancel);
    g_clear_pointer(&workspace_files, g_ptr_array_unref);
    g_free(workspace_root);
    workspace_root = g_steal_pointer(&new_root);
    if (app.project_search != NULL)
        devedit_project_search_set_root(app.project_search, workspace_root);
    if (workspace_root != NULL) {
        index_cancel = g_cancellable_new();
        GTask *task = g_task_new(NULL, index_cancel, index_done, NULL);
        g_task_set_task_data(task, g_strdup(workspace_root), g_free);
        g_task_run_in_thread(task, index_worker);
        g_object_unref(task);
    }
    prefs_save();
}

static void on_refresh_workspace(GtkWidget *widget, gpointer data)
{
    (void)widget; (void)data;
    if (workspace_root == NULL) return;
    workspace_explorer_refresh(app.explorer);
    on_workspace_root(workspace_root, NULL);
}

static void on_explorer_open(const gchar *path, gpointer data)
{
    (void)data;
    open_file_flow(path, 0);
}

static void on_project_result(const gchar *path, gint line, gpointer data)
{
    (void)data;
    open_file_flow(path, line);
}

static void on_window_focus(GtkWindow *window, GtkWidget *focus, gpointer data)
{
    (void)window; (void)data;
    gboolean in_panel = focus != NULL && app.project_search != NULL &&
        (focus == app.project_search || gtk_widget_is_ancestor(focus, app.project_search));
    if (!in_panel) { app.project_focus = FALSE; return; }
    if (app.project_focus || app.notebook == NULL) return;
    app.project_focus = TRUE;
    g_autoptr(GArray) snapshots = g_array_new(FALSE, FALSE, sizeof(DevEditProjectSearchSnapshot));
    g_autoptr(GPtrArray) texts = g_ptr_array_new_with_free_func(g_free);
    gint pages = gtk_notebook_get_n_pages(GTK_NOTEBOOK(app.notebook));
    for (gint i = 0; i < pages; i++) {
        GtkWidget *page = gtk_notebook_get_nth_page(GTK_NOTEBOOK(app.notebook), i);
        Doc *d = g_object_get_data(G_OBJECT(page), "devedit-doc");
        if (d == NULL || d->detached || d->io_busy || d->path == NULL ||
            !gtk_text_buffer_get_modified(GTK_TEXT_BUFFER(d->buffer))) continue;
        GtkTextBuffer *buffer = GTK_TEXT_BUFFER(d->buffer);
        if (gtk_text_buffer_get_char_count(buffer) > 2 * 1024 * 1024) continue;
        GtkTextIter start, end;
        gtk_text_buffer_get_bounds(buffer, &start, &end);
        gchar *text = gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
        g_ptr_array_add(texts, text);
        DevEditProjectSearchSnapshot snapshot = { d->path, text };
        g_array_append_val(snapshots, snapshot);
    }
    devedit_project_search_set_snapshots(app.project_search,
        (const DevEditProjectSearchSnapshot *)snapshots->data, snapshots->len);
    update_open_paths();
}

enum { STATUS_LANGUAGE, STATUS_INDENT, STATUS_ENCODING, STATUS_NEWLINE };

static void on_status_choice(GtkMenuItem *item, gpointer data)
{
    (void)data;
    Doc *d = current_doc();
    if (d == NULL || d->io_busy) return;
    gint kind = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(item), "status-kind")) - 1;
    gint value = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(item), "status-value"));
    /* Encoding and newline choices change what would be written to disk;
     * a read-only document must never be marked modified through them. */
    if ((kind == STATUS_ENCODING || kind == STATUS_NEWLINE) && d->read_only) {
        show_transient_message("Read-only document: encoding and line endings are locked");
        return;
    }
    if (kind == STATUS_LANGUAGE) {
        const gchar *id = g_object_get_data(G_OBJECT(item), "language-id");
        GtkSourceLanguage *lang = id && *id
            ? gtk_source_language_manager_get_language(
                gtk_source_language_manager_get_default(), id) : NULL;
        gtk_source_buffer_set_language(d->buffer, lang);
        apply_view_prefs(d);
    } else if (kind == STATUS_INDENT) {
        d->indent_spaces = value > 0;
        d->indent_width = (guint)(value < 0 ? -value : value);
        apply_view_prefs(d);
    } else if (kind == STATUS_ENCODING) {
        gint encoding = value == 2 ? ENC_UTF16LE : value == 3 ? ENC_UTF16BE : ENC_UTF8;
        gboolean bom = value != 0;
        if (d->encoding != encoding || d->bom != bom) {
            d->encoding = encoding;
            d->bom = bom;
            gtk_text_buffer_set_modified(GTK_TEXT_BUFFER(d->buffer), TRUE);
        }
    } else if (kind == STATUS_NEWLINE && d->newline != value) {
        d->newline = value;
        d->mixed_nl = FALSE;
        gtk_text_buffer_set_modified(GTK_TEXT_BUFFER(d->buffer), TRUE);
    }
    refresh_ui();
}

static GtkWidget *status_choice(GtkWidget *menu, const gchar *label, gint kind, gint value)
{
    GtkWidget *item = gtk_menu_item_new_with_label(label);
    g_object_set_data(G_OBJECT(item), "status-kind", GINT_TO_POINTER(kind + 1));
    g_object_set_data(G_OBJECT(item), "status-value", GINT_TO_POINTER(value));
    g_signal_connect(item, "activate", G_CALLBACK(on_status_choice), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
    return item;
}

static gboolean on_status_press(GtkWidget *widget, GdkEventButton *event, gpointer data)
{
    if (event != NULL && event->button != 1) return FALSE;
    Doc *d = current_doc();
    if (d == NULL || d->io_busy) return FALSE;
    gint kind = GPOINTER_TO_INT(data);
    GtkWidget *menu = gtk_menu_new();
    if (kind == STATUS_LANGUAGE) {
        GtkWidget *plain = status_choice(menu, "Plain Text", kind, 0);
        g_object_set_data_full(G_OBJECT(plain), "language-id", g_strdup(""), g_free);
        GtkSourceLanguageManager *manager = gtk_source_language_manager_get_default();
        const gchar *const *ids = gtk_source_language_manager_get_language_ids(manager);
        for (gsize i = 0; ids != NULL && ids[i] != NULL; i++) {
            GtkSourceLanguage *lang = gtk_source_language_manager_get_language(manager, ids[i]);
            if (lang == NULL || gtk_source_language_get_hidden(lang)) continue;
            GtkWidget *item = status_choice(menu, gtk_source_language_get_name(lang), kind, 0);
            g_object_set_data_full(G_OBJECT(item), "language-id", g_strdup(ids[i]), g_free);
        }
    } else if (kind == STATUS_INDENT) {
        const gint widths[] = { 2, 4, 8, -2, -4, -8 };
        for (gsize i = 0; i < G_N_ELEMENTS(widths); i++) {
            g_autofree gchar *label = g_strdup_printf("%s: %d",
                widths[i] > 0 ? "Spaces" : "Tabs", ABS(widths[i]));
            status_choice(menu, label, kind, widths[i]);
        }
    } else if (kind == STATUS_ENCODING) {
        const gchar *labels[] = { "UTF-8", "UTF-8 (BOM)", "UTF-16LE", "UTF-16BE" };
        for (guint i = 0; i < G_N_ELEMENTS(labels); i++)
            status_choice(menu, labels[i], kind, (gint)i);
    } else {
        const gchar *labels[] = { "LF", "CRLF", "CR" };
        for (guint i = 0; i < G_N_ELEMENTS(labels); i++)
            status_choice(menu, labels[i], kind, (gint)i);
    }
    g_signal_connect_swapped(menu, "deactivate", G_CALLBACK(gtk_widget_destroy), menu);
    gtk_widget_show_all(menu);
    gtk_menu_popup_at_widget(GTK_MENU(menu), widget, GDK_GRAVITY_SOUTH_WEST,
                             GDK_GRAVITY_NORTH_WEST,
                             event != NULL ? (GdkEvent *)event : NULL);
    return TRUE;
}

static gboolean on_status_key_press(GtkWidget *widget, GdkEventKey *event,
                                      gpointer data)
{
    if (event->keyval != GDK_KEY_Return && event->keyval != GDK_KEY_KP_Enter &&
        event->keyval != GDK_KEY_space) return FALSE;
    return on_status_press(widget, NULL, data);
}

static void set_status_accessible_description(GtkWidget *widget,
                                                   const gchar *description)
{
    if (widget == NULL) return;
    AtkObject *accessible = gtk_widget_get_accessible(widget);
    if (accessible != NULL)
        atk_object_set_description(accessible, description);
}

static GtkWidget *status_control(GtkWidget *label, gint kind, const gchar *tooltip)
{
    GtkWidget *event_box = gtk_event_box_new();
    gtk_event_box_set_visible_window(GTK_EVENT_BOX(event_box), TRUE);
    devedit_appearance_add_class(event_box, "devedit-status-control");
    gtk_container_add(GTK_CONTAINER(event_box), label);
    gtk_widget_set_tooltip_text(event_box, tooltip);
    gtk_widget_set_can_focus(event_box, TRUE);
    gtk_widget_set_focus_on_click(event_box, TRUE);
    atk_object_set_name(gtk_widget_get_accessible(event_box), tooltip);
    g_signal_connect(event_box, "button-press-event", G_CALLBACK(on_status_press),
                     GINT_TO_POINTER(kind));
    g_signal_connect(event_box, "key-press-event", G_CALLBACK(on_status_key_press),
                     GINT_TO_POINTER(kind));
    return event_box;
}

static void on_open_folder(GtkWidget *widget, gpointer data)
{
    (void)widget; (void)data;
    GtkWidget *dialog = gtk_file_chooser_dialog_new("Open Workspace Folder",
        GTK_WINDOW(app.window), GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER,
        "_Cancel", GTK_RESPONSE_CANCEL, "_Open", GTK_RESPONSE_ACCEPT, NULL);
    if (workspace_root != NULL)
        gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(dialog), workspace_root);
    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
        g_autofree gchar *root = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog));
        workspace_explorer_set_root(app.explorer, root);
        show_sidebar_page(FALSE);
    }
    gtk_widget_destroy(dialog);
}

static void on_sidebar_toggle(GtkWidget *widget, gpointer data)
{
    (void)widget; (void)data;
    gtk_widget_set_visible(app.sidebar, !gtk_widget_get_visible(app.sidebar));
    gboolean visible = gtk_widget_get_visible(app.sidebar);
    const gchar *page = gtk_stack_get_visible_child_name(GTK_STACK(app.sidebar_stack));
    app.sidebar_updating = TRUE;
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app.explore_button),
                                 visible && g_strcmp0(page, "explorer") == 0);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app.search_button),
                                 visible && g_strcmp0(page, "search") == 0);
    app.sidebar_updating = FALSE;
}

static void show_sidebar_page(gboolean search)
{
    gtk_widget_show(app.sidebar);
    gtk_stack_set_visible_child_name(GTK_STACK(app.sidebar_stack),
                                     search ? "search" : "explorer");
    app.sidebar_updating = TRUE;
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app.explore_button), !search);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app.search_button), search);
    app.sidebar_updating = FALSE;
    if (search) devedit_project_search_focus(app.project_search);
    else {
        Doc *d = current_doc();
        if (d != NULL) workspace_explorer_reveal(app.explorer, d->path);
    }
}

static void on_sidebar_page(GtkWidget *widget, gpointer data)
{
    (void)widget;
    if (app.sidebar_updating) return;
    gboolean search = GPOINTER_TO_INT(data) != 0;
    const gchar *page = search ? "search" : "explorer";
    if (gtk_widget_get_visible(app.sidebar) &&
        g_strcmp0(gtk_stack_get_visible_child_name(GTK_STACK(app.sidebar_stack)),
                  page) == 0) {
        on_sidebar_toggle(NULL, NULL);
        return;
    }
    show_sidebar_page(search);
}

static void close_split(void)
{
    if (app.split_scroll == NULL) return;
    GtkWidget *split = app.split_scroll;
    app.split_scroll = NULL;
    app.split_doc = NULL;
    app.split_view = NULL;
    app.split_minimap = NULL;
    gtk_container_remove(GTK_CONTAINER(app.editor_paned), split);
}

static gboolean split_sync_guard = FALSE;

static void split_sync_scroll(GtkAdjustment *adj, gpointer data)
{
    if (split_sync_guard) return;
    split_sync_guard = TRUE;
    gtk_adjustment_set_value(GTK_ADJUSTMENT(data), gtk_adjustment_get_value(adj));
    split_sync_guard = FALSE;
}

static void on_close_split(GtkWidget *widget, gpointer data)
{
    (void)widget; (void)data;
    close_split();
}

static void on_split(GtkWidget *widget, gpointer data)
{
    (void)widget; (void)data;
    if (app.split_scroll != NULL) { close_split(); return; }
    Doc *d = current_doc();
    if (d == NULL || d->io_busy) return;
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    devedit_appearance_add_class(header, "devedit-breadcrumb");
    g_autofree gchar *title = g_strdup_printf("Split view  ·  %s", d->label);
    GtkWidget *label = gtk_label_new(title);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_MIDDLE);
    GtkWidget *close = gtk_button_new_from_icon_name("window-close-symbolic", GTK_ICON_SIZE_MENU);
    gtk_button_set_relief(GTK_BUTTON(close), GTK_RELIEF_NONE);
    gtk_widget_set_tooltip_text(close, "Close split view");
    atk_object_set_name(gtk_widget_get_accessible(close), "Close split view");
    g_signal_connect(close, "clicked", G_CALLBACK(on_close_split), NULL);
    gtk_box_pack_start(GTK_BOX(header), label, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(header), close, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), header, FALSE, FALSE, 0);
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    GtkWidget *view = gtk_source_view_new_with_buffer(d->buffer);
    gtk_source_view_set_show_line_numbers(GTK_SOURCE_VIEW(view), prefs.line_numbers);
    gtk_source_view_set_highlight_current_line(GTK_SOURCE_VIEW(view), prefs.highlight_line);
    gtk_source_view_set_auto_indent(GTK_SOURCE_VIEW(view), prefs.auto_indent);
    gtk_source_view_set_tab_width(GTK_SOURCE_VIEW(view), d->indent_width);
    gtk_source_view_set_insert_spaces_instead_of_tabs(GTK_SOURCE_VIEW(view), d->indent_spaces);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view),
        prefs.wrap && !d->huge ? GTK_WRAP_WORD_CHAR : GTK_WRAP_NONE);
    /* The split shares the buffer, so it must honour read-only as well. */
    gtk_text_view_set_editable(GTK_TEXT_VIEW(view), !d->read_only);
    g_signal_connect(view, "key-press-event", G_CALLBACK(on_pair_key), NULL);
    g_signal_connect_after(view, "draw", G_CALLBACK(on_draw_sticky), d);
    gtk_container_add(GTK_CONTAINER(scroll), view);
    GtkWidget *editor_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_box_pack_start(GTK_BOX(editor_row), scroll, TRUE, TRUE, 0);
    app.split_minimap = devedit_minimap_new(GTK_TEXT_VIEW(view));
    const ThemeDef *split_theme = cur_theme();
    devedit_minimap_set_palette(app.split_minimap, split_theme->bg,
                                split_theme->muted, split_theme->accent,
                                split_theme->overlay);
    gtk_widget_set_no_show_all(app.split_minimap, TRUE);
    gtk_widget_set_visible(app.split_minimap, prefs.minimap);
    gtk_box_pack_end(GTK_BOX(editor_row), app.split_minimap, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), editor_row, TRUE, TRUE, 0);
    app.split_view = view;
    GtkWidget *main_scroll = gtk_widget_get_ancestor(d->view, GTK_TYPE_SCROLLED_WINDOW);
    if (main_scroll != NULL) {
        GtkAdjustment *main_adj =
            gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(main_scroll));
        GtkAdjustment *split_adj =
            gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroll));
        gtk_adjustment_set_value(split_adj, gtk_adjustment_get_value(main_adj));
        g_signal_connect_object(main_adj, "value-changed",
                                G_CALLBACK(split_sync_scroll), split_adj, 0);
        g_signal_connect_object(split_adj, "value-changed",
                                G_CALLBACK(split_sync_scroll), main_adj, 0);
    }
    app.split_scroll = box;
    app.split_doc = d;
    gtk_paned_pack2(GTK_PANED(app.editor_paned), box, TRUE, FALSE);
    gtk_widget_show_all(box);
    GtkAllocation allocation;
    gtk_widget_get_allocation(app.editor_paned, &allocation);
    gtk_paned_set_position(GTK_PANED(app.editor_paned), allocation.width / 2);
}

/* ------------------------- search bar builder ---------------------- */

static void build_search_bar(GtkWidget *vbox)
{
    app.search_bar = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_style_context_add_class(gtk_widget_get_style_context(app.search_bar), "devedit-search");
    gtk_box_pack_start(GTK_BOX(vbox), app.search_bar, FALSE, FALSE, 0);
    GtkWidget *find_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_box_pack_start(GTK_BOX(app.search_bar), find_row, FALSE, FALSE, 0);
    app.search_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(app.search_entry), "Find\u2026");
    atk_object_set_name(gtk_widget_get_accessible(app.search_entry), "Find in document");
    gtk_widget_set_size_request(app.search_entry, 220, -1);
    g_signal_connect(app.search_entry, "changed", G_CALLBACK(on_search_changed), NULL);
    g_signal_connect(app.search_entry, "activate", G_CALLBACK(on_search_entry_activate), NULL);
    gtk_box_pack_start(GTK_BOX(find_row), app.search_entry, TRUE, TRUE, 0);
    app.s_case = gtk_toggle_button_new_with_label("Aa");
    gtk_widget_set_tooltip_text(app.s_case, "Case sensitive");
    atk_object_set_name(gtk_widget_get_accessible(app.s_case), "Case sensitive");
    g_signal_connect(app.s_case, "toggled", G_CALLBACK(on_search_toggle), NULL);
    gtk_box_pack_start(GTK_BOX(find_row), app.s_case, FALSE, FALSE, 0);
    app.s_word = gtk_toggle_button_new_with_label("W");
    gtk_widget_set_tooltip_text(app.s_word, "Whole word");
    atk_object_set_name(gtk_widget_get_accessible(app.s_word), "Whole word");
    g_signal_connect(app.s_word, "toggled", G_CALLBACK(on_search_toggle), NULL);
    gtk_box_pack_start(GTK_BOX(find_row), app.s_word, FALSE, FALSE, 0);
    app.s_regex = gtk_toggle_button_new_with_label(".*");
    gtk_widget_set_tooltip_text(app.s_regex, "Regular expression");
    atk_object_set_name(gtk_widget_get_accessible(app.s_regex), "Regular expression");
    g_signal_connect(app.s_regex, "toggled", G_CALLBACK(on_search_toggle), NULL);
    gtk_box_pack_start(GTK_BOX(find_row), app.s_regex, FALSE, FALSE, 0);
    app.s_wrap = gtk_toggle_button_new_with_label("\u21BB");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app.s_wrap), TRUE);
    gtk_widget_set_tooltip_text(app.s_wrap, "Wrap around");
    atk_object_set_name(gtk_widget_get_accessible(app.s_wrap), "Wrap around");
    g_signal_connect(app.s_wrap, "toggled", G_CALLBACK(on_search_toggle), NULL);
    gtk_box_pack_start(GTK_BOX(find_row), app.s_wrap, FALSE, FALSE, 0);
    GtkWidget *prev_btn = gtk_button_new_with_label("\u2191");
    gtk_widget_set_tooltip_text(prev_btn, "Previous (Shift+F3)");
    atk_object_set_name(gtk_widget_get_accessible(prev_btn), "Previous match");
    g_signal_connect(prev_btn, "clicked", G_CALLBACK(on_search_prev), NULL);
    gtk_box_pack_start(GTK_BOX(find_row), prev_btn, FALSE, FALSE, 0);
    GtkWidget *next_btn = gtk_button_new_with_label("\u2193");
    gtk_widget_set_tooltip_text(next_btn, "Next (F3)");
    atk_object_set_name(gtk_widget_get_accessible(next_btn), "Next match");
    g_signal_connect(next_btn, "clicked", G_CALLBACK(on_search_next), NULL);
    gtk_box_pack_start(GTK_BOX(find_row), next_btn, FALSE, FALSE, 0);
    app.count_label = gtk_label_new("");
    gtk_style_context_add_class(gtk_widget_get_style_context(app.count_label),
                                "devedit-count");
    gtk_box_pack_start(GTK_BOX(find_row), app.count_label, FALSE, FALSE, 0);
    GtkWidget *close_btn = gtk_button_new_with_label("\u00D7");
    gtk_button_set_relief(GTK_BUTTON(close_btn), GTK_RELIEF_NONE);
    gtk_widget_set_tooltip_text(close_btn, "Close (Escape)");
    atk_object_set_name(gtk_widget_get_accessible(close_btn), "Close search bar");
    g_signal_connect(close_btn, "clicked", G_CALLBACK(on_search_close), NULL);
    gtk_box_pack_start(GTK_BOX(find_row), close_btn, FALSE, FALSE, 0);
    app.replace_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_box_pack_start(GTK_BOX(app.search_bar), app.replace_row, FALSE, FALSE, 0);
    app.replace_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(app.replace_entry), "Replace\u2026");
    atk_object_set_name(gtk_widget_get_accessible(app.replace_entry), "Replace with");
    gtk_widget_set_size_request(app.replace_entry, 220, -1);
    gtk_box_pack_start(GTK_BOX(app.replace_row), app.replace_entry, TRUE, TRUE, 0);
    GtkWidget *repl_btn = gtk_button_new_with_label("Replace");
    gtk_widget_set_tooltip_text(repl_btn, "Replace current match");
    atk_object_set_name(gtk_widget_get_accessible(repl_btn), "Replace current match");
    g_signal_connect(repl_btn, "clicked", G_CALLBACK(on_replace_one), NULL);
    gtk_box_pack_start(GTK_BOX(app.replace_row), repl_btn, FALSE, FALSE, 0);
    GtkWidget *repl_all_btn = gtk_button_new_with_label("Replace All");
    gtk_widget_set_tooltip_text(repl_all_btn, "Replace all matches");
    atk_object_set_name(gtk_widget_get_accessible(repl_all_btn), "Replace all matches");
    g_signal_connect(repl_all_btn, "clicked", G_CALLBACK(on_replace_all_clicked), NULL);
    gtk_box_pack_start(GTK_BOX(app.replace_row), repl_all_btn, FALSE, FALSE, 0);
    app.search_msg = gtk_label_new("");
    gtk_style_context_add_class(gtk_widget_get_style_context(app.search_msg),
                                "devedit-err");
    gtk_label_set_xalign(GTK_LABEL(app.search_msg), 0.0);
    gtk_box_pack_start(GTK_BOX(app.search_bar), app.search_msg, FALSE, FALSE, 0);
    gtk_widget_show_all(app.search_bar);
    gtk_widget_set_no_show_all(app.search_bar, TRUE);
    gtk_widget_hide(app.search_bar);
}

/* ------------------------- main window builder --------------------- */

static void build_ui(void)
{
    if (saving_docs == NULL)
        saving_docs = g_ptr_array_new_with_free_func((GDestroyNotify)doc_unref);
    app.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_default_size(GTK_WINDOW(app.window), prefs.win_w, prefs.win_h);
    gtk_widget_set_size_request(app.window, 520, 360);
    gtk_window_set_title(GTK_WINDOW(app.window), "DevEdit");
    update_window_icon();
    app.accel = gtk_accel_group_new();
    gtk_window_add_accel_group(GTK_WINDOW(app.window), app.accel);
    app.font_css = gtk_css_provider_new();
    gtk_style_context_add_provider_for_screen(gdk_screen_get_default(),
        GTK_STYLE_PROVIDER(app.font_css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add(GTK_CONTAINER(app.window), vbox);

    GtkWidget *menubar = gtk_menu_bar_new();
    gtk_box_pack_start(GTK_BOX(vbox), menubar, FALSE, FALSE, 0);

    /* File menu */
    GtkWidget *file_item = gtk_menu_item_new_with_mnemonic("_File");
    GtkWidget *file_menu = gtk_menu_new();
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(file_item), file_menu);
    add_menu_item(file_menu, "_New", GDK_KEY_n, GDK_CONTROL_MASK,
                  G_CALLBACK(on_new), NULL);
    add_menu_item(file_menu, "_Open\u2026", GDK_KEY_o, GDK_CONTROL_MASK,
                  G_CALLBACK(on_open), NULL);
    add_menu_item(file_menu, "Open _Folder\u2026", 0, 0,
                  G_CALLBACK(on_open_folder), NULL);
    add_menu_item(file_menu, "Refresh Workspace", 0, 0,
                  G_CALLBACK(on_refresh_workspace), NULL);
    add_menu_item(file_menu, "_Go to File\u2026", GDK_KEY_p, GDK_CONTROL_MASK,
                  G_CALLBACK(cb_qopen), NULL);
    GtkWidget *recent_item = gtk_menu_item_new_with_mnemonic("_Recent");
    GtkWidget *recent_menu = gtk_menu_new();
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(recent_item), recent_menu);
    g_signal_connect_swapped(recent_menu, "show",
                             G_CALLBACK(recent_populate_menu), recent_menu);
    gtk_menu_shell_append(GTK_MENU_SHELL(file_menu), recent_item);
    gtk_menu_shell_append(GTK_MENU_SHELL(file_menu), gtk_separator_menu_item_new());
    app.save_item = add_menu_item(file_menu, "_Save", GDK_KEY_s, GDK_CONTROL_MASK,
                                  G_CALLBACK(on_save), NULL);
    app.save_as_item = add_menu_item(file_menu, "Save _As\u2026", GDK_KEY_s,
                                     GDK_CONTROL_MASK | GDK_SHIFT_MASK,
                                     G_CALLBACK(on_save_as), NULL);
    add_menu_item(file_menu, "Save A_ll", GDK_KEY_s,
                  GDK_CONTROL_MASK | GDK_MOD1_MASK, G_CALLBACK(on_save_all), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(file_menu), gtk_separator_menu_item_new());
    add_menu_item(file_menu, "_Reload from Disk", GDK_KEY_F5, 0,
                  G_CALLBACK(cb_reload), NULL);
    add_menu_item(file_menu, "Toggle _Read-Only", 0, 0,
                  G_CALLBACK(cb_readonly), NULL);
    add_menu_item(file_menu, "Re_open Closed Tab", GDK_KEY_t,
                  GDK_CONTROL_MASK | GDK_SHIFT_MASK, G_CALLBACK(cb_reopen), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(file_menu), gtk_separator_menu_item_new());
    add_menu_item(file_menu, "_Close Tab", GDK_KEY_w, GDK_CONTROL_MASK,
                  G_CALLBACK(on_close), NULL);
    add_menu_item(file_menu, "_Quit", GDK_KEY_q, GDK_CONTROL_MASK,
                  G_CALLBACK(on_quit), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(menubar), file_item);

    /* Edit menu */
    GtkWidget *edit_item = gtk_menu_item_new_with_mnemonic("_Edit");
    GtkWidget *edit_menu = gtk_menu_new();
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(edit_item), edit_menu);
    add_menu_item(edit_menu, "_Undo", GDK_KEY_z, GDK_CONTROL_MASK,
                  G_CALLBACK(on_undo), NULL);
    GtkWidget *redo_item = add_menu_item(edit_menu, "_Redo", GDK_KEY_y, GDK_CONTROL_MASK,
                  G_CALLBACK(on_redo), NULL);
    gtk_widget_add_accelerator(redo_item, "activate", app.accel, GDK_KEY_z,
                               GDK_CONTROL_MASK | GDK_SHIFT_MASK, 0);
    gtk_menu_shell_append(GTK_MENU_SHELL(edit_menu), gtk_separator_menu_item_new());
    add_menu_item(edit_menu, "Cu_t", GDK_KEY_x, GDK_CONTROL_MASK,
                  G_CALLBACK(on_clipboard), (gpointer)"cut-clipboard");
    add_menu_item(edit_menu, "_Copy", GDK_KEY_c, GDK_CONTROL_MASK,
                  G_CALLBACK(on_clipboard), (gpointer)"copy-clipboard");
    add_menu_item(edit_menu, "_Paste", GDK_KEY_v, GDK_CONTROL_MASK,
                  G_CALLBACK(on_clipboard), (gpointer)"paste-clipboard");
    add_menu_item(edit_menu, "Select _All", GDK_KEY_a, GDK_CONTROL_MASK,
                  G_CALLBACK(cb_select_all), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(edit_menu), gtk_separator_menu_item_new());

    /* Keep the everyday Edit menu short; specialist commands live in
     * focused submenus with names that describe their effect. */
    GtkWidget *line_item = gtk_menu_item_new_with_mnemonic("_Line Operations");
    GtkWidget *line_menu = gtk_menu_new();
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(line_item), line_menu);
    add_menu_item(line_menu, "_Duplicate Line", GDK_KEY_d, GDK_CONTROL_MASK,
                  G_CALLBACK(cb_dup), NULL);
    add_menu_item(line_menu, "_Delete Line", GDK_KEY_k,
                  GDK_CONTROL_MASK | GDK_SHIFT_MASK, G_CALLBACK(cb_delete_line), NULL);
    add_menu_item(line_menu, "Delete to _End of Line", GDK_KEY_k, GDK_CONTROL_MASK,
                  G_CALLBACK(cb_kill_line), NULL);
    add_menu_item(line_menu, "Delete to _Beginning of Line", 0, 0,
                  G_CALLBACK(cb_kill_backward), NULL);
    add_menu_item(line_menu, "_Join Lines", GDK_KEY_j, GDK_CONTROL_MASK,
                  G_CALLBACK(cb_join_lines), NULL);
    add_menu_item(line_menu, "_Sort Lines", 0, 0, G_CALLBACK(cb_sort_lines), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(line_menu), gtk_separator_menu_item_new());
    add_menu_item(line_menu, "Insert Line _Above", GDK_KEY_Return,
                  GDK_CONTROL_MASK | GDK_SHIFT_MASK, G_CALLBACK(cb_open_above), NULL);
    add_menu_item(line_menu, "Insert Line _Below", GDK_KEY_Return,
                  GDK_CONTROL_MASK, G_CALLBACK(cb_open_below), NULL);
    add_menu_item(line_menu, "Move Line _Up", GDK_KEY_Up, GDK_MOD1_MASK,
                  G_CALLBACK(cb_move_up), NULL);
    add_menu_item(line_menu, "Move Line _Down", GDK_KEY_Down, GDK_MOD1_MASK,
                  G_CALLBACK(cb_move_down), NULL);
    add_menu_item(line_menu, "_Indent", GDK_KEY_bracketright, GDK_CONTROL_MASK,
                  G_CALLBACK(cb_indent), NULL);
    add_menu_item(line_menu, "U_nindent", GDK_KEY_bracketleft, GDK_CONTROL_MASK,
                  G_CALLBACK(cb_unindent), NULL);
    add_menu_item(line_menu, "_Trim Trailing Whitespace", 0, 0,
                  G_CALLBACK(cb_trim_trailing), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(edit_menu), line_item);

    GtkWidget *code_item = gtk_menu_item_new_with_mnemonic("_Code");
    GtkWidget *code_menu = gtk_menu_new();
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(code_item), code_menu);
    add_menu_item(code_menu, "Word Completio_n", GDK_KEY_space, GDK_CONTROL_MASK,
                  G_CALLBACK(cb_complete), NULL);
    add_menu_item(code_menu, "Toggle _Comment", GDK_KEY_slash, GDK_CONTROL_MASK,
                  G_CALLBACK(cb_comment), NULL);
    add_menu_item(code_menu, "Go to Matching _Bracket", 0, 0,
                  G_CALLBACK(cb_match_bracket), NULL);
    add_menu_item(code_menu, "Delete Word For_ward", GDK_KEY_Delete, GDK_CONTROL_MASK,
                  G_CALLBACK(cb_del_word_fwd), NULL);
    add_menu_item(code_menu, "Delete Word Back_ward", GDK_KEY_BackSpace, GDK_CONTROL_MASK,
                  G_CALLBACK(cb_del_word_back), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(edit_menu), code_item);

    GtkWidget *case_item = gtk_menu_item_new_with_mnemonic("Change _Case");
    GtkWidget *case_menu = gtk_menu_new();
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(case_item), case_menu);
    add_menu_item(case_menu, "Convert to _UPPERCASE", 0, 0, G_CALLBACK(cb_upper), NULL);
    add_menu_item(case_menu, "Convert to _lowercase", 0, 0, G_CALLBACK(cb_lower), NULL);
    add_menu_item(case_menu, "Convert to _Title Case", 0, 0, G_CALLBACK(cb_title), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(edit_menu), case_item);
    add_menu_item(edit_menu, "Count _Words", 0, 0, G_CALLBACK(cb_count_words), NULL);

    GtkWidget *bm_item = gtk_menu_item_new_with_mnemonic("_Bookmarks");
    GtkWidget *bm_menu = gtk_menu_new();
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(bm_item), bm_menu);
    add_menu_item(bm_menu, "_Toggle Bookmark", GDK_KEY_F2, 0, G_CALLBACK(cb_toggle_bookmark), NULL);
    add_menu_item(bm_menu, "_Next Bookmark", 0, 0, G_CALLBACK(cb_bookmark_next), NULL);
    add_menu_item(bm_menu, "_Previous Bookmark", 0, 0, G_CALLBACK(cb_bookmark_prev), NULL);
    add_menu_item(bm_menu, "_Show Bookmarks…", 0, 0, G_CALLBACK(cb_show_bookmarks), NULL);
    add_menu_item(bm_menu, "_Clear Bookmarks", 0, 0, G_CALLBACK(cb_clear_bookmarks), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(edit_menu), bm_item);
    gtk_menu_shell_append(GTK_MENU_SHELL(edit_menu), gtk_separator_menu_item_new());
    add_menu_item(edit_menu, "_Go to Line\u2026", GDK_KEY_g, GDK_CONTROL_MASK,
                  G_CALLBACK(cb_goto), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(edit_menu), gtk_separator_menu_item_new());
    add_menu_item(edit_menu, "_Preferences", 0, 0,
                  G_CALLBACK(on_preferences), NULL);
    add_menu_item(edit_menu, "_Command Palette\u2026", GDK_KEY_p,
                  GDK_CONTROL_MASK | GDK_SHIFT_MASK, G_CALLBACK(cb_palette), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(menubar), edit_item);

    /* Search menu */
    GtkWidget *search_item = gtk_menu_item_new_with_mnemonic("_Search");
    GtkWidget *search_menu = gtk_menu_new();
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(search_item), search_menu);
    add_menu_item(search_menu, "_Find\u2026", GDK_KEY_f, GDK_CONTROL_MASK,
                  G_CALLBACK(cb_find), NULL);
    add_menu_item(search_menu, "Find and _Replace\u2026", GDK_KEY_h, GDK_CONTROL_MASK,
                  G_CALLBACK(cb_replace), NULL);
    add_menu_item(search_menu, "Search _Workspace", GDK_KEY_f,
                  GDK_CONTROL_MASK | GDK_SHIFT_MASK, G_CALLBACK(on_sidebar_page),
                  GINT_TO_POINTER(1));
    gtk_menu_shell_append(GTK_MENU_SHELL(search_menu), gtk_separator_menu_item_new());
    add_menu_item(search_menu, "Find _Next", GDK_KEY_F3, 0,
                  G_CALLBACK(cb_find_next), NULL);
    add_menu_item(search_menu, "Find _Previous", GDK_KEY_F3, GDK_SHIFT_MASK,
                  G_CALLBACK(cb_find_prev), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(search_menu), gtk_separator_menu_item_new());
    add_menu_item(search_menu, "_Highlight Word at Cursor", GDK_KEY_F2,
                  GDK_CONTROL_MASK, G_CALLBACK(cb_hl_word), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(menubar), search_item);

    /* View menu */
    GtkWidget *view_item = gtk_menu_item_new_with_mnemonic("_View");
    GtkWidget *view_menu = gtk_menu_new();
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(view_item), view_menu);
    GtkWidget *theme_item = gtk_menu_item_new_with_mnemonic("_Themes");
    GtkWidget *theme_menu = gtk_menu_new();
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(theme_item), theme_menu);
    for (gint i = 0; i < N_THEMES; i++) {
        GtkWidget *ti = gtk_check_menu_item_new_with_label(themes[i].name);
        g_object_set_data(G_OBJECT(ti), "theme-idx", GINT_TO_POINTER(i));
        g_signal_connect(ti, "toggled", G_CALLBACK(on_theme_selected), NULL);
        gtk_menu_shell_append(GTK_MENU_SHELL(theme_menu), ti);
        app.theme_items[app.n_theme_items++] = ti;
    }
    gtk_menu_shell_append(GTK_MENU_SHELL(view_menu), theme_item);
    add_menu_item(view_menu, "Toggle _Sidebar", GDK_KEY_b, GDK_CONTROL_MASK,
                  G_CALLBACK(on_sidebar_toggle), NULL);
    add_menu_item(view_menu, "Focus _Explorer", GDK_KEY_e,
                  GDK_CONTROL_MASK | GDK_SHIFT_MASK, G_CALLBACK(on_sidebar_page), NULL);
    add_menu_item(view_menu, "Toggle _Split View", GDK_KEY_backslash, GDK_CONTROL_MASK,
                  G_CALLBACK(on_split), NULL);
    add_menu_item(view_menu, "Cycle T_heme", GDK_KEY_t,
                  GDK_CONTROL_MASK | GDK_MOD1_MASK, G_CALLBACK(cb_theme_cycle), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(view_menu), gtk_separator_menu_item_new());
    app.wrap_item = add_check_item(view_menu, "_Word Wrap",
                                   G_CALLBACK(on_toggle_wrap), prefs.wrap);
    app.white_item = add_check_item(view_menu, "Show _Whitespace",
                                    G_CALLBACK(on_toggle_white), prefs.whitespace);
    app.guides_item = add_check_item(view_menu, "Show _Indentation Guides",
                                     G_CALLBACK(on_toggle_indent_guides), prefs.indent_guides);
    app.ln_item = add_check_item(view_menu, "Show Line _Numbers",
                                 G_CALLBACK(on_toggle_line_numbers), prefs.line_numbers);
    app.hl_item = add_check_item(view_menu, "Highlight Current _Line",
                                 G_CALLBACK(on_toggle_highlight_line), prefs.highlight_line);
    app.marg_item = add_check_item(view_menu, "Show Right _Margin",
                                   G_CALLBACK(on_toggle_right_margin), prefs.right_margin);
    app.minimap_item = add_check_item(view_menu, "Show _Minimap",
                                      G_CALLBACK(on_toggle_minimap), prefs.minimap);
    gtk_widget_add_accelerator(app.minimap_item, "activate", app.accel,
        GDK_KEY_m, GDK_CONTROL_MASK | GDK_SHIFT_MASK, GTK_ACCEL_VISIBLE);
    gtk_menu_shell_append(GTK_MENU_SHELL(view_menu), gtk_separator_menu_item_new());
    add_menu_item(view_menu, "Zoom _In", GDK_KEY_plus, GDK_CONTROL_MASK,
                  G_CALLBACK(on_zoom_in), NULL);
    add_menu_item(view_menu, "Zoom _Out", GDK_KEY_minus, GDK_CONTROL_MASK,
                  G_CALLBACK(on_zoom_out), NULL);
    add_menu_item(view_menu, "_Reset Zoom", GDK_KEY_0, GDK_CONTROL_MASK,
                  G_CALLBACK(on_zoom_reset), NULL);
    add_menu_item(view_menu, "Toggle _Fullscreen", GDK_KEY_F11, 0,
                  G_CALLBACK(on_fullscreen), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(view_menu), gtk_separator_menu_item_new());
    gtk_menu_shell_append(GTK_MENU_SHELL(menubar), view_item);

    /* Help menu */
    GtkWidget *help_item = gtk_menu_item_new_with_mnemonic("_Help");
    GtkWidget *help_menu = gtk_menu_new();
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(help_item), help_menu);
    add_menu_item(help_menu, "_Keyboard Shortcuts", GDK_KEY_F1, 0,
                  G_CALLBACK(cb_shortcuts), NULL);
    add_menu_item(help_menu, "_About DevEdit", 0, 0, G_CALLBACK(on_about), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(menubar), help_item);

    /* Compact header with local workspace actions. */
    GtkWidget *topbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    devedit_appearance_add_class(topbar, "devedit-topbar");
    /* Explicit sidebar toggle: a logo-shaped button that toggled the
     * sidebar was an invisible affordance. */
    GtkIconTheme *icon_theme = gtk_icon_theme_get_default();
    const gchar *brand_icon =
        icon_theme != NULL && gtk_icon_theme_has_icon(icon_theme, "panel-left-symbolic")
            ? "panel-left-symbolic" : "view-sidebar-symbolic";
    GtkWidget *brand = gtk_button_new_from_icon_name(brand_icon, GTK_ICON_SIZE_BUTTON);
    gtk_button_set_always_show_image(GTK_BUTTON(brand), TRUE);
    gtk_button_set_relief(GTK_BUTTON(brand), GTK_RELIEF_NONE);
    gtk_widget_set_tooltip_text(brand, "Toggle sidebar (Ctrl+B)");
    atk_object_set_name(gtk_widget_get_accessible(brand), "Toggle sidebar");
    g_signal_connect(brand, "clicked", G_CALLBACK(on_sidebar_toggle), NULL);
    gtk_box_pack_start(GTK_BOX(topbar), brand, FALSE, FALSE, 4);
    GtkWidget *brand_label = gtk_label_new("DevEdit");
    devedit_appearance_add_class(brand_label, "devedit-brand");
    gtk_box_pack_start(GTK_BOX(topbar), brand_label, FALSE, FALSE, 0);
    GtkWidget *command_button = gtk_button_new_from_icon_name(
        "system-run-symbolic", GTK_ICON_SIZE_BUTTON);
    gtk_widget_set_tooltip_text(command_button, "Command palette (Ctrl+Shift+P)");
    atk_object_set_name(gtk_widget_get_accessible(command_button), "Command Palette");
    g_signal_connect(command_button, "clicked", G_CALLBACK(cb_palette), NULL);
    gtk_box_pack_end(GTK_BOX(topbar), command_button, FALSE, FALSE, 0);
    app.save_btn = gtk_button_new_from_icon_name("document-save-symbolic", GTK_ICON_SIZE_MENU);
    gtk_widget_set_tooltip_text(app.save_btn, "Save (Ctrl+S)");
    atk_object_set_name(gtk_widget_get_accessible(app.save_btn), "Save");
    g_signal_connect(app.save_btn, "clicked", G_CALLBACK(on_save), NULL);
    gtk_box_pack_end(GTK_BOX(topbar), app.save_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(vbox), topbar, FALSE, FALSE, 0);

    build_search_bar(vbox);

    app.warn_bar = gtk_info_bar_new();
    gtk_info_bar_set_message_type(GTK_INFO_BAR(app.warn_bar), GTK_MESSAGE_WARNING);
    app.warn_label = gtk_label_new("");
    gtk_label_set_line_wrap(GTK_LABEL(app.warn_label), TRUE);
    gtk_container_add(GTK_CONTAINER(gtk_info_bar_get_content_area(GTK_INFO_BAR(app.warn_bar))),
                      app.warn_label);
    gtk_widget_set_no_show_all(app.warn_bar, TRUE);
    gtk_widget_hide(app.warn_bar);
    gtk_box_pack_start(GTK_BOX(vbox), app.warn_bar, FALSE, FALSE, 0);

    GtkWidget *content = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    GtkWidget *activity = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
    devedit_appearance_add_class(activity, "devedit-activity");
    app.explore_button = gtk_toggle_button_new();
    app.search_button = gtk_toggle_button_new();
    gtk_button_set_image(GTK_BUTTON(app.explore_button),
        gtk_image_new_from_icon_name("folder-symbolic", GTK_ICON_SIZE_LARGE_TOOLBAR));
    gtk_button_set_image(GTK_BUTTON(app.search_button),
        gtk_image_new_from_icon_name("system-search-symbolic", GTK_ICON_SIZE_LARGE_TOOLBAR));
    gtk_widget_set_tooltip_text(app.explore_button, "Explorer (Ctrl+Shift+E)");
    gtk_widget_set_tooltip_text(app.search_button, "Search workspace (Ctrl+Shift+F)");
    atk_object_set_name(gtk_widget_get_accessible(app.explore_button), "Explorer");
    atk_object_set_name(gtk_widget_get_accessible(app.search_button), "Search workspace");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app.explore_button), TRUE);
    g_signal_connect(app.explore_button, "clicked", G_CALLBACK(on_sidebar_page), NULL);
    g_signal_connect(app.search_button, "clicked", G_CALLBACK(on_sidebar_page), GINT_TO_POINTER(1));
    gtk_box_pack_start(GTK_BOX(activity), app.explore_button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(activity), app.search_button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(content), activity, FALSE, FALSE, 0);

    GtkWidget *workspace_paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    app.sidebar = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    devedit_appearance_add_class(app.sidebar, "devedit-explorer");
    gtk_widget_set_size_request(app.sidebar, 185, -1);
    app.sidebar_stack = gtk_stack_new();
    gtk_stack_set_transition_type(GTK_STACK(app.sidebar_stack), GTK_STACK_TRANSITION_TYPE_NONE);
    app.explorer = workspace_explorer_new(on_explorer_open, on_workspace_root, NULL);
    GtkWidget *explorer = workspace_explorer_widget(app.explorer);
    devedit_appearance_add_class(explorer, "devedit-explorer");
    app.project_search = devedit_project_search_new(on_project_result, NULL);
    gtk_stack_add_named(GTK_STACK(app.sidebar_stack), explorer, "explorer");
    gtk_stack_add_named(GTK_STACK(app.sidebar_stack), app.project_search, "search");
    gtk_box_pack_start(GTK_BOX(app.sidebar), app.sidebar_stack, TRUE, TRUE, 0);
    gtk_paned_pack1(GTK_PANED(workspace_paned), app.sidebar, FALSE, FALSE);

    app.editor_paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    GtkWidget *editor = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    app.notebook = gtk_notebook_new();
    devedit_appearance_add_class(app.notebook, "devedit-tabs");
    gtk_notebook_set_scrollable(GTK_NOTEBOOK(app.notebook), TRUE);
    gtk_notebook_set_show_border(GTK_NOTEBOOK(app.notebook), FALSE);
    g_signal_connect_after(app.notebook, "switch-page", G_CALLBACK(on_switch_page), NULL);
    gtk_box_pack_start(GTK_BOX(editor), app.notebook, TRUE, TRUE, 0);
    gtk_paned_pack1(GTK_PANED(app.editor_paned), editor, TRUE, FALSE);
    gtk_paned_pack2(GTK_PANED(workspace_paned), app.editor_paned, TRUE, FALSE);
    gtk_paned_set_position(GTK_PANED(workspace_paned), 260);
    gtk_box_pack_start(GTK_BOX(content), workspace_paned, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(vbox), content, TRUE, TRUE, 0);

    /* Status bar */
    GtkWidget *status = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_style_context_add_class(gtk_widget_get_style_context(status), "devedit-status");
    app.pos_label = gtk_label_new("");
    gtk_style_context_add_class(gtk_widget_get_style_context(app.pos_label), "pos");
    app.enc_label = gtk_label_new("");
    app.nl_label = gtk_label_new("");
    app.indent_label = gtk_label_new("");
    app.ins_label = gtk_label_new("");
    app.lang_label = gtk_label_new("");
    app.ins_control = gtk_event_box_new();
    gtk_event_box_set_visible_window(GTK_EVENT_BOX(app.ins_control), TRUE);
    devedit_appearance_add_class(app.ins_control, "devedit-status-control");
    gtk_container_add(GTK_CONTAINER(app.ins_control), app.ins_label);
    gtk_widget_set_tooltip_text(app.ins_control, "Click to toggle insert/overwrite");
    gtk_widget_set_can_focus(app.ins_control, TRUE);
    gtk_widget_set_focus_on_click(app.ins_control, TRUE);
    atk_object_set_name(gtk_widget_get_accessible(app.ins_control), "Toggle insert or overwrite mode");
    g_signal_connect(app.ins_control, "button-press-event", G_CALLBACK(on_ins_clicked), NULL);
    g_signal_connect(app.ins_control, "key-press-event", G_CALLBACK(on_ins_key_press), NULL);
    GtkWidget *pos_ev = gtk_event_box_new();
    gtk_event_box_set_visible_window(GTK_EVENT_BOX(pos_ev), TRUE);
    devedit_appearance_add_class(pos_ev, "devedit-status-control");
    gtk_container_add(GTK_CONTAINER(pos_ev), app.pos_label);
    gtk_widget_set_tooltip_text(pos_ev, "Click to go to line");
    gtk_widget_set_can_focus(pos_ev, TRUE);
    gtk_widget_set_focus_on_click(pos_ev, TRUE);
    atk_object_set_name(gtk_widget_get_accessible(pos_ev), "Go to line and column");
    g_signal_connect(pos_ev, "button-press-event", G_CALLBACK(on_pos_clicked), NULL);
    g_signal_connect(pos_ev, "key-press-event", G_CALLBACK(on_pos_key_press), NULL);
    app.position_control = pos_ev;
    gtk_box_pack_start(GTK_BOX(status), app.position_control, FALSE, FALSE, 0);
    app.indent_control = status_control(app.indent_label, STATUS_INDENT,
        "Indentation");
    app.encoding_control = status_control(app.enc_label, STATUS_ENCODING,
        "File encoding");
    app.newline_control = status_control(app.nl_label, STATUS_NEWLINE,
        "Line endings");
    app.language_control = status_control(app.lang_label, STATUS_LANGUAGE,
        "Syntax language");
    gtk_box_pack_start(GTK_BOX(status), app.indent_control, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(status), app.encoding_control, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(status), app.newline_control, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(status), app.ins_control, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(status), app.language_control, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(vbox), status, FALSE, FALSE, 0);

    g_signal_connect(app.window, "key-press-event", G_CALLBACK(on_key_press), NULL);
    g_signal_connect(app.window, "set-focus", G_CALLBACK(on_window_focus), NULL);
    g_signal_connect(app.window, "delete-event", G_CALLBACK(on_delete_event), NULL);
    g_signal_connect(app.window, "destroy", G_CALLBACK(on_window_destroy), NULL);
    gtk_drag_dest_set(app.window, GTK_DEST_DEFAULT_ALL, NULL, 0, GDK_ACTION_COPY);
    gtk_drag_dest_add_uri_targets(app.window);
    g_signal_connect(app.window, "drag-data-received",
                     G_CALLBACK(on_drag_data_received), NULL);
}

/* -------------------------------- main ----------------------------- */

static void print_help(void)
{
    g_print(
        "DevEdit \u2014 safety-first, zero-telemetry text editor\n\n"
        "Usage: devedit [OPTION] [FILE...]\n\n"
        "Options:\n"
        "  --selftest    Run headless I/O self-tests and exit\n"
        "  --smoke-test  Build the window and verify its structure, then exit\n"
        "  --version     Print version and exit\n"
        "  --help        Show this help and exit\n\n"
        "Files listed on the command line are opened in tabs on startup.\n");
}

static GtkWidget *find_widget_of_type(GtkWidget *root, GType type)
{
    if (root == NULL) return NULL;
    if (G_TYPE_CHECK_INSTANCE_TYPE(root, type)) return root;
    if (!GTK_IS_CONTAINER(root)) return NULL;
    GList *children = gtk_container_get_children(GTK_CONTAINER(root));
    GtkWidget *found = NULL;
    for (GList *l = children; l != NULL; l = l->next) {
        found = find_widget_of_type(l->data, type);
        if (found != NULL) break;
    }
    g_list_free(children);
    return found;
}

static guint count_widgets_of_type(GtkWidget *root, GType type)
{
    if (root == NULL) return 0;
    guint n = G_TYPE_CHECK_INSTANCE_TYPE(root, type) ? 1 : 0;
    if (!GTK_IS_CONTAINER(root)) return n;
    GList *children = gtk_container_get_children(GTK_CONTAINER(root));
    for (GList *l = children; l != NULL; l = l->next)
        n += count_widgets_of_type(l->data, type);
    g_list_free(children);
    return n;
}

static GtkWidget *find_label_text(GtkWidget *root, const gchar *text)
{
    if (root == NULL) return NULL;
    if (GTK_IS_LABEL(root) &&
        g_strcmp0(gtk_label_get_text(GTK_LABEL(root)), text) == 0)
        return root;
    if (!GTK_IS_CONTAINER(root)) return NULL;
    GList *children = gtk_container_get_children(GTK_CONTAINER(root));
    GtkWidget *found = NULL;
    for (GList *l = children; l != NULL && found == NULL; l = l->next)
        found = find_label_text(l->data, text);
    g_list_free(children);
    return found;
}

static GtkWidget *find_widget_tooltip(GtkWidget *root, const gchar *tooltip)
{
    if (root == NULL) return NULL;
    const gchar *current = gtk_widget_get_tooltip_text(root);
    if (g_strcmp0(current, tooltip) == 0) return root;
    if (!GTK_IS_CONTAINER(root)) return NULL;
    GList *children = gtk_container_get_children(GTK_CONTAINER(root));
    GtkWidget *found = NULL;
    for (GList *l = children; l != NULL && found == NULL; l = l->next)
        found = find_widget_tooltip(l->data, tooltip);
    g_list_free(children);
    return found;
}

static gint run_smoke_test(void)
{
    gint failures = 0;
#define SMOKE_CHECK(cond, msg) G_STMT_START { \
    if (!(cond)) { g_printerr("  [SMOKE-FAIL] %s\n", msg); failures++; } \
} G_STMT_END

    SMOKE_CHECK(app.window != NULL, "main window exists");
    SMOKE_CHECK(app.notebook != NULL, "notebook exists");
    SMOKE_CHECK(app.search_bar != NULL, "search bar exists");
    SMOKE_CHECK(g_strcmp0(atk_object_get_name(
                    gtk_widget_get_accessible(app.search_entry)),
                    "Find in document") == 0,
                "find entry has a descriptive accessible name");
    SMOKE_CHECK(g_strcmp0(atk_object_get_name(
                    gtk_widget_get_accessible(app.replace_entry)),
                    "Replace with") == 0,
                "replace entry has a descriptive accessible name");
    SMOKE_CHECK(app.minimap_item != NULL, "View menu has a minimap visibility toggle");
    Doc *smoke_doc = current_doc();
    SMOKE_CHECK(smoke_doc != NULL && smoke_doc->minimap != NULL,
                "editor minimap widget exists");
    if (smoke_doc != NULL && smoke_doc->minimap != NULL)
        SMOKE_CHECK(gtk_widget_get_visible(smoke_doc->minimap) == prefs.minimap,
                    "editor minimap visibility matches the saved preference");
    if (app.minimap_item != NULL) {
        gboolean original_minimap = prefs.minimap;
        gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(app.minimap_item),
                                       !original_minimap);
        gboolean all_docs_toggled = prefs.minimap == !original_minimap;
        for (GList *l = all_docs; l != NULL; l = l->next) {
            Doc *d = l->data;
            if (d->minimap != NULL &&
                gtk_widget_get_visible(d->minimap) != !original_minimap)
                all_docs_toggled = FALSE;
        }
        gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(app.minimap_item),
                                       original_minimap);
        SMOKE_CHECK(all_docs_toggled,
                    "View menu toggles minimaps across all open documents");
    }
    const struct { const gchar *tooltip; const gchar *name; } search_controls[] = {
        { "Case sensitive", "Case sensitive" },
        { "Whole word", "Whole word" },
        { "Regular expression", "Regular expression" },
        { "Wrap around", "Wrap around" },
        { "Previous (Shift+F3)", "Previous match" },
        { "Next (F3)", "Next match" },
        { "Replace current match", "Replace current match" },
        { "Replace all matches", "Replace all matches" },
        { "Close (Escape)", "Close search bar" }
    };
    for (guint i = 0; i < G_N_ELEMENTS(search_controls); i++) {
        GtkWidget *control = find_widget_tooltip(
            app.search_bar, search_controls[i].tooltip);
        SMOKE_CHECK(control != NULL &&
                    g_strcmp0(atk_object_get_name(gtk_widget_get_accessible(
                        control)), search_controls[i].name) == 0,
                    "search bar control has a descriptive accessible name");
    }
    const struct { const gchar *tooltip; const gchar *name; } workspace_search_controls[] = {
        { "Search file names and contents in the open workspace", "Search workspace files" },
        { "Text to insert for each match", "Replace with text" },
        { "Replace all matches in workspace files (open documents are skipped)",
          "Replace all matches in workspace files" },
        { "Match case", "Match case" },
        { "Regular expression", "Use regular expressions" },
        { "Search the open workspace", "Search workspace" },
        { "Select a result to open its file", "Workspace search results" }
    };
    for (guint i = 0; i < G_N_ELEMENTS(workspace_search_controls); i++) {
        GtkWidget *control = find_widget_tooltip(
            app.project_search, workspace_search_controls[i].tooltip);
        SMOKE_CHECK(control != NULL &&
                    g_strcmp0(atk_object_get_name(gtk_widget_get_accessible(
                        control)), workspace_search_controls[i].name) == 0,
                    "workspace search control has a descriptive accessible name");
    }
    SMOKE_CHECK(app.save_btn != NULL, "save button exists");
    SMOKE_CHECK(app.pos_label != NULL && app.lang_label != NULL,
                "status bar labels exist");
    GtkWidget *status_a11y_controls[] = {
        app.position_control, app.indent_control, app.encoding_control,
        app.newline_control, app.ins_control, app.language_control
    };
    for (guint i = 0; i < G_N_ELEMENTS(status_a11y_controls); i++) {
        GtkWidget *control = status_a11y_controls[i];
        const gchar *description = control != NULL
            ? atk_object_get_description(gtk_widget_get_accessible(control)) : NULL;
        SMOKE_CHECK(description != NULL && *description != '\0',
                    "status control exposes its current value to assistive technology");
    }
    if (current_doc() != NULL && app.position_control != NULL) {
        update_position_label(current_doc());
        SMOKE_CHECK(g_strcmp0(
            atk_object_get_description(gtk_widget_get_accessible(app.position_control)),
            gtk_label_get_text(GTK_LABEL(app.pos_label))) == 0,
            "cursor-position accessible description tracks the live label");
    }
    if (app.ins_control != NULL && current_doc() != NULL &&
        current_doc()->view != NULL) {
        Doc *status_doc = current_doc();
        gboolean was_editable =
            gtk_text_view_get_editable(GTK_TEXT_VIEW(status_doc->view));
        gtk_text_view_set_editable(GTK_TEXT_VIEW(status_doc->view), FALSE);
        refresh_ui();
        SMOKE_CHECK(!gtk_widget_get_sensitive(app.ins_control),
                    "insert mode control is disabled for read-only documents");
        gtk_text_view_set_editable(GTK_TEXT_VIEW(status_doc->view), was_editable);
        refresh_ui();
    }
    if (current_doc() != NULL) {
        Doc *status_doc = current_doc();
        gboolean was_busy = status_doc->io_busy;
        status_doc->io_busy = TRUE;
        refresh_ui();
        GtkWidget *busy_controls[] = {
            app.position_control, app.ins_control, app.indent_control,
            app.encoding_control, app.newline_control, app.language_control
        };
        for (guint i = 0; i < G_N_ELEMENTS(busy_controls); i++)
            SMOKE_CHECK(busy_controls[i] == NULL ||
                        !gtk_widget_get_sensitive(busy_controls[i]),
                        "status controls are disabled during document I/O");
        status_doc->io_busy = was_busy;
        refresh_ui();
    }
    GtkWidget *explorer_widget = workspace_explorer_widget(app.explorer);
    GtkWidget *open_workspace_button = find_widget_tooltip(
        explorer_widget, "Open workspace folder");
    GtkWidget *refresh_workspace_button = find_widget_tooltip(
        explorer_widget, "Refresh Explorer");
    GtkWidget *hidden_files_button = find_widget_tooltip(
        explorer_widget, "Show hidden files");
    SMOKE_CHECK(open_workspace_button != NULL &&
                g_strcmp0(atk_object_get_name(gtk_widget_get_accessible(
                    open_workspace_button)), "Open workspace folder") == 0,
                "Explorer open-folder button has an accessible name");
    SMOKE_CHECK(refresh_workspace_button != NULL &&
                g_strcmp0(atk_object_get_name(gtk_widget_get_accessible(
                    refresh_workspace_button)), "Refresh Explorer") == 0,
                "Explorer refresh button has an accessible name");
    SMOKE_CHECK(hidden_files_button != NULL &&
                g_strcmp0(atk_object_get_name(gtk_widget_get_accessible(
                    hidden_files_button)), "Toggle hidden files") == 0,
                "Explorer hidden-files toggle has an accessible name");
    GtkWidget *language_control = find_widget_tooltip(app.window, "Syntax language");
    SMOKE_CHECK(language_control != NULL && gtk_widget_get_can_focus(language_control),
                "syntax language status control is keyboard focusable");
    if (language_control != NULL)
        SMOKE_CHECK(gtk_widget_get_accessible(language_control) != NULL &&
                    g_strcmp0(atk_object_get_name(
                        gtk_widget_get_accessible(language_control)), "Syntax language") == 0,
                    "syntax language status control has an accessible name");
    GtkWidget *position_control = find_widget_tooltip(app.window, "Click to go to line");
    GtkWidget *insert_control = find_widget_tooltip(app.window, "Click to toggle insert/overwrite");
    SMOKE_CHECK(position_control != NULL && gtk_widget_get_can_focus(position_control),
                "cursor position status control is keyboard focusable");
    SMOKE_CHECK(insert_control != NULL && gtk_widget_get_can_focus(insert_control),
                "insert mode status control is keyboard focusable");

    if (workspace_explorer_get_root(app.explorer) == NULL) {
        GtkWidget *explorer = workspace_explorer_widget(app.explorer);
        SMOKE_CHECK(find_label_text(explorer, "No workspace open") != NULL,
                    "empty workspace has a clear heading");
        SMOKE_CHECK(find_label_text(explorer,
                    "Open a folder to browse files and work across your project.") != NULL,
                    "empty workspace explains how to get started");
        SMOKE_CHECK(find_label_text(explorer, "Open Folder") != NULL,
                    "empty workspace provides an open-folder action");
    }

    GtkWidget *menubar = find_widget_of_type(app.window, GTK_TYPE_MENU_BAR);
    SMOKE_CHECK(menubar != NULL, "menu bar exists");
    if (menubar != NULL) {
        GList *menus = gtk_container_get_children(GTK_CONTAINER(menubar));
        SMOKE_CHECK(g_list_length(menus) == 5, "five top-level menus");
        for (GList *l = menus; l != NULL; l = l->next) {
            GtkWidget *sub = gtk_menu_item_get_submenu(GTK_MENU_ITEM(l->data));
            gboolean populated = FALSE;
            if (sub != NULL) {
                GList *items = gtk_container_get_children(GTK_CONTAINER(sub));
                populated = items != NULL;
                g_list_free(items);
            }
            SMOKE_CHECK(populated, "each menu has items");
        }
        g_list_free(menus);
    }

    guint buttons = count_widgets_of_type(app.window, GTK_TYPE_BUTTON);
    SMOKE_CHECK(buttons >= 5, "header and tab buttons present");

    SMOKE_CHECK(count_widgets_of_type(app.window, GTK_TYPE_DRAWING_AREA) >= 1,
                "minimap strip present");

    on_split(NULL, NULL);
    SMOKE_CHECK(app.split_view != NULL && app.split_minimap != NULL,
                "split view has its own minimap");
    close_split();
    SMOKE_CHECK(app.split_view == NULL && app.split_minimap == NULL,
                "split view closes cleanly");

    SMOKE_CHECK(gtk_notebook_get_n_pages(GTK_NOTEBOOK(app.notebook)) >= 1,
                "at least one document tab");

    GtkSourceStyleSchemeManager *sm = gtk_source_style_scheme_manager_get_default();
    for (gint i = 0; i < N_THEMES; i++) {
        GtkSourceStyleScheme *sc =
            gtk_source_style_scheme_manager_get_scheme(sm, themes[i].scheme);
        SMOKE_CHECK(sc != NULL, themes[i].name);
        if (sc == NULL) continue;
        SMOKE_CHECK(gtk_source_style_scheme_get_style(sc, "text") != NULL &&
                    gtk_source_style_scheme_get_style(sc, "current-line") != NULL &&
                    gtk_source_style_scheme_get_style(sc, "line-numbers") != NULL &&
                    gtk_source_style_scheme_get_style(sc, "selection") != NULL,
                    "theme defines canvas styles");
        g_autofree gchar *xmlname = g_strdup_printf("%s.xml", themes[i].scheme);
        g_autofree gchar *xmlpath = g_build_filename(DEEDIT_STYLES_DIR, xmlname, NULL);
        g_autofree gchar *xml = NULL;
        SMOKE_CHECK(g_file_get_contents(xmlpath, &xml, NULL, NULL),
                    "scheme xml readable");
        if (xml == NULL) continue;
        const gchar *text_style = strstr(xml, "name=\"text\"");
        const gchar *background = text_style != NULL
            ? strstr(text_style, "background=\"") : NULL;
        gboolean match = FALSE;
        if (background != NULL) {
            const gchar *v = background + strlen("background=\"");
            const gchar *end = strchr(v, '"');
            match = end != NULL && (gsize)(end - v) == strlen(themes[i].bg) &&
                    g_ascii_strncasecmp(v, themes[i].bg, end - v) == 0;
        }
        SMOKE_CHECK(match, "editor canvas matches chrome background");
    }

#undef SMOKE_CHECK
    if (failures == 0) g_print("gui-smoke: all checks passed\n");
    return failures == 0 ? 0 : 1;
}

int main(int argc, char **argv)
{
    mode_t um = umask(0);
    umask(um);
    g_default_mode = (guint32)(0666 & ~um);

    gboolean smoke = FALSE;
    for (int i = 1; i < argc; i++) {
        if (g_strcmp0(argv[i], "--selftest") == 0)
            return run_selftests();
        if (g_strcmp0(argv[i], "--version") == 0) {
            g_print("DevEdit 0.8.0\n");
            return 0;
        }
        if (g_strcmp0(argv[i], "--help") == 0) {
            print_help();
            return 0;
        }
        if (g_strcmp0(argv[i], "--smoke-test") == 0) {
            smoke = TRUE;
            recovery_enabled = FALSE;
            rainbow_enabled = FALSE;
        }
    }

    prefs_load();
    if (smoke) {
        if (!gtk_init_check(&argc, &argv)) return 77;
    } else {
        gtk_init(&argc, &argv);
    }
    gtk_source_style_scheme_manager_append_search_path(
        gtk_source_style_scheme_manager_get_default(), DEEDIT_STYLES_DIR);
    g_set_application_name("DevEdit");
    g_set_prgname("devedit");
    build_ui();
    auto_save_update();
    if (workspace_root != NULL) {
        g_autofree gchar *saved_root = g_strdup(workspace_root);
        workspace_explorer_set_root(app.explorer, saved_root);
    }
    apply_theme();
    refresh_ui();
    if (smoke) {
        if (gtk_notebook_get_n_pages(GTK_NOTEBOOK(app.notebook)) == 0)
            new_untitled();
        return run_smoke_test();
    }
    gtk_widget_show_all(app.window);
    gtk_widget_hide(app.search_bar);
    gtk_widget_hide(app.warn_bar);

    gboolean opened_any = FALSE;
    for (int i = 1; i < argc; i++) {
        if (argv[i][0] == '-' && argv[i][1] == '-') continue;
        open_file_flow(argv[i], 0);
        opened_any = TRUE;
    }
    if (!opened_any && session_count > 0) {
        for (gint i = 0; i < session_count; i++) {
            open_file_flow(session_paths[i], session_lines[i]);
            Doc *d = find_doc_by_path(session_paths[i]);
            if (d == NULL) continue;
            d->pinned = (session_flags[i] & SESSION_PIN) != 0;
            d->read_only = (session_flags[i] & SESSION_READONLY) != 0;
            update_tab_label(d);
            if (!d->io_busy)
                gtk_text_view_set_editable(GTK_TEXT_VIEW(d->view), !d->read_only);
        }
    }
    if (!smoke) recovery_startup();
    if (gtk_notebook_get_n_pages(GTK_NOTEBOOK(app.notebook)) == 0)
        new_untitled();

    gtk_main();
    g_clear_pointer(&saving_docs, g_ptr_array_unref);
    if (index_cancel != NULL) g_cancellable_cancel(index_cancel);
    g_clear_object(&index_cancel);
    g_clear_pointer(&workspace_files, g_ptr_array_unref);
    g_clear_pointer(&qopen_files, g_ptr_array_unref);
    workspace_explorer_free(app.explorer);
    g_clear_pointer(&workspace_root, g_free);
    return 0;
}
