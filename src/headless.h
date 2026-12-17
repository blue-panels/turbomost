/* turbomost: requests to a server with no screen, one at a time. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_HEADLESS_H
#define TURBOMOST_HEADLESS_H

#include <json-glib/json-glib.h>

#include "lib/global.h"

#include "net/http-request.h"

typedef struct headless headless_t;

/* NULL with no libcurl, or with no worker */
headless_t *headless_new (void);
void headless_free (headless_t *headless);
/* The answer, NULL for none in time; the request is taken */
http_response_t *headless_request (headless_t *headless, http_request_t *request);
/* The JSON of the answer; NULL with @why, and @passing if it may go another time, as with no
   connection or a server busy. The request is taken. */
JsonParser *headless_call (headless_t *headless, http_request_t *request, char **why, gboolean *passing);
/* A file sent to a channel; its ID on the server, NULL with @why and @passing */
/* A file of @name with @data, as headless_upload () sends the file of a path */
char *headless_upload_data (headless_t *headless, const char *host, const char *token, const char *channel_id,
                            const char *name, GBytes *data, char **why, gboolean *passing);
char *headless_upload (headless_t *headless, const char *host, const char *token, const char *channel_id,
                       const char *path, char **why, gboolean *passing);

#endif
