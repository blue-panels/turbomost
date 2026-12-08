/** \file http-body.h
 *  \brief Header: the body of a response, in memory or in a file of its own
 */

#ifndef MC__HTTP_BODY_H
#define MC__HTTP_BODY_H

#include "lib/global.h"

/*** typedefs(not structures) and defined constants **********************************************/

/* A body larger than this goes to a file */
#define HTTP_BODY_MEMORY_MAX (512 * 1024)

#define HTTP_BODY_ERROR      http_body_error_quark ()

/*** enums ***************************************************************************************/

typedef enum
{
    HTTP_BODY_ERROR_LIMIT,  // the bodies kept together would take more than the quota
    HTTP_BODY_ERROR_IO,     // the file cannot be made, written or read
    HTTP_BODY_ERROR_EXISTS  // the file to save into is there
} http_body_error_t;

/*** structures declarations (and typedefs of structures)*****************************************/

/* The bytes kept by all the bodies, and how many they may be: shared by the thread that writes
   them and the editor that frees them, which may outlive the thread */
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

/*** global variables defined in .c file *********************************************************/

/*** declarations of public functions ************************************************************/

GQuark http_body_error_quark (void);

http_body_kept_t *http_body_kept_new (gint quota);
void http_body_kept_unref (http_body_kept_t *kept);

http_body_t *http_body_new (http_body_kept_t *kept);
void http_body_free (http_body_t *body);
/* Empty it again, the file gone */
void http_body_clear (http_body_t *body);

/* Add bytes; past HTTP_BODY_MEMORY_MAX the body goes to a file of @dir, made 0700 when it is not
   there, which has to be the user's own and no link.  FALSE with @error, the body as it was. */
gboolean http_body_append (http_body_t *body, const void *data, gsize len, const char *dir,
                           GError **error);

/* The bytes into the file @path, absolute: a new file, or with @overwrite the file there put in
   place whole, a link replaced and not followed.  FALSE with @error, HTTP_BODY_ERROR_EXISTS when
   the file is there and @overwrite is not set. */
gboolean http_body_save (const http_body_t *body, const char *path, gboolean overwrite,
                         GError **error);

/* At most @len bytes from @offset; -1 with @error */
gssize http_body_read (const http_body_t *body, gsize offset, void *buf, gsize len, GError **error);

/*** inline functions ****************************************************************************/

#endif
