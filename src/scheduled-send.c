/* turbomost: turbomost --send-scheduled, with no screen. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <stdio.h>

#include "lib/global.h"
#include "lib/mcconfig.h"

#include "mm/api.h"
#include "mm/json.h"
#include "net/http-curl.h"
#include "net/http-worker.h"
#include "scheduled-queue.h"
#include "scheduled-send.h"
#include "servers.h"

#define SEND_WAIT_SECONDS 900  // for one request: a file may take minutes
#define SEND_TRIES        5    // of one that cannot go for a while, before it is told of

typedef struct
{
    guint64 waiting;  // the request whose answer is waited for
    http_response_t *response;
} send_answer_t;

/* --------------------------------------------------------------------------------------------- */

/* Only the answer to the request waited for: one late, to a request given up, is dropped. */
static void
send_done (GPtrArray *done, void *data)
{
    send_answer_t *answer = data;

    for (guint i = 0; i < done->len; i++)
    {
        http_done_t *result = g_ptr_array_index (done, i);

        if (result->id == answer->waiting && answer->response == NULL)
            answer->response = g_steal_pointer (&result->response);
    }
    g_ptr_array_free (done, TRUE);
}

/* --------------------------------------------------------------------------------------------- */

/* The answer, NULL for none in time; the request is taken */
static http_response_t *
send_request (http_worker_t *worker, send_answer_t *answer, http_request_t *request)
{
    static guint64 serial = 0;
    const gint64 end = g_get_monotonic_time () + SEND_WAIT_SECONDS * G_USEC_PER_SEC;

    if (request == NULL)
        return NULL;
    answer->response = NULL;
    answer->waiting = ++serial;
    http_worker_start (worker, answer->waiting, request);
    while (answer->response == NULL && g_get_monotonic_time () < end)
        (void) http_worker_wait (worker, 1000);
    // Given up: it does not go on, and its answer is not taken for that of another.
    if (answer->response == NULL)
        http_worker_cancel (worker, answer->waiting);
    answer->waiting = 0;
    return g_steal_pointer (&answer->response);
}

/* --------------------------------------------------------------------------------------------- */

/* Why a request did not go, NULL if it did; @object gets the answer. @passing: it may go another
   time, as with no connection or a server busy. */
static char *
send_check (http_response_t *response, JsonParser **parser, gboolean *passing)
{
    g_autoptr (GError) error = NULL;

    *passing = response == NULL || response->state != HTTP_STATE_COMPLETE || response->status == 429
        || response->status >= 500;
    if (response == NULL)
        return g_strdup ("no answer");
    *parser = mm_json_response (response, &error);
    if (*parser == NULL)
    {
        char *summary = mm_api_response_summary (response);

        return summary != NULL ? summary : g_strdup (error != NULL ? error->message : "failed");
    }
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

/* Its files first, then the message; why it did not go, NULL if it did */
static char *
send_one (http_worker_t *worker, send_answer_t *answer, const scheduled_t *s, gboolean *passing)
{
    g_autofree char *token = servers_token_file (s->host);
    g_autoptr (GPtrArray) ids = g_ptr_array_new_with_free_func (g_free);
    // The ID of the message as the pending one: sent again, as after a queue not written, the
    // server takes it for the same message.
    const char *pending = s->id;
    g_autofree char *body = NULL;
    g_autoptr (JsonParser) parser = NULL;
    http_response_t *response;
    char *why;

    for (guint i = 0; s->paths != NULL && i < s->paths->len; i++)
    {
        const char *path = g_ptr_array_index (s->paths, i);
        g_autofree char *name = g_path_get_basename (path);
        g_autofree char *channel = g_uri_escape_string (s->channel_id, NULL, FALSE);
        g_autofree char *file = g_uri_escape_string (name, NULL, FALSE);
        g_autofree char *where = g_strdup_printf ("/files?channel_id=%s&filename=%s", channel, file);
        g_autoptr (GMappedFile) mapped = g_mapped_file_new (path, FALSE, NULL);
        g_autoptr (GBytes) data = mapped != NULL ? g_mapped_file_get_bytes (mapped) : NULL;
        g_autoptr (JsonParser) uploaded = NULL;
        JsonNode *root;
        char *id;

        *passing = FALSE;
        if (data == NULL)
            return g_strdup_printf ("the file %s is gone", name);
        response = send_request (worker, answer, mm_api_file_request (s->host, token, where, data, NULL));
        why = send_check (response, &uploaded, passing);
        g_clear_pointer (&response, http_response_free);
        if (why != NULL)
            return why;
        root = json_parser_get_root (uploaded);
        id = root != NULL && JSON_NODE_HOLDS_OBJECT (root) ? mm_json_uploaded_id (json_node_get_object (root)) : NULL;
        if (id == NULL)
            return g_strdup_printf ("the file %s was not taken", name);
        g_ptr_array_add (ids, id);
    }
    body = mm_json_post_body (s->channel_id, s->message, pending, s->root_id, ids->len != 0 ? ids : NULL);
    response = send_request (worker, answer, mm_api_request_new (s->host, token, "POST", "/posts", body, NULL));
    why = send_check (response, &parser, passing);
    g_clear_pointer (&response, http_response_free);
    return why;
}

/* --------------------------------------------------------------------------------------------- */
/*** public functions ****************************************************************************/
/* --------------------------------------------------------------------------------------------- */

int
scheduled_send_main (void)
{
    // One at a time: another one sending them now sends these too.
    const int sender = scheduled_queue_sender_lock ();
    gboolean unread = FALSE;
    g_autoptr (GPtrArray) due = NULL;
    const http_curl_t *curl;
    g_autofree char *cache = g_build_filename (g_get_user_cache_dir (), "turbomost", "http", (char *) NULL);
    send_answer_t answer = { 0, NULL };
    http_worker_t *worker;
    int failed = 0;

    if (sender == SCHEDULED_QUEUE_BUSY)
        return 0;
    if (sender < 0)
    {
        fputs ("turbomost: the lock of the scheduled messages could not be had\n", stderr);
        return 1;
    }
    due = scheduled_queue_take_due (NULL, g_get_real_time () / 1000, &unread);
    if (unread)
    {
        fputs ("turbomost: the queue of the scheduled messages could not be read or written\n", stderr);
        failed++;
    }
    curl = due->len != 0 ? http_curl_load (NULL) : NULL;
    worker = curl != NULL ? http_worker_new (curl, cache, 64 * 1024 * 1024, send_done, &answer, NULL) : NULL;
    for (guint i = 0; i < due->len; i++)
    {
        const scheduled_t *s = g_ptr_array_index (due, i);
        gboolean passing = FALSE;
        g_autofree char *why = worker != NULL ? send_one (worker, &answer, s, &passing) : g_strdup ("no libcurl");
        // For a while: tried again by the next run, and after so many told of
        const gboolean kept = why != NULL && passing ? scheduled_queue_retry (s->id, why, SEND_TRIES)
                                                     : scheduled_queue_done (s->id, why);

        if (!kept)
        {
            failed++;
            fprintf (stderr, "turbomost: the queue of the scheduled messages could not be written\n");
        }
        if (why != NULL)
        {
            failed++;
            fprintf (stderr, "turbomost: a scheduled message to %s was not sent: %s\n", s->host, why);
        }
    }
    if (worker != NULL)
        http_worker_free (worker);
    scheduled_queue_sender_unlock (sender);
    // The timer for the next one, or none
    (void) scheduled_queue_wake ();
    return failed != 0 ? 1 : 0;
}
