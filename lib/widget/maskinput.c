/*
   Widgets for the Midnight Commander

   A field of digits in a fixed form

   Written by:
   Ilia Maslakov <il.smind@gmail.com>, 2026

   This file is part of the Midnight Commander.

   The Midnight Commander is free software: you can redistribute it
   and/or modify it under the terms of the GNU General Public License as
   published by the Free Software Foundation, either version 3 of the License,
   or (at your option) any later version.

   The Midnight Commander is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/** \file maskinput.c
 *  \brief Source: WMaskInput widget
 */

#include <config.h>

#include <string.h>

#include "lib/global.h"
#include "lib/tty/tty.h"
#include "lib/tty/key.h"
#include "lib/widget.h"

/* --------------------------------------------------------------------------------------------- */

static gboolean
mask_is_place (const WMaskInput *in, int i)
{
    return i >= 0 && in->most[i] != '\0' && g_ascii_isdigit (in->most[i]);
}

/* --------------------------------------------------------------------------------------------- */

/* The run of digits the place @i is in: its first place and its length; the number of the run */
static int
mask_run_of (const WMaskInput *in, int i, int *start, int *len)
{
    int run = 0;
    int s = 0;

    for (int k = 0; in->most[k] != '\0';)
    {
        int e;

        if (!mask_is_place (in, k))
        {
            k++;
            continue;
        }
        for (e = k; mask_is_place (in, e); e++)
            ;
        if (i < e)
        {
            s = k;
            if (start != NULL)
                *start = s;
            if (len != NULL)
                *len = e - s;
            return run;
        }
        run++;
        k = e;
    }
    return -1;
}

/* --------------------------------------------------------------------------------------------- */

/* The first place of the run @run, and its length; FALSE if there is no such run */
static gboolean
mask_run (const WMaskInput *in, int run, int *start, int *len)
{
    for (int k = 0; in->most[k] != '\0'; k++)
        if (mask_is_place (in, k))
        {
            // A place is in a run, which sets them; as they are, the loop goes on from k.
            int s = k, l = 1;

            if (mask_run_of (in, k, &s, &l) == run)
            {
                *start = s;
                *len = l;
                return TRUE;
            }
            k = s + l - 1;
        }
    return FALSE;
}

/* --------------------------------------------------------------------------------------------- */

static int
mask_value (const char *text, int start, int len)
{
    int value = 0;

    for (int k = start; k < start + len; k++)
        value = value * 10 + (g_ascii_isdigit (text[k]) ? text[k] - '0' : 0);
    return value;
}

/* --------------------------------------------------------------------------------------------- */

static void
mask_put (char *text, int start, int len, int value)
{
    for (int k = start + len - 1; k >= start; k--, value /= 10)
        text[k] = (char) ('0' + value % 10);
}

/* --------------------------------------------------------------------------------------------- */

static void
mask_changed (WMaskInput *in, int run)
{
    Widget *w = WIDGET (in);

    widget_draw (w);
    if (w->owner != NULL)
        send_message (w->owner, w, MSG_NOTIFY, run, NULL);
}

/* --------------------------------------------------------------------------------------------- */

static void
mask_move (WMaskInput *in, int step)
{
    for (int k = in->point + step; k >= 0 && in->most[k] != '\0'; k += step)
        if (mask_is_place (in, k))
        {
            in->point = k;
            return;
        }
}

/* --------------------------------------------------------------------------------------------- */

/* A digit over the one under the cursor, if the number of its run can still be in its bounds with
   it: the places after it are taken as the least and the most they can be. */
