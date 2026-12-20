/* turbomost: the Mattermost session: the custom emoji of the server. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "src/mm/private.h"

/* --------------------------------------------------------------------------------------------- */

static void
mm_emoji_page_queue (mm_session_t *session, guint page)
{
    mm_job_t *job = mm_queue (session, MM_EMOJI,
                              g_strdup_printf ("/emoji?page=%u&per_page=%d&sort=name", page, MM_EMOJI_PAGE),
                              NULL, FALSE);

    job->page = page;
}

/* --------------------------------------------------------------------------------------------- */
/* Asked for once the chat is there, and after a break of the connection: the chat goes on without
   them. */

void
mm_load_emoji (mm_session_t *session)
{
    // While pages are asked for, the next round begins after them.
    if (session->emoji_round != NULL)
    {
        session->emoji_again = TRUE;
        return;
    }
    session->emoji_round = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
    mm_emoji_page_queue (session, 0);
}

/* --------------------------------------------------------------------------------------------- */
/* A name of the server: shown at once, and of the round asked for now */

static void
mm_emoji_add (mm_session_t *session, const char *name)
{
    char *copy;

    if (name == NULL || *name == '\0')
        return;
    if (session->emoji_round != NULL)
        g_hash_table_add (session->emoji_round, g_strdup (name));
    if (g_hash_table_contains (session->emoji_known, name))
        return;
    copy = g_strdup (name);
    g_ptr_array_add (session->emoji, copy);
    g_hash_table_add (session->emoji_known, copy);
}

/* --------------------------------------------------------------------------------------------- */
/* A page came: its names, and the next page if it is full */

void
mm_emoji_page (mm_session_t *session, const mm_job_t *job, JsonArray *array)
{
    const guint count = json_array_get_length (array);

    for (guint i = 0; i < count; i++)
    {
        JsonNode *node = json_array_get_element (array, i);

        if (JSON_NODE_HOLDS_OBJECT (node))
            mm_emoji_add (session, mm_json_string (json_node_get_object (node), "name"));
    }
    if (count >= MM_EMOJI_PAGE && job->page + 1 < MM_EMOJI_PAGES)
        mm_emoji_page_queue (session, job->page + 1);
    else
        mm_emoji_done (session, count < MM_EMOJI_PAGE);
    mm_start_next (session);
}

/* --------------------------------------------------------------------------------------------- */
/* The pages are over: with all of them, those not among them are gone from the server. Another
   round, if one was asked for meanwhile */

void
mm_emoji_done (mm_session_t *session, gboolean whole)
{
    g_autoptr (GHashTable) round = g_steal_pointer (&session->emoji_round);

    for (guint i = session->emoji->len; whole && round != NULL && i > 0; i--)
    {
        const char *name = g_ptr_array_index (session->emoji, i - 1);

        if (!g_hash_table_contains (round, name))
        {
            g_hash_table_remove (session->emoji_known, name);
            g_ptr_array_remove_index (session->emoji, i - 1);
        }
    }
    if (session->emoji_again)
    {
        session->emoji_again = FALSE;
        mm_load_emoji (session);
    }
}

/* --------------------------------------------------------------------------------------------- */
/* One added on the server meanwhile */

void
mm_emoji_added (mm_session_t *session, JsonObject *emoji)
{
    mm_emoji_add (session, mm_json_string (emoji, "name"));
}

/* --------------------------------------------------------------------------------------------- */
const GPtrArray *
mm_session_custom_emoji (const mm_session_t *session)
{
    return session->emoji;
}
