/* turbomost: the Mattermost session: the search of posts. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "src/mm/private.h"
#include "src/mentions.h"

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
    session->search_failed = 0;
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
void
mm_mention_words (mm_session_t *session, JsonObject *me)
{
    const char *name = mm_json_string (me, "username");
    JsonNode *node = json_object_get_member (me, "notify_props");
    JsonObject *props = node != NULL && JSON_NODE_HOLDS_OBJECT (node) ? json_node_get_object (node) : NULL;
    const char *keys = props != NULL ? mm_json_string (props, "mention_keys") : NULL;
    const char *first = mm_json_string (me, "first_name");

    g_clear_pointer (&session->mention_words, g_ptr_array_unref);
    g_clear_pointer (&session->mention_first, g_free);
    session->mention_words = g_ptr_array_new_with_free_func (g_free);
    if (name != NULL && *name != '\0')
        g_ptr_array_add (session->mention_words, g_strconcat ("@", name, (char *) NULL));
    if (keys != NULL)
    {
        g_auto (GStrv) each = g_strsplit (keys, ",", -1);

        for (char **key = each; *key != NULL; key++)
            if (*g_strstrip (*key) != '\0'
                && !g_ptr_array_find_with_equal_func (session->mention_words, *key, g_str_equal, NULL))
                g_ptr_array_add (session->mention_words, g_strdup (*key));
    }
    // The first name, which the server finds as it is written; a key of the same word, found in any
    // case, finds it already.
    if (props != NULL && g_strcmp0 (mm_json_string (props, "first_name"), "true") == 0 && first != NULL
        && *first != '\0')
    {
        g_autofree char *folded = g_utf8_casefold (first, -1);
        gboolean keyed = FALSE;

        for (guint i = 0; i < session->mention_words->len && !keyed; i++)
        {
            g_autofree char *key = g_utf8_casefold (g_ptr_array_index (session->mention_words, i), -1);

            keyed = strcmp (key, folded) == 0;
        }
        if (!keyed)
            session->mention_first = g_strdup (first);
    }
}

/* --------------------------------------------------------------------------------------------- */
/* The search of the server finds none for several words with "or": each word is looked for alone,
   in each team, in quotes so that it is no filter. The direct messages, which have no team, come with
   each team, and are taken once. */

/* A page of the search of a word for mentions in a team */
static void
mm_mentions_page (mm_session_t *session, const char *team, const char *word, gboolean exact, guint page)
{
    g_autofree char *bare = g_strdelimit (g_strdup (word), "\"", ' ');
    g_autofree char *query = g_strdup_printf ("\"%s\"", bare);
    g_autofree char *id = mm_url_part (team);
    mm_job_t *job = mm_queue (session, MM_SEARCH, g_strdup_printf ("/teams/%s/posts/search", id),
                              mm_json_search_page_body (query, (int) page, MM_MENTIONS_PAGE), TRUE);

    job->search = session->search;
    job->team_id = g_strdup (team);
    job->mention = g_strdup (word);
    job->exact = exact;
    job->page = page;
    session->search_left++;
}

/* --------------------------------------------------------------------------------------------- */

static void
mm_mentions_word (mm_session_t *session, const char *word, gboolean exact)
{
    GHashTableIter iter;
    gpointer team;

    g_hash_table_iter_init (&iter, session->teams);
    while (g_hash_table_iter_next (&iter, &team, NULL))
        mm_mentions_page (session, team, word, exact, 0);
}

/* --------------------------------------------------------------------------------------------- */

void
mm_mentions_next (mm_session_t *session, const mm_job_t *job, guint found)
{
    // A full page may be followed by more, up to the pages asked for at most.
    if (found < MM_MENTIONS_PAGE || job->team_id == NULL)
        return;
    if (job->page + 1 < MM_MENTIONS_PAGES)
        mm_mentions_page (session, job->team_id, job->mention, job->exact, job->page + 1);
    else
        // There may be more past the pages asked for: what is found is not all.
        session->search_failed++;
}

