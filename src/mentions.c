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

gboolean
mentions_in_text (const char *text, const char *word, gboolean exact)
{
    g_autofree char *hay = NULL;
    g_autofree char *needle = NULL;
    const gboolean name = word != NULL && *word == '@';
    gsize length;

    if (text == NULL || word == NULL || *word == '\0' || !g_utf8_validate (text, -1, NULL)
        || !g_utf8_validate (word, -1, NULL))
        return FALSE;
    hay = exact ? g_strdup (text) : g_utf8_casefold (text, -1);
    needle = exact ? g_strdup (word) : g_utf8_casefold (word, -1);
    length = strlen (needle);
    for (const char *at = strstr (hay, needle); at != NULL; at = strstr (at + 1, needle))
    {
        const char *after = at + length;
        gunichar next = *after != '\0' ? g_utf8_get_char (after) : 0;
        gunichar before = at != hay ? g_utf8_get_char (g_utf8_find_prev_char (hay, at)) : 0;

        // A word just after @ is a name, and ends where a name does: anna is not in @anna.smith.
        const gboolean as_name = name || before == '@';

        // Nor in an address of mail, mail@anna
        if (!name && before == '@')
        {
            const char *sign = g_utf8_find_prev_char (hay, at);

            if (sign != hay && mentions_word_char (g_utf8_get_char (g_utf8_find_prev_char (hay, sign)), FALSE))
                continue;
        }

        // A word inside the name of another is not one: smith in @anna.smith
        if (!name && before != '@')
        {
            const char *p = at;

            while (p != hay && mentions_word_char (g_utf8_get_char (g_utf8_find_prev_char (hay, p)), TRUE))
                p = g_utf8_find_prev_char (hay, p);
            if (p != hay && g_utf8_get_char (g_utf8_find_prev_char (hay, p)) == '@')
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
            return TRUE;
        }
    }
    return FALSE;
}
