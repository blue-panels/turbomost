/* turbomost: the Mattermost session: the search of posts. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "src/mm/private.h"

/* --------------------------------------------------------------------------------------------- */
void
mm_found_free (gpointer data)
{
    mm_found_t *found = data;

    post_free (found->post);
    g_free (found);
}

/* --------------------------------------------------------------------------------------------- */
void
mm_add_found (mm_session_t *session, GPtrArray *posts)
{
    g_autoptr (GHashTable) ids = g_hash_table_new (g_str_hash, g_str_equal);

    while (posts->len != 0)
    {
        post_t *post = g_ptr_array_steal_index (posts, 0);
        channel_t *channel = post->channel_id != NULL ? mm_find_channel (session, post->channel_id) : NULL;
        const char *author = g_hash_table_lookup (session->users, post->user_id);
        // Direct messages come with every team.
        gboolean known = channel == NULL || post->deleted;
        mm_found_t *found;
        guint place = session->found->len;

        for (guint i = 0; i < session->found->len && !known; i++)
        {
            const post_t *other = ((const mm_found_t *) g_ptr_array_index (session->found, i))->post;

            known = strcmp (other->id, post->id) == 0;
            if (other->time_ms < post->time_ms)
                place = MIN (place, i);
        }
        if (known)
        {
            post_free (post);
            continue;
        }
        if (author != NULL)
            (void) post_set_author (post, author);
        else
            g_hash_table_add (ids, post->user_id);
        found = g_new (mm_found_t, 1);
        found->channel = channel;
        found->post = post;
        g_ptr_array_insert (session->found, (gint) place, found);
    }
    mm_queue_users (session, ids);
}

/* --------------------------------------------------------------------------------------------- */
/* The server finds whole words: ask it for the words that begin so. */

static char *
mm_search_terms (const char *terms)
{
    g_auto (GStrv) words = NULL;
    GString *result;

    // A phrase is meant as it is.
    if (strchr (terms, '"') != NULL)
        return g_strdup (terms);

    words = g_strsplit_set (terms, " \t", -1);
    result = g_string_new (NULL);
    for (char **word = words; *word != NULL; word++)
    {
        const char *p = *word;

        if (*p == '\0')
            continue;
        while (*p != '\0' && g_unichar_isalnum (g_utf8_get_char (p)))
            p = g_utf8_next_char (p);
        // "from:" and the like take whole names.
        g_string_append_printf (result, "%s%s%s", result->len != 0 ? " " : "", *word,
                                *p == '\0' && g_utf8_strlen (*word, -1) >= 3 ? "*" : "");
    }
    return g_string_free (result, FALSE);
}

/* --------------------------------------------------------------------------------------------- */
/* The posts that are loaded can be searched better than the server does. */

static void
mm_search_loaded (mm_session_t *session, const char *terms)
{
    g_autoptr (fuzzy_t) fuzzy = fuzzy_new (terms);
    g_autoptr (GPtrArray) posts = g_ptr_array_new_with_free_func (post_free);

    for (guint i = 0; i < session->channels->len; i++)
    {
        const channel_t *channel = g_ptr_array_index (session->channels, i);

        for (guint j = 0; j < channel->posts->len; j++)
        {
            const post_t *post = g_ptr_array_index (channel->posts, j);
            g_autofree char *text = post_whole_text (post);
            post_t *copy;

            if (post->id == NULL || post->deleted || fuzzy_match (fuzzy, text) == FUZZY_NONE)
                continue;
            copy = post_new (post->time_ms, post->author, text);
            copy->webhook = post->webhook;
            copy->named = post->named;
            copy->bot = post->bot;
            copy->id = g_strdup (post->id);
            copy->user_id = g_strdup (post->user_id);
            copy->root_id = g_strdup (post->root_id);
            copy->channel_id = g_strdup (channel->id);
            g_ptr_array_add (posts, copy);
        }
    }
    mm_add_found (session, posts);
}

/* --------------------------------------------------------------------------------------------- */
void
mm_session_search (mm_session_t *session, const char *terms)
{
    g_autofree char *query = NULL;
    GHashTableIter iter;
    gpointer team;

    session->search++;
    session->search_left = 0;
    g_ptr_array_set_size (session->found, 0);
    if (*terms == '\0' || !session->ready || !mm_available (session))
        return;

    mm_search_loaded (session, terms);
    query = mm_search_terms (terms);
    g_hash_table_iter_init (&iter, session->teams);
    while (g_hash_table_iter_next (&iter, &team, NULL))
    {
        g_autofree char *id = mm_url_part (team);
        mm_job_t *job = mm_queue (session, MM_SEARCH, g_strdup_printf ("/teams/%s/posts/search", id),
                                  mm_json_search_body (query), TRUE);

        job->search = session->search;
        session->search_left++;
    }
    mm_start_next (session);
}

/* --------------------------------------------------------------------------------------------- */
const GPtrArray *
mm_session_found (const mm_session_t *session, gboolean *busy)
{
    *busy = session->search_left != 0;
    return session->found;
}
