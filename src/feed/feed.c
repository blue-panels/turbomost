/* turbomost: the feed of a channel: posts of any height, wrapped to the width. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "src/feed/private.h"
#include "src/mentions.h"
#ifdef HAVE_LUA_MARKDOWN
#include "src/markdown/message.h"
#endif

/* --------------------------------------------------------------------------------------------- */

/* The mentions of the user in the rows of text from @first on: in their own color, where the text
   is not code, a link or a frame. They are looked for in the text as it was before it was wrapped,
   so that the width of the window changes nothing. */
static void
feed_mark_mentions (WFeed *f, guint first)
{
    g_autoptr (GString) whole = g_string_new (NULL);
    g_autoptr (GArray) starts = g_array_new (FALSE, FALSE, sizeof (gsize));  // of each row in it
    g_autoptr (GPtrArray) rows = g_ptr_array_new ();
    g_autoptr (mentions_text_t) prepared = NULL;

    if (f->mention_words == NULL)
        return;
    for (guint i = first; i < f->rows->len; i++)
    {
        row_t *row = g_ptr_array_index (f->rows, i);

        if (row->kind != ROW_TEXT || row->preview)
            continue;
        if (rows->len != 0)
            // A line of its own, or one the engine of Markdown wrapped, is after a space too: a phrase
            // of the settings goes on there as it does in the message.
            g_string_append (whole, row->join == FEED_JOIN_WORD ? "" : " ");
        g_array_append_val (starts, whole->len);
        g_ptr_array_add (rows, row);
        g_string_append (whole, row->text);
    }
    prepared = mentions_text_new (whole->str);
    for (char **word = f->mention_words; *word != NULL; word++)
    {
        const gboolean exact = g_strcmp0 (*word, f->mention_first) == 0;
        gsize from = 0, start, end;
        guint r = 0;

        while (mentions_find_in (prepared, *word, exact, from, &start, &end))
        {
            gboolean plain = TRUE;
            guint last;

            // The rows it is in, from the first on; the matches come in order.
            while (r + 1 < rows->len && g_array_index (starts, gsize, r + 1) <= start)
                r++;
            for (last = r; last + 1 < rows->len && g_array_index (starts, gsize, last + 1) < end; last++)
                ;
            // Not in code, a link or a frame; another mention may be there already.
            for (guint k = r; k <= last && plain; k++)
            {
                const row_t *row = g_ptr_array_index (rows, k);
                const gsize row_start = g_array_index (starts, gsize, k);
                const gsize a = MAX (start, row_start), b = MIN (end, row_start + strlen (row->text));

                for (gsize c = a; c < b && plain && row->styles != NULL; c++)
                {
                    const guint8 style = row->styles[c - row_start];

                    plain = style == FEED_PLAIN || style == FEED_BOLD || style == FEED_ITALIC || style == FEED_MENTION;
                }
            }
            // The next may overlap it, as a phrase does itself: looked for from the next letter on, and
            // past where this one was looked for, as one with the @ before the word begins before that.
            from = MAX (from, start);
            from = (gsize) (g_utf8_next_char (whole->str + from) - whole->str);
            for (guint k = r; k <= last && plain; k++)
            {
                row_t *row = g_ptr_array_index (rows, k);
                const gsize row_start = g_array_index (starts, gsize, k);
                const gsize a = MAX (start, row_start), b = MIN (end, row_start + strlen (row->text));

                if (a >= b)
                    continue;
                // A row of plain text has no styles yet.
                if (row->styles == NULL)
                    row->styles = g_malloc0 (strlen (row->text) + 1);
                memset (row->styles + (a - row_start), FEED_MENTION, b - a);
            }
        }
    }
}

/* --------------------------------------------------------------------------------------------- */

int
feed_max_top (const WFeed *f)
{
    return MAX (0, (int) f->rows->len - CONST_WIDGET (f)->rect.lines);
}

/* --------------------------------------------------------------------------------------------- */

