/* turbomost: the list of the threads followed. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <string.h>

#include "lib/global.h"
#include "lib/keybind.h"
#include "lib/skin.h"
#include "lib/strutil.h"
#include "lib/tty/tty.h"
#include "lib/widget.h"

#include "skin-color.h"
#include "threads-list.h"

#define ROW_LINES 2

typedef struct
{
    int normal, mark, name, quiet, selection, replies;
} threads_colors_t;

struct WThreads
{
    Widget widget;
    GPtrArray *rows;  // threads_row_t
    int current;
    int top;          // the first row shown
    WScrollBar *bar;
    gboolean bar_on_frame;
    char *selected_char;
    /* the colors of the even rows and of the odd ones: the zebra of the skin */
    threads_colors_t colors[2];
};

/* --------------------------------------------------------------------------------------------- */

threads_row_t *
threads_row_new (const char *id)
{
    threads_row_t *row = g_new0 (threads_row_t, 1);

    row->id = g_strdup (id);
    return row;
}

/* --------------------------------------------------------------------------------------------- */

void
threads_row_free (gpointer data)
{
    threads_row_t *row = data;

    g_free (row->id);
    g_free (row->mark);
    g_free (row->channel);
    g_free (row->author);
    g_free (row->text);
    g_free (row->time);
    g_free (row->people);
    g_free (row->replies);
    g_free (row);
}

/* --------------------------------------------------------------------------------------------- */

static int
threads_page (const WThreads *list)
{
    return MAX (1, CONST_WIDGET (list)->rect.lines / ROW_LINES);
}

/* --------------------------------------------------------------------------------------------- */

static void
threads_scroll (WThreads *list, int top)
{
    list->top = CLAMP (top, 0, MAX (0, (int) list->rows->len - threads_page (list)));
    widget_draw (WIDGET (list));
}

/* --------------------------------------------------------------------------------------------- */

static void
threads_go (WThreads *list, int index)
{
    if (list->rows->len == 0)
        return;
    list->current = CLAMP (index, 0, (int) list->rows->len - 1);
    threads_scroll (list, CLAMP (list->top, list->current - threads_page (list) + 1, list->current));
}

/* --------------------------------------------------------------------------------------------- */

/* Text in @color from @x on, as much of it as there is place for before @end; the column after it */
static int
threads_print (WThreads *list, int y, int x, int end, int color, const char *text)
{
    const int width = MIN (end - x, str_term_width1 (text));

    if (width <= 0)
        return x;
    widget_gotoyx (list, y, x);
    tty_setcolor (color);
    tty_print_string (str_term_substring (text, 0, width));
    return x + width;
}

/* --------------------------------------------------------------------------------------------- */

static void
threads_draw (WThreads *list)
{
    const WRect *r = &WIDGET (list)->rect;
    const int end = r->cols - 2;  // the bar is at the right
    const gboolean focused = widget_get_state (WIDGET (list), WST_FOCUSED);

    tty_setcolor (EDITOR_NORMAL_COLOR);
    tty_fill_region (r->y, r->x, r->lines, r->cols, ' ');

    for (int i = list->top; i < (int) list->rows->len; i++)
    {
        const threads_row_t *row = g_ptr_array_index (list->rows, i);
        const int y = (i - list->top) * ROW_LINES;
        const int time_x = end - str_term_width1 (row->time);
        const threads_colors_t *c = &list->colors[i % 2];
        int x;

        if (y >= r->lines)
            break;
        if (c->normal != EDITOR_NORMAL_COLOR)
        {
            tty_setcolor (c->normal);
            tty_fill_region (r->y + y, r->x, MIN (ROW_LINES, r->lines - y), end, ' ');
        }
        for (int line = y; i == list->current && line < MIN (y + ROW_LINES, r->lines); line++)
            (void) threads_print (list, line, 0, 1, c->selection, list->selected_char);
        if (row->mark != NULL)
            (void) threads_print (list, y, 1, end, c->mark, row->mark);
        x = threads_print (list, y, 3, time_x - 2, c->name, row->author);
        if (row->channel != NULL)
            x = threads_print (list, y, x + 2, time_x - 2, c->normal, row->channel);
        (void) threads_print (list, y, x + 2, time_x - 2, c->normal, row->text);
        (void) threads_print (list, y, MAX (3, time_x), end, c->quiet, row->time);
        if (y + 1 < r->lines)
        {
            const int replies_x = end - str_term_width1 (row->replies);

            (void) threads_print (list, y + 1, 3, replies_x - 2, c->quiet, row->people);
            (void) threads_print (list, y + 1, MAX (3, replies_x), end, c->replies, row->replies);
        }
    }

    if ((int) list->rows->len > threads_page (list))
    {
        const WRect bar = { r->y, r->x + r->cols - (list->bar_on_frame ? 0 : 1), r->lines, 1 };

        scrollbar_show (list->bar, &bar, (long) list->rows->len, threads_page (list), list->top,
                        focused ? EDITOR_FRAME_ACTIVE_COLOR : EDITOR_FRAME_COLOR);
    }
    else
        scrollbar_set_range (list->bar, 0, 0, 0);
}

