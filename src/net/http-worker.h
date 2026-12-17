/** \file http-worker.h
 *  \brief Header: the thread of the http plugin, which owns libcurl
 */

#ifndef MC__HTTP_WORKER_H
#define MC__HTTP_WORKER_H

#include "lib/global.h"

#include "http-curl.h"
#include "http-request.h"

/* At most this many transfers at once; the others wait their turn */
#define HTTP_WORKER_PARALLEL 2

typedef struct http_worker_t http_worker_t;

typedef struct
{
    guint64 id;
    http_response_t *response;
} http_done_t;

/* Called asynchronously on the UI thread. The callback owns the array of http_done_t. */
typedef void (*http_worker_done_fn) (GPtrArray *done, void *data);

/* The quota covers both in-flight and retained response bodies. */
http_worker_t *http_worker_new (const http_curl_t *curl, const char *spill_dir, gint quota,
                                http_worker_done_fn done, void *data, GError **error);
/* Cancels active transfers and discards undelivered completions. */
void http_worker_free (http_worker_t *worker);

/* Takes ownership of request. */
void http_worker_start (http_worker_t *worker, guint64 id, http_request_t *request);
/* A completion already queued takes precedence over cancellation. */
void http_worker_cancel (http_worker_t *worker, guint64 id);
/* With no screen and its loop: wait up to @timeout_ms for answers and hand them over as the loop
   does. FALSE if none came. */
gboolean http_worker_wait (http_worker_t *worker, int timeout_ms);

void http_done_free (gpointer data);

#endif
