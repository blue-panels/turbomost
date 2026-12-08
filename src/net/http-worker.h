/** \file http-worker.h
 *  \brief Header: the thread of the http plugin, which owns libcurl
 */

#ifndef MC__HTTP_WORKER_H
#define MC__HTTP_WORKER_H

#include "lib/global.h"

#include "http-curl.h"
#include "http-request.h"

/*** typedefs(not structures) and defined constants **********************************************/

/* At most this many transfers at once; the others wait their turn */
#define HTTP_WORKER_PARALLEL 2

/*** enums ***************************************************************************************/

/*** structures declarations (and typedefs of structures)*****************************************/

typedef struct http_worker_t http_worker_t;

/* A request that has ended */
typedef struct
{
    guint64 id;
    http_response_t *response;
} http_done_t;

/* Requests have ended: @done holds http_done_t, which the function takes, and frees with
   http_done_free ().  In the thread of the editor, from its loop: never inside a call of the
   worker. */
typedef void (*http_worker_done_fn) (GPtrArray *done, void *data);

/*** global variables defined in .c file *********************************************************/

/*** declarations of public functions ************************************************************/

/* The thread, and its pipe watched by the loop of the editor; NULL with @error.  The bodies
   larger than HTTP_BODY_MEMORY_MAX go to files of @spill_dir; all the bodies, those that come and
   those kept, take at most @quota bytes. */
http_worker_t *http_worker_new (const http_curl_t *curl, const char *spill_dir, gint quota,
                                http_worker_done_fn done, void *data, GError **error);
/* Stop the thread: what runs is cancelled, what has ended and was not told is dropped */
void http_worker_free (http_worker_t *worker);

/* Start a request; the worker takes it */
void http_worker_start (http_worker_t *worker, guint64 id, http_request_t *request);
/* Cancel a request: it ends cancelled, unless it has ended before the worker sees this */
void http_worker_cancel (http_worker_t *worker, guint64 id);

void http_done_free (gpointer data);

/*** inline functions ****************************************************************************/

#endif
