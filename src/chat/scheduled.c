/* turbomost: messages sent later, by the server or, where it cannot, by this program. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#ifdef HAVE_SYS_TIMERFD_H
#include <sys/timerfd.h>
#endif
#include <sys/wait.h>
#include <stdio.h>
#include <unistd.h>

#include <glib/gstdio.h>

#include "src/chat/private.h"
#include "src/scheduled-queue.h"

#define WHEN_COLS 52

typedef struct
{
    WMaskInput *time;
    WMaskInput *date;
    WLabel *hint;
    gboolean date_set;  // the user chose the day: the time does not move it
    WLabel *now;  // the time now, for the one chosen to be seen against it
} when_t;

/* One row of the list */
typedef struct
{
    const chat_server_t *server;
    char *id;
    gboolean local;
} scheduled_row_t;

/* The list of them in a window */
typedef struct scheduled_window
{
    const chat_server_t *server;  // NULL for all
    WListbox *list;
    GPtrArray *rows;  // scheduled_row_t
    WLabel *status;   // who sends them, and where they are kept
} scheduled_window_t;

static int scheduled_timer = -1;
static GPid scheduled_sender = 0;  // turbomost --send-scheduled run from here, 0 for none
static gboolean scheduled_hold_failed = FALSE;  // the late ones could not be held: none goes by itself
static GPtrArray *scheduled_local = NULL;  // scheduled_t kept here, as read last
static struct scheduled_window *scheduled_open = NULL;  // the list open, NULL for none

static void scheduled_window_fill (struct scheduled_window *window);
static char *scheduled_status (const struct scheduled_window *window);

/* --------------------------------------------------------------------------------------------- */

static void
scheduled_row_free (gpointer data)
{
    scheduled_row_t *row = data;

    g_free (row->id);
    g_free (row);
}

/* --------------------------------------------------------------------------------------------- */

static GDateTime *
when_from_ms (gint64 ms)
{
    g_autoptr (GDateTime) utc = g_date_time_new_from_unix_utc (ms / 1000);

    return g_date_time_to_local (utc);
}

/* --------------------------------------------------------------------------------------------- */

/* As the fields have it; NULL for a day there is not, as 31.02 */
static GDateTime *
when_get (const when_t *when)
{
    const int day = mask_input_get_number (when->date, 0);
    const int month = mask_input_get_number (when->date, 1);
    const int year = mask_input_get_number (when->date, 2);
    g_autoptr (GTimeZone) zone = g_time_zone_new_local ();

    if (year < 1 || month < 1 || month > 12 || day < 1 || day > g_date_get_days_in_month (month, year))
        return NULL;
    return g_date_time_new (zone, year, month, day, mask_input_get_number (when->time, 0),
                            mask_input_get_number (when->time, 1), 0);
}

/* --------------------------------------------------------------------------------------------- */

static void
when_put_time (when_t *when, GDateTime *at)
{
    g_autofree char *time = g_date_time_format (at, "%H:%M");

    mask_input_set_text (when->time, time);
}

/* --------------------------------------------------------------------------------------------- */

static void
when_put_date (when_t *when, GDateTime *at)
{
    g_autofree char *date = g_date_time_format (at, "%d.%m.%Y");

    mask_input_set_text (when->date, date);
}

/* --------------------------------------------------------------------------------------------- */

/* "16 Dec 2026, 23:29" */
static char *
when_shown (GDateTime *at)
{
    g_autofree char *rest = g_date_time_format (at, "%b %Y, %H:%M");

    return g_strdup_printf ("%d %s", g_date_time_get_day_of_month (at), rest);
}

/* --------------------------------------------------------------------------------------------- */

/* The time chosen in words, or what is wrong with it; TRUE if it can be taken */
static gboolean
when_hint (when_t *when)
{
    g_autoptr (GDateTime) at = when_get (when);
    g_autoptr (GDateTime) now = g_date_time_new_now_local ();
    g_autofree char *shown_now = when_shown (now);
    g_autofree char *text = NULL;

    if (at == NULL)
        text = g_strdup (_ ("There is no such day."));
    else if (g_date_time_compare (at, now) <= 0)
        text = g_strdup (_ ("This time has passed."));
    else
        text = when_shown (at);
    label_set_text (when->hint, text);
    label_set_text (when->now, shown_now);
    return at != NULL && g_date_time_compare (at, now) > 0;
}

/* --------------------------------------------------------------------------------------------- */

/* The day of a time the user did not give one for: today if it is still to come, else tomorrow */
static void
when_follow (when_t *when)
{
    g_autoptr (GDateTime) now = g_date_time_new_now_local ();
    g_autoptr (GTimeZone) zone = g_time_zone_new_local ();
    g_autoptr (GDateTime) today =
        g_date_time_new (zone, g_date_time_get_year (now), g_date_time_get_month (now),
                         g_date_time_get_day_of_month (now), mask_input_get_number (when->time, 0),
                         mask_input_get_number (when->time, 1), 0);
    g_autoptr (GDateTime) day = today != NULL && g_date_time_compare (today, now) <= 0
        ? g_date_time_add_days (today, 1) : g_date_time_ref (today);

    if (day != NULL)
        when_put_date (when, day);
}

/* --------------------------------------------------------------------------------------------- */

