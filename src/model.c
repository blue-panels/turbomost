/* turbomost: chat data shared by the UI and REST client. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <string.h>

#include "model.h"

/* --------------------------------------------------------------------------------------------- */

post_file_t *
post_file_new (const char *id, const char *name, gint64 size)
{
    post_file_t *file = g_new0 (post_file_t, 1);

    file->id = g_strdup (id);
    file->name = g_strdup (name);
    file->size = size;
    return file;
}

/* --------------------------------------------------------------------------------------------- */

void
post_file_free (gpointer data)
{
    post_file_t *file = data;

    g_free (file->id);
    g_free (file->name);
    g_clear_pointer (&file->data, g_bytes_unref);
    g_free (file);
}

/* --------------------------------------------------------------------------------------------- */

void
post_quote_free (post_quote_t *quote)
{
    if (quote == NULL)
        return;
    g_free (quote->user_id);
    g_free (quote->author);
    g_free (quote->text);
    g_free (quote->channel);
    g_free (quote);
}

/* --------------------------------------------------------------------------------------------- */

post_reaction_t *
post_reaction_new (const char *name, const char *user_id)
{
    post_reaction_t *reaction = g_new (post_reaction_t, 1);

    reaction->name = g_strdup (name);
    reaction->user_id = g_strdup (user_id);
    reaction->own = FALSE;
    return reaction;
}

/* --------------------------------------------------------------------------------------------- */

void
post_reaction_free (gpointer data)
{
    post_reaction_t *reaction = data;

    g_free (reaction->name);
    g_free (reaction->user_id);
    g_free (reaction);
}

/* --------------------------------------------------------------------------------------------- */

void
post_attachment_free (gpointer data)
{
    post_attachment_t *a = data;

    g_free (a->color);
    g_free (a->pretext);
    g_free (a->title);
    g_free (a->link);
    g_free (a->text);
    g_free (a->footer);
    g_free (a->site);
    g_free (a);
}

/* --------------------------------------------------------------------------------------------- */

