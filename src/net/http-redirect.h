/** \file http-redirect.h
 *  \brief Header: the rules of the redirects the http plugin follows
 */

#ifndef MC__HTTP_REDIRECT_H
#define MC__HTTP_REDIRECT_H

#include "lib/global.h"

#include "http-curl.h"

#define HTTP_REDIRECTS_DEFAULT 10
#define HTTP_REDIRECTS_MAX     20

gboolean http_redirect_status (long status);

const char *http_redirect_method (const char *method, long status, gboolean *keep_body);

gboolean http_redirect_body_header (const char *name);

/* Returns a reason code if the redirect is refused, otherwise NULL. */
const char *http_redirect_refused (const http_curl_t *curl, const char *from, const char *to);

/* Redact the query and fragment for trace output. */
char *http_redirect_trace_url (const http_curl_t *curl, const char *url);

#endif
