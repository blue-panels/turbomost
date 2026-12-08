/* turbomost: a Mattermost client on the widgets of bluerig.  GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <limits.h>
#include <string.h>

#include "lib/global.h"
#include "lib/skin.h"
#include "lib/strutil.h"
#include "lib/tty/key.h"
#include "lib/tty/tty.h"
#include "lib/widget.h"
#include "lib/widget/quicksearch.h"
#include "lib/widget/scrollbar.h"

#include "browser.h"
#include "feed.h"
#include "fuzzy.h"
#include "keymap.h"
#include "skin-color.h"

/* No link of a message begins so: those have http and https only. */
#define FEED_FILE_PREFIX "file-id:"

typedef enum
{
    ROW_BLANK,
    ROW_DAY,
    ROW_HEAD,
    ROW_TEXT
} row_kind_t;

typedef enum
{
    FEED_PLAIN,
    FEED_BOLD,
    FEED_ITALIC,
    FEED_CODE,
    FEED_LINK,
    FEED_QUOTE,
    FEED_REPLY,
    FEED_STYLE_COUNT,
} feed_style_t;

typedef struct
{
    gsize first, end;
    char *target;
} feed_link_t;

typedef struct
{
    row_kind_t kind;
    char *text;
    char *time;  // of ROW_HEAD
    GArray *links;
    guint8 *styles;  // one style per UTF-8 byte of a formatted text row
    const post_t *post;
    int text_row;
} row_t;

struct WFeed
{
    Widget widget;
    const GPtrArray *posts;
    post_t *preview;
    char *root_id;
    char *selected_id;
    int selection_color;
    int name_color;
    int time_color;
    int found_color;
    int search_color;
    GPtrArray *rows;  // row_t, made for the width
    int top;
    WScrollBar *bar;
    int hover_x, hover_y;
    int reply_hover_color;
    char *selected_char;
    char *bullet_char;
    char *file_char;
    GString *search;
    char search_ch[MB_LEN_MAX];
    int search_len;
    fuzzy_t *fuzzy;
    gboolean search_exact;
    guint search_match, search_count;  // from 1, the newest first; 0 for none
    int search_top;
    char *search_selected;
    char quote_char[7];  // a UTF-8 character of the frames
    GRegex *markdown_inline;
    int markdown_colors[FEED_STYLE_COUNT];
};

/* --------------------------------------------------------------------------------------------- */

static void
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

static row_t *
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

static void
feed_wrap_styled (WFeed *f, const char *line, const guint8 *styles, const GArray *links,
                  gboolean code, int width,
                  const post_t *post, int *text_row)
{
    const char *start = line;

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
        start = p;
        if (!code && *start == ' ')
            start++;
    }
    while (*start != '\0');
}

/* --------------------------------------------------------------------------------------------- */

static void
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

static void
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

static void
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

static int
feed_max_top (const WFeed *f)
{
    return MAX (0, (int) f->rows->len - CONST_WIDGET (f)->rect.lines);
}

/* --------------------------------------------------------------------------------------------- */

