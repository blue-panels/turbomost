/* turbomost: browser-based Mattermost sign-in. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <errno.h>
#include <fcntl.h>
#include <gio/gio.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "lib/global.h"
#include "lib/mcconfig.h"
#include "lib/tty/key.h"

#include "src/mm/api.h"
#include "src/mm/json.h"
#include "net/http-worker.h"
#include "oauth.h"

typedef struct
{
    const char *host;
    const char *client_id;
    const char *state;
    const char *verifier;
    gboolean finished;
    GSocket *listener;
    GSocket *peer;
    GString *request;
    http_worker_t *worker;
    char *token;
    GError **error;
} oauth_login_t;

/* --------------------------------------------------------------------------------------------- */

static char *
oauth_base64url (const guchar *bytes, gsize size)
{
    char *output = g_base64_encode (bytes, size);
    char *p;

    for (p = output; *p != '\0'; p++)
        switch (*p)
        {
        case '+':
            *p = '-';
            break;
        case '/':
            *p = '_';
            break;
        case '=':
            *p = '\0';
            return output;
        default:
            break;
        }

    return output;
}

/* --------------------------------------------------------------------------------------------- */

char *
oauth_challenge (const char *verifier)
{
    GChecksum *checksum = g_checksum_new (G_CHECKSUM_SHA256);
    guchar digest[32];
    gsize len = sizeof (digest);

    g_checksum_update (checksum, (const guchar *) verifier, -1);
    g_checksum_get_digest (checksum, digest, &len);
    g_checksum_free (checksum);
    return oauth_base64url (digest, len);
}

/* --------------------------------------------------------------------------------------------- */

char *
oauth_random (GError **error)
{
    guchar bytes[32];
    gsize offset = 0;
    const int fd = open ("/dev/urandom", O_RDONLY | O_CLOEXEC);

    if (fd < 0)
        goto fail;

    while (offset < sizeof (bytes))
    {
        const ssize_t count = read (fd, bytes + offset, sizeof (bytes) - offset);

        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            break;
        offset += (gsize) count;
    }
    close (fd);
    if (offset == sizeof (bytes))
        return oauth_base64url (bytes, sizeof (bytes));

fail:
    g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                         "Could not generate an OAuth verifier.");
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

char *
oauth_callback_code (const char *request, const char *state, gboolean *denied)
{
    const char *prefix = "GET /callback?";
    const char *end;
    g_autofree char *query = NULL;
    g_auto (GStrv) parts = NULL;
    g_autofree char *received_state = NULL;
    g_autofree char *code = NULL;
    gboolean failed = FALSE;
    char **part;

    *denied = FALSE;
    if (!g_str_has_prefix (request, prefix))
        return NULL;
    request += strlen (prefix);
    end = strchr (request, ' ');
    if (end == NULL || (!g_str_has_prefix (end, " HTTP/1.0\r\n")
                         && !g_str_has_prefix (end, " HTTP/1.1\r\n")))
        return NULL;

    query = g_strndup (request, (gsize) (end - request));
    parts = g_strsplit (query, "&", -1);
    for (part = parts; *part != NULL; part++)
    {
        if (g_str_has_prefix (*part, "state="))
        {
            if (received_state != NULL)
                return NULL;
            received_state = g_uri_unescape_string (*part + 6, NULL);
            if (received_state == NULL)
                return NULL;
        }
        else if (g_str_has_prefix (*part, "code="))
        {
            if (code != NULL)
                return NULL;
            code = g_uri_unescape_string (*part + 5, NULL);
            if (code == NULL || *code == '\0')
                return NULL;
        }
        else if (g_str_has_prefix (*part, "error="))
            failed = TRUE;
    }

    if (g_strcmp0 (received_state, state) != 0)
        return NULL;

    *denied = failed;
    return failed ? NULL : g_steal_pointer (&code);
}

/* --------------------------------------------------------------------------------------------- */

static void
oauth_close_socket (GSocket **socket)
{
    if (*socket != NULL)
    {
        delete_select_channel (g_socket_get_fd (*socket));
        (void) g_socket_close (*socket, NULL);
        g_clear_object (socket);
    }
}

