/** \file http-file.h
 *  \brief Header: the files the scripts of HTTP read: secrets, and what a request sends
 */

#ifndef MC__HTTP_FILE_H
#define MC__HTTP_FILE_H

#include "lib/global.h"

#define HTTP_PRIVATE_MAX (1024 * 1024)

/* Requires a regular file owned by the caller with no group or other permissions. */
GBytes *http_file_read_private (const char *path, GError **error);

/* Atomically writes a 0600 file. An existing destination must be a caller-owned regular file. */
gboolean http_file_write_private (const char *path, const void *data, gsize len, GError **error);

/* The SHA-256 of a file of at most HTTP_PRIVATE_MAX bytes, in hex; NULL with @error */
char *http_file_sha256 (const char *path, GError **error);

/* Resolve symlinks before testing containment in root. The target must be a regular file. */
char *http_file_real (const char *path, const char *root, gboolean *inside, gint64 *size,
                      GError **error);

#endif
