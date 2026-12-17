/* turbomost: who is here and who is typing, in the window of the chat. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <stdint.h>
#ifdef HAVE_SYS_TIMERFD_H
#include <sys/timerfd.h>
#endif
#include <unistd.h>

#include "src/chat/private.h"

static int presence_timer = -1;
#ifdef HAVE_SYS_TIMERFD_H
static gint64 presence_at = 0;  // when it goes off, 0 for never
#endif

/* --------------------------------------------------------------------------------------------- */

/* The demo has them for TURBOMOST_DEMO=presence. */
static gboolean
chat_demo_presence (void)
{
    return chat.servers->len == 0 && g_strcmp0 (g_getenv ("TURBOMOST_DEMO"), "presence") == 0;
}

/* --------------------------------------------------------------------------------------------- */

static person_status_t
chat_person_status (const char *id)
{
    if (chat.session != NULL)
        return mm_session_person_status (chat.session, id);
    return !chat_demo_presence () ? PERSON_UNKNOWN : strcmp (id, "boris") == 0 ? PERSON_ONLINE : PERSON_AWAY;
}

/* --------------------------------------------------------------------------------------------- */

person_status_t
chat_channel_status (const channel_t *channel)
{
    mm_session_t *session;

    if (chat.servers->len == 0)
        return chat_demo_presence () && channel->name[0] == '@' ? PERSON_AWAY : PERSON_UNKNOWN;
    if (channel->type != 'D' || channel->peer_id == NULL)
        return PERSON_UNKNOWN;
    session = chat_session_of_channel (channel);
    return session != NULL ? mm_session_person_status (session, channel->peer_id) : PERSON_UNKNOWN;
}

/* --------------------------------------------------------------------------------------------- */

const char *
chat_status_glyph (person_status_t status)
{
    static const char *const glyphs[] = {
        [PERSON_UNKNOWN] = NULL, [PERSON_ONLINE] = "\u25cf", [PERSON_AWAY] = "\u25cf",
        [PERSON_DND] = "\u2296", [PERSON_OFFLINE] = "\u25cb",
    };

    return glyphs[status];
}

/* --------------------------------------------------------------------------------------------- */

const char *
chat_status_name (person_status_t status)
{
    static const char *const names[] = {
        [PERSON_UNKNOWN] = "", [PERSON_ONLINE] = N_ ("online"), [PERSON_AWAY] = N_ ("away"),
        [PERSON_DND] = N_ ("do not disturb"), [PERSON_OFFLINE] = N_ ("offline"),
    };

    return *names[status] != '\0' ? _ (names[status]) : "";
}

/* --------------------------------------------------------------------------------------------- */

void
chat_status_load_colors (void)
{
    static const struct
    {
        const char *skin;
        const char *color;
    } looks[] = {
        [PERSON_UNKNOWN] = { "chatoffline", "gray" }, [PERSON_ONLINE] = { "chatonline", "brightgreen" },
        [PERSON_AWAY] = { "chataway", "yellow" },     [PERSON_DND] = { "chatdnd", "brightred" },
        [PERSON_OFFLINE] = { "chatoffline", "gray" },
    };

    for (guint i = 0; i < G_N_ELEMENTS (looks); i++)
    {
        tty_color_pair_t pair = { (char *) looks[i].color,
                                  (char *) tty_color_pair_background (EDITOR_NORMAL_COLOR), NULL, 0 };

        chat.status_colors[i] = skin_color (looks[i].skin, tty_try_alloc_color_pair (&pair, FALSE));
    }
}

/* --------------------------------------------------------------------------------------------- */

/* The members of the channel shown get what is known of them, those who are here first. */
void
chat_members_statuses (void)
{
    const GPtrArray *members = chat.channel != NULL ? chat.channel->members : NULL;

    for (guint i = 0; members != NULL && i < members->len; i++)
    {
        member_t *member = g_ptr_array_index ((GPtrArray *) members, i);

        member->status = chat_person_status (member->id);
    }
    members_table_sort (chat.members);
}

/* --------------------------------------------------------------------------------------------- */

/* Ask each server for the statuses when it is time to, and for those of the members on the screen */
void
chat_load_statuses (void)
{
    for (guint i = 0; i < chat.servers->len; i++)
    {
        const chat_server_t *server = g_ptr_array_index (chat.servers, i);

        if (server->session != NULL && server->online && mm_session_load_statuses (server->session, FALSE)
            && server->session == chat.session && chat.tab == CHAT_TAB_MEMBERS && chat.channel != NULL)
            mm_session_load_member_statuses (chat.session, chat.channel);
    }
}

/* --------------------------------------------------------------------------------------------- */

void
chat_statuses_changed (void)
{
    chat_members_statuses ();
    chat_tree_refresh (chat_tree_current ());
    // The title may leave more or less place for the tabs.
    chat_layout ();
    widget_draw (WIDGET (chat.dlg));
}

/* --------------------------------------------------------------------------------------------- */

/* "Anna is typing...", NULL for no one */
char *
chat_typing_text (const char *root_id)
{
    g_autoptr (GPtrArray) names = NULL;

    if (chat.session != NULL)
        names = mm_session_typing (chat.session, chat.channel, root_id);
    else if (chat_demo_presence () && root_id == NULL && chat.channel != NULL && chat.channel->name[0] == '@')
    {
        names = g_ptr_array_new ();
        g_ptr_array_add (names, (gpointer) "anna");
    }
    if (names == NULL || names->len == 0)
        return NULL;
    if (names->len == 1)
        return g_strdup_printf (_ ("%s is typing..."), (const char *) g_ptr_array_index (names, 0));
    if (names->len == 2)
        return g_strdup_printf (_ ("%s and %s are typing..."), (const char *) g_ptr_array_index (names, 0),
                                (const char *) g_ptr_array_index (names, 1));
    return g_strdup_printf (_ ("%s, %s and others are typing..."), (const char *) g_ptr_array_index (names, 0),
                            (const char *) g_ptr_array_index (names, 1));
}

