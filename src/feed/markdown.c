/* turbomost: the rows of the feed: Markdown of the posts, wrapped to the width. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "src/feed/private.h"
#ifdef HAVE_LUA_MARKDOWN
#include "src/markdown/message.h"
#endif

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
    r->bar_color = -1;
    r->text = text;
    r->time = time;
    g_ptr_array_add (f->rows, r);
    return r;
}

/* --------------------------------------------------------------------------------------------- */

char *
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
    if (link->copy != NULL)
        g_ref_string_release (link->copy);
}

/* --------------------------------------------------------------------------------------------- */

GArray *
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
                                        g_ref_string_acquire (link->target),
                                        link->copy != NULL ? g_ref_string_acquire (link->copy) : NULL };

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

/* Text that is no code and no address: its :name: are emoji. */
static void
feed_markdown_text (GString *text, GByteArray *styles, const char *part, gsize length,
                    feed_style_t style)
{
    g_autofree char *shown = message_emoji (g_strndup (part, length));

    feed_markdown_append (text, styles, shown, strlen (shown), style);
}

/* --------------------------------------------------------------------------------------------- */

gboolean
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
        g_autofree char *shown = message_emoji (g_strdup (line));

        feed_wrap (f, shown, width, post, text_row);
        return;
    }
    while (g_match_info_matches (match))
    {
        int start, end;

        g_match_info_fetch_pos (match, 0, &start, &end);
        feed_markdown_text (text, styles, line + offset, (gsize) (start - offset), base);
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
                feed_link_t link = { text->len, 0, NULL, NULL };

                g_autofree char *shown = clickable ? message_short_url (url, group == LINK_LABEL)
                                                   : g_strdup (url);

                if (group == LINK_LABEL)
                {
                    feed_markdown_text (text, styles, line + first, (gsize) (last - first), style);
                    feed_markdown_append (text, styles, " (", 2, base);
                }
                feed_markdown_append (text, styles, shown, strlen (shown), style);
                link.end = text->len;
                if (clickable)
                {
                    if (links == NULL)
                        links = feed_links_new ();
                    link.target = g_ref_string_new (url);
                    // A copy has the whole address that the row shortens.
                    if (strcmp (shown, url) != 0)
                    {
                        g_autofree char *whole = group == LINK_LABEL
                            ? g_strdup_printf ("%.*s (%s", last - first, line + first, url) : g_strdup (url);

                        link.copy = g_ref_string_new (whole);
                    }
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

                // Code and a character escaped stay as they are written.
                if (style == FEED_BOLD || style == FEED_ITALIC)
                    feed_markdown_text (text, styles, line + first, (gsize) (last - first), style);
                else
                    feed_markdown_append (text, styles, line + first, (gsize) (last - first),
                                          style == FEED_PLAIN ? base : style);
            }
            break;
        }
        offset = end;
        if (!g_match_info_next (match, NULL))
            break;
    }
    feed_markdown_text (text, styles, line + offset, strlen (line + offset), base);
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
            feed_link_t link = { 0, len, g_ref_string_new (target), NULL };

            g_array_append_val (links, link);
        }
        feed_wrap_styled (f, label, styles, links, FALSE, width, post, text_row);
    }
}

/* --------------------------------------------------------------------------------------------- */

#ifdef HAVE_LUA_MARKDOWN
/* What the feed shows of a character the engine drew: the styles of the skin stand for its
   attributes, so that the messages take the colors of the skin as the rest does. */
static guint8
feed_style_of (const tt_attr_t *attr)
{
    if (attr->bg != TT_COLOR_NONE || (attr->flags & TT_UNDERLINE) != 0)
        return FEED_CODE;
    if ((attr->flags & TT_BOLD) != 0)
        return FEED_BOLD;
    if ((attr->flags & TT_ITALIC) != 0)
        return FEED_ITALIC;
    // A heading has a color of its own, the rest of the colors are for what is said aside.
    if (attr->fg == 10 || attr->fg == 14)
        return FEED_BOLD;
    if (attr->fg != TT_COLOR_NONE)
        return FEED_QUOTE;
    return FEED_PLAIN;
}

