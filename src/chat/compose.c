/* turbomost: writing, editing and the drafts of the chat. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "src/chat/private.h"
#include "src/drafts.h"
#include "src/emoji-names.h"

/* --------------------------------------------------------------------------------------------- */

void
chat_edit_free (gpointer data)
{
    chat_edit_t *edit = data;

    g_free (edit->id);
    g_free (edit->text);
    g_free (edit);
}

/* --------------------------------------------------------------------------------------------- */

gboolean
chat_edit_has_id (gpointer key, gpointer value, gpointer id)
{
    (void) key;
    return g_strcmp0 (((const chat_edit_t *) value)->id, id) == 0;
}

/* --------------------------------------------------------------------------------------------- */

gboolean
chat_saving_edit (void)
{
    return chat.edit_id != NULL && g_strcmp0 (chat.edit_id, chat.saving_id) == 0;
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_leave_edit (void)
{
    g_clear_pointer (&chat.edit_id, g_free);
    g_clear_pointer (&chat.edit_draft, g_free);
    textarea_set_read_only (chat.area, FALSE);
}

/* --------------------------------------------------------------------------------------------- */

void
chat_finish_edit (void)
{
    g_autofree char *draft = g_steal_pointer (&chat.edit_draft);

    chat_leave_edit ();
    textarea_set_text (chat.area, draft);
    textarea_move_end (chat.area);
    chat_layout ();
    widget_draw (WIDGET (chat.dlg));
}

/* --------------------------------------------------------------------------------------------- */

gboolean
chat_own_post (const post_t *post)
{
    return post->id != NULL && !post->deleted && !post->ephemeral && post->delivery == POST_DELIVERED
        && (chat.session != NULL ? mm_session_owns_post (chat.session, post)
                                 : g_strcmp0 (post->user_id, g_get_user_name ()) == 0);
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
chat_can_edit (const post_t *post)
{
    // What one's webhook says is not written here.
    return chat_own_post (post) && !post->webhook
        && g_strcmp0 (post->root_id, chat.thread_active ? chat.thread_id : NULL) == 0;
}

/* --------------------------------------------------------------------------------------------- */

gboolean
chat_begin_edit (const post_t *selected, gboolean require_empty)
{
    const post_t *latest = selected;
    g_autofree char *text = textarea_get_text (chat.area);

    if ((require_empty && *text != '\0') || chat.channel == NULL
        || chat.edit_id != NULL || chat.saving_id != NULL)
        return FALSE;

    if (selected != NULL && !chat_can_edit (selected))
    {
        message (0, _("Edit message"), "%s", _("You can only edit your own sent messages."));
        return FALSE;
    }

    if (latest == NULL)
        for (guint i = chat.channel->posts->len; i > 0; i--)
        {
            const post_t *post = g_ptr_array_index (chat.channel->posts, i - 1);

            if (chat_can_edit (post) && (latest == NULL || post->time_ms > latest->time_ms))
                latest = post;
        }
    if (latest == NULL)
        return FALSE;

    chat.edit_id = g_strdup (latest->id);
    chat.edit_draft = g_steal_pointer (&text);
    textarea_set_text (chat.area, latest->text);
    textarea_move_end (chat.area);
    chat_layout ();
    widget_draw (WIDGET (chat.dlg));
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_save_edit (const char *text)
{
    if (chat.saving_id != NULL)
        return;
    if (chat.session != NULL)
    {
        chat.saving_id = g_strdup (chat.edit_id);
        textarea_set_read_only (chat.area, TRUE);
        if (!mm_session_edit (chat.session, chat.channel, chat.edit_id, text))
        {
            g_clear_pointer (&chat.saving_id, g_free);
            textarea_set_read_only (chat.area, FALSE);
        }
        widget_draw (WIDGET (chat.dlg));
        return;
    }

    for (guint i = 0; i < chat.channel->posts->len; i++)
    {
        post_t *post = g_ptr_array_index (chat.channel->posts, i);

        if (g_strcmp0 (post->id, chat.edit_id) == 0)
        {
            g_free (post->text);
            post->text = g_strdup (text);
            break;
        }
    }
    feed_changed (chat_active_feed ());
    chat_finish_edit ();
}

/* --------------------------------------------------------------------------------------------- */

/* The files of the message being written, NULL for none */
GPtrArray *
chat_attached (void)
{
    const char *key = chat_composer_key ();

    return key != NULL ? g_hash_table_lookup (chat.attached, key) : NULL;
}

/* --------------------------------------------------------------------------------------------- */

/* The text of a command not run goes back where it was written; FALSE if something else is there
   now. */
static gboolean
chat_give_back (channel_t *channel, const char *root_id, const char *text)
{
    const gboolean here = channel == chat.channel
        && g_strcmp0 (chat.thread_active ? chat.thread_id : NULL, root_id) == 0;

    if (here && chat.edit_id != NULL)
    {
        // It comes to the composer once the message is edited.
        if (chat.edit_draft != NULL && *chat.edit_draft != '\0')
            return FALSE;
        g_free (chat.edit_draft);
        chat.edit_draft = g_strdup (text);
    }
    else if (here)
    {
        g_autofree char *written = textarea_get_text (chat.area);

        if (*written != '\0')
            return FALSE;
        textarea_set_text (chat.area, text);
        textarea_move_end (chat.area);
        chat_layout ();
        widget_draw (WIDGET (chat.dlg));
    }
    else if (root_id != NULL)
    {
        const char *draft = g_hash_table_lookup (chat.thread_drafts, root_id);

        if (draft != NULL && *draft != '\0')
            return FALSE;
        g_hash_table_replace (chat.thread_drafts, g_strdup (root_id), g_strdup (text));
    }
    else
    {
        if (channel->draft != NULL && *channel->draft != '\0')
            return FALSE;
        g_free (channel->draft);
        channel->draft = g_strdup (text);
    }
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

/* A text whole, in lines no wider than a window */
static void
chat_append_wrapped (GString *all, const char *text, int width)
{
    g_auto (GStrv) lines = g_strsplit (text, "\n", -1);

    for (char **line = lines; *line != NULL; line++)
    {
        g_autofree char *label = model_label (*line);
        int cells = 0;

        g_string_append_c (all, '\n');
        for (const char *p = label; *p != '\0'; p = g_utf8_next_char (p))
        {
            cells += str_term_char_width (p);
            if (cells > width)
            {
                g_string_append_c (all, '\n');
                cells = str_term_char_width (p);
            }
            g_string_append_len (all, p, g_utf8_next_char (p) - p);
        }
    }
}

/* --------------------------------------------------------------------------------------------- */

void
chat_command_failed (channel_t *channel, const char *root_id, const char *text, gboolean unknown)
{
    const gsize length = strcspn (text, " \t\n");
    g_autofree char *part = g_strndup (text, length);
    g_autofree char *name = model_label (part);
    g_autofree char *before = chat.notice != NULL && chat.notice == chat.notice_text
        ? g_steal_pointer (&chat.notice_text) : NULL;
    const gboolean back = chat_give_back (channel, root_id, text);
    g_autofree char *why = unknown
        ? g_strdup_printf (_ ("There is no command %s.\nTo send the text as a message, put a space before it."),
                           str_trunc (name, 40))
        : g_strdup (_ ("The server did not run the command, or there is no connection."));

    g_free (chat.notice_text);
    // What has no place in the composer is told at least.
    {
        g_autoptr (GString) all = g_string_new (before);  // one not told of yet

        g_string_append_printf (all, "%s%s", all->len != 0 ? "\n\n" : "", why);
        if (!back)
        {
            g_string_append_c (all, '\n');
            chat_append_wrapped (all, text, MAX (20, COLS - 12));
        }
        chat.notice_text = g_strdup (all->str);
    }
    // Not from here: a window would run inside the answer of the network.
    chat.notice_title = _ ("Command");
    chat.notice = chat.notice_text;
    widget_idle (WIDGET (chat.dlg), TRUE);
}

/* --------------------------------------------------------------------------------------------- */

/* A message the server did not put off goes back where it was written, or is told whole. */
void
chat_schedule_failed (channel_t *channel, const char *root_id, const char *text, const GPtrArray *files)
{
    // One of a channel there is no more is told of, not given back.
    const gboolean back = text != NULL && channel != NULL && chat_give_back (channel, root_id, text);
    // Its files go back to the composer they came from, unless it has others now.
    const char *key = root_id != NULL ? root_id : channel == NULL ? NULL : channel->id != NULL ? channel->id
                                                                                                : channel->name;

    if (back && files != NULL && files->len != 0 && key != NULL && !g_hash_table_contains (chat.attached, key))
    {
        GPtrArray *copies = g_ptr_array_new_with_free_func (post_file_free);

        for (guint i = 0; i < files->len; i++)
        {
            const post_file_t *file = g_ptr_array_index ((GPtrArray *) files, i);
            post_file_t *copy = post_file_new (NULL, file->name, file->size);

            copy->data = file->data != NULL ? g_bytes_ref (file->data) : NULL;
            g_ptr_array_add (copies, copy);
        }
        g_hash_table_insert (chat.attached, g_strdup (key), copies);
        chat_layout ();
    }
    g_autoptr (GString) all = g_string_new (_ ("The server did not schedule the message, or there is no connection."));

    if (!back && text != NULL)
    {
        g_string_append_c (all, '\n');
        chat_append_wrapped (all, text, MAX (20, COLS - 12));
    }
    g_free (chat.notice_text);
    chat.notice_text = g_strdup (all->str);
    // Not from here: a window would run inside the answer of the network.
    chat.notice_title = _ ("Schedule message");
    chat.notice = chat.notice_text;
    widget_idle (WIDGET (chat.dlg), TRUE);
}

/* --------------------------------------------------------------------------------------------- */

/* The message being written, with its files, sent at a time asked for */
void
chat_send_later (void)
{
    g_autofree char *text = g_strchomp (textarea_get_text (chat.area));
    GPtrArray *files = chat.edit_id == NULL ? chat_attached () : NULL;
    mm_session_t *session = chat.channel != NULL ? chat_session_of_channel (chat.channel) : NULL;
    const chat_server_t *server = session != NULL ? chat_server_of_session (session) : NULL;

    if (chat.edit_id != NULL)
        message (0, _ ("Schedule message"), "%s", _ ("Finish the edit first."));
    else if (chat.channel == NULL || (*text == '\0' && files == NULL))
        message (0, _ ("Schedule message"), "%s", _ ("There is nothing to send."));
    else if (*text == '/')
        message (0, _ ("Schedule message"), "%s", _ ("A command cannot be sent later."));
    else if (chat_schedule (server, chat.channel, text, chat.thread_active ? chat.thread_id : NULL, files))
    {
        if (files != NULL)
            g_hash_table_remove (chat.attached, chat_composer_key ());
        textarea_set_text (chat.area, "");
        chat_layout ();
        widget_draw (WIDGET (chat.dlg));
    }
}

/* --------------------------------------------------------------------------------------------- */

/* +:name: is a reaction to the last message of the thread open, or of the channel; FALSE for other
   text */
static gboolean
chat_react_typed (const char *text)
{
    const gsize length = strlen (text);
    g_autofree char *name = NULL;
    WFeed *feed = chat.thread_active ? chat.thread_feed : chat.feed;
    const post_t *last = NULL;
    const post_t *root = NULL;
    guint replies = 0;

    if (length < 4 || text[0] != '+' || text[1] != ':' || text[length - 1] != ':')
        return FALSE;
    name = g_strndup (text + 2, length - 3);
    if (strspn (name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_+-") != strlen (name))
        return FALSE;
    for (guint i = chat.channel->posts->len; i > 0 && last == NULL; i--)
    {
        const post_t *post = g_ptr_array_index (chat.channel->posts, i - 1);

        if (post->id != NULL && !post->deleted && !post->ephemeral && post->delivery == POST_DELIVERED
            && (chat.thread_active ? g_strcmp0 (post->id, chat.thread_id) == 0
                                         || g_strcmp0 (post->root_id, chat.thread_id) == 0
                                   : post->root_id == NULL))
            last = post;
    }
    // The replies of the thread may be on their way: the last one here would not be the last.
    for (guint i = 0; chat.thread_active && i < chat.channel->posts->len; i++)
    {
        const post_t *post = g_ptr_array_index (chat.channel->posts, i);

        if (g_strcmp0 (post->id, chat.thread_id) == 0)
            root = post;
        else if (g_strcmp0 (post->root_id, chat.thread_id) == 0 && post->id != NULL && !post->deleted
                 && !post->ephemeral && post->delivery == POST_DELIVERED)
            replies++;
    }
    // The thread followed knows the time of its last reply too.
    if ((root != NULL && replies < root->reply_count)
        || (chat.thread_active && last != NULL && chat_thread_last_reply (chat.thread_id) > last->time_ms))
    {
        message (0, _ ("React"), "%s", _ ("The replies are not here yet. Try again in a moment."));
        return TRUE;
    }
    if (last == NULL || !feed_show_post (feed, last->id))
    {
        message (0, _ ("React"), "%s", _ ("There is no message to react to."));
        return TRUE;
    }
    // Kept where it was written if it could not be asked for
    if (chat_react (feed, name))
    {
        textarea_set_text (chat.area, "");
        chat_layout ();
        widget_draw (WIDGET (chat.dlg));
    }
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_run_command (const char *text)
{
    const char *root_id = chat.thread_active ? chat.thread_id : NULL;

    // Cleared before: a command that fails at once comes back.
    textarea_set_text (chat.area, "");
    chat_layout ();
    if (chat.session != NULL && !mm_session_command (chat.session, chat.channel, text, root_id))
    {
        textarea_set_text (chat.area, text);
        textarea_move_end (chat.area);
        chat_layout ();
        message (D_ERROR, _ ("Command"), "%s", _ ("There is no connection."));
    }
    if (chat.session == NULL)
    {
        if (strcmp (text, "/away") == 0)
        {
            post_t *post = post_new (g_get_real_time () / 1000, "System", "You are now away");

            post->id = g_uuid_string_random ();
            post->root_id = g_strdup (root_id);
            post->ephemeral = TRUE;
            g_ptr_array_add (chat.channel->posts, post);
            feed_changed (chat.feed);
            if (chat.thread_id != NULL)
                feed_changed (chat.thread_feed);
        }
        else
            chat_command_failed (chat.channel, root_id, text, TRUE);
    }
    widget_draw (WIDGET (chat.dlg));
}

/* --------------------------------------------------------------------------------------------- */

void
chat_send (void)
{
    g_autofree char *text = g_strchomp (textarea_get_text (chat.area));
    GPtrArray *files = chat.edit_id == NULL ? chat_attached () : NULL;

    if ((*text != '\0' || files != NULL) && chat.channel != NULL)
    {
        if (chat.edit_id != NULL)
        {
            chat_save_edit (text);
            return;
        }
        // +:name: alone reacts to the last message, as in the web client.
        if (files == NULL && chat_react_typed (text))
            return;
        // One with a space before it is a message.
        if (*text == '/')
        {
            // Not sent as a message with them: what a command is given may be for nobody else.
            if (files != NULL)
                message (D_ERROR, _ ("Command"), "%s",
                         _ ("A command takes no files. Remove them, or put a space before the text."));
            else
                chat_run_command (text);
            return;
        }
        if (chat.session != NULL)
        {
            // A thread of the list is open with no messages of its channel loaded.
            if ((!chat.channel->loaded && !chat.thread_active)
                || !mm_session_send_files (chat.session, chat.channel, text,
                                           chat.thread_active ? chat.thread_id : NULL, files))
                return;
        }
        else
        {
            post_t *post = post_new (g_get_real_time () / 1000, g_get_user_name (), text);

            post->id = g_uuid_string_random ();
            post->user_id = g_strdup (g_get_user_name ());
            post->root_id = chat.thread_active ? g_strdup (chat.thread_id) : NULL;
            post->files = files != NULL ? g_ptr_array_ref (files) : NULL;
            for (guint i = 0; files != NULL && i < files->len; i++)
                ((post_file_t *) g_ptr_array_index (files, i))->id = g_strdelimit (g_uuid_string_random (), "-", '0');
            g_ptr_array_add (chat.channel->posts, post);
        }
        if (files != NULL)
            g_hash_table_remove (chat.attached, chat_composer_key ());
        if (!chat.thread_active)
            chat_show_tab (CHAT_TAB_MESSAGES);
        chat_files_update ();
        textarea_set_text (chat.area, "");
        chat_layout ();
        feed_changed (chat.feed);
        if (chat.thread_id != NULL)
            feed_changed (chat.thread_feed);
        chat_threads_update ();
        (void) send_message (chat_active_feed (), NULL, MSG_ACTION, CK_Bottom, NULL);
        widget_draw (WIDGET (chat.dlg));
    }
}

/* --------------------------------------------------------------------------------------------- */

const char *
chat_composer_key (void)
{
    if (chat.thread_active)
        return chat.thread_id;
    if (chat.channel == NULL)
        return NULL;
    return chat.channel->id != NULL ? chat.channel->id : chat.channel->name;
}

/* --------------------------------------------------------------------------------------------- */

void
chat_save_draft (void)
{
    const char *key = chat_composer_key ();
    g_autofree char *draft = chat.edit_id != NULL ? g_strdup (chat.edit_draft)
                                                 : textarea_get_text (chat.area);

    if (chat.edit_id != NULL && key != NULL)
    {
        chat_edit_t *edit = g_new0 (chat_edit_t, 1);

        edit->id = g_strdup (chat.edit_id);
        edit->text = textarea_get_text (chat.area);
        g_hash_table_replace (chat.edits, g_strdup (key), edit);
    }

    if (chat.thread_active)
        g_hash_table_replace (chat.thread_drafts, g_strdup (chat.thread_id), g_steal_pointer (&draft));
    else if (chat.channel != NULL)
    {
        g_free (chat.channel->draft);
        chat.channel->draft = g_steal_pointer (&draft);
    }
}

/* --------------------------------------------------------------------------------------------- */

static void chat_attach (GPtrArray *files, gboolean focus);

/* --------------------------------------------------------------------------------------------- */

/* A reply prepared outside, by turbomost ctl draft, for the channel or the thread of the composer:
   it goes in when the composer is empty, else it waits and is told of once. */
void
chat_take_prepared (void)
{
    static char *told = NULL;  // the one told of, not told of again
    mm_session_t *session = chat.channel != NULL ? chat_session_of_channel (chat.channel) : NULL;
    const chat_server_t *server = session != NULL ? chat_server_of_session (session) : NULL;
    const char *root_id = chat.thread_active ? chat.thread_id : NULL;
    g_autofree char *text = NULL;
    g_autofree char *written = NULL;

    if (server == NULL || chat.channel->id == NULL || chat.edit_id != NULL)
        return;
    text = drafts_peek (server->host, chat.channel->id, root_id);
    if (text == NULL)
        return;
    written = textarea_get_text (chat.area);
    // Files attached are a message being written too.
    if (*g_strstrip (written) == '\0' && chat_attached () == NULL)
    {
        GPtrArray *paths = NULL;
        g_autofree char *kept = NULL;

        g_free (text);
        text = drafts_take (server->host, chat.channel->id, root_id, &paths, &kept);
        if (text == NULL)
            return;
        textarea_set_text (chat.area, text);
        textarea_move_end (chat.area);
        // Its files, attached as by Message > Attach file
        if (paths != NULL || kept != NULL)
        {
            g_autoptr (GPtrArray) files = g_ptr_array_new_with_free_func (post_file_free);
            g_autoptr (GString) failed = g_string_new (NULL);

            if (kept != NULL)
                g_string_append_printf (failed, "%s\n%s", _ ("Some files of the reply could not be read. They are kept in:"),
                                        kept);

            // Only those read go from where they were: the others stay, and are told of, as
            // they may be the only copy.
            GPtrArray *read = g_ptr_array_new_with_free_func (g_free);
            gboolean unread = FALSE;

            for (guint i = 0; paths != NULL && i < paths->len; i++)
            {
                g_autoptr (GError) error = NULL;
                post_file_t *file = attachment_read (g_ptr_array_index (paths, i), &error);

                if (file != NULL)
                {
                    g_ptr_array_add (files, file);
                    g_ptr_array_add (read, g_strdup (g_ptr_array_index (paths, i)));
                }
                else
                {
                    g_string_append_printf (failed, "%s%s", failed->len != 0 ? "\n" : "",
                                            error != NULL ? error->message : "?");
                    unread = TRUE;
                }
            }
            if (unread && kept == NULL)
            {
                g_autofree char *slot = g_path_get_dirname (g_ptr_array_index (paths, 0));
                g_autofree char *all = g_path_get_dirname (slot);
                g_autofree char *dir = g_path_get_dirname (all);

                g_string_append_printf (failed, "\n\n%s\n%s", _ ("The files not read are kept in:"), dir);
            }
            if (read->len != 0)
                drafts_files_done (read);
            else
                g_ptr_array_unref (read);
            if (paths != NULL)
                g_ptr_array_unref (paths);
            chat_attach (files, FALSE);
            if (failed->len != 0)
            {
                // Told after the change of the channel, as the notice below is
                g_free (chat.notice_text);
                chat.notice_text = g_string_free (g_steal_pointer (&failed), FALSE);
                chat.notice_title = _ ("Prepared reply");
                chat.notice = chat.notice_text;
                widget_idle (WIDGET (chat.dlg), TRUE);
            }
        }
        g_clear_pointer (&told, g_free);
        chat_layout ();
        widget_draw (WIDGET (chat.dlg));
        return;
    }
    {
        g_autofree char *path = drafts_path (server->host, chat.channel->id, root_id);

        if (g_strcmp0 (path, told) == 0)
            return;
        g_free (told);
        told = g_steal_pointer (&path);
    }
    // Not from here: a window would run inside the change of the channel.
    chat.notice_title = _ ("Prepared reply");
    chat.notice = _ ("A prepared reply is waiting here: empty the composer to have it.");
    widget_idle (WIDGET (chat.dlg), TRUE);
}

/* --------------------------------------------------------------------------------------------- */

void
chat_restore_draft (void)
{
    // Another composer: the picture of the one before is not of it.
    chat_pasted_hide ();
    const char *key = chat_composer_key ();
    const chat_edit_t *edit = key != NULL ? g_hash_table_lookup (chat.edits, key) : NULL;

    chat_leave_edit ();
    textarea_set_text (chat.area,
                       chat.thread_active ? g_hash_table_lookup (chat.thread_drafts, chat.thread_id)
                              : chat.channel != NULL ? chat.channel->draft : NULL);
    if (edit != NULL)
    {
        chat.edit_id = g_strdup (edit->id);
        chat.edit_draft = textarea_get_text (chat.area);
        textarea_set_text (chat.area, edit->text);
        textarea_move_end (chat.area);
        textarea_set_read_only (chat.area, chat_saving_edit ());
        g_hash_table_remove (chat.edits, key);
    }
    chat_take_prepared ();
}

/* --------------------------------------------------------------------------------------------- */

void
chat_focus_composer (gboolean thread)
{
    chat.thread_active = thread;
    chat.showing_md = FALSE;
    chat_restore_draft ();
    chat_layout ();
    widget_select (WIDGET (chat.area));
    widget_draw (WIDGET (chat.dlg));
}

/* --------------------------------------------------------------------------------------------- */

void
chat_set_thread (const char *root_id)
{
    chat_save_draft ();
    g_free (chat.thread_id);
    chat.thread_id = g_strdup (root_id);
    // One marked unread is read once it is opened again.
    g_clear_pointer (&chat.demo_kept_unread, g_free);
    if (chat.session != NULL)
        mm_session_thread_opened (chat.session);
    // Beside the list of the threads there is a channel with a thread alone: what is being edited
    // in it waits for the channel.
    if (root_id == NULL && chat.showing_threads)
        chat.channel = NULL;
    feed_set_thread (chat.thread_feed, chat.thread_id);
    feed_set_posts (chat.thread_feed, root_id != NULL ? chat.channel->posts : NULL);
    chat_focus_composer (root_id != NULL);
    if (chat.session != NULL && root_id != NULL)
        mm_session_thread (chat.session, chat.channel, root_id);
    chat_thread_seen (TRUE);
    chat_threads_left ();
}

/* --------------------------------------------------------------------------------------------- */

void
chat_open_thread (const post_t *post)
{
    if (chat.channel != NULL && !chat_showing_trace ()
        && post != NULL && post->id != NULL && !post->deleted && !post->ephemeral)
    {
        if (g_strcmp0 (chat.thread_id, post->id) != 0)
            chat_set_thread (post->id);
        else if (!chat.thread_active)
        {
            chat_save_draft ();
            chat_focus_composer (TRUE);
        }
        else
            widget_select (WIDGET (chat.area));
    }
}

/* --------------------------------------------------------------------------------------------- */

void
chat_toggle_md (void)
{
    if (chat_saving_edit ())
        return;

    chat.showing_md = !chat.showing_md;
    if (chat.showing_md)
    {
        g_autofree char *text = textarea_get_text (chat.area);

        feed_set_preview (chat.preview, text);
    }
    else
        feed_set_preview (chat.preview, NULL);
    chat_layout ();
    widget_select (chat.showing_md ? WIDGET (chat.preview) : WIDGET (chat.area));
    widget_draw (WIDGET (chat.dlg));
}

/* --------------------------------------------------------------------------------------------- */

void
chat_pick_emoji (void)
{
    const char *symbol;

    if (chat_saving_edit ())
        return;
    if (chat.showing_md)
        chat_toggle_md ();
    widget_select (WIDGET (chat.area));
    symbol = emoji_picker_run (&WIDGET (chat.area)->rect, NULL);
    if (symbol != NULL)
    {
        g_autoptr (GString) text = g_string_new (symbol);

        send_message (chat.area, NULL, MSG_PASTE, 0, text);
    }
    widget_draw (WIDGET (chat.dlg));
}

/* --------------------------------------------------------------------------------------------- */

/* A reaction to the message selected: the one named is added or taken away, for "" one is chosen */
gboolean
chat_react (WFeed *feed, const char *name)
{
    const post_t *post = feed_selected_post (feed);
    channel_t *channel = chat.channel;
    const char *chosen = name;
    g_autofree char *id = NULL;
    post_t *found;
    gboolean added;

    if (post == NULL && feed_select_last_visible (feed))
        post = feed_selected_post (feed);
    if (post == NULL || post->id == NULL || post->ephemeral || post->delivery != POST_DELIVERED)
    {
        message (0, _ ("React"), "%s", _ ("Select a message first."));
        return FALSE;
    }
    id = g_strdup (post->id);
    if (*name == '\0' && emoji_picker_run (&WIDGET (chat.area)->rect, &chosen) == NULL)
    {
        widget_draw (WIDGET (chat.dlg));
        return FALSE;
    }

    // The network goes on while the emoji is chosen.
    found = chat.channel == channel ? chat_find_post (id) : NULL;
    if (found == NULL || found->deleted)
    {
        widget_draw (WIDGET (chat.dlg));
        return FALSE;
    }
    // The one there already may have another name of the same emoji: thumbsup is +1.
    {
        const char *same = NULL;

        for (guint i = 0; found->reactions != NULL && i < found->reactions->len; i++)
        {
            const char *other = ((const post_reaction_t *) g_ptr_array_index (found->reactions, i))->name;

            if (strcmp (other, chosen) == 0)
            {
                same = other;
                break;
            }
            if (same == NULL && emoji_by_name (other) != NULL
                && g_strcmp0 (emoji_by_name (other), emoji_by_name (chosen)) == 0)
                same = other;
        }
        if (same != NULL)
            chosen = same;
    }
    added = *name == '\0' || !post_has_own_reaction (found, chosen);

    {
        // The name may be of a reaction that goes.
        g_autofree char *reaction = g_strdup (chosen);

        if (chat.session == NULL)
        {
            (void) post_react (found, reaction, g_get_user_name (), TRUE, added);
            feed_changed (chat.feed);
            feed_changed (chat.thread_feed);
        }
        else if (!mm_session_react (chat.session, channel, id, reaction, added))
        {
            message (D_ERROR, _ ("React"), "%s", _ ("There is no connection."));
            widget_draw (WIDGET (chat.dlg));
            return FALSE;
        }
    }
    widget_draw (WIDGET (chat.dlg));
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

void
chat_reply (WFeed *feed)
{
    const post_t *post = feed_selected_post (feed);

    if (post == NULL)
    {
        widget_select (WIDGET (feed));
        feed_select_last_visible (feed);
    }
    else if (chat.thread_active)
        widget_select (WIDGET (chat.area));
    else
        chat_open_thread (post);
}

/* --------------------------------------------------------------------------------------------- */

/* Takes the files; with @focus the composer is shown and has the focus, as when the user attaches
   them, else they are added where the focus is not */
static void
chat_attach (GPtrArray *files, gboolean focus)
{
    const char *key = chat_composer_key ();
    GPtrArray *attached = chat_attached ();

    if (key == NULL || files->len == 0)
        return;
    if (attached == NULL)
    {
        attached = g_ptr_array_new_with_free_func (post_file_free);
        g_hash_table_insert (chat.attached, g_strdup (key), attached);
    }
    const post_file_t *picture = NULL;

    // The last picture among them is shown for a moment, as it is pasted.
    for (guint i = 0; i < files->len; i++)
    {
        const post_file_t *file = g_ptr_array_index (files, i);
        gsize len = 0;
        const guchar *data = file->data != NULL ? g_bytes_get_data (file->data, &len) : NULL;
        g_autofree char *type = data != NULL ? g_content_type_guess (file->name, data, len, NULL) : NULL;
        g_autofree char *mime = type != NULL ? g_content_type_get_mime_type (type) : NULL;

        if (mime != NULL && g_str_has_prefix (mime, "image/"))
            picture = file;
    }
    while (files->len != 0)
        g_ptr_array_add (attached, g_ptr_array_steal_index (files, 0));
    if (focus && chat.showing_md)
        chat_toggle_md ();
    if (focus)
        widget_select (WIDGET (chat.area));
    widget_draw (WIDGET (chat.dlg));
    if (picture != NULL)
        chat_pasted_show (picture);
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
chat_can_attach (void)
{
    if (chat.edit_id != NULL)
        message (0, _ ("Attach file"), "%s", _ ("Files cannot be added to a message sent already."));
    return chat.channel != NULL && chat.edit_id == NULL;
}

/* --------------------------------------------------------------------------------------------- */

void
chat_attach_file (void)
{
    g_autoptr (GPtrArray) files = g_ptr_array_new_with_free_func (post_file_free);
    g_autoptr (GError) error = NULL;
    g_autofree char *path = NULL;
    post_file_t *file;

    if (!chat_can_attach ())
        return;
    path = file_chooser_dialog (_ ("Attach file"), g_get_home_dir (), "turbomost-attach",
                                FILE_CHOOSER_OPEN, 0);
    if (path == NULL)
        return;
    file = attachment_read (path, &error);
    if (file == NULL)
        message (D_ERROR, _ ("Attach file"), "%s", error->message);
    else
    {
        g_ptr_array_add (files, file);
        chat_attach (files, TRUE);
    }
}

/* --------------------------------------------------------------------------------------------- */

/* Paste whatever the clipboard of the desktop holds. */
void
chat_paste (void)
{
    g_autoptr (GPtrArray) files = g_ptr_array_new_with_free_func (post_file_free);
    g_autoptr (GError) error = NULL;
    g_autofree char *text = NULL;

    switch (attachment_paste (&text, files, &error))
    {
    case CLIPBOARD_FILES:
        if (!chat_can_attach ())
            break;
        if (error != NULL)
            message (D_ERROR, _ ("Attach file"), "%s", error->message);
        chat_attach (files, TRUE);
        break;
    case CLIPBOARD_TEXT:
    {
        g_autoptr (GString) paste = g_string_new (text);

        widget_select (WIDGET (chat.area));
        send_message (chat.area, NULL, MSG_PASTE, 0, paste);
        break;
    }
    default:
    {
        g_autofree char *before = textarea_get_text (chat.area);
        g_autofree char *after = NULL;

        // The clipboard of the program
        send_message (chat.area, NULL, MSG_KEY, KEY_M_SHIFT | KEY_IC, NULL);
        after = textarea_get_text (chat.area);
        if (strcmp (before, after) == 0)
            message (0, _ ("Paste"), "%s", _ ("There is no picture, file or text in the clipboard."));
        break;
    }
    }
}
