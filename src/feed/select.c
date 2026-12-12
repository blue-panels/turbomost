/* turbomost: the text of the feed selected with the mouse, as in an editor. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "src/feed/private.h"

/* --------------------------------------------------------------------------------------------- */

/* What a row shows as text, and the column where that begins */
static char *
feed_row_line (const WFeed *f, const row_t *row, int *x)
{
    const int cols = CONST_WIDGET (f)->rect.cols;

    *x = 1;
    switch (row->kind)
    {
    case ROW_NEW:
        *x = MAX (1, (cols - str_term_width1 (row->text) - 2) / 2) + 1;
        return g_strdup (row->text);
    case ROW_DAY:
        *x = MAX (1, (cols - 12) / 2);
        return g_strdup (row->text);
    case ROW_HEAD:
        return cols > 9 ? g_strconcat (row->text, "  ", row->time, (char *) NULL) : g_strdup (row->text);
    case ROW_TEXT:
        *x = feed_row_x (row, cols);
        return g_strdup (row->text);
    case ROW_BLANK:
    default:
        return g_strdup ("");
    }
}

/* --------------------------------------------------------------------------------------------- */

int
feed_row_end (const WFeed *f, const row_t *row)
{
    int x;
    g_autofree char *line = feed_row_line (f, row, &x);

    return x + str_term_width1 (line);
}

/* --------------------------------------------------------------------------------------------- */

/* The buttons of the replies and of the lines not shown are no text. */
static gboolean
feed_row_is_button (const row_t *row)
{
    return row->quick
        || (row->styles != NULL && row->styles[0] == FEED_REPLY)
        || (row->links != NULL && row->links->len != 0
            && g_str_has_prefix (g_array_index (row->links, feed_link_t, 0).target, FEED_MORE_PREFIX));
}

/* --------------------------------------------------------------------------------------------- */

feed_point_t
feed_point_at (const WFeed *f, int x, int y)
{
    feed_point_t point = { 0, 0 };
    const int len = (int) f->rows->len;
    const int index = f->top + y;
    const row_t *row;
    g_autofree char *line = NULL;
    const char *p;
    int cell;

    if (len == 0)
        return point;
    point.row = CLAMP (index, 0, len - 1);
    row = g_ptr_array_index (f->rows, point.row);
    line = feed_row_line (f, row, &cell);
    // Above the rows is the beginning of the first, below them the end of the last.
    if (index >= len)
    {
        point.offset = (int) strlen (line);
        return point;
    }
    if (index < 0)
        return point;
    for (p = line; *p != '\0' && x >= cell + str_term_char_width (p); p = g_utf8_next_char (p))
        cell += str_term_char_width (p);
    point.offset = (int) (p - line);
    return point;
}

/* --------------------------------------------------------------------------------------------- */

