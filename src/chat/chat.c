/* turbomost: the window of the chat: its state, its keys and its commands. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <stdint.h>
#ifdef HAVE_SYS_TIMERFD_H
#include <sys/timerfd.h>
#endif
#include <unistd.h>

#include "src/chat/private.h"
#include "src/about.h"
#include "src/key-learn.h"
#ifdef HAVE_LUA_MARKDOWN
#include "src/markdown/message.h"
#endif

/* --------------------------------------------------------------------------------------------- */

chat_state_t chat;

/* --------------------------------------------------------------------------------------------- */

WFeed *
chat_active_feed (void)
{
    return chat.thread_active ? chat.thread_feed : chat.feed;
}

/* --------------------------------------------------------------------------------------------- */

gboolean
chat_showing_trace (void)
{
    return chat.session != NULL
        && (chat.showing_log || chat.channel == NULL || !chat.channel->loaded);
}

/* --------------------------------------------------------------------------------------------- */

void
chat_show_feed (void)
{
    feed_set_posts (chat.feed, chat_showing_trace () ? mm_session_trace (chat_log_session ())
                                 : chat.channel != NULL ? chat.channel->posts : NULL);
}

/* --------------------------------------------------------------------------------------------- */

/* The channel the user sees: the one shown, while the window of the terminal has the focus. Away
   from it, the messages that come are not read: they are counted and told of. */
static channel_t *
chat_seen_channel (void)
{
    return tty_window_focused () && !chat.showing_threads ? chat.channel : NULL;
}

/* --------------------------------------------------------------------------------------------- */

/* The window got or lost the focus: back to it, the channel shown is read. */
static void
chat_focus_changed (void)
{
    // Back, what came meanwhile is new: its line is taken before the channel is seen.
    if (tty_window_focused () && chat.channel != NULL && chat.channel->unread > 0 && !chat.showing_threads)
    {
        feed_set_new_since (chat.feed, chat.channel->viewed_ms);
        feed_changed (chat.feed);
    }
    if (chat.session != NULL)
        mm_session_select (chat.session, chat_seen_channel ());
    chat_thread_seen (FALSE);
    // Prepared meanwhile, by turbomost ctl draft
    if (tty_window_focused ())
        chat_take_prepared ();
}

/* --------------------------------------------------------------------------------------------- */

static int
chat_load_channel (int fd, void *data)
{
    uint64_t expirations;

    (void) data;
    if (read (fd, &expirations, sizeof (expirations)) != sizeof (expirations))
        return 0;

    if (chat.session != NULL)
        mm_session_select (chat.session, chat_seen_channel ());
    return 1;
}

/* --------------------------------------------------------------------------------------------- */

/* What mentions the user is highlighted in the feeds, as the server of the channel has it: @name,
   the words of the settings, the first name, and @here, @channel and @all, which are for everyone */
void
chat_feed_mentions (void)
{
    const char *first = NULL;
    const GPtrArray *words = chat.session != NULL ? mm_session_mention_words (chat.session, &first) : NULL;
    g_autoptr (GPtrArray) all = g_ptr_array_new_with_free_func (g_free);

    if (chat.servers->len == 0)
        g_ptr_array_add (all, g_strconcat ("@", g_get_user_name (), (char *) NULL));
    for (guint i = 0; words != NULL && i < words->len; i++)
        g_ptr_array_add (all, g_strdup (g_ptr_array_index ((GPtrArray *) words, i)));
    if (first != NULL)
        g_ptr_array_add (all, g_strdup (first));
    if (all->len != 0)
    {
        g_ptr_array_add (all, g_strdup ("@here"));
        g_ptr_array_add (all, g_strdup ("@channel"));
        g_ptr_array_add (all, g_strdup ("@all"));
    }
    feed_set_mentions (chat.feed, all, first);
    feed_set_mentions (chat.thread_feed, all, first);
}

/* --------------------------------------------------------------------------------------------- */

void
chat_select_channel (channel_t *channel)
{
    chat_save_draft ();
    g_clear_pointer (&chat.goto_id, g_free);
    chat.showing_md = FALSE;
    chat.showing_threads = FALSE;
    if (chat.thread_id != NULL)
    {
        g_clear_pointer (&chat.thread_id, g_free);
        chat.thread_active = FALSE;
        feed_set_posts (chat.thread_feed, NULL);
        feed_set_thread (chat.thread_feed, NULL);
        chat_layout ();
    }
    chat.channel = channel;
    chat_hints_hide ();
    // The line of the new messages, taken before the channel is seen
    feed_set_new_since (chat.feed, channel != NULL && channel->unread > 0 ? channel->viewed_ms : 0);
    if (channel != NULL && chat.servers->len != 0)
    {
        mm_session_t *session = chat_session_of_channel (channel);

        // What comes to the channel left is unread.
        if (session != chat.session && chat.session != NULL)
            mm_session_select (chat.session, NULL);
        chat.session = session;
        mm_session_visit (session, channel);
    }
    chat.showing_log = FALSE;
    chat.tab = CHAT_TAB_MESSAGES;
    tabset_set_current (chat.tabs, CHAT_TAB_MESSAGES);
    chat_files_update ();
    chat_members_update ();
    chat_show_feed ();
    chat_feed_mentions ();
    chat_restore_draft ();
    chat_layout ();
    if (chat.session != NULL)
    {
#ifdef HAVE_SYS_TIMERFD_H
        const struct itimerspec delay = { .it_value = { .tv_nsec = CHANNEL_LOAD_DELAY_MS * 1000000L } };

        if (chat.channel_timer >= 0 && timerfd_settime (chat.channel_timer, 0, &delay, NULL) == 0)
            mm_session_select (chat.session, NULL);
        else
#endif
            // A system with no such timer loads each channel the tree passes.
            mm_session_select (chat.session, chat_seen_channel ());
    }
}

/* --------------------------------------------------------------------------------------------- */

/* The messages, the files or the members of the channel over the composer */
void
chat_show_tab (chat_tab_t tab)
{
    Widget *table = tab == CHAT_TAB_FILES ? WIDGET (chat.files)
        : tab == CHAT_TAB_MEMBERS ? WIDGET (chat.members) : NULL;

    if (chat.tab == tab || chat.showing_threads)
        return;
    if (tab != CHAT_TAB_MESSAGES && chat.showing_log)
        chat_toggle_log ();

    chat.tab = tab;
    tabset_set_current (chat.tabs, (int) tab);
    chat_files_update ();
    chat_members_update ();
    widget_select (table != NULL && widget_get_state (table, WST_VISIBLE) ? table : WIDGET (chat.area));
    widget_draw (WIDGET (chat.dlg));
    if (tab == CHAT_TAB_FILES)
    {
        chat.files_pages = FILES_PAGES;
        chat_files_older ();
    }
    // Asked for each time: people come and go with no message.
    if (tab == CHAT_TAB_MEMBERS && chat.session != NULL)
    {
        mm_session_members (chat.session, chat.channel);
        widget_draw (WIDGET (chat.dlg));
    }
}

