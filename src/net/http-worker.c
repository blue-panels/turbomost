/*
   The http plugin: the thread that owns libcurl.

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

/** \file http-worker.c
 *  \brief Source: the thread of the http plugin
 *
 *  The editor gives the thread its commands, start and cancel, in a queue and wakes it with
 *  curl_multi_wakeup (); the thread runs the transfers of a multi handle of libcurl, and puts
 *  each one that ends in a queue of its own, telling the editor by a byte in a pipe its loop
 *  watches.  Only the thread touches libcurl after the start; only the editor touches what the
 *  queue gives back.  The queues are the truth: the byte only wakes, one for any number of
 *  requests ended.
 */

#include <config.h>

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>

#include "lib/global.h"
#include "lib/tty/key.h"  // add_select_channel ()

#include "http-redirect.h"
#include "http-worker.h"

/*** global variables ****************************************************************************/

/*** file scope macro definitions ****************************************************************/

/* How long the thread sleeps in curl_multi_poll () when nothing wakes it */
#define HTTP_WORKER_POLL_MS 1000

/*** file scope type declarations ****************************************************************/

typedef enum
{
    HTTP_COMMAND_START,
    HTTP_COMMAND_CANCEL
} http_command_type_t;

typedef struct
{
    http_command_type_t type;
    guint64 id;
    http_request_t *request;  // START
} http_command_t;

/* A transfer of the thread: a request and the hops of its redirects */
typedef struct
{
    guint64 id;
    http_request_t *request;  // as the hop that runs has it
    CURL *easy;
    struct curl_slist *headers;
    http_response_t *response;
    struct http_worker_t *worker;
    gint64 started;
    gint64 deadline;   // of the whole of it, hops and all: monotonic
    GHashTable *seen;  // "METHOD URL" of the hops
    int hops;
    const char *failed;  // the kind of an error of the plugin's own, NULL for none
    char *failure;       // and its message
    char error[HTTP_CURL_ERROR_SIZE];
} http_transfer_t;

struct http_worker_t
{
    const http_curl_t *curl;
    http_worker_done_fn done_fn;
    void *done_data;

    int fds[2];  // the thread writes a byte to wake the editor
    GThread *thread;
    char *spill_dir;         // where large bodies go
    http_body_kept_t *kept;  // the bytes of the bodies, all of them

    // what the lock keeps
    GMutex lock;
    GQueue commands;  // http_command_t
    GPtrArray *done;  // http_done_t
    gboolean woken;   // a byte is in the pipe, not read yet
    gboolean stop;    // the thread has to end
    CURLM *multi;     // NULL once the thread has let it go: no wakeup then

    // the thread's own
    GHashTable *transfers;  // id -> http_transfer_t
};

/*** forward declarations (file scope functions) *************************************************/

/*** file scope variables ************************************************************************/

/* --------------------------------------------------------------------------------------------- */
/*** file scope functions ************************************************************************/
/* --------------------------------------------------------------------------------------------- */

static void
http_command_free (gpointer data)
{
    http_command_t *command = (http_command_t *) data;

    http_request_free (command->request);
    g_free (command);
}

/* --------------------------------------------------------------------------------------------- */

/* Wake the thread; under the lock */
static void
http_worker_wake (http_worker_t *worker)
{
    if (worker->multi != NULL)
        (void) worker->curl->curl_multi_wakeup (worker->multi);
}

/* --------------------------------------------------------------------------------------------- */

static void
http_worker_command (http_worker_t *worker, http_command_type_t type, guint64 id,
                     http_request_t *request)
{
    http_command_t *command = g_new0 (http_command_t, 1);

    command->type = type;
    command->id = id;
    command->request = request;
    g_mutex_lock (&worker->lock);
    g_queue_push_tail (&worker->commands, command);
    http_worker_wake (worker);
    g_mutex_unlock (&worker->lock);
}

/* --------------------------------------------------------------------------------------------- */
/* The thread */
/* --------------------------------------------------------------------------------------------- */

/* An error of the plugin's own in a callback of libcurl: the transfer stops there */
static size_t
http_transfer_fail (http_transfer_t *t, const char *kind, char *message)
{
    if (t->failed == NULL)
    {
        t->failed = kind;
        t->failure = message;
    }
    else
        g_free (message);
    return 0;
}

/* --------------------------------------------------------------------------------------------- */

