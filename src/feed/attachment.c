/* turbomost: the attachments of bots and webhooks in the feed. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <stdlib.h>

#include "src/feed/private.h"

#include "lib/tty/color.h"

/* The rows of a text that are shown until it is opened */
#define SHOWN_ROWS 8
#define BAR "\xe2\x96\x8c"  // the left half of a cell

/* --------------------------------------------------------------------------------------------- */

static int
color_distance (int a, int b)
{
    int sum = 0;

    for (int shift = 0; shift <= 16; shift += 8)
    {
        const int d = ((a >> shift) & 0xff) - ((b >> shift) & 0xff);

        sum += d * d;
    }
    return sum;
}

/* --------------------------------------------------------------------------------------------- */

/* The bar in the color of the message, #RRGGBB or a word of Slack; where the terminal has fewer
   colors, in the nearest one of it. The bar of a quote stands for no color. */
static int
attachment_color (const WFeed *f, const char *color)
{
    static const struct
    {
        const char *name;
        int rgb;
    } basic[] = {
        { "red", 0xcd0000 },        { "brightred", 0xff0000 },     { "green", 0x00cd00 },
        { "brightgreen", 0x00ff00 }, { "yellow", 0xffff00 },       { "brown", 0xcd8000 },
        { "blue", 0x0000ee },       { "brightblue", 0x5c5cff },    { "magenta", 0xcd00cd },
        { "cyan", 0x00cdcd },       { "lightgray", 0xc0c0c0 },     { "gray", 0x7f7f7f },
    };
    char name[16];
    const char *digits;
    char *end;
    int rgb;
    tty_color_pair_t pair = { name, (char *) tty_color_pair_background (EDITOR_NORMAL_COLOR), NULL, 0 };

    if (color == NULL)
        return f->markdown_colors[FEED_QUOTE];
    if (strcmp (color, "good") == 0)
        color = "#00c100";
    else if (strcmp (color, "warning") == 0)
        color = "#dede01";
    else if (strcmp (color, "danger") == 0)
        color = "#e40303";
    digits = *color == '#' ? color + 1 : color;
    if (strlen (digits) != 6 || strspn (digits, "0123456789abcdefABCDEF") != 6)
        return f->markdown_colors[FEED_QUOTE];
    rgb = (int) strtol (digits, &end, 16);

    // A pair of colors is kept until the end: as many shades as the eye tells, not as messages have
    if (tty_use_truecolors (NULL))
        g_snprintf (name, sizeof (name), "#%06X", (guint) (((rgb >> 4) & 0x0f0f0f) * 0x11));
    else if (tty_use_256colors (NULL))
    {
        static const int levels[] = { 0, 95, 135, 175, 215, 255 };
        int index = 16;

        for (int shift = 16; shift >= 0; shift -= 8)
        {
            const int part = (rgb >> shift) & 0xff;
            int best = 0;

            for (int i = 1; i < (int) G_N_ELEMENTS (levels); i++)
                if (abs (levels[i] - part) < abs (levels[best] - part))
                    best = i;
            index += best * (shift == 16 ? 36 : shift == 8 ? 6 : 1);
        }
        g_snprintf (name, sizeof (name), "color%d", index);
    }
    else
    {
        guint best = 0;

        for (guint i = 1; i < G_N_ELEMENTS (basic); i++)
            if (color_distance (rgb, basic[i].rgb) < color_distance (rgb, basic[best].rgb))
                best = i;
        g_strlcpy (name, basic[best].name, sizeof (name));
    }
    return tty_try_alloc_color_pair (&pair, FALSE);
}

/* --------------------------------------------------------------------------------------------- */

/* Lines of one style, all of them a link if there is a target */
static void
attachment_lines (WFeed *f, const char *text, feed_style_t style, const char *target, int width,
                  const post_t *post, int *text_row)
{
    g_autofree char *clean = feed_clean (text);
    g_auto (GStrv) lines = g_strsplit (clean, "\n", -1);

    for (char **line = lines; *line != NULL; line++)
    {
        const gsize len = strlen (*line);
        g_autofree guint8 *styles = g_malloc (len + 1);
        g_autoptr (GArray) links = feed_links_new ();

        memset (styles, style, len + 1);
        if (target != NULL)
        {
            feed_link_t link = { 0, len, g_ref_string_new (target), NULL };

            g_array_append_val (links, link);
        }
        feed_wrap_styled (f, *line, styles, links, FALSE, width, post, text_row);
    }
}

