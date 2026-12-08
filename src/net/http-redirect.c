/*
   The http plugin: the rules of the redirects.

   Copyright (C) 2026
   Ilia Maslakov <il.smind@gmail.com>

   Written by:
   Ilia Maslakov <il.smind@gmail.com>, 2026

   This file is part of bluerig.

   bluerig is free software: you can redistribute it
   and/or modify it under the terms of the GNU General Public License as
   published by the Free Software Foundation, either version 3 of the License,
   or (at your option) any later version.

   bluerig is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/** \file http-redirect.c
 *  \brief Source: the rules of the redirects the http plugin follows
 *
 *  libcurl follows no redirect: the plugin does, one hop at a time, by these rules.  A request
 *  keeps its headers only on its own origin, so it never goes elsewhere: Authorization, cookies,
 *  the keys of an API and the secrets in the URL or the body stay with the server they were
 *  meant for.
 */

#include <config.h>

#include <string.h>

#include "lib/global.h"

#include "http-redirect.h"
#include "http-request.h"

/*** global variables ****************************************************************************/

/*** file scope macro definitions ****************************************************************/

/*** file scope type declarations ****************************************************************/

/* The origin of a URL */
typedef struct
{
    char *scheme;
    char *host;
    long port;
    gboolean user;  // a user, or a password, in it
} http_origin_t;

/*** forward declarations (file scope functions) *************************************************/

/*** file scope variables ************************************************************************/

/* The headers that tell of the body: they go when it does */
static const char *const http_body_headers[] = {
    "Content-Type", "Content-Encoding", "Content-Language", "Content-Location", "Content-Range",
    "Content-MD5",  "Content-Digest",   "Repr-Digest",      "Digest",           NULL,
};

/* --------------------------------------------------------------------------------------------- */
/*** file scope functions ************************************************************************/
/* --------------------------------------------------------------------------------------------- */

