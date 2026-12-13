/* turbomost: the search in the feed. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "src/feed/private.h"

/* --------------------------------------------------------------------------------------------- */

void
feed_draw_matches (const WFeed *f, const row_t *row, int y, int width)
{
    const char *start, *end = row->text;
    g_autofree char *whole = NULL;

    if (f->search == NULL || f->search->len == 0 || row->post == NULL || row->preview)
        return;
    whole = post_whole_text (row->post);
    if (fuzzy_match (f->fuzzy, whole) == FUZZY_NONE)
        return;

    tty_setcolor (f->found_color);
    while (*end != '\0' && fuzzy_next (f->fuzzy, &start, &end))
    {
        g_autofree char *before = g_strndup (row->text, (gsize) (start - row->text));
        g_autofree char *text = g_strndup (start, (gsize) (end - start));
        const int x = str_term_width1 (before);

        if (x + str_term_width1 (text) > width)
            break;
        widget_gotoyx (f, y, 1 + x);
        tty_print_string (text);
    }
}

/* --------------------------------------------------------------------------------------------- */

void
feed_draw_search (const WFeed *f)
{
    const WRect *r = &CONST_WIDGET (f)->rect;
    const int y = r->lines - 1;
    g_autofree char *text = g_strconcat ("/", f->search->str, (char *) NULL);
    g_autofree char *state = f->search->len == 0 ? g_strdup ("")
        : f->search_count == 0 ? g_strdup (_ ("Not found. Enter: all channels"))
        : g_strdup_printf ("%s%u/%u", f->search_exact ? "" : "~", f->search_match, f->search_count);
    const int width = str_term_width1 (state);

    tty_setcolor (f->search_color);
    widget_gotoyx (f, y, 0);
    tty_print_string (str_fit_to_term (text, r->cols, J_LEFT_FIT));
    if (width + str_term_width1 (text) + 2 < r->cols)
    {
        widget_gotoyx (f, y, r->cols - width - 1);
        tty_print_string (state);
    }
}

/* --------------------------------------------------------------------------------------------- */

/* The matches, the similar ones first, then the exact ones; the newest of each last */
static GPtrArray *
feed_search_matches (const WFeed *f)
{
    GPtrArray *matches = g_ptr_array_new ();
    const post_t *previous = NULL;
    gint similar = 0;

    for (guint i = 0; i < f->rows->len; i++)
    {
        const post_t *post = ((const row_t *) g_ptr_array_index (f->rows, i))->post;

        if (post == NULL || post == previous || post->id == NULL)
            continue;
        previous = post;
        g_autofree char *whole = post_whole_text (post);

        switch (fuzzy_match (f->fuzzy, whole))
        {
        case FUZZY_EXACT:
            g_ptr_array_add (matches, (void *) post);
            break;
        case FUZZY_SIMILAR:
            g_ptr_array_insert (matches, similar++, (void *) post);
            break;
        default:
            break;
        }
    }
    return matches;
}

/* --------------------------------------------------------------------------------------------- */

/* The row of a match in a post longer than the feed, which is shown from its beginning */
static void
feed_search_show_row (WFeed *f, const post_t *post)
{
    const int lines = MAX (1, WIDGET (f)->rect.lines - 1);  // the last one has the search
    int found = -1;

    // The text itself, or else the first that is like it
    for (int i = 0; i < (int) f->rows->len; i++)
    {
        const row_t *row = g_ptr_array_index (f->rows, i);
        const fuzzy_match_t match = row->post == post && row->kind == ROW_TEXT && !row->preview
            ? fuzzy_match (f->fuzzy, row->text) : FUZZY_NONE;

        if (match == FUZZY_EXACT || (match != FUZZY_NONE && found < 0))
            found = i;
        if (match == FUZZY_EXACT)
            break;
    }
    if (found >= 0 && (found < f->top || found >= f->top + lines))
        f->top = CLAMP (found - lines / 3, 0, feed_max_top (f));
}

/* --------------------------------------------------------------------------------------------- */

/* Go to the match so many steps away from the selected post, or to the newest one */
static void
feed_search_go (WFeed *f, int step)
{
    g_autoptr (GPtrArray) matches = NULL;
    int count;
    int index = -1;

    fuzzy_free (f->fuzzy);
    f->fuzzy = fuzzy_new (f->search->str);
    matches = feed_search_matches (f);
    count = (int) matches->len;

    for (int i = 0; i < count; i++)
        if (g_strcmp0 (((const post_t *) g_ptr_array_index (matches, i))->id, f->selected_id) == 0)
            index = i;
    index = index < 0 ? count - 1 : (index + step + count) % count;

    f->search_count = (guint) count;
    f->search_match = count != 0 ? (guint) (count - index) : 0;
    if (count != 0)
    {
        const post_t *post = g_ptr_array_index (matches, index);

        g_autofree char *whole = post_whole_text (post);

        f->search_exact = fuzzy_match (f->fuzzy, whole) == FUZZY_EXACT;
        // What is found may be in the lines not shown.
        if (post->attachments != NULL && g_hash_table_add (f->opened, g_strdup (post->id)))
        {
            f->dragged = FALSE;
            feed_layout (f);
        }
        (void) feed_show_post (f, post->id);
        feed_search_show_row (f, post);
    }
    else
        feed_update_quick (f);
    widget_draw (WIDGET (f));
}

/* --------------------------------------------------------------------------------------------- */

void
feed_search_start (WFeed *f)
{
    const feed_anchor_t anchor = feed_anchor (f);

    if (f->search != NULL)
        return;

    f->search = g_string_new ("");
    f->search_len = 0;
    f->search_count = f->search_match = 0;
    f->search_top = f->top;
    g_free (f->search_selected);
    f->search_selected = g_steal_pointer (&f->selected_id);
    feed_update_quick (f);
    feed_to_anchor (f, &anchor);
    widget_draw (WIDGET (f));
}

/* --------------------------------------------------------------------------------------------- */

void
feed_search_stop (WFeed *f, gboolean restore)
{
    if (f->search == NULL)
        return;

    g_string_free (f->search, TRUE);
    f->search = NULL;
    if (restore || f->selected_id == NULL)
    {
        g_free (f->selected_id);
        f->selected_id = g_steal_pointer (&f->search_selected);
    }
    feed_update_quick (f);
    if (restore)
        f->top = CLAMP (f->search_top, 0, feed_max_top (f));
    g_clear_pointer (&f->search_selected, g_free);
    widget_draw (WIDGET (f));
}

/* --------------------------------------------------------------------------------------------- */

void
feed_search_key (WFeed *f, int key)
{
    if (quick_search_take_key (f->search, f->search_ch, sizeof (f->search_ch), &f->search_len, key))
    {
        // Another text has another best match.
        g_clear_pointer (&f->selected_id, g_free);
        feed_search_go (f, 0);
    }
}

/* --------------------------------------------------------------------------------------------- */

void
feed_search_step (WFeed *f, int direction)
{
    feed_search_go (f, direction);
}

/* --------------------------------------------------------------------------------------------- */

const char *
feed_search_text (const WFeed *f)
{
    return f->search != NULL ? f->search->str : NULL;
}

/* --------------------------------------------------------------------------------------------- */

gboolean
feed_search_found (const WFeed *f)
{
    return f->search_count != 0;
}
