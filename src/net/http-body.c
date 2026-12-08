/*
   The http plugin: the body of a response.

   Copyright (C) 2026
   Ilia Maslakov <il.smind@gmail.com>

   Written by:
   Ilia Maslakov <il.smind@gmail.com>, 2026

   This file is part of bluerig.

   bluerig is free software: you can redistribute it
   and/or modify it under the terms of the GNU General Public License as
   published by the Free Software Foundation, either version 3 of the License,
   or (at your option) any later version.

   bluerig is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/** \file http-body.c
 *  \brief Source: the body of a response, in memory or in a file of its own
 *
 *  A small body stays in memory; a large one goes to a file in the cache of the user, which loses
 *  its name as soon as it is made: nobody else opens it, and it goes with the descriptor, even
 *  when the editor ends badly.
 */

#include <config.h>

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include <glib/gstdio.h>

#include "lib/global.h"

#include "http-body.h"

/*** global variables ****************************************************************************/

/*** file scope macro definitions ****************************************************************/

/*** file scope type declarations ****************************************************************/

/*** forward declarations (file scope functions) *************************************************/

/*** file scope variables ************************************************************************/

/* --------------------------------------------------------------------------------------------- */
/*** file scope functions ************************************************************************/
/* --------------------------------------------------------------------------------------------- */

