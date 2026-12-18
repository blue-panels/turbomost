/* turbomost: replies prepared outside, as by turbomost ctl draft, for the composer. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/file.h>

#include <glib/gstdio.h>

#include "lib/global.h"

#include "drafts.h"

/* A reply is a directory of its own, its text in text.md and its files in files/0/NAME, files/1/NAME
   and on. A new one is made beside it and put in its place, and it is taken by moving it aside: the
   text and the files of one reply go together, never with those of another. */

#define DRAFTS_TEXT "text.md"

/* --------------------------------------------------------------------------------------------- */

/* The server as a name of a directory: https://chat.example.com/mm is chat.example.com_mm */
static char *
drafts_server_dir (const char *host)
{
    const char *start = strstr (host, "://");
    char *name = g_strdup (start != NULL ? start + 3 : host);

    g_strcanon (name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-", '_');
    return name;
}

/* --------------------------------------------------------------------------------------------- */

/* The directory of the reply for a channel, or for a thread of it */
static char *
drafts_dir (const char *host, const char *channel_id, const char *root_id)
{
    g_autofree char *server = drafts_server_dir (host);
    g_autofree char *name = root_id != NULL && *root_id != '\0' ? g_strdup_printf ("%s_%s", channel_id, root_id)
                                                                : g_strdup (channel_id);

    // The IDs are of letters and digits: nothing in them leads out of the directory.
    g_strcanon (name, "abcdefghijklmnopqrstuvwxyz0123456789_", '_');
    return g_build_filename (g_get_user_data_dir (), "turbomost", "drafts", server, name, (char *) NULL);
}

/* --------------------------------------------------------------------------------------------- */

/* The file of a reply as turbomost wrote it before replies had files: DIR.md */
static char *
drafts_legacy (const char *host, const char *channel_id, const char *root_id)
{
    g_autofree char *dir = drafts_dir (host, channel_id, root_id);

    return g_strconcat (dir, ".md", (char *) NULL);
}

/* --------------------------------------------------------------------------------------------- */

/* A directory with what is in it; a link is taken away itself, what it leads to stays */
static void
drafts_remove_tree (const char *dir)
{
    GStatBuf st;
    g_autoptr (GDir) handle = NULL;
    const char *name;

    if (g_lstat (dir, &st) != 0)
        return;
    if (!S_ISDIR (st.st_mode))
    {
        (void) g_unlink (dir);
        return;
    }
    handle = g_dir_open (dir, 0, NULL);
    while (handle != NULL && (name = g_dir_read_name (handle)) != NULL)
    {
        g_autofree char *path = g_build_filename (dir, name, (char *) NULL);

        drafts_remove_tree (path);
    }
    (void) g_rmdir (dir);
}

/* --------------------------------------------------------------------------------------------- */

/* Readable by the user alone, whole or not at all: written beside it and put in its place */
static gboolean
drafts_write (const char *path, const char *data, gsize len, GError **error)
{
    // A short name beside it: a name as long as a file may have has no room for more.
    g_autofree char *dir = g_path_get_dirname (path);
    g_autofree char *temp = g_build_filename (dir, ".new.XXXXXX", (char *) NULL);
    gsize done = 0;
    int fd = g_mkstemp_full (temp, O_WRONLY | O_CLOEXEC, 0600);

    if (fd < 0)
    {
        g_set_error (error, G_FILE_ERROR, g_file_error_from_errno (errno), "%s: %s", path, g_strerror (errno));
        return FALSE;
    }
    while (done < len)
    {
        const ssize_t n = write (fd, data + done, len - done);

        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        done += (gsize) n;
    }
    {
        const gboolean written = done == len && fsync (fd) == 0;
        const int err = errno;
        const gboolean closed = close (fd) == 0;

        if (!written || !closed || g_rename (temp, path) != 0)
        {
            g_set_error (error, G_FILE_ERROR, g_file_error_from_errno (written && closed ? errno : err), "%s: %s",
                         path, g_strerror (written && closed ? errno : err));
            (void) g_unlink (temp);
            return FALSE;
        }
    }
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

static gint
drafts_slot_order (gconstpointer a, gconstpointer b)
{
    const guint64 x = g_ascii_strtoull (*(const char *const *) a, NULL, 10);
    const guint64 y = g_ascii_strtoull (*(const char *const *) b, NULL, 10);

    return x < y ? -1 : x > y;
}

/* --------------------------------------------------------------------------------------------- */

/* Whether @path is of @kind itself, not by a link */
static gboolean
drafts_is (const char *path, gboolean dir)
{
    GStatBuf st;

    return g_lstat (path, &st) == 0 && (dir ? S_ISDIR (st.st_mode) : S_ISREG (st.st_mode));
}

/* --------------------------------------------------------------------------------------------- */

/* The files of a reply in @dir, files/0/NAME and on, in their order; NULL for none. One slot that
   cannot be read does not hide the others, and sets @incomplete; a link is not followed. */
static GPtrArray *
drafts_files_in (const char *dir, gboolean *incomplete)
{
    g_autofree char *all = g_build_filename (dir, "files", (char *) NULL);
    g_autoptr (GDir) handle = NULL;
    g_autoptr (GPtrArray) slots = g_ptr_array_new_with_free_func (g_free);
    GPtrArray *files = g_ptr_array_new_with_free_func (g_free);
    const char *name;

    *incomplete = FALSE;
    if (drafts_is (all, TRUE))
        handle = g_dir_open (all, 0, NULL);
    // There and not read, or there as something else
    if (handle == NULL && g_file_test (all, G_FILE_TEST_EXISTS | G_FILE_TEST_IS_SYMLINK))
        *incomplete = TRUE;
    while (handle != NULL && (name = g_dir_read_name (handle)) != NULL)
        if (*name != '\0' && strspn (name, "0123456789") == strlen (name))
            g_ptr_array_add (slots, g_strdup (name));
        else
            *incomplete = TRUE;
    g_ptr_array_sort (slots, drafts_slot_order);
    for (guint i = 0; i < slots->len; i++)
    {
        g_autofree char *slot = g_build_filename (all, g_ptr_array_index (slots, i), (char *) NULL);
        g_autoptr (GDir) inside = drafts_is (slot, TRUE) ? g_dir_open (slot, 0, NULL) : NULL;
        const char *file = inside != NULL ? g_dir_read_name (inside) : NULL;
        g_autofree char *path = file != NULL ? g_build_filename (slot, file, (char *) NULL) : NULL;

        if (path != NULL && drafts_is (path, FALSE))
            g_ptr_array_add (files, g_steal_pointer (&path));
        // An empty slot has nothing to keep; one with something else in it stays, as one that
        // could not be opened.
        else if (file != NULL || !drafts_is (slot, TRUE) || inside == NULL)
            *incomplete = TRUE;
    }
    if (files->len == 0)
        g_clear_pointer (&files, g_ptr_array_unref);
    return files;
}

/* --------------------------------------------------------------------------------------------- */

/* One taken, read: its text and the files in @files go, one by one; what was not read, as a file
   of a slot that could not be listed, stays, and with it the directories it is in. */
static void
drafts_taken_done (const char *taken, const GPtrArray *files)
{
    g_autofree char *text = g_build_filename (taken, DRAFTS_TEXT, (char *) NULL);
    g_autofree char *all = g_build_filename (taken, "files", (char *) NULL);

    for (guint i = 0; files != NULL && i < files->len; i++)
    {
        const char *file = g_ptr_array_index ((GPtrArray *) files, i);
        g_autofree char *slot = g_path_get_dirname (file);

        (void) g_unlink (file);
        (void) g_rmdir (slot);
    }
    // Slots left empty go too; one with a file in it does not, nor what a link leads to.
    {
        g_autoptr (GDir) handle = drafts_is (all, TRUE) ? g_dir_open (all, 0, NULL) : NULL;
        const char *name;

        while (handle != NULL && (name = g_dir_read_name (handle)) != NULL)
        {
            g_autofree char *slot = g_build_filename (all, name, (char *) NULL);

            (void) g_rmdir (slot);
        }
    }
    (void) g_unlink (text);
    (void) g_rmdir (all);
    (void) g_rmdir (taken);
}

/* --------------------------------------------------------------------------------------------- */

/* One at a time puts or takes the replies of a server: its lock, -1 if there is none to have */
static int
drafts_lock (const char *dir)
{
    g_autofree char *parent = g_path_get_dirname (dir);
    g_autofree char *path = g_build_filename (parent, ".lock", (char *) NULL);
    int fd;

    if (g_mkdir_with_parents (parent, 0700) != 0)
        return -1;
    fd = open (path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    while (fd >= 0 && flock (fd, LOCK_EX) != 0)
        if (errno != EINTR)
        {
            close (fd);
            fd = -1;
        }
    return fd;
}

/* --------------------------------------------------------------------------------------------- */
/*** public functions ****************************************************************************/
/* --------------------------------------------------------------------------------------------- */

char *
drafts_path (const char *host, const char *channel_id, const char *root_id)
{
    g_autofree char *dir = drafts_dir (host, channel_id, root_id);

    return g_build_filename (dir, DRAFTS_TEXT, (char *) NULL);
}

/* --------------------------------------------------------------------------------------------- */

/* A reply made whole beside its place, with no lock held: the directory, NULL with @error */
static char *
drafts_make (const char *dir, const char *text, const GPtrArray *files, GError **error)
{
    g_autofree char *parent = g_path_get_dirname (dir);
    g_autofree char *temp = g_strconcat (dir, ".new.XXXXXX", (char *) NULL);
    g_autofree char *text_path = NULL;

    if (g_mkdir_with_parents (parent, 0700) != 0 || g_mkdtemp_full (temp, 0700) == NULL)
    {
        g_set_error (error, G_FILE_ERROR, g_file_error_from_errno (errno), "%s: %s", parent, g_strerror (errno));
        return NULL;
    }
    text_path = g_build_filename (temp, DRAFTS_TEXT, (char *) NULL);
    if (!drafts_write (text_path, text, strlen (text), error))
    {
        drafts_remove_tree (temp);
        return NULL;
    }
    // Each in a directory of its own: two of one name stay two, in their order.
    for (guint i = 0; files != NULL && i < files->len; i++)
    {
        const post_file_t *file = g_ptr_array_index ((GPtrArray *) files, i);
        g_autofree char *number = g_strdup_printf ("%u", i);
        g_autofree char *slot = g_build_filename (temp, "files", number, (char *) NULL);
        g_autofree char *name = g_path_get_basename (file->name);
        g_autofree char *copy = g_build_filename (slot, name, (char *) NULL);
        gsize len = 0;
        const char *data = file->data != NULL ? g_bytes_get_data (file->data, &len) : "";

        if (g_mkdir_with_parents (slot, 0700) != 0)
        {
            g_set_error (error, G_FILE_ERROR, g_file_error_from_errno (errno), "%s: %s", slot, g_strerror (errno));
            drafts_remove_tree (temp);
            return NULL;
        }
        if (!drafts_write (copy, data, len, error))
        {
            drafts_remove_tree (temp);
            return NULL;
        }
    }
    return g_steal_pointer (&temp);
}

/* --------------------------------------------------------------------------------------------- */

/* The reply made in @temp put in its place, under the lock */
static gboolean
drafts_place (const char *host, const char *channel_id, const char *root_id, const char *temp,
              gboolean replace, GError **error)
{
    g_autofree char *dir = drafts_dir (host, channel_id, root_id);
    g_autofree char *old = g_strdup_printf ("%s.old.%d", dir, (int) getpid ());
    gboolean had;

    // The one before aside, this one in its place, and the one before gone. Not to replace one,
    // it is put only where there is none: a directory is not renamed onto one with things in it.
    {
        g_autofree char *legacy = drafts_legacy (host, channel_id, root_id);

        if (!replace && g_file_test (legacy, G_FILE_TEST_EXISTS))
        {
            g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_EXIST, "%s: a reply is there already", legacy);
            drafts_remove_tree (temp);
            return FALSE;
        }
    }
    if (replace)
        drafts_remove_tree (old);
    had = replace && g_rename (dir, old) == 0;
    if (g_rename (temp, dir) != 0)
    {
        const int err = errno;

        g_set_error (error, G_FILE_ERROR, err == ENOTEMPTY || err == EEXIST ? G_FILE_ERROR_EXIST
                     : g_file_error_from_errno (err), "%s: %s", dir,
                     err == ENOTEMPTY || err == EEXIST ? "a reply is there already" : g_strerror (err));
        if (had)
            (void) g_rename (old, dir);
        drafts_remove_tree (temp);
        return FALSE;
    }
    if (had)
        drafts_remove_tree (old);
    // One of before replies had files would come back once this one is taken.
    {
        g_autofree char *legacy = drafts_legacy (host, channel_id, root_id);

        (void) g_unlink (legacy);
    }
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

char *
drafts_peek (const char *host, const char *channel_id, const char *root_id)
{
    g_autofree char *path = drafts_path (host, channel_id, root_id);
    g_autofree char *legacy = drafts_legacy (host, channel_id, root_id);
    char *text = NULL;

    // One written by turbomost before replies had files: CHANNEL.md, text alone
    if (!g_file_get_contents (path, &text, NULL, NULL) && !g_file_get_contents (legacy, &text, NULL, NULL))
        return NULL;
    // Text it is to be: what is not is not put in the composer.
    if (!g_utf8_validate (text, -1, NULL))
        g_clear_pointer (&text, g_free);
    return text;
}

/* --------------------------------------------------------------------------------------------- */

void
drafts_drop (const char *host, const char *channel_id, const char *root_id)
{
    g_autofree char *dir = drafts_dir (host, channel_id, root_id);
    g_autofree char *legacy = drafts_legacy (host, channel_id, root_id);
    const int lock = drafts_lock (dir);

    drafts_remove_tree (dir);
    (void) g_unlink (legacy);
    if (lock >= 0)
        close (lock);
}

/* --------------------------------------------------------------------------------------------- */

static char *
drafts_take_locked (const char *host, const char *channel_id, const char *root_id, GPtrArray **files,
                    char **kept)
{
    gboolean incomplete = FALSE;

    g_autofree char *dir = drafts_dir (host, channel_id, root_id);
    // Its own each time: files of one taken before that could not be read stay where they were told.
    g_autofree char *taken = g_strconcat (dir, ".taken.XXXXXX", (char *) NULL);
    g_autofree char *text_path = NULL;
    char *text = NULL;

    if (files != NULL)
        *files = NULL;
    if (kept != NULL)
        *kept = NULL;
    if (g_mkdtemp_full (taken, 0700) == NULL)
        return NULL;
    text_path = g_build_filename (taken, DRAFTS_TEXT, (char *) NULL);
    // Moved aside whole: this very one is read, with its own files, and a new one put meanwhile
    // stays.
    if (g_rename (dir, taken) != 0)
    {
        g_autofree char *legacy = drafts_legacy (host, channel_id, root_id);
        g_autofree char *aside = g_strconcat (taken, ".md", (char *) NULL);

        (void) g_rmdir (taken);
        // One of before, with no files, taken the same way
        if (g_rename (legacy, aside) != 0)
            return NULL;
        if (!g_file_get_contents (aside, &text, NULL, NULL) || !g_utf8_validate (text, -1, NULL))
            g_clear_pointer (&text, g_free);
        (void) g_unlink (aside);
        return text;
    }
    if (!g_file_get_contents (text_path, &text, NULL, NULL) || !g_utf8_validate (text, -1, NULL))
    {
        // Not read: it goes back, and is not lost; a new one put meanwhile stays in its place, and
        // this one waits beside it.
        g_autofree char *beside = g_strdup_printf ("%s.unread.%d", dir, (int) getpid ());

        g_clear_pointer (&text, g_free);
        if (g_rename (taken, dir) != 0)
            (void) g_rename (taken, beside);
        return NULL;
    }
    if (files != NULL)
        *files = drafts_files_in (taken, &incomplete);
    // Some could not be read: where they stay is told.
    if (incomplete && kept != NULL)
        *kept = g_strdup (taken);
    if (files == NULL || *files == NULL)
        drafts_taken_done (taken, NULL);
    return text;
}

/* --------------------------------------------------------------------------------------------- */

void
drafts_files_done (GPtrArray *files)
{
    g_autofree char *dir = NULL;

    if (files == NULL)
        return;
    // TAKEN/files/0/NAME: all are in the one taken
    if (files->len != 0)
    {
        g_autofree char *slot = g_path_get_dirname (g_ptr_array_index (files, 0));
        g_autofree char *all = g_path_get_dirname (slot);

        dir = g_path_get_dirname (all);
    }
    if (dir != NULL)
        drafts_taken_done (dir, files);
    g_ptr_array_unref (files);
}

/* --------------------------------------------------------------------------------------------- */

gboolean
drafts_put (const char *host, const char *channel_id, const char *root_id, const char *text,
            const GPtrArray *files, gboolean replace, GError **error)
{
    g_autofree char *dir = drafts_dir (host, channel_id, root_id);
    // Written before the lock is had: the composer does not wait for the files to be copied.
    g_autofree char *temp = drafts_make (dir, text, files, error);
    int lock;
    gboolean done;

    if (temp == NULL)
        return FALSE;
    lock = drafts_lock (dir);
    if (lock < 0)
    {
        g_set_error (error, G_FILE_ERROR, g_file_error_from_errno (errno), "%s: %s", dir, g_strerror (errno));
        drafts_remove_tree (temp);
        return FALSE;
    }
    done = drafts_place (host, channel_id, root_id, temp, replace, error);
    close (lock);
    return done;
}

/* --------------------------------------------------------------------------------------------- */

char *
drafts_take (const char *host, const char *channel_id, const char *root_id, GPtrArray **files, char **kept)
{
    g_autofree char *dir = drafts_dir (host, channel_id, root_id);
    const int lock = drafts_lock (dir);
    char *text;

    if (files != NULL)
        *files = NULL;
    if (kept != NULL)
        *kept = NULL;
    if (lock < 0)
        return NULL;
    text = drafts_take_locked (host, channel_id, root_id, files, kept);
    close (lock);
    return text;
}
