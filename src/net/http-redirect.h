/** \file http-redirect.h
 *  \brief Header: the rules of the redirects the http plugin follows
 */

#ifndef MC__HTTP_REDIRECT_H
#define MC__HTTP_REDIRECT_H

#include "lib/global.h"

#include "http-curl.h"

/*** typedefs(not structures) and defined constants **********************************************/

#define HTTP_REDIRECTS_DEFAULT 10
#define HTTP_REDIRECTS_MAX     20

/*** enums ***************************************************************************************/

/*** structures declarations (and typedefs of structures)*****************************************/

/*** global variables defined in .c file *********************************************************/

/*** declarations of public functions ************************************************************/

/* Whether a response of @status is a redirect to follow: 301, 302, 303, 307, 308 */
gboolean http_redirect_status (long status);

/* The method after a redirect of @status: GET for a POST after 301 or 302 and for anything but
   HEAD after 303, else the same; *@keep_body whether the body goes again */
const char *http_redirect_method (const char *method, long status, gboolean *keep_body);

/* Whether a header of the request speaks of its body, and goes with it */
gboolean http_redirect_body_header (const char *name);

/* NULL when a redirect from @from to @to may be followed, else why not: "cross_origin" (scheme,
   host or port changes; http to https on the same host is no change), "downgrade" (https to
   http), "userinfo" (a user in the URL), "scheme" (not http nor https), "bad_url" */
const char *http_redirect_refused (const http_curl_t *curl, const char *from, const char *to);

/* @url as a trace shows it: no query nor fragment, "?..." for a query that was; safe for a
   terminal */
char *http_redirect_trace_url (const http_curl_t *curl, const char *url);

/*** inline functions ****************************************************************************/

#endif