/* --------------------------------------------------------------------------------------------- */

#ifdef HAVE_SYS_TIMERFD_H
static gboolean
chat_anyone_typing (void)
{
    for (guint i = 0; i < chat.servers->len; i++)
    {
        const chat_server_t *server = g_ptr_array_index (chat.servers, i);

        if (server->session != NULL && mm_session_anyone_typing (server->session))
            return TRUE;
    }
    return FALSE;
}
#endif

/* --------------------------------------------------------------------------------------------- */

/* Each second while someone is typing, for the words to go in time, and else once in a minute */
static void
chat_presence_wait (void)
{
#ifdef HAVE_SYS_TIMERFD_H
    const time_t seconds = chat_anyone_typing () ? 1 : 60;
    const struct itimerspec delay = { .it_value = { .tv_sec = seconds } };
    const gint64 at = g_get_monotonic_time () + seconds * G_USEC_PER_SEC;

    // One set for a sooner time stays: events that follow each other would put it off for ever.
    if (presence_timer < 0 || (presence_at != 0 && presence_at <= at))
        return;
    if (timerfd_settime (presence_timer, 0, &delay, NULL) == 0)
        presence_at = at;
#endif
}

/* --------------------------------------------------------------------------------------------- */

static int
chat_presence_tick (int fd, void *data)
{
    uint64_t expirations;

    (void) data;
    if (read (fd, &expirations, sizeof (expirations)) != sizeof (expirations))
        return 0;
#ifdef HAVE_SYS_TIMERFD_H
    presence_at = 0;
#endif
    if (chat_typing_changed ())
        do_refresh ();
    chat_load_statuses ();
    chat_scheduled_tick ();
    return 1;
}

/* --------------------------------------------------------------------------------------------- */

/* FALSE if the same is on the screen */
gboolean
chat_typing_changed (void)
{
    static char *shown = NULL;
    g_autofree char *here = chat_typing_text (NULL);
    g_autofree char *thread = chat.thread_id != NULL ? chat_typing_text (chat.thread_id) : NULL;
    g_autofree char *both = g_strdup_printf ("%s\n%s", here != NULL ? here : "", thread != NULL ? thread : "");

    chat_presence_wait ();
    if (g_strcmp0 (both, shown != NULL ? shown : "\n") == 0)
        return FALSE;
    g_free (shown);
    shown = g_steal_pointer (&both);
    widget_draw (WIDGET (chat.dlg));
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

/* The user types a message: the others see it. */
void
chat_typed (void)
{
    static guint last = 0;
    static guint last_place = 0;
    g_autofree char *text = NULL;
    guint hash, place;

    if (chat.session == NULL || chat.channel == NULL || chat.edit_id != NULL
        || !widget_get_state (WIDGET (chat.area), WST_FOCUSED))
    {
        last_place = 0;
        return;
    }
    text = textarea_get_text (chat.area);
    hash = g_str_hash (text);
    place = g_str_hash (chat_composer_key ());
    // A draft that comes back with its channel is not typed now, nor is a key that changes nothing.
    if (place != last_place || hash == last)
    {
        last_place = place;
        last = hash;
        return;
    }
    last = hash;
    // A command is for the server alone.
    if (*text != '\0' && *text != '/')
        mm_session_send_typing (chat.session, chat.channel, chat.thread_active ? chat.thread_id : NULL);
}

/* --------------------------------------------------------------------------------------------- */

void
chat_my_status (void)
{
    mm_session_t *session = chat.session;
    Listbox *list;
    const person_status_t *chosen;
    static const person_status_t all[] = { PERSON_ONLINE, PERSON_AWAY, PERSON_DND, PERSON_OFFLINE };
    person_status_t own;

    if (session == NULL)
    {
        message (0, _ ("My status"), "%s", _ ("There is no connection in the demo."));
        return;
    }
    own = mm_session_own_status (session);
    list = listbox_window_new (G_N_ELEMENTS (all), 24, _ ("My status"), NULL);
    for (guint i = 0; i < G_N_ELEMENTS (all); i++)
    {
        g_autofree char *line = g_strdup_printf ("%s %s", chat_status_glyph (all[i]), chat_status_name (all[i]));

        LISTBOX_APPEND_TEXT (list, 0, line, (void *) &all[i], FALSE);
    }
    chosen = listbox_run_with_data (list, own != PERSON_UNKNOWN ? &all[own - PERSON_ONLINE] : NULL);
    // The server may have gone while the list was open.
    if (chosen != NULL && (session != chat.session || !mm_session_set_status (session, *chosen)))
        message (D_ERROR, _ ("My status"), "%s", _ ("There is no connection."));
    widget_draw (WIDGET (chat.dlg));
}

/* --------------------------------------------------------------------------------------------- */

void
chat_presence_start (void)
{
#ifdef HAVE_SYS_TIMERFD_H
    presence_timer = timerfd_create (CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
#endif
    // A system with no such timer asks with the events that come.
    if (presence_timer >= 0)
        add_select_channel (presence_timer, chat_presence_tick, NULL);
    chat_presence_wait ();
}

/* --------------------------------------------------------------------------------------------- */

void
chat_presence_stop (void)
{
    if (presence_timer < 0)
        return;
    delete_select_channel (presence_timer);
    close (presence_timer);
    presence_timer = -1;
}
