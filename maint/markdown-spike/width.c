#include <config.h>
#include <locale.h>
#include <stdio.h>
#include "lib/global.h"
#include "lib/strutil.h"
#include "src/markdown/renderer.h"
#include "src/markdown/terminal-text.h"

int
main (int argc, char **argv)
{
    g_autoptr (GError) error = NULL;
    g_autofree char *text = NULL;
    (void) argc;
    setlocale (LC_ALL, "");
    str_init_strings (NULL);
    md_renderer_t *r = md_renderer_new (argv[1], NULL, &error);
    g_file_get_contents (argv[2], &text, NULL, NULL);
    g_autofree char *out = md_renderer_render (r, text, 60, &error);
    g_autoptr (GPtrArray) lines = tt_decode (out);
    for (guint i = 0; i < lines->len; i++)
    {
        const tt_line_t *l = g_ptr_array_index (lines, i);
        printf ("%3d |%s|\n", str_term_width1 (l->text), l->text);
    }
    md_renderer_free (r);
    return 0;
}