static gboolean
http_body_io_error (GError **error, const char *what, int err)
{
    g_set_error (error, HTTP_BODY_ERROR, HTTP_BODY_ERROR_IO, "%s: %s", what, g_strerror (err));
    return FALSE;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
http_body_write_all (int fd, const guint8 *data, gsize len, GError **error)
{
    while (len != 0)
    {
        const ssize_t n = write (fd, data, len);

        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return http_body_io_error (error, "the file of the body", n < 0 ? errno : ENOSPC);
        data += n;
        len -= (gsize) n;
    }
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

/* The umask of the process, read and not set: umask () would change it for a moment, for every
   thread and every child started then */
static mode_t
http_body_umask (void)
{
    char *status = NULL;
    const char *line;
    mode_t mask = 022;

    if (g_file_get_contents ("/proc/self/status", &status, NULL, NULL)
        && (line = strstr (status, "\nUmask:")) != NULL)
        mask = (mode_t) strtoul (line + 7, NULL, 8) & 0777;
    g_free (status);
    return mask;
}

/* --------------------------------------------------------------------------------------------- */

/* A file of @dir without a name */
static int
http_body_file (const char *dir, GError **error)
{
    struct stat st;
    char *path;
    int fd;

    if (dir == NULL)
    {
        g_set_error_literal (error, HTTP_BODY_ERROR, HTTP_BODY_ERROR_IO,
                             "no directory for a large body");
        return -1;
    }
    if (g_mkdir_with_parents (dir, 0700) != 0)
    {
        http_body_io_error (error, dir, errno);
        return -1;
    }
    // the user's own directory, not a link to another
    if (lstat (dir, &st) != 0)
    {
        http_body_io_error (error, dir, errno);
        return -1;
    }
    if (!S_ISDIR (st.st_mode) || st.st_uid != getuid ())
    {
        http_body_io_error (error, dir, EPERM);
        return -1;
    }
    if ((st.st_mode & 0077) != 0 && chmod (dir, 0700) != 0)
    {
        http_body_io_error (error, dir, errno);
        return -1;
    }

    path = g_build_filename (dir, "body-XXXXXX", (char *) NULL);
    fd = g_mkstemp_full (path, O_RDWR | O_CLOEXEC, 0600);
    if (fd < 0)
        http_body_io_error (error, dir, errno);
    else
        (void) unlink (path);
    g_free (path);
    return fd;
}

/* --------------------------------------------------------------------------------------------- */
/*** public functions ****************************************************************************/
/* --------------------------------------------------------------------------------------------- */

GQuark
http_body_error_quark (void)
{
    return g_quark_from_static_string ("http-body-error-quark");
}

/* --------------------------------------------------------------------------------------------- */

http_body_kept_t *
http_body_kept_new (gint quota)
{
    http_body_kept_t *kept = g_new0 (http_body_kept_t, 1);

    kept->quota = quota;
    kept->refs = 1;
    return kept;
}

/* --------------------------------------------------------------------------------------------- */

void
http_body_kept_unref (http_body_kept_t *kept)
{
    if (kept != NULL && g_atomic_int_dec_and_test (&kept->refs))
        g_free (kept);
}

/* --------------------------------------------------------------------------------------------- */

http_body_t *
http_body_new (http_body_kept_t *kept)
{
    http_body_t *body = g_new0 (http_body_t, 1);

    body->mem = g_byte_array_new ();
    body->fd = -1;
    body->kept = kept;
    if (kept != NULL)
        g_atomic_int_inc (&kept->refs);
    return body;
}

/* --------------------------------------------------------------------------------------------- */

void
http_body_clear (http_body_t *body)
{
    if (body->kept != NULL && body->size != 0)
        (void) g_atomic_int_add (&body->kept->bytes, -(gint) body->size);
    body->size = 0;
    if (body->fd >= 0)
    {
        close (body->fd);
        body->fd = -1;
    }
    if (body->mem == NULL)
        body->mem = g_byte_array_new ();
    else
        g_byte_array_set_size (body->mem, 0);
}

/* --------------------------------------------------------------------------------------------- */

void
http_body_free (http_body_t *body)
{
    if (body == NULL)
        return;
    http_body_clear (body);
    g_byte_array_free (body->mem, TRUE);
    http_body_kept_unref (body->kept);
    g_free (body);
}

/* --------------------------------------------------------------------------------------------- */

gboolean
http_body_append (http_body_t *body, const void *data, gsize len, const char *dir, GError **error)
{
    if (len == 0)
        return TRUE;
    if (body->kept != NULL)
    {
        const gint before = g_atomic_int_add (&body->kept->bytes, (gint) len);

        if ((gint64) before + (gint64) len > (gint64) body->kept->quota)
        {
            (void) g_atomic_int_add (&body->kept->bytes, -(gint) len);
            g_set_error (error, HTTP_BODY_ERROR, HTTP_BODY_ERROR_LIMIT,
                         "the responses kept take more than %d MiB: release some",
                         body->kept->quota / (1024 * 1024));
            return FALSE;
        }
    }

    if (body->fd < 0 && body->size + len > HTTP_BODY_MEMORY_MAX)
    {
        const int fd = http_body_file (dir, error);

        if (fd < 0 || !http_body_write_all (fd, body->mem->data, body->mem->len, error))
        {
            if (fd >= 0)
                close (fd);
            if (body->kept != NULL)
                (void) g_atomic_int_add (&body->kept->bytes, -(gint) len);
            return FALSE;
        }
        body->fd = fd;
        g_byte_array_free (body->mem, TRUE);
        body->mem = NULL;
    }

    if (body->fd >= 0)
    {
        if (!http_body_write_all (body->fd, (const guint8 *) data, len, error))
        {
            if (body->kept != NULL)
                (void) g_atomic_int_add (&body->kept->bytes, -(gint) len);
            return FALSE;
        }
    }
    else
        g_byte_array_append (body->mem, (const guint8 *) data, (guint) len);
    body->size += len;
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

gboolean
http_body_save (const http_body_t *body, const char *path, gboolean overwrite, GError **error)
{
    char *dir, *target;
    guint8 *buf;
    gsize offset = 0;
    gboolean ok = TRUE;
    int fd;

    if (!g_path_is_absolute (path))
    {
        g_set_error (error, HTTP_BODY_ERROR, HTTP_BODY_ERROR_IO, "%s: not an absolute path", path);
        return FALSE;
    }
    if (overwrite)
    {
        // a file of its own beside it, put in its place once whole
        dir = g_path_get_dirname (path);
        target = g_build_filename (dir, ".bluerig-body-XXXXXX", (char *) NULL);
        g_free (dir);
        fd = g_mkstemp_full (target, O_WRONLY | O_CLOEXEC, 0600);
    }
    else
    {
        target = g_strdup (path);
        fd = open (target, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0666);
    }
    if (fd < 0)
    {
        if (!overwrite && errno == EEXIST)
            g_set_error (error, HTTP_BODY_ERROR, HTTP_BODY_ERROR_EXISTS, "%s is there", path);
        else
            http_body_io_error (error, path, errno);
        g_free (target);
        return FALSE;
    }
    // the mode of the file replaced, else as a new file would be: the umask of the user
    if (overwrite)
    {
        struct stat st;

        if (lstat (path, &st) == 0 && S_ISREG (st.st_mode))
            (void) fchmod (fd, st.st_mode & 07777);
        else
            (void) fchmod (fd, 0666 & ~http_body_umask ());
    }

    buf = g_malloc (64 * 1024);
    while (ok && offset < body->size)
    {
        const gssize n = http_body_read (body, offset, buf, 64 * 1024, error);

        ok = n > 0 && http_body_write_all (fd, buf, (gsize) n, error);
        if (n == 0)
            ok = http_body_io_error (error, "the body", EIO);
        offset += n > 0 ? (gsize) n : 0;
    }
    g_free (buf);
    if (close (fd) != 0 && ok)
        ok = http_body_io_error (error, path, errno);
    if (ok && overwrite && rename (target, path) != 0)
        ok = http_body_io_error (error, path, errno);
    if (!ok)
        (void) unlink (target);
    g_free (target);
    return ok;
}

/* --------------------------------------------------------------------------------------------- */

gssize
http_body_read (const http_body_t *body, gsize offset, void *buf, gsize len, GError **error)
{
    if (offset >= body->size)
        return 0;
    len = MIN (len, body->size - offset);
    if (body->fd < 0)
    {
        memcpy (buf, body->mem->data + offset, len);
        return (gssize) len;
    }
    for (;;)
    {
        const ssize_t n = pread (body->fd, buf, len, (off_t) offset);

        if (n >= 0)
            return n;
        if (errno != EINTR)
        {
            http_body_io_error (error, "the file of the body", errno);
            return -1;
        }
    }
}

/* --------------------------------------------------------------------------------------------- */
