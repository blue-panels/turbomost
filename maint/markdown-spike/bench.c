#include <config.h>
#include <stdio.h>
#include <sys/resource.h>
#include "src/markdown/renderer.h"
#include "src/markdown/terminal-text.h"

static const char *samples[] = {
    "ок, понял",
    "Привет! Сегодня созвон в 15:00, не забудьте.",
    "Посмотрел PR, в целом норм, пара мелочей в комментариях.",
    "Да",
    "Кто сломал сборку? `make -j8` падает на линковке.",
    "Сделал: **сборка** зелёная, *тесты* проходят, ссылка https://example.org/build/123 для деталей.",
    "План на завтра:\n- разобрать очередь\n- написать тест\n- [документ](https://docs.example.org/plan) обновить",
    "Лог:\n```c\nint main (void)\n{\n    return 0;\n}\n```\nвот так",
    "|Кто|Задача|Size|\n|---|---|---|\n|Руслан|синхронизация атрибутов|3|\n|Женя|исключение из push и SMS|2|",
    "> цитата из письма\n\nответ на неё **жирным**",
};
static const int mix[] = { 0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 4, 5, 6, 4, 7, 8 };

static long
rss_kb (void)
{
    struct rusage u;
    getrusage (RUSAGE_SELF, &u);
    return u.ru_maxrss;
}

int
main (int argc, char **argv)
{
    g_autoptr (GError) error = NULL;
    gint64 t0 = g_get_monotonic_time ();
    md_renderer_t *r = md_renderer_new (argv[1], NULL, &error);
    printf ("start of the engine: %.1f ms\n", (g_get_monotonic_time () - t0) / 1000.0);
    for (int a = 2; a < argc; a++)
    {
        const int n = atoi (argv[a]);
        GPtrArray *all = g_ptr_array_new_with_free_func ((GDestroyNotify) g_ptr_array_unref);
        long before = rss_kb ();

        for (int width = 60; width >= 40; width -= 20)
        {
            gint64 render = 0, decode = 0;
            g_ptr_array_set_size (all, 0);
            for (int i = 0; i < n; i++)
            {
                const char *text = samples[mix[i % G_N_ELEMENTS (mix)]];
                gint64 t = g_get_monotonic_time ();
                g_autofree char *out = md_renderer_render (r, text, width, &error);
                gint64 m = g_get_monotonic_time ();
                g_ptr_array_add (all, tt_decode (out));
                decode += g_get_monotonic_time () - m;
                render += m - t;
            }
            printf ("%5d messages, width %d: render %7.1f ms, decode %5.1f ms, %.3f ms a message\n", n, width,
                    render / 1000.0, decode / 1000.0, (render + decode) / 1000.0 / n);
        }
        printf ("      max RSS grew by %ld KB (Lua state and kept lines)\n", rss_kb () - before);
        g_ptr_array_unref (all);
    }
    md_renderer_free (r);
    return 0;
}
