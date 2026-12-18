/* turbomost: turbomost --send-scheduled, with no screen. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <stdio.h>

#include "lib/global.h"
#include "lib/mcconfig.h"

#include "mm/api.h"
#include "mm/json.h"
#include "headless.h"
#include "scheduled-queue.h"
#include "scheduled-send.h"
#include "servers.h"

#define SEND_TRIES 5  // of one that cannot go for a while, before it is told of

/* --------------------------------------------------------------------------------------------- */

/* Its files first, then the message; why it did not go, NULL if it did */
static char *
send_one (headless_t *headless, const scheduled_t *s, gboolean *passing)
{
    g_autofree char *token = servers_token_file (s->host);
    g_autoptr (GPtrArray) ids = g_ptr_array_new_with_free_func (g_free);
    // The ID of the message as the pending one: sent again, as after a queue not written, the
    // server takes it for the same message.
    const char *pending = s->id;
    g_autofree char *body = NULL;
    g_autoptr (JsonParser) parser = NULL;
    char *why = NULL;

    for (guint i = 0; s->paths != NULL && i < s->paths->len; i++)
    {
        char *id = headless_upload (headless, s->host, token, s->channel_id, g_ptr_array_index (s->paths, i), &why,
                                    passing);

        if (id == NULL)
            return why;
        g_ptr_array_add (ids, id);
    }
    body = mm_json_post_body (s->channel_id, s->message, pending, s->root_id, ids->len != 0 ? ids : NULL);
    parser = headless_call (headless, mm_api_request_new (s->host, token, "POST", "/posts", body, NULL), &why,
                            passing);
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
    headless_t *headless;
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
    headless = due->len != 0 ? headless_new () : NULL;
    for (guint i = 0; i < due->len; i++)
    {
        const scheduled_t *s = g_ptr_array_index (due, i);
        gboolean passing = FALSE;
        g_autofree char *why = headless != NULL ? send_one (headless, s, &passing) : g_strdup ("no libcurl");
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
    headless_free (headless);
    scheduled_queue_sender_unlock (sender);
    // The timer for the next one, or none
    (void) scheduled_queue_wake ();
    return failed != 0 ? 1 : 0;
}
