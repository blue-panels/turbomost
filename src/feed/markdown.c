/* turbomost: the rows of the feed: Markdown of the posts, wrapped to the width. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "src/feed/private.h"

/* --------------------------------------------------------------------------------------------- */

void
row_free (gpointer data)
{
    row_t *r = data;

    g_free (r->text);
    g_free (r->time);
    g_free (r->styles);
    g_clear_pointer (&r->links, g_array_unref);
    g_free (r);
}

/* --------------------------------------------------------------------------------------------- */

row_t *
feed_row (WFeed *f, row_kind_t kind, char *text, char *time)
{
    row_t *r = g_new0 (row_t, 1);

    r->kind = kind;
    r->text = text;
    r->time = time;
    g_ptr_array_add (f->rows, r);
    return r;
}

/* --------------------------------------------------------------------------------------------- */

static char *
feed_clean (const char *text)
{
    char *valid = g_utf8_make_valid (text, -1);
    GString *s = g_string_new (NULL);
    const char *p;

    for (p = valid; *p != '\0'; p = g_utf8_next_char (p))
    {
        const gunichar c = g_utf8_get_char (p);

        if (c == '\t')
            g_string_append (s, "    ");
        else if (c == '\n' || !(g_unichar_iscntrl (c) || g_unichar_type (c) == G_UNICODE_FORMAT))
            g_string_append_unichar (s, c);
    }
    g_free (valid);
    return g_string_free (s, FALSE);
}

/* --------------------------------------------------------------------------------------------- */

static void
feed_link_free (gpointer data)
{
    feed_link_t *link = data;

    g_ref_string_release (link->target);
}

/* --------------------------------------------------------------------------------------------- */

static GArray *
feed_links_new (void)
{
    GArray *links = g_array_new (FALSE, FALSE, sizeof (feed_link_t));

    g_array_set_clear_func (links, feed_link_free);
    return links;
}

/* --------------------------------------------------------------------------------------------- */

void
feed_wrap_styled (WFeed *f, const char *line, const guint8 *styles, const GArray *links,
                  gboolean code, int width,
                  const post_t *post, int *text_row)
{
    const char *start = line;
    int join = FEED_JOIN_LINE;

    do
    {
        const char *p = start;
        const char *space = NULL;
        int cells = 0;

        while (*p != '\0')
        {
            const gunichar c = g_utf8_get_char (p);

            if (cells + str_term_char_width (p) > width && p != start)
                break;
            cells += str_term_char_width (p);
            if (!code && c == ' ' && p != start)
                space = p;
            p = g_utf8_next_char (p);
        }
        if (*p != '\0' && *p != ' ' && space != NULL)
            p = space;
        row_t *row = feed_row (f, ROW_TEXT, g_strndup (start, (gsize) (p - start)), NULL);

        if (styles != NULL && p > start)
            row->styles = g_memdup2 (styles + (start - line), (gsize) (p - start));
        for (guint i = 0; links != NULL && i < links->len; i++)
        {
            const feed_link_t *link = &g_array_index (links, feed_link_t, i);
            const gsize row_start = (gsize) (start - line);
            const gsize first = MAX (row_start, link->first);
            const gsize end = MIN ((gsize) (p - line), link->end);

            if (first < end)
            {
                feed_link_t clipped = { first - row_start, end - row_start,
                                        g_ref_string_acquire (link->target) };

                if (row->links == NULL)
                    row->links = feed_links_new ();
                g_array_append_val (row->links, clipped);
            }
        }
        row->post = post;
        row->text_row = (*text_row)++;
        row->join = join;
        start = p;
        join = FEED_JOIN_WORD;
        if (!code && *start == ' ')
        {
            start++;
            join = FEED_JOIN_SPACE;
        }
    }
    while (*start != '\0');
}

/* --------------------------------------------------------------------------------------------- */

void
feed_wrap (WFeed *f, const char *line, int width, const post_t *post, int *text_row)
{
    feed_wrap_styled (f, line, NULL, NULL, FALSE, width, post, text_row);
}

/* --------------------------------------------------------------------------------------------- */

