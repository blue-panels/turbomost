/* turbomost: the Mattermost session: what to notify of. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "src/mm/private.h"

/* --------------------------------------------------------------------------------------------- */
/* What a post says in a notification. Direct messages have the name in the title. */

char *
mm_post_notice (const mm_session_t *session, const channel_t *channel, const post_t *post)
{
    const char *author = channel->type == 'D' ? NULL
        : g_hash_table_lookup (session->users, post->user_id);
    const char *text = post->text;

    if (*text == '\0' && post->files != NULL && post->files->len != 0)
        text = ((const post_file_t *) g_ptr_array_index (post->files, 0))->name;
    return mm_notice_body (author, text);
}

/* --------------------------------------------------------------------------------------------- */
char *
mm_notice_body (const char *author, const char *text)
{
    g_auto (GStrv) lines = g_strsplit (text, "\n", -1);
    g_autofree char *whole = NULL;
    g_autofree char *start = NULL;
    g_autofree char *body = NULL;

    for (char **line = lines; *line != NULL; line++)
    {
        char *label = model_label (*line);

        g_free (*line);
        *line = label;
    }
    whole = g_strjoinv ("\n", lines);
    if (g_utf8_strlen (whole, -1) > NOTICE_CHARS)
    {
        g_autofree char *cut = g_utf8_substring (whole, 0, NOTICE_CHARS);

        start = g_strconcat (cut, "...", (char *) NULL);
    }
    body = g_strdup_printf ("%s%s%s", author != NULL ? author : "", author != NULL ? ": " : "",
                            start != NULL ? start : *whole != '\0' ? whole : "New message");
    // The desktop takes tags for formatting.
    return g_markup_escape_text (body, -1);
}

/* --------------------------------------------------------------------------------------------- */
/* Tell of a post. The body is the caller's. */

void
mm_tell (mm_session_t *session, channel_t *channel, const char *body, const char *post_id,
         const char *root_id)
{
    // The name of someone new is not here yet.
    session->notice.title = channel->peer_id != NULL
        && !g_hash_table_contains (session->users, channel->peer_id) ? "Direct message" : channel->name;
    session->notice.body = body != NULL ? body : "New message";
    session->notice.post_id = post_id;
    session->notice.root_id = root_id;
    session->notify (MM_NOTICE, channel, session->notify_data);
    session->notice = (mm_notice_t) { 0 };
}

/* --------------------------------------------------------------------------------------------- */
const mm_notice_t *
mm_session_notice (const mm_session_t *session)
{
    return &session->notice;
}

/* --------------------------------------------------------------------------------------------- */
void
mm_session_set_notify_rule (mm_session_t *session, notify_t rule)
{
    session->notify_rule = rule;
}

/* --------------------------------------------------------------------------------------------- */
/* To the server every direct message is a mention. Look for the name in it. */

static gboolean
mm_names_user (const mm_session_t *session, const char *text)
{
    const char *me = session->me != NULL ? g_hash_table_lookup (session->users, session->me) : NULL;
    const char *names[] = { me, "all", "channel", "here" };

    for (const char *p = text; p != NULL && (p = strchr (p, '@')) != NULL; p++)
        for (guint i = 0; i < G_N_ELEMENTS (names); i++)
        {
            const gsize len = names[i] != NULL ? strlen (names[i]) : 0;
            const char *end;

            if (len == 0 || g_ascii_strncasecmp (p + 1, names[i], len) != 0)
                continue;
            // A dot may end the sentence.
            for (end = p + 1 + len; *end == '.'; end++)
                ;
            if (!g_ascii_isalnum (*end) && *end != '_' && *end != '-')
                return TRUE;
        }
    return FALSE;
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_session_notifies (const mm_session_t *session, const channel_t *channel, const char *text,
                     gboolean mentioned)
{
    const gboolean direct = channel->type == 'D' || channel->type == 'G';

    switch (channel->notify != NOTIFY_DEFAULT ? channel->notify : session->notify_rule)
    {
    case NOTIFY_ALL:
        return TRUE;
    case NOTIFY_MENTIONS:
        return direct ? mm_names_user (session, text) : mentioned;
    case NOTIFY_NONE:
        return FALSE;
    default:
        return direct || mentioned;
    }
}