static void
feed_build_rows (WFeed *f)
{
    const int width = MAX (1, WIDGET (f)->rect.cols - 4);
    char *last_day = NULL;
    const post_t *prev = NULL;
    gboolean new_shown = FALSE;
    gboolean seen_before = FALSE;  // a message seen before the new ones is loaded
    guint i;
    g_autoptr (GHashTable) replies = NULL;

    if (f->root_id == NULL && f->posts != NULL)
    {
        replies = g_hash_table_new (g_str_hash, g_str_equal);
        for (i = 0; i < f->posts->len; i++)
        {
            const post_t *p = g_ptr_array_index (f->posts, i);

            if (p->root_id != NULL && !p->deleted && !p->ephemeral)
            {
                gpointer value = g_hash_table_lookup (replies, p->root_id);
                guint count = GPOINTER_TO_UINT (value);

                g_hash_table_insert (replies, p->root_id, GUINT_TO_POINTER (count + 1));
            }
        }
    }

    g_ptr_array_set_size (f->rows, 0);
    if (f->preview != NULL)
    {
        int text_row = 0;

        feed_post_text (f, f->preview, width, &text_row);
        return;
    }
    for (i = 0; f->posts != NULL && i < f->posts->len; i++)
    {
        const post_t *p = g_ptr_array_index (f->posts, i);
        GDateTime *t;
        char *day;
        int text_row = 0;
        gboolean new_day;

        if (p->deleted || (f->root_id == NULL ? p->root_id != NULL
                          : g_strcmp0 (f->root_id, p->id) != 0
                            && g_strcmp0 (f->root_id, p->root_id) != 0))
            continue;

        t = g_date_time_new_from_unix_local (p->time_ms / 1000);
        if (t == NULL)
            t = g_date_time_new_from_unix_utc (p->time_ms / 1000);
        day = g_date_time_format (t, "%d.%m.%Y");
        new_day = g_strcmp0 (day, last_day) != 0;

        // The messages not read start here, under a line with the heading of the first one.
        // Messages of a channel only, not lines of the log of the connection, and where one older
        // than them is loaded: else the line would stand over the oldest loaded, not the first new.
        const gboolean first_new = f->new_since > 0 && !new_shown && f->root_id == NULL
            && p->id != NULL && !p->ephemeral && p->time_ms > f->new_since && seen_before;

        if (p->id != NULL && !p->ephemeral && p->time_ms <= f->new_since)
            seen_before = TRUE;

        if (first_new)
        {
            feed_row (f, ROW_NEW, g_strdup (_ ("New messages")), NULL);
            new_shown = TRUE;
        }
        if (new_day)
            feed_row (f, ROW_DAY, g_strdup (day), NULL);
        // One pinned or saved has a heading of its own, which tells it at the right.
        if (new_day || first_new || prev == NULL || strcmp (prev->author, p->author) != 0
            || prev->bot != p->bot || prev->ephemeral != p->ephemeral
            || p->time_ms - prev->time_ms > 300000 || p->pinned || p->saved)
        {
            if (!new_day && !first_new)
                feed_row (f, ROW_BLANK, NULL, NULL);
            g_autofree char *name = model_label (p->author);
            row_t *heading = feed_row (f, ROW_HEAD, g_strconcat (name, p->bot ? _ (" [bot]") : "",
                                                                p->ephemeral ? _ (" (only you)") : "", (char *) NULL),
                                       g_date_time_format (t, "%H:%M"));

            heading->post = p;
            heading->text_row = -1;
            if (p->pinned || p->saved)
                heading->marks = g_strconcat (p->pinned ? f->pinned_char : "", p->pinned && p->saved ? "  " : "",
                                              p->saved ? f->saved_char : "", (char *) NULL);
        }
        if (*p->text != '\0' || (p->files == NULL && p->attachments == NULL))
        {
            const guint before = f->rows->len;

            feed_post_text (f, p, width, &text_row);
            feed_mark_mentions (f, before);
        }
        feed_post_attachments (f, p, width, &text_row);
        feed_post_files (f, p, width, &text_row);
        if (p->quote != NULL)
            feed_post_quote (f, p, width, &text_row);
        if (p->reactions != NULL)
            feed_post_reactions (f, p, width, &text_row);
        const guint after = f->rows->len;

        if (replies != NULL && p->id != NULL)
        {
            gpointer value = g_hash_table_lookup (replies, p->id);
            guint count = MAX (p->reply_count, GPOINTER_TO_UINT (value));

            if (count != 0)
            {
                char label[32];
                guint8 styles[sizeof (label)];

                g_snprintf (label, sizeof (label), ">>> %u reply", count);
                memset (styles, FEED_REPLY, sizeof (styles));
                feed_wrap_styled (f, label, styles, NULL, FALSE, width, p, &text_row);
            }
        }
        if (p->delivery != POST_DELIVERED)
            feed_wrap (f, p->delivery == POST_FAILED ? "[Delivery failed]" : "[Sending]",
                       width, p, &text_row);
        for (guint j = after; j < f->rows->len; j++)
            ((row_t *) g_ptr_array_index (f->rows, j))->after_reactions = TRUE;

        g_free (last_day);
        last_day = day;
        g_date_time_unref (t);
        prev = p;
    }
    g_free (last_day);
}

/* --------------------------------------------------------------------------------------------- */

/* The number of a row in its part of the post: reactions that come do not change that of the rows
   after them. */
static int
feed_row_number (const WFeed *f, int index)
{
    const row_t *row = g_ptr_array_index (f->rows, index);
    int number = 0;

    if (!row->after_reactions)
        return row->text_row;
    while (index > 0)
    {
        const row_t *before = g_ptr_array_index (f->rows, --index);

        if (before->post != row->post || !before->after_reactions)
            break;
        number++;
    }
    return number;
}

/* --------------------------------------------------------------------------------------------- */

feed_anchor_t
feed_anchor (const WFeed *f)
{
    feed_anchor_t anchor = { NULL, 0, FALSE, 0 };

    for (int i = f->top; i < (int) f->rows->len; i++)
    {
        const row_t *row = g_ptr_array_index (f->rows, i);

        if (row->post != NULL)
        {
            anchor.post = row->post;
            anchor.text_row = feed_row_number (f, i);
            anchor.after_reactions = row->after_reactions;
            anchor.offset = i - f->top;
            break;
        }
    }
    return anchor;
}

/* --------------------------------------------------------------------------------------------- */

void
feed_to_anchor (WFeed *f, const feed_anchor_t *anchor)
{
    for (int i = 0; anchor->post != NULL && i < (int) f->rows->len; i++)
    {
        const row_t *row = g_ptr_array_index (f->rows, i);

        if (row->post == anchor->post && row->after_reactions == anchor->after_reactions
            && feed_row_number (f, i) == anchor->text_row)
        {
            f->top = i - anchor->offset;
            break;
        }
    }
    f->top = CLAMP (f->top, 0, feed_max_top (f));
}

/* --------------------------------------------------------------------------------------------- */

/* The text of a row, to see whether it is the same one later */
static char *
feed_row_text (const WFeed *f, int index)
{
    return index >= 0 && index < (int) f->rows->len
        ? g_strdup (((const row_t *) g_ptr_array_index (f->rows, index))->text) : NULL;
}

/* --------------------------------------------------------------------------------------------- */

/* Whether the feed follows its last message */
static gboolean
feed_at_end (const WFeed *f)
{
    return f->held || f->top >= feed_max_top (f);
}

/* --------------------------------------------------------------------------------------------- */