/* --------------------------------------------------------------------------------------------- */

/* The row that opens or closes the long texts of a post */
static void
attachment_more (WFeed *f, const char *label, int width, const post_t *post, int *text_row)
{
    g_autofree char *target = g_strconcat (FEED_MORE_PREFIX, post->id, (char *) NULL);

    attachment_lines (f, label, FEED_REPLY, target, width, post, text_row);
}

/* --------------------------------------------------------------------------------------------- */

void
feed_post_attachments (WFeed *f, const post_t *post, int width, int *text_row)
{
    const int inner = MAX (1, width - 2);
    const gboolean open = post->id == NULL || g_hash_table_contains (f->opened, post->id);

    for (guint i = 0; post->attachments != NULL && i < post->attachments->len; i++)
    {
        const post_attachment_t *a = g_ptr_array_index (post->attachments, i);
        g_autofree char *key =
            g_strdup_printf ("attachment %s %u", post->id != NULL ? post->id : "", i);
        guint first, body;

        // What is said before it is not in the frame.
        if (a->pretext != NULL)
        {
            g_autofree char *pretext_key = g_strconcat (key, " pretext", (char *) NULL);

            feed_markdown (f, pretext_key, a->pretext, width, post, text_row);
        }
        else if (i != 0)
            feed_wrap (f, "", width, post, text_row);

        first = f->rows->len;
        if (a->site != NULL)
            attachment_lines (f, a->site, FEED_QUOTE, NULL, inner, post, text_row);
        if (a->title != NULL)
        {
            // A link of another kind could pass for a file or a button of the feed.
            const char *link = a->link != NULL && feed_http_url (a->link) ? a->link : NULL;

            attachment_lines (f, a->title, link != NULL ? FEED_LINK : FEED_BOLD, link, inner, post,
                              text_row);
        }
        body = f->rows->len;
        // A page tells of itself in plain text: Markdown would take its marks for its own.
        if (a->text != NULL && a->preview)
            attachment_lines (f, a->text, FEED_PLAIN, NULL, inner, post, text_row);
        else if (a->text != NULL)
            feed_markdown (f, key, a->text, inner, post, text_row);

        // One row more takes as much place as the row that tells of it.
        const guint rows = f->rows->len - body;

        if (rows > SHOWN_ROWS + 1 && !open)
        {
            g_autofree char *label = g_strdup_printf (_ ("... %u more lines (show more)"), rows - SHOWN_ROWS);

            g_ptr_array_set_size (f->rows, (gint) (body + SHOWN_ROWS));
            *text_row -= (int) (rows - SHOWN_ROWS);
            attachment_more (f, label, inner, post, text_row);
        }
        else if (rows > SHOWN_ROWS + 1 && post->id != NULL)
            attachment_more (f, _ ("Show less"), inner, post, text_row);
        if (a->footer != NULL)
            attachment_lines (f, a->footer, FEED_QUOTE, NULL, inner, post, text_row);
        feed_bar_rows (f, first, BAR, attachment_color (f, a->color));
        for (guint j = first; a->preview && j < f->rows->len; j++)
            ((row_t *) g_ptr_array_index (f->rows, j))->preview = TRUE;
    }
}

/* --------------------------------------------------------------------------------------------- */

void
feed_toggle_post (WFeed *f, const post_t *post)
{
    if (!g_hash_table_remove (f->opened, post->id))
        g_hash_table_add (f->opened, g_strdup (post->id));
    // The text selected would not be at the same rows of the post.
    f->dragged = FALSE;
    feed_layout (f);
    // Closed from its end, the post would be above the feed.
    for (int i = 0; i < f->top && i < (int) f->rows->len; i++)
        if (((const row_t *) g_ptr_array_index (f->rows, i))->post == post)
        {
            if (!g_hash_table_contains (f->opened, post->id))
                f->top = i;
            break;
        }
    f->top = CLAMP (f->top, 0, feed_max_top (f));
    widget_draw (WIDGET (f));
}
