/*
   The http plugin: a request, checked, and its response.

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

/** \file http-request.c
 *  \brief Source: the arguments of start checked into a request; the head of a response
 */

#include <config.h>

#include <string.h>

#include "lib/global.h"

#include "http-curl.h"
#include "http-redirect.h"
#include "http-request.h"

/*** global variables ****************************************************************************/

/*** file scope macro definitions ****************************************************************/

/*** file scope type declarations ****************************************************************/

/*** forward declarations (file scope functions) *************************************************/

/*** file scope variables ************************************************************************/

/* The keys start knows, besides those of the caller */
static const char *const http_request_keys[] = {
    "method",
    "url",
    "headers",
    "body",
    "timeout_ms",
    "connect_timeout_ms",
    "max_response_bytes",
    "http_version",
    "redirect",
    "cookies",
    "auth",
    NULL,
};

/* The headers of one connection, not of the request: libcurl makes them, or must not see them */
static const char *const http_hop_headers[] = {
    "Connection",        "Keep-Alive", "Proxy-Connection", "TE", "Trailer",
    "Transfer-Encoding", "Upgrade",    "Content-Length",   NULL,
};

/* --------------------------------------------------------------------------------------------- */
/*** file scope functions ************************************************************************/
/* --------------------------------------------------------------------------------------------- */

static void
http_header_free (gpointer data)
{
    http_header_t *header = (http_header_t *) data;

    g_free (header->name);
    g_free (header->value);
    g_free (header);
}

/* --------------------------------------------------------------------------------------------- */

static void
http_hop_free (gpointer data)
{
    http_hop_t *hop = (http_hop_t *) data;

    g_free (hop->method);
    g_free (hop->url);
    g_free (hop);
}

/* --------------------------------------------------------------------------------------------- */

static gboolean http_fail (GError **error, const char *format, ...) G_GNUC_PRINTF (2, 3);

