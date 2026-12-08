/*
   The http plugin: the files the scripts of HTTP read.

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

/** \file http-file.c
 *  \brief Source: the files the scripts of HTTP read
 *
 *  A script of Lua reads what it likes; what it cannot tell is whether a file of secrets is the
 *  user's alone, and where a file a request sends really is, links followed.
 */

#include <config.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>  // rename ()
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include "lib/global.h"

#include "http-file.h"

/*** global variables ****************************************************************************/

/*** file scope macro definitions ****************************************************************/

/*** file scope type declarations ****************************************************************/

/*** forward declarations (file scope functions) *************************************************/

/*** file scope variables ************************************************************************/

/* --------------------------------------------------------------------------------------------- */
/*** public functions ****************************************************************************/
/* --------------------------------------------------------------------------------------------- */

GBytes *
http_file_read_private (const char *path, GError **error)
{
    struct stat st;
    GByteArray *data;
    int fd;

    // the file itself, not where a link points: a link is refused
    fd = open (path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NOCTTY | O_NONBLOCK);
    if (fd < 0)
    {
        const int err = errno;

        g_set_error (
            error, G_FILE_ERROR, err == ELOOP ? G_FILE_ERROR_PERM : g_file_error_from_errno (err),
            err == ELOOP ? "%s is a link: secrets are read from a file of their own" : "%s: %s",
            path, g_strerror (err));
        return NULL;
    }
    if (fstat (fd, &st) != 0 || !S_ISREG (st.st_mode))
    {
        g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_PERM, "%s is not a plain file", path);
        close (fd);
        return NULL;
    }
    if (st.st_uid != getuid () || (st.st_mode & 0077) != 0)
    {
        g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_PERM,
                     "%s may be read by others: chmod 600 it, it holds secrets", path);
        close (fd);
        return NULL;
    }
    if (st.st_size > HTTP_PRIVATE_MAX)
    {
        g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "%s is larger than %d bytes", path,
                     HTTP_PRIVATE_MAX);
        close (fd);
        return NULL;
    }

    data = g_byte_array_sized_new ((guint) st.st_size);
    for (;;)
    {
        guint8 buf[4096];
        const ssize_t n = read (fd, buf, sizeof (buf));

        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0)
        {
            g_set_error (error, G_FILE_ERROR, g_file_error_from_errno (errno), "%s: %s", path,
                         g_strerror (errno));
            g_byte_array_free (data, TRUE);
            close (fd);
            return NULL;
        }
        if (n == 0)
            break;
        // it grows as it is read: no part of it is taken for the whole
        if (data->len + (gsize) n > HTTP_PRIVATE_MAX)
        {
            g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "%s is larger than %d bytes",
                         path, HTTP_PRIVATE_MAX);
            g_byte_array_free (data, TRUE);
            close (fd);
            return NULL;
        }
        g_byte_array_append (data, buf, (guint) n);
    }
    close (fd);
    return g_byte_array_free_to_bytes (data);
}

/* --------------------------------------------------------------------------------------------- */

gboolean
http_file_write_private (const char *path, const void *data, gsize len, GError **error)
{
    struct stat st;
    const char *p = (const char *) data;
    char *tmp;
    int fd, err;

    // the file there: a link or a file of another is not written over
    if (lstat (path, &st) == 0
        && (!S_ISREG (st.st_mode) || S_ISLNK (st.st_mode) || st.st_uid != getuid ()))
    {
        g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_PERM,
                     "%s is not a plain file of the user: the secrets are not written there", path);
        return FALSE;
    }
    if (len > HTTP_PRIVATE_MAX)
    {
        g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "%s would be larger than %d bytes",
                     path, HTTP_PRIVATE_MAX);
        return FALSE;
    }

    tmp = g_strconcat (path, ".XXXXXX", (char *) NULL);
    fd = g_mkstemp_full (tmp, O_WRONLY | O_CLOEXEC, 0600);
    if (fd < 0)
    {
        err = errno;
        g_set_error (error, G_FILE_ERROR, g_file_error_from_errno (err), "%s: %s", path,
                     g_strerror (err));
        g_free (tmp);
        return FALSE;
    }
    while (len > 0)
    {
        const ssize_t n = write (fd, p, len);

        if (n < 0 && errno == EINTR)
            continue;
        if (n == 0)
            errno = EIO;
        if (n <= 0)
            break;
        p += n;
        len -= (gsize) n;
    }
    err = len > 0 || fsync (fd) != 0 ? errno : 0;
    if (close (fd) != 0 && err == 0)
        err = errno;
    if (err == 0 && rename (tmp, path) != 0)
        err = errno;
    if (err != 0)
    {
        (void) unlink (tmp);
        g_set_error (error, G_FILE_ERROR, g_file_error_from_errno (err), "%s: %s", path,
                     g_strerror (err));
        g_free (tmp);
        return FALSE;
    }
    g_free (tmp);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

char *
http_file_sha256 (const char *path, GError **error)
{
    char *data = NULL;
    gsize len = 0;
    char *hex;
    struct stat st;

    // the size first: a large file is not read for nothing
    if (stat (path, &st) == 0 && st.st_size > HTTP_PRIVATE_MAX)
    {
        g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "%s is larger than %d bytes", path,
                     HTTP_PRIVATE_MAX);
        return NULL;
    }
    if (!g_file_get_contents (path, &data, &len, error))
        return NULL;
    if (len > HTTP_PRIVATE_MAX)
    {
        g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "%s is larger than %d bytes", path,
                     HTTP_PRIVATE_MAX);
        g_free (data);
        return NULL;
    }
    hex = g_compute_checksum_for_data (G_CHECKSUM_SHA256, (const guchar *) data, len);
    g_free (data);
    return hex;
}

/* --------------------------------------------------------------------------------------------- */

char *
http_file_real (const char *path, const char *root, gboolean *inside, gint64 *size, GError **error)
{
    char *real, *real_root;
    struct stat st;

    real = realpath (path, NULL);
    if (real == NULL)
    {
        g_set_error (error, G_FILE_ERROR, g_file_error_from_errno (errno), "%s: %s", path,
                     g_strerror (errno));
        return NULL;
    }
    if (stat (real, &st) != 0 || !S_ISREG (st.st_mode))
    {
        g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "%s is not a plain file", path);
        free (real);
        return NULL;
    }
    *size = (gint64) st.st_size;

    real_root = root != NULL ? realpath (root, NULL) : NULL;
    *inside = real_root != NULL && g_str_has_prefix (real, real_root)
        && (real[strlen (real_root)] == '/' || strcmp (real_root, "/") == 0);
    free (real_root);
    {
        char *copy = g_strdup (real);

        free (real);
        return copy;
    }
}

/* --------------------------------------------------------------------------------------------- */