/* --------------------------------------------------------------------------------------------- */

static cb_ret_t
threads_execute (WThreads *list, long command)
{
    switch (command)
    {
    case CK_Up:
        threads_go (list, list->current - 1);
        return MSG_HANDLED;
    case CK_Down:
        threads_go (list, list->current + 1);
        return MSG_HANDLED;
    case CK_PageUp:
        threads_go (list, list->current - threads_page (list));
        return MSG_HANDLED;
    case CK_PageDown:
        threads_go (list, list->current + threads_page (list));
        return MSG_HANDLED;
    case CK_Top:
        threads_go (list, 0);
        return MSG_HANDLED;
    case CK_Bottom:
        threads_go (list, G_MAXINT);
        return MSG_HANDLED;
    case CK_Enter:
        if (list->rows->len != 0)
            send_message (WIDGET (list)->owner, list, MSG_NOTIFY, CK_Enter, NULL);
        return MSG_HANDLED;
    default:
        return MSG_NOT_HANDLED;
    }
}

/* --------------------------------------------------------------------------------------------- */

static cb_ret_t
threads_callback (Widget *w, Widget *sender, widget_msg_t msg, int parm, void *data)
{
    WThreads *list = (WThreads *) w;

    switch (msg)
    {
    case MSG_KEY:
        return threads_execute (list, widget_lookup_key (w, parm));
    case MSG_ACTION:
        return threads_execute (list, parm);
    case MSG_NOTIFY:
        if (sender != WIDGET (list->bar))
            return MSG_NOT_HANDLED;
        threads_scroll (list, (int) scrollbar_get_pos (list->bar));
        return MSG_HANDLED;
    case MSG_DRAW:
        threads_draw (list);
        return MSG_HANDLED;
    case MSG_RESIZE:
        w->rect = *(WRect *) data;
        list->top = CLAMP (list->top, 0, MAX (0, (int) list->rows->len - threads_page (list)));
        return MSG_HANDLED;
    case MSG_DESTROY:
        g_ptr_array_unref (list->rows);
        g_free (list->selected_char);
        return MSG_HANDLED;
    default:
        return widget_default_callback (w, sender, msg, parm, data);
    }
}

/* --------------------------------------------------------------------------------------------- */

static void
threads_mouse (Widget *w, mouse_msg_t msg, mouse_event_t *event)
{
    WThreads *list = (WThreads *) w;
    const int index = list->top + event->y / ROW_LINES;

    if (msg == MSG_MOUSE_DOWN)
        widget_select (w);
    else if (msg == MSG_MOUSE_SCROLL_UP)
        threads_scroll (list, list->top - 1);
    else if (msg == MSG_MOUSE_SCROLL_DOWN)
        threads_scroll (list, list->top + 1);
    else if (msg == MSG_MOUSE_CLICK && (event->buttons & GPM_B_LEFT) != 0 && event->y >= 0
             && event->y < w->rect.lines && event->x >= 0 && event->x < w->rect.cols - 1
             && index < (int) list->rows->len)
    {
        threads_go (list, index);
        send_message (w->owner, list, MSG_NOTIFY, CK_Enter, NULL);
    }
}

