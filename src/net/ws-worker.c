/* turbomost: WebSocket transport. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <string.h>
#include <unistd.h>

#include "lib/tty/key.h"

#include "http-request.h"
#include "ws-worker.h"

#define WS_MAX_MESSAGE (1024 * 1024)
#define WS_MAX_EVENTS 512
#define WS_POLL_MS 250
#define WS_MAX_OUTGOING 16

typedef struct
{
    ws_event_t event;
    char *text;
} ws_notification_t;

struct ws_worker_t
{
    const http_curl_t *curl;
    char *url;
    char *challenge;
    ws_notify_fn notify;
    void *data;
    int pipe[2];
    GThread *thread;
    GMutex lock;
    GCond stopped;
    gint stopping;
    GQueue events;
    GQueue outgoing;  // texts to be sent
};

static void
ws_notification_free (gpointer data)
{
    ws_notification_t *notification = data;

    g_free (notification->text);
    g_free (notification);
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
ws_publish (ws_worker_t *worker, ws_event_t event, const char *text)
{
    ws_notification_t *notification;
    gboolean wake;

    g_mutex_lock (&worker->lock);
    if (event == WS_TEXT && g_queue_get_length (&worker->events) >= WS_MAX_EVENTS)
    {
        g_mutex_unlock (&worker->lock);
        return FALSE;
    }

    wake = g_queue_is_empty (&worker->events);
    notification = g_new (ws_notification_t, 1);
    notification->event = event;
    notification->text = g_strdup (text);
    g_queue_push_tail (&worker->events, notification);
    g_mutex_unlock (&worker->lock);

    if (wake)
    {
        ssize_t count;

        do
            count = write (worker->pipe[1], "w", 1);
        while (count < 0 && errno == EINTR);
    }
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

static int
ws_dispatch (int fd, void *data)
{
    ws_worker_t *worker = data;
    ws_notification_t *notification;
    GQueue events;
    char buffer[128];
    ssize_t count;

    do
        count = read (fd, buffer, sizeof (buffer));
    while (count > 0 || (count < 0 && errno == EINTR));

    g_mutex_lock (&worker->lock);
    events = worker->events;
    g_queue_init (&worker->events);
    g_mutex_unlock (&worker->lock);

    while ((notification = g_queue_pop_head (&events)) != NULL)
    {
        if (!g_atomic_int_get (&worker->stopping))
            worker->notify (notification->event, notification->text, worker->data);
        ws_notification_free (notification);
    }
    return 1;
}

/* --------------------------------------------------------------------------------------------- */

static int
ws_progress (void *data, curl_off_t total_down, curl_off_t down, curl_off_t total_up, curl_off_t up)
{
    ws_worker_t *worker = data;

    (void) total_down;
    (void) down;
    (void) total_up;
    (void) up;
    return g_atomic_int_get (&worker->stopping);
}

/* --------------------------------------------------------------------------------------------- */

