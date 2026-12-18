/* turbomost: requests to a server with no screen, one at a time. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "lib/global.h"
#include "lib/mcconfig.h"

#include "headless.h"
#include "mm/api.h"
#include "mm/json.h"
#include "net/http-curl.h"
#include "net/http-worker.h"

#define HEADLESS_WAIT_SECONDS 900  // for one request: a file may take minutes

struct headless
{
    http_worker_t *worker;
    guint64 serial;
    guint64 waiting;  // the request whose answer is waited for
    http_response_t *response;
};

/* --------------------------------------------------------------------------------------------- */

/* Only the answer to the request waited for: one late, to a request given up, is dropped. */
static void
headless_done (GPtrArray *done, void *data)
{
    headless_t *headless = data;

    for (guint i = 0; i < done->len; i++)
    {
        http_done_t *result = g_ptr_array_index (done, i);

        if (result->id == headless->waiting && headless->response == NULL)
            headless->response = g_steal_pointer (&result->response);
    }
    g_ptr_array_free (done, TRUE);
}

/* --------------------------------------------------------------------------------------------- */
/*** public functions ****************************************************************************/
/* --------------------------------------------------------------------------------------------- */

headless_t *
headless_new (void)
{
    const http_curl_t *curl = http_curl_load (NULL);
    g_autofree char *cache = g_build_filename (g_get_user_cache_dir (), "turbomost", "http", (char *) NULL);
    headless_t *headless;

    if (curl == NULL)
        return NULL;
    headless = g_new0 (headless_t, 1);
    headless->worker = http_worker_new (curl, cache, 64 * 1024 * 1024, headless_done, headless, NULL);
    if (headless->worker == NULL)
    {
        g_free (headless);
        return NULL;
    }
    return headless;
}

/* --------------------------------------------------------------------------------------------- */

void
headless_free (headless_t *headless)
{
    if (headless == NULL)
        return;
    http_worker_free (headless->worker);
    g_clear_pointer (&headless->response, http_response_free);
    g_free (headless);
}

/* --------------------------------------------------------------------------------------------- */

http_response_t *
headless_request (headless_t *headless, http_request_t *request)
{
    const gint64 end = g_get_monotonic_time () + HEADLESS_WAIT_SECONDS * G_USEC_PER_SEC;

    if (request == NULL)
        return NULL;
    headless->response = NULL;
    headless->waiting = ++headless->serial;
    http_worker_start (headless->worker, headless->waiting, request);
    while (headless->response == NULL && g_get_monotonic_time () < end)
        (void) http_worker_wait (headless->worker, 1000);
    // Given up: it does not go on, and its answer is not taken for that of another.
    if (headless->response == NULL)
        http_worker_cancel (headless->worker, headless->waiting);
    headless->waiting = 0;
    return g_steal_pointer (&headless->response);
}

/* --------------------------------------------------------------------------------------------- */

JsonParser *
headless_call (headless_t *headless, http_request_t *request, char **why, gboolean *passing)
{
    http_response_t *response = headless_request (headless, request);
    g_autoptr (GError) error = NULL;
    JsonParser *parser;

    *why = NULL;
    *passing = response == NULL || response->state != HTTP_STATE_COMPLETE || response->status == 429
        || response->status >= 500;
    if (response == NULL)
    {
        *why = g_strdup ("no answer");
        return NULL;
    }
    parser = mm_json_response (response, &error);
    if (parser == NULL)
    {
        char *summary = mm_api_response_summary (response);

        *why = summary != NULL ? summary : g_strdup (error != NULL ? error->message : "failed");
    }
    http_response_free (response);
    return parser;
}

/* --------------------------------------------------------------------------------------------- */

char *
headless_upload_data (headless_t *headless, const char *host, const char *token, const char *channel_id,
                      const char *name, GBytes *data, char **why, gboolean *passing)
{
    g_autofree char *channel = g_uri_escape_string (channel_id, NULL, FALSE);
    g_autofree char *file = g_uri_escape_string (name, NULL, FALSE);
    g_autofree char *where = g_strdup_printf ("/files?channel_id=%s&filename=%s", channel, file);
    g_autoptr (JsonParser) uploaded = NULL;
    JsonNode *root;
    char *id;

    *why = NULL;
    *passing = FALSE;
    uploaded = headless_call (headless, mm_api_file_request (host, token, where, data, NULL), why, passing);
    if (uploaded == NULL)
        return NULL;
    root = json_parser_get_root (uploaded);
    id = root != NULL && JSON_NODE_HOLDS_OBJECT (root) ? mm_json_uploaded_id (json_node_get_object (root)) : NULL;
    if (id == NULL)
        *why = g_strdup_printf ("the file %s was not taken", name);
    return id;
}

/* --------------------------------------------------------------------------------------------- */

char *
headless_upload (headless_t *headless, const char *host, const char *token, const char *channel_id,
                 const char *path, char **why, gboolean *passing)
{
    g_autofree char *name = g_path_get_basename (path);
    g_autoptr (GMappedFile) mapped = g_mapped_file_new (path, FALSE, NULL);
    g_autoptr (GBytes) data = mapped != NULL ? g_mapped_file_get_bytes (mapped) : NULL;

    if (data == NULL)
    {
        *why = g_strdup_printf ("the file %s is gone", name);
        *passing = FALSE;
        return NULL;
    }
    return headless_upload_data (headless, host, token, channel_id, name, data, why, passing);
}