/* --------------------------------------------------------------------------------------------- */

static void
oauth_after_exchange (GPtrArray *done, void *data)
{
    oauth_login_t *login = data;
    const http_done_t *result = g_ptr_array_index (done, 0);
    g_autofree char *summary = mm_api_response_summary (result->response);
    JsonParser *parser = mm_json_response (result->response, NULL);

    puts (summary);
    fflush (stdout);
    if (parser != NULL)
    {
        JsonNode *root = json_parser_get_root (parser);

        if (JSON_NODE_HOLDS_OBJECT (root))
        {
            const char *token = mm_json_string (json_node_get_object (root), "access_token");

            if (mm_api_token_valid (token))
                login->token = g_strdup (token);
        }
        g_object_unref (parser);
    }
    g_ptr_array_free (done, TRUE);
    if (login->token == NULL)
        g_set_error_literal (login->error, G_IO_ERROR, G_IO_ERROR_FAILED,
                             "Mattermost did not return an access token. Check the OAuth client registration.");
    login->finished = TRUE;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
oauth_exchange (oauth_login_t *login, const char *code)
{
    g_autofree char *client = g_uri_escape_string (login->client_id, NULL, FALSE);
    g_autofree char *redirect = g_uri_escape_string (OAUTH_REDIRECT_URI, NULL, FALSE);
    g_autofree char *escaped_code = g_uri_escape_string (code, NULL, FALSE);
    g_autofree char *body = g_strdup_printf (
        "grant_type=authorization_code&client_id=%s&redirect_uri=%s&code=%s&code_verifier=%s",
        client, redirect, escaped_code, login->verifier);
    http_request_t *request =
        mm_api_oauth_request (login->host, body, login->error);

    if (request == NULL)
        return FALSE;

    puts ("POST /oauth/access_token");
    fflush (stdout);
    http_worker_start (login->worker, 1, request);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

static int
oauth_read_callback (int fd, void *data)
{
    oauth_login_t *login = data;
    char buffer[4096];
    g_autoptr (GError) error = NULL;
    const gssize count = g_socket_receive (login->peer, buffer, sizeof (buffer), NULL, &error);
    g_autofree char *code = NULL;
    gboolean denied = FALSE;
    const char *status, *body;
    g_autofree char *reply = NULL;

    (void) fd;
    if (count < 0 && g_error_matches (error, G_IO_ERROR, G_IO_ERROR_WOULD_BLOCK))
        return 0;
    if (count <= 0 || login->request->len + (gsize) count > 8192)
    {
        oauth_close_socket (&login->peer);
        return 0;
    }

    g_string_append_len (login->request, buffer, count);
    if (g_strstr_len (login->request->str, (gssize) login->request->len, "\r\n\r\n") == NULL)
        return 0;

    code = oauth_callback_code (login->request->str, login->state, &denied);
    status = code != NULL || denied ? "200 OK" : "400 Bad Request";
    body = code != NULL ? "Return to turbomost to finish signing in."
                       : denied ? "Sign-in was cancelled. Return to turbomost."
                                : "Invalid sign-in callback.";
    reply = g_strdup_printf (
        "HTTP/1.1 %s\r\nContent-Type: text/plain; charset=utf-8\r\n"
        "Cache-Control: no-store\r\nReferrer-Policy: no-referrer\r\n"
        "Connection: close\r\nContent-Length: %" G_GSIZE_FORMAT "\r\n\r\n%s",
        status, strlen (body), body);

    (void) g_socket_send (login->peer, reply, strlen (reply), NULL, NULL);
    oauth_close_socket (&login->peer);
    if (code != NULL || denied)
    {
        oauth_close_socket (&login->listener);
        if (denied || !oauth_exchange (login, code))
        {
            if (denied)
                g_set_error_literal (login->error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
                                     "Mattermost sign-in was cancelled.");
            login->finished = TRUE;
        }
        return 1;
    }
    return 0;
}

/* --------------------------------------------------------------------------------------------- */

static int
oauth_accept_callback (int fd, void *data)
{
    oauth_login_t *login = data;
    GSocket *peer;

    (void) fd;
    peer = g_socket_accept (login->listener, NULL, NULL);
    if (peer != NULL)
    {
        oauth_close_socket (&login->peer);
        login->peer = peer;
        g_socket_set_blocking (peer, FALSE);
        g_string_truncate (login->request, 0);
        add_select_channel (g_socket_get_fd (peer), oauth_read_callback, login);
    }
    return 0;
}

/* --------------------------------------------------------------------------------------------- */

char *
oauth_login (const char *host, const char *client_id, GError **error)
{
    g_autofree char *state = NULL;
    g_autofree char *verifier = NULL;
    g_autofree char *url = NULL;
    g_autofree char *cache = g_build_filename (mc_config_get_cache_path (), "http", NULL);
    g_autoptr (GInetAddress) loopback = g_inet_address_new_loopback (G_SOCKET_FAMILY_IPV4);
    g_autoptr (GSocketAddress) address = g_inet_socket_address_new (loopback, OAUTH_REDIRECT_PORT);
    g_autoptr (GSocket) listener = NULL;
    const http_curl_t *curl;
    oauth_login_t login = { .host = host, .client_id = client_id, .error = error };
    const gint64 deadline = g_get_monotonic_time () + 5 * 60 * G_USEC_PER_SEC;

    if (!mm_api_host_valid (host) || client_id == NULL || *client_id == '\0')
    {
        g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                             "Configure an HTTPS host and an OAuth client ID first.");
        return NULL;
    }
    state = oauth_random (error);
    if (state == NULL)
        return NULL;
    verifier = oauth_random (error);
    if (verifier == NULL)
        return NULL;
    login.state = state;
    login.verifier = verifier;

    listener = g_socket_new (G_SOCKET_FAMILY_IPV4, G_SOCKET_TYPE_STREAM, G_SOCKET_PROTOCOL_TCP,
                            error);
    if (listener == NULL || !g_socket_bind (listener, address, TRUE, error)
        || !g_socket_listen (listener, error))
        return NULL;

    g_socket_set_blocking (listener, FALSE);
    curl = http_curl_load (NULL);
    if (curl == NULL)
    {
        g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_FAILED, "Mattermost needs libcurl.");
        return NULL;
    }
    login.worker = http_worker_new (curl, cache, 1024 * 1024, oauth_after_exchange, &login, error);
    if (login.worker == NULL)
        return NULL;

    login.request = g_string_sized_new (4096);
    login.listener = g_steal_pointer (&listener);
    add_select_channel (g_socket_get_fd (login.listener), oauth_accept_callback, &login);

    {
        g_autofree char *client = g_uri_escape_string (client_id, NULL, FALSE);
        g_autofree char *redirect = g_uri_escape_string (OAUTH_REDIRECT_URI, NULL, FALSE);
        g_autofree char *challenge = oauth_challenge (verifier);

        url = g_strdup_printf ("%s%soauth/authorize?response_type=code&client_id=%s&redirect_uri=%s"
                               "&state=%s&code_challenge=%s&code_challenge_method=S256",
                               host, g_str_has_suffix (host, "/") ? "" : "/", client, redirect,
                               state, challenge);
    }

    printf ("Open this link in your browser to sign in through Mattermost:\n\n%s\n\n", url);
    puts ("Waiting for sign-in. Press Ctrl+C to cancel.");
    fflush (stdout);

    while (!login.finished)
    {
        const gint64 remaining = deadline - g_get_monotonic_time ();

        const int ready = remaining > 0 ? tty_wait_select_channels (remaining) : 0;

        if (ready == 0)
        {
            g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_TIMED_OUT, "Sign-in timed out.");
            break;
        }
        if (ready < 0 && errno != EINTR)
        {
            g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                                 "Could not wait for the browser callback.");
            break;
        }
    }

    oauth_close_socket (&login.peer);
    oauth_close_socket (&login.listener);
    http_worker_free (login.worker);
    g_string_free (login.request, TRUE);
    return login.token;
}