/* --------------------------------------------------------------------------------------------- */

/* Whether a character is of the frames the engine draws: of tables, code and quotes. The
   characters of drawing are; one of plain text, as a skin of | - + has, would be taken for one. */
static gboolean
feed_frame_char (const char *p)
{
    const gunichar c = g_utf8_get_char (p);

    return c >= 0x2500 && c <= 0x257f;
}

/* --------------------------------------------------------------------------------------------- */

/* What a copy takes of each link the engine drew: the whole address of one shown short, the
   label and the address of another. A link wrapped over rows has one, in each of them; a list for
   all the links of @lines in their order. */
static GPtrArray *
feed_link_copies (const GPtrArray *lines)
{
    GPtrArray *copies = g_ptr_array_new_with_free_func ((GDestroyNotify) g_ref_string_release);
    g_autoptr (GString) shown = g_string_new (NULL);
    const char *target = NULL;
    guint group = 0;  // where the copies of the link being read start
    int last_line = -2;
    gboolean at_end = FALSE;

    for (guint i = 0; i <= lines->len; i++)
    {
        const tt_line_t *line = i < lines->len ? g_ptr_array_index ((GPtrArray *) lines, i) : NULL;

        for (guint j = 0; j <= (line != NULL ? line->links->len : 0); j++)
        {
            const tt_link_t *link = line != NULL && j < line->links->len
                ? &g_array_index (line->links, tt_link_t, j) : NULL;
            const gboolean goes_on = link != NULL && target != NULL && at_end && j == 0
                && (int) i == last_line + 1 && strcmp (link->target, target) == 0
                && line->text[strspn (line->text, " ")] != '\0'
                && link->first == strspn (line->text, " ");

            // A link that ends gives its copy to each of its pieces.
            // The end of a row is no end of it: it may go on in the next one.
            if (!goes_on && target != NULL && copies->len > group && (link != NULL || line == NULL))
            {
                g_autofree char *short_form = message_short_url (target, FALSE);
                g_autofree char *whole = strcmp (shown->str, short_form) == 0 || strcmp (shown->str, target) == 0
                    ? g_strdup (target) : g_strdup_printf ("%s (%s)", shown->str, target);
                char *copy = g_ref_string_new (whole);

                for (guint k = group; k < copies->len; k++)
                    copies->pdata[k] = g_ref_string_acquire (copy);
                g_ref_string_release (copy);
                // Given once: the next link starts a group of its own.
                group = copies->len;
            }
            if (link == NULL)
                continue;
            if (!goes_on)
            {
                group = copies->len;
                g_string_truncate (shown, 0);
                target = link->target;
            }
            g_string_append_len (shown, line->text + link->first, (gssize) (link->end - link->first));
            g_ptr_array_add (copies, NULL);
            last_line = (int) i;
            at_end = line->text[link->end + strspn (line->text + link->end, " ")] == '\0';
        }
    }
    return copies;
}

/* --------------------------------------------------------------------------------------------- */

/* A row of the bytes @first to @end of a line drawn, its styles and its links in it */
static void
feed_rich_row (WFeed *f, const char *text, const guint8 *styles, const GArray *links, gsize first,
               gsize end, int join, const post_t *post, int *text_row)
{
    row_t *row = feed_row (f, ROW_TEXT, g_strndup (text + first, end - first), NULL);

    if (end > first)
    {
        row->styles = g_malloc (end - first + 1);
        memcpy (row->styles, styles + first, end - first);
        row->styles[end - first] = FEED_PLAIN;
    }
    for (guint i = 0; links != NULL && i < links->len; i++)
    {
        const feed_link_t *link = &g_array_index (links, feed_link_t, i);
        const gsize from = MAX (first, link->first);
        const gsize to = MIN (end, link->end);

        if (from < to)
        {
            feed_link_t piece = { from - first, to - first, g_ref_string_acquire (link->target),
                                  link->copy != NULL ? g_ref_string_acquire (link->copy) : NULL };

            if (row->links == NULL)
                row->links = feed_links_new ();
            g_array_append_val (row->links, piece);
        }
    }
    row->post = post;
    row->text_row = (*text_row)++;
    row->join = join;
}