/* --------------------------------------------------------------------------------------------- */

/* The post the user means: that of the file, or the one selected in the feed */
const post_t *
chat_selected_post (void)
{
    const files_row_t *row = files_table_current (chat.files);

    if (!widget_get_state (WIDGET (chat.files), WST_VISIBLE) || chat.thread_active)
        return feed_selected_post (chat_active_feed ());
    for (guint i = 0; row != NULL && chat.channel != NULL && i < chat.channel->posts->len; i++)
    {
        const post_t *post = g_ptr_array_index (chat.channel->posts, i);

        if (g_strcmp0 (post->id, row->post_id) == 0)
            return post;
    }
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_copy_text (const char *text)
{
    mc_event_raise (MCEVENT_GROUP_CORE, "clipboard_text_to_file", (gpointer) text);
    mc_event_raise (MCEVENT_GROUP_CORE, "clipboard_file_to_ext_clip", NULL);
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_copy (void)
{
    WFeed *feed = widget_get_state (WIDGET (chat.thread_feed), WST_FOCUSED) ? chat.thread_feed
        : widget_get_state (WIDGET (chat.feed), WST_FOCUSED) ? chat.feed : chat_active_feed ();
    const post_t *post = chat_selected_post ();
    g_autofree char *selected =
        widget_get_state (WIDGET (feed), WST_VISIBLE) ? feed_selected_text (feed) : NULL;

    // The text selected with the mouse, or else the message selected
    if (selected != NULL)
    {
        chat_copy_text (selected);
        return;
    }

    if (post == NULL)
    {
        message (0, _ ("Copy"), "%s", _ ("Select a message first."));
        return;
    }
    {
        g_autofree char *whole = post_whole_text (post);

        mc_event_raise (MCEVENT_GROUP_CORE, "clipboard_text_to_file", whole);
    }
    mc_event_raise (MCEVENT_GROUP_CORE, "clipboard_file_to_ext_clip", NULL);
}

/* --------------------------------------------------------------------------------------------- */

/* The link to the message selected, or to the first of its thread, as Mattermost gives it:
   https://host/team/pl/ID; a conversation with people, which has no team, has _redirect there. */
/* The address of the server for links, with no "/" at its end */

static char *
chat_link_host (const chat_server_t *server)
{
    char *host = g_strdup (server->host);

    while (*host != '\0' && host[strlen (host) - 1] == '/')
        host[strlen (host) - 1] = '\0';
    return host;
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_copy_link (gboolean thread)
{
    const post_t *post = chat_selected_post ();
    mm_session_t *session = chat.channel != NULL ? chat_session_of_channel (chat.channel) : NULL;
    const chat_server_t *server = session != NULL ? chat_server_of_session (session) : NULL;
    const char *title = thread ? _ ("Copy link to thread") : _ ("Copy link to message");
    const char *id;
    g_autofree char *team = NULL;
    g_autofree char *host = NULL;
    g_autofree char *link = NULL;

    if (post == NULL || post->id == NULL)
    {
        message (0, title, "%s", post == NULL ? _ ("Select a message first.") : _ ("The message is not sent yet."));
        return;
    }
    if (server == NULL)
    {
        message (0, title, "%s", _ ("The messages of the demo have no links."));
        return;
    }
    id = thread && post->root_id != NULL ? post->root_id : post->id;
    team = mm_session_team_name (session, chat.channel->team_id);
    host = chat_link_host (server);
    link = g_strdup_printf ("%s/%s/pl/%s", host, team != NULL ? team : "_redirect", id);
    chat_copy_text (link);
}

/* --------------------------------------------------------------------------------------------- */
/* The link to the thread open, by its first message */

static void
chat_copy_open_thread_link (void)
{
    mm_session_t *session = chat.channel != NULL ? chat_session_of_channel (chat.channel) : NULL;
    const chat_server_t *server = session != NULL ? chat_server_of_session (session) : NULL;
    g_autofree char *team = NULL;
    g_autofree char *host = NULL;
    g_autofree char *link = NULL;

    if (chat.thread_id == NULL)
        return;
    if (server == NULL)
    {
        message (0, _ ("Copy link"), "%s", _ ("The messages of the demo have no links."));
        return;
    }
    team = mm_session_team_name (session, chat.channel->team_id);
    host = chat_link_host (server);
    link = g_strdup_printf ("%s/%s/pl/%s", host, team != NULL ? team : "_redirect", chat.thread_id);
    chat_copy_text (link);
}

/* --------------------------------------------------------------------------------------------- */
/* The address of the channel, as the web client has it: /team/channels/name. A direct message
   has the names of the two in it, which the web client turns into /team/messages/@name. */

static void
chat_copy_channel_link (void)
{
    channel_t *channel = chat.showing_threads ? NULL : chat.channel;
    mm_session_t *session = channel != NULL ? chat_session_of_channel (channel) : NULL;
    const chat_server_t *server = session != NULL ? chat_server_of_session (session) : NULL;
    g_autofree char *team = NULL;
    g_autofree char *host = NULL;
    g_autofree char *link = NULL;

    if (channel == NULL || channel->handle == NULL)
    {
        message (0, _ ("Copy link"), "%s", _ ("Select a channel first."));
        return;
    }
    if (server == NULL)
    {
        message (0, _ ("Copy link"), "%s", _ ("The channels of the demo have no links."));
        return;
    }
    team = mm_session_team_name (session, channel->team_id);
    if (team == NULL)
        team = mm_session_team_name (session, NULL);
    if (team == NULL)
    {
        message (0, _ ("Copy link"), "%s", _ ("The team of the channel is not known yet."));
        return;
    }
    host = chat_link_host (server);
    link = g_strdup_printf ("%s/%s/channels/%s", host, team, channel->handle);
    chat_copy_text (link);
}

/* --------------------------------------------------------------------------------------------- */

static cb_ret_t chat_execute (long command);

/* --------------------------------------------------------------------------------------------- */
/* The list under [i] goes as a menu does, at the press of the mouse past it */

static void
chat_info_mouse (Widget *w, mouse_msg_t msg, mouse_event_t *event)
{
    if (msg == MSG_MOUSE_DOWN
        && (event->y < 0 || event->y >= w->rect.lines || event->x < 0 || event->x >= w->rect.cols))
    {
        DIALOG (w)->ret_value = B_CANCEL;
        dlg_close (DIALOG (w));
        return;
    }
    dlg_default_mouse_callback (w, msg, event);
}

/* --------------------------------------------------------------------------------------------- */
/* A list dropped under an [i] as a menu: the index of the item chosen, -1 for none */

typedef struct
{
    const char *label;
    long command;
} chat_info_item_t;

static int
chat_info_list (const WButton *button, const chat_info_item_t *items, int count)
{
    const WRect *b = &CONST_WIDGET (button)->rect;
    int cols = 0;
    Listbox *list;
    const chat_info_item_t *chosen;

    // As wide as the longest, with the space the list keeps on each side of it
    for (int i = 0; i < count; i++)
        cols = MAX (cols, str_term_width1 (_ (items[i].label)) + 2);
    // Right under the button, as a menu under its name
    list = listbox_window_dropdown_new (b->y + 1, b->x, count, cols, NULL);
    for (int i = 0; i < count; i++)
        LISTBOX_APPEND_TEXT (list, 0, _ (items[i].label), (void *) &items[i], FALSE);
    WIDGET (list->dlg)->mouse.forced_capture = TRUE;
    WIDGET (list->dlg)->mouse_callback = chat_info_mouse;
    chosen = listbox_run_with_data (list, NULL);
    widget_draw (WIDGET (chat.dlg));
    return chosen != NULL ? (int) (chosen - items) : -1;
}

/* --------------------------------------------------------------------------------------------- */
/* What is done with the channel, in a list under its [i] */

void
chat_channel_info (void)
{
    // The header shown or not, as it is now
    const chat_info_item_t items[] = {
        { N_ ("Copy link"), CK_ChatCopyChannelLink },
        { N_ ("Edit header..."), CK_ChatEditHeader },
        { chat.header_hidden ? N_ ("Show header") : N_ ("Hide header"), CK_ChatShowHeader },
        { N_ ("Members"), CK_ChatMembers },
        { N_ ("Files"), CK_ChatFiles },
        { N_ ("Pinned messages"), CK_ChatPinned },
        { N_ ("Pin or unpin"), CK_ChatPin },
        { N_ ("Notifications..."), CK_ChatNotifyRules },
    };
    channel_t *channel = chat.channel;
    const int chosen = chat_info_list (chat.info_button, items, (int) G_N_ELEMENTS (items));

    // The network goes on while the list is open: another channel may be shown now.
    if (chosen >= 0 && chat.channel == channel && !chat.showing_threads)
        (void) chat_execute (items[chosen].command);
}

/* --------------------------------------------------------------------------------------------- */
/* What is done with the thread open, in a list under the [i] of its frame */

void
chat_thread_info (void)
{
    static const chat_info_item_t items[] = {
        { N_ ("Open in channel"), CK_ChatReply },
        { N_ ("Copy link"), CK_ChatCopyThreadLink },
        { N_ ("Mark as unread"), CK_ChatMarkUnread },
        { N_ ("Save or unsave"), CK_ChatSavePost },
        { N_ ("Follow or unfollow"), CK_ChatFollow },
    };
    g_autofree char *root = g_strdup (chat.thread_id);
    channel_t *channel = chat.channel;
    const int chosen = chat_info_list (chat.thread_info_button, items, (int) G_N_ELEMENTS (items));

    // Another thread may be open now, or none.
    if (chosen < 0 || root == NULL || g_strcmp0 (chat.thread_id, root) != 0 || chat.channel != channel)
        return;
    switch (items[chosen].command)
    {
    case CK_ChatReply:
        // The channel is selected in the tree too, and Back returns to here.
        if (!chat_open_post (channel, root, NULL))
            chat_go_to_post (root, NULL);
        break;
    case CK_ChatCopyThreadLink:
        chat_copy_open_thread_link ();
        break;
    case CK_ChatMarkUnread:
        chat_thread_mark_unread (root, channel);
        break;
    case CK_ChatSavePost:
        chat_save_thread (root, channel);
        break;
    default:
        chat_follow_root (root, channel);
        break;
    }
}

/* --------------------------------------------------------------------------------------------- */

post_t *
chat_find_post (const char *id)
{
    for (guint i = 0; chat.channel != NULL && i < chat.channel->posts->len; i++)
    {
        post_t *post = g_ptr_array_index (chat.channel->posts, i);

        if (g_strcmp0 (post->id, id) == 0)
            return post;
    }
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
chat_has_replies (const post_t *post)
{
    for (guint i = 0; i < chat.channel->posts->len; i++)
    {
        const post_t *other = g_ptr_array_index (chat.channel->posts, i);

        if (!other->deleted && g_strcmp0 (other->root_id, post->id) == 0)
            return TRUE;
    }
    return post->reply_count != 0;
}

/* --------------------------------------------------------------------------------------------- */

/* The first post of the open thread may be deleted here or by someone else. */
void
chat_leave_deleted_thread (void)
{
    const post_t *root = chat.thread_id != NULL ? chat_find_post (chat.thread_id) : NULL;

    if (root != NULL && root->deleted)
        chat_set_thread (NULL);
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_delete (void)
{
    const post_t *post = chat_selected_post ();
    g_autofree char *id = NULL;
    g_autofree char *line = NULL;
    g_autofree char *label = NULL;
    g_autofree char *question = NULL;
    channel_t *channel = chat.channel;

    if (post == NULL)
    {
        message (0, _ ("Delete message"), "%s", _ ("Select a message first."));
        return;
    }
    if (!chat_own_post (post))
    {
        message (0, _ ("Delete message"), "%s", _ ("You can only delete your own messages."));
        return;
    }

    id = g_strdup (post->id);
    line = g_strdelimit (post_whole_text (post), "\n\t", ' ');
    label = model_label (line);
    question = g_strdup_printf ("%s\n\n%s%s", _ ("Delete this message for everyone?"),
                                str_trunc (label, MAX (10, COLS - 20)),
                                chat_has_replies (post) ? _ ("\n\nIts replies will be deleted too.") : "");
    query_set_sel (1);
    if (query_dialog (_ ("Delete message"), question, D_ERROR, 2, _ ("&Delete"), _ ("&Cancel")) != 0)
        return;

    // The network goes on while the question is asked.
    if (chat.channel != channel)
        return;
    if (chat.edit_id != NULL && strcmp (chat.edit_id, id) == 0 && !chat_saving_edit ())
        chat_finish_edit ();
    g_hash_table_foreach_remove (chat.edits, chat_edit_has_id, id);
    if (chat.session != NULL)
        (void) mm_session_delete (chat.session, channel, id);
    else
    {
        channel_delete_post (channel, chat_find_post (id));
        feed_changed (chat.feed);
        feed_changed (chat.thread_feed);
        chat_leave_deleted_thread ();
    }
    widget_draw (WIDGET (chat.dlg));
}

/* --------------------------------------------------------------------------------------------- */

/* Nothing is written, and nothing is attached, to be sent */
static gboolean
chat_input_empty (void)
{
    g_autofree char *text = textarea_get_text (chat.area);

    return *text == '\0' && chat_attached () == NULL;
}

/* --------------------------------------------------------------------------------------------- */

static cb_ret_t
chat_enter (void)
{
    if (chat.showing_md)
        chat_toggle_md ();
    // With nothing written Enter opens the thread selected in the list, if another one is open.
    else if (widget_get_state (WIDGET (chat.area), WST_FOCUSED) && chat.showing_threads
             && widget_get_state (WIDGET (chat.threads), WST_VISIBLE)
             && chat_input_empty () && threads_list_current (chat.threads) != NULL
             && g_strcmp0 (threads_list_current (chat.threads), chat.thread_id) != 0)
        chat_open_current_thread ();
    else if (widget_get_state (WIDGET (chat.area), WST_FOCUSED))
        chat_send ();
    else if (widget_get_state (WIDGET (chat.list), WST_FOCUSED)
             || widget_get_state (WIDGET (chat.threads), WST_FOCUSED)
             || (widget_get_state (WIDGET (chat.files), WST_FOCUSED) && files_table_count () != 0)
             || (widget_get_state (WIDGET (chat.members), WST_FOCUSED) && members_table_count () != 0))
        return MSG_NOT_HANDLED;
    else
        widget_select (WIDGET (chat.area));
    return MSG_HANDLED;
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_cancel (void)
{
    if (chat.showing_md)
        chat_toggle_md ();
    else if (widget_get_state (WIDGET (chat_active_feed ()), WST_FOCUSED)
             && feed_clear_selection (chat_active_feed ()))
        return;
    else if (chat.edit_id != NULL)
    {
        if (!chat_saving_edit ())
            chat_finish_edit ();
    }
    else if (chat.showing_log)
        chat_toggle_log ();
    else if (chat.tab != CHAT_TAB_MESSAGES && !chat.thread_active)
        chat_show_tab (CHAT_TAB_MESSAGES);
    else if (chat_attached () != NULL)
    {
        g_hash_table_remove (chat.attached, chat_composer_key ());
        widget_draw (WIDGET (chat.dlg));
    }
    else if (chat.thread_id != NULL)
        chat_set_thread (NULL);
}

/* --------------------------------------------------------------------------------------------- */

/* The rows the window of a message takes besides its text: frames, the gap and the button */
#define HELP_WINDOW_ROWS 7

static void
chat_help (void)
{
    static const keymap_help_t items[] = {
        { CK_Enter, N_ ("Send the message") },
        { CK_ChatNewLine, N_ ("Add a line") },
        { CK_Edit, N_ ("Edit the selected or the last message") },
        { CK_Up, N_ ("Edit the last message if the input is empty") },
        { CK_ChatThread, N_ ("Open the thread of the message; in the list of files, view the file") },
        { CK_ChatReply, N_ ("Reply to the selected message") },
        { CK_ChatPaste, N_ ("Paste a picture, files or text") },
        { CK_ChatAttach, N_ ("Attach a file") },
        { CK_ChatFiles, N_ ("Show the files of the channel") },
        { CK_ChatPin, N_ ("Pin the channel to the top, or unpin it") },
        { CK_ChatEmoji, N_ ("Insert an emoji") },
        { CK_ChatPreview, N_ ("Preview Markdown") },
        { CK_Search, N_ ("Search this channel") },
        { CK_ChatSearchAll, N_ ("Search all channels") },
        { CK_Menu, N_ ("Open the menu with all commands") },
        { CK_Tab, N_ ("Switch panes") },
        { CK_Cancel, N_ ("Close the current view") },
        { CK_Quit, N_ ("Quit") },
        { 0, NULL },
    };
    g_autofree char *keys = keymap_help (chat_map, items);
    // Where to read of the scheduled messages, which have no key of their own: where there is room,
    // as the window of a message has its frame, a gap and its button over the text.
    int rows = 3;  // the last line of the keys and these two

    for (const char *p = keys; *p != '\0'; p++)
        rows += *p == '\n';
    g_autofree char *text = rows + HELP_WINDOW_ROWS <= LINES
        ? g_strdup_printf ("%s\n---\n%s", keys, _ ("Read more about Scheduled messages in \"scheduled-messages.md\""))
        : g_strdup (keys);

    message (0, _("Help"), "%s", text);
}

/* --------------------------------------------------------------------------------------------- */

void
chat_save_config (void)
{
    if (!mc_config_save_file (mc_global.main_config, NULL))
        message (D_ERROR, MSG_ERROR, "%s", _ ("Could not save the settings."));
}

/* --------------------------------------------------------------------------------------------- */

/* The channel not read from the message selected on; it stays so until another one is shown. */
static void
chat_mark_unread (void)
{
    const post_t *post = chat_active_feed () == chat.feed ? chat_selected_post () : NULL;
    mm_session_t *session = chat.channel != NULL ? chat_session_of_channel (chat.channel) : NULL;

    if (post == NULL)
    {
        message (0, _ ("Mark as unread"), "%s", _ ("Select a message of the channel first."));
        return;
    }
    if (session == NULL || !mm_session_mark_unread (session, chat.channel, post))
    {
        message (D_ERROR, _ ("Mark as unread"), "%s", _ ("It cannot be marked now."));
        return;
    }
    feed_set_new_since (chat.feed, chat.channel->viewed_ms);
    feed_changed (chat.feed);
}

/* --------------------------------------------------------------------------------------------- */

/* The message selected, pinned to its channel or not any more */
void
chat_pin_post (void)
{
    const post_t *post = chat_selected_post ();
    mm_session_t *session = chat.channel != NULL ? chat_session_of_channel (chat.channel) : NULL;

    if (post == NULL)
    {
        message (0, _ ("Pin message"), "%s", _ ("Select a message first."));
        return;
    }
    if (session != NULL)
    {
        if (!mm_session_pin (session, chat.channel, post, !post->pinned))
            message (D_ERROR, _ ("Pin message"), "%s", _ ("It cannot be pinned now."));
        return;
    }
    if (chat.session == NULL)
    {
        ((post_t *) post)->pinned = !post->pinned;
        feed_changed (chat.feed);
        feed_changed (chat.thread_feed);
    }
}

/* --------------------------------------------------------------------------------------------- */

/* A message saved by the user, or not any more */
void
chat_save_post (const post_t *post)
{
    mm_session_t *session = chat.channel != NULL ? chat_session_of_channel (chat.channel) : NULL;

    if (post == NULL)
    {
        message (0, _ ("Save message"), "%s", _ ("Select a message first."));
        return;
    }
    if (session != NULL)
    {
        if (!mm_session_save (session, post, !post->saved))
            message (D_ERROR, _ ("Save message"), "%s", _ ("It cannot be saved now."));
        return;
    }
    if (chat.session == NULL)
    {
        ((post_t *) post)->saved = !post->saved;
        feed_changed (chat.feed);
        feed_changed (chat.thread_feed);
    }
}

/* --------------------------------------------------------------------------------------------- */

static cb_ret_t
chat_execute (long command)
{
    WFeed *feed = chat_active_feed ();
    const gboolean composing = widget_get_state (WIDGET (chat.area), WST_FOCUSED);

    // The channel of the thread open is not the one on the screen.
    if (chat.showing_threads
        && (command == CK_ChatLeave || command == CK_ChatPin || command == CK_ChatNewMessages
            || command == CK_ChatMarkUnread))
    {
        message (0, _ ("Threads"), "%s", _ ("Open a channel first."));
        return MSG_HANDLED;
    }

    switch (command)
    {
    case CK_Help:
        chat_help ();
        return MSG_HANDLED;

    case CK_Edit:
        if (!chat.showing_md && chat_begin_edit (chat_selected_post (), FALSE))
            widget_select (WIDGET (chat.area));
        return MSG_HANDLED;

    case CK_Quit:
        if (!chat_scheduled_quit_ok ())
            return MSG_HANDLED;
        chat.dlg->ret_value = B_CANCEL;
        dlg_close (chat.dlg);
        return MSG_HANDLED;

    case CK_Menu:
        if (WIDGET (chat.dlg)->rect.lines >= 2)
            menubar_activate (chat.menu, TRUE, -1);
        return MSG_HANDLED;

    case CK_About:
        about_box ();
        return MSG_HANDLED;

    case CK_Copy:
        chat_copy ();
        return MSG_HANDLED;

    case CK_ChatCopyLink:
    case CK_ChatCopyThreadLink:
        chat_copy_link (command == CK_ChatCopyThreadLink);
        return MSG_HANDLED;

    case CK_ChatCopyChannelLink:
        chat_copy_channel_link ();
        return MSG_HANDLED;

    case CK_ChatEditHeader:
        chat_edit_header ();
        return MSG_HANDLED;

    case CK_ChatMentions:
        chat_mentions ();
        return MSG_HANDLED;

    case CK_ChatShowHeader:
        chat_toggle_header ();
        return MSG_HANDLED;

    case CK_ChatChannelInfo:
        if (widget_get_state (WIDGET (chat.info_button), WST_VISIBLE))
            chat_channel_info ();
        return MSG_HANDLED;

    case CK_ChatAttach:
        chat_attach_file ();
        return MSG_HANDLED;

    case CK_ChatPaste:
        chat_paste ();
        return MSG_HANDLED;

    case CK_ChatOpenFile:
        chat_open_selected_file ();
        return MSG_HANDLED;

    case CK_Delete:
        chat_delete ();
        return MSG_HANDLED;

    case CK_Search:
        chat_search ();
        return MSG_HANDLED;

    case CK_ChatSearchAll:
        chat_search_all (NULL);
        return MSG_HANDLED;

    case CK_Find:
        chat_find_channel ();
        return MSG_HANDLED;

    case CK_ChatNextUnread:
        chat_next_unread ();
        return MSG_HANDLED;

    case CK_ChatSkin:
        skin_picker_run (chat_apply_skin);
        return MSG_HANDLED;

    case CK_LearnKeys:
        key_learn_run ();
        return MSG_HANDLED;

    case CK_ChatJoin:
        chat_join (FALSE);
        return MSG_HANDLED;

    case CK_ChatDirect:
        chat_join (TRUE);
        return MSG_HANDLED;

    case CK_ChatNewChannel:
        chat_new_channel ();
        return MSG_HANDLED;

    case CK_ChatLeave:
        chat_leave ();
        return MSG_HANDLED;

    case CK_ChatPin:
        chat_pin ();
        return MSG_HANDLED;

    case CK_ChatNotifications:
    case CK_ChatNotifyRules:
        chat_notify_rules ();
        return MSG_HANDLED;

    case CK_ChatSignIn:
        chat_sign_in ();
        return MSG_HANDLED;

    case CK_ChatRemoveServer:
        chat_remove_server ();
        return MSG_HANDLED;

    case CK_ChatLog:
        chat_toggle_log ();
        return MSG_HANDLED;

    case CK_ChatEmoji:
        chat_pick_emoji ();
        return MSG_HANDLED;

    case CK_ChatMyStatus:
        chat_my_status ();
        return MSG_HANDLED;

    case CK_ChatThreads:
        chat_go_to_threads ();
        return MSG_HANDLED;

    case CK_ChatFollow:
        chat_follow_thread ();
        return MSG_HANDLED;

    case CK_ChatReact:
        if (chat.showing_md || !widget_get_state (WIDGET (feed), WST_VISIBLE))
            return MSG_NOT_HANDLED;
        chat_react (feed, "");
        return MSG_HANDLED;

    case CK_ChatPreview:
        chat_toggle_md ();
        return MSG_HANDLED;

    case CK_Enter:
        return chat_enter ();

    case CK_Cancel:
        chat_cancel ();
        return MSG_HANDLED;

    case CK_Tab:
        if (chat.thread_id == NULL)
            return MSG_NOT_HANDLED;
        // Beside the list of the threads there is no channel to write in.
        if (chat.showing_threads)
        {
            widget_select (widget_get_state (WIDGET (chat.threads), WST_FOCUSED)
                           || !widget_get_state (WIDGET (chat.threads), WST_VISIBLE)
                           ? WIDGET (chat.area) : WIDGET (chat.threads));
            widget_draw (WIDGET (chat.dlg));
            return MSG_HANDLED;
        }
        chat_save_draft ();
        chat_focus_composer (!chat.thread_active);
        return MSG_HANDLED;

    case CK_ChatFiles:
        chat_show_tab (chat.tab == CHAT_TAB_FILES ? CHAT_TAB_MESSAGES : CHAT_TAB_FILES);
        return MSG_HANDLED;

    case CK_ChatBack:
    case CK_ChatForward:
        chat_history_step (command == CK_ChatBack ? -1 : 1);
        return MSG_HANDLED;

    case CK_ChatNewMessages:
        if (!feed_show_new (chat.feed))
            message (0, _ ("New messages"), "%s", _ ("There are no new messages here."));
        return MSG_HANDLED;

    case CK_ChatMarkUnread:
        chat_mark_unread ();
        return MSG_HANDLED;

    case CK_ChatPinPost:
        chat_pin_post ();
        return MSG_HANDLED;

    case CK_ChatSavePost:
        chat_save_post (chat_selected_post ());
        return MSG_HANDLED;

    case CK_ChatPinned:
        chat_pinned_posts ();
        return MSG_HANDLED;

    case CK_ChatSaved:
        chat_saved_posts ();
        return MSG_HANDLED;

    case CK_ChatMembers:
        chat_show_tab (chat.tab == CHAT_TAB_MEMBERS ? CHAT_TAB_MESSAGES : CHAT_TAB_MEMBERS);
        return MSG_HANDLED;

    case CK_ChatReply:
        if (widget_get_state (WIDGET (chat.files), WST_VISIBLE) && !chat.thread_active)
        {
            chat_go_to_file_post ();
            return MSG_HANDLED;
        }
        if (!widget_get_state (WIDGET (feed), WST_VISIBLE))
            return MSG_NOT_HANDLED;
        chat_reply (feed);
        return MSG_HANDLED;

    case CK_ChatSchedule:
        chat_send_later ();
        return MSG_HANDLED;

    case CK_ChatScheduled:
        chat_scheduled_window (NULL);
        return MSG_HANDLED;

    case CK_ChatViewFile:
    {
        const files_row_t *row = widget_get_state (WIDGET (chat.files), WST_VISIBLE)
            ? files_table_current (chat.files) : NULL;

        if (row != NULL)
            chat_open_file (row->file_id, FALSE);
        else
            message (0, _ ("View file"), "%s", _ ("Select a file in the list of files first."));
        return MSG_HANDLED;
    }

    case CK_ChatThread:
        // In the list of files the key views the file, as F3 does in a commander; Open thread of the
        // menu goes to its message, as F5 does.
        if (widget_get_state (WIDGET (chat.files), WST_VISIBLE) && !chat.thread_active)
        {
            if (chat.from_menu)
                chat_go_to_file_post ();
            else
                (void) chat_execute (CK_ChatViewFile);
            return MSG_HANDLED;
        }
        if (!widget_get_state (WIDGET (chat.feed), WST_VISIBLE))
            return MSG_NOT_HANDLED;
        if (feed_selected_post (chat.feed) == NULL)
            feed_select_last_visible (chat.feed);
        chat_open_thread (feed_selected_post (chat.feed));
        return MSG_HANDLED;

    case CK_ChatNewLine:
        return composing ? send_message (chat.area, NULL, MSG_KEY, '\n', NULL) : MSG_NOT_HANDLED;

    case CK_Up:
    case CK_Down:
    case CK_PageUp:
    case CK_PageDown:
        // With no thread open there is nowhere to write, and with nothing written the keys are not
        // needed in the input: they go through the list of threads.
        if (composing && chat.showing_threads && (!chat.thread_active || chat_input_empty ())
            && widget_get_state (WIDGET (chat.threads), WST_VISIBLE))
            return send_message (chat.threads, NULL, MSG_ACTION, command, NULL);
        if (command == CK_Up)
            return composing && chat_begin_edit (NULL, TRUE) ? MSG_HANDLED : MSG_NOT_HANDLED;
        if (command == CK_Down)
            return MSG_NOT_HANDLED;
        if (composing && widget_get_state (WIDGET (chat.files), WST_VISIBLE) && !chat.thread_active)
            return send_message (chat.files, NULL, MSG_ACTION, command, NULL);
        if (composing && widget_get_state (WIDGET (chat.members), WST_VISIBLE) && !chat.thread_active)
            return send_message (chat.members, NULL, MSG_ACTION, command, NULL);
        return composing && widget_get_state (WIDGET (feed), WST_VISIBLE)
            ? send_message (feed, NULL, MSG_ACTION, command, NULL) : MSG_NOT_HANDLED;

    case CK_Left:
    case CK_Right:
        return widget_get_state (WIDGET (chat.list), WST_FOCUSED)
            ? chat_tree_turn (command == CK_Right) : MSG_NOT_HANDLED;

    default:
        return MSG_NOT_HANDLED;
    }
}

/* --------------------------------------------------------------------------------------------- */

static cb_ret_t
chat_callback (Widget *w, Widget *sender, widget_msg_t msg, int parm, void *data)
{
    switch (msg)
    {
    case MSG_DRAW:
        tty_setcolor (EDITOR_NORMAL_COLOR);
        tty_fill_region (w->rect.y, w->rect.x, w->rect.lines, w->rect.cols, ' ');
        chat_lines ();
        (void) dlg_default_callback (w, sender, msg, parm, data);
        chat_no_rows ();
        chat_status ();
        return MSG_HANDLED;

    case MSG_CHANGED_FOCUS:
        widget_draw (w);
        return MSG_HANDLED;

    case MSG_IDLE:
    {
        g_autofree char *path = g_steal_pointer (&chat.show_path);

        widget_idle (w, FALSE);
        if (chat.notice != NULL)
        {
            const char *notice = chat.notice;

            chat.notice = NULL;
            message (D_ERROR, chat.notice_title, "%s", notice);
        }
        if (path != NULL)
            chat_view_file (path);
        return MSG_HANDLED;
    }

    case MSG_RESIZE:
        chat_pasted_hide ();
        (void) dlg_default_callback (w, sender, msg, parm, data);
        menubar_arrange (chat.menu);
        chat_layout ();
        return MSG_HANDLED;

    case MSG_NOTIFY:
        if (sender == NULL && parm == MCKEY_FOCUS)
        {
            chat_focus_changed ();
            return MSG_HANDLED;
        }
        if (sender == WIDGET (chat.area))
        {
            const int previous = WIDGET (chat.area)->rect.lines;

            chat_layout ();
            if (previous != WIDGET (chat.area)->rect.lines)
                widget_draw (w);
            return MSG_HANDLED;
        }
        if (sender == WIDGET (chat.list))
        {
            const mctree_node_t *node = chat_tree_current ();
            channel_t *c = node != NULL ? node->data : NULL;

            // Opening a channel marks it read: do not open those a search passes.
            if (chat.list->search != NULL)
                return MSG_HANDLED;
            const chat_server_t *server = NULL;

            if (chat_tree_is_threads (node, &server))
                chat_show_threads (server);
            else if (c != NULL && (c != chat.channel || chat.showing_threads))
            {
                chat_select_channel (c);
                widget_draw (w);
            }
            if (parm == CK_Enter)
                (void) chat_channel_action (chat.list);
            return MSG_HANDLED;
        }
        if (sender == WIDGET (chat.threads))
        {
            if (parm == CK_Enter)
                chat_open_current_thread ();
            return MSG_HANDLED;
        }
        if (sender == WIDGET (chat.thread_tabs))
        {
            chat_threads_update ();
            widget_draw (w);
            return MSG_HANDLED;
        }
        if (sender == WIDGET (chat.tabs))
        {
            chat_show_tab ((chat_tab_t) parm);
            return MSG_HANDLED;
        }
        if (sender == WIDGET (chat.members))
        {
            if (parm == CK_Enter)
                chat_open_member ();
            return MSG_HANDLED;
        }
        if (sender == WIDGET (chat.files))
        {
            const files_row_t *row = files_table_current (chat.files);

            if (parm == CK_Enter && row != NULL)
                chat_open_file (row->file_id, TRUE);
            else if (chat.session != NULL && chat.tab == CHAT_TAB_FILES
                     && table_get_current (chat.files) + 3 >= files_table_count ())
                mm_session_older (chat.session, chat.channel);
            return MSG_HANDLED;
        }
        if ((sender == WIDGET (chat.feed) || sender == WIDGET (chat.thread_feed))
            && parm == FEED_NOTIFY_FILE)
        {
            chat_open_file (data, TRUE);
            return MSG_HANDLED;
        }
        if (parm == FEED_NOTIFY_SCROLL
            && (sender == WIDGET (chat.feed) || sender == WIDGET (chat.thread_feed)
                || sender == WIDGET (chat.preview) || sender == WIDGET (chat.header)))
        {
            if (sender == WIDGET (chat.thread_feed))
                chat_thread_seen (FALSE);
            return MSG_HANDLED;
        }
        if ((sender == WIDGET (chat.feed) || sender == WIDGET (chat.thread_feed))
            && parm == FEED_NOTIFY_REACT)
        {
            chat_react ((WFeed *) sender, data);
            return MSG_HANDLED;
        }
        // What the mouse selects is copied at once, as a terminal does.
        if ((sender == WIDGET (chat.feed) || sender == WIDGET (chat.thread_feed) || sender == WIDGET (chat.header))
            && parm == FEED_NOTIFY_COPY)
        {
            chat_copy_text (data);
            return MSG_HANDLED;
        }
        if ((sender == WIDGET (chat.feed) || sender == WIDGET (chat.thread_feed)
             || sender == WIDGET (chat.preview) || sender == WIDGET (chat.header))
            && parm == FEED_NOTIFY_LINK)
        {
            chat_open_link (data);
            return MSG_HANDLED;
        }
        if (sender == WIDGET (chat.feed))
        {
            if (data != NULL)
                chat_open_thread (data);
            else if (chat.session != NULL && !chat_showing_trace ())
                mm_session_older (chat.session, chat.channel);
            return MSG_HANDLED;
        }
        return MSG_NOT_HANDLED;

    case MSG_ACTION:
        if (sender == WIDGET (chat.keybar) || sender == WIDGET (chat.menu))
        {
            cb_ret_t result;

            chat_resume ();
            chat.from_menu = sender == WIDGET (chat.menu);
            result = chat_execute (parm);
            chat.from_menu = FALSE;
            return result;
        }
        return dlg_default_callback (w, sender, msg, parm, data);

    case MSG_PASTE:
        // A paste moves the cursor past the word the list was made for.
        chat_hints_hide ();
        if (chat.showing_md || widget_get_state (WIDGET (chat.menu), WST_FOCUSED))
            return MSG_HANDLED;
        {
            const cb_ret_t pasted = send_message (chat.area, NULL, MSG_PASTE, parm, data);

            chat_typed ();
            return pasted;
        }

    case MSG_POST_KEY:
        // What is typed may be completed: @people, ~channels and :emoji:.
        chat_hints_update ();
        chat_typed ();
        return MSG_HANDLED;

    case MSG_KEY:
        chat_resume ();
        // The picture just attached goes at the next key, which does what it does.
        chat_pasted_hide ();
        // The list of what the composer may be completed with takes its keys first.
        if (widget_get_state (WIDGET (chat.area), WST_FOCUSED) && chat_hints_key (parm))
            return MSG_HANDLED;
        // The menu and the search in the list take every key.
        if (chat.list->search != NULL && parm == ESC_CHAR)
        {
            chat_find_cancel ();
            return MSG_HANDLED;
        }
        if (widget_get_state (WIDGET (chat.menu), WST_FOCUSED) || chat.list->search != NULL
            || chat.files->qs_active || chat.members->qs_active)
            return MSG_NOT_HANDLED;
        if (feed_search_text (chat_active_feed ()) != NULL && chat_search_key (parm))
            return MSG_HANDLED;
        {
            const long command = keybind_lookup_keymap_command (chat_map, parm);

            if (command == CK_Tab && chat.thread_id == NULL)
            {
                if (parm == '\t')
                    group_select_next_widget (GROUP (w));
                else
                    group_select_prev_widget (GROUP (w));
                return MSG_HANDLED;
            }
            // In the composer the keys copy and cut what is marked. A function key copies a
            // message anyway.
            if ((command == CK_Cut
                 || (command == CK_Copy && (parm < KEY_F (1) || parm > KEY_F (20))))
                && widget_get_state (WIDGET (chat.area), WST_FOCUSED))
                return send_message (chat.area, NULL, MSG_KEY,
                                     command == CK_Cut ? KEY_M_SHIFT | KEY_DC : KEY_M_CTRL | KEY_IC, NULL);
            // The key deletes text in the composer. A function key deletes a message anyway.
            if (command == CK_Delete && !widget_get_state (WIDGET (chat_active_feed ()), WST_FOCUSED)
                && (parm < KEY_F (1) || parm > KEY_F (20)))
                return MSG_NOT_HANDLED;
            // Typing in the tree looks for a channel.
            if (command == CK_IgnoreKey && parm > ' ' && parm < 256
                && widget_get_state (WIDGET (chat.list), WST_FOCUSED))
            {
                chat_find_channel ();
                return MSG_NOT_HANDLED;
            }
            return chat_execute (command);
        }

    default:
        return dlg_default_callback (w, sender, msg, parm, data);
    }
}

/* --------------------------------------------------------------------------------------------- */

void
chat_run (void)
{
    WGroup *g;
    g_autoptr (GPtrArray) hosts = servers_load ();

    chat.servers = g_ptr_array_new_with_free_func (chat_server_free);
    chat.merged = g_ptr_array_new ();
    for (guint i = 0; i < hosts->len; i++)
        (void) chat_server_add (g_ptr_array_index (hosts, i));
    chat_load_glyphs ();
    chat.channels = g_ptr_array_new_with_free_func (channel_free);
    chat.found = g_ptr_array_new_with_free_func (g_free);
    chat.attached = g_hash_table_new_full (g_str_hash, g_str_equal, g_free,
                                           (GDestroyNotify) g_ptr_array_unref);
    attachment_clean_cache ();
    chat.edits = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, chat_edit_free);
    chat.thread_drafts = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
    if (chat.servers->len == 0)
    {
        chat_demo ();
        chat_demo_threads ();
        chat.channel = g_ptr_array_index (chat.channels, 0);
    }

    chat.composer_lines = AREA_LINES;
    chat.dlg = dlg_create (FALSE, 0, 0, 1, 1, WPOS_FULLSCREEN, FALSE, dialog_colors, chat_callback,
                           chat_mouse, NULL, NULL);
    g = GROUP (chat.dlg);
    chat.list = listbox_new (1, 0, 1, LIST_COLS, FALSE, chat_channel_action);
    WIDGET (chat.list)->get_colors = chat_tree_colors;
    chat.list_mouse = WIDGET (chat.list)->mouse_callback;
    WIDGET (chat.list)->mouse_callback = chat_tree_mouse;
    chat.feed = feed_new (1, LIST_COLS + 1, 1, 1);
    chat.thread_feed = feed_new (1, LIST_COLS + 1, 1, 1);
    chat_feed_mentions ();
    chat.area = textarea_new (2, LIST_COLS + 1, AREA_LINES, 1, "");
    textarea_enable_scrollbar (chat.area);
    chat.preview = feed_new (2, LIST_COLS + 1, AREA_LINES, 1);
    chat.files = files_table_new ();
    WIDGET (chat.files)->get_colors = chat_tree_colors;
    chat.files_mouse = WIDGET (chat.files)->mouse_callback;
    WIDGET (chat.files)->mouse_callback = chat_files_click;
    widget_set_visibility (WIDGET (chat.files), FALSE);
    chat.members = members_table_new ();
    WIDGET (chat.members)->get_colors = chat_tree_colors;
    widget_set_visibility (WIDGET (chat.members), FALSE);
    {
        const char *labels[] = { _ ("Messages"), _ ("Files"), _ ("Members"), NULL };

        chat.tabs = tabset_new_plain (0, 0, 1, labels);
    }
    chat.threads = threads_list_new ();
    widget_set_visibility (WIDGET (chat.threads), FALSE);
    {
        const char *labels[] = { _ ("Unread"), _ ("All"), NULL };

        chat.thread_tabs = tabset_new_plain (0, 0, 1, labels);
        tabset_set_current (chat.thread_tabs, CHAT_THREADS_ALL);
    }
    tabset_set_transparent (chat.thread_tabs, TRUE);
    widget_set_options (WIDGET (chat.thread_tabs), WOP_SELECTABLE | WOP_WANT_HOTKEY, FALSE);
    WIDGET (chat.thread_tabs)->get_colors = chat_tab_colors;
    tabset_set_transparent (chat.tabs, TRUE);
    // The panes keep the focus, and the letters are typed.
    widget_set_options (WIDGET (chat.tabs), WOP_SELECTABLE | WOP_WANT_HOTKEY, FALSE);
    WIDGET (chat.tabs)->get_colors = chat_tab_colors;
    chat.emoji_button = chat_button_new ("Emoji");
    chat.md_button = chat_button_new ("MD");
    chat.info_button = chat_button_new (chat.glyph_info);
    chat.thread_info_button = chat_button_new (chat.glyph_info);
    chat.header = feed_new (1, LIST_COLS + 1, 1, 1);
    // Tab keeps to the panes: the header is read, not gone to
    widget_set_options (WIDGET (chat.header), WOP_SELECTABLE, FALSE);
    widget_set_visibility (WIDGET (chat.header), FALSE);
    chat.header_hidden = !mc_config_get_bool (mc_global.main_config, CONFIG_APP_SECTION, "channel_header", TRUE);
    chat.keybar = chat_keybar_new (chat.dlg);
    widget_set_visibility (WIDGET (chat.preview), FALSE);
    chat_load_colors ();
    threads_list_apply_skin (chat.threads, chat.unread_color);
    members_table_set_look (chat.members, chat_status_glyph, chat.status_colors);
    textarea_set_placeholder (chat.area, _ ("Message"));
    chat.menu = chat_menu_add (chat.dlg);
    widget_want_tab (WIDGET (chat.dlg), TRUE);
    chat_tree_build ();
    group_add_widget (g, chat.list);
    group_add_widget (g, chat.feed);
    // Under the hints and the windows over the feed, as the feed is
    group_add_widget (g, chat.header);
    group_add_widget (g, feed_scrollbar (chat.header));
    group_add_widget (g, chat.files);
    group_add_widget (g, chat.members);
    group_add_widget (g, chat.threads);
    group_add_widget (g, chat.thread_feed);
    group_add_widget (g, chat.area);
    group_add_widget (g, chat.preview);
    group_add_widget (g, chat.tabs);
    group_add_widget (g, chat.thread_tabs);
    chat_hints_new (g);
    group_add_widget (g, chat.emoji_button);
    group_add_widget (g, chat.md_button);
    group_add_widget (g, chat.info_button);
    group_add_widget (g, chat.thread_info_button);
    group_add_widget (g, chat.list->bar);
    group_add_widget (g, feed_scrollbar (chat.feed));
    group_add_widget (g, feed_scrollbar (chat.thread_feed));
    group_add_widget (g, feed_scrollbar (chat.preview));
    group_add_widget (g, threads_list_scrollbar (chat.threads));
    group_add_widget (g, chat.keybar);
    chat_layout ();
    feed_set_posts (chat.feed, chat.channel != NULL ? chat.channel->posts : NULL);
    chat.channel_timer = -1;
    if (chat.servers->len != 0)
    {
#ifdef HAVE_SYS_TIMERFD_H
        chat.channel_timer = timerfd_create (CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
#endif
        if (chat.channel_timer >= 0)
            add_select_channel (chat.channel_timer, chat_load_channel, NULL);
        (void) notifier_start (chat_notice_clicked);
        for (guint i = 0; i < chat.servers->len; i++)
        {
            chat_server_t *server = g_ptr_array_index (chat.servers, i);

            chat_server_connect (server);
            if (chat.session == NULL)
                chat.session = server->session;
        }
        chat_show_feed ();
    }
    widget_select (WIDGET (chat.area));
    chat_presence_start ();
    chat_title_begin ();
    chat_show_unread ();
    // The terminal tells when its window loses the focus: what comes then is not read.
    tty_report_focus ();
    // The messages kept here that this program sends later
    // The question of those that are late comes before the timer, which would send them.
    if (chat.servers->len != 0)
        chat_scheduled_late ();
    chat_scheduled_refresh ();

    (void) dlg_run (chat.dlg);
    chat_scheduled_stop ();
    chat_pasted_stop ();
    chat_presence_stop ();
    chat_title_end ();
    if (chat.channel_timer >= 0)
    {
        delete_select_channel (chat.channel_timer);
        close (chat.channel_timer);
    }
    notifier_done ();
    chat.session = NULL;
    g_ptr_array_unref (chat.servers);
    group_remove_widget (chat.list->bar);  // the list destroys it
    widget_destroy (WIDGET (chat.dlg));
    mctree_model_free (chat.tree);
    g_ptr_array_free (chat.channels, TRUE);
    g_clear_pointer (&chat.demo_threads, g_ptr_array_unref);
    g_clear_pointer (&chat.demo_commands, g_ptr_array_unref);
    g_free (chat.notice_text);
    g_free (chat.thread_id);
    g_free (chat.demo_kept_unread);
    g_free (chat.click_post);
    g_free (chat.edit_id);
    g_free (chat.edit_draft);
    g_free (chat.saving_id);
    files_table_done ();
#ifdef HAVE_LUA_MARKDOWN
    md_message_done ();
#endif
    members_table_done ();
    chat_hints_done ();
    g_free (chat.goto_id);
    g_free (chat.show_path);
    g_free (chat.open_path);
    g_free (chat.link_url);
    g_free (chat.link_post);
    g_clear_pointer (&chat.back, g_ptr_array_unref);
    g_clear_pointer (&chat.forward, g_ptr_array_unref);
    g_ptr_array_unref (chat.found);
    g_ptr_array_unref (chat.merged);
    g_hash_table_unref (chat.edits);
    g_hash_table_unref (chat.attached);
    g_hash_table_unref (chat.thread_drafts);
    chat_free_glyphs ();
}
