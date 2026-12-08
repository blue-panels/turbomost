/* Check what the fuzzy search takes for a match. */

#include <config.h>
#undef G_DISABLE_ASSERT

#include "src/fuzzy.h"

static void
check (const char *query, const char *text, fuzzy_match_t expected, const char *marked)
{
    g_autoptr (fuzzy_t) fuzzy = fuzzy_new (query);
    const char *start, *end = text;
    const fuzzy_match_t match = fuzzy_match (fuzzy, text);

    if (match != expected)
        g_error ("\"%s\" in \"%s\": %d", query, text, (int) match);
    if (marked != NULL)
    {
        g_autofree char *part = NULL;

        g_assert_true (fuzzy_next (fuzzy, &start, &end));
        part = g_strndup (start, (gsize) (end - start));
        g_assert_cmpstr (part, ==, marked);
    }
}

int
main (void)
{
    static const char text[] = "Кто сломал сборку? The build server, ёлка, issue 1234";

    check ("СЛОМАЛ сб", text, FUZZY_EXACT, "сломал сб");
    check ("орк", text, FUZZY_EXACT, "орк");
    check ("елка", text, FUZZY_EXACT, "ёлка");
    check ("k", text, FUZZY_NONE, NULL);

    // a wrong letter, a missing one, an odd one, two that changed places
    check ("зборку", text, FUZZY_SIMILAR, "сборку");
    check ("сбрку", text, FUZZY_SIMILAR, "сборку");
    check ("сборрку", text, FUZZY_SIMILAR, "сборку");
    check ("сбокру", text, FUZZY_SIMILAR, "сборку");
    check ("biuld", text, FUZZY_SIMILAR, "build");
    check ("srv", text, FUZZY_SIMILAR, "server");

    // the words in any order, every one of them
    check ("сервер build server", text, FUZZY_NONE, NULL);
    check ("сборку сломал", text, FUZZY_SIMILAR, "сломал");
    check ("сборка кто", text, FUZZY_SIMILAR, "Кто");

    // not just the letters somewhere in the text
    check ("ксб", text, FUZZY_NONE, NULL);
    check ("rvr", text, FUZZY_NONE, NULL);
    check ("обор", text, FUZZY_NONE, NULL);
    check ("молоток", text, FUZZY_NONE, NULL);
    check ("1235", text, FUZZY_NONE, NULL);
    check ("", text, FUZZY_NONE, NULL);
    check ("  ", text, FUZZY_NONE, NULL);
    check ("?", text, FUZZY_EXACT, "?");
    check ("слово", "", FUZZY_NONE, NULL);
    return 0;
}
