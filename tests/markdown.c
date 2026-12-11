/* Messages of Mattermost made ready for lua-markdown, and drawn by it. */

#include <config.h>
#undef G_DISABLE_ASSERT

#include <string.h>

#include "src/markdown/message.h"

/* The text of all the lines of a message drawn at @width */
static char *
drawn (const char *key, const char *text, int width)
{
    GPtrArray *lines = md_message_lines (key, text, width);
    GString *all = g_string_new (NULL);

    g_assert_nonnull (lines);
    for (guint i = 0; i < lines->len; i++)
        g_string_append_printf (all, "%s\n", ((const tt_line_t *) g_ptr_array_index (lines, i))->text);
    return g_string_free (all, FALSE);
}

static void
prepared (const char *text, const char *expected)
{
    g_autofree char *out = md_message_prepare (text);

    g_assert_cmpstr (out, ==, expected);
}

int
main (void)
{
    g_autofree char *text = NULL;

    // A new line is a break, and a row of a table is not; | with no rule under it is no table.
    prepared ("one\ntwo", "one  \ntwo  ");
    prepared ("|a|b|\n|---|---|\n|1|2|", "|a|b|\n|---|---|\n|1|2|");
    prepared ("| first\nnext", "| first  \nnext  ");
    // $ is no formula and < no tag; code stays as it is written.
    prepared ("echo $HOME/$USER `$x` <!-- no", "echo \\$HOME/\\$USER `$x` \\<!-- no  ");
    // Bare addresses short, the marks of Markdown around them not in them
    prepared ("**https://example.org**", "**[example\\.org](https://example.org)**  ");
    prepared ("see https://example.org/a.", "see [example\\.org/a](https://example.org/a).  ");
    // A definition of a link stays for the link that names it.
    prepared ("[home]: https://example.org", "[home]: https://example.org");
    // A link of the web keeps its label, with emoji; another shows its address as text.
    prepared ("[:rocket: notes](https://a.io/r)", "[\U0001f680 notes](https://a.io/r)  ");
    prepared ("[mail](mailto:a@b.c)", "mail (mailto:a@b\\.c)  ");
    // Code in a fence in a quote stays; an item of a list indented is no code.
    prepared ("> ```\n> curl https://example.org/x :smile:\n> ```",
              "> ```\n> curl https://example.org/x :smile:\n> ```");
    prepared ("- a\n    - nested :smile:", "- a  \n    - nested \U0001f604  ");

    // An edit with the same key and the same length is drawn again: Ab and BA hash the same.
    g_assert_cmpuint (g_str_hash ("Ab"), ==, g_str_hash ("BA"));
    text = drawn ("post", "Ab", 40);
    g_assert_nonnull (strstr (text, "Ab"));
    g_free (text);
    text = drawn ("post", "BA", 40);
    g_assert_nonnull (strstr (text, "BA"));
    g_free (text);
    // A NUL from &#0; does not cut the rest off.
    text = drawn ("nul", "before &#0; after", 40);
    g_assert_nonnull (strstr (text, "after"));
    g_free (g_steal_pointer (&text));
    // No address after a link, and none taken for a formula
    text = drawn ("link", "[a label](https://a.io) costs $5 and $6", 60);
    g_assert_nonnull (strstr (text, "a label costs $5 and $6"));
    g_assert_null (strstr (text, "https://"));

    md_message_done ();
    return 0;
}
