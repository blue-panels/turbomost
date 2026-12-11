/* turbomost: text with the marks of a terminal, made into text and its attributes. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <stdlib.h>
#include <string.h>

#include "terminal-text.h"

typedef struct
{
    GString *text;
    GByteArray *attrs;  // tt_attr_t
    GArray *links;
    tt_attr_t pen;
    char *link;         // the target an open OSC 8 link has, NULL outside one
    gsize link_first;
    gsize last;         // where the last character begins, for an overstrike
} tt_state_t;

/* --------------------------------------------------------------------------------------------- */

static void
tt_link_clear (gpointer data)
{
    g_free (((tt_link_t *) data)->target);
}

/* --------------------------------------------------------------------------------------------- */

void
tt_line_free (gpointer data)
{
    tt_line_t *line = data;

    g_free (line->text);
    g_free (line->attrs);
    if (line->links != NULL)
        g_array_unref (line->links);
    g_free (line);
}

/* --------------------------------------------------------------------------------------------- */

/* Whether a character is shown: no control, C0 or C1, and no mark of the direction of text, which
   could make a name or an address read otherwise. The joiners of emoji stay. */
static gboolean
tt_shown (const char *ch)
{
    const gunichar u = g_utf8_get_char (ch);

    if (u < ' ' || u == 0x7f || (u >= 0x80 && u < 0xa0))
        return FALSE;
    if (u == 0x200c || u == 0x200d)
        return TRUE;
    return g_unichar_type (u) != G_UNICODE_FORMAT;
}

/* --------------------------------------------------------------------------------------------- */

static void
tt_put (tt_state_t *st, const char *ch, gsize len, tt_attr_t attr)
{
    st->last = st->text->len;
    g_string_append_len (st->text, ch, (gssize) len);
    for (gsize i = 0; i < len; i++)
        g_byte_array_append (st->attrs, (const guint8 *) &attr, sizeof (attr));
}

/* --------------------------------------------------------------------------------------------- */

static void
tt_close_link (tt_state_t *st)
{
    if (st->link != NULL && st->text->len > st->link_first)
    {
        tt_link_t link = { st->link_first, st->text->len, g_steal_pointer (&st->link) };

        g_array_append_val (st->links, link);
    }
    g_clear_pointer (&st->link, g_free);
}

/* --------------------------------------------------------------------------------------------- */

static tt_line_t *
tt_finish_line (tt_state_t *st)
{
    tt_line_t *line = g_new0 (tt_line_t, 1);
    char *open = st->link != NULL ? g_strdup (st->link) : NULL;

    // A link goes on in the next line.
    tt_close_link (st);
    line->text = g_string_free (st->text, FALSE);
    line->attrs = (tt_attr_t *) g_byte_array_free (st->attrs, FALSE);
    line->links = st->links;
    st->text = g_string_new (NULL);
    st->attrs = g_byte_array_new ();
    st->links = g_array_new (FALSE, FALSE, sizeof (tt_link_t));
    g_array_set_clear_func (st->links, tt_link_clear);
    st->link = open;
    st->link_first = 0;
    st->last = 0;
    return line;
}

/* --------------------------------------------------------------------------------------------- */

/* A color of SGR from @p on: 5;n or 2;r;g;b; the parameters it took */
static int
tt_extended_color (const int *p, int left, gint32 *color)
{
    if (left >= 2 && p[0] == 5)
    {
        *color = CLAMP (p[1], 0, 255);
        return 2;
    }
    if (left >= 4 && p[0] == 2)
    {
        *color = TT_COLOR_RGB | (CLAMP (p[1], 0, 255) << 16) | (CLAMP (p[2], 0, 255) << 8)
            | CLAMP (p[3], 0, 255);
        return 4;
    }
    return left;
}

/* --------------------------------------------------------------------------------------------- */

static void
tt_sgr (tt_attr_t *pen, const char *params, gsize len)
{
    int p[32];
    int count = 0;
    const char *s = params;
    const char *end = params + len;

    while (s <= end && count < (int) G_N_ELEMENTS (p))
    {
        p[count++] = (int) strtol (s, NULL, 10);
        while (s < end && *s != ';' && *s != ':')
            s++;
        s++;
    }
    // An empty list is a reset.
    if (count == 0)
        p[count++] = 0;

    for (int i = 0; i < count; i++)
    {
        const int n = p[i];

        if (n == 0)
        {
            pen->flags = 0;
            pen->fg = pen->bg = TT_COLOR_NONE;
        }
        else if (n == 1)
            pen->flags |= TT_BOLD;
        else if (n == 3)
            pen->flags |= TT_ITALIC;
        else if (n == 4)
            pen->flags |= TT_UNDERLINE;
        else if (n == 7)
            pen->flags |= TT_REVERSE;
        else if (n == 9)
            pen->flags |= TT_STRIKE;
        else if (n == 22)
            pen->flags &= ~TT_BOLD;
        else if (n == 23)
            pen->flags &= ~TT_ITALIC;
        else if (n == 24)
            pen->flags &= ~TT_UNDERLINE;
        else if (n == 27)
            pen->flags &= ~TT_REVERSE;
        else if (n == 29)
            pen->flags &= ~TT_STRIKE;
        else if (n >= 30 && n <= 37)
            pen->fg = n - 30;
        else if (n >= 90 && n <= 97)
            pen->fg = n - 90 + 8;
        else if (n == 39)
            pen->fg = TT_COLOR_NONE;
        else if (n >= 40 && n <= 47)
            pen->bg = n - 40;
        else if (n >= 100 && n <= 107)
            pen->bg = n - 100 + 8;
        else if (n == 49)
            pen->bg = TT_COLOR_NONE;
        else if (n == 38 || n == 48)
            i += tt_extended_color (p + i + 1, count - i - 1, n == 38 ? &pen->fg : &pen->bg);
    }
}

