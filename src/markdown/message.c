/* turbomost: a message of Mattermost drawn by lua-markdown. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <string.h>

#include "src/markdown/message.h"
#include "src/markdown/renderer.h"
#include "src/message-text.h"

#define MD_CACHE_MAX 4096  // lines of messages kept; the cache starts again past it

static md_renderer_t *md_renderer = NULL;
static gboolean md_tried = FALSE;    // the engine was looked for
static GHashTable *md_cache = NULL;  // the width and the key: md_drawn_t
static GRegex *md_marks = NULL;
static char *md_glyphs[4];           // bullet, vert, horiz, cross

typedef struct
{
    char *text;        // that it was drawn of
    GPtrArray *lines;  // tt_line_t
} md_drawn_t;

/* --------------------------------------------------------------------------------------------- */

static void
md_drawn_free (gpointer data)
{
    md_drawn_t *drawn = data;

    g_free (drawn->text);
    g_ptr_array_unref (drawn->lines);
    g_free (drawn);
}

/* --------------------------------------------------------------------------------------------- */

/* The engine: where TURBOMOST_LUA_MARKDOWN says, with the data of turbomost, or in the sources
   for a run from the build */
static md_renderer_t *
md_engine (void)
{
    const char *dirs[] = { g_getenv ("TURBOMOST_LUA_MARKDOWN"), DATADIR "lua-markdown",
                           MARKDOWN_SOURCE_DIR };

    if (md_tried)
        return md_renderer;
    md_tried = TRUE;
    if (g_strcmp0 (g_getenv ("TURBOMOST_MARKDOWN"), "c") == 0)
        return NULL;
    for (gsize i = 0; i < G_N_ELEMENTS (dirs) && md_renderer == NULL; i++)
    {
        g_autofree char *document = dirs[i] != NULL ? g_build_filename (dirs[i], "document.lua", NULL) : NULL;

        if (document != NULL && g_file_test (document, G_FILE_TEST_IS_REGULAR))
        {
            const md_glyphs_t glyphs = { md_glyphs[0], md_glyphs[1], md_glyphs[2], md_glyphs[3] };

            md_renderer = md_renderer_new (dirs[i], &glyphs, NULL);
        }
    }
    return md_renderer;
}

/* --------------------------------------------------------------------------------------------- */

/* Text with the marks of Markdown escaped, to stand for itself */
static void
md_append_escaped (GString *out, const char *text, gsize len)
{
    for (gsize i = 0; i < len; i++)
    {
        if (strchr ("\\`*_[]<>()#+-.!|~$&", text[i]) != NULL)
            g_string_append_c (out, '\\');
        g_string_append_c (out, text[i]);
    }
}

/* --------------------------------------------------------------------------------------------- */

/* Text of a message, which Mattermost shows as it is written but for its Markdown: its :name:
   made emoji; $ is no formula there, and < no tag, which the engine would read so and hide. */