static void
feed_layout (WFeed *f)
{
    const int width = MAX (1, WIDGET (f)->rect.cols - 4);
    char *last_day = NULL;
    const post_t *prev = NULL;
    guint i;
    g_autoptr (GHashTable) replies = NULL;

    if (f->root_id == NULL && f->posts != NULL)
    {
        replies = g_hash_table_new (g_str_hash, g_str_equal);
        for (i = 0; i < f->posts->len; i++)
        {
            const post_t *p = g_ptr_array_index (f->posts, i);

            if (p->root_id != NULL && !p->deleted)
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

        if (new_day)
            feed_row (f, ROW_DAY, g_strdup (day), NULL);
        if (new_day || prev == NULL || strcmp (prev->author, p->author) != 0
            || p->time_ms - prev->time_ms > 300000)
        {
            if (!new_day)
                feed_row (f, ROW_BLANK, NULL, NULL);
            row_t *heading = feed_row (f, ROW_HEAD, model_label (p->author), g_date_time_format (t, "%H:%M"));

            heading->post = p;
            heading->text_row = -1;
        }
        if (*p->text != '\0' || p->files == NULL)
            feed_post_text (f, p, width, &text_row);
        feed_post_files (f, p, width, &text_row);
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

        g_free (last_day);
        last_day = day;
        g_date_time_unref (t);
        prev = p;
    }
    g_free (last_day);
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

        while (*end != '\0' && row->styles[end - row->text] == style)
            end++;
        g_autofree char *run = g_strndup (p, (gsize) (end - p));
        const int cells = str_term_width1 (run);

        if (width <= 0)
            break;
        tty_setcolor (hovered && style == FEED_REPLY ? f->reply_hover_color : f->markdown_colors[style]);
        tty_print_string (cells <= width ? run : str_term_trim (run, width));
        width -= cells;
        p = end;
    }
}

/* --------------------------------------------------------------------------------------------- */

static int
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

static void
feed_draw_matches (const WFeed *f, const row_t *row, int y, int width)
{
    const char *start, *end = row->text;

    if (f->search == NULL || f->search->len == 0 || row->post == NULL
        || fuzzy_match (f->fuzzy, row->post->text) == FUZZY_NONE)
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

static void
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
                tty_print_string (str_term_trim (row->text, r->cols - 9));
                tty_setcolor (f->time_color);
                tty_print_string ("  ");
                tty_print_string (row->time);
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
    }

    if (max > 0)
    {
        const int bar_x = r->x + r->cols - 1;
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
    f->top = CLAMP (to, 0, feed_max_top (f));
    widget_draw (WIDGET (f));
    // Older posts would pull the thumb from under the mouse.
    if (to <= 0 && WIDGET (f)->owner != NULL && !scrollbar_held (f->bar))
        (void) send_message (WIDGET (f)->owner, f, MSG_NOTIFY, 0, NULL);
}

/* --------------------------------------------------------------------------------------------- */