static char *
http_url_part (const http_curl_t *curl, CURLU *u, int part, unsigned int flags)
{
    char *value = NULL, *copy;

    if (curl->curl_url_get (u, part, &value, flags) != HTTP_CURLUE_OK || value == NULL)
        return NULL;
    copy = g_strdup (value);
    curl->curl_free (value);
    return copy;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
http_origin_of (const http_curl_t *curl, const char *url, http_origin_t *origin)
{
    CURLU *u = curl->curl_url ();
    char *port, *user, *password;
    gboolean ok;

    memset (origin, 0, sizeof (*origin));
    if (u == NULL)
        return FALSE;
    ok = curl->curl_url_set (u, HTTP_CURLUPART_URL, url, 0) == HTTP_CURLUE_OK;
    if (ok)
    {
        origin->scheme = http_url_part (curl, u, HTTP_CURLUPART_SCHEME, 0);
        origin->host = http_url_part (curl, u, HTTP_CURLUPART_HOST, 0);
        port = http_url_part (curl, u, HTTP_CURLUPART_PORT, HTTP_CURLU_DEFAULT_PORT);
        user = http_url_part (curl, u, HTTP_CURLUPART_USER, 0);
        password = http_url_part (curl, u, HTTP_CURLUPART_PASSWORD, 0);
        origin->port = port != NULL ? strtol (port, NULL, 10) : 0;
        origin->user = user != NULL || password != NULL;
        ok = origin->scheme != NULL && origin->host != NULL && origin->port > 0;
        g_free (port);
        g_free (user);
        g_free (password);
    }
    curl->curl_url_cleanup (u);
    return ok;
}

/* --------------------------------------------------------------------------------------------- */

static void
http_origin_clear (http_origin_t *origin)
{
    g_free (origin->scheme);
    g_free (origin->host);
}

/* --------------------------------------------------------------------------------------------- */
/*** public functions ****************************************************************************/
/* --------------------------------------------------------------------------------------------- */

gboolean
http_redirect_status (long status)
{
    return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

/* --------------------------------------------------------------------------------------------- */

const char *
http_redirect_method (const char *method, long status, gboolean *keep_body)
{
    if ((status == 301 || status == 302) && strcmp (method, "POST") == 0)
    {
        *keep_body = FALSE;
        return "GET";
    }
    if (status == 303 && strcmp (method, "HEAD") != 0)
    {
        *keep_body = FALSE;
        return "GET";
    }
    *keep_body = TRUE;
    return method;
}

/* --------------------------------------------------------------------------------------------- */

gboolean
http_redirect_body_header (const char *name)
{
    const char *const *h;

    for (h = http_body_headers; *h != NULL; h++)
        if (g_ascii_strcasecmp (name, *h) == 0)
            return TRUE;
    return FALSE;
}

/* --------------------------------------------------------------------------------------------- */

const char *
http_redirect_refused (const http_curl_t *curl, const char *from, const char *to)
{
    http_origin_t a, b = { NULL, NULL, 0, FALSE };
    const char *refused = NULL;

    if (!http_origin_of (curl, from, &a))
    {
        http_origin_clear (&a);
        return "bad_url";
    }
    if (g_ascii_strncasecmp (to, "http://", 7) != 0 && g_ascii_strncasecmp (to, "https://", 8) != 0)
        refused = "scheme";
    else if (!http_origin_of (curl, to, &b))
        refused = "bad_url";
    else if (b.user)
        refused = "userinfo";
    else if (g_ascii_strcasecmp (b.scheme, "http") != 0
             && g_ascii_strcasecmp (b.scheme, "https") != 0)
        refused = "scheme";
    else if (!http_url_valid (to))
        refused = "bad_url";
    else if (g_ascii_strcasecmp (a.scheme, "https") == 0
             && g_ascii_strcasecmp (b.scheme, "http") == 0)
        refused = "downgrade";
    else if (g_ascii_strcasecmp (a.host, b.host) != 0)
        refused = "cross_origin";
    else if (g_ascii_strcasecmp (a.scheme, b.scheme) == 0)
        refused = a.port == b.port ? NULL : "cross_origin";
    // http to https on the same host: the port of one to the port of the other, or the same
    else if (!(b.port == a.port || (a.port == 80 && b.port == 443)))
        refused = "cross_origin";

    http_origin_clear (&a);
    http_origin_clear (&b);
    return refused;
}

/* --------------------------------------------------------------------------------------------- */

char *
http_redirect_trace_url (const http_curl_t *curl, const char *url)
{
    CURLU *u = curl->curl_url ();
    char *query = NULL, *bare = NULL, *shown;

    if (u != NULL && curl->curl_url_set (u, HTTP_CURLUPART_URL, url, 0) == HTTP_CURLUE_OK)
    {
        query = http_url_part (curl, u, HTTP_CURLUPART_QUERY, 0);
        (void) curl->curl_url_set (u, HTTP_CURLUPART_QUERY, NULL, 0);
        (void) curl->curl_url_set (u, HTTP_CURLUPART_FRAGMENT, NULL, 0);
        (void) curl->curl_url_set (u, HTTP_CURLUPART_USER, NULL, 0);
        (void) curl->curl_url_set (u, HTTP_CURLUPART_PASSWORD, NULL, 0);
        bare = http_url_part (curl, u, HTTP_CURLUPART_URL, 0);
    }
    if (u != NULL)
        curl->curl_url_cleanup (u);
    if (bare == NULL)
        // what libcurl does not read is shown up to its query
        bare = g_strndup (url, strcspn (url, "?#"));
    if (query != NULL)
    {
        char *with = g_strconcat (bare, "?...", (char *) NULL);

        g_free (bare);
        bare = with;
    }
    shown = http_text_clean (bare, strlen (bare));
    g_free (bare);
    g_free (query);
    return shown;
}

/* --------------------------------------------------------------------------------------------- */