/* --------------------------------------------------------------------------------------------- */

/* The text drawn by lua-markdown, a row for each of its lines; one wider than the feed, as a long
   heading or a table that cannot be squeezed, goes on in the next rows. FALSE when it is not drawn
   so. */
static gboolean
feed_rich_text (WFeed *f, const char *key, const char *text, int width, const post_t *post,
                int *text_row)
{
    GPtrArray *lines = md_message_lines (key, text, width);
    g_autoptr (GPtrArray) copies = NULL;
    guint next_copy = 0;

    if (lines == NULL)
        return FALSE;
    copies = feed_link_copies (lines);
    for (guint i = 0; i < lines->len; i++)
    {
        const tt_line_t *line = g_ptr_array_index (lines, i);
        const gsize len = strlen (line->text);
        g_autofree guint8 *styles = g_malloc (len + 1);
        g_autoptr (GArray) links = feed_links_new ();
        gsize first = 0;
        int cells = 0;

        for (gsize j = 0; j < len; j++)
            styles[j] = feed_style_of (&line->attrs[j]);
        styles[len] = FEED_PLAIN;
        // The frames are grey, as the bar of a quote is: they hold the text, they are not it.
        for (const char *c = line->text; *c != '\0'; c = g_utf8_next_char (c))
            if (feed_frame_char (c) && styles[c - line->text] == FEED_PLAIN)
                memset (styles + (c - line->text), FEED_QUOTE, (gsize) (g_utf8_next_char (c) - c));
        for (guint j = 0; j < line->links->len; j++)
        {
            const tt_link_t *link = &g_array_index (line->links, tt_link_t, j);
            char *copy = g_ptr_array_index (copies, next_copy++);
            feed_link_t clickable = { link->first, link->end, NULL, NULL };

            // Only the web: a link of another kind stays text.
            if (!feed_http_url (link->target))
                continue;
            memset (styles + link->first, FEED_LINK, link->end - link->first);
            clickable.target = g_ref_string_new (link->target);
            clickable.copy = copy != NULL ? g_ref_string_acquire (copy) : NULL;
            g_array_append_val (links, clickable);
        }
        // The rows of the line, each no wider than the feed
        for (const char *c = line->text; *c != '\0'; c = g_utf8_next_char (c))
        {
            const int w = str_term_char_width (c);

            if (cells + w > width && cells != 0)
            {
                feed_rich_row (f, line->text, styles, links, first, (gsize) (c - line->text),
                               first == 0 ? FEED_JOIN_LINE : FEED_JOIN_WORD, post, text_row);
                first = (gsize) (c - line->text);
                cells = 0;
            }
            cells += w;
        }
        feed_rich_row (f, line->text, styles, links, first, len,
                       first == 0 ? FEED_JOIN_LINE : FEED_JOIN_WORD, post, text_row);
    }
    return TRUE;
}
#endif

/* --------------------------------------------------------------------------------------------- */

void
feed_post_text (WFeed *f, const post_t *post, int width, int *text_row)
{
    g_autofree char *text = feed_clean (post->text);
    g_auto (GStrv) lines = g_strsplit (text, "\n", -1);
    char fence = '\0';
    gsize fence_size = 0;

#ifdef HAVE_LUA_MARKDOWN
    if ((f->preview != NULL || post->id != NULL || post->pending_id != NULL)
        && feed_rich_text (f, post->id != NULL ? post->id : post->pending_id, text, width, post,
                           text_row))
        return;
#endif
    for (char **line = lines; *line != NULL; line++)
        if (f->preview != NULL || post->id != NULL || post->pending_id != NULL)
            feed_markdown_line (f, *line, width, post, text_row, &fence, &fence_size);
        else
            feed_wrap (f, *line, width, post, text_row);
}

