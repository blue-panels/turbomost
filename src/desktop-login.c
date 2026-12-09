/* turbomost: Mattermost Desktop SSO. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <errno.h>
#include <gio/gio.h>
#include <glib-unix.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#include "lib/global.h"
#include "lib/mcconfig.h"
#include "lib/tty/key.h"

#include "desktop-login.h"
#include "src/mm/api.h"
#include "src/mm/json.h"
#include "net/http-worker.h"
#include "oauth.h"

typedef struct
{
    const char *host;
    const char *nonce;
    http_worker_t *worker;
    char *token;
    GString *input;
    gboolean exchanged;
    gboolean finished;
    gboolean cancelled;
    gboolean input_registered;
} desktop_login_t;

/* --------------------------------------------------------------------------------------------- */

char *
desktop_callback_token (const char *host, const char *nonce, const char *uri)
{
    g_autofree char *prefix = NULL;
    g_auto (GStrv) fields = NULL;
    g_autofree char *client = NULL;
    g_autofree char *server = NULL;
    gsize host_len;
    const char *query;
    char **field;

    if (!mm_api_host_valid (host) || nonce == NULL || uri == NULL || strlen (uri) > 8192)
        return NULL;

    host += strlen ("https://");
    host_len = strlen (host);
    while (host_len > 0 && host[host_len - 1] == '/')
        host_len--;
    prefix = g_strdup_printf ("%s://%.*s/login/desktop",
                               g_str_has_prefix (uri, "https://") ? "https" : "mattermost-dev",
                               (int) host_len, host);
    if (!g_str_has_prefix (uri, prefix))
        return NULL;

    query = uri + strlen (prefix);
    if (*query == '/')
        query++;
    if (*query != '?' || strchr (query, '#') != NULL)
        return NULL;

    fields = g_strsplit (query + 1, "&", -1);
    for (field = fields; *field != NULL; field++)
    {
        char **value = NULL;
        const char *text = NULL;

        if (g_str_has_prefix (*field, "client_token="))
        {
            value = &client;
            text = *field + strlen ("client_token=");
        }
        else if (g_str_has_prefix (*field, "server_token="))
        {
            value = &server;
            text = *field + strlen ("server_token=");
        }

        if (value != NULL)
        {
            if (*value != NULL)
                return NULL;
            *value = g_uri_unescape_string (text, NULL);
            if (*value == NULL)
                return NULL;
        }
    }

    if (g_strcmp0 (client, nonce) != 0 || !mm_api_token_valid (server))
        return NULL;
    return g_steal_pointer (&server);
}

/* --------------------------------------------------------------------------------------------- */

