/** \file http-body.h
 *  \brief Header: the body of a response, in memory or in a file of its own
 */

#ifndef MC__HTTP_BODY_H
#define MC__HTTP_BODY_H

#include "lib/global.h"

#define HTTP_BODY_MEMORY_MAX (512 * 1024)

#define HTTP_BODY_ERROR      http_body_error_quark ()

typedef enum
{
    HTTP_BODY_ERROR_LIMIT,  // the bodies kept together would take more than the quota
    HTTP_BODY_ERROR_IO,     // the file cannot be made, written or read
    HTTP_BODY_ERROR_EXISTS  // the file to save into is there
} http_body_error_t;

/* Shared quota accounting can outlive the worker thread. */
typedef struct
{
    gint bytes;  // atomic
    gint quota;
    gint refs;  // atomic
} http_body_kept_t;

typedef struct
{
    GByteArray *mem;  // NULL once in the file
    int fd;           // the file, its name gone from the directory; -1 while in memory
    gsize size;
    http_body_kept_t *kept;
} http_body_t;

GQuark http_body_error_quark (void);

http_body_kept_t *http_body_kept_new (gint quota);
void http_body_kept_unref (http_body_kept_t *kept);

http_body_t *http_body_new (http_body_kept_t *kept);
void http_body_free (http_body_t *body);
void http_body_clear (http_body_t *body);

/* Large bodies spill to a private directory. A failed append leaves the body intact. */
gboolean http_body_append (http_body_t *body, const void *data, gsize len, const char *dir,
                           GError **error);

/* Save to an absolute path. Overwriting replaces the destination atomically, including symlinks.
   Without overwrite, an existing destination yields HTTP_BODY_ERROR_EXISTS. */
gboolean http_body_save (const http_body_t *body, const char *path, gboolean overwrite,
                         GError **error);

/* At most @len bytes from @offset; -1 with @error */
gssize http_body_read (const http_body_t *body, gsize offset, void *buf, gsize len, GError **error);

#endif