static gboolean
mask_type (WMaskInput *in, char digit)
{
    int start, len, run, low, high;
    g_autofree char *with = g_strdup (in->text);
    g_autofree char *low_text = NULL;
    g_autofree char *high_text = NULL;

    run = mask_run_of (in, in->point, &start, &len);
    if (run < 0)
        return FALSE;
    with[in->point] = digit;
    low_text = g_strdup (with);
    high_text = g_strdup (with);
    for (int k = in->point + 1; k < start + len; k++)
    {
        low_text[k] = '0';
        high_text[k] = '9';
    }
    low = mask_value (low_text, start, len);
    high = mask_value (high_text, start, len);
    if (low > mask_value (in->most, start, len) || high < mask_value (in->least, start, len))
        return FALSE;
    // The rest of the run comes into bounds with it.
    mask_put (with, start, len, CLAMP (mask_value (with, start, len), mask_value (in->least, start, len),
                                       mask_value (in->most, start, len)));
    with[in->point] = digit;
    g_free (in->text);
    in->text = g_steal_pointer (&with);
    mask_move (in, 1);
    mask_changed (in, run);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

/* The number under the cursor one more or one less, from one end to the other */
static void
mask_step (WMaskInput *in, int step)
{
    int start, len;
    const int run = mask_run_of (in, in->point, &start, &len);
    int value, least, most;

    if (run < 0)
        return;
    value = mask_value (in->text, start, len) + step;
    least = mask_value (in->least, start, len);
    most = mask_value (in->most, start, len);
    in->wrapped = value < least ? -1 : value > most ? 1 : 0;
    mask_put (in->text, start, len, value < least ? most : value > most ? least : value);
    mask_changed (in, run);
    in->wrapped = 0;
}

/* --------------------------------------------------------------------------------------------- */

static cb_ret_t
mask_input_callback (Widget *w, Widget *sender, widget_msg_t msg, int parm, void *data)
{
    WMaskInput *in = MASK_INPUT (w);

    switch (msg)
    {
    case MSG_KEY:
        if (parm >= '0' && parm <= '9')
        {
            if (!mask_type (in, (char) parm))
                tty_beep ();
            return MSG_HANDLED;
        }
        switch (parm)
        {
        case KEY_LEFT:
        case KEY_BACKSPACE:
            mask_move (in, -1);
            break;
        case KEY_RIGHT:
            mask_move (in, 1);
            break;
        case KEY_HOME:
            in->point = -1;
            mask_move (in, 1);
            break;
        case KEY_END:
            in->point = (int) strlen (in->most);
            mask_move (in, -1);
            break;
        case KEY_UP:
            mask_step (in, 1);
            break;
        case KEY_DOWN:
            mask_step (in, -1);
            break;
        default:
            return MSG_NOT_HANDLED;
        }
        widget_draw (w);
        return MSG_HANDLED;

    case MSG_CURSOR:
        widget_gotoyx (w, 0, in->point);
        return MSG_HANDLED;

    case MSG_DRAW:
        tty_setcolor (input_colors[WINPUTC_MAIN]);
        widget_gotoyx (w, 0, 0);
        tty_print_string (in->text);
        return MSG_HANDLED;

    case MSG_DESTROY:
        g_free (in->most);
        g_free (in->least);
        g_free (in->text);
        return MSG_HANDLED;

    default:
        return widget_default_callback (w, sender, msg, parm, data);
    }
}

/* --------------------------------------------------------------------------------------------- */

static void
mask_input_mouse_callback (Widget *w, mouse_msg_t msg, mouse_event_t *event)
{
    WMaskInput *in = MASK_INPUT (w);

    if (msg == MSG_MOUSE_DOWN)
    {
        widget_select (w);
        if (event->x >= 0 && event->x < (int) strlen (in->most))
        {
            in->point = event->x;
            if (!mask_is_place (in, in->point))
                mask_move (in, 1);
        }
        widget_draw (w);
    }
}

/* --------------------------------------------------------------------------------------------- */
/*** public functions ****************************************************************************/
/* --------------------------------------------------------------------------------------------- */

WMaskInput *
mask_input_new (int y, int x, const char *most, const char *least, const char *text)
{
    WRect r = { y, x, 1, (int) strlen (most) };
    WMaskInput *in = g_new0 (WMaskInput, 1);
    Widget *w = WIDGET (in);

    in->most = g_strdup (most);
    in->least = g_strdup (most);
    for (char *p = in->least; *p != '\0'; p++)
        if (g_ascii_isdigit (*p))
            *p = '0';
    if (least != NULL && strlen (least) == strlen (most))
        memcpy (in->least, least, strlen (least));
    in->text = g_strdup (in->least);
    in->point = -1;
    mask_move (in, 1);
    widget_init (w, &r, mask_input_callback, mask_input_mouse_callback);
    w->options |= WOP_SELECTABLE | WOP_WANT_CURSOR;
    if (text != NULL)
        mask_input_set_text (in, text);
    return in;
}

/* --------------------------------------------------------------------------------------------- */

/* Only one of the same form; each number into its bounds */
void
mask_input_set_text (WMaskInput *in, const char *text)
{
    int start, len;

    if (text == NULL || strlen (text) != strlen (in->most))
        return;
    for (int k = 0; in->most[k] != '\0'; k++)
        if (mask_is_place (in, k) != g_ascii_isdigit (text[k]))
            return;
    memcpy (in->text, text, strlen (text));
    for (int run = 0; mask_run (in, run, &start, &len); run++)
        mask_put (in->text, start, len,
                  CLAMP (mask_value (in->text, start, len), mask_value (in->least, start, len),
                         mask_value (in->most, start, len)));
    widget_draw (WIDGET (in));
}

/* --------------------------------------------------------------------------------------------- */

const char *
mask_input_get_text (const WMaskInput *in)
{
    return in->text;
}

/* --------------------------------------------------------------------------------------------- */

int
mask_input_get_number (const WMaskInput *in, int run)
{
    int start, len;

    return mask_run (in, run, &start, &len) ? mask_value (in->text, start, len) : 0;
}

/* --------------------------------------------------------------------------------------------- */

void
mask_input_set_number (WMaskInput *in, int run, int value)
{
    int start, len;

    if (!mask_run (in, run, &start, &len))
        return;
    mask_put (in->text, start, len,
              CLAMP (value, mask_value (in->least, start, len), mask_value (in->most, start, len)));
    widget_draw (WIDGET (in));
}