/* An arrow past the end of a number carries to the next one: 23:59 and a minute is 00:00 of the
   next day. */
static void
when_carry (when_t *when, const WMaskInput *field, int run)
{
    const int step = field->wrapped;
    g_autoptr (GDateTime) at = NULL;
    g_autoptr (GDateTime) moved = NULL;

    if (step == 0)
        return;
    at = when_get (when);
    if (at == NULL)
        return;
    if (field == when->time)
        moved = run == 1 ? g_date_time_add_hours (at, step) : g_date_time_add_days (at, step);
    else
        moved = run == 0 ? g_date_time_add_months (at, step) : run == 1 ? g_date_time_add_years (at, step)
                                                                       : g_date_time_ref (at);
    if (moved == NULL)
        return;
    if (field == when->time)
    {
        when_put_time (when, moved);
        if (run == 0 || g_date_time_get_day_of_month (moved) != g_date_time_get_day_of_month (at))
        {
            when_put_date (when, moved);
            when->date_set = TRUE;
        }
    }
    else
        when_put_date (when, moved);
}

/* --------------------------------------------------------------------------------------------- */

static cb_ret_t
when_callback (Widget *w, Widget *sender, widget_msg_t msg, int parm, void *data)
{
    when_t *when = DIALOG (w)->data.p;

    // Enter closes it from any field: only a time to come is taken; back to the day, which is what
    // is wrong most of the time.
    if (msg == MSG_VALIDATE && when != NULL && DIALOG (w)->ret_value == B_ENTER && !when_hint (when))
    {
        tty_beep ();
        widget_set_state (w, WST_ACTIVE, TRUE);
        widget_select (WIDGET (when->date));
        return MSG_HANDLED;
    }
    if (msg == MSG_NOTIFY && when != NULL && (sender == WIDGET (when->time) || sender == WIDGET (when->date)))
    {
        when_carry (when, MASK_INPUT (sender), parm);
        if (sender == WIDGET (when->date))
            when->date_set = TRUE;
        else if (!when->date_set)
            when_follow (when);
        (void) when_hint (when);
        return MSG_HANDLED;
    }
    return dlg_default_callback (w, sender, msg, parm, data);
}

/* --------------------------------------------------------------------------------------------- */

static when_t *
when_of (const WButton *button)
{
    return DIALOG (WIDGET (button)->owner)->data.p;
}

/* --------------------------------------------------------------------------------------------- */

/* In an hour, at five minutes that are whole */
static GDateTime *
when_soon (void)
{
    g_autoptr (GDateTime) now = g_date_time_new_now_local ();
    g_autoptr (GDateTime) hour = g_date_time_add_minutes (now, 60 + 4 - g_date_time_get_minute (now) % 5);

    return g_date_time_add_seconds (hour, -g_date_time_get_seconds (hour));
}

/* --------------------------------------------------------------------------------------------- */

static void
when_put (when_t *when, GDateTime *at)
{
    when_put_time (when, at);
    when_put_date (when, at);
    when->date_set = TRUE;
    (void) when_hint (when);
}

/* --------------------------------------------------------------------------------------------- */

/* The hour and minute of the morning of the button "Tom": the setting schedule_morning, 09:00 if
   there is none or it is not a time */
static void
when_morning (int *hour, int *minute)
{
    g_autofree char *setting =
        mc_config_get_string (mc_global.main_config, CONFIG_APP_SECTION, "schedule_morning", "09:00");
    int h, m;
    char end;

    *hour = 9;
    *minute = 0;
    if (sscanf (setting, "%d:%d%c", &h, &m, &end) == 2 && h >= 0 && h <= 23 && m >= 0 && m <= 59)
    {
        *hour = h;
        *minute = m;
    }
}

/* --------------------------------------------------------------------------------------------- */

/* So many minutes from now, at a whole minute that has not begun yet */
static int
when_ahead_clicked (WButton *button, int action)
{
    static const int minutes[] = { 15, 60, 24 * 60 };
    g_autoptr (GDateTime) now = g_date_time_new_now_local ();
    g_autoptr (GDateTime) ahead = g_date_time_add_minutes (now, minutes[action - B_USER] + 1);
    g_autoptr (GDateTime) at = g_date_time_add_seconds (ahead, -g_date_time_get_seconds (ahead));

    when_put (when_of (button), at);
    return 0;
}

/* --------------------------------------------------------------------------------------------- */

/* Tomorrow, in the morning of the setting */
static int
when_morning_clicked (WButton *button, int action)
{
    g_autoptr (GDateTime) now = g_date_time_new_now_local ();
    g_autoptr (GTimeZone) zone = g_time_zone_new_local ();
    g_autoptr (GDateTime) day = g_date_time_add_days (now, 1);
    g_autoptr (GDateTime) at = NULL;
    int hour, minute;

    (void) action;
    when_morning (&hour, &minute);
    at = g_date_time_new (zone, g_date_time_get_year (day), g_date_time_get_month (day),
                          g_date_time_get_day_of_month (day), hour, minute, 0);
    when_put (when_of (button), at);
    return 0;
}

/* --------------------------------------------------------------------------------------------- */

/* --------------------------------------------------------------------------------------------- */
/*** public functions ****************************************************************************/
/* --------------------------------------------------------------------------------------------- */

