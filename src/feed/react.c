/* turbomost: the reactions under the messages of the feed. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "src/feed/private.h"

/* What the message selected can be given with one click */
static const char *const quick_names[] = { "+1", "white_check_mark", "smile", "tada", "heart" };

typedef struct
{
    GString *text;
    GByteArray *styles;
    GArray *links;
} buttons_t;

/* --------------------------------------------------------------------------------------------- */

/* One more button of the row. An offer is no part of the message: it is not copied, and the gap
   before it is a part of it, for an easier click. */
static void
buttons_add (buttons_t *b, const char *label, feed_style_t style, const char *name, gboolean offer)
{
    const gsize before = b->text->len;
    const gsize gap = before != 0 ? 2 : 0;
    g_autofree char *target = g_strconcat (FEED_REACT_PREFIX, name, (char *) NULL);
    feed_link_t link = { before + (offer ? 0 : gap), 0, NULL, NULL };

    if (gap != 0)
        g_string_append (b->text, "  ");
    g_string_append (b->text, label);
    g_byte_array_set_size (b->styles, (guint) b->text->len);
    memset (b->styles->data + before, FEED_PLAIN, gap);
    memset (b->styles->data + before + gap, style, b->text->len - before - gap);

    link.end = b->text->len;
    link.target = g_ref_string_new (target);
    if (offer)
        link.copy = g_ref_string_new ("");
    g_array_append_val (b->links, link);
}

/* --------------------------------------------------------------------------------------------- */

void
feed_post_reactions (WFeed *f, const post_t *post, int width, int *text_row)
{
    g_autoptr (GPtrArray) names = g_ptr_array_new ();
    g_autoptr (GArray) counts = g_array_new (FALSE, TRUE, sizeof (guint));
    g_autoptr (GString) text = g_string_new (NULL);
    g_autoptr (GByteArray) styles = g_byte_array_new ();
    g_autoptr (GArray) links = feed_links_new ();
    buttons_t buttons = { text, styles, links };

    // Each emoji once, with how many chose it, in the order they came
    for (guint i = 0; i < post->reactions->len; i++)
    {
        const char *name = ((const post_reaction_t *) g_ptr_array_index (post->reactions, i))->name;
        guint index;

        for (index = 0; index < names->len; index++)
            if (strcmp (g_ptr_array_index (names, index), name) == 0)
                break;
        if (index == names->len)
        {
            const guint zero = 0;

            g_ptr_array_add (names, (gpointer) name);
            g_array_append_val (counts, zero);
        }
        g_array_index (counts, guint, index)++;
    }
    // Each is a button that adds the same one of the user or takes it away; the own are in brackets.
    for (guint i = 0; i < names->len; i++)
    {
        const char *name = g_ptr_array_index (names, i);
        const char *symbol = emoji_by_name (name);
        const gboolean own = post_has_own_reaction (post, name);
        g_autofree char *label = model_label (name);
        g_autofree char *shown = symbol != NULL ? g_strdup (symbol) : g_strdup_printf (":%s:", label);
        g_autofree char *button = g_strdup_printf ("%s%s %u%s", own ? "[" : "", shown,
                                                   g_array_index (counts, guint, i), own ? "]" : "");

        buttons_add (&buttons, button, own ? FEED_BOLD : FEED_PLAIN, name, FALSE);
    }
    if (text->len == 0)
        return;
    feed_wrap_styled (f, text->str, styles->data, post->id != NULL ? links : NULL, FALSE, width, post,
                      text_row);
}

/* --------------------------------------------------------------------------------------------- */

/* The usual reactions, the same ones for each message for the hand to know their places: as many as
   there is place for, and the + for the rest */
