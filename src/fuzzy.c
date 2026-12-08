/* turbomost: fuzzy search in the text of messages. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <string.h>

#include "lib/global.h"
#include "lib/widget/quicksearch.h"

#include "fuzzy.h"

enum
{
    FUZZY_MIN_WORD = 3,     // shorter words are looked for as they are
    FUZZY_ONE_TYPO = 4,     // the length of a word that may have a typo
    FUZZY_TWO_TYPOS = 8,
    FUZZY_ANY_LETTER = 6,   // the length of a word whose first letter may be wrong
    FUZZY_MAX_WORD = 64,
    FUZZY_MAX_STRETCH = 3,  // letters of the word per letter of the query
};

/* One character for each character of the text */
typedef struct
{
    gunichar *chars;
    int len;
} fuzzy_text_t;

struct fuzzy_t
{
    fuzzy_text_t query;
    GArray *words;  // fuzzy_text_t into the query
};

/* --------------------------------------------------------------------------------------------- */

static fuzzy_text_t
fuzzy_fold (const char *text)
{
    fuzzy_text_t folded = { g_new (gunichar, strlen (text) + 1), 0 };

    for (; *text != '\0'; text = g_utf8_next_char (text))
    {
        gunichar c;

        // The letter without its marks
        (void) g_unichar_fully_decompose (g_unichar_tolower (g_utf8_get_char (text)), FALSE, &c, 1);
        folded.chars[folded.len++] = c;
    }
    return folded;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
fuzzy_next_word (const fuzzy_text_t *text, int *pos, fuzzy_text_t *word)
{
    while (*pos < text->len && !g_unichar_isalnum (text->chars[*pos]))
        (*pos)++;
    word->chars = text->chars + *pos;
    while (*pos < text->len && g_unichar_isalnum (text->chars[*pos]))
        (*pos)++;
    word->len = (int) (text->chars + *pos - word->chars);
    return word->len != 0;
}

/* --------------------------------------------------------------------------------------------- */

/* Where the text has the query, -1 if nowhere */
static int
fuzzy_find (const fuzzy_text_t *query, const fuzzy_text_t *text, int from)
{
    for (int i = from; i + query->len <= text->len; i++)
        if (memcmp (text->chars + i, query->chars, (gsize) query->len * sizeof (gunichar)) == 0)
            return i;
    return -1;
}

/* --------------------------------------------------------------------------------------------- */

/* The fewest typos that turn the query into a beginning of the word. A letter missing, odd or
   wrong, or two that changed places, is a typo. */
static int
fuzzy_typos (const fuzzy_text_t *query, const fuzzy_text_t *word)
{
    int rows[3][FUZZY_MAX_WORD + 1];
    int *before = rows[0], *previous = rows[1], *current = rows[2];
    const int len = MIN (word->len, FUZZY_MAX_WORD);
    int best = G_MAXINT;

    for (int j = 0; j <= len; j++)
        previous[j] = j;
    for (int i = 1; i <= query->len; i++)
    {
        int *oldest = before;

        current[0] = i;
        for (int j = 1; j <= len; j++)
        {
            const gunichar q = query->chars[i - 1], w = word->chars[j - 1];

            current[j] = MIN (MIN (previous[j], current[j - 1]) + 1, previous[j - 1] + (q != w));
            if (i > 1 && j > 1 && q == word->chars[j - 2] && query->chars[i - 2] == w)
                current[j] = MIN (current[j], before[j - 2] + 1);
        }
        before = previous;
        previous = current;
        current = oldest;
    }
    for (int j = 0; j <= len; j++)
        best = MIN (best, previous[j]);
    return best;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
fuzzy_word_like (const fuzzy_text_t *query, const fuzzy_text_t *word)
{
    const int typos = query->len >= FUZZY_TWO_TYPOS ? 2 : query->len >= FUZZY_ONE_TYPO ? 1 : 0;
    gboolean same_start;

    if (fuzzy_find (query, word, 0) >= 0)
        return TRUE;
    if (query->len < FUZZY_MIN_WORD || query->len > FUZZY_MAX_WORD)
        return FALSE;
    // Another number is not a typo.
    for (int i = 0; i < query->len; i++)
        if (g_unichar_isdigit (query->chars[i]))
            return FALSE;

    same_start = query->chars[0] == word->chars[0];
    if (typos != 0 && (same_start || query->len >= FUZZY_ANY_LETTER)
        && fuzzy_typos (query, word) <= typos)
        return TRUE;
    if (same_start && word->len <= query->len * FUZZY_MAX_STRETCH)
    {
        g_autofree char *q = g_ucs4_to_utf8 (query->chars, query->len, NULL, NULL, NULL);
        g_autofree char *w = g_ucs4_to_utf8 (word->chars, word->len, NULL, NULL, NULL);

        return q != NULL && w != NULL && quick_search_fuzzy_score (w, q, TRUE) > 0;
    }
    return FALSE;
}

/* --------------------------------------------------------------------------------------------- */

fuzzy_t *
fuzzy_new (const char *query)
{
    fuzzy_t *fuzzy = g_new (fuzzy_t, 1);
    g_autofree char *stripped = g_strstrip (g_utf8_make_valid (query, -1));
    fuzzy_text_t word;
    int pos = 0;

    fuzzy->query = fuzzy_fold (stripped);
    fuzzy->words = g_array_new (FALSE, FALSE, sizeof (fuzzy_text_t));
    while (fuzzy_next_word (&fuzzy->query, &pos, &word))
        g_array_append_val (fuzzy->words, word);
    return fuzzy;
}

/* --------------------------------------------------------------------------------------------- */

void
fuzzy_free (fuzzy_t *fuzzy)
{
    if (fuzzy == NULL)
        return;

    g_array_unref (fuzzy->words);
    g_free (fuzzy->query.chars);
    g_free (fuzzy);
}

/* --------------------------------------------------------------------------------------------- */

fuzzy_match_t
fuzzy_match (const fuzzy_t *fuzzy, const char *text)
{
    const fuzzy_text_t folded = fuzzy_fold (text);
    g_autofree gunichar *owned = folded.chars;

    if (fuzzy->query.len == 0)
        return FUZZY_NONE;
    if (fuzzy_find (&fuzzy->query, &folded, 0) >= 0)
        return FUZZY_EXACT;

    for (guint i = 0; i < fuzzy->words->len; i++)
    {
        fuzzy_text_t word;
        gboolean like = FALSE;
        int pos = 0;

        while (!like && fuzzy_next_word (&folded, &pos, &word))
            like = fuzzy_word_like (&g_array_index (fuzzy->words, fuzzy_text_t, i), &word);
        if (!like)
            return FUZZY_NONE;
    }
    return fuzzy->words->len != 0 ? FUZZY_SIMILAR : FUZZY_NONE;
}

/* --------------------------------------------------------------------------------------------- */

gboolean
fuzzy_next (const fuzzy_t *fuzzy, const char **start, const char **end)
{
    const char *text = *end;
    const fuzzy_text_t folded = fuzzy_fold (text);
    g_autofree gunichar *owned = folded.chars;
    int first = fuzzy->query.len != 0 ? fuzzy_find (&fuzzy->query, &folded, 0) : -1;
    int len = fuzzy->query.len;
    int pos = 0;
    fuzzy_text_t word;

    while (first < 0 && fuzzy_next_word (&folded, &pos, &word))
        for (guint i = 0; i < fuzzy->words->len && first < 0; i++)
            if (fuzzy_word_like (&g_array_index (fuzzy->words, fuzzy_text_t, i), &word))
            {
                first = (int) (word.chars - folded.chars);
                len = word.len;
            }
    if (first < 0)
        return FALSE;

    *start = g_utf8_offset_to_pointer (text, first);
    *end = g_utf8_offset_to_pointer (*start, len);
    return TRUE;
}