/* --------------------------------------------------------------------------------------------- */
void
mm_mentions_search (mm_session_t *session, JsonArray *groups)
{
    // With no team there is nothing to search in, the direct messages either: not searched.
    if (g_hash_table_size (session->teams) == 0)
        session->search_failed++;
    for (guint i = 0; session->mention_words != NULL && i < session->mention_words->len; i++)
        mm_mentions_word (session, g_ptr_array_index (session->mention_words, i), FALSE);
    if (session->mention_first != NULL)
        mm_mentions_word (session, session->mention_first, TRUE);
    // A group that may not be mentioned is not looked for.
    for (guint i = 0; groups != NULL && i < json_array_get_length (groups); i++)
    {
        JsonObject *group = json_array_get_object_element (groups, i);
        const char *name = group != NULL ? mm_json_string (group, "name") : NULL;
        JsonNode *allowed = group != NULL ? json_object_get_member (group, "allow_reference") : NULL;

        if (name != NULL && *name != '\0' && allowed != NULL && JSON_NODE_HOLDS_VALUE (allowed)
            && json_node_get_value_type (allowed) == G_TYPE_BOOLEAN && json_node_get_boolean (allowed))
        {
            g_autofree char *word = g_strconcat ("@", name, (char *) NULL);

            mm_mentions_word (session, word, FALSE);
        }
    }
    // The request for the groups is answered.
    session->search_left--;
    session->notify (MM_FOUND, NULL, session->notify_data);
    mm_start_next (session);
}

/* --------------------------------------------------------------------------------------------- */
void
mm_mentions_only (const mm_session_t *session, const mm_job_t *job, GPtrArray *posts)
{
    for (guint i = posts->len; i > 0; i--)
    {
        const post_t *post = g_ptr_array_index (posts, i - 1);
        g_autofree char *text = post_whole_text (post);

        // A webhook of the user posts as the user: what it says is not the user's own.
        if ((g_strcmp0 (post->user_id, session->me) == 0 && !post->webhook)
            || !mentions_in_text (text, job->mention, job->exact))
            g_ptr_array_remove_index (posts, i - 1);
    }
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_session_mentions (mm_session_t *session)
{
    mm_job_t *job;

    session->search++;
    session->search_left = 0;
    session->search_failed = 0;
    g_ptr_array_set_size (session->found, 0);
    if (!session->ready || !mm_available (session) || session->me == NULL)
        return FALSE;
    // The user again, for the words set meanwhile; then the groups, then a search for each word
    job = mm_queue (session, MM_MENTION_ME, g_strdup ("/users/me"), NULL, TRUE);
    job->search = session->search;
    session->search_left = 1;
    mm_start_next (session);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */
void
mm_mentions_groups (mm_session_t *session)
{
    g_autofree char *me = mm_url_part (session->me);
    mm_job_t *job = mm_queue (session, MM_GROUPS, g_strdup_printf ("/users/%s/groups", me), NULL, TRUE);

    job->search = session->search;
    mm_start_next (session);
}

/* --------------------------------------------------------------------------------------------- */
const GPtrArray *
mm_session_found (const mm_session_t *session, gboolean *busy)
{
    *busy = session->search_left != 0;
    return session->found;
}

/* --------------------------------------------------------------------------------------------- */
guint
mm_session_search_failed (const mm_session_t *session)
{
    return session->search_failed;
}

/* --------------------------------------------------------------------------------------------- */
void
mm_session_search_stop (mm_session_t *session)
{
    // The answers to the requests of another search do not count, and those not sent are not.
    session->search++;
    session->search_left = 0;
}

/* --------------------------------------------------------------------------------------------- */
const GPtrArray *
mm_session_mention_words (const mm_session_t *session, const char **first)
{
    *first = session->mention_first;
    return session->mention_words;
}