static row_t *
feed_offer_new (const post_t *post, int width)
{
    GString *text = g_string_new (NULL);
    g_autoptr (GByteArray) styles = g_byte_array_new ();
    row_t *offer = g_new0 (row_t, 1);
    buttons_t buttons = { text, styles, feed_links_new () };

    for (guint i = 0; i < G_N_ELEMENTS (quick_names); i++)
    {
        const char *symbol = emoji_by_name (quick_names[i]);

        // with the + after it
        if (str_term_width1 (text->str) + str_term_width1 (symbol) + 5 <= width)
            buttons_add (&buttons, symbol, FEED_QUOTE, quick_names[i], TRUE);
    }
    buttons_add (&buttons, "+", FEED_QUOTE, "", TRUE);

    offer->kind = ROW_TEXT;
    offer->bar_color = -1;
    offer->styles = g_memdup2 (styles->data, styles->len);
    offer->links = buttons.links;
    offer->post = post;
    offer->text = g_string_free (text, FALSE);
    return offer;
}

/* --------------------------------------------------------------------------------------------- */

int
feed_offer_x (const row_t *row, int cols)
{
    return cols - 3 - str_term_width1 (row->offer->text);
}

/* --------------------------------------------------------------------------------------------- */

/* The offer of the selected post is at the right, in its last row with place for it. Where there is
   none it has a row of its own, in place of the empty one after the post if that is there, for the
   rest of the feed to stay where it is. */
static void
feed_add_offer (WFeed *f, const post_t *post)
{
    const int cols = WIDGET (f)->rect.cols;
    row_t *offer;
    int first = -1, at = -1;  // the row of its own comes before this one
    int end = 0;
    row_t *row;

    if (cols < 6)
        return;
    for (int i = 0; i < (int) f->rows->len; i++)
    {
        row = g_ptr_array_index (f->rows, i);
        if (row->post != post)
        {
            if (first >= 0)
                break;
            continue;
        }
        if (first < 0)
            first = i;
        if (!row->after_reactions)
            at = i + 1;
        end = i + 1;
    }
    if (at < 0)
        return;

    offer = feed_offer_new (post, cols - 4);
    for (int i = at - 1; i >= first; i--)
    {
        row = g_ptr_array_index (f->rows, i);
        row->offer = offer;
        if (feed_row_end (f, row) + 2 <= feed_offer_x (row, cols))
            return;
        row->offer = NULL;
    }

    if (end < (int) f->rows->len && ((const row_t *) g_ptr_array_index (f->rows, end))->kind == ROW_BLANK)
        g_ptr_array_remove_index (f->rows, (guint) end);
    else
        end = -1;
    row = feed_row (f, ROW_TEXT, g_strdup (""), NULL);
    row->post = post;
    row->text_row = -2;  // like no other row of the post
    row->quick = TRUE;
    row->took_gap = end >= 0;
    row->offer = offer;
    g_ptr_array_insert (f->rows, at, g_ptr_array_steal_index (f->rows, f->rows->len - 1));
}

/* --------------------------------------------------------------------------------------------- */

static void
feed_remove_offer (WFeed *f, guint index)
{
    row_t *row = g_ptr_array_index (f->rows, index);
    const post_t *post = row->post;
    const gboolean gap = row->took_gap;

    if (!row->quick)
    {
        g_clear_pointer (&row->offer, row_free);
        return;
    }
    g_ptr_array_remove_index (f->rows, index);
    if (!gap)
        return;
    while (index < f->rows->len && ((const row_t *) g_ptr_array_index (f->rows, index))->post == post)
        index++;
    (void) feed_row (f, ROW_BLANK, NULL, NULL);
    g_ptr_array_insert (f->rows, (gint) index, g_ptr_array_steal_index (f->rows, f->rows->len - 1));
}

/* --------------------------------------------------------------------------------------------- */

void
feed_update_quick (WFeed *f)
{
    const post_t *selected = NULL;
    int old = -1;

    for (guint i = 0; i < f->rows->len; i++)
    {
        const row_t *row = g_ptr_array_index (f->rows, i);

        if (row->offer != NULL)
            old = (int) i;
        if (selected == NULL && f->selected_id != NULL && row->post != NULL
            && row->post->delivery == POST_DELIVERED && !row->post->ephemeral && g_strcmp0 (row->post->id, f->selected_id) == 0)
            selected = row->post;
    }
    if (old >= 0 && ((const row_t *) g_ptr_array_index (f->rows, old))->post == selected)
        return;
    if (old >= 0)
        feed_remove_offer (f, (guint) old);
    if (selected != NULL)
        feed_add_offer (f, selected);
}