static gboolean
http_fail (GError **error, const char *format, ...)
{
    va_list ap;
    char *message;

    va_start (ap, format);
    message = g_strdup_vprintf (format, ap);
    va_end (ap);
    g_set_error (error, G_OPTION_ERROR, G_OPTION_ERROR_BAD_VALUE, "invalid_request: %s", message);
    g_free (message);
    return FALSE;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
http_key_known (const char *key, const char *const *keys)
{
    for (; keys != NULL && *keys != NULL; keys++)
        if (strcmp (key, *keys) == 0)
            return TRUE;
    return FALSE;
}

/* --------------------------------------------------------------------------------------------- */

/* An integer of any type of GVariant */
static gboolean
http_variant_integer (GVariant *value, gint64 *out)
{
    if (g_variant_is_of_type (value, G_VARIANT_TYPE_INT64))
        *out = g_variant_get_int64 (value);
    else if (g_variant_is_of_type (value, G_VARIANT_TYPE_INT32))
        *out = g_variant_get_int32 (value);
    else if (g_variant_is_of_type (value, G_VARIANT_TYPE_UINT32))
        *out = g_variant_get_uint32 (value);
    else if (g_variant_is_of_type (value, G_VARIANT_TYPE_UINT64)
             && g_variant_get_uint64 (value) <= G_MAXINT64)
        *out = (gint64) g_variant_get_uint64 (value);
    else
        return FALSE;
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
http_limit (GVariantDict *dict, const char *key, gint64 low, gint64 high, gint64 *value,
            GError **error)
{
    GVariant *v = g_variant_dict_lookup_value (dict, key, NULL);
    gboolean ok;

    if (v == NULL)
        return TRUE;
    ok = http_variant_integer (v, value) && *value >= low && *value <= high;
    g_variant_unref (v);
    if (!ok)
        return http_fail (error,
                          "%s: a whole number from %" G_GINT64_FORMAT " to %" G_GINT64_FORMAT, key,
                          low, high);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

/* The bytes of a string or of an array of bytes; NULL when it is neither */
static GBytes *
http_variant_bytes (GVariant *value)
{
    if (g_variant_is_of_type (value, G_VARIANT_TYPE_STRING))
    {
        gsize len;
        const char *s = g_variant_get_string (value, &len);

        return g_bytes_new (s, len);
    }
    if (g_variant_is_of_type (value, G_VARIANT_TYPE_BYTESTRING))
    {
        gsize len;
        const void *data = g_variant_get_fixed_array (value, &len, 1);

        return g_bytes_new (data, len);
    }
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
http_header_value_valid (const char *value, gsize len)
{
    gsize i;

    for (i = 0; i < len; i++)
    {
        const unsigned char c = (unsigned char) value[i];

        if ((c < 0x20 && c != '\t') || c == 0x7f)
            return FALSE;
    }
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
http_header_hop (const char *name)
{
    const char *const *h;

    for (h = http_hop_headers; *h != NULL; h++)
        if (g_ascii_strcasecmp (name, *h) == 0)
            return TRUE;
    return FALSE;
}

/* --------------------------------------------------------------------------------------------- */

/* One header: a{sv} with name and value, maybe in a variant as a list of Lua makes it */
static gboolean
http_header_add (http_request_t *request, GVariant *item, gsize *bytes, GError **error)
{
    GVariant *dict = item;
    const char *name = NULL, *value = NULL;
    gsize name_len = 0, value_len = 0;
    gboolean ok;
    http_header_t *header;

    if (g_variant_is_of_type (item, G_VARIANT_TYPE_VARIANT))
        dict = g_variant_get_variant (item);
    else
        g_variant_ref (dict);

    ok = g_variant_is_of_type (dict, G_VARIANT_TYPE_VARDICT)
        && g_variant_lookup (dict, "name", "&s", &name)
        && g_variant_lookup (dict, "value", "&s", &value) && g_variant_n_children (dict) == 2;
    if (ok)
    {
        name_len = strlen (name);
        value_len = strlen (value);
    }
    if (!ok)
        ok = http_fail (error, "headers: each one is { name = ..., value = ... }");
    else if (!http_token_valid (name, 256))
        ok = http_fail (error, "headers: \"%s\" is no name of a header", name);
    else if (http_header_hop (name))
        ok = http_fail (error, "headers: %s is made by the transport", name);
    else if (!http_header_value_valid (value, value_len))
        ok = http_fail (error, "headers: the value of %s holds a byte of control", name);
    else
    {
        *bytes += name_len + value_len + 4;
        if (*bytes > HTTP_HEADER_BYTES_MAX)
            ok = http_fail (error, "headers: more than %d bytes", HTTP_HEADER_BYTES_MAX);
    }
    if (ok)
    {
        header = g_new (http_header_t, 1);
        header->name = g_strdup (name);
        header->value = g_strdup (value);
        g_ptr_array_add (request->headers, header);
    }
    g_variant_unref (dict);
    return ok;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
http_request_headers (http_request_t *request, GVariant *headers, GError **error)
{
    GVariantIter iter;
    GVariant *item;
    gsize bytes = 0;

    // an empty table of Lua is no list: it comes as an empty dictionary
    if (g_variant_is_of_type (headers, G_VARIANT_TYPE_VARDICT)
        && g_variant_n_children (headers) == 0)
        return TRUE;
    if (!g_variant_is_of_type (headers, G_VARIANT_TYPE_ARRAY)
        || g_variant_is_of_type (headers, G_VARIANT_TYPE_VARDICT)
        || g_variant_is_of_type (headers, G_VARIANT_TYPE_BYTESTRING))
        return http_fail (error, "headers: a list of { name = ..., value = ... }");
    if (g_variant_n_children (headers) > HTTP_HEADERS_MAX)
        return http_fail (error, "headers: more than %d", HTTP_HEADERS_MAX);

    g_variant_iter_init (&iter, headers);
    while ((item = g_variant_iter_next_value (&iter)) != NULL)
    {
        const gboolean ok = http_header_add (request, item, &bytes, error);

        g_variant_unref (item);
        if (!ok)
            return FALSE;
    }
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
http_request_version (http_request_t *request, GVariantDict *dict, GError **error)
{
    const char *version;

    if (!g_variant_dict_lookup (dict, "http_version", "&s", &version))
        return !g_variant_dict_contains (dict, "http_version")
            || http_fail (error, "http_version: a string");
    if (g_str_has_prefix (version, "HTTP/"))
        version += 5;
    if (strcmp (version, "1.0") == 0)
        request->http_version = HTTP_CURL_HTTP_VERSION_1_0;
    else if (strcmp (version, "1.1") == 0)
        request->http_version = HTTP_CURL_HTTP_VERSION_1_1;
    else if (strcmp (version, "2") == 0 || strcmp (version, "2.0") == 0)
        request->http_version = HTTP_CURL_HTTP_VERSION_2_0;
    else
        return http_fail (error, "http_version: 1.0, 1.1 or 2, not \"%s\"", version);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

/* redirect = { follow = true, max = 10 } */
static gboolean
http_request_redirect (http_request_t *request, GVariantDict *dict, GError **error)
{
    GVariant *value = g_variant_dict_lookup_value (dict, "redirect", NULL);
    GVariantDict redirect;
    GVariantIter iter;
    const char *key;
    GVariant *v;
    gint64 n = request->max_redirects;
    gboolean ok = TRUE;

    if (value == NULL)
        return TRUE;
    if (!g_variant_is_of_type (value, G_VARIANT_TYPE_VARDICT))
    {
        g_variant_unref (value);
        return http_fail (error, "redirect: { follow = true or false, max = n }");
    }
    g_variant_iter_init (&iter, value);
    while (ok && g_variant_iter_next (&iter, "{&sv}", &key, &v))
    {
        if (strcmp (key, "follow") != 0 && strcmp (key, "max") != 0)
            ok = http_fail (error, "redirect: no option %s", key);
        g_variant_unref (v);
    }
    g_variant_dict_init (&redirect, value);
    if (ok && g_variant_dict_contains (&redirect, "follow")
        && !g_variant_dict_lookup (&redirect, "follow", "b", &request->follow))
        ok = http_fail (error, "redirect: follow is true or false");
    ok = ok && http_limit (&redirect, "max", 0, HTTP_REDIRECTS_MAX, &n, error);
    request->max_redirects = (int) n;
    g_variant_dict_clear (&redirect);
    g_variant_unref (value);
    return ok;
}

/* --------------------------------------------------------------------------------------------- */

/* auth = { type = "digest" or "basic", user = ..., password = ... }: libcurl answers the challenge
   of the server */
static gboolean
http_request_auth (http_request_t *request, GVariantDict *dict, GError **error)
{
    GVariant *value = g_variant_dict_lookup_value (dict, "auth", G_VARIANT_TYPE_VARDICT);
    const char *type = NULL;
    gboolean ok;

    if (value == NULL)
        return !g_variant_dict_contains (dict, "auth")
            || http_fail (error, "auth: { type = ..., user = ..., password = ... }");
    ok = g_variant_lookup (value, "type", "&s", &type)
        && g_variant_lookup (value, "user", "s", &request->user)
        && g_variant_lookup (value, "password", "s", &request->password)
        && g_variant_n_children (value) == 3;
    g_variant_unref (value);
    if (!ok)
        return http_fail (error, "auth: { type = ..., user = ..., password = ... }");
    if (strcmp (type, "digest") == 0)
        request->auth = HTTP_CURLAUTH_DIGEST;
    else if (strcmp (type, "basic") == 0)
        request->auth = HTTP_CURLAUTH_BASIC;
    else
        return http_fail (error, "auth: digest or basic, not %s", type);
    if (strchr (request->user, ':') != NULL)
        return http_fail (error, "auth: a user without a colon");
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
http_request_fill (http_request_t *request, GVariant *args, const char *const *skip, GError **error)
{
    GVariantDict dict;
    GVariantIter iter;
    const char *key;
    GVariant *value;
    gint64 n;
    gboolean ok = TRUE;

    g_variant_iter_init (&iter, args);
    while (ok && g_variant_iter_next (&iter, "{&sv}", &key, &value))
    {
        if (!http_key_known (key, http_request_keys) && !http_key_known (key, skip))
            ok = http_fail (error, "no option %s", key);
        g_variant_unref (value);
    }
    if (!ok)
        return FALSE;

    g_variant_dict_init (&dict, args);

    if (!g_variant_dict_lookup (&dict, "method", "s", &request->method)
        || !http_token_valid (request->method, HTTP_METHOD_MAX))
        ok = http_fail (error, "method: a token of HTTP, GET or POST for one");
    else if (!g_variant_dict_lookup (&dict, "url", "s", &request->url)
             || !http_url_valid (request->url))
        ok = http_fail (error, "url: an absolute http or https URL, no user in it");
    else if (!http_request_version (request, &dict, error))
        ok = FALSE;
    else if (!http_request_redirect (request, &dict, error))
        ok = FALSE;
    else if (!http_request_auth (request, &dict, error))
        ok = FALSE;
    else if (g_variant_dict_contains (&dict, "cookies")
             && !g_variant_dict_lookup (&dict, "cookies", "b", &request->cookies))
        ok = http_fail (error, "cookies: true or false");

    if (ok && (value = g_variant_dict_lookup_value (&dict, "headers", NULL)) != NULL)
    {
        ok = http_request_headers (request, value, error);
        g_variant_unref (value);
    }
    if (ok && (value = g_variant_dict_lookup_value (&dict, "body", NULL)) != NULL)
    {
        request->body = http_variant_bytes (value);
        g_variant_unref (value);
        if (request->body == NULL)
            ok = http_fail (error, "body: a string");
        else if (g_bytes_get_size (request->body) > HTTP_REQUEST_BODY_MAX)
            ok = http_fail (error, "body: more than %d bytes", HTTP_REQUEST_BODY_MAX);
        else if (strcmp (request->method, "HEAD") == 0)
            ok = http_fail (error, "body: HEAD has none");
    }

    n = request->timeout_ms;
    ok = ok && http_limit (&dict, "timeout_ms", 1, HTTP_TIMEOUT_MAX_MS, &n, error);
    request->timeout_ms = (long) n;
    n = MIN (request->connect_timeout_ms, request->timeout_ms);
    ok = ok && http_limit (&dict, "connect_timeout_ms", 1, request->timeout_ms, &n, error);
    request->connect_timeout_ms = (long) n;
    n = (gint64) request->max_response_bytes;
    ok = ok && http_limit (&dict, "max_response_bytes", 1, HTTP_RESPONSE_MAX_BYTES, &n, error);
    request->max_response_bytes = (gsize) n;

    g_variant_dict_clear (&dict);
    return ok;
}

/* --------------------------------------------------------------------------------------------- */
/*** public functions ****************************************************************************/
/* --------------------------------------------------------------------------------------------- */

http_request_t *
http_request_new (GVariant *args, const char *const *skip, GError **error)
{
    http_request_t *request;

    if (args == NULL || !g_variant_is_of_type (args, G_VARIANT_TYPE_VARDICT))
    {
        http_fail (error, "the arguments are a{sv}");
        return NULL;
    }

    request = g_new0 (http_request_t, 1);
    request->headers = g_ptr_array_new_with_free_func (http_header_free);
    request->timeout_ms = HTTP_TIMEOUT_MS;
    request->connect_timeout_ms = HTTP_CONNECT_TIMEOUT_MS;
    request->max_response_bytes = HTTP_RESPONSE_BYTES;
    request->http_version = HTTP_CURL_HTTP_VERSION_NONE;
    request->follow = TRUE;
    request->max_redirects = HTTP_REDIRECTS_DEFAULT;

    if (!http_request_fill (request, args, skip, error))
    {
        http_request_free (request);
        return NULL;
    }
    return request;
}

/* --------------------------------------------------------------------------------------------- */

void
http_request_free (http_request_t *request)
{
    if (request == NULL)
        return;
    g_free (request->method);
    g_free (request->url);
    g_free (request->user);
    if (request->password != NULL)
    {
        // a secret does not stay in the memory freed
        memset (request->password, 0, strlen (request->password));
        g_free (request->password);
    }
    http_jar_unref (request->jar);
    g_ptr_array_free (request->headers, TRUE);
    if (request->body != NULL)
        g_bytes_unref (request->body);
    g_free (request);
}

/* --------------------------------------------------------------------------------------------- */

http_jar_t *
http_jar_new (const http_curl_t *curl)
{
    http_jar_t *jar;
    CURLSH *share = curl->curl_share_init ();

    if (share == NULL)
        return NULL;
    (void) curl->curl_share_setopt (share, HTTP_CURLSHOPT_SHARE, HTTP_CURL_LOCK_DATA_COOKIE);
    jar = g_new0 (http_jar_t, 1);
    jar->curl = curl;
    jar->share = share;
    jar->refs = 1;
    return jar;
}

/* --------------------------------------------------------------------------------------------- */

http_jar_t *
http_jar_ref (http_jar_t *jar)
{
    if (jar != NULL)
        g_atomic_int_inc (&jar->refs);
    return jar;
}

/* --------------------------------------------------------------------------------------------- */

void
http_jar_unref (http_jar_t *jar)
{
    if (jar != NULL && g_atomic_int_dec_and_test (&jar->refs))
    {
        (void) jar->curl->curl_share_cleanup (jar->share);
        g_free (jar);
    }
}

/* --------------------------------------------------------------------------------------------- */

gboolean
http_token_valid (const char *name, gsize max)
{
    gsize i;

    for (i = 0; name[i] != '\0'; i++)
        if (i >= max || !(g_ascii_isalnum (name[i]) || strchr ("!#$%&'*+-.^_`|~", name[i]) != NULL))
            return FALSE;
    return i != 0;
}

/* --------------------------------------------------------------------------------------------- */

gboolean
http_url_valid (const char *url)
{
    const char *p, *authority;
    gsize len;

    if (g_ascii_strncasecmp (url, "http://", 7) == 0)
        authority = url + 7;
    else if (g_ascii_strncasecmp (url, "https://", 8) == 0)
        authority = url + 8;
    else
        return FALSE;

    for (p = url; *p != '\0'; p++)
        if ((unsigned char) *p <= 0x20 || *p == 0x7f)
            return FALSE;
    if (p - url > HTTP_URL_MAX)
        return FALSE;

    len = strcspn (authority, "/?#");
    // no host, or a user and maybe a password before it
    return len != 0 && memchr (authority, '@', len) == NULL;
}

/* --------------------------------------------------------------------------------------------- */

http_response_t *
http_response_new (http_body_kept_t *kept)
{
    http_response_t *response = g_new0 (http_response_t, 1);

    response->headers = g_ptr_array_new_with_free_func (http_header_free);
    response->trailers = g_ptr_array_new_with_free_func (http_header_free);
    response->trace = g_ptr_array_new_with_free_func (http_hop_free);
    response->body = http_body_new (kept);
    return response;
}

/* --------------------------------------------------------------------------------------------- */

void
http_response_free (http_response_t *response)
{
    if (response == NULL)
        return;
    g_free (response->error);
    g_free (response->url);
    g_ptr_array_free (response->headers, TRUE);
    g_ptr_array_free (response->trailers, TRUE);
    g_ptr_array_free (response->trace, TRUE);
    http_body_free (response->body);
    g_free (response);
}

/* --------------------------------------------------------------------------------------------- */

void
http_response_next_hop (http_response_t *response)
{
    g_ptr_array_set_size (response->headers, 0);
    g_ptr_array_set_size (response->trailers, 0);
    response->head_done = FALSE;
    response->header_bytes = 0;
    response->status = 0;
    http_body_clear (response->body);
}

/* --------------------------------------------------------------------------------------------- */

void
http_response_header_line (http_response_t *response, const char *line, gsize len)
{
    const char *colon;
    http_header_t *header;

    while (len != 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
        len--;
    // the end of a head, or of the trailers
    if (len == 0)
    {
        response->head_done = TRUE;
        return;
    }

    // a status line: the head of a response, maybe after a 100 Continue
    if (len > 5 && strncmp (line, "HTTP/", 5) == 0)
    {
        g_ptr_array_set_size (response->headers, 0);
        g_ptr_array_set_size (response->trailers, 0);
        response->head_done = FALSE;
        return;
    }
    colon = memchr (line, ':', len);
    if (colon == NULL || colon == line)
        return;

    header = g_new (http_header_t, 1);
    header->name = http_text_clean (line, (gsize) (colon - line));
    colon++;
    while (colon < line + len && (*colon == ' ' || *colon == '\t'))
        colon++;
    header->value = http_text_clean (colon, (gsize) (line + len - colon));
    g_ptr_array_add (response->head_done ? response->trailers : response->headers, header);
}

/* --------------------------------------------------------------------------------------------- */

char *
http_text_clean (const char *text, gsize len)
{
    GString *out = g_string_sized_new (len);
    const char *p = text, *end = text + len;

    while (p < end)
    {
        const gunichar c = g_utf8_get_char_validated (p, end - p);

        if (c == (gunichar) -1 || c == (gunichar) -2)
        {
            g_string_append_printf (out, "\\x%02X", (unsigned char) *p);
            p++;
            continue;
        }
        // C0 but the tab, DEL and C1: a terminal acts on them
        if ((c < 0x20 && c != '\t') || (c >= 0x7f && c < 0xa0))
            g_string_append_printf (out, "\\x%02X", (unsigned int) c);
        else
            g_string_append_len (out, p, g_utf8_next_char (p) - p);
        p = g_utf8_next_char (p);
    }
    return g_string_free (out, FALSE);
}

/* --------------------------------------------------------------------------------------------- */