gint64
chat_when_dialog (const char *title, const char *button, gint64 initial_ms)
{
    when_t when = { 0 };
    g_autoptr (GDateTime) first = initial_ms > 0 ? when_from_ms (initial_ms) : when_soon ();
    WDialog *dialog;
    WGroup *g;
    gint64 chosen = 0;
    int x;

    dialog = dlg_create (TRUE, MAX (0, (LINES - 12) / 2), MAX (0, (COLS - WHEN_COLS) / 2), 12, WHEN_COLS,
                         WPOS_KEEP_DEFAULT, FALSE, dialog_colors, when_callback, NULL, NULL, title);
    g = GROUP (dialog);
    group_add_widget (g, label_new (2, 3, _ ("Time:")));
    when.time = mask_input_new (2, 9, "23:59", "00:00", NULL);
    group_add_widget (g, when.time);
    group_add_widget (g, label_new (2, 18, _ ("Date:")));
    when.date = mask_input_new (2, 24, "31.12.9999", "01.01.0001", NULL);
    group_add_widget (g, when.date);
    // The time now and the one chosen, one under the other, to be seen against each other
    group_add_widget (g, label_new (4, 3, _ ("Now:")));
    when.now = label_new (4, 14, "");
    group_add_widget (g, when.now);
    group_add_widget (g, label_new (5, 3, _ ("Will send:")));
    when.hint = label_new (5, 14, "");
    group_add_widget (g, when.hint);
    // From now on; the morning of tomorrow at the time of the setting schedule_morning
    x = 3;
    group_add_widget (g, button_new (7, x, B_USER, NORMAL_BUTTON, _ ("+15&m"), when_ahead_clicked));
    x += 11;
    group_add_widget (g, button_new (7, x, B_USER + 1, NORMAL_BUTTON, _ ("+1&h"), when_ahead_clicked));
    x += 10;
    group_add_widget (g, button_new (7, x, B_USER + 2, NORMAL_BUTTON, _ ("+1&d"), when_ahead_clicked));
    x += 10;
    {
        int hour, minute;
        g_autofree char *morning = NULL;

        when_morning (&hour, &minute);
        morning = g_strdup_printf (_ ("&Tom %02d:%02d"), hour, minute);
        group_add_widget (g, button_new (7, x, B_USER + 3, NORMAL_BUTTON, morning, when_morning_clicked));
    }
    group_add_widget (g, button_new (9, 12, B_ENTER, DEFPUSH_BUTTON, button, NULL));
    group_add_widget (g, button_new (9, 32, B_CANCEL, NORMAL_BUTTON, _ ("&Cancel"), NULL));
    dialog->data.p = &when;
    when_put_time (&when, first);
    when_put_date (&when, first);
    when.date_set = initial_ms > 0;
    (void) when_hint (&when);
    widget_select (WIDGET (when.time));

    if (dlg_run (dialog) == B_ENTER)
    {
        g_autoptr (GDateTime) at = when_get (&when);

        chosen = at != NULL ? g_date_time_to_unix (at) * 1000 : 0;
    }
    dialog->data.p = NULL;
    widget_destroy (WIDGET (dialog));
    return chosen;
}

/* --------------------------------------------------------------------------------------------- */

/* What a channel is known by in the queue: the demo has no IDs, and its names are its own. */
static const char *
scheduled_channel_key (const channel_t *channel)
{
    return channel->id != NULL ? channel->id : channel->name;
}

/* --------------------------------------------------------------------------------------------- */

