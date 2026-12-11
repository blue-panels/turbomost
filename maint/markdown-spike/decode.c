#include <config.h>
#include <stdio.h>
#include "src/markdown/renderer.h"
#include "src/markdown/terminal-text.h"

int
main (int argc, char **argv)
{
    g_autoptr (GError) error = NULL;
    g_autofree char *text = NULL;
    md_renderer_t *r = md_renderer_new (argv[1], NULL, &error);
    g_file_get_contents (argv[2], &text, NULL, NULL);
    g_autofree char *out = md_renderer_render (r, text, atoi (argv[3]), &error);
    g_autoptr (GPtrArray) lines = tt_decode (out);

    for (guint i = 0; i < lines->len; i++)
    {
        const tt_line_t *l = g_ptr_array_index (lines, i);
        GString *marks = g_string_new (NULL);

        for (const char *p = l->text; *p; p = g_utf8_next_char (p))
        {
            guint8 f = l->attrs[p - l->text].flags;
            g_string_append_c (marks, f & TT_BOLD ? 'B' : f & TT_ITALIC ? 'I' : f & TT_UNDERLINE ? 'U' : '.');
        }
        printf ("%s\n%s\n", l->text, marks->str);
        for (guint j = 0; j < l->links->len; j++)
        {
            const tt_link_t *k = &g_array_index (l->links, tt_link_t, j);
            printf ("  link [%zu,%zu) %s\n", k->first, k->end, k->target);
        }
        g_string_free (marks, TRUE);
    }
    md_renderer_free (r);
    return 0;
}