/* The rows for the width; the text selected stays where it is while the width does */
void
feed_layout (WFeed *f)
{
    const int width = WIDGET (f)->rect.cols;
    const gboolean marking = f->dragged || f->pressed;
    const gboolean keep = marking && width == f->rows_width;
    feed_place_t from = { NULL, 0, 0 }, to = { NULL, 0, 0 };
    g_autofree char *from_text = NULL;
    g_autofree char *to_text = NULL;

    if (keep)
    {
        from = feed_place_of (f, f->drag_from);
        to = feed_place_of (f, f->drag_to);
        from_text = feed_row_text (f, f->drag_from.row);
        to_text = feed_row_text (f, f->drag_to.row);
    }
    feed_build_rows (f);
    feed_update_quick (f);
    f->rows_width = width;
    if (marking)
    {
        gboolean kept = keep && feed_point_of (f, &from, &f->drag_from) && feed_point_of (f, &to, &f->drag_to);

        // A row that came into the post, as that of its first reaction, moves the rest of them.
        if (kept)
        {
            g_autofree char *from_now = feed_row_text (f, f->drag_from.row);
            g_autofree char *to_now = feed_row_text (f, f->drag_to.row);

            kept = g_strcmp0 (from_text, from_now) == 0 && g_strcmp0 (to_text, to_now) == 0;
        }
        f->dragged &= kept;
        f->drag_lost = !kept;
    }
}

/* --------------------------------------------------------------------------------------------- */

static void
feed_draw_text (const WFeed *f, const row_t *row, int width, gboolean hovered)
{
    const char *p = row->text;

    if (row->styles == NULL || width < 2)
    {
        tty_setcolor (EDITOR_NORMAL_COLOR);
        tty_print_string (str_term_trim (p, width));
        return;
    }

    while (*p != '\0')
    {
        const guint8 style = row->styles[p - row->text];
        const char *end = p + 1;

        const gboolean bar = p == row->text && row->bar_color >= 0;

        while (*end != '\0' && row->styles[end - row->text] == style && (!bar || end - p < row->lead))
            end++;
        g_autofree char *run = g_strndup (p, (gsize) (end - p));
        const int cells = str_term_width1 (run);

        if (width <= 0)
            break;
        tty_setcolor (bar ? row->bar_color : hovered && style == FEED_REPLY ? f->reply_hover_color : f->markdown_colors[style]);
        tty_print_string (cells <= width ? run : str_term_trim (run, width));
        width -= cells;
        p = end;
    }
}

/* --------------------------------------------------------------------------------------------- */

