/** \file http-file.h
 *  \brief Header: the files the scripts of HTTP read: secrets, and what a request sends
 */

#ifndef MC__HTTP_FILE_H
#define MC__HTTP_FILE_H

#include "lib/global.h"

/*** typedefs(not structures) and defined constants **********************************************/

/* A file of secrets is small */
#define HTTP_PRIVATE_MAX (1024 * 1024)

/*** enums ***************************************************************************************/

/*** structures declarations (and typedefs of structures)*****************************************/

/*** global variables defined in .c file *********************************************************/

/*** declarations of public functions ************************************************************/

/* The bytes of a file of secrets, only when nobody else may read it: a plain file, no link, the
   user's own, 0600 or less.  NULL with @error, G_FILE_ERROR_NOENT when it is not there,
   G_FILE_ERROR_PERM when it is not safe. */
GBytes *http_file_read_private (const char *path, GError **error);

/* A file of secrets written whole, the user's alone (0600): through a file beside it renamed over
   it, so it is never seen half written.  One there already must be a plain file of the user, not a
   link.  FALSE with @error */
gboolean http_file_write_private (const char *path, const void *data, gsize len, GError **error);

/* The SHA-256 of a file of at most HTTP_PRIVATE_MAX bytes, in hex; NULL with @error */
char *http_file_sha256 (const char *path, GError **error);

/* The real path of @path, links and all followed, and whether it is in the directory @root, the
   same way; NULL with @error when it is not there or not a plain file */
char *http_file_real (const char *path, const char *root, gboolean *inside, gint64 *size,
                      GError **error);

/*** inline functions ****************************************************************************/

#endif
