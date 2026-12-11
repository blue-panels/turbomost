#include <config.h>
#include <stdio.h>
#include <string.h>
#include "src/markdown/terminal-text.h"

int
main (void)
{
    static const char *pieces[] = { "\033", "[", "]", "8;;", "\033\\", "\a", "\b", "_", "m", ";", "38;5;", "48;2;1;2;3",
                                    "x", "Ж", "日", "😀", "\n", "\x9b", "\xc2\x9b", "\xe2\x80\xae", "\xff", "1", "0", "\r", "\t",
                                    "\033]8;;https://a.io\033\\", "\033]8;;java\nscript:x\033\\", "\033]52;c;AAAA\a", "\033[2J", "\033P", "\xe2\x80\x8d", "\xe2\x81\xa6" };
    GRand *rnd = g_rand_new_with_seed (42);
    guint64 lines_seen = 0;

    for (int round = 0; round < 200000; round++)
    {
        GString *s = g_string_new (NULL);
        const int n = g_rand_int_range (rnd, 0, 40);

        for (int i = 0; i < n; i++)
            g_string_append (s, pieces[g_rand_int_range (rnd, 0, G_N_ELEMENTS (pieces))]);
        GPtrArray *lines = tt_decode (s->str);
        for (guint i = 0; i < lines->len; i++)
        {
            const tt_line_t *l = g_ptr_array_index (lines, i);

            g_assert_true (g_utf8_validate (l->text, -1, NULL));
            for (const char *p = l->text; *p != '\0'; p = g_utf8_next_char (p))
            {
                const gunichar u = g_utf8_get_char (p);
                g_assert_true (u >= ' ' && u != 0x7f && !(u >= 0x80 && u < 0xa0));
                g_assert_true (g_unichar_type (u) != G_UNICODE_FORMAT || u == 0x200c || u == 0x200d);
            }
            for (guint j = 0; j < l->links->len; j++)
            {
                const tt_link_t *k = &g_array_index (l->links, tt_link_t, j);
                g_assert_true (k->first < k->end && k->end <= strlen (l->text));
                for (const char *t = k->target; *t; t++)
                    g_assert_true ((guchar) *t >= ' ' && *t != 0x7f);
            }
            lines_seen++;
        }
        g_ptr_array_unref (lines);
        g_string_free (s, TRUE);
    }
    printf ("200000 random inputs, %" G_GUINT64_FORMAT " lines: no control character came through\n", lines_seen);
    g_rand_free (rnd);
    return 0;
}