int
feed_row_x (const row_t *row, int cols)
{
    if (row->styles != NULL && row->styles[0] == FEED_REPLY)
        return MAX (1, cols - 3 - str_term_width1 (row->text));
    return 1;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
feed_row_selected (const WFeed *f, const row_t *row)
{
    return f->selected_id != NULL && row->post != NULL
        && g_strcmp0 (f->selected_id, row->post->id) == 0;
}

/* --------------------------------------------------------------------------------------------- */

/* Take the text selected away; FALSE if there was none */
static gboolean
feed_clear_drag (WFeed *f)
{
    if (!f->dragged)
        return FALSE;
    f->dragged = FALSE;
    widget_draw (WIDGET (f));
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

static void
feed_draw (WFeed *f)
{
    const WRect *r = &WIDGET (f)->rect;
    const gboolean focused = widget_get_state (WIDGET (f), WST_FOCUSED);
    const int max = feed_max_top (f);
    int y;

    tty_setcolor (EDITOR_NORMAL_COLOR);
    tty_fill_region (r->y, r->x, r->lines, r->cols, ' ');

    for (y = 0; y < r->lines && f->top + y < (int) f->rows->len; y++)
    {
        const row_t *row = g_ptr_array_index (f->rows, f->top + y);

        if (r->cols < 3)
            break;
        if (feed_row_selected (f, row))
        {
            widget_gotoyx (f, y, 0);
            tty_setcolor (f->selection_color);
            tty_print_string (str_term_trim (f->selected_char, 1));
        }
        const int row_x = feed_row_x (row, r->cols);

        widget_gotoyx (f, y, row_x);
        switch (row->kind)
        {
        case ROW_NEW:
        {
            const int new_x = MAX (1, (r->cols - str_term_width1 (row->text) - 2) / 2);

            tty_setcolor (f->new_color);
            tty_draw_hline (r->y + y, r->x + 1, mc_tty_frm[MC_TTY_FRM_HORIZ], r->cols - 3);
            widget_gotoyx (f, y, new_x);
            tty_print_string (" ");
            tty_print_string (str_term_trim (row->text, r->cols - new_x - 3));
            tty_print_string (" ");
            break;
        }
        case ROW_DAY:
            tty_setcolor (f->time_color);
            tty_draw_hline (r->y + y, r->x + 1, mc_tty_frm[MC_TTY_FRM_HORIZ], r->cols - 3);
            const int day_x = MAX (1, (r->cols - 12) / 2);

            widget_gotoyx (f, y, day_x);
            tty_print_string (str_term_trim (row->text, r->cols - day_x - 1));
            break;
        case ROW_HEAD:
            tty_setcolor (f->name_color);
            if (r->cols > 9)
            {
                const int marks = row->marks != NULL ? str_term_width1 (row->marks) : 0;
                const int marks_x = r->cols - 3 - marks;

                tty_print_string (str_term_trim (row->text, r->cols - 9));
                tty_setcolor (f->time_color);
                tty_print_string ("  ");
                tty_print_string (row->time);
                // At the right, where there is room after the time
                if (marks != 0 && marks_x >= 1 + str_term_width1 (row->text) + 2 + str_term_width1 (row->time) + 2)
                {
                    widget_gotoyx (f, y, marks_x);
                    tty_print_string (row->marks);
                }
            }
            else
                tty_print_string (str_term_trim (row->text, r->cols - 2));
            break;
        case ROW_TEXT:
            feed_draw_text (f, row, r->cols - row_x - 1,
                            y == f->hover_y - r->y && feed_reply_hit (f, f->hover_x - r->x, y));
            if (row_x == 1)
                feed_draw_matches (f, row, y, r->cols - row_x - 1);
            break;
        case ROW_BLANK:
        default:
            break;
        }
        feed_draw_drag (f, row, f->top + y, y);
        if (row->offer != NULL)
        {
            widget_gotoyx (f, y, feed_offer_x (row, r->cols));
            feed_draw_text (f, row->offer, str_term_width1 (row->offer->text), FALSE);
        }
    }

    if (max > 0)
    {
        const int bar_x = r->x + r->cols - (f->bar_on_frame ? 0 : 1);
        const WRect bar = { r->y, bar_x, r->lines, 1 };

        scrollbar_show (f->bar, &bar, (long) f->rows->len, r->lines, f->top,
                        focused ? EDITOR_FRAME_ACTIVE_COLOR : EDITOR_FRAME_COLOR);
    }
    else
        scrollbar_set_range (f->bar, 0, 0, 0);

    if (f->search != NULL)
        feed_draw_search (f);
}

/* --------------------------------------------------------------------------------------------- */

static void
feed_scroll (WFeed *f, int to)
{
    f->held = FALSE;
    f->top = CLAMP (to, 0, feed_max_top (f));
    widget_draw (WIDGET (f));
    if (WIDGET (f)->owner != NULL)
        (void) send_message (WIDGET (f)->owner, f, MSG_NOTIFY, FEED_NOTIFY_SCROLL, NULL);
    // Older posts would pull the thumb from under the mouse.
    if (to <= 0 && WIDGET (f)->owner != NULL && !scrollbar_held (f->bar))
        (void) send_message (WIDGET (f)->owner, f, MSG_NOTIFY, 0, NULL);
}

/* --------------------------------------------------------------------------------------------- */

static int
feed_first_row (const WFeed *f, const post_t *post)
{
    for (guint i = 0; i < f->rows->len; i++)
        if (((const row_t *) g_ptr_array_index (f->rows, i))->post == post)
            return (int) i;
    return 0;
}

/* --------------------------------------------------------------------------------------------- */

static void
feed_select_post (WFeed *f, const post_t *post)
{
    const gboolean bottom = f->top >= feed_max_top (f);
    int before;

    if (post == NULL || post->id == NULL || g_strcmp0 (post->id, f->selected_id) == 0)
        return;

    before = feed_first_row (f, post);
    g_free (f->selected_id);
    f->selected_id = g_strdup (post->id);
    feed_update_quick (f);
    // The post stays where it was on the screen; a feed at its end stays there.
    f->top = bottom ? feed_max_top (f)
        : CLAMP (f->top + feed_first_row (f, post) - before, 0, feed_max_top (f));
    widget_draw (WIDGET (f));
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
feed_step_post (WFeed *f, int direction)
{
    int selected_row = -1;
    const int count = (int) f->rows->len;

    for (int i = 0; i < count; i++)
        if (feed_row_selected (f, g_ptr_array_index (f->rows, i)))
        {
            selected_row = i;
            if (direction < 0)
                break;
        }

    if (selected_row < 0)
        return feed_select_last_visible (f);

    for (int i = selected_row + direction; i >= 0 && i < count; i += direction)
    {
        const row_t *row = g_ptr_array_index (f->rows, i);

        if (row->post != NULL && row->post->id != NULL && !feed_row_selected (f, row))
        {
            f->held = FALSE;
            const int lines = WIDGET (f)->rect.lines;

            if (i < f->top)
                f->top = i;
            else if (i >= f->top + lines)
                f->top = i - lines + 1;
            feed_select_post (f, row->post);
            if (WIDGET (f)->owner != NULL)
                (void) send_message (WIDGET (f)->owner, f, MSG_NOTIFY, FEED_NOTIFY_SCROLL, NULL);
            return TRUE;
        }
    }
    return FALSE;
}

/* --------------------------------------------------------------------------------------------- */

static cb_ret_t
feed_execute (WFeed *f, long command)
{
    const int page = MAX (1, WIDGET (f)->rect.lines - 1);

    switch (command)
    {
    case CK_Up:
        (void) feed_clear_drag (f);
        if (!feed_step_post (f, -1))
            feed_scroll (f, f->top - 1);
        return MSG_HANDLED;
    case CK_Down:
        (void) feed_clear_drag (f);
        if (!feed_step_post (f, 1))
            feed_scroll (f, f->top + 1);
        return MSG_HANDLED;
    case CK_PageUp:
        feed_scroll (f, f->top - page);
        return MSG_HANDLED;
    case CK_PageDown:
        feed_scroll (f, f->top + page);
        return MSG_HANDLED;
    case CK_Top:
        feed_scroll (f, 0);
        return MSG_HANDLED;
    case CK_Bottom:
        feed_scroll (f, G_MAXINT);
        return MSG_HANDLED;
    default:
        return MSG_NOT_HANDLED;
    }
}

/* --------------------------------------------------------------------------------------------- */

static cb_ret_t
feed_callback (Widget *w, Widget *sender, widget_msg_t msg, int parm, void *data)
{
    WFeed *f = (WFeed *) w;

    switch (msg)
    {
    case MSG_KEY:
        return feed_execute (f, widget_lookup_key (w, parm));

    case MSG_ACTION:
        return feed_execute (f, parm);

    case MSG_NOTIFY:
        if (sender == WIDGET (f->bar))
        {
            feed_scroll (f, (int) scrollbar_get_pos (f->bar));
            return MSG_HANDLED;
        }
        return MSG_NOT_HANDLED;

    case MSG_DRAW:
        feed_draw (f);
        return MSG_HANDLED;

    case MSG_RESIZE:
    {
        const gboolean bottom = feed_at_end (f);
        const gboolean same_width = w->rect.cols == ((const WRect *) data)->cols;
        const gboolean same_lines = w->rect.lines == ((const WRect *) data)->lines;

        w->rect = *(WRect *) data;
        // Laid out at the same size, it stays as it is.
        if (same_width && same_lines && f->held)
            return MSG_HANDLED;
        f->held = FALSE;
        // The rows are made for the width alone: the window is laid out at each drawing of it,
        // and making them again for the same width cost a feed of thousands of rows each time.
        if (!same_width || f->rows->len == 0)
            feed_layout (f);
        f->top = bottom ? feed_max_top (f) : MIN (f->top, feed_max_top (f));
        return MSG_HANDLED;
    }

    case MSG_UNFOCUS:
        feed_search_stop (f, FALSE);
        return widget_default_callback (w, sender, msg, parm, data);

    case MSG_DESTROY:
        if (f->search != NULL)
            g_string_free (f->search, TRUE);
        fuzzy_free (f->fuzzy);
        g_free (f->search_selected);
        g_ptr_array_free (f->rows, TRUE);
        g_hash_table_destroy (f->opened);
        g_free (f->root_id);
        g_free (f->selected_id);
        g_free (f->selected_char);
        g_free (f->pinned_char);
        g_free (f->saved_char);
        g_strfreev (f->mention_words);
        g_free (f->mention_first);
        g_free (f->bullet_char);
        g_free (f->file_char);
        g_clear_pointer (&f->preview, post_free);
        g_regex_unref (f->markdown_inline);
        return MSG_HANDLED;

    default:
        return widget_default_callback (w, sender, msg, parm, data);
    }
}

/* --------------------------------------------------------------------------------------------- */

gboolean
feed_reply_hit (const WFeed *f, int x, int y)
{
    if (y < 0 || y >= CONST_WIDGET (f)->rect.lines || f->top + y >= (int) f->rows->len)
        return FALSE;

    const row_t *row = g_ptr_array_index (f->rows, f->top + y);
    if (row->styles == NULL || row->styles[0] != FEED_REPLY)
        return FALSE;

    const int left = feed_row_x (row, CONST_WIDGET (f)->rect.cols);

    return x >= left && x < left + str_term_width1 (row->text);
}

/* --------------------------------------------------------------------------------------------- */

void
feed_hover (WFeed *f, int x, int y)
{
    const WRect *r = &WIDGET (f)->rect;
    const int old_y = f->hover_y;
    const gboolean was_over_reply = feed_reply_hit (f, f->hover_x - r->x, old_y - r->y);
    const gboolean over_reply = feed_reply_hit (f, x - r->x, y - r->y);

    f->hover_x = x;
    f->hover_y = y;
    if (was_over_reply != over_reply || (over_reply && y != old_y))
        widget_draw (WIDGET (f));
}

/* --------------------------------------------------------------------------------------------- */

/* Whether the line of the search is over this one */
static gboolean
feed_under_search (const WFeed *f, int y)
{
    return f->search != NULL && y == CONST_WIDGET (f)->rect.lines - 1;
}

/* --------------------------------------------------------------------------------------------- */

const char *
feed_link_at (const WFeed *f, int x, int y)
{
    const int cols = CONST_WIDGET (f)->rect.cols;

    if (x < 1 || x >= cols - 1 || y < 0 || y >= CONST_WIDGET (f)->rect.lines
        || f->top + y >= (int) f->rows->len || feed_under_search (f, y))
        return NULL;

    const row_t *row = g_ptr_array_index (f->rows, f->top + y);
    int cell = 1;

    if (row->offer != NULL && x >= feed_offer_x (row, cols))
    {
        cell = feed_offer_x (row, cols);
        row = row->offer;
    }

    const char *p = row->text;

    if (row->links == NULL)
        return NULL;
    while (*p != '\0')
    {
        const int width = str_term_char_width (p);

        if (x < cell + width)
            break;
        cell += width;
        p = g_utf8_next_char (p);
    }
    for (guint i = 0; i < row->links->len; i++)
    {
        const feed_link_t *link = &g_array_index (row->links, feed_link_t, i);
        const gsize offset = (gsize) (p - row->text);

        if (offset >= link->first && offset < link->end)
            return link->target;
    }
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

static void
feed_mouse_callback (Widget *w, mouse_msg_t msg, mouse_event_t *event)
{
    WFeed *f = (WFeed *) w;

    if (msg == MSG_MOUSE_UP)
        f->pressed = FALSE;
    if (msg == MSG_MOUSE_DOWN)
    {
        if (feed_link_at (f, event->x, event->y) == NULL)
            widget_select (w);
        // A press begins a selection of the text, as in an editor.
        if ((event->buttons & GPM_B_LEFT) != 0)
        {
            (void) feed_clear_drag (f);
            f->drag_from = f->drag_to = feed_point_at (f, event->x, event->y);
            f->drag_lost = FALSE;
            f->pressed = TRUE;
        }
    }
    else if (msg == MSG_MOUSE_DRAG && (event->buttons & GPM_B_LEFT) != 0 && !f->drag_lost)
    {
        // Beyond the feed it scrolls.
        if (event->y < 0)
            feed_scroll (f, f->top - 1);
        else if (event->y >= w->rect.lines)
            feed_scroll (f, f->top + 1);
        f->drag_to = feed_point_at (f, event->x, event->y);
        f->dragged = TRUE;
        widget_draw (w);
    }
    else if (msg == MSG_MOUSE_UP && f->dragged)
    {
        g_autofree char *text = feed_selected_text (f);

        if (text != NULL)
            send_message (w->owner, f, MSG_NOTIFY, FEED_NOTIFY_COPY, text);
    }
    else if (msg == MSG_MOUSE_CLICK && (event->buttons & GPM_B_LEFT) != 0
             && event->y >= 0 && event->y < w->rect.lines
             && f->top + event->y < (int) f->rows->len && !feed_under_search (f, event->y))
    {
        const row_t *row = g_ptr_array_index (f->rows, f->top + event->y);

        const post_t *post = row->post;
        const char *target = feed_link_at (f, event->x, event->y);
        // Two quick clicks at two places are no double one.
        const gboolean twice = event->count == GPM_DOUBLE && event->y == f->click_y
            && ABS (event->x - f->click_x) <= 1 && f->click_on != CLICK_NOTHING;

        f->click_x = event->x;
        f->click_y = event->y;
        // The second click on a reaction does no more than the first. After one on the text it is
        // for the same message, whatever the first one has moved under the mouse.
        if (twice && f->click_on == CLICK_REACTION)
        {
            f->click_on = CLICK_TEXT;
            return;
        }
        if (twice && f->click_on == CLICK_TEXT)
        {
            const post_t *selected = feed_selected_post (f);

            target = NULL;
            post = selected != NULL ? selected : post;
        }
        f->click_on = target == NULL && (post == NULL || post->id == NULL) ? CLICK_NOTHING
            : target == NULL ? CLICK_TEXT
            : g_str_has_prefix (target, FEED_REACT_PREFIX) ? CLICK_REACTION : CLICK_LINK;

        if (target != NULL && g_str_has_prefix (target, FEED_FILE_PREFIX))
        {
            feed_select_post (f, row->post);
            send_message (w->owner, f, MSG_NOTIFY, FEED_NOTIFY_FILE,
                          (void *) (target + strlen (FEED_FILE_PREFIX)));
        }
        else if (target != NULL && g_str_has_prefix (target, FEED_MORE_PREFIX))
            feed_toggle_post (f, row->post);
        else if (target != NULL && g_str_has_prefix (target, FEED_REACT_PREFIX))
        {
            // The row goes as the reactions change.
            g_autofree char *name = g_strdup (target + strlen (FEED_REACT_PREFIX));

            feed_select_post (f, row->post);
            send_message (w->owner, f, MSG_NOTIFY, FEED_NOTIFY_REACT, name);
        }
        else if (target != NULL)
        {
            // The owner may go to another channel: the rows are made again, the row is gone.
            if (send_message (w->owner, f, MSG_NOTIFY, FEED_NOTIFY_LINK, (void *) target) != MSG_HANDLED)
                browser_open (target);
        }
        else if (post != NULL)
        {
            const gboolean reply = feed_reply_hit (f, event->x, event->y);

            (void) feed_clear_drag (f);
            feed_select_post (f, post);
            if (twice || reply)
                send_message (w->owner, f, MSG_NOTIFY, 0, (void *) post);
        }
    }
    else if (msg == MSG_MOUSE_SCROLL_UP)
        feed_scroll (f, f->top - 3);
    else if (msg == MSG_MOUSE_SCROLL_DOWN)
        feed_scroll (f, f->top + 3);
}

/* --------------------------------------------------------------------------------------------- */

void
feed_apply_skin (WFeed *f)
{
    f->markdown_colors[FEED_PLAIN] = EDITOR_NORMAL_COLOR;
    f->markdown_colors[FEED_BOLD] = tty_color_pair_compose (EDITOR_NORMAL_COLOR,
                                                           EDITOR_NORMAL_COLOR, "bold", FALSE);
    f->markdown_colors[FEED_ITALIC] = tty_color_pair_compose (EDITOR_NORMAL_COLOR,
                                                             EDITOR_NORMAL_COLOR, "italic", FALSE);
    f->markdown_colors[FEED_CODE] = skin_color_on_plain ("chatcode", EDITOR_WHITESPACE_COLOR);
    f->markdown_colors[FEED_LINK] = tty_color_pair_compose (EDITOR_NORMAL_COLOR,
                                                           EDITOR_NORMAL_COLOR, "underline", FALSE);
    f->markdown_colors[FEED_QUOTE] = skin_color ("chatquote", EDITOR_FRAME_COLOR);
    f->markdown_colors[FEED_REPLY] = skin_color ("chatreply", EDITOR_FRAME_ACTIVE_COLOR);
    // In the color of the names, as the person mentioned is one, unless the skin has its own
    f->markdown_colors[FEED_MENTION] = skin_color ("chatmention", skin_color_on_plain ("chatname", EDITOR_BOLD_COLOR));
    for (guint i = 0; i < FEED_STYLE_COUNT; i++)
        if (f->markdown_colors[i] < 0)
            f->markdown_colors[i] = EDITOR_NORMAL_COLOR;
    f->reply_hover_color = tty_color_pair_compose (f->markdown_colors[FEED_REPLY],
                                                   EDITOR_NORMAL_COLOR, "underline", FALSE);
    if (f->reply_hover_color < 0)
        f->reply_hover_color = f->markdown_colors[FEED_REPLY];
    f->name_color = skin_color_on_plain ("chatname", EDITOR_BOLD_COLOR);
    f->time_color = skin_color ("chattime", EDITOR_FRAME_COLOR);
    f->found_color = skin_color ("chatfound", EDITOR_MARKED_COLOR);
    f->search_color = skin_color ("chatcompose", CORE_INPUT_COLOR);
    f->selection_color = skin_color ("chatselected", EDITOR_FRAME_ACTIVE_COLOR);
    f->drag_color = skin_color ("chatmarked", EDITOR_MARKED_COLOR);
    // The line of the new messages is yellow, as the counts of them in the tree are.
    {
        tty_color_pair_t yellow = { (char *) "yellow", (char *) tty_color_pair_background (EDITOR_NORMAL_COLOR),
                                    NULL, 0 };

        f->new_color = skin_color ("chatunread", tty_try_alloc_color_pair (&yellow, FALSE));
    }
    g_free (f->selected_char);
    f->selected_char = mc_skin_get ("widget-editor", "chat-selected-char", "|");
    g_free (f->pinned_char);
    f->pinned_char = mc_skin_get ("widget-editor", "chat-pinned-char", "📌");
    g_free (f->saved_char);
    f->saved_char = mc_skin_get ("widget-editor", "chat-saved-char", "⚑");
    g_free (f->bullet_char);
    f->bullet_char = mc_skin_get ("widget-editor", "chat-bullet-char", "*");
    g_free (f->file_char);
    f->file_char = mc_skin_get ("widget-editor", "chat-file-char", "+");
    f->quote_char[g_unichar_to_utf8 (mc_tty_frm[MC_TTY_FRM_VERT], f->quote_char)] = '\0';
#ifdef HAVE_LUA_MARKDOWN
    {
        char horiz[7], cross[7];

        horiz[g_unichar_to_utf8 (mc_tty_frm[MC_TTY_FRM_HORIZ], horiz)] = '\0';
        cross[g_unichar_to_utf8 (mc_tty_frm[MC_TTY_FRM_CROSS], cross)] = '\0';
        md_message_set_glyphs (f->bullet_char, f->quote_char, horiz, cross);
    }
#endif
    scrollbar_set_look (f->bar, &mc_skin_scrollbar_vert);
    feed_layout (f);
}

/* --------------------------------------------------------------------------------------------- */

WFeed *
feed_new (int y, int x, int lines, int cols)
{
    const WRect r = { y, x, lines, cols };
    WFeed *f = g_new0 (WFeed, 1);

    widget_init (WIDGET (f), &r, feed_callback, feed_mouse_callback);
    WIDGET (f)->options |= WOP_SELECTABLE;
    WIDGET (f)->keymap = feed_map;
    f->rows = g_ptr_array_new_with_free_func (row_free);
    f->opened = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
    f->markdown_inline = g_regex_new ("\\\\([[:punct:]])|\x60([^\x60]+)\x60"
                                     "|\\*\\*([^*]+)\\*\\*|__([^_]+)__"
                                     "|(?<![\\w*])\\*([^*]+)\\*(?![\\w*])"
                                     "|(?<![\\w_])_([^_]+)_(?![\\w_])"
                                     "|\\[([^]\\[]+)\\]\\(([^()[:space:]]+)\\)"
                                     "|(?<![\\w:/])((?i:https?)://[^[:space:]<>()\\[\\]\"]+)",
                                     G_REGEX_OPTIMIZE, 0, NULL);
    f->bar = scrollbar_new (y, x + cols - 1, lines, SCROLLBAR_VERTICAL);
    scrollbar_set_client (f->bar, WIDGET (f));
    feed_apply_skin (f);
    return f;
}

/* --------------------------------------------------------------------------------------------- */

void
feed_set_bar_on_frame (WFeed *f, gboolean on_frame)
{
    f->bar_on_frame = on_frame;
}

/* --------------------------------------------------------------------------------------------- */

WScrollBar *
feed_scrollbar (WFeed *f)
{
    return f->bar;
}

/* --------------------------------------------------------------------------------------------- */

static const post_t *
feed_last_visible_post (const WFeed *f)
{
    int i;

    for (i = MIN (f->top + CONST_WIDGET (f)->rect.lines, (int) f->rows->len) - 1; i >= f->top; i--)
    {
        const row_t *row = g_ptr_array_index (f->rows, i);

        if (row->post != NULL && row->post->id != NULL)
            return row->post;
    }
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

gint64
feed_seen_until (const WFeed *f)
{
    const int end = MIN (f->top + CONST_WIDGET (f)->rect.lines, (int) f->rows->len);
    gint64 until = 0;

    for (int i = f->top; i < end; i++)
    {
        const row_t *row = g_ptr_array_index (f->rows, i);

        // The name over a message is not the message.
        if (row->kind == ROW_TEXT && row->post != NULL && row->post->id != NULL
            && row->post->delivery == POST_DELIVERED && !row->post->ephemeral)
            until = MAX (until, row->post->time_ms);
    }
    return until;
}

/* --------------------------------------------------------------------------------------------- */

const post_t *
feed_selected_post (const WFeed *f)
{
    for (guint i = 0; f->selected_id != NULL && f->posts != NULL && i < f->posts->len; i++)
    {
        const post_t *post = g_ptr_array_index (f->posts, i);

        if (!post->deleted && g_strcmp0 (post->id, f->selected_id) == 0)
            return post;
    }
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

gboolean
feed_clear_selection (WFeed *f)
{
    return feed_clear_drag (f);
}

/* --------------------------------------------------------------------------------------------- */

gboolean
feed_show_post (WFeed *f, const char *id)
{
    // The last line may hold the search.
    const int lines = MAX (1, WIDGET (f)->rect.lines - 1);
    int first = -1, last = -1;

    for (int i = 0; i < (int) f->rows->len; i++)
    {
        const row_t *row = g_ptr_array_index (f->rows, i);

        if (row->post != NULL && g_strcmp0 (row->post->id, id) == 0)
        {
            if (first < 0)
                first = i;
            last = i;
        }
    }
    if (first < 0)
        return FALSE;

    {
        const post_t *post = ((const row_t *) g_ptr_array_index (f->rows, first))->post;
        const int before = first;

        g_free (f->selected_id);
        f->selected_id = g_strdup (id);
        feed_update_quick (f);
        first = feed_first_row (f, post);
        f->top = CLAMP (f->top + first - before, 0, feed_max_top (f));
        last += first - before;
        while (last + 1 < (int) f->rows->len
               && ((const row_t *) g_ptr_array_index (f->rows, last + 1))->post == post)
            last++;
    }
    f->held = FALSE;
    if (first < f->top || last >= f->top + lines)
        f->top = CLAMP (first - lines / 3, 0, feed_max_top (f));
    widget_draw (WIDGET (f));
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

int
feed_top (const WFeed *f)
{
    return f->top;
}

/* --------------------------------------------------------------------------------------------- */

void
feed_set_top (WFeed *f, int top)
{
    const gboolean end = feed_at_end (f);

    f->top = CLAMP (top, 0, feed_max_top (f));
    // It goes to its end again with the next change.
    f->held = end && f->top < feed_max_top (f);
    widget_draw (WIDGET (f));
}

/* --------------------------------------------------------------------------------------------- */

const post_t *
feed_select_at (WFeed *f, int x, int y)
{
    // The next click here may be the second one of a double.
    f->click_x = x;
    f->click_y = y;
    f->click_on = CLICK_NOTHING;
    if (y >= 0 && y < WIDGET (f)->rect.lines && f->top + y < (int) f->rows->len)
    {
        const row_t *row = g_ptr_array_index (f->rows, f->top + y);

        if (row->post != NULL && row->post->id != NULL)
            f->click_on = CLICK_TEXT;
        const post_t *post = row->post;

        feed_select_post (f, post);
        return post != NULL && post->id != NULL ? post : NULL;
    }
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

gboolean
feed_select_last_visible (WFeed *f)
{
    const post_t *post = feed_last_visible_post (f);

    if (post == NULL || post->id == NULL)
        return FALSE;
    feed_select_post (f, post);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

void
feed_set_thread (WFeed *f, const char *root_id)
{
    if (g_strcmp0 (f->root_id, root_id) != 0)
        g_clear_pointer (&f->selected_id, g_free);
    g_free (f->root_id);
    f->root_id = g_strdup (root_id);
    feed_set_posts (f, f->posts);
}

/* --------------------------------------------------------------------------------------------- */

void
feed_set_preview (WFeed *f, const char *text)
{
    g_clear_pointer (&f->preview, post_free);
    if (text != NULL)
        f->preview = post_new (0, "", text);
    feed_layout (f);
    f->top = 0;
    widget_draw (WIDGET (f));
}

/* --------------------------------------------------------------------------------------------- */

/* The line of the new messages to the top of the feed, once it is there to be shown */
static gboolean
feed_jump_new (WFeed *f)
{
    for (guint i = 0; f->new_jump && i < f->rows->len; i++)
        if (((const row_t *) g_ptr_array_index (f->rows, i))->kind == ROW_NEW)
        {
            f->top = MIN ((int) i, feed_max_top (f));
            f->held = FALSE;
            f->new_jump = FALSE;
            return TRUE;
        }
    return FALSE;
}

/* --------------------------------------------------------------------------------------------- */

void
feed_set_mentions (WFeed *f, const GPtrArray *words, const char *first)
{
    const guint count = words != NULL ? words->len : 0;
    gboolean same = g_strcmp0 (first, f->mention_first) == 0
        && count == (f->mention_words != NULL ? g_strv_length (f->mention_words) : 0);

    // The same words again, as with each list of the channels: nothing to draw again
    for (guint i = 0; same && i < count; i++)
        same = strcmp (g_ptr_array_index ((GPtrArray *) words, i), f->mention_words[i]) == 0;
    if (same)
        return;
    g_strfreev (f->mention_words);
    f->mention_words = NULL;
    g_free (f->mention_first);
    f->mention_first = g_strdup (first);
    if (words != NULL && words->len != 0)
    {
        f->mention_words = g_new0 (char *, words->len + 1);
        for (guint i = 0; i < words->len; i++)
            f->mention_words[i] = g_strdup (g_ptr_array_index ((GPtrArray *) words, i));
    }
    feed_changed (f);
}

/* --------------------------------------------------------------------------------------------- */

void
feed_set_new_since (WFeed *f, gint64 since_ms)
{
    f->new_since = since_ms;
    f->new_jump = since_ms > 0;
}

/* --------------------------------------------------------------------------------------------- */

gboolean
feed_show_new (WFeed *f)
{
    f->new_jump = TRUE;
    if (!feed_jump_new (f))
    {
        f->new_jump = FALSE;
        return FALSE;
    }
    widget_draw (WIDGET (f));
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

void
feed_set_posts (WFeed *f, const GPtrArray *posts)
{
    if (f->posts != posts)
    {
        feed_search_stop (f, FALSE);
        g_clear_pointer (&f->selected_id, g_free);
    }
    f->held = FALSE;
    f->posts = posts;
    feed_layout (f);
    f->top = feed_max_top (f);
    (void) feed_jump_new (f);
    // Loaded with no line to go to: no jump later, from where the user reads.
    if (posts != NULL && posts->len != 0)
        f->new_jump = FALSE;
    widget_draw (WIDGET (f));
}

/* --------------------------------------------------------------------------------------------- */

void
feed_changed (WFeed *f)
{
    const gboolean bottom = feed_at_end (f);
    const feed_anchor_t anchor = feed_anchor (f);

    feed_layout (f);
    f->held = FALSE;
    if (bottom)
        f->top = feed_max_top (f);
    else
        feed_to_anchor (f, &anchor);
    (void) feed_jump_new (f);
    widget_draw (WIDGET (f));
}

/* --------------------------------------------------------------------------------------------- */

void
feed_history_changed (WFeed *f)
{
    const feed_anchor_t anchor = feed_anchor (f);

    feed_layout (f);
    feed_to_anchor (f, &anchor);
    widget_draw (WIDGET (f));
}

/* --------------------------------------------------------------------------------------------- */

int
feed_rows (const WFeed *f)
{
    return (int) f->rows->len;
}