/* --------------------------------------------------------------------------------------------- */

void
feed_markdown (WFeed *f, const char *key, const char *markdown, int width, const post_t *post,
               int *text_row)
{
    g_autofree char *text = feed_clean (markdown);
    g_auto (GStrv) lines = g_strsplit (text, "\n", -1);
    char fence = '\0';
    gsize fence_size = 0;

#ifdef HAVE_LUA_MARKDOWN
    if (feed_rich_text (f, key, text, width, post, text_row))
        return;
#else
    (void) key;
#endif
    for (char **line = lines; *line != NULL; line++)
        feed_markdown_line (f, *line, width, post, text_row, &fence, &fence_size);
}

/* --------------------------------------------------------------------------------------------- */

void
feed_bar_rows (WFeed *f, guint first, const char *bar_char, int color)
{
    g_autofree char *bar = g_strconcat (bar_char, " ", (char *) NULL);
    const gsize len = strlen (bar);

    for (guint i = first; i < f->rows->len; i++)
    {
        row_t *row = g_ptr_array_index (f->rows, i);
        const gsize text_len = strlen (row->text);
        char *text = g_strconcat (bar, row->text, (char *) NULL);
        guint8 *styles = g_malloc (len + text_len + 1);

        memset (styles, FEED_QUOTE, len);
        if (row->styles != NULL)
            memcpy (styles + len, row->styles, text_len);
        else
            memset (styles + len, FEED_PLAIN, text_len);
        styles[len + text_len] = FEED_PLAIN;
        g_free (row->text);
        row->text = text;
        g_free (row->styles);
        row->styles = styles;
        row->lead = (int) len;
        row->bar_color = color;
        for (guint j = 0; row->links != NULL && j < row->links->len; j++)
        {
            feed_link_t *link = &g_array_index (row->links, feed_link_t, j);

            link->first += len;
            link->end += len;
        }
    }
}

/* --------------------------------------------------------------------------------------------- */

void
feed_post_quote (WFeed *f, const post_t *post, int width, int *text_row)
{
    const post_quote_t *quoted = post->quote;
    const guint first = f->rows->len;
    const int inner = MAX (1, width - 2);
    g_autoptr (GDateTime) time = quoted->time_ms > 0
        ? g_date_time_new_from_unix_local (quoted->time_ms / 1000) : NULL;
    g_autoptr (GDateTime) now = g_date_time_new_now_local ();
    g_autofree char *author = model_label (quoted->author);
    g_autofree char *when = time == NULL ? NULL
        : g_date_time_format (time, g_date_time_get_year (time) == g_date_time_get_year (now)
                              && g_date_time_get_day_of_year (time) == g_date_time_get_day_of_year (now)
                              ? "%H:%M" : "%d.%m.%Y %H:%M");
    g_autoptr (GString) head = g_string_new (author);
    g_autoptr (GByteArray) styles = g_byte_array_new ();
    g_autofree char *key = g_strconcat ("quote ", post->id != NULL ? post->id : "", (char *) NULL);

    // The author and the time, as over a message
    g_byte_array_set_size (styles, (guint) head->len);
    memset (styles->data, FEED_BOLD, head->len);
    if (when != NULL)
    {
        const guint start = (guint) head->len;

        g_string_append_printf (head, "  %s", when);
        g_byte_array_set_size (styles, (guint) head->len);
        memset (styles->data + start, FEED_QUOTE, head->len - start);
    }
    feed_wrap_styled (f, head->str, styles->data, NULL, FALSE, inner, post, text_row);
    feed_markdown (f, key, quoted->text, inner, post, text_row);
    if (quoted->channel != NULL)
    {
        g_autofree char *where = g_strconcat ("~", quoted->channel, (char *) NULL);
        g_autofree guint8 *quiet = g_malloc (strlen (where));

        memset (quiet, FEED_QUOTE, strlen (where));
        feed_wrap_styled (f, where, quiet, NULL, FALSE, inner, post, text_row);
    }
    feed_bar_rows (f, first, f->quote_char, -1);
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
