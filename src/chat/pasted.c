/* turbomost: a picture just attached, shown for a moment at the bottom right of the chat. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <stdint.h>
#ifdef HAVE_SYS_TIMERFD_H
#include <sys/timerfd.h>
#endif
#include <unistd.h>

#include <glib/gstdio.h>

#include "src/chat/private.h"
#include "src/picture-window.h"

#define PASTED_SECONDS 5  // it is shown so long, unless a key comes first

static struct
{
    Widget *widget;  // NULL until a picture is shown once
    mc_picture_t *picture;
    char *name;
    int cols, lines;  // of the picture
    int timer;
} pasted = { NULL, NULL, NULL, 0, 0, -1 };

/* --------------------------------------------------------------------------------------------- */

static cb_ret_t
pasted_callback (Widget *w, Widget *sender, widget_msg_t msg, int parm, void *data)
{
    switch (msg)
    {
    case MSG_DRAW:
    {
        // A frame with the name, and the picture in it
        const WRect cells = { w->rect.y + 1, w->rect.x + 1, pasted.lines, pasted.cols };

        tty_setcolor (EDITOR_FRAME_ACTIVE_COLOR);
        tty_fill_region (w->rect.y, w->rect.x, w->rect.lines, w->rect.cols, ' ');
        tty_draw_box (w->rect.y, w->rect.x, w->rect.lines, w->rect.cols, TRUE);
        tty_gotoyx (w->rect.y, w->rect.x + 1);
        tty_setcolor (chat.title_color);
        tty_print_string (str_trunc (pasted.name, w->rect.cols - 2));
        if (pasted.picture != NULL)
            widget_picture_set (w, 0, pasted.picture, &cells);
        return MSG_HANDLED;
    }

    default:
        return widget_default_callback (w, sender, msg, parm, data);
    }
}

/* --------------------------------------------------------------------------------------------- */

/* A click on it closes it. */
static void
pasted_mouse (Widget *w, mouse_msg_t msg, mouse_event_t *event)
{
    (void) w;
    (void) event;
    if (msg == MSG_MOUSE_CLICK)
        chat_pasted_hide ();
}

/* --------------------------------------------------------------------------------------------- */

#ifdef HAVE_SYS_TIMERFD_H
static int
pasted_timer_fired (int fd, void *data)
{
    uint64_t expirations;

    (void) data;
    if (read (fd, &expirations, sizeof (expirations)) == sizeof (expirations))
        chat_pasted_hide ();
    return 1;
}
#endif

/* --------------------------------------------------------------------------------------------- */
/*** public functions ****************************************************************************/
/* --------------------------------------------------------------------------------------------- */

void
chat_pasted_show (const post_file_t *file)
{
    const WRect *area = &WIDGET (chat.area)->rect;
    const WRect *screen = &WIDGET (chat.dlg)->rect;
    // Over the composer, at the right of the screen, as large as the room lets it be
    const int max_lines = MIN (9, area->y - screen->y - 6);
    const int max_cols = MIN (72, screen->cols / 2);
    g_autofree char *path = NULL;
    gsize len = 0;
    const char *data;
    int fd;

    chat_pasted_hide ();
    if (file == NULL || file->data == NULL || !tty_draws_pictures () || max_lines < 2 || max_cols < 4)
        return;
    // It goes by itself, or it is not shown: with no timer it would stay.
#ifdef HAVE_SYS_TIMERFD_H
    if (pasted.timer < 0)
    {
        pasted.timer = timerfd_create (CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
        if (pasted.timer >= 0)
            add_select_channel (pasted.timer, pasted_timer_fired, NULL);
    }
#endif
    if (pasted.timer < 0)
        return;
    data = g_bytes_get_data (file->data, &len);
    // chafa reads a file: the picture pasted is in memory alone.
    fd = g_file_open_tmp ("turbomost-picture-XXXXXX", &path, NULL);
    if (fd < 0)
        return;
    close (fd);
    if (g_file_set_contents (path, data, (gssize) len, NULL))
        pasted.picture = picture_thumbnail (path, max_cols, max_lines, &pasted.cols, &pasted.lines);
    (void) g_unlink (path);
    if (pasted.picture == NULL)
        return;
    pasted.name = g_strdup_printf (" %s ", file->name);
    if (pasted.widget == NULL)
    {
        const WRect r = { 0, 0, 1, 1 };

        pasted.widget = g_new0 (Widget, 1);
        widget_init (pasted.widget, &r, pasted_callback, pasted_mouse);
        // It is looked at, not gone to.
        widget_set_options (pasted.widget, WOP_SELECTABLE, FALSE);
        group_add_widget (GROUP (chat.dlg), pasted.widget);
    }
    // Over all the others, which it is drawn after
    group_remove_widget (pasted.widget);
    group_add_widget (GROUP (chat.dlg), pasted.widget);
    // In the feed, over the bottom line of its frame
    widget_set_size (pasted.widget, area->y - 2 - pasted.lines - 2,
                     screen->x + screen->cols - pasted.cols - 2 - 1, pasted.lines + 2, pasted.cols + 2);
    widget_set_visibility (pasted.widget, TRUE);
#ifdef HAVE_SYS_TIMERFD_H
    {
        const struct itimerspec at = { .it_value = { .tv_sec = PASTED_SECONDS } };

        (void) timerfd_settime (pasted.timer, 0, &at, NULL);
    }
#endif
    widget_draw (pasted.widget);
}

/* --------------------------------------------------------------------------------------------- */

void
chat_pasted_hide (void)
{
    const gboolean shown = pasted.widget != NULL && widget_get_state (pasted.widget, WST_VISIBLE);

#ifdef HAVE_SYS_TIMERFD_H
    if (pasted.timer >= 0)
    {
        const struct itimerspec off = { { 0, 0 }, { 0, 0 } };

        (void) timerfd_settime (pasted.timer, 0, &off, NULL);
    }
#endif
    if (pasted.widget != NULL)
    {
        widget_picture_clear (pasted.widget, 0);
        widget_set_visibility (pasted.widget, FALSE);
    }
    g_clear_pointer (&pasted.picture, mc_picture_unref);
    g_clear_pointer (&pasted.name, g_free);
    // What was under it comes back.
    if (shown)
        widget_draw (WIDGET (chat.dlg));
}

/* --------------------------------------------------------------------------------------------- */

void
chat_pasted_stop (void)
{
    chat_pasted_hide ();
    if (pasted.timer >= 0)
    {
        delete_select_channel (pasted.timer);
        close (pasted.timer);
        pasted.timer = -1;
    }
    // The widget goes with the dialog.
    pasted.widget = NULL;
}