static size_t
http_transfer_body (char *ptr, size_t size, size_t nmemb, void *userdata)
{
    http_transfer_t *t = (http_transfer_t *) userdata;
    const size_t len = size * nmemb;

    http_worker_t *worker = t->worker;
    GError *error = NULL;

    // the bytes as they are once decoded: gzip cannot grow past the limit
    if (len > t->request->max_response_bytes - t->response->body->size)
        return http_transfer_fail (t, "limit",
                                   g_strdup ("the body of the response is larger than "
                                             "max_response_bytes"));
    if (!http_body_append (t->response->body, ptr, len, worker->spill_dir, &error))
    {
        const char *kind = error->code == HTTP_BODY_ERROR_LIMIT ? "limit" : "io";
        char *message = g_strdup (error->message);

        g_error_free (error);
        return http_transfer_fail (t, kind, message);
    }
    return len;
}

/* --------------------------------------------------------------------------------------------- */

static size_t
http_transfer_header (char *ptr, size_t size, size_t nmemb, void *userdata)
{
    http_transfer_t *t = (http_transfer_t *) userdata;
    const size_t len = size * nmemb;

    t->response->header_bytes += len;
    if (t->response->header_bytes > HTTP_HEADER_BYTES_MAX)
        return http_transfer_fail (t, "limit", g_strdup ("the head of the response is too large"));
    http_response_header_line (t->response, ptr, len);
    return len;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
http_request_has_header (const http_request_t *request, const char *name)
{
    guint i;

    for (i = 0; i < request->headers->len; i++)
    {
        const http_header_t *h = (const http_header_t *) g_ptr_array_index (request->headers, i);

        if (g_ascii_strcasecmp (h->name, name) == 0)
            return TRUE;
    }
    return FALSE;
}

/* --------------------------------------------------------------------------------------------- */

/* --------------------------------------------------------------------------------------------- */

static void
http_transfer_add_header (const http_curl_t *curl, http_transfer_t *t, const char *line)
{
    struct curl_slist *list = curl->curl_slist_append (t->headers, line);

    if (list != NULL)
        t->headers = list;
}

/* --------------------------------------------------------------------------------------------- */

/* The easy handle of a request; FALSE when libcurl has none */
static gboolean
http_transfer_setup (const http_curl_t *curl, http_transfer_t *t)
{
    const http_request_t *request = t->request;
    CURL *easy;
    guint i;

    easy = curl->curl_easy_init ();
    if (easy == NULL)
        return FALSE;
    t->easy = easy;

    curl->curl_easy_setopt (easy, HTTP_CURLOPT_URL, request->url);
    curl->curl_easy_setopt (easy, HTTP_CURLOPT_PROTOCOLS,
                            HTTP_CURLPROTO_HTTP | HTTP_CURLPROTO_HTTPS);
    curl->curl_easy_setopt (easy, HTTP_CURLOPT_REDIR_PROTOCOLS,
                            HTTP_CURLPROTO_HTTP | HTTP_CURLPROTO_HTTPS);
    // the redirects are the plugin's to follow, by its rules
    curl->curl_easy_setopt (easy, HTTP_CURLOPT_FOLLOWLOCATION, 0L);
    curl->curl_easy_setopt (easy, HTTP_CURLOPT_NOSIGNAL, 1L);
    // a cancel, or the end, while the thread of libcurl looks a name up: it is left to end by
    // itself, not waited for (libcurl 7.87 and later; an older one waits)
    curl->curl_easy_setopt (easy, HTTP_CURLOPT_QUICK_EXIT, 1L);
    curl->curl_easy_setopt (easy, HTTP_CURLOPT_SSL_VERIFYPEER, 1L);
    curl->curl_easy_setopt (easy, HTTP_CURLOPT_SSL_VERIFYHOST, 2L);
    // no proxy, not even of the environment, until one is set up in the open
    curl->curl_easy_setopt (easy, HTTP_CURLOPT_PROXY, "");
    // every encoding libcurl knows, the body decoded
    curl->curl_easy_setopt (easy, HTTP_CURLOPT_ACCEPT_ENCODING, "");
    // the time left of the whole request, whatever hop this is
    {
        const long left = (long) MAX (1, (t->deadline - g_get_monotonic_time ()) / 1000);

        curl->curl_easy_setopt (easy, HTTP_CURLOPT_TIMEOUT_MS, left);
        curl->curl_easy_setopt (easy, HTTP_CURLOPT_CONNECTTIMEOUT_MS,
                                MIN (left, request->connect_timeout_ms));
    }
    if (request->http_version != HTTP_CURL_HTTP_VERSION_NONE)
        curl->curl_easy_setopt (easy, HTTP_CURLOPT_HTTP_VERSION, request->http_version);
    // the cookies of the session, each with its site: libcurl sends them only there
    if (request->jar != NULL)
    {
        curl->curl_easy_setopt (easy, HTTP_CURLOPT_SHARE, request->jar->share);
        curl->curl_easy_setopt (easy, HTTP_CURLOPT_COOKIEFILE, "");
    }
    if (request->auth != 0)
    {
        curl->curl_easy_setopt (easy, HTTP_CURLOPT_HTTPAUTH, request->auth);
        curl->curl_easy_setopt (easy, HTTP_CURLOPT_USERNAME, request->user);
        curl->curl_easy_setopt (easy, HTTP_CURLOPT_PASSWORD, request->password);
    }
    curl->curl_easy_setopt (easy, HTTP_CURLOPT_ERRORBUFFER, t->error);
    curl->curl_easy_setopt (easy, HTTP_CURLOPT_WRITEFUNCTION,
                            (http_curl_write_fn) http_transfer_body);
    curl->curl_easy_setopt (easy, HTTP_CURLOPT_WRITEDATA, t);
    curl->curl_easy_setopt (easy, HTTP_CURLOPT_HEADERFUNCTION,
                            (http_curl_write_fn) http_transfer_header);
    curl->curl_easy_setopt (easy, HTTP_CURLOPT_HEADERDATA, t);
    curl->curl_easy_setopt (easy, HTTP_CURLOPT_PRIVATE, t);

    if (strcmp (request->method, "HEAD") == 0)
        curl->curl_easy_setopt (easy, HTTP_CURLOPT_NOBODY, 1L);
    else if (strcmp (request->method, "GET") == 0 && request->body == NULL)
        curl->curl_easy_setopt (easy, HTTP_CURLOPT_HTTPGET, 1L);
    else
    {
        // POST with no body still says Content-Length: 0
        if (request->body != NULL || strcmp (request->method, "POST") == 0)
        {
            gsize len = 0;
            const void *data = request->body != NULL ? g_bytes_get_data (request->body, &len) : "";

            curl->curl_easy_setopt (easy, HTTP_CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t) len);
            curl->curl_easy_setopt (easy, HTTP_CURLOPT_POSTFIELDS, data != NULL ? data : "");
        }
        if (strcmp (request->method, "POST") != 0)
            curl->curl_easy_setopt (easy, HTTP_CURLOPT_CUSTOMREQUEST, request->method);
    }

    for (i = 0; i < request->headers->len; i++)
    {
        const http_header_t *h = (const http_header_t *) g_ptr_array_index (request->headers, i);
        // "Name;" is how libcurl sends a header with no value; "Name:" would take it away
        char *line = *h->value == '\0' ? g_strconcat (h->name, ";", (char *) NULL)
                                       : g_strconcat (h->name, ": ", h->value, (char *) NULL);

        http_transfer_add_header (curl, t, line);
        g_free (line);
    }
    // no headers of libcurl's own the user did not ask for: a type of form for a body, a wait for
    // 100 Continue before a large one
    if (request->body != NULL && !http_request_has_header (request, "Content-Type"))
        http_transfer_add_header (curl, t, "Content-Type:");
    if (!http_request_has_header (request, "Expect"))
        http_transfer_add_header (curl, t, "Expect:");
    if (t->headers != NULL)
        curl->curl_easy_setopt (easy, HTTP_CURLOPT_HTTPHEADER, t->headers);

    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

static const char *
http_error_kind (CURLcode code)
{
    switch (code)
    {
    case HTTP_CURLE_UNSUPPORTED_PROTOCOL:
    case HTTP_CURLE_URL_MALFORMAT:
        return "invalid_request";
    case HTTP_CURLE_COULDNT_RESOLVE_PROXY:
    case HTTP_CURLE_COULDNT_RESOLVE_HOST:
        return "dns";
    case HTTP_CURLE_COULDNT_CONNECT:
        return "connect";
    case HTTP_CURLE_OPERATION_TIMEDOUT:
        return "timeout";
    case HTTP_CURLE_SSL_CONNECT_ERROR:
    case HTTP_CURLE_SSL_ENGINE_NOTFOUND:
    case HTTP_CURLE_SSL_CERTPROBLEM:
    case HTTP_CURLE_SSL_CIPHER:
    case HTTP_CURLE_PEER_FAILED_VERIFICATION:
    case HTTP_CURLE_USE_SSL_FAILED:
    case HTTP_CURLE_SSL_CACERT_BADFILE:
    case HTTP_CURLE_SSL_SHUTDOWN_FAILED:
    case HTTP_CURLE_SSL_CRL_BADFILE:
    case HTTP_CURLE_SSL_ISSUER_ERROR:
    case HTTP_CURLE_SSL_PINNEDPUBKEYNOTMATCH:
    case HTTP_CURLE_SSL_INVALIDCERTSTATUS:
        return "tls";
    default:
        return "io";
    }
}

/* --------------------------------------------------------------------------------------------- */

/* Put a transfer that has ended in the queue of the editor, and free the rest of it */
static void
http_transfer_end (http_worker_t *worker, http_transfer_t *t, http_state_t state, CURLcode code)
{
    const http_curl_t *curl = worker->curl;
    http_response_t *response = t->response;
    http_done_t *done;
    gboolean wake;

    response->state = state;
    response->total_ms = (double) (g_get_monotonic_time () - t->started) / 1000.0;
    response->url = http_redirect_trace_url (curl, t->request->url);
    if (t->easy != NULL)
    {
        long status = 0, version = 0;

        if (curl->curl_easy_getinfo (t->easy, HTTP_CURLINFO_RESPONSE_CODE, &status)
            == HTTP_CURLE_OK)
            response->status = status;
        if (curl->curl_easy_getinfo (t->easy, HTTP_CURLINFO_HTTP_VERSION, &version)
            == HTTP_CURLE_OK)
            response->http_version = version == HTTP_CURL_HTTP_VERSION_1_0 ? 10
                : version == HTTP_CURL_HTTP_VERSION_1_1                    ? 11
                : version == HTTP_CURL_HTTP_VERSION_2_0                    ? 20
                : version == 30                                            ? 30
                                                                           : 0;
    }
    if (state == HTTP_STATE_ERROR)
    {
        const char *message;

        if (t->failed != NULL)
        {
            response->error_kind = t->failed;
            message = t->failure;
        }
        else
        {
            response->error_kind = t->easy == NULL ? "internal" : http_error_kind (code);
            message = t->error[0] != '\0' ? t->error
                : t->easy == NULL         ? "libcurl has no handle for the request"
                                          : curl->curl_easy_strerror (code);
        }
        response->error = http_text_clean (message, strlen (message));
    }

    if (t->easy != NULL)
    {
        (void) curl->curl_multi_remove_handle (worker->multi, t->easy);
        curl->curl_easy_cleanup (t->easy);
    }
    if (t->headers != NULL)
        curl->curl_slist_free_all (t->headers);
    http_request_free (t->request);
    g_hash_table_destroy (t->seen);
    g_free (t->failure);

    done = g_new (http_done_t, 1);
    done->id = t->id;
    done->response = response;
    g_hash_table_remove (worker->transfers, &t->id);
    g_free (t);

    g_mutex_lock (&worker->lock);
    g_ptr_array_add (worker->done, done);
    wake = !worker->woken;
    worker->woken = TRUE;
    g_mutex_unlock (&worker->lock);

    if (wake)
    {
        const char byte = 1;
        ssize_t written;

        // a full pipe has a byte already: the editor reads the queue all the same
        do
            written = write (worker->fds[1], &byte, 1);
        while (written < 0 && errno == EINTR);
    }
}

/* --------------------------------------------------------------------------------------------- */

static void
http_worker_begin (http_worker_t *worker, guint64 id, http_request_t *request)
{
    const http_curl_t *curl = worker->curl;
    http_transfer_t *t = g_new0 (http_transfer_t, 1);

    t->id = id;
    t->worker = worker;
    t->request = request;
    t->response = http_response_new (worker->kept);
    t->started = g_get_monotonic_time ();
    t->deadline = t->started + (gint64) request->timeout_ms * 1000;
    t->seen = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
    g_hash_table_add (t->seen, g_strconcat (request->method, " ", request->url, (char *) NULL));
    g_hash_table_insert (worker->transfers, &t->id, t);

    if (!http_transfer_setup (curl, t))
        http_transfer_end (worker, t, HTTP_STATE_ERROR, HTTP_CURLE_OK);
    else if (curl->curl_multi_add_handle (worker->multi, t->easy) != 0)
    {
        curl->curl_easy_cleanup (t->easy);
        t->easy = NULL;
        http_transfer_end (worker, t, HTTP_STATE_ERROR, HTTP_CURLE_OK);
    }
}

/* --------------------------------------------------------------------------------------------- */

/* Take the commands of the editor; FALSE when the thread has to end */
static gboolean
http_worker_commands (http_worker_t *worker)
{
    GQueue commands = G_QUEUE_INIT;
    gboolean stop;
    http_command_t *command;

    g_mutex_lock (&worker->lock);
    commands = worker->commands;
    g_queue_init (&worker->commands);
    stop = worker->stop;
    g_mutex_unlock (&worker->lock);

    while ((command = (http_command_t *) g_queue_pop_head (&commands)) != NULL)
    {
        if (command->type == HTTP_COMMAND_START && !stop)
        {
            http_worker_begin (worker, command->id, command->request);
            command->request = NULL;
        }
        else if (command->type == HTTP_COMMAND_CANCEL)
        {
            http_transfer_t *t =
                (http_transfer_t *) g_hash_table_lookup (worker->transfers, &command->id);

            // one that has ended is in the queue of the editor already: the cancel loses
            if (t != NULL)
                http_transfer_end (worker, t, HTTP_STATE_CANCELLED, HTTP_CURLE_OK);
        }
        http_command_free (command);
    }
    return !stop;
}

/* --------------------------------------------------------------------------------------------- */

/* The request of the next hop: its method and URL, and without its body when the method has
   changed */
static void
http_transfer_next_request (http_request_t *request, const char *method, const char *url,
                            gboolean keep_body)
{
    char *m = g_strdup (method);

    g_free (request->method);
    request->method = m;
    g_free (request->url);
    request->url = g_strdup (url);
    if (!keep_body)
    {
        guint i = 0;

        if (request->body != NULL)
            g_bytes_unref (request->body);
        request->body = NULL;
        while (i < request->headers->len)
        {
            const http_header_t *h =
                (const http_header_t *) g_ptr_array_index (request->headers, i);

            if (http_redirect_body_header (h->name))
                g_ptr_array_remove_index (request->headers, i);
            else
                i++;
        }
    }
}

/* --------------------------------------------------------------------------------------------- */

/* A response that has come: the next hop when it is a redirect the rules follow, TRUE then; an
   error when they do not, TRUE too; FALSE for a response to keep */
static gboolean
http_transfer_redirect (http_worker_t *worker, http_transfer_t *t)
{
    const http_curl_t *curl = worker->curl;
    http_request_t *request = t->request;
    long status = 0;
    char *location = NULL, *next, *key;
    const char *refused, *method;
    gboolean keep_body;
    http_hop_t *hop;

    if (!request->follow
        || curl->curl_easy_getinfo (t->easy, HTTP_CURLINFO_RESPONSE_CODE, &status) != HTTP_CURLE_OK
        || !http_redirect_status (status)
        || curl->curl_easy_getinfo (t->easy, HTTP_CURLINFO_REDIRECT_URL, &location) != HTTP_CURLE_OK
        || location == NULL)
        return FALSE;
    next = g_strdup (location);  // libcurl's, gone with the handle

    method = http_redirect_method (request->method, status, &keep_body);
    key = g_strconcat (method, " ", next, (char *) NULL);
    refused = http_redirect_refused (curl, request->url, next);
    if (refused != NULL)
    {
        char *to = http_redirect_trace_url (curl, next);

        http_transfer_fail (t, "redirect_policy",
                            g_strdup_printf ("a redirect to %s is not followed: %s", to, refused));
        g_free (to);
    }
    else if (t->hops >= request->max_redirects)
        http_transfer_fail (t, "redirect_policy",
                            g_strdup_printf ("more than %d redirects", request->max_redirects));
    else if (g_hash_table_contains (t->seen, key))
        http_transfer_fail (t, "redirect_policy", g_strdup ("the redirects go round"));
    else if (g_get_monotonic_time () >= t->deadline)
        http_transfer_fail (t, "timeout", g_strdup ("the time of the request is over"));
    if (t->failed != NULL)
    {
        g_free (key);
        g_free (next);
        http_transfer_end (worker, t, HTTP_STATE_ERROR, HTTP_CURLE_OK);
        return TRUE;
    }

    // the hop that was, in the trace; then the next one from nothing
    hop = g_new (http_hop_t, 1);
    hop->method = g_strdup (request->method);
    hop->url = http_redirect_trace_url (curl, request->url);
    hop->status = status;
    g_ptr_array_add (t->response->trace, hop);
    t->hops++;
    g_hash_table_add (t->seen, key);

    (void) curl->curl_multi_remove_handle (worker->multi, t->easy);
    curl->curl_easy_cleanup (t->easy);
    t->easy = NULL;
    if (t->headers != NULL)
        curl->curl_slist_free_all (t->headers);
    t->headers = NULL;
    t->error[0] = '\0';
    http_response_next_hop (t->response);
    http_transfer_next_request (request, method, next, keep_body);
    g_free (next);

    if (!http_transfer_setup (curl, t) || curl->curl_multi_add_handle (worker->multi, t->easy) != 0)
    {
        if (t->easy != NULL)
            curl->curl_easy_cleanup (t->easy);
        t->easy = NULL;
        http_transfer_end (worker, t, HTTP_STATE_ERROR, HTTP_CURLE_OK);
    }
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

static void
http_worker_finished (http_worker_t *worker)
{
    const http_curl_t *curl = worker->curl;
    http_curl_msg_t *msg;
    int left;

    while ((msg = curl->curl_multi_info_read (worker->multi, &left)) != NULL)
    {
        http_transfer_t *t = NULL;

        if (msg->msg != HTTP_CURLMSG_DONE)
            continue;
        // msg is gone once the handle is removed: what it holds is taken first
        {
            CURL *easy = msg->easy_handle;
            const CURLcode code = msg->data.result;

            (void) curl->curl_easy_getinfo (easy, HTTP_CURLINFO_PRIVATE, &t);
            if (t == NULL)
                continue;
            if (code != HTTP_CURLE_OK)
                http_transfer_end (worker, t, HTTP_STATE_ERROR, code);
            else if (!http_transfer_redirect (worker, t))
                http_transfer_end (worker, t, HTTP_STATE_COMPLETE, code);
        }
    }
}

/* --------------------------------------------------------------------------------------------- */

static gpointer
http_worker_thread (gpointer data)
{
    http_worker_t *worker = (http_worker_t *) data;
    const http_curl_t *curl = worker->curl;
    sigset_t pipe_signal;
    GHashTableIter iter;
    gpointer value;
    CURLM *multi;

    // a write to a socket the peer has closed: EPIPE, not the end of the editor.  The signal stays
    // pending in this thread, blocked, and goes with it; the process keeps its own disposition,
    // which the debugger changes for a while.
    sigemptyset (&pipe_signal);
    sigaddset (&pipe_signal, SIGPIPE);
    pthread_sigmask (SIG_BLOCK, &pipe_signal, NULL);

    while (http_worker_commands (worker))
    {
        int running = 0;

        (void) curl->curl_multi_perform (worker->multi, &running);
        http_worker_finished (worker);
        (void) curl->curl_multi_poll (worker->multi, NULL, 0, HTTP_WORKER_POLL_MS, NULL);
    }

    // the end: what runs is cancelled, for nobody to read
    g_hash_table_iter_init (&iter, worker->transfers);
    while (g_hash_table_iter_next (&iter, NULL, &value))
    {
        g_hash_table_iter_steal (&iter);
        http_transfer_end (worker, (http_transfer_t *) value, HTTP_STATE_CANCELLED, HTTP_CURLE_OK);
    }

    g_mutex_lock (&worker->lock);
    multi = worker->multi;
    worker->multi = NULL;
    g_mutex_unlock (&worker->lock);
    (void) curl->curl_multi_cleanup (multi);
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */
/* The editor */
/* --------------------------------------------------------------------------------------------- */

/* The byte of the thread: the requests that have ended */
static int
http_worker_woken (int fd, void *data)
{
    http_worker_t *worker = (http_worker_t *) data;
    char bytes[64];
    GPtrArray *done;

    // the byte first, then the queue: a request that ends after it writes a byte again
    while (read (fd, bytes, sizeof (bytes)) > 0)
        ;
    g_mutex_lock (&worker->lock);
    worker->woken = FALSE;
    done = worker->done;
    worker->done = g_ptr_array_new_with_free_func (http_done_free);
    g_mutex_unlock (&worker->lock);

    if (done->len != 0)
    {
        worker->done_fn (done, worker->done_data);
        return 1;  // Return to the dialog so it can flush the updated view.
    }
    g_ptr_array_free (done, TRUE);
    return 0;
}

/* --------------------------------------------------------------------------------------------- */
/*** public functions ****************************************************************************/
/* --------------------------------------------------------------------------------------------- */

http_worker_t *
http_worker_new (const http_curl_t *curl, const char *spill_dir, gint quota,
                 http_worker_done_fn done, void *data, GError **error)
{
    http_worker_t *worker;
    int i;

    worker = g_new0 (http_worker_t, 1);
    worker->curl = curl;
    worker->spill_dir = g_strdup (spill_dir);
    worker->kept = http_body_kept_new (quota);
    worker->done_fn = done;
    worker->done_data = data;
    worker->fds[0] = worker->fds[1] = -1;

    if (pipe (worker->fds) != 0)
    {
        g_set_error (error, G_FILE_ERROR, g_file_error_from_errno (errno), "pipe: %s",
                     g_strerror (errno));
        http_body_kept_unref (worker->kept);
        g_free (worker->spill_dir);
        g_free (worker);
        return NULL;
    }
    for (i = 0; i < 2; i++)
    {
        (void) fcntl (worker->fds[i], F_SETFL, fcntl (worker->fds[i], F_GETFL) | O_NONBLOCK);
        (void) fcntl (worker->fds[i], F_SETFD, FD_CLOEXEC);
    }

    worker->multi = curl->curl_multi_init ();
    if (worker->multi == NULL)
    {
        g_set_error_literal (error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "curl_multi_init failed");
        close (worker->fds[0]);
        close (worker->fds[1]);
        http_body_kept_unref (worker->kept);
        g_free (worker->spill_dir);
        g_free (worker);
        return NULL;
    }
    (void) curl->curl_multi_setopt (worker->multi, HTTP_CURLMOPT_MAX_TOTAL_CONNECTIONS,
                                    (long) HTTP_WORKER_PARALLEL);

    g_mutex_init (&worker->lock);
    g_queue_init (&worker->commands);
    worker->done = g_ptr_array_new_with_free_func (http_done_free);
    worker->transfers = g_hash_table_new (g_int64_hash, g_int64_equal);

    add_select_channel (worker->fds[0], http_worker_woken, worker);
    worker->thread = g_thread_new ("http", http_worker_thread, worker);
    return worker;
}

/* --------------------------------------------------------------------------------------------- */

void
http_worker_free (http_worker_t *worker)
{
    if (worker == NULL)
        return;

    g_mutex_lock (&worker->lock);
    worker->stop = TRUE;
    http_worker_wake (worker);
    g_mutex_unlock (&worker->lock);
    // a lookup of a name is not waited for: QUICK_EXIT, with libcurl 7.87 and later
    g_thread_join (worker->thread);

    delete_select_channel (worker->fds[0]);
    close (worker->fds[0]);
    close (worker->fds[1]);
    g_queue_clear_full (&worker->commands, http_command_free);
    g_ptr_array_free (worker->done, TRUE);
    g_hash_table_destroy (worker->transfers);
    g_mutex_clear (&worker->lock);
    http_body_kept_unref (worker->kept);
    g_free (worker->spill_dir);
    g_free (worker);
}

/* --------------------------------------------------------------------------------------------- */

void
http_worker_start (http_worker_t *worker, guint64 id, http_request_t *request)
{
    http_worker_command (worker, HTTP_COMMAND_START, id, request);
}

/* --------------------------------------------------------------------------------------------- */

void
http_worker_cancel (http_worker_t *worker, guint64 id)
{
    http_worker_command (worker, HTTP_COMMAND_CANCEL, id, NULL);
}

/* --------------------------------------------------------------------------------------------- */

void
http_done_free (gpointer data)
{
    http_done_t *done = (http_done_t *) data;

    http_response_free (done->response);
    g_free (done);
}

/* --------------------------------------------------------------------------------------------- */
