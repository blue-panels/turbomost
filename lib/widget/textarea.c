/*
   A field of several lines.

   Copyright (C) 2026
   Free Software Foundation, Inc.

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

/** \file textarea.c
 *  \brief Source: WTextArea widget
 *
 *  What WInput is to a line, this is to a text: a field of several lines that
 *  types, splits and joins them.  It is a field, not an editor: no marking, no
 *  search, no undo.  Enough for a script somebody writes in a dialog.
 */

#include <config.h>

#include <string.h>

#include "lib/global.h"

#include "lib/tty/tty.h"
#include "lib/event.h"
#include "lib/tty/key.h"
#include "lib/skin.h"
#include "lib/strutil.h"
#include "lib/util.h"
#include "lib/widget.h"
#include "lib/widget/scrollbar.h"

/*** file scope functions ************************************************************************/
/* --------------------------------------------------------------------------------------------- */

static char *
textarea_line (const WTextArea *area, int line)
{
    if (line < 0 || line >= (int) area->lines->len)
        return NULL;

    return g_ptr_array_index (area->lines, line);
}

/* --------------------------------------------------------------------------------------------- */

static char *
textarea_current_line (const WTextArea *area)
{
    return textarea_line (area, area->line);
}

/* --------------------------------------------------------------------------------------------- */

typedef struct
{
    int line;
    int first;
    int last;
} textarea_row_t;

/* --------------------------------------------------------------------------------------------- */

static int
textarea_offset (const char *text, int point)
{
    if (point <= 0)
        return 0;

    return str_offset_to_pos (text, (size_t) point);
}

/* --------------------------------------------------------------------------------------------- */

static void
textarea_replace_line (WTextArea *area, int line, char *text)
{
    g_free (g_ptr_array_index (area->lines, line));
    g_ptr_array_index (area->lines, line) = text;
}

/* --------------------------------------------------------------------------------------------- */

static int
textarea_cells (const char *p, int count)
{
    int cells = 0;

    for (; count > 0; count--, p = g_utf8_next_char (p))
        cells += str_term_char_width (p);
    return cells;
}

/* --------------------------------------------------------------------------------------------- */

/** Map logical lines to screen rows without changing the message. */
static void
textarea_wrap (WTextArea *area, int width)
{
    int i;

    g_array_set_size (area->rows, 0);

    for (i = 0; i < (int) area->lines->len; i++)
    {
        const char *line = textarea_line (area, i);
        const char *p;
        textarea_row_t row = { i, 0, 0 };
        int cells = 0;

        for (p = line; *p != '\0'; p = g_utf8_next_char (p))
        {
            const int char_width = str_term_char_width (p);

            if (cells + char_width > width && row.last > row.first)
            {
                g_array_append_val (area->rows, row);
                row.first = row.last;
                cells = 0;
            }
            cells += char_width;
            row.last++;
        }
        g_array_append_val (area->rows, row);
        // Leave a cell for the caret after a line that fills the last row.
        if (cells >= width)
        {
            row.first = row.last;
            g_array_append_val (area->rows, row);
        }
    }

}

static void
textarea_adjust (WTextArea *area)
{
    const WRect *rect = &WIDGET (area)->rect;
    int width = MAX (1, rect->cols);
    int i;

    area->line = CLAMP (area->line, 0, (int) area->lines->len - 1);
    area->point = CLAMP (area->point, 0, str_length (textarea_current_line (area)));
    textarea_wrap (area, width);
    area->full_rows = (int) area->rows->len;
    if (area->scrollbar != NULL && width > 1 && rect->lines >= 4
        && area->rows->len > (guint) rect->lines)
        textarea_wrap (area, --width);
    area->content_width = width;

    for (i = 0; i < (int) area->rows->len; i++)
    {
        textarea_row_t row = g_array_index (area->rows, textarea_row_t, i);

        if (row.line == area->line && row.first <= area->point && area->point <= row.last)
        {
            const char *line = textarea_current_line (area);

            area->cursor_row = i;
            area->cursor_col = MIN (width - 1,
                                    textarea_cells (line + textarea_offset (line, row.first),
                                                    area->point - row.first));
        }
    }

    area->top = MIN (area->top, MAX (0, (int) area->rows->len - rect->lines));
    area->top = CLAMP (area->top, MAX (0, area->cursor_row - rect->lines + 1), area->cursor_row);
}