static void
md_append_plain (GString *out, const char *text, gsize len)
{
    g_autofree char *shown = message_emoji (g_strndup (text, len));

    for (const char *p = shown; *p != '\0'; p++)
    {
        if (*p == '$' || *p == '<')
            g_string_append_c (out, '\\');
        g_string_append_c (out, *p);
    }
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
md_web_url (const char *url)
{
    return g_ascii_strncasecmp (url, "https://", 8) == 0 || g_ascii_strncasecmp (url, "http://", 7) == 0;
}

/* --------------------------------------------------------------------------------------------- */

/* A bare address: a link that shows it short, or the address in <> when it cannot be put in a
   link whole */
static void
md_append_url (GString *out, const char *url)
{
    g_autofree char *shown = message_short_url (url, FALSE);

    if (strpbrk (url, "()<> ") != NULL)
    {
        g_string_append_printf (out, "<%s>", url);
        return;
    }
    g_string_append_c (out, '[');
    md_append_escaped (out, shown, strlen (shown));
    g_string_append_printf (out, "](%s)", url);
}

/* --------------------------------------------------------------------------------------------- */

/* A link of Markdown: its label with its emoji; one that is not of the web shows its address
   after the label, as text, for nothing opens it. A picture stays as it is. */
static void
md_append_link (GString *out, const char *link, gsize len)
{
    const char *close = memchr (link, ']', len);
    const gsize label_len = close != NULL ? (gsize) (close - link - 1) : 0;
    g_autofree char *target = close != NULL ? g_strndup (close + 2, len - (gsize) (close + 2 - link) - 1) : NULL;

    if (link[0] == '!' || close == NULL)
    {
        g_string_append_len (out, link, (gssize) len);
        return;
    }
    if (md_web_url (target))
    {
        g_string_append_c (out, '[');
        md_append_plain (out, link + 1, label_len);
        g_string_append_printf (out, "](%s)", target);
        return;
    }
    md_append_plain (out, link + 1, label_len);
    g_string_append (out, " (");
    md_append_escaped (out, target, strlen (target));
    g_string_append_c (out, ')');
}

/* --------------------------------------------------------------------------------------------- */

/* One line out of code: code in backquotes and addresses in <> stay; links of Markdown, bare
   addresses and the text left are made as md_append_link, md_append_url and md_append_plain say */
static void
md_prepare_line (GString *out, const char *line)
{
    enum { CODE = 1, LINK = 2, AUTOLINK = 3, URL = 4 };  // the groups of md_marks
    g_autoptr (GMatchInfo) match = NULL;
    gsize copied = 0;

    if (md_marks == NULL)
        md_marks = g_regex_new ("(`+)[\\s\\S]*?\\1"
                                "|(!?\\[[^\\]]*\\]\\([^)]*\\))"
                                "|(<[A-Za-z][A-Za-z0-9+.-]*:[^\\s<>]*>)"
                                "|(?<![\\w:/])((?i:https?)://[^\\s<>()\\[\\]\"]+)",
                                G_REGEX_OPTIMIZE, 0, NULL);
    g_regex_match (md_marks, line, 0, &match);
    while (g_match_info_matches (match))
    {
        int start, end, first, last;

        g_match_info_fetch_pos (match, 0, &start, &end);
        md_append_plain (out, line + copied, (gsize) start - copied);
        if (g_match_info_fetch_pos (match, URL, &first, &last) && first >= 0)
        {
            // What ends a sentence or a mark of Markdown after an address is not of it.
            while (last > first && strchr (".,;!?:*_~", line[last - 1]) != NULL)
                last--;
            {
                g_autofree char *url = g_strndup (line + first, (gsize) (last - first));

                md_append_url (out, url);
            }
            md_append_plain (out, line + last, (gsize) (end - last));
        }
        else if (g_match_info_fetch_pos (match, LINK, &first, &last) && first >= 0)
            md_append_link (out, line + first, (gsize) (last - first));
        else
            g_string_append_len (out, line + start, end - start);
        copied = (gsize) end;
        if (!g_match_info_next (match, NULL))
            break;
    }
    md_append_plain (out, line + copied, strlen (line + copied));
}

/* --------------------------------------------------------------------------------------------- */

/* The line with the marks of quotes, "> >", taken off its beginning */
static const char *
md_quoted (const char *line)
{
    const char *p = line + strspn (line, " ");

    while (*p == '>')
    {
        p++;
        p += strspn (p, " ");
    }
    return p;
}

/* --------------------------------------------------------------------------------------------- */

/* The line under the head of a table: |---|:--| and the like */
static gboolean
md_table_rule (const char *line)
{
    const char *p = md_quoted (line);

    return *p == '|' && strchr (p, '-') != NULL && p[strspn (p, "|-: ")] == '\0';
}

/* --------------------------------------------------------------------------------------------- */

/* Whether a line starts an item of a list: - * + or a number with . or ) */
static gboolean
md_list_item (const char *body)
{
    const gsize digits = strspn (body, "0123456789");

    if (strchr ("-*+", body[0]) != NULL && body[0] != '\0' && body[1] == ' ')
        return TRUE;
    return digits > 0 && digits < 10 && (body[digits] == '.' || body[digits] == ')')
        && body[digits + 1] == ' ';
}

/* --------------------------------------------------------------------------------------------- */

char *
md_message_prepare (const char *text)
{
    g_auto (GStrv) lines = g_strsplit (text, "\n", -1);
    const guint count = g_strv_length (lines);
    g_autofree gboolean *table = g_new0 (gboolean, count + 1);
    GString *out = g_string_new (NULL);
    char fence = '\0';
    gsize fence_size = 0;
    gboolean blank = TRUE, in_list = FALSE;

    // The rows of a table: a run of lines of | that has the rule under its head
    for (guint i = 0; i < count;)
    {
        guint end = i;
        gboolean rule = FALSE;

        while (end < count && *md_quoted (lines[end]) == '|')
            rule |= md_table_rule (lines[end++]);
        for (guint j = i; rule && j < end; j++)
            table[j] = TRUE;
        i = end > i ? end : i + 1;
    }

    for (guint i = 0; i < count; i++)
    {
        const char *line = lines[i];
        const char *body = md_quoted (line);
        const gsize indent = strspn (line, " ");
        const gsize marks = *body == '`' || *body == '~' ? strspn (body, *body == '`' ? "`" : "~") : 0;
        const gboolean empty = *body == '\0';

        if (i != 0)
            g_string_append_c (out, '\n');
        // A fence opens and closes a block of code, in a quote too, which is left as it is.
        if (marks >= 3 && indent < 4
            && (fence == '\0' || (*body == fence && marks >= fence_size && body[marks + strspn (body + marks, " ")] == '\0')))
        {
            fence = fence == '\0' ? *body : '\0';
            fence_size = marks;
            g_string_append (out, line);
        }
        // So is code indented after a blank line, but for an item of a list that goes on.
        else if (fence != '\0' || (indent >= 4 && blank && !in_list))
            g_string_append (out, line);
        // A definition of a link: [name]: address
        else if (g_regex_match_simple ("^ {0,3}\\[[^\\]]+\\]:\\s*\\S", line, 0, 0))
            g_string_append (out, line);
        else
        {
            md_prepare_line (out, line);
            // A new line of a message is a new line, as Mattermost shows it, not a space of a
            // paragraph as Markdown has it: two spaces at the end keep it. A row of a table is
            // no paragraph.
            if (!empty && !table[i])
                g_string_append (out, "  ");
        }
        if (md_list_item (body))
            in_list = TRUE;
        else if (!empty && indent < 2 && fence == '\0')
            in_list = FALSE;
        blank = empty;
    }
    return g_string_free (out, FALSE);
}

/* --------------------------------------------------------------------------------------------- */

GPtrArray *
md_message_lines (const char *key, const char *text, int width)
{
    md_renderer_t *renderer = md_engine ();
    g_autofree char *cache_key = NULL;
    g_autofree char *prepared = NULL;
    g_autofree char *output = NULL;
    md_drawn_t *drawn;

    if (renderer == NULL)
        return NULL;
    if (md_cache == NULL)
        md_cache = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, md_drawn_free);
    // A message edited keeps its key: the text it was drawn of tells.
    cache_key = g_strdup_printf ("%d %s", width, key != NULL ? key : "");
    drawn = g_hash_table_lookup (md_cache, cache_key);
    if (drawn != NULL && strcmp (drawn->text, text) == 0)
        return drawn->lines;

    prepared = md_message_prepare (text);
    output = md_renderer_render (renderer, prepared, width, NULL);
    if (output == NULL)
        return NULL;
    if (g_hash_table_size (md_cache) >= MD_CACHE_MAX)
        g_hash_table_remove_all (md_cache);
    drawn = g_new0 (md_drawn_t, 1);
    drawn->text = g_strdup (text);
    drawn->lines = tt_decode (output);
    g_hash_table_replace (md_cache, g_steal_pointer (&cache_key), drawn);
    return drawn->lines;
}

/* --------------------------------------------------------------------------------------------- */

void
md_message_set_glyphs (const char *bullet, const char *vert, const char *horiz, const char *cross)
{
    const char *given[] = { bullet, vert, horiz, cross };
    gboolean changed = FALSE;

    for (gsize i = 0; i < G_N_ELEMENTS (given); i++)
        if (g_strcmp0 (md_glyphs[i], given[i]) != 0)
        {
            g_free (md_glyphs[i]);
            md_glyphs[i] = g_strdup (given[i]);
            changed = TRUE;
        }
    // The engine takes its glyphs as it loads: it is loaded again.
    if (changed)
    {
        g_clear_pointer (&md_cache, g_hash_table_unref);
        g_clear_pointer (&md_renderer, md_renderer_free);
        md_tried = FALSE;
    }
}

/* --------------------------------------------------------------------------------------------- */

void
md_message_done (void)
{
    g_clear_pointer (&md_cache, g_hash_table_unref);
    g_clear_pointer (&md_renderer, md_renderer_free);
    g_clear_pointer (&md_marks, g_regex_unref);
    for (gsize i = 0; i < G_N_ELEMENTS (md_glyphs); i++)
        g_clear_pointer (&md_glyphs[i], g_free);
    md_tried = FALSE;
}