static size_t
ws_header (char *data, size_t size, size_t count, void *info)
{
    http_response_t *response = info;
    const size_t len = size * count;

    http_response_header_line (response, data, len);
    return response->header_bytes <= HTTP_HEADER_BYTES_MAX ? len : 0;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
ws_poll (ws_worker_t *worker, int fd, short events, gint64 deadline)
{
    struct pollfd pfd = { fd, events, 0 };

    while (!g_atomic_int_get (&worker->stopping))
    {
        int ready;
        const gint64 remaining = deadline - g_get_monotonic_time ();

        if (remaining <= 0)
            return FALSE;

        ready = poll (&pfd, 1, (int) MIN (WS_POLL_MS, (remaining + 999) / 1000));
        if (ready > 0)
            return (pfd.revents & events) != 0;
        if (ready < 0 && errno != EINTR)
            return FALSE;
    }
    return FALSE;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
ws_send_frame (ws_worker_t *worker, CURL *easy, int fd, const char *text, unsigned int flags)
{
    const size_t len = strlen (text);
    const gint64 deadline = g_get_monotonic_time () + 10 * G_USEC_PER_SEC;
    size_t offset = 0;

    do
    {
        size_t sent = 0;
        CURLcode code =
            worker->curl->curl_ws_send (easy, text + offset, len - offset, &sent, 0, flags);

        offset += sent;
        if (code == HTTP_CURLE_OK && offset == len)
            return TRUE;
        if ((code != HTTP_CURLE_OK && code != HTTP_CURLE_AGAIN)
            || !ws_poll (worker, fd, POLLOUT, deadline))
            return FALSE;
    }
    while (offset <= len);

    return FALSE;
}

/* --------------------------------------------------------------------------------------------- */

/* Send what waits. FALSE if the connection is broken */
static gboolean
ws_send_waiting (ws_worker_t *worker, CURL *easy, int fd)
{
    while (TRUE)
    {
        g_autofree char *text = NULL;

        g_mutex_lock (&worker->lock);
        text = g_queue_pop_head (&worker->outgoing);
        g_mutex_unlock (&worker->lock);
        if (text == NULL)
            return TRUE;
        if (!ws_send_frame (worker, easy, fd, text, HTTP_CURLWS_TEXT))
            return FALSE;
    }
}

/* --------------------------------------------------------------------------------------------- */

static void
ws_receive (ws_worker_t *worker, CURL *easy, int fd)
{
    GString *message = g_string_new (NULL);
    gboolean text = FALSE;
    gint64 last_frame = g_get_monotonic_time ();
    gint64 last_ping = last_frame;

    while (!g_atomic_int_get (&worker->stopping))
    {
        char buffer[8192];
        const http_curl_ws_frame_t *frame = NULL;
        size_t received = 0;
        const gint64 now = g_get_monotonic_time ();
        CURLcode code;

        if (!ws_send_waiting (worker, easy, fd))
            break;
        code = worker->curl->curl_ws_recv (easy, buffer, sizeof (buffer), &received, &frame);

        if (code == HTTP_CURLE_AGAIN)
        {
            if (now - last_frame >= 90 * G_USEC_PER_SEC)
                break;
            if (now - last_ping >= 30 * G_USEC_PER_SEC)
            {
                if (!ws_send_frame (worker, easy, fd, "", HTTP_CURLWS_PING))
                    break;
                last_ping = now;
            }
            (void) ws_poll (worker, fd, POLLIN, now + WS_POLL_MS * 1000);
            continue;
        }
        if (code != HTTP_CURLE_OK || frame == NULL || (frame->flags & HTTP_CURLWS_CLOSE) != 0)
            break;

        last_frame = now;
        if ((frame->flags & (HTTP_CURLWS_TEXT | HTTP_CURLWS_BINARY)) == 0)
            continue;

        if (message->len == 0)
            text = (frame->flags & HTTP_CURLWS_TEXT) != 0;

        if (message->len + received > WS_MAX_MESSAGE || memchr (buffer, '\0', received) != NULL)
            break;
        g_string_append_len (message, buffer, (gssize) received);

        if (frame->bytesleft == 0 && (frame->flags & HTTP_CURLWS_CONT) == 0)
        {
            if (text && !ws_publish (worker, WS_TEXT, message->str))
                break;
            g_string_truncate (message, 0);
        }
    }
    g_string_free (message, TRUE);
}

/* --------------------------------------------------------------------------------------------- */

static gint64
ws_retry_after (const http_curl_t *curl, const http_response_t *response)
{
    guint i;

    for (i = 0; i < response->headers->len; i++)
    {
        const http_header_t *header = g_ptr_array_index (response->headers, i);
        guint64 delta;
        time_t at;

        if (g_ascii_strcasecmp (header->name, "Retry-After") != 0)
            continue;
        if (g_ascii_string_to_unsigned (header->value, 10, 0, G_MAXINT64 / G_USEC_PER_SEC / 2,
                                        &delta, NULL))
            return (gint64) delta;
        at = curl->curl_getdate (header->value, NULL);
        if (at != (time_t) -1)
            return CLAMP ((gint64) at - g_get_real_time () / G_USEC_PER_SEC, 0,
                          G_MAXINT64 / G_USEC_PER_SEC / 2);
    }
    return 60;
}

/* --------------------------------------------------------------------------------------------- */

static gpointer
ws_run (gpointer data)
{
    ws_worker_t *worker = data;
    const http_curl_t *curl = worker->curl;
    int backoff = 2;

    while (!g_atomic_int_get (&worker->stopping))
    {
        CURL *easy = curl->curl_easy_init ();
        http_response_t *response = http_response_new (NULL);
        CURLcode code = HTTP_CURLE_UNSUPPORTED_PROTOCOL;
        long status = 0;
        gint64 retry = 0;
        gint64 connected = 0;
        int fd = -1;

        (void) ws_publish (worker, WS_CONNECTING, NULL);
        if (easy != NULL)
        {
            curl->curl_easy_setopt (easy, HTTP_CURLOPT_URL, worker->url);
            curl->curl_easy_setopt (easy, HTTP_CURLOPT_PROTOCOLS_STR, "wss");
            curl->curl_easy_setopt (easy, HTTP_CURLOPT_PROXY, "");
            curl->curl_easy_setopt (easy, HTTP_CURLOPT_SSL_VERIFYPEER, 1L);
            curl->curl_easy_setopt (easy, HTTP_CURLOPT_SSL_VERIFYHOST, 2L);
            curl->curl_easy_setopt (easy, HTTP_CURLOPT_CONNECT_ONLY, 2L);
            curl->curl_easy_setopt (easy, HTTP_CURLOPT_NOSIGNAL, 1L);
            curl->curl_easy_setopt (easy, HTTP_CURLOPT_CONNECTTIMEOUT_MS, 10000L);
            curl->curl_easy_setopt (easy, HTTP_CURLOPT_TIMEOUT_MS, 10000L);
            curl->curl_easy_setopt (easy, HTTP_CURLOPT_XFERINFODATA, worker);
            curl->curl_easy_setopt (easy, HTTP_CURLOPT_XFERINFOFUNCTION, ws_progress);
            curl->curl_easy_setopt (easy, HTTP_CURLOPT_NOPROGRESS, 0L);
            curl->curl_easy_setopt (easy, HTTP_CURLOPT_HEADERFUNCTION, ws_header);
            curl->curl_easy_setopt (easy, HTTP_CURLOPT_HEADERDATA, response);

            code = curl->curl_easy_perform (easy);
            (void) curl->curl_easy_getinfo (easy, HTTP_CURLINFO_RESPONSE_CODE, &status);
            if (code == HTTP_CURLE_OK
                && curl->curl_easy_getinfo (easy, HTTP_CURLINFO_ACTIVESOCKET, &fd) == HTTP_CURLE_OK
                && fd >= 0 && ws_send_frame (worker, easy, fd, worker->challenge, HTTP_CURLWS_TEXT))
            {
                connected = g_get_monotonic_time ();
                // What was for the connection before is late.
                g_mutex_lock (&worker->lock);
                g_queue_clear_full (&worker->outgoing, g_free);
                g_mutex_unlock (&worker->lock);
                ws_receive (worker, easy, fd);
            }
            curl->curl_easy_cleanup (easy);
        }
        if (status == 429)
            retry = ws_retry_after (curl, response);
        http_response_free (response);

        if (g_atomic_int_get (&worker->stopping))
            break;
        if (status == 401 || status == 403)
        {
            (void) ws_publish (worker, WS_REJECTED, NULL);
            break;
        }
        if (code == HTTP_CURLE_UNSUPPORTED_PROTOCOL)
        {
            (void) ws_publish (worker, WS_UNAVAILABLE, NULL);
            break;
        }

        if (connected != 0 && g_get_monotonic_time () - connected >= 60 * G_USEC_PER_SEC)
            backoff = 2;
        retry = MAX (retry * G_USEC_PER_SEC,
                     MIN (300 * G_USEC_PER_SEC,
                          backoff * G_USEC_PER_SEC + g_random_int_range (0, 500000)));
        backoff = MIN (300, backoff * 2);
        (void) ws_publish (worker, WS_RETRYING, NULL);

        g_mutex_lock (&worker->lock);
        const gint64 wake = g_get_monotonic_time () + retry;
        while (!g_atomic_int_get (&worker->stopping)
               && g_cond_wait_until (&worker->stopped, &worker->lock, wake))
            ;
        g_mutex_unlock (&worker->lock);
    }
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

ws_worker_t *
ws_worker_new (const char *url, const char *challenge, ws_notify_fn notify, void *data)
{
    const http_curl_t *curl = http_curl_load (NULL);
    ws_worker_t *worker;
    int i, fds[2];

    if (curl == NULL || curl->curl_ws_recv == NULL || curl->curl_ws_send == NULL
        || !g_str_has_prefix (url, "wss://") || pipe (fds) != 0)
        return NULL;
    for (i = 0; i < 2; i++)
        if (fcntl (fds[i], F_SETFL, O_NONBLOCK) < 0 || fcntl (fds[i], F_SETFD, FD_CLOEXEC) < 0)
        {
            close (fds[0]);
            close (fds[1]);
            return NULL;
        }

    worker = g_new0 (ws_worker_t, 1);
    worker->url = g_strdup (url);
    worker->challenge = g_strdup (challenge);
    worker->curl = curl;
    worker->notify = notify;
    worker->data = data;
    worker->pipe[0] = fds[0];
    worker->pipe[1] = fds[1];
    g_mutex_init (&worker->lock);
    g_cond_init (&worker->stopped);
    add_select_channel (fds[0], ws_dispatch, worker);
    worker->thread = g_thread_new ("websocket", ws_run, worker);
    return worker;
}

/* --------------------------------------------------------------------------------------------- */

void
ws_worker_send (ws_worker_t *worker, const char *text)
{
    if (worker == NULL)
        return;

    g_mutex_lock (&worker->lock);
    if (text == NULL)
        g_queue_clear_full (&worker->outgoing, g_free);
    else if (g_queue_get_length (&worker->outgoing) < WS_MAX_OUTGOING)
        g_queue_push_tail (&worker->outgoing, g_strdup (text));
    g_mutex_unlock (&worker->lock);
}

/* --------------------------------------------------------------------------------------------- */

void
ws_worker_stop (ws_worker_t *worker)
{
    if (worker == NULL)
        return;

    g_mutex_lock (&worker->lock);
    g_atomic_int_set (&worker->stopping, TRUE);
    g_cond_signal (&worker->stopped);
    g_mutex_unlock (&worker->lock);
}

/* --------------------------------------------------------------------------------------------- */

void
ws_worker_free (ws_worker_t *worker)
{
    if (worker == NULL)
        return;

    ws_worker_stop (worker);
    g_thread_join (worker->thread);
    delete_select_channel (worker->pipe[0]);
    close (worker->pipe[0]);
    close (worker->pipe[1]);
    g_queue_clear_full (&worker->events, ws_notification_free);
    g_queue_clear_full (&worker->outgoing, g_free);
    g_cond_clear (&worker->stopped);
    g_mutex_clear (&worker->lock);
    g_free (worker->url);
    g_free (worker->challenge);
    g_free (worker);
}