/* --------------------------------------------------------------------------------------------- */

static void
textarea_move_to_cell (WTextArea *area, int y, int x)
{
    const int index = CLAMP (y, 0, (int) area->rows->len - 1);
    const textarea_row_t row = g_array_index (area->rows, textarea_row_t, index);
    const char *line = textarea_line (area, row.line);
    const char *p = line + textarea_offset (line, row.first);
    int point;
    int cells = 0;

    for (point = row.first; point < row.last; point++, p = g_utf8_next_char (p))
    {
        cells += str_term_char_width (p);
        if (cells > x)
            break;
    }
    // A soft wrap boundary belongs to the next row.
    if (point == row.last && point > row.first && index + 1 < (int) area->rows->len
        && g_array_index (area->rows, textarea_row_t, index + 1).line == row.line)
        point--;

    area->line = row.line;
    area->point = point;
}

/* --------------------------------------------------------------------------------------------- */

/* Buffer terminal input until a complete multibyte character arrives. */
static void
textarea_insert_char (WTextArea *area, int byte)
{
    char *line;
    char *result;
    int offset;
    int valid;

    if (area->charpoint >= MB_LEN_MAX)
        area->charpoint = 0;

    area->charbuf[area->charpoint] = (char) byte;
    area->charpoint++;

    valid = str_is_valid_char (area->charbuf, area->charpoint);
    if (valid < 0)
    {
        // -2 is a character that has not arrived whole yet; anything else broke
        if (valid != -2)
            area->charpoint = 0;
        return;
    }

    line = textarea_current_line (area);
    if (line == NULL)
    {
        area->charpoint = 0;
        return;
    }

    offset = textarea_offset (line, area->point);
    result = g_strdup_printf ("%.*s%.*s%s", offset, line, (int) area->charpoint, area->charbuf,
                              line + offset);
    textarea_replace_line (area, area->line, result);
    area->point++;
    area->charpoint = 0;
}

/* --------------------------------------------------------------------------------------------- */

static void
textarea_split_line (WTextArea *area)
{
    char *line;
    int offset;

    line = textarea_current_line (area);
    if (line == NULL)
        return;

    offset = textarea_offset (line, area->point);

    g_ptr_array_insert (area->lines, area->line + 1, g_strdup (line + offset));
    textarea_replace_line (area, area->line, g_strndup (line, (gsize) offset));

    area->line++;
    area->point = 0;
}

/* --------------------------------------------------------------------------------------------- */

static void
textarea_join_line (WTextArea *area, int line)
{
    char *first, *second, *result;

    first = textarea_line (area, line);
    second = textarea_line (area, line + 1);
    if (first == NULL || second == NULL)
        return;

    result = g_strconcat (first, second, (char *) NULL);
    textarea_replace_line (area, line, result);
    g_ptr_array_remove_index (area->lines, line + 1);
}

/* --------------------------------------------------------------------------------------------- */

static void
textarea_delete_char (WTextArea *area)
{
    char *line;
    int offset, next;
    char *result;

    line = textarea_current_line (area);
    if (line == NULL)
        return;

    if (area->point >= str_length (line))
    {
        textarea_join_line (area, area->line);
        return;
    }

    offset = textarea_offset (line, area->point);
    next = textarea_offset (line, area->point + 1);
    result = g_strdup_printf ("%.*s%s", offset, line, line + next);
    textarea_replace_line (area, area->line, result);
}

/* --------------------------------------------------------------------------------------------- */

static void
textarea_backspace (WTextArea *area)
{
    if (area->point > 0)
    {
        area->point--;
        textarea_delete_char (area);
        return;
    }

    if (area->line > 0)
    {
        const char *previous;

        previous = textarea_line (area, area->line - 1);
        area->line--;
        area->point = previous == NULL ? 0 : str_length (previous);
        textarea_join_line (area, area->line);
    }
}

/* --------------------------------------------------------------------------------------------- */