/* The channel of a server, or of the demo for NULL, by its ID */
static channel_t *
scheduled_channel (const chat_server_t *server, const char *id)
{
    const GPtrArray *channels = server == NULL ? chat.channels
        : server->session != NULL ? mm_session_channels (server->session) : NULL;

    for (guint i = 0; id != NULL && channels != NULL && i < channels->len; i++)
    {
        channel_t *channel = g_ptr_array_index ((GPtrArray *) channels, i);

        if (g_strcmp0 (scheduled_channel_key (channel), id) == 0)
            return channel;
    }
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

/* The timer outside put on for the next one; not while late ones could not be held, which it would
   send. FALSE if nothing outside sends them. */
static gboolean
scheduled_wake (void)
{
    return !scheduled_hold_failed && scheduled_queue_wake ();
}

/* --------------------------------------------------------------------------------------------- */

/* The demo has its channels itself: one there is one more message of them. FALSE for none. */
static gboolean
scheduled_send_demo (const scheduled_t *s)
{
    channel_t *channel = chat.servers->len == 0 ? scheduled_channel (NULL, s->channel_id) : NULL;
    post_t *post;

    if (channel == NULL)
        return FALSE;
    post = post_new (g_get_real_time () / 1000, g_get_user_name (), s->message);
    post->id = g_uuid_string_random ();
    post->user_id = g_strdup (g_get_user_name ());
    post->root_id = g_strdup (s->root_id);
    g_ptr_array_add (channel->posts, post);
    feed_changed (chat.feed);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

/* Whether the one that sends them, run from here, still runs */
static gboolean
scheduled_sender_runs (void)
{
    if (scheduled_sender != 0 && waitpid (scheduled_sender, NULL, WNOHANG) != 0)
        scheduled_sender = 0;
    return scheduled_sender != 0;
}

/* --------------------------------------------------------------------------------------------- */

/* Those of the servers go as a timer of the system sends them, by turbomost --send-scheduled:
   it takes them under the lock, and one goes from the queue only once the server has it. */
static void
scheduled_send_due (void)
{
    g_autofree char *program = scheduled_queue_program ();
    char *argv[] = { program, (char *) "--send-scheduled", NULL };
    GPid pid;

    if (program == NULL || scheduled_hold_failed || scheduled_sender_runs ())
        return;
    if (g_spawn_async (NULL, argv, NULL,
                       G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL,
                       &pid, NULL))
        scheduled_sender = pid;
}

/* --------------------------------------------------------------------------------------------- */

/* Those whose time came go; the queue is read again and the timer set for the next one, also
   when another one sent them meanwhile. */
static void
scheduled_tick_now (void)
{
    const gint64 now = g_get_real_time () / 1000;

    if (chat.servers->len == 0)
    {
        const int sender = scheduled_queue_sender_lock ();
        gboolean failed;
        g_autoptr (GPtrArray) due = sender >= 0 ? scheduled_queue_take_due ("", now, &failed)
                                                : g_ptr_array_new_with_free_func (scheduled_free);

        for (guint i = 0; i < due->len; i++)
        {
            const scheduled_t *s = g_ptr_array_index (due, i);

            if (scheduled_send_demo (s))
                scheduled_queue_done (s->id, NULL);
            else
                scheduled_queue_done (s->id, _ ("There is no such channel."));
        }
        scheduled_queue_sender_unlock (sender);
    }
    else
    {
        // One taken by nobody sending now was left by one that stopped: it is sent again.
        const gboolean busy = scheduled_queue_sending ();

        // As the queue is now: another one, or Send now here, changed it.
        g_clear_pointer (&scheduled_local, g_ptr_array_unref);
        scheduled_local = scheduled_queue_read ();
        gboolean due = FALSE;

        for (guint i = 0; scheduled_local != NULL && i < scheduled_local->len; i++)
        {
            const scheduled_t *s = g_ptr_array_index (scheduled_local, i);

            due |= *s->host != '\0' && s->error == NULL && (!s->sending || !busy) && s->at_ms <= now;
        }
        if (due)
            scheduled_send_due ();
    }
    chat_scheduled_refresh ();
}

/* --------------------------------------------------------------------------------------------- */

static int
scheduled_timer_fired (int fd, void *data)
{
    uint64_t expirations;

    (void) data;
    if (read (fd, &expirations, sizeof (expirations)) != sizeof (expirations))
        return 0;
    scheduled_tick_now ();
    return 1;
}

/* --------------------------------------------------------------------------------------------- */

/* For the nearest one kept here, in the time of the wall clock: a sleep does not move it. */
static void
scheduled_timer_set (void)
{
#ifdef HAVE_SYS_TIMERFD_H
    const gint64 now = g_get_real_time () / 1000;
    struct itimerspec at = { 0 };
    gint64 when = 0;

    if (scheduled_timer < 0)
    {
        scheduled_timer = timerfd_create (CLOCK_REALTIME, TFD_NONBLOCK | TFD_CLOEXEC);
        if (scheduled_timer < 0)
            return;
        add_select_channel (scheduled_timer, scheduled_timer_fired, NULL);
    }
    // While the one sending them runs, the queue is looked at again soon.
    if (scheduled_sender_runs ())
        when = now + 2000;
    for (guint i = 0; when == 0 && scheduled_local != NULL && i < scheduled_local->len; i++)
    {
        const scheduled_t *s = g_ptr_array_index (scheduled_local, i);

        // At its time; one whose time went by and is still here could not go, and is tried again
        // in a minute, as one left taken by one that stopped.
        if (s->error == NULL && (*s->host == '\0') == (chat.servers->len == 0) && !scheduled_hold_failed)
            when = s->at_ms > now && !s->sending ? s->at_ms : now + 60 * 1000;
    }
    at.it_value.tv_sec = when / 1000;
    at.it_value.tv_nsec = (when % 1000) * 1000000;
    (void) timerfd_settime (scheduled_timer, TFD_TIMER_ABSTIME, &at, NULL);
#endif
}

/* --------------------------------------------------------------------------------------------- */

/* The list open shows them as they are now */
void
chat_scheduled_changed (void)
{
    if (scheduled_open == NULL)
        return;
    scheduled_window_fill (scheduled_open);
    widget_draw (WIDGET (scheduled_open->list)->owner != NULL ? WIDGET (WIDGET (scheduled_open->list)->owner)
                                                              : WIDGET (scheduled_open->list));
}

/* --------------------------------------------------------------------------------------------- */

void
chat_scheduled_refresh (void)
{
    g_clear_pointer (&scheduled_local, g_ptr_array_unref);
    scheduled_local = scheduled_queue_read ();
    scheduled_timer_set ();
    if (chat.tree != NULL)
        chat_tree_build ();
    chat_scheduled_changed ();
}

/* --------------------------------------------------------------------------------------------- */

/* Once a minute with the timer of who is here: a queue changed by another one, as turbomost ctl
   schedule, is read again and its timer set; with no timer of its own here, they go from here. */
void
chat_scheduled_tick (void)
{
    static char *seen = NULL;  // a sum of the queue as it was read last
    g_autofree char *path = scheduled_queue_path ();
    g_autofree char *data = NULL;
    gsize len = 0;
    g_autofree char *sum = NULL;

    // Its contents, not its time, which has whole seconds: two changes in one would look as one.
    if (g_file_get_contents (path, &data, &len, NULL))
        sum = g_compute_checksum_for_data (G_CHECKSUM_SHA256, (const guchar *) data, len);
    // A queue changed meanwhile may have one whose time has come: it goes now.
    if (scheduled_timer < 0 || g_strcmp0 (sum, seen) != 0)
        scheduled_tick_now ();
    g_free (seen);
    seen = g_steal_pointer (&sum);
}

/* --------------------------------------------------------------------------------------------- */

void
chat_scheduled_stop (void)
{
    if (scheduled_timer >= 0)
    {
        delete_select_channel (scheduled_timer);
        close (scheduled_timer);
        scheduled_timer = -1;
    }
    g_clear_pointer (&scheduled_local, g_ptr_array_unref);
}

/* --------------------------------------------------------------------------------------------- */

guint
chat_scheduled_count (const chat_server_t *server, gboolean *errors)
{
    const GPtrArray *remote = server != NULL && server->session != NULL ? mm_session_scheduled (server->session) : NULL;
    guint count = 0;

    if (errors != NULL)
        *errors = FALSE;
    for (guint i = 0; remote != NULL && i < remote->len; i++, count++)
        if (errors != NULL && ((const scheduled_t *) g_ptr_array_index ((GPtrArray *) remote, i))->error != NULL)
            *errors = TRUE;
    for (guint i = 0; scheduled_local != NULL && i < scheduled_local->len; i++)
    {
        const scheduled_t *s = g_ptr_array_index (scheduled_local, i);

        if (g_strcmp0 (s->host, server != NULL ? server->host : "") != 0)
            continue;
        count++;
        if (errors != NULL && s->error != NULL)
            *errors = TRUE;
    }
    return count;
}

/* --------------------------------------------------------------------------------------------- */

/* Put the message being written off until a time asked for: to the server if it can, else here */
gboolean
chat_schedule (const chat_server_t *server, channel_t *channel, const char *text, const char *root_id,
               const GPtrArray *files)
{
    // The demo keeps them here, with no server, and nothing outside wakes for them.
    const gboolean remote = server != NULL && mm_session_schedules (server->session);
    gint64 at;
    g_autofree char *id = NULL;

    at = chat_when_dialog (_ ("Schedule message"), _ ("&Schedule"), 0);
    if (at == 0)
        return FALSE;
    if (remote)
    {
        if (!mm_session_schedule (server->session, channel, text, root_id, files, at))
        {
            message (D_ERROR, _ ("Schedule message"), "%s", _ ("It cannot be scheduled now."));
            return FALSE;
        }
        return TRUE;
    }
    id = scheduled_queue_add (server != NULL ? server->host : "", scheduled_channel_key (channel), root_id, text,
                              files, at);
    if (id == NULL)
    {
        message (D_ERROR, _ ("Schedule message"), "%s", _ ("It could not be saved."));
        return FALSE;
    }
#ifdef HAVE_SYS_TIMERFD_H
    if (server != NULL && !scheduled_wake ())
        message (0, _ ("Schedule message"), "%s",
                 _ ("The server cannot send it later, and no timer of systemd or cron is there:\n"
                    "it is sent only while turbomost is running."));
#else
    // Here this program has no timer of its own either.
    if (server != NULL && !scheduled_wake ())
        message (0, _ ("Schedule message"), "%s",
                 _ ("The server cannot send it later, and no timer of systemd or cron is there:\n"
                    "it is not sent by itself. Send it from the list of the scheduled messages."));
#endif
    chat_scheduled_refresh ();
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

/* A text of several lines in a window of its own, as the text of one put off or the header of a
   channel, with @caption over it if not NULL; NULL for Cancel */
char *
chat_edit_text (const char *title, const char *caption, const char *text)
{
    const int over = caption != NULL ? 1 : 0;
    const int lines = MIN (12, LINES - 8), cols = MIN (70, COLS - 6);
    // Compact: the frame on its edge, the caption and the text right inside it, a line, and the
    // buttons under it
    WDialog *dialog = dlg_create (TRUE, MAX (0, (LINES - lines - 4 - over) / 2), MAX (0, (COLS - cols - 2) / 2),
                                  lines + 4 + over, cols + 2, WPOS_KEEP_DEFAULT, TRUE, dialog_colors, NULL, NULL,
                                  NULL, title);
    WTextArea *area = textarea_new (1 + over, 1, lines, cols, text);
    char *edited = NULL;

    if (caption != NULL)
        group_add_widget (GROUP (dialog), label_new (1, 1, caption));
    group_add_widget (GROUP (dialog), area);
    group_add_widget (GROUP (dialog), hline_new (lines + 1 + over, -1, -1));
    group_add_widget (GROUP (dialog),
                      button_new (lines + 2 + over, cols / 2 - 12, B_ENTER, NORMAL_BUTTON, _ ("&Save"), NULL));
    group_add_widget (GROUP (dialog),
                      button_new (lines + 2 + over, cols / 2 + 2, B_CANCEL, NORMAL_BUTTON, _ ("&Cancel"), NULL));
    widget_select (WIDGET (area));
    if (dlg_run (dialog) == B_ENTER)
        edited = textarea_get_text (area);
    widget_destroy (WIDGET (dialog));
    return edited;
}

/* --------------------------------------------------------------------------------------------- */

static const scheduled_t *
scheduled_of_row (const scheduled_row_t *row)
{
    const GPtrArray *all = row->local ? scheduled_local
        : row->server != NULL && row->server->session != NULL ? mm_session_scheduled (row->server->session) : NULL;

    for (guint i = 0; all != NULL && i < all->len; i++)
    {
        const scheduled_t *s = g_ptr_array_index ((GPtrArray *) all, i);

        if (g_strcmp0 (s->id, row->id) == 0)
            return s;
    }
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

static char *
scheduled_label (const chat_server_t *server, const scheduled_t *s)
{
    const channel_t *channel = scheduled_channel (server, s->channel_id);
    g_autoptr (GDateTime) at = when_from_ms (s->at_ms);
    g_autofree char *when = s->error != NULL ? g_strdup_printf ("! %s", s->error)
                                             : g_date_time_format (at, "%a %d.%m %H:%M");
    g_autofree char *text = g_strdup (s->message);
    const char *name = channel == NULL ? "?" : channel->title != NULL ? channel->title : channel->name;

    g_strdelimit (text, "\n\t", ' ');
    return g_strdup_printf ("%s  %s%s%s  %s", when, name, s->local ? " · " : "", s->local ? _ ("local") : "",
                            text);
}

/* --------------------------------------------------------------------------------------------- */


static void
scheduled_window_fill (scheduled_window_t *window)
{
    int current = window->list->current;
    // The cursor stays on the one it is on, wherever it goes in the list
    g_autofree char *on = current >= 0 && current < (int) window->rows->len
        ? g_strdup (((const scheduled_row_t *) g_ptr_array_index (window->rows, current))->id) : NULL;

    listbox_remove_list (window->list);
    g_ptr_array_set_size (window->rows, 0);
    // The demo is one server with none
    for (guint k = 0; k < MAX (1, chat.servers->len); k++)
    {
        const chat_server_t *server = chat.servers->len != 0 ? g_ptr_array_index (chat.servers, k) : NULL;
        const GPtrArray *remote = server != NULL && server->session != NULL ? mm_session_scheduled (server->session) : NULL;

        if (window->server != NULL && server != window->server)
            continue;
        for (int pass = 0; pass < 2; pass++)
        {
            const GPtrArray *all = pass == 0 ? remote : scheduled_local;

            for (guint i = 0; all != NULL && i < all->len; i++)
            {
                const scheduled_t *s = g_ptr_array_index ((GPtrArray *) all, i);
                scheduled_row_t *row;
                g_autofree char *label = NULL;

                if (pass == 1 && g_strcmp0 (s->host, server != NULL ? server->host : "") != 0)
                    continue;
                row = g_new0 (scheduled_row_t, 1);
                row->server = server;
                row->id = g_strdup (s->id);
                row->local = pass == 1;
                g_ptr_array_add (window->rows, row);
                label = scheduled_label (server, s);
                listbox_add_item (window->list, LISTBOX_APPEND_AT_END, 0, label, NULL, FALSE);
            }
        }
    }
    if (window->status != NULL)
    {
        g_autofree char *status = scheduled_status (window);

        label_set_text (window->status, str_trunc (status, WIDGET (window->list)->rect.cols));
    }
    for (guint i = 0; on != NULL && i < window->rows->len; i++)
        if (g_strcmp0 (((const scheduled_row_t *) g_ptr_array_index (window->rows, i))->id, on) == 0)
            current = (int) i;
    if (window->rows->len == 0)
        listbox_add_item (window->list, LISTBOX_APPEND_AT_END, 0, _ ("No scheduled messages"), NULL, FALSE);
    listbox_set_current (window->list, CLAMP (current, 0, MAX (0, (int) window->rows->len - 1)));
}

/* --------------------------------------------------------------------------------------------- */

/* Who sends them: the server, a timer of systemd with the time of the next one, cron, or this
   program while it runs; and where those kept here are. */
static char *
scheduled_status (const scheduled_window_t *window)
{
    g_autoptr (GString) status = g_string_new (_ ("Sent by: "));
    gboolean remote = FALSE, here = chat.servers->len == 0;
    const scheduled_t *next = NULL;

    for (guint k = 0; k < chat.servers->len; k++)
    {
        const chat_server_t *server = g_ptr_array_index (chat.servers, k);

        if (window->server != NULL && server != window->server)
            continue;
        if (server->session != NULL && mm_session_schedules (server->session))
            remote = TRUE;
        else
            here = TRUE;
        // Kept here from before the server had them, they are still sent from here.
        for (guint i = 0; scheduled_local != NULL && i < scheduled_local->len; i++)
            here |= g_strcmp0 (((const scheduled_t *) g_ptr_array_index (scheduled_local, i))->host, server->host) == 0;
    }
    for (guint i = 0; scheduled_local != NULL && i < scheduled_local->len && next == NULL; i++)
    {
        const scheduled_t *s = g_ptr_array_index (scheduled_local, i);

        if (s->error == NULL && *s->host != '\0')
            next = s;
    }
    if (remote)
        g_string_append (status, _ ("the server"));
    if (here)
    {
        // The file as it is, the home shown as ~
        g_autofree char *path = scheduled_queue_path ();
        const char *home = g_get_home_dir ();
        const gsize home_len = home != NULL ? strlen (home) : 0;
        g_autofree char *queue = home_len != 0 && g_str_has_prefix (path, home) && path[home_len] == G_DIR_SEPARATOR
            ? g_strconcat ("~", path + home_len, (char *) NULL) : g_strdup (path);
        gint64 next_ms = 0;
        const scheduled_waker_t waker = chat.servers->len == 0 ? SCHEDULED_WAKER_NONE : scheduled_queue_waker (&next_ms);

        if (remote)
            g_string_append (status, _ (", where it cannot: "));
        if (chat.servers->len == 0)
            g_string_append (status, _ ("turbomost (the demo)"));
        else if (waker == SCHEDULED_WAKER_CRON)
            g_string_append (status, _ ("cron, every minute"));
        else if (waker == SCHEDULED_WAKER_SYSTEMD && next_ms != 0)
        {
            // When the timer is set for, which is a minute on for a try again
            g_autoptr (GDateTime) at = when_from_ms (next_ms);
            g_autofree char *when = g_date_time_format (at, "%a %d.%m %H:%M");

            g_string_append_printf (status, _ ("a timer of systemd, next %s"), when);
        }
        else if (waker == SCHEDULED_WAKER_SYSTEMD)
            g_string_append (status, _ ("a timer of systemd"));
        else
            g_string_append (status, _ ("turbomost, only while it runs"));
        g_string_append_printf (status, " · %s", queue);
    }
    return g_string_free (g_steal_pointer (&status), FALSE);
}

/* --------------------------------------------------------------------------------------------- */

/* What a key does to the one under the cursor; TRUE if it was done */
static gboolean
scheduled_act (scheduled_window_t *window, long command)
{
    const int current = window->list->current;
    const scheduled_row_t *chosen =
        current >= 0 && current < (int) window->rows->len ? g_ptr_array_index (window->rows, current) : NULL;
    // A copy of the row: the list may be drawn again under the action, its rows with it.
    scheduled_row_t row_copy = { chosen != NULL ? chosen->server : NULL, chosen != NULL ? chosen->id : NULL,
                                 chosen != NULL && chosen->local };
    g_autofree char *row_id = g_strdup (row_copy.id);
    const scheduled_row_t *row = &row_copy;
    const scheduled_t *s;
    g_autofree char *id = NULL;
    gboolean sending;
    gboolean ok = TRUE;

    row_copy.id = row_id;
    s = chosen != NULL ? scheduled_of_row (row) : NULL;
    if (s == NULL)
        return FALSE;
    id = g_strdup (s->id);
    // Told of after the action, which may take it away
    sending = s->sending && (!row->local || scheduled_queue_sending ());
    switch (command)
    {
    case CK_Enter:
    {
        g_autofree char *text = chat_edit_text (_ ("Scheduled message"), NULL, s->message);

        s = scheduled_of_row (row);
        if (text == NULL || s == NULL)
            return TRUE;
        // Nothing to send is not saved: one with files may have no text.
        if (*g_strchomp (text) == '\0' && s->file_ids == NULL && s->paths == NULL)
        {
            message (D_ERROR, _ ("Scheduled message"), "%s", _ ("There is nothing to send."));
            return TRUE;
        }
        ok = row->local ? scheduled_queue_change (id, g_strchomp (text), -1)
                        : mm_session_reschedule (row->server->session, id, g_strchomp (text), s->at_ms);
        break;
    }
    case CK_Edit:
    {
        const gint64 at = chat_when_dialog (_ ("Another time"), _ ("&Save"), s->at_ms);

        s = scheduled_of_row (row);
        if (at == 0 || s == NULL)
            return TRUE;
        ok = row->local ? scheduled_queue_change (id, NULL, at)
                        : mm_session_reschedule (row->server->session, id, s->message, at);
        break;
    }
    case CK_ChatReply:
        // Kept here: its time is now, and it goes as the others do, or in the demo at once.
        if (row->local)
        {
            ok = scheduled_queue_change (id, NULL, g_get_real_time () / 1000);
            if (ok)
                scheduled_tick_now ();
        }
        else
            ok = mm_session_send_scheduled (row->server->session, id);
        break;
    case CK_Delete:
        if (query_dialog (_ ("Scheduled message"), _ ("Delete the scheduled message?"), D_ERROR, 2, _ ("&Delete"),
                          _ ("&Cancel"))
            != 0)
            return TRUE;
        ok = row->local ? scheduled_queue_remove (id) : mm_session_unschedule (row->server->session, id);
        break;
    default:
        return FALSE;
    }
    if (!ok)
        message (D_ERROR, _ ("Scheduled message"), "%s",
                 sending ? _ ("It is being sent now.") : _ ("It cannot be done now."));
    if (row->local)
    {
        if (row->server != NULL)
            (void) scheduled_wake ();
        chat_scheduled_refresh ();
    }
    scheduled_window_fill (window);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

static cb_ret_t
scheduled_window_callback (Widget *w, Widget *sender, widget_msg_t msg, int parm, void *data)
{
    scheduled_window_t *window = DIALOG (w)->data.p;

    if (window != NULL && msg == MSG_UNHANDLED_KEY)
    {
        const long command = keybind_lookup_keymap_command (chat_map, parm);

        if ((command == CK_Edit || command == CK_ChatReply || command == CK_Delete)
            && scheduled_act (window, command))
        {
            widget_draw (w);
            return MSG_HANDLED;
        }
    }
    // Enter on a row: its text in a window of its own
    if (window != NULL && msg == MSG_NOTIFY && sender == WIDGET (window->list) && parm == CK_Enter)
    {
        (void) scheduled_act (window, CK_Enter);
        widget_draw (w);
        return MSG_HANDLED;
    }
    return dlg_default_callback (w, sender, msg, parm, data);
}

/* --------------------------------------------------------------------------------------------- */

void
chat_scheduled_window (const chat_server_t *server)
{
    scheduled_window_t window = { server, NULL, g_ptr_array_new_with_free_func (scheduled_row_free), NULL };
    const int lines = MAX (5, LINES - 9), cols = MAX (40, COLS - 10);
    WDialog *dialog;
    g_autofree char *time_key = keymap_hint (chat_map, CK_Edit, ": ", _ ("time"));
    g_autofree char *now_key = keymap_hint (chat_map, CK_ChatReply, ": ", _ ("send now"));
    g_autofree char *delete_key = keymap_hint (chat_map, CK_Delete, ": ", _ ("delete"));
    g_autofree char *keys =
        g_strdup_printf ("Enter: %s   %s   %s   %s   Esc", _ ("text"), time_key, now_key, delete_key);

    // Compact: the frame on its edge; under the list who sends them, then the keys
    dialog = dlg_create (TRUE, MAX (0, (LINES - lines - 4) / 2), MAX (0, (COLS - cols - 2) / 2), lines + 4,
                         cols + 2, WPOS_KEEP_DEFAULT, TRUE, dialog_colors, scheduled_window_callback, NULL, NULL,
                         _ ("Scheduled messages"));
    window.list = listbox_new (1, 1, lines, cols, FALSE, NULL);
    group_add_widget (GROUP (dialog), window.list);
    window.status = label_new (lines + 1, 1, "");
    group_add_widget (GROUP (dialog), window.status);
    group_add_widget (GROUP (dialog), label_new (lines + 2, 1, keys));
    dialog->data.p = &window;
    scheduled_window_fill (&window);
    scheduled_open = &window;
    (void) dlg_run (dialog);
    scheduled_open = NULL;
    dialog->data.p = NULL;
    widget_destroy (WIDGET (dialog));
    g_ptr_array_unref (window.rows);
}

/* --------------------------------------------------------------------------------------------- */

/* Those kept here that only this program sends: are they to wait for the next start? */
gboolean
chat_scheduled_quit_ok (void)
{
    guint waiting = 0;
    g_autofree char *question = NULL;

    for (guint i = 0; scheduled_local != NULL && i < scheduled_local->len; i++)
    {
        const scheduled_t *s = g_ptr_array_index (scheduled_local, i);

        waiting += s->error == NULL && *s->host != '\0';
    }
    if (waiting == 0 || scheduled_wake ())
        return TRUE;
    question = g_strdup_printf (ngettext ("%u scheduled message will not be sent until turbomost runs again.",
                                          "%u scheduled messages will not be sent until turbomost runs again.",
                                          waiting),
                                waiting);
    return query_dialog (_ ("Quit"), question, D_ERROR, 2, _ ("&Quit"), _ ("&Cancel")) == 0;
}

/* --------------------------------------------------------------------------------------------- */

/* Those kept here whose time went by while nothing sent them are not sent unasked. */
void
chat_scheduled_late (void)
{
    const gint64 now = g_get_real_time () / 1000;
    guint late = 0;
    g_autofree char *question = NULL;

    // Read with no timer set: none goes while the question is open.
    g_clear_pointer (&scheduled_local, g_ptr_array_unref);
    scheduled_local = scheduled_queue_read ();
    for (guint i = 0; scheduled_local != NULL && i < scheduled_local->len; i++)
    {
        const scheduled_t *s = g_ptr_array_index (scheduled_local, i);

        late += s->error == NULL && s->at_ms <= now && *s->host != '\0';
    }
    if (late == 0)
        return;
    question = g_strdup_printf (ngettext ("%u scheduled message is late.", "%u scheduled messages are late.", late),
                                late);
    if (query_dialog (_ ("Scheduled messages"), question, 0, 2, _ ("&Send now"), _ ("&Open the list")) == 0)
        scheduled_tick_now ();
    else
    {
        // Held until they are sent from the list, or given another time; not held, none of them
        // goes by itself in this run.
        guint held;

        if (!scheduled_queue_hold_late (now, _ ("late"), &held))
        {
            // Nothing sends them in this run, here or outside: the one sending takes all late ones.
            scheduled_hold_failed = TRUE;
            scheduled_queue_unwake ();
            message (D_ERROR, _ ("Scheduled messages"), "%s",
                     _ ("The late messages could not be held: they are not sent until you send them."));
        }
        (void) scheduled_wake ();
        chat_scheduled_refresh ();
        chat_scheduled_window (NULL);
    }
}
