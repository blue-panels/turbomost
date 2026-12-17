/* turbomost: replies prepared outside, as by turbomost ctl draft, for the composer. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

#include <glib/gstdio.h>

#include "lib/global.h"

#include "drafts.h"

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

char *
drafts_path (const char *host, const char *channel_id, const char *root_id)
{
    g_autofree char *server = drafts_server_dir (host);
    g_autofree char *name = root_id != NULL && *root_id != '\0' ? g_strdup_printf ("%s_%s.md", channel_id, root_id)
                                                                : g_strdup_printf ("%s.md", channel_id);

    // The IDs are of letters and digits: nothing in them leads out of the directory.
    g_strcanon (name, "abcdefghijklmnopqrstuvwxyz0123456789_.", '_');
    return g_build_filename (g_get_user_data_dir (), "turbomost", "drafts", server, name, (char *) NULL);
}

/* --------------------------------------------------------------------------------------------- */

/* Readable by the user alone, whole or not at all: written beside it and put in its place */
gboolean
drafts_put (const char *host, const char *channel_id, const char *root_id, const char *text)
{
    g_autofree char *path = drafts_path (host, channel_id, root_id);
    g_autofree char *dir = g_path_get_dirname (path);
    g_autofree char *temp = g_strconcat (path, ".XXXXXX", (char *) NULL);
    const gsize len = strlen (text);
    gsize done = 0;
    int fd;

    if (g_mkdir_with_parents (dir, 0700) != 0)
        return FALSE;
    fd = g_mkstemp_full (temp, O_WRONLY | O_CLOEXEC, 0600);
    if (fd < 0)
        return FALSE;
    while (done < len)
    {
        const ssize_t n = write (fd, text + done, len - done);

        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        done += (gsize) n;
    }
    {
        const gboolean written = done == len && fsync (fd) == 0;
        const gboolean closed = close (fd) == 0;

        if (!written || !closed || g_rename (temp, path) != 0)
        {
            (void) g_unlink (temp);
            return FALSE;
        }
    }
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

char *
drafts_peek (const char *host, const char *channel_id, const char *root_id)
{
    g_autofree char *path = drafts_path (host, channel_id, root_id);
    char *text = NULL;

    if (!g_file_get_contents (path, &text, NULL, NULL))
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
    g_autofree char *path = drafts_path (host, channel_id, root_id);

    (void) g_unlink (path);
}

/* --------------------------------------------------------------------------------------------- */

char *
drafts_take (const char *host, const char *channel_id, const char *root_id)
{
    g_autofree char *path = drafts_path (host, channel_id, root_id);
    g_autofree char *taken = g_strdup_printf ("%s.taken.%d", path, (int) getpid ());
    char *text = NULL;

    // Moved aside first: this very one is read, and a new one put meanwhile stays.
    if (g_rename (path, taken) != 0)
        return NULL;
    if (!g_file_get_contents (taken, &text, NULL, NULL) || !g_utf8_validate (text, -1, NULL))
        g_clear_pointer (&text, g_free);
    (void) g_unlink (taken);
    return text;
}
