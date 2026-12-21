/* turbomost: whether a text mentions someone, as the server finds mentions. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "lib/global.h"

#include "src/mentions.h"

/* --------------------------------------------------------------------------------------------- */

/* Whether @c may be in a word or a name: letters, digits, and for a name . _ - */
static gboolean
mentions_word_char (gunichar c, gboolean name)
{
    return g_unichar_isalnum (c) || c == '_' || (name && (c == '.' || c == '-'));
}

/* --------------------------------------------------------------------------------------------- */

struct mentions_text
{
    char *text;
    GString *folded;  // the text in one case, as g_utf8_casefold () makes it
    GArray *from;     // gsize for each byte of it: where its letter begins in the text
    GArray *to;       // and where it ends
};

/* --------------------------------------------------------------------------------------------- */

mentions_text_t *
mentions_text_new (const char *text)
{
    mentions_text_t *t;

    if (text == NULL || !g_utf8_validate (text, -1, NULL))
        return NULL;
    t = g_new0 (mentions_text_t, 1);
    t->text = g_strdup (text);
    t->folded = g_string_sized_new (strlen (text));
    t->from = g_array_new (FALSE, FALSE, sizeof (gsize));
    t->to = g_array_new (FALSE, FALSE, sizeof (gsize));
    // Letter by letter, as the whole text is folded: ß is ss. ASCII folds to itself, lower.
    for (const char *at = t->text; *at != '\0';)
    {
        const char *next = g_utf8_next_char (at);
        const gsize first = (gsize) (at - t->text), last = (gsize) (next - t->text);
        const gsize before = t->folded->len;

        if ((guchar) *at < 0x80)
            g_string_append_c (t->folded, g_ascii_tolower (*at));
        else
        {
            g_autofree char *one = g_utf8_casefold (at, next - at);

            g_string_append (t->folded, one);
        }
        for (gsize k = before; k < t->folded->len; k++)
        {
            g_array_append_val (t->from, first);
            g_array_append_val (t->to, last);
        }
        at = next;
    }
    return t;
}

/* --------------------------------------------------------------------------------------------- */

void
mentions_text_free (mentions_text_t *t)
{
    if (t == NULL)
        return;
    g_free (t->text);
    g_string_free (t->folded, TRUE);
    g_array_unref (t->from);
    g_array_unref (t->to);
    g_free (t);
}

/* --------------------------------------------------------------------------------------------- */

/* Where @needle is next, from the byte @from of the text on, as letters of the text: @at to @after.
   Folded unless @exact, and then whole letters only. */
static gboolean
mentions_next (const mentions_text_t *t, const char *needle, gboolean exact, gsize from, gsize *at,
               gsize *after)
{
    const gsize length = strlen (needle);

    if (exact)
    {
        const char *found = strstr (t->text + from, needle);

        if (found == NULL)
            return FALSE;
        *at = (gsize) (found - t->text);
        *after = *at + length;
        return TRUE;
    }
    gsize first = 0, last = t->folded->len;

    // The first byte of the folded text that is of @from or after: the letters are in order.
    while (first < last)
    {
        const gsize middle = first + (last - first) / 2;

        if (g_array_index (t->from, gsize, middle) < from)
            first = middle + 1;
        else
            last = middle;
    }
    for (gsize k = first; k + length <= t->folded->len; k++)
    {
        const char *found;

        found = strstr (t->folded->str + k, needle);
        if (found == NULL)
            return FALSE;
        k = (gsize) (found - t->folded->str);
        // It begins at the first byte of a letter and ends at the last of one.
        if ((k == 0 || g_array_index (t->from, gsize, k - 1) != g_array_index (t->from, gsize, k))
            && (k + length == t->folded->len
                || g_array_index (t->from, gsize, k + length) != g_array_index (t->from, gsize, k + length - 1)))
        {
            *at = g_array_index (t->from, gsize, k);
            *after = g_array_index (t->to, gsize, k + length - 1);
            return TRUE;
        }
    }
    return FALSE;
}

/* --------------------------------------------------------------------------------------------- */

gboolean
mentions_find_in (const mentions_text_t *t, const char *word, gboolean exact, gsize from, gsize *start,
                  gsize *end)
{
    const gboolean name = word != NULL && *word == '@';
    g_autofree char *needle = NULL;
    const char *text;
    gsize found, past;

    if (t == NULL || word == NULL || *word == '\0' || !g_utf8_validate (word, -1, NULL)
        || from > strlen (t->text))
        return FALSE;
    text = t->text;
    needle = exact ? g_strdup (word) : g_utf8_casefold (word, -1);
    for (; mentions_next (t, needle, exact, from, &found, &past); from = (gsize) (g_utf8_next_char (text + found) - text))
    {
        const char *at = text + found;
        const char *after = text + past;
        gunichar next, before;
        gboolean as_name;

        next = *after != '\0' ? g_utf8_get_char (after) : 0;
        before = at != text ? g_utf8_get_char (g_utf8_find_prev_char (text, at)) : 0;
        // A word just after @ is a name, and ends where a name does: anna is not in @anna.smith.
        as_name = name || before == '@';

        // Nor in an address of mail, mail@anna
        if (!name && before == '@')
        {
            const char *sign = g_utf8_find_prev_char (text, at);

            if (sign != text && mentions_word_char (g_utf8_get_char (g_utf8_find_prev_char (text, sign)), FALSE))
                continue;
        }

        // The end of a word is no mention, whatever is before it: checked first, as it is cheap.
        if (!name && before != 0 && before != '@' && mentions_word_char (before, FALSE))
            continue;
        // A word inside the name of another is not one: smith in @anna.smith
        if (!name && before != '@')
        {
            const char *p = at;

            while (p != text && mentions_word_char (g_utf8_get_char (g_utf8_find_prev_char (text, p)), TRUE))
                p = g_utf8_find_prev_char (text, p);
            if (p != text && g_utf8_get_char (g_utf8_find_prev_char (text, p)) == '@')
                continue;
        }

        // A name may end a sentence: @anna. is @anna
        if (as_name && next == '.' && (after[1] == '\0' || !mentions_word_char (g_utf8_get_char (after + 1), TRUE)))
            next = 0;
        if ((before == 0 || !mentions_word_char (before, FALSE) || name) && (next == 0 || !mentions_word_char (next, as_name)))
        {
            // @name is not in the middle of a word, as in mail@name
            if (name && before != 0 && mentions_word_char (before, FALSE))
                continue;
            // The @ before a word of the settings is of the mention too.
            *start = (gsize) ((!name && before == '@' ? g_utf8_find_prev_char (text, at) : at) - text);
            *end = past;
            return TRUE;
        }
    }
    return FALSE;
}

/* --------------------------------------------------------------------------------------------- */

gboolean
mentions_find (const char *text, const char *word, gboolean exact, gsize from, gsize *start, gsize *end)
{
    mentions_text_t *t = mentions_text_new (text);
    const gboolean found = mentions_find_in (t, word, exact, from, start, end);

    mentions_text_free (t);
    return found;
}

/* --------------------------------------------------------------------------------------------- */

gboolean
mentions_in_text (const char *text, const char *word, gboolean exact)
{
    gsize start, end;

    return mentions_find (text, word, exact, 0, &start, &end);
}