static void
desktop_exchange_done (GPtrArray *done, void *data)
{
    desktop_login_t *login = data;
    const http_done_t *result = g_ptr_array_index (done, 0);
    g_autofree char *summary = mm_api_response_summary (result->response);

    puts (summary);
    fflush (stdout);
    login->token = g_strdup (mm_api_session_token (result->response));
    login->finished = TRUE;
    g_ptr_array_free (done, TRUE);
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
desktop_exchange (desktop_login_t *login, const char *uri)
{
    g_autofree char *server = desktop_callback_token (login->host, login->nonce, uri);
    g_autofree char *body = NULL;
    JsonGenerator *generator;
    JsonNode *root;
    JsonObject *object;
    http_request_t *request;

    if (server == NULL)
        return FALSE;

    object = json_object_new ();
    json_object_set_string_member (object, "token", server);
    root = json_node_new (JSON_NODE_OBJECT);
    json_node_take_object (root, object);
    generator = json_generator_new ();
    json_generator_set_root (generator, root);
    body = json_generator_to_data (generator, NULL);
    g_object_unref (generator);
    json_node_unref (root);
    request = mm_api_desktop_request (login->host, body, NULL);
    if (request == NULL)
        return FALSE;

    login->exchanged = TRUE;
    puts ("POST /api/v4/users/login/desktop_token");
    fflush (stdout);
    http_worker_start (login->worker, 1, request);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

static void
desktop_open (GApplication *application, GFile **files, int count, const char *hint, gpointer data)
{
    desktop_login_t *login = data;
    int i;

    (void) application;
    (void) hint;
    if (login->worker == NULL || login->exchanged)
        return;

    for (i = 0; i < count; i++)
    {
        g_autofree char *uri = g_file_get_uri (files[i]);

        if (desktop_exchange (login, uri))
            return;
    }
    fputs ("Ignored a browser callback that did not match this sign-in.\n", stderr);
}

/* --------------------------------------------------------------------------------------------- */

static int
desktop_read_link (int fd, void *data)
{
    desktop_login_t *login = data;
    char buffer[4096];
    ssize_t count;
    char *end;

    count = read (fd, buffer, sizeof (buffer));
    if (count < 0 && errno == EINTR)
        return 0;
    if (count <= 0)
    {
        delete_select_channel (fd);
        login->input_registered = FALSE;
        return 0;
    }
    if (login->exchanged)
        return 0;

    g_string_append_len (login->input, buffer, count);
    end = memchr (login->input->str, '\n', login->input->len);
    if (end == NULL && login->input->len <= 8192)
        return 0;

    if (end != NULL && login->input->len <= 8192)
    {
        *end = '\0';
        g_strstrip (login->input->str);
        if (desktop_exchange (login, login->input->str))
        {
            g_string_truncate (login->input, 0);
            return 1;
        }
    }
    g_string_truncate (login->input, 0);
    fputs ("This link does not match the current sign-in. Copy the final browser address.\n", stderr);
    return 0;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
desktop_cancel (gpointer data)
{
    desktop_login_t *login = data;

    login->cancelled = TRUE;
    return G_SOURCE_CONTINUE;
}

/* --------------------------------------------------------------------------------------------- */

char *
desktop_login (const char *host, GError **error)
{
    g_autofree char *random = oauth_random (error);
    g_autofree char *hex = NULL;
    g_autofree char *nonce = NULL;
    g_autofree char *url = NULL;
    g_autofree char *cache = g_build_filename (mc_config_get_cache_path (), "http", NULL);
    g_autoptr (GApplication) application = NULL;
    g_autoptr (GError) bus_error = NULL;
    const http_curl_t *curl;
    desktop_login_t login = { .host = host };
    const gint64 deadline = g_get_monotonic_time () + 5 * 60 * G_USEC_PER_SEC;
    struct termios saved_mode, hidden_mode;
    gboolean browser_return;
    gboolean hidden = FALSE;
    guint interrupt, terminate;

    if (random == NULL)
        return NULL;

    // Mattermost routes development-client callbacks through a separate URI scheme.
    hex = g_compute_checksum_for_string (G_CHECKSUM_SHA256, random, -1);
    nonce = g_strconcat ("dev-", hex, (char *) NULL);
    login.nonce = nonce;
    application = g_application_new ("org.turbomost.Login", G_APPLICATION_HANDLES_OPEN);
    g_signal_connect (application, "open", G_CALLBACK (desktop_open), &login);
    browser_return = g_application_register (application, NULL, &bus_error)
        && g_application_get_dbus_connection (application) != NULL;
    if (browser_return && g_application_get_is_remote (application))
    {
        g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                             "Another turbomost is already waiting for sign-in.");
        return NULL;
    }

    curl = http_curl_load (NULL);
    if (curl == NULL)
    {
        g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_FAILED, "Mattermost needs libcurl.");
        return NULL;
    }
    login.worker = http_worker_new (curl, cache, 1024 * 1024, desktop_exchange_done, &login, error);
    if (login.worker == NULL)
        return NULL;

    interrupt = g_unix_signal_add (SIGINT, desktop_cancel, &login);
    terminate = g_unix_signal_add (SIGTERM, desktop_cancel, &login);
    if (tcgetattr (STDIN_FILENO, &saved_mode) == 0 && (saved_mode.c_lflag & ICANON) != 0)
    {
        hidden_mode = saved_mode;
        hidden_mode.c_lflag &= ~(ECHO | ECHONL);
        hidden = tcsetattr (STDIN_FILENO, TCSAFLUSH, &hidden_mode) == 0;
        if (hidden)
        {
            login.input = g_string_new (NULL);
            login.input_registered = TRUE;
            add_select_channel (STDIN_FILENO, desktop_read_link, &login);
        }
    }

    if (browser_return || hidden)
    {
        url = g_strconcat (host, g_str_has_suffix (host, "/") ? "" : "/",
                           "oauth/gitlab/login?desktop_token=", nonce, (char *) NULL);
        printf ("Open this link to sign in through GitLab:\n\n%s\n\n", url);
        if (browser_return)
            puts ("Choose turbomost if the browser asks which app should receive the result.");
        if (hidden)
        {
            puts ("If the browser does not return, copy the address of the sign-in success page.");
            puts ("Paste it here and press Enter. No need to look up MMAUTHTOKEN.");
            puts ("The pasted link is hidden.");
        }
        puts ("Waiting for sign-in. Press Ctrl+C to cancel.");
        fflush (stdout);

        while (!login.finished && !login.cancelled && g_get_monotonic_time () < deadline)
        {
            int ready;

            // The session bus is dispatched by GLib; the HTTP worker uses the tty select channels.
            (void) g_main_context_iteration (NULL, FALSE);
            if (login.finished || login.cancelled)
                break;
            ready = tty_wait_select_channels (100 * 1000);
            if (ready < 0 && errno != EINTR)
                break;
        }
    }
    else
        g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                             "Open a terminal to paste the browser address, or use a desktop session bus.");
    if (login.input_registered)
        delete_select_channel (STDIN_FILENO);
    if (hidden)
    {
        (void) tcsetattr (STDIN_FILENO, TCSAFLUSH, &saved_mode);
        g_string_free (login.input, TRUE);
    }
    g_source_remove (interrupt);
    g_source_remove (terminate);
    http_worker_free (login.worker);

    if (login.token == NULL && (browser_return || hidden))
        g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                             login.cancelled ? "Sign-in cancelled."
                             : login.finished ? "Mattermost did not return a session token."
                             : "No GitLab sign-in result received. Try a new sign-in link.");
    return login.token;
}