/* --------------------------------------------------------------------------------------------- */

/* The letters of @color on the background of @zebra */
static int
threads_on_zebra (int color, int zebra)
{
    const int composed = tty_color_pair_compose (color, zebra, NULL, FALSE);

    return composed >= 0 ? composed : color;
}

/* --------------------------------------------------------------------------------------------- */

void
threads_list_apply_skin (WThreads *list, int mark_color)
{
    const threads_colors_t plain = {
        .normal = EDITOR_NORMAL_COLOR,
        .mark = mark_color,
        .name = skin_color_on_plain ("chatname", EDITOR_BOLD_COLOR),
        .quiet = skin_color ("chattime", EDITOR_FRAME_COLOR),
        .selection = skin_color ("chatselected", EDITOR_FRAME_ACTIVE_COLOR),
        .replies = skin_color ("chatreply", EDITOR_FRAME_ACTIVE_COLOR),
    };
    static const char *const stripes[] = { "threadline1", "threadline2" };

    for (int i = 0; i < 2; i++)
    {
        const int zebra = skin_color (stripes[i], -1);
        threads_colors_t *c = &list->colors[i];

        *c = plain;
        if (zebra >= 0)
        {
            c->normal = threads_on_zebra (plain.normal, zebra);
            c->mark = threads_on_zebra (plain.mark, zebra);
            c->name = threads_on_zebra (plain.name, zebra);
            c->quiet = threads_on_zebra (plain.quiet, zebra);
            c->selection = threads_on_zebra (plain.selection, zebra);
            c->replies = threads_on_zebra (plain.replies, zebra);
        }
    }
    g_free (list->selected_char);
    list->selected_char = mc_skin_get ("widget-editor", "chat-selected-char", "|");
    scrollbar_set_look (list->bar, &mc_skin_scrollbar_vert);
}

/* --------------------------------------------------------------------------------------------- */

WThreads *
threads_list_new (void)
{
    const WRect r = { 1, 1, 2, 10 };
    WThreads *list = g_new0 (WThreads, 1);

    widget_init (WIDGET (list), &r, threads_callback, threads_mouse);
    WIDGET (list)->options |= WOP_SELECTABLE;
    WIDGET (list)->keymap = listbox_map;
    list->rows = g_ptr_array_new_with_free_func (threads_row_free);
    list->bar = scrollbar_new (1, 10, 2, SCROLLBAR_VERTICAL);
    scrollbar_set_client (list->bar, WIDGET (list));
    return list;
}

/* --------------------------------------------------------------------------------------------- */

void
threads_list_set_bar_on_frame (WThreads *list, gboolean on_frame)
{
    list->bar_on_frame = on_frame;
}

/* --------------------------------------------------------------------------------------------- */

WScrollBar *
threads_list_scrollbar (WThreads *list)
{
    return list->bar;
}

/* --------------------------------------------------------------------------------------------- */

void
threads_list_set (WThreads *list, GPtrArray *rows)
{
    g_autofree char *id = g_strdup (threads_list_current (list));

    g_ptr_array_unref (list->rows);
    list->rows = rows;
    list->current = CLAMP (list->current, 0, MAX (0, (int) rows->len - 1));
    for (guint i = 0; i < rows->len; i++)
        if (g_strcmp0 (((const threads_row_t *) g_ptr_array_index (rows, i))->id, id) == 0)
            list->current = (int) i;
    list->top = CLAMP (list->top, 0, MAX (0, (int) rows->len - threads_page (list)));
    widget_draw (WIDGET (list));
}

/* --------------------------------------------------------------------------------------------- */

const char *
threads_list_current (const WThreads *list)
{
    return list->current < (int) list->rows->len
        ? ((const threads_row_t *) g_ptr_array_index (list->rows, list->current))->id : NULL;
}
