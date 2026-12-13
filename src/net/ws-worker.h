/* turbomost: WebSocket transport. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_WS_WORKER_H
#define TURBOMOST_WS_WORKER_H

#include "http-curl.h"

typedef struct ws_worker_t ws_worker_t;

typedef enum
{
    WS_CONNECTING,
    WS_TEXT,
    WS_RETRYING,
    WS_REJECTED,
    WS_UNAVAILABLE,
} ws_event_t;

/* Notifications are delivered on the UI thread. Text is valid only during the callback. */
typedef void (*ws_notify_fn) (ws_event_t event, const char *text, void *data);
ws_worker_t *ws_worker_new (const char *url, const char *challenge, ws_notify_fn notify, void *data);
/* Send a text as soon as it can be; one that waits for a connection is dropped with the old one.
   NULL drops those that wait. */
void ws_worker_send (ws_worker_t *worker, const char *text);
void ws_worker_stop (ws_worker_t *worker);
void ws_worker_free (ws_worker_t *worker);

#endif
