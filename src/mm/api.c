/* turbomost: Mattermost REST requests. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <string.h>

#include "src/mm/api.h"
#include "src/net/http-file.h"

gboolean
mm_api_host_valid (const char *host)
{
    return host != NULL && g_str_has_prefix (host, "https://") && http_url_valid (host)
        && strpbrk (host, "?#\\") == NULL;
}

/* --------------------------------------------------------------------------------------------- */

gboolean
mm_api_token_valid (const char *token)
{
    const char *p = token;

    if (token == NULL)
        return FALSE;
    for (; g_ascii_isalnum (*p) || (*p != '\0' && strchr ("-._~+/", *p) != NULL); p++)
        ;
    if (p == token)
        return FALSE;
    while (*p == '=')
        p++;
    return *p == '\0';
}

/* --------------------------------------------------------------------------------------------- */

static void
mm_header_add (GVariantBuilder *headers, const char *name, const char *value)
{
    GVariantBuilder header;

    g_variant_builder_init (&header, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add (&header, "{sv}", "name", g_variant_new_string (name));
    g_variant_builder_add (&header, "{sv}", "value", g_variant_new_string (value));
    g_variant_builder_add_value (headers, g_variant_builder_end (&header));
}

/* --------------------------------------------------------------------------------------------- */

static http_request_t *
mm_request (const char *url, const char *method, const char *authorization, const char *body,
            const char *content_type, GError **error)
{
    g_autoptr (GVariant) args = NULL;
    GVariantBuilder options, headers, redirect;

    g_variant_builder_init (&headers, G_VARIANT_TYPE ("aa{sv}"));
    if (authorization != NULL)
        mm_header_add (&headers, "Authorization", authorization);
    mm_header_add (&headers, "Accept", "application/json");
    if (body != NULL)
        mm_header_add (&headers, "Content-Type", content_type);

    g_variant_builder_init (&options, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add (&options, "{sv}", "method", g_variant_new_string (method));
    g_variant_builder_add (&options, "{sv}", "url", g_variant_new_string (url));
    g_variant_builder_add (&options, "{sv}", "headers", g_variant_builder_end (&headers));
    g_variant_builder_init (&redirect, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add (&redirect, "{sv}", "follow", g_variant_new_boolean (FALSE));
    g_variant_builder_add (&options, "{sv}", "redirect", g_variant_builder_end (&redirect));
    g_variant_builder_add (&options, "{sv}", "connect_timeout_ms", g_variant_new_int32 (10000));
    if (body != NULL)
        g_variant_builder_add (&options, "{sv}", "body", g_variant_new_string (body));
    args = g_variant_ref_sink (g_variant_builder_end (&options));
    return http_request_new (args, NULL, error);
}

/* --------------------------------------------------------------------------------------------- */

char *
mm_api_read_token (const char *token_file, GError **error)
{
    g_autoptr (GBytes) bytes = NULL;
    g_autofree char *token = NULL;
    const char *raw;
    gsize len;

    if (token_file == NULL)
        goto invalid_token;
    bytes = http_file_read_private (token_file, error);
    if (bytes == NULL)
        return NULL;
    raw = g_bytes_get_data (bytes, &len);
    if (len == 0 || memchr (raw, '\0', len) != NULL)
        goto invalid_token;

    token = g_strndup (raw, len);
    g_strchomp (token);
    if (!mm_api_token_valid (token))
        goto invalid_token;

    return g_steal_pointer (&token);

invalid_token:
    g_set_error_literal (error, G_OPTION_ERROR, G_OPTION_ERROR_BAD_VALUE,
                         "Mattermost token file does not contain a valid token");
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

http_request_t *
mm_api_request_new (const char *host, const char *token_file, const char *method,
                    const char *path, const char *json, GError **error)
{
    g_autofree char *token = NULL;
    g_autofree char *authorization = NULL;
    g_autofree char *url = NULL;
    gsize host_len;

    if (!mm_api_host_valid (host))
    {
        g_set_error_literal (error, G_OPTION_ERROR, G_OPTION_ERROR_BAD_VALUE,
                             "Mattermost host must be an absolute HTTPS URL");
        return NULL;
    }
    if (path == NULL || path[0] != '/' || path[1] == '/' || strchr (path, '#') != NULL)
    {
        g_set_error_literal (error, G_OPTION_ERROR, G_OPTION_ERROR_BAD_VALUE,
                             "Invalid Mattermost API path");
        return NULL;
    }

    token = mm_api_read_token (token_file, error);
    if (token == NULL)
        return NULL;

    host_len = strlen (host);
    while (host_len > 0 && host[host_len - 1] == '/')
        host_len--;
    url = g_strdup_printf ("%.*s/api/v4%s", (int) host_len, host, path);
    authorization = g_strconcat ("Bearer ", token, (char *) NULL);

    return mm_request (url, method, authorization, json, "application/json", error);
}

/* --------------------------------------------------------------------------------------------- */

http_request_t *
mm_api_file_request (const char *host, const char *token_file, const char *path, GBytes *data,
                     GError **error)
{
    http_request_t *request = mm_api_request_new (host, token_file, data != NULL ? "POST" : "GET",
                                                  path, NULL, error);

    if (request == NULL)
        return NULL;
    request->timeout_ms = HTTP_TIMEOUT_MAX_MS;
    request->max_response_bytes = HTTP_RESPONSE_MAX_BYTES;
    if (data != NULL)
    {
        http_header_t *header = g_new (http_header_t, 1);

        header->name = g_strdup ("Content-Type");
        header->value = g_strdup ("application/octet-stream");
        g_ptr_array_add (request->headers, header);
        request->body = g_bytes_ref (data);
    }
    return request;
}

/* --------------------------------------------------------------------------------------------- */

http_request_t *
mm_api_oauth_request (const char *host, const char *form, GError **error)
{
    g_autofree char *url = NULL;

    if (!mm_api_host_valid (host))
    {
        g_set_error_literal (error, G_OPTION_ERROR, G_OPTION_ERROR_BAD_VALUE,
                             "Mattermost host must be an absolute HTTPS URL");
        return NULL;
    }

    url = g_strconcat (host, g_str_has_suffix (host, "/") ? "" : "/", "oauth/access_token",
                       (char *) NULL);
    return mm_request (url, "POST", NULL, form, "application/x-www-form-urlencoded", error);
}

/* --------------------------------------------------------------------------------------------- */

static http_request_t *
mm_login_request (const char *host, const char *path, const char *json, GError **error)
{
    g_autofree char *url = NULL;

    if (!mm_api_host_valid (host))
    {
        g_set_error_literal (error, G_OPTION_ERROR, G_OPTION_ERROR_BAD_VALUE,
                             "Mattermost host must be an absolute HTTPS URL");
        return NULL;
    }

    url = g_strconcat (host, g_str_has_suffix (host, "/") ? "" : "/", path, (char *) NULL);
    return mm_request (url, "POST", NULL, json, "application/json", error);
}

/* --------------------------------------------------------------------------------------------- */

http_request_t *
mm_api_desktop_request (const char *host, const char *json, GError **error)
{
    return mm_login_request (host, "api/v4/users/login/desktop_token", json, error);
}

/* --------------------------------------------------------------------------------------------- */

char *
mm_api_response_summary (const http_response_t *response)
{
    if (response->state == HTTP_STATE_COMPLETE)
        return g_strdup_printf ("HTTP %ld (%.0f ms)", response->status, response->total_ms);
    if (response->state == HTTP_STATE_CANCELLED)
        return g_strdup ("Request cancelled");
    if (response->error_kind != NULL)
        return g_strdup_printf ("Request failed (%s)", response->error_kind);
    return g_strdup ("Request failed");
}

/* --------------------------------------------------------------------------------------------- */

const char *
mm_api_session_token (const http_response_t *response)
{
    guint i;

    if (response->state != HTTP_STATE_COMPLETE || response->status < 200
        || response->status >= 300)
        return NULL;

    for (i = 0; i < response->headers->len; i++)
    {
        const http_header_t *header = g_ptr_array_index (response->headers, i);

        if (g_ascii_strcasecmp (header->name, "Token") == 0 && mm_api_token_valid (header->value))
            return header->value;
    }
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

http_request_t *
mm_api_password_request (const char *host, const char *json, GError **error)
{
    return mm_login_request (host, "api/v4/users/login", json, error);
}