static void
feed_markdown_append (GString *text, GByteArray *styles, const char *part, gsize length,
                      feed_style_t style)
{
    const guint start = styles->len;

    g_string_append_len (text, part, (gssize) length);
    if (length != 0)
    {
        g_byte_array_set_size (styles, start + (guint) length);
        memset (styles->data + start, style, length);
    }
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
feed_http_url (const char *target)
{
    g_autoptr (GUri) uri = g_uri_parse (target, G_URI_FLAGS_NONE, NULL);

    return uri != NULL && g_uri_get_host (uri) != NULL && *g_uri_get_host (uri) != '\0'
        && (g_ascii_strcasecmp (g_uri_get_scheme (uri), "https") == 0
            || g_ascii_strcasecmp (g_uri_get_scheme (uri), "http") == 0);
}

/* --------------------------------------------------------------------------------------------- */

static void
feed_markdown_line (WFeed *f, const char *line, int width, const post_t *post, int *text_row,
                    char *fence, gsize *fence_size)
{
    static const feed_style_t inline_styles[] = {
        FEED_PLAIN, FEED_CODE, FEED_BOLD, FEED_BOLD, FEED_ITALIC, FEED_ITALIC, FEED_LINK,
        FEED_PLAIN, FEED_LINK,
    };
    enum { LINK_LABEL = 7, LINK_TARGET = 8, BARE_URL = 9 };
    const char *lead = line;
    feed_style_t base = FEED_PLAIN;
    g_autoptr (GString) text = g_string_new (NULL);
    g_autoptr (GByteArray) styles = g_byte_array_new ();
    g_autoptr (GMatchInfo) match = NULL;
    g_autoptr (GArray) links = NULL;
    int offset = 0;

    while (lead - line < 3 && *lead == ' ')
        lead++;
    if (*lead == '`' || *lead == '~')
    {
        const char *end = lead;

        while (*end == *lead)
            end++;
        const gsize count = (gsize) (end - lead);

        if (*fence == '\0' && count >= 3)
        {
            *fence = *lead;
            *fence_size = count;
            return;
        }
        if (*fence == *lead && count >= *fence_size && end[strspn (end, " ")] == '\0')
        {
            *fence = '\0';
            return;
        }
    }
    if (*fence != '\0')
    {
        feed_markdown_append (text, styles, line, strlen (line), FEED_CODE);
        feed_wrap_styled (f, text->str, styles->data, NULL, TRUE, width, post, text_row);
        return;
    }

    const gsize hashes = strspn (lead, "#");
    if (hashes >= 1 && hashes <= 6 && lead[hashes] == ' ')
    {
        line = lead + hashes + 1;
        base = FEED_BOLD;
    }
    else if (lead[0] == '>' && (lead[1] == ' ' || lead[1] == '\0'))
    {
        line = lead + (lead[1] == ' ' ? 2 : 1);
        base = FEED_QUOTE;
        feed_markdown_append (text, styles, f->quote_char, strlen (f->quote_char), base);
        feed_markdown_append (text, styles, " ", 1, base);
    }
    else if ((lead[0] == '-' || lead[0] == '*' || lead[0] == '+') && lead[1] == ' ')
    {
        feed_markdown_append (text, styles, line, (gsize) (lead - line), base);
        feed_markdown_append (text, styles, f->bullet_char, strlen (f->bullet_char), base);
        feed_markdown_append (text, styles, " ", 1, base);
        line = lead + 2;
    }

    if (!g_regex_match (f->markdown_inline, line, 0, &match)
        && base == FEED_PLAIN && text->len == 0)
    {
        feed_wrap (f, line, width, post, text_row);
        return;
    }
    while (g_match_info_matches (match))
    {
        int start, end;

        g_match_info_fetch_pos (match, 0, &start, &end);
        feed_markdown_append (text, styles, line + offset, (gsize) (start - offset), base);
        for (guint group = 1; group <= G_N_ELEMENTS (inline_styles); group++)
        {
            int first, last;

            if (!g_match_info_fetch_pos (match, (int) group, &first, &last) || first < 0)
                continue;

            if (group == LINK_LABEL || group == BARE_URL)
            {
                int url_start = first, url_end = last;

                if (group == LINK_LABEL)
                    g_match_info_fetch_pos (match, LINK_TARGET, &url_start, &url_end);
                else
                    while (url_end > url_start && strchr (".,;!?:", line[url_end - 1]) != NULL)
                        url_end--;

                g_autofree char *url = g_strndup (line + url_start, (gsize) (url_end - url_start));
                const gboolean clickable = feed_http_url (url);
                const feed_style_t style = clickable ? FEED_LINK : base;
                feed_link_t link = { text->len, 0, NULL };

                if (group == LINK_LABEL)
                {
                    feed_markdown_append (text, styles, line + first, (gsize) (last - first), style);
                    feed_markdown_append (text, styles, " (", 2, base);
                }
                feed_markdown_append (text, styles, url, strlen (url), style);
                link.end = text->len;
                if (clickable)
                {
                    if (links == NULL)
                        links = feed_links_new ();
                    link.target = g_ref_string_new (url);
                    g_array_append_val (links, link);
                }
                if (group == LINK_LABEL)
                    feed_markdown_append (text, styles, ")", 1, base);
                else
                    feed_markdown_append (text, styles, line + url_end, (gsize) (last - url_end), base);
            }
            else
            {
                const feed_style_t style = inline_styles[group - 1];

                feed_markdown_append (text, styles, line + first, (gsize) (last - first),
                                      style == FEED_PLAIN ? base : style);
            }
            break;
        }
        offset = end;
        if (!g_match_info_next (match, NULL))
            break;
    }
    feed_markdown_append (text, styles, line + offset, strlen (line + offset), base);
    feed_wrap_styled (f, text->str, styles->data, links, FALSE, width, post, text_row);
}

/* --------------------------------------------------------------------------------------------- */

void
feed_post_files (WFeed *f, const post_t *post, int width, int *text_row)
{
    for (guint i = 0; post->files != NULL && i < post->files->len; i++)
    {
        const post_file_t *file = g_ptr_array_index (post->files, i);
        g_autofree char *name = model_label (file->name);
        g_autofree char *size = file->size > 0 ? g_format_size ((guint64) file->size) : NULL;
        g_autofree char *label = size != NULL ? g_strdup_printf ("%s %s (%s)", f->file_char, name, size)
                                              : g_strdup_printf ("%s %s", f->file_char, name);
        const gsize len = strlen (label);
        g_autofree guint8 *styles = g_malloc (len);
        g_autoptr (GArray) links = feed_links_new ();

        memset (styles, file->id != NULL ? FEED_LINK : FEED_PLAIN, len);
        if (file->id != NULL)
        {
            g_autofree char *target = g_strconcat (FEED_FILE_PREFIX, file->id, (char *) NULL);
            feed_link_t link = { 0, len, g_ref_string_new (target) };

            g_array_append_val (links, link);
        }
        feed_wrap_styled (f, label, styles, links, FALSE, width, post, text_row);
    }
}

/* --------------------------------------------------------------------------------------------- */

void
feed_post_text (WFeed *f, const post_t *post, int width, int *text_row)
{
    g_autofree char *text = feed_clean (post->text);
    g_auto (GStrv) lines = g_strsplit (text, "\n", -1);
    char fence = '\0';
    gsize fence_size = 0;

    for (char **line = lines; *line != NULL; line++)
        if (f->preview != NULL || post->id != NULL || post->pending_id != NULL)
            feed_markdown_line (f, *line, width, post, text_row, &fence, &fence_size);
        else
            feed_wrap (f, *line, width, post, text_row);
}

/* --------------------------------------------------------------------------------------------- */

void
feed_post_reactions (WFeed *f, const post_t *post, int width, int *text_row)
{
    g_autoptr (GPtrArray) names = g_ptr_array_new ();
    g_autoptr (GArray) counts = g_array_new (FALSE, TRUE, sizeof (guint));
    g_autoptr (GString) line = g_string_new (NULL);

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
    for (guint i = 0; i < names->len; i++)
    {
        const char *name = g_ptr_array_index (names, i);
        const char *symbol = emoji_by_name (name);
        g_autofree char *label = model_label (name);

        if (line->len != 0)
            g_string_append (line, "  ");
        if (symbol != NULL)
            g_string_append (line, symbol);
        else
            g_string_append_printf (line, ":%s:", label);
        g_string_append_printf (line, " %u", g_array_index (counts, guint, i));
    }
    if (line->len != 0)
        feed_wrap (f, line->str, width, post, text_row);
}