/* The ends of the selection in order, the last one past its character; FALSE for none */
static gboolean
feed_drag_range (const WFeed *f, feed_point_t *from, feed_point_t *to)
{
    const feed_point_t *a = &f->drag_from;
    const feed_point_t *b = &f->drag_to;
    const gboolean forward = a->row < b->row || (a->row == b->row && a->offset <= b->offset);
    g_autofree char *line = NULL;
    int x;

    if (!f->dragged || f->rows->len == 0 || MAX (a->row, b->row) >= (int) f->rows->len)
        return FALSE;
    *from = forward ? *a : *b;
    *to = forward ? *b : *a;
    line = feed_row_line (f, g_ptr_array_index (f->rows, to->row), &x);
    if (to->offset < (int) strlen (line))
        to->offset = (int) (g_utf8_next_char (line + to->offset) - line);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

/* The bytes of a row in the selection */
static gboolean
feed_row_range (const feed_point_t *from, const feed_point_t *to, int index, const char *line,
                int *first, int *end)
{
    const int len = (int) strlen (line);

    if (index < from->row || index > to->row)
        return FALSE;
    *first = index == from->row ? MIN (from->offset, len) : 0;
    *end = index == to->row ? MIN (to->offset, len) : len;
    return *first < *end;
}

/* --------------------------------------------------------------------------------------------- */

void
feed_draw_drag (const WFeed *f, const row_t *row, int index, int y)
{
    const int cols = CONST_WIDGET (f)->rect.cols;
    feed_point_t from, to;
    g_autofree char *line = NULL;
    g_autofree char *before = NULL;
    g_autofree char *part = NULL;
    int x, first, end;

    if (!feed_drag_range (f, &from, &to) || feed_row_is_button (row))
        return;
    line = feed_row_line (f, row, &x);
    if (!feed_row_range (&from, &to, index, line, &first, &end))
        return;
    before = g_strndup (line, (gsize) first);
    part = g_strndup (line + first, (gsize) (end - first));
    x += str_term_width1 (before);
    if (x >= cols - 1)
        return;
    widget_gotoyx (f, y, x);
    tty_setcolor (f->drag_color);
    tty_print_string (str_term_trim (part, cols - 1 - x));
}

/* --------------------------------------------------------------------------------------------- */

/* The bytes of a row from @first to @end as a copy takes them: a link that shows less than its
   address gives the address, once for all its rows. */
static void
feed_copy_part (GString *text, const row_t *row, const char *line, int first, int end,
                const char **last_copy)
{
    int pos = first;

    while (pos < end)
    {
        const feed_link_t *link = NULL;
        int next = end;

        for (guint i = 0; row->links != NULL && i < row->links->len; i++)
        {
            const feed_link_t *each = &g_array_index (row->links, feed_link_t, i);

            if (each->copy == NULL)
                continue;
            if ((int) each->first <= pos && pos < (int) each->end)
                link = each;
            else if ((int) each->first > pos)
                next = MIN (next, (int) each->first);
        }
        if (link != NULL)
        {
            if (link->copy != *last_copy)
                g_string_append (text, link->copy);
            *last_copy = link->copy;
            pos = MIN ((int) link->end, end);
            continue;
        }
        g_string_append_len (text, line + pos, next - pos);
        *last_copy = NULL;
        pos = next;
    }
}

/* --------------------------------------------------------------------------------------------- */

char *
feed_selected_text (const WFeed *f)
{
    feed_point_t from, to;
    GString *text;
    gboolean first_row = TRUE;
    const char *last_copy = NULL;

    if (!feed_drag_range (f, &from, &to))
        return NULL;
    text = g_string_new (NULL);
    for (int i = from.row; i <= to.row; i++)
    {
        const row_t *row = g_ptr_array_index (f->rows, i);
        g_autofree char *line = NULL;
        gboolean selected, joined = FALSE;
        int x, first = 0, end = 0;

        if (feed_row_is_button (row))
            continue;
        line = feed_row_line (f, row, &x);
        selected = feed_row_range (&from, &to, i, line, &first, &end);
        // The bar of a quote is not in the middle of a sentence wrapped.
        if (selected && row->kind == ROW_TEXT && row->join != FEED_JOIN_LINE)
            first = MAX (first, MIN (row->lead, end));
        // A link wrapped goes on in the next row with no gap.
        for (guint j = 0; selected && last_copy != NULL && row->links != NULL && j < row->links->len; j++)
        {
            const feed_link_t *link = &g_array_index (row->links, feed_link_t, j);

            joined |= link->copy == last_copy && (int) link->first <= first && first < (int) link->end;
        }
        if (!first_row && !joined)
            g_string_append (text, row->kind != ROW_TEXT || row->join == FEED_JOIN_LINE ? "\n"
                             : row->join == FEED_JOIN_SPACE ? " " : "");
        first_row = FALSE;
        if (!joined)
            last_copy = NULL;
        if (selected)
            feed_copy_part (text, row, line, first, end, &last_copy);
    }
    if (text->len == 0)
    {
        g_string_free (text, TRUE);
        return NULL;
    }
    return g_string_free (text, FALSE);
}

/* --------------------------------------------------------------------------------------------- */

feed_place_t
feed_place_of (const WFeed *f, feed_point_t point)
{
    const int len = (int) f->rows->len;
    feed_place_t place = { NULL, point.row - len, point.offset };

    // A row is counted from the first of the post at it or after it, a day or a gap too.
    for (int i = point.row; i < len; i++)
    {
        const post_t *post = ((const row_t *) g_ptr_array_index (f->rows, i))->post;
        int start = i;

        if (post == NULL)
            continue;
        while (start > 0 && ((const row_t *) g_ptr_array_index (f->rows, start - 1))->post == post)
            start--;
        place.post = post;
        place.row = point.row - start;
        break;
    }
    return place;
}

/* --------------------------------------------------------------------------------------------- */

gboolean
feed_point_of (const WFeed *f, const feed_place_t *place, feed_point_t *point)
{
    const int len = (int) f->rows->len;
    int start = len;

    if (place->post != NULL)
    {
        start = -1;
        for (int i = 0; i < len && start < 0; i++)
            if (((const row_t *) g_ptr_array_index (f->rows, i))->post == place->post)
                start = i;
        if (start < 0)
            return FALSE;
    }
    point->row = start + place->row;
    point->offset = place->offset;
    return point->row >= 0 && point->row < len;
}