static void
feed_select_post (WFeed *f, const post_t *post)
{
    if (post == NULL || post->id == NULL || g_strcmp0 (post->id, f->selected_id) == 0)
        return;

    g_free (f->selected_id);
    f->selected_id = g_strdup (post->id);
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
            const int lines = WIDGET (f)->rect.lines;

            if (i < f->top)
                f->top = i;
            else if (i >= f->top + lines)
                f->top = i - lines + 1;
            feed_select_post (f, row->post);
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
        if (!feed_step_post (f, -1))
            feed_scroll (f, f->top - 1);
        return MSG_HANDLED;
    case CK_Down:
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
        const gboolean bottom = f->top >= feed_max_top (f);

        w->rect = *(WRect *) data;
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
        g_free (f->root_id);
        g_free (f->selected_id);
        g_free (f->selected_char);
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

const char *
feed_link_at (const WFeed *f, int x, int y)
{
    const int cols = CONST_WIDGET (f)->rect.cols;

    if (x < 1 || x >= cols - 1 || y < 0 || y >= CONST_WIDGET (f)->rect.lines
        || f->top + y >= (int) f->rows->len)
        return NULL;

    const row_t *row = g_ptr_array_index (f->rows, f->top + y);
    const char *p = row->text;
    int cell = 1;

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

    if (msg == MSG_MOUSE_DOWN)
    {
        if (feed_link_at (f, event->x, event->y) == NULL)
            widget_select (w);
    }
    else if (msg == MSG_MOUSE_CLICK && (event->buttons & GPM_B_LEFT) != 0
             && event->y >= 0 && event->y < w->rect.lines
             && f->top + event->y < (int) f->rows->len)
    {
        const row_t *row = g_ptr_array_index (f->rows, f->top + event->y);

        const char *target = feed_link_at (f, event->x, event->y);

        if (target != NULL && g_str_has_prefix (target, FEED_FILE_PREFIX))
        {
            feed_select_post (f, row->post);
            send_message (w->owner, f, MSG_NOTIFY, FEED_NOTIFY_FILE,
                          (void *) (target + strlen (FEED_FILE_PREFIX)));
        }
        else if (target != NULL)
            browser_open (target);
        else if (row->post != NULL)
        {
            feed_select_post (f, row->post);
            if (event->count == GPM_DOUBLE || feed_reply_hit (f, event->x, event->y))
                send_message (w->owner, f, MSG_NOTIFY, 0, (void *) row->post);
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
    g_free (f->selected_char);
    f->selected_char = mc_skin_get ("widget-editor", "chat-selected-char", "|");
    g_free (f->bullet_char);
    f->bullet_char = mc_skin_get ("widget-editor", "chat-bullet-char", "*");
    g_free (f->file_char);
    f->file_char = mc_skin_get ("widget-editor", "chat-file-char", "+");
    f->quote_char[g_unichar_to_utf8 (mc_tty_frm[MC_TTY_FRM_VERT], f->quote_char)] = '\0';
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

    g_free (f->selected_id);
    f->selected_id = g_strdup (id);
    if (first < f->top || last >= f->top + lines)
        f->top = CLAMP (first - lines / 3, 0, feed_max_top (f));
    widget_draw (WIDGET (f));
    return TRUE;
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
        switch (fuzzy_match (f->fuzzy, post->text))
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

        f->search_exact = fuzzy_match (f->fuzzy, post->text) == FUZZY_EXACT;
        (void) feed_show_post (f, post->id);
    }
    widget_draw (WIDGET (f));
}

/* --------------------------------------------------------------------------------------------- */

void
feed_search_start (WFeed *f)
{
    if (f->search != NULL)
        return;

    f->search = g_string_new ("");
    f->search_len = 0;
    f->search_count = f->search_match = 0;
    f->search_top = f->top;
    g_free (f->search_selected);
    f->search_selected = g_steal_pointer (&f->selected_id);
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

/* --------------------------------------------------------------------------------------------- */

void
feed_select_at (WFeed *f, int y)
{
    if (y >= 0 && y < WIDGET (f)->rect.lines && f->top + y < (int) f->rows->len)
    {
        const row_t *row = g_ptr_array_index (f->rows, f->top + y);

        feed_select_post (f, row->post);
    }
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

void
feed_set_posts (WFeed *f, const GPtrArray *posts)
{
    if (f->posts != posts)
    {
        feed_search_stop (f, FALSE);
        g_clear_pointer (&f->selected_id, g_free);
    }
    f->posts = posts;
    feed_layout (f);
    f->top = feed_max_top (f);
    widget_draw (WIDGET (f));
}

/* --------------------------------------------------------------------------------------------- */

void
feed_changed (WFeed *f)
{
    const gboolean bottom = f->top >= feed_max_top (f);

    feed_layout (f);
    f->top = bottom ? feed_max_top (f) : MIN (f->top, feed_max_top (f));
    widget_draw (WIDGET (f));
}

/* --------------------------------------------------------------------------------------------- */

void
feed_history_changed (WFeed *f)
{
    const post_t *anchor = NULL;
    int offset = 0;
    int text_row = 0;
    int i;

    for (i = f->top; i < (int) f->rows->len; i++)
    {
        const row_t *row = g_ptr_array_index (f->rows, i);

        if (row->post != NULL)
        {
            anchor = row->post;
            offset = i - f->top;
            text_row = row->text_row;
            break;
        }
    }

    feed_layout (f);
    for (i = 0; anchor != NULL && i < (int) f->rows->len; i++)
    {
        const row_t *row = g_ptr_array_index (f->rows, i);

        if (row->post == anchor && row->text_row == text_row)
        {
            f->top = i - offset;
            break;
        }
    }
    f->top = CLAMP (f->top, 0, feed_max_top (f));
    widget_draw (WIDGET (f));
}