gboolean
post_set_author (post_t *post, const char *name)
{
    if (name == NULL || post->named || g_strcmp0 (name, post->author) == 0)
        return FALSE;
    g_free (post->author);
    post->author = g_strdup (name);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

gboolean
post_react (post_t *post, const char *name, const char *user_id, gboolean own, gboolean added)
{
    for (guint i = 0; post->reactions != NULL && i < post->reactions->len; i++)
    {
        const post_reaction_t *each = g_ptr_array_index (post->reactions, i);

        // A reaction is there once, whatever comes twice.
        if (strcmp (each->name, name) != 0 || g_strcmp0 (each->user_id, user_id) != 0)
            continue;
        if (added)
            return FALSE;
        g_ptr_array_remove_index (post->reactions, i);
        if (post->reactions->len == 0)
            g_clear_pointer (&post->reactions, g_ptr_array_unref);
        return TRUE;
    }
    if (!added)
        return FALSE;

    post_reaction_t *reaction = post_reaction_new (name, user_id);

    reaction->own = own;
    if (post->reactions == NULL)
        post->reactions = g_ptr_array_new_with_free_func (post_reaction_free);
    g_ptr_array_add (post->reactions, reaction);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

gboolean
post_has_own_reaction (const post_t *post, const char *name)
{
    for (guint i = 0; post->reactions != NULL && i < post->reactions->len; i++)
    {
        const post_reaction_t *each = g_ptr_array_index (post->reactions, i);

        if (each->own && strcmp (each->name, name) == 0)
            return TRUE;
    }
    return FALSE;
}

/* --------------------------------------------------------------------------------------------- */

char *
post_whole_text (const post_t *post)
{
    GString *whole = g_string_new (post->text);

    for (guint i = 0; post->attachments != NULL && i < post->attachments->len; i++)
    {
        const post_attachment_t *a = g_ptr_array_index (post->attachments, i);
        const char *const parts[] = { a->pretext, a->title, a->text, a->footer };

        // Copied, searched and notified is what was written, the page of a link is not.
        if (a->preview)
            continue;
        for (guint j = 0; j < G_N_ELEMENTS (parts); j++)
            if (parts[j] != NULL)
                g_string_append_printf (whole, "%s%s", whole->len != 0 ? "\n" : "", parts[j]);
    }
    return g_string_free (whole, FALSE);
}

/* --------------------------------------------------------------------------------------------- */

post_t *
post_new (gint64 time_ms, const char *author, const char *text)
{
    post_t *p = g_new0 (post_t, 1);

    p->time_ms = time_ms;
    p->update_ms = time_ms;
    p->author = g_strdup (author);
    p->text = g_strdup (text);
    return p;
}

/* --------------------------------------------------------------------------------------------- */

void
post_free (gpointer data)
{
    post_t *p = data;

    g_free (p->id);
    g_free (p->user_id);
    g_free (p->channel_id);
    g_free (p->pending_id);
    g_free (p->root_id);
    g_free (p->author);
    g_free (p->text);
    g_clear_pointer (&p->attachments, g_ptr_array_unref);
    g_clear_pointer (&p->files, g_ptr_array_unref);
    post_quote_free (p->quote);
    g_clear_pointer (&p->reactions, g_ptr_array_unref);
    g_free (p);
}

/* --------------------------------------------------------------------------------------------- */

void
command_free (gpointer data)
{
    command_t *command = data;

    g_free (command->trigger);
    g_free (command->about);
    g_free (command->hint);
    g_free (command);
}

/* --------------------------------------------------------------------------------------------- */

thread_t *
thread_new (const char *id)
{
    thread_t *thread = g_new0 (thread_t, 1);

    thread->id = g_strdup (id);
    thread->people = g_ptr_array_new_with_free_func (g_free);
    return thread;
}

/* --------------------------------------------------------------------------------------------- */

void
thread_free (gpointer data)
{
    thread_t *thread = data;

    g_free (thread->id);
    g_free (thread->team_id);
    g_clear_pointer (&thread->root, post_free);
    g_ptr_array_unref (thread->people);
    g_free (thread);
}

/* --------------------------------------------------------------------------------------------- */

member_t *
member_new (const char *id, const char *name, const char *full_name)
{
    member_t *member = g_new0 (member_t, 1);

    member->id = g_strdup (id);
    member->name = model_label (name);
    member->full_name = model_label (full_name != NULL ? full_name : "");
    return member;
}

/* --------------------------------------------------------------------------------------------- */

void
member_free (gpointer data)
{
    member_t *member = data;

    g_free (member->id);
    g_free (member->name);
    g_free (member->full_name);
    g_free (member->display);
    g_free (member);
}

/* --------------------------------------------------------------------------------------------- */

channel_t *
channel_new (const char *name)
{
    channel_t *channel = g_new0 (channel_t, 1);

    channel->name = g_strdup (name);
    channel->posts = g_ptr_array_new_with_free_func (post_free);
    return channel;
}

/* --------------------------------------------------------------------------------------------- */

scheduled_t *
scheduled_new (void)
{
    return g_new0 (scheduled_t, 1);
}

/* --------------------------------------------------------------------------------------------- */

void
scheduled_free (gpointer data)
{
    scheduled_t *s = data;

    if (s == NULL)
        return;
    g_free (s->id);
    g_free (s->channel_id);
    g_free (s->root_id);
    g_free (s->message);
    if (s->file_ids != NULL)
        g_ptr_array_unref (s->file_ids);
    g_free (s->error);
    g_free (s->host);
    if (s->paths != NULL)
        g_ptr_array_unref (s->paths);
    g_free (s);
}

/* --------------------------------------------------------------------------------------------- */

void
channel_free (gpointer data)
{
    channel_t *c = data;

    g_free (c->id);
    g_free (c->handle);
    g_free (c->team_id);
    g_free (c->team);
    g_free (c->peer_id);
    g_free (c->name);
    g_free (c->title);
    g_free (c->header);
    g_free (c->draft);
    g_free (c->sound);
    g_free (c->oldest_id);
    g_ptr_array_free (c->posts, TRUE);
    g_clear_pointer (&c->members, g_ptr_array_unref);
    g_free (c);
}

/* --------------------------------------------------------------------------------------------- */

void
channel_delete_post (channel_t *channel, post_t *post)
{
    if (post->deleted)
        return;

    post->deleted = TRUE;
    for (guint i = 0; post->id != NULL && i < channel->posts->len; i++)
    {
        post_t *other = g_ptr_array_index (channel->posts, i);

        if (post->root_id == NULL && g_strcmp0 (other->root_id, post->id) == 0)
            other->deleted = TRUE;
        else if (post->root_id != NULL && g_strcmp0 (other->id, post->root_id) == 0
                 && other->reply_count > 0)
            other->reply_count--;
    }
}

/* --------------------------------------------------------------------------------------------- */

char *
model_label (const char *text)
{
    g_autofree char *valid = g_utf8_make_valid (text, -1);
    GString *label = g_string_new (NULL);
    const char *p;

    for (p = valid; *p != '\0'; p = g_utf8_next_char (p))
    {
        const gunichar ch = g_utf8_get_char (p);

        if (!g_unichar_iscntrl (ch) && g_unichar_type (ch) != G_UNICODE_FORMAT)
            g_string_append_unichar (label, ch);
    }
    return g_string_free (label, FALSE);
}