/* --------------------------------------------------------------------------------------------- */

/* ESC at @p: a sequence understood changes the state; the bytes it took, unknown ones too */
static gsize
tt_escape (tt_state_t *st, const char *p)
{
    if (p[1] == '[')
    {
        // CSI: parameters, intermediates, a final byte of @ to ~
        gsize i = 2;

        while (p[i] != '\0' && (p[i] < '@' || p[i] > '~'))
            i++;
        if (p[i] == 'm')
            tt_sgr (&st->pen, p + 2, i - 2);
        return p[i] != '\0' ? i + 1 : i;
    }
    if (p[1] == ']')
    {
        // OSC up to ST (ESC \) or BEL; only 8, a link, is kept
        gsize i = 2;
        gsize stop;

        while (p[i] != '\0' && p[i] != '\a' && !(p[i] == '\033' && p[i + 1] == '\\'))
            i++;
        stop = i;
        if (strncmp (p + 2, "8;", 2) == 0)
        {
            const char *uri = memchr (p + 4, ';', stop > 4 ? stop - 4 : 0);

            tt_close_link (st);
            if (uri != NULL && (gsize) (uri + 1 - p) < stop)
            {
                g_autofree char *target = g_strndup (uri + 1, stop - (gsize) (uri + 1 - p));

                gboolean clean = *target != '\0';

                // A target with control characters in it is no link.
                for (const char *t = target; *t != '\0' && clean; t++)
                    clean = (guchar) *t >= ' ' && *t != 0x7f;
                if (clean)
                {
                    st->link = g_steal_pointer (&target);
                    st->link_first = st->text->len;
                }
            }
        }
        if (p[stop] == '\a')
            return stop + 1;
        return p[stop] != '\0' ? stop + 2 : stop;
    }
    // Another escape: it and the character after it, a whole one
    return p[1] != '\0' ? (gsize) (g_utf8_next_char (p + 1) - p) : 1;
}

/* --------------------------------------------------------------------------------------------- */

/* A backspace: the character before is struck over with the one after. The same character is
   bold, an underscore under it underlines it. */
static gsize
tt_overstrike (tt_state_t *st, const char *p)
{
    const char *next = p + 1;
    const char *after;
    tt_attr_t *attrs;
    gsize prev_len;

    if (st->text->len == 0 || *next == '\0' || (guchar) *next < ' ')
        return 1;
    after = g_utf8_next_char (next);
    if (!tt_shown (next))
        return 1 + (gsize) (after - next);
    prev_len = st->text->len - st->last;
    attrs = (tt_attr_t *) st->attrs->data;
    if (prev_len == 1 && st->text->str[st->last] == '_')
    {
        // _\bc: the underscore gives way to the character, underlined
        tt_attr_t attr = attrs[st->last];

        g_string_truncate (st->text, st->last);
        g_byte_array_set_size (st->attrs, (guint) (st->last * sizeof (tt_attr_t)));
        attr.flags |= TT_UNDERLINE;
        tt_put (st, next, (gsize) (after - next), attr);
    }
    else if ((gsize) (after - next) == prev_len && memcmp (st->text->str + st->last, next, prev_len) == 0)
    {
        for (gsize i = st->last; i < st->text->len; i++)
            attrs[i].flags |= TT_BOLD;
    }
    return 1 + (gsize) (after - next);
}

/* --------------------------------------------------------------------------------------------- */

GPtrArray *
tt_decode (const char *input)
{
    GPtrArray *lines = g_ptr_array_new_with_free_func (tt_line_free);
    g_autofree char *valid = g_utf8_make_valid (input, -1);
    tt_state_t st = { g_string_new (NULL), g_byte_array_new (), NULL,
                      { 0, TT_COLOR_NONE, TT_COLOR_NONE }, NULL, 0, 0 };
    const char *p = valid;

    st.links = g_array_new (FALSE, FALSE, sizeof (tt_link_t));
    g_array_set_clear_func (st.links, tt_link_clear);
    while (*p != '\0')
    {
        const guchar c = (guchar) *p;

        if (c == '\033')
            p += tt_escape (&st, p);
        else if (c == '\b')
            p += tt_overstrike (&st, p);
        else if (c == '\n')
        {
            g_ptr_array_add (lines, tt_finish_line (&st));
            p++;
        }
        else if (c < ' ' || c == 0x7f)
            p++;
        else
        {
            const char *next = g_utf8_next_char (p);

            if (tt_shown (p))
                tt_put (&st, p, (gsize) (next - p), st.pen);
            p = next;
        }
    }
    // The text ends with a new line, which leaves no line after it.
    if (st.text->len != 0 || st.link != NULL)
        g_ptr_array_add (lines, tt_finish_line (&st));
    g_string_free (st.text, TRUE);
    g_byte_array_free (st.attrs, TRUE);
    g_array_unref (st.links);
    g_free (st.link);
    return lines;
}