/* Return selection endpoints in document order. */
static gboolean
textarea_marked_range (const WTextArea *area, int *from_line, int *from_point, int *to_line,
                       int *to_point)
{
    if (area->mark_line < 0)
        return FALSE;

    if (area->mark_line == area->line && area->mark_point == area->point)
        return FALSE;

    if (area->mark_line < area->line
        || (area->mark_line == area->line && area->mark_point < area->point))
    {
        *from_line = area->mark_line;
        *from_point = area->mark_point;
        *to_line = area->line;
        *to_point = area->point;
    }
    else
    {
        *from_line = area->line;
        *from_point = area->point;
        *to_line = area->mark_line;
        *to_point = area->mark_point;
    }

    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
textarea_marked_row (const WTextArea *area, int row, int *from, int *to)
{
    int fl, fp, tl, tp;
    const char *line;
    int length;

    if (!textarea_marked_range (area, &fl, &fp, &tl, &tp))
        return FALSE;

    if (row < fl || row > tl)
        return FALSE;

    line = textarea_line (area, row);
    length = line == NULL ? 0 : str_length (line);

    *from = row == fl ? fp : 0;
    *to = row == tl ? tp : length;

    return *to > *from;
}

/* --------------------------------------------------------------------------------------------- */

static void
textarea_paste (WTextArea *area, const char *text)
{
    char *valid = g_utf8_make_valid (text, -1);
    GString *clean = g_string_new (NULL);
    const char *p;
    char **lines;
    const char *line;
    int offset;
    char *tail;
    guint i;

    for (p = valid; *p != '\0'; p = g_utf8_next_char (p))
    {
        const gunichar ch = g_utf8_get_char (p);

        if (ch == '\n' || (ch == '\r' && p[1] != '\n'))
            g_string_append_c (clean, '\n');
        else if (ch == '\t')
            g_string_append (clean, "    ");
        else if (!g_unichar_iscntrl (ch))
            g_string_append_unichar (clean, ch);
    }
    g_free (valid);
    if (clean->len == 0)
    {
        g_string_free (clean, TRUE);
        return;
    }

    textarea_delete_marked (area);
    line = textarea_current_line (area);
    offset = textarea_offset (line, area->point);
    tail = g_strdup (line + offset);
    lines = g_strsplit (clean->str, "\n", -1);
    textarea_replace_line (area, area->line, g_strdup_printf ("%.*s%s", offset, line, lines[0]));
    area->point += str_length (lines[0]);
    for (i = 1; lines[i] != NULL; i++)
    {
        g_ptr_array_insert (area->lines, ++area->line, g_strdup (lines[i]));
        area->point = str_length (lines[i]);
    }
    textarea_replace_line (area, area->line,
                           g_strconcat (textarea_current_line (area), tail, (char *) NULL));
    area->charpoint = 0;
    g_free (tail);
    g_strfreev (lines);
    g_string_free (clean, TRUE);
}

/* --------------------------------------------------------------------------------------------- */

char *
textarea_get_before_point (const WTextArea *area)
{
    const char *line = textarea_current_line (area);

    return line == NULL ? g_strdup ("") : g_strndup (line, (gsize) textarea_offset (line, area->point));
}

/* --------------------------------------------------------------------------------------------- */

/** Take the marked text through the clipboard file, the way an input line does. */
static void
textarea_copy_to_clip (WTextArea *area)
{
    char *text;

    text = textarea_get_marked (area);
    if (text == NULL)
        return;

    mc_event_raise (MCEVENT_GROUP_CORE, "clipboard_text_to_file", text);
    mc_event_raise (MCEVENT_GROUP_CORE, "clipboard_file_to_ext_clip", NULL);
    g_free (text);
}

/* --------------------------------------------------------------------------------------------- */

static void
textarea_paste_from_clip (WTextArea *area)
{
    char *text = NULL;
    ev_clipboard_text_from_file_t event_data = { NULL, FALSE, 0 };

    mc_event_raise (MCEVENT_GROUP_CORE, "clipboard_file_from_ext_clip", NULL);

    event_data.text = &text;
    mc_event_raise (MCEVENT_GROUP_CORE, "clipboard_text_from_file", &event_data);

    if (event_data.ret && text != NULL)
        textarea_paste (area, text);

    g_free (text);
}

/* --------------------------------------------------------------------------------------------- */

/* Whether a character is of a word, as Ctrl and the arrows go by words */
static gboolean
textarea_word_char (const char *p)
{
    const gunichar c = g_utf8_get_char (p);

    return g_unichar_isalnum (c) || c == '_';
}

/* --------------------------------------------------------------------------------------------- */

/* To the start of the word before the cursor, or of the one after it; across lines */
static void
textarea_move_word (WTextArea *area, gboolean forward)
{
    const char *line = textarea_current_line (area);
    int length = line == NULL ? 0 : (int) str_length (line);

    if (forward && area->point >= length && area->line + 1 < (int) area->lines->len)
    {
        area->line++;
        area->point = 0;
        line = textarea_current_line (area);
        length = line == NULL ? 0 : (int) str_length (line);
    }
    else if (!forward && area->point == 0 && area->line > 0)
    {
        area->line--;
        line = textarea_current_line (area);
        area->point = length = line == NULL ? 0 : (int) str_length (line);
    }
    if (line == NULL)
        return;
#define TEXTAREA_CHAR_AT(n) (line + textarea_offset (line, (n)))
    if (forward)
    {
        // Past the word the cursor is in, then past what is between words
        while (area->point < length && textarea_word_char (TEXTAREA_CHAR_AT (area->point)))
            area->point++;
        while (area->point < length && !textarea_word_char (TEXTAREA_CHAR_AT (area->point)))
            area->point++;
    }
    else
    {
        while (area->point > 0 && !textarea_word_char (TEXTAREA_CHAR_AT (area->point - 1)))
            area->point--;
        while (area->point > 0 && textarea_word_char (TEXTAREA_CHAR_AT (area->point - 1)))
            area->point--;
    }
#undef TEXTAREA_CHAR_AT
}

/* --------------------------------------------------------------------------------------------- */

static cb_ret_t
textarea_key (WTextArea *area, int key)
{
    Widget *w = WIDGET (area);
    const char *line;

    // Match single-line input selection semantics.
    if ((key & KEY_M_SHIFT) != 0)
    {
        int plain = key & ~KEY_M_SHIFT;

        switch (plain)
        {
        case KEY_M_CTRL | KEY_LEFT:
        case KEY_M_CTRL | KEY_RIGHT:
        case KEY_LEFT:
        case KEY_RIGHT:
        case KEY_UP:
        case KEY_DOWN:
        case KEY_HOME:
        case KEY_END:
        case KEY_PPAGE:
        case KEY_NPAGE:
            if (area->mark_line < 0)
                textarea_mark (area, TRUE);
            key = plain;
            break;
        default:
            break;
        }
    }
    else if (key == KEY_LEFT || key == KEY_RIGHT || key == KEY_UP || key == KEY_DOWN
             || key == KEY_HOME || key == KEY_END || key == KEY_A1 || key == KEY_C1
             || key == KEY_PPAGE || key == KEY_NPAGE || key == XCTRL ('n') || key == XCTRL ('p')
             || key == XCTRL ('e') || key == (KEY_M_CTRL | KEY_LEFT) || key == (KEY_M_CTRL | KEY_RIGHT))
        area->mark_line = -1;

    // a text to be read: what would change it is not its key, a letter may be a hotkey
    if (area->read_only)
        switch (key)
        {
        case KEY_M_SHIFT | KEY_IC:
        case KEY_M_SHIFT | KEY_DC:
        case KEY_BACKSPACE:
        case KEY_DC:
        case '\n':
        case '\r':
        case KEY_ENTER:
            return MSG_NOT_HANDLED;
        default:
            if (key >= 32 && key <= 255)
                return MSG_NOT_HANDLED;
            break;
        }

    switch (key)
    {
    case KEY_M_CTRL | KEY_IC:  // Ctrl-Insert: copy
        textarea_copy_to_clip (area);
        // the text is taken; keeping it marked would only ask to be typed over
        area->mark_line = -1;
        return MSG_HANDLED;

    case KEY_M_SHIFT | KEY_IC:  // Shift-Insert: paste
        textarea_paste_from_clip (area);
        return MSG_HANDLED;

    case KEY_M_SHIFT | KEY_DC:  // Shift-Delete: cut
        textarea_copy_to_clip (area);
        textarea_delete_marked (area);
        return MSG_HANDLED;

    default:
        break;
    }

    switch (key)
    {
    case KEY_LEFT:
        if (area->point > 0)
            area->point--;
        else if (area->line > 0)
        {
            area->line--;
            line = textarea_current_line (area);
            area->point = line == NULL ? 0 : str_length (line);
        }
        return MSG_HANDLED;

    case KEY_RIGHT:
        line = textarea_current_line (area);
        if (line != NULL && area->point < str_length (line))
            area->point++;
        else if (area->line + 1 < (int) area->lines->len)
        {
            area->line++;
            area->point = 0;
        }
        return MSG_HANDLED;

    case XCTRL ('p'):
    case KEY_UP:
        // Consume movement at boundaries to keep focus in the text area.
        textarea_move_to_cell (area, area->cursor_row - 1, area->cursor_col);
        return MSG_HANDLED;

    case XCTRL ('n'):
    case KEY_DOWN:
        textarea_move_to_cell (area, area->cursor_row + 1, area->cursor_col);
        return MSG_HANDLED;

    case KEY_M_CTRL | KEY_LEFT:
    case KEY_M_CTRL | KEY_RIGHT:
        textarea_move_word (area, key == (KEY_M_CTRL | KEY_RIGHT));
        return MSG_HANDLED;

    case XCTRL ('a'):
        // All the text marked, as in the fields of other programs
        area->mark_line = 0;
        area->mark_point = 0;
        area->line = (int) area->lines->len - 1;
        line = textarea_current_line (area);
        area->point = line == NULL ? 0 : (int) str_length (line);
        return MSG_HANDLED;

    case KEY_HOME:
    case KEY_A1:
        area->point = 0;
        return MSG_HANDLED;

    case XCTRL ('e'):
    case KEY_END:
    case KEY_C1:
        line = textarea_current_line (area);
        area->point = line == NULL ? 0 : str_length (line);
        return MSG_HANDLED;

    case KEY_PPAGE:
        textarea_move_to_cell (area, area->cursor_row - w->rect.lines, area->cursor_col);
        return MSG_HANDLED;

    case KEY_NPAGE:
        textarea_move_to_cell (area, area->cursor_row + w->rect.lines, area->cursor_col);
        return MSG_HANDLED;

    case KEY_BACKSPACE:
        if (area->mark_line >= 0)
            textarea_delete_marked (area);
        else
            textarea_backspace (area);
        return MSG_HANDLED;

    case KEY_DC:
        if (area->mark_line >= 0)
            textarea_delete_marked (area);
        else
            textarea_delete_char (area);
        return MSG_HANDLED;

    case '\n':
    case '\r':
    case KEY_ENTER:
        // Delete the selection before inserting text because insertion can move its endpoints.
        textarea_delete_marked (area);
        textarea_split_line (area);
        return MSG_HANDLED;

    default:
        break;
    }

    // Defer validation until the full multibyte character arrives.
    if (key < 32 || key > 255)
        return MSG_NOT_HANDLED;

    textarea_delete_marked (area);
    textarea_insert_char (area, key);

    return MSG_HANDLED;
}

/* --------------------------------------------------------------------------------------------- */

static void
textarea_draw (WTextArea *area)
{
    Widget *w = WIDGET (area);
    gboolean focused;
    const int width = area->content_width;
    int i;

    focused = widget_get_state (w, WST_FOCUSED);
    tty_setcolor (focused ? area->focused_color : area->quiet_color);

    if (area->placeholder != NULL && area->lines->len == 1
        && *(const char *) g_ptr_array_index (area->lines, 0) == '\0')
    {
        const char *p = area->placeholder;

        for (i = 0; i < w->rect.lines; i++)
            tty_draw_hline (w->rect.y + i, w->rect.x, ' ', w->rect.cols);
        tty_setcolor (area->quiet_color);
        for (i = 0; i < w->rect.lines && p != NULL; i++)
        {
            const char *end = strchr (p, '\n');
            char *row = g_strndup (p, end != NULL ? (gsize) (end - p) : strlen (p));

            widget_gotoyx (w, i, 0);
            tty_print_string (str_fit_to_term (row, w->rect.cols, J_LEFT));
            g_free (row);
            p = end != NULL ? end + 1 : NULL;
        }
        return;
    }

    for (i = 0; i < w->rect.lines; i++)
    {
        const int index = area->top + i;
        textarea_row_t row;
        const char *line;
        const char *from;
        char *part;
        int mark_from, mark_to;

        tty_draw_hline (w->rect.y + i, w->rect.x, ' ', w->rect.cols);
        if (index >= (int) area->rows->len)
            continue;

        row = g_array_index (area->rows, textarea_row_t, index);
        line = textarea_line (area, row.line);
        from = line + textarea_offset (line, row.first);
        part = g_strndup (from, (gsize) textarea_offset (from, row.last - row.first));
        widget_gotoyx (w, i, 0);
        tty_print_string (str_fit_to_term (part, width, J_LEFT));
        g_free (part);

        if (textarea_marked_row (area, row.line, &mark_from, &mark_to))
        {
            const int start = MAX (mark_from, row.first);
            const int end = MIN (mark_to, row.last);

            if (end > start)
            {
                const char *marked = line + textarea_offset (line, start);
                const int x = textarea_cells (from, start - row.first);

                part = g_strndup (marked, (gsize) textarea_offset (marked, end - start));
                tty_setcolor (input_colors[WINPUTC_MARK]);
                widget_gotoyx (w, i, x);
                if (textarea_cells (marked, end - start) <= width - x)
                    tty_print_string (part);
                tty_setcolor (focused ? area->focused_color : area->quiet_color);
                g_free (part);
            }
        }
    }
    if (area->scrollbar != NULL && width < w->rect.cols)
    {
        const WRect bar = { w->rect.y, w->rect.x + width, w->rect.lines, 1 };

        scrollbar_show (area->scrollbar, &bar, area->rows->len, w->rect.lines, area->top,
                        EDITOR_FRAME_ACTIVE_COLOR);
    }

}

/* --------------------------------------------------------------------------------------------- */

static void
textarea_redraw_edit (WTextArea *area, int previous_rows)
{
    Widget *w = WIDGET (area);

    textarea_adjust (area);
    widget_draw (w);
    if (w->owner != NULL && area->full_rows != previous_rows)
        send_message (w->owner, w, MSG_NOTIFY, 0, NULL);
}

/* --------------------------------------------------------------------------------------------- */

void
textarea_replace_before_point (WTextArea *area, int count, const char *text)
{
    const int rows = area->full_rows;

    if (area->read_only)
        return;
    // The word is replaced; what is marked stays, unmarked.
    area->mark_line = -1;
    area->mark_point = 0;
    for (int i = 0; i < count && area->point > 0; i++)
        textarea_backspace (area);
    textarea_paste (area, text);
    // As typing does: the composer grows with a line wrapped.
    textarea_redraw_edit (area, rows);
}

/* --------------------------------------------------------------------------------------------- */

static cb_ret_t
textarea_callback (Widget *w, Widget *sender, widget_msg_t msg, int parm, void *data)
{
    WTextArea *area = TEXTAREA (w);

    switch (msg)
    {
    case MSG_KEY:
    {
        cb_ret_t ret;
        const int previous_rows = area->full_rows;

        ret = textarea_key (area, parm);
        if (ret == MSG_HANDLED)
            textarea_redraw_edit (area, previous_rows);
        return ret;
    }

    case MSG_PASTE:
        if (!area->read_only)
        {
            const int previous_rows = area->full_rows;

            textarea_paste (area, ((const GString *) data)->str);
            textarea_redraw_edit (area, previous_rows);
        }
        return MSG_HANDLED;

    case MSG_NOTIFY:
        if (area->scrollbar != NULL && sender == WIDGET (area->scrollbar))
        {
            const int offset = CLAMP (area->cursor_row - area->top, 0, w->rect.lines - 1);

            area->top = (int) scrollbar_get_pos (area->scrollbar);
            textarea_move_to_cell (area, area->top + offset, area->cursor_col);
            textarea_adjust (area);
            widget_draw (w);
            return MSG_HANDLED;
        }
        return MSG_NOT_HANDLED;

    case MSG_CURSOR:
        widget_gotoyx (w, area->cursor_row - area->top, area->cursor_col);
        return MSG_HANDLED;

    case MSG_DRAW:
        textarea_draw (area);
        return MSG_HANDLED;

    case MSG_RESIZE:
        w->rect = *(WRect *) data;
        textarea_adjust (area);
        return MSG_HANDLED;

    case MSG_DESTROY:
        g_ptr_array_free (area->lines, TRUE);
        g_array_free (area->rows, TRUE);
        g_free (area->placeholder);
        if (area->scrollbar != NULL)
            widget_destroy (WIDGET (area->scrollbar));
        return MSG_HANDLED;

    default:
        return widget_default_callback (w, sender, msg, parm, data);
    }
}

/* --------------------------------------------------------------------------------------------- */

static void
textarea_mouse_callback (Widget *w, mouse_msg_t msg, mouse_event_t *event)
{
    WTextArea *area = TEXTAREA (w);

    if (msg == MSG_MOUSE_DOWN && event->x == area->content_width && area->scrollbar != NULL
        && area->content_width < w->rect.cols && (event->buttons & GPM_B_LEFT) != 0)
    {
        area->scrollbar_pressed = TRUE;
        scrollbar_mouse (area->scrollbar, msg, event->y);
        return;
    }
    if (area->scrollbar_pressed && (msg == MSG_MOUSE_DRAG || msg == MSG_MOUSE_UP))
    {
        scrollbar_mouse (area->scrollbar, msg, event->y);
        if (msg == MSG_MOUSE_UP)
            area->scrollbar_pressed = FALSE;
        return;
    }

    switch (msg)
    {
    case MSG_MOUSE_DOWN:
        widget_select (w);
        textarea_move_to_cell (area, area->top + event->y, event->x);
        textarea_adjust (area);
        textarea_mark (area, TRUE);  // a drag from here marks
        widget_draw (w);
        break;

    case MSG_MOUSE_CLICK:
        if (area->line == area->mark_line && area->point == area->mark_point)
            textarea_mark (area, FALSE);
        break;

    case MSG_MOUSE_DRAG:
        textarea_move_to_cell (area, area->top + event->y, event->x);
        textarea_adjust (area);
        widget_draw (w);
        break;

    case MSG_MOUSE_SCROLL_UP:
        textarea_move_to_cell (area, area->cursor_row - 1, area->cursor_col);
        textarea_adjust (area);
        widget_draw (w);
        break;

    case MSG_MOUSE_SCROLL_DOWN:
        textarea_move_to_cell (area, area->cursor_row + 1, area->cursor_col);
        textarea_adjust (area);
        widget_draw (w);
        break;

    default:
        break;
    }
}

/* --------------------------------------------------------------------------------------------- */
/*** public functions ****************************************************************************/
/* --------------------------------------------------------------------------------------------- */

WTextArea *
textarea_new (int y, int x, int lines, int cols, const char *text)
{
    WRect r = { y, x, lines, cols };
    WTextArea *area;
    Widget *w;

    area = g_new0 (WTextArea, 1);
    w = WIDGET (area);
    widget_init (w, &r, textarea_callback, textarea_mouse_callback);
    // WOP_IS_INPUT: a letter typed here is a letter, not the hotkey of a button
    w->options |= WOP_SELECTABLE | WOP_WANT_CURSOR | WOP_IS_INPUT;
    w->keymap = NULL;

    area->focused_color = CORE_INPUT_COLOR;
    area->quiet_color = CORE_INPUT_UNCHANGED_COLOR;
    area->lines = g_ptr_array_new_with_free_func (g_free);
    area->rows = g_array_new (FALSE, FALSE, sizeof (textarea_row_t));
    textarea_set_text (area, text);

    return area;
}

/* --------------------------------------------------------------------------------------------- */

void
textarea_enable_scrollbar (WTextArea *area)
{
    if (area->scrollbar == NULL)
    {
        area->scrollbar = scrollbar_new (0, 0, 1, SCROLLBAR_VERTICAL);
        scrollbar_set_client (area->scrollbar, WIDGET (area));
        textarea_adjust (area);
    }
}

/* --------------------------------------------------------------------------------------------- */

int
textarea_visual_lines (const WTextArea *area)
{
    return area->full_rows;
}

/* --------------------------------------------------------------------------------------------- */

void
textarea_set_colors (WTextArea *area, int focused, int quiet)
{
    area->focused_color = focused;
    area->quiet_color = quiet;
    widget_draw (WIDGET (area));
}

/* --------------------------------------------------------------------------------------------- */

void
textarea_set_placeholder (WTextArea *area, const char *text)
{
    g_free (area->placeholder);
    area->placeholder = g_strdup (text);
}

/* --------------------------------------------------------------------------------------------- */

/* Read-only text still supports selection and copying. Letter keys can activate dialog hotkeys. */
void
textarea_set_read_only (WTextArea *area, gboolean read_only)
{
    area->read_only = read_only;
    widget_set_options (WIDGET (area), WOP_IS_INPUT, !read_only);
}

/* --------------------------------------------------------------------------------------------- */

void
textarea_mark (WTextArea *area, gboolean on)
{
    area->mark_line = on ? area->line : -1;
    area->mark_point = on ? area->point : 0;
}

/* --------------------------------------------------------------------------------------------- */

char *
textarea_get_marked (const WTextArea *area)
{
    int fl, fp, tl, tp;
    GString *text;
    int i;

    if (!textarea_marked_range (area, &fl, &fp, &tl, &tp))
        return NULL;

    text = g_string_new ("");

    for (i = fl; i <= tl; i++)
    {
        const char *line;
        int from, to;

        line = textarea_line (area, i);
        if (line == NULL)
            break;

        from = i == fl ? textarea_offset (line, fp) : 0;
        to = i == tl ? textarea_offset (line, tp) : (int) strlen (line);

        if (i != fl)
            g_string_append_c (text, '\n');
        g_string_append_len (text, line + from, to - from);
    }

    return g_string_free (text, FALSE);
}

/* --------------------------------------------------------------------------------------------- */

void
textarea_delete_marked (WTextArea *area)
{
    int fl, fp, tl, tp;
    const char *first, *last;
    char *result;

    if (!textarea_marked_range (area, &fl, &fp, &tl, &tp))
    {
        area->mark_line = -1;
        return;
    }

    first = textarea_line (area, fl);
    last = textarea_line (area, tl);

    if (first != NULL && last != NULL)
    {
        result = g_strdup_printf ("%.*s%s", textarea_offset (first, fp), first,
                                  last + textarea_offset (last, tp));
        textarea_replace_line (area, fl, result);

        while (tl > fl)
        {
            g_ptr_array_remove_index (area->lines, fl + 1);
            tl--;
        }
    }

    area->line = fl;
    area->point = fp;
    area->mark_line = -1;
}

/* --------------------------------------------------------------------------------------------- */

void
textarea_move_end (WTextArea *area)
{
    area->line = (int) area->lines->len - 1;
    area->point = str_length (textarea_current_line (area));
    textarea_adjust (area);
}

/* --------------------------------------------------------------------------------------------- */

void
textarea_set_text (WTextArea *area, const char *text)
{
    gchar **lines;
    guint i;

    g_ptr_array_set_size (area->lines, 0);

    lines = g_strsplit (text != NULL ? text : "", "\n", -1);
    for (i = 0; lines[i] != NULL; i++)
        g_ptr_array_add (area->lines, g_strdup (lines[i]));
    g_strfreev (lines);

    if (area->lines->len == 0)
        g_ptr_array_add (area->lines, g_strdup (""));

    area->line = 0;
    area->point = 0;
    area->top = 0;
    area->charpoint = 0;
    area->mark_line = -1;
    area->mark_point = 0;
    textarea_adjust (area);
}

/* --------------------------------------------------------------------------------------------- */

char *
textarea_get_text (const WTextArea *area)
{
    GString *text;
    guint i;

    text = g_string_new ("");

    for (i = 0; i < area->lines->len; i++)
    {
        if (i != 0)
            g_string_append_c (text, '\n');
        g_string_append (text, (const char *) g_ptr_array_index (area->lines, i));
    }

    return g_string_free (text, FALSE);
}

/* --------------------------------------------------------------------------------------------- */
