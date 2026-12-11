/* turbomost: what the text of a message shows of its emoji and its links. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <string.h>

#include "emoji-names.h"
#include "message-text.h"

/* --------------------------------------------------------------------------------------------- */

/* :name: of an emoji Mattermost knows, as the web client shows it; other text with colons stays */
char *
message_emoji (char *text)
{
    GString *out = NULL;
    const char *copied = text;

    for (const char *p = strchr (text, ':'); p != NULL; p = strchr (p + 1, ':'))
    {
        const gsize len = strspn (p + 1, "abcdefghijklmnopqrstuvwxyz0123456789_+-");
        g_autofree char *name = NULL;
        const char *symbol;

        if (len == 0 || p[len + 1] != ':')
            continue;
        name = g_strndup (p + 1, len);
        symbol = emoji_by_name (name);
        if (symbol == NULL)
            continue;
        if (out == NULL)
            out = g_string_new (NULL);
        g_string_append_len (out, copied, p - copied);
        g_string_append (out, symbol);
        copied = p + len + 2;
        p += len + 1;
    }
    if (out == NULL)
        return text;
    g_string_append (out, copied);
    g_free (text);
    return g_string_free (out, FALSE);
}

/* --------------------------------------------------------------------------------------------- */

/* What a link shows of its address: the site alone under a label, else the address with no
   scheme and, when it is long, with no middle of the path. The link keeps the address whole. */
char *
message_short_url (const char *url, gboolean labelled)
{
    enum { SHORT = 40, TAIL = 12 };
    g_autoptr (GUri) uri = g_uri_parse (url, G_URI_FLAGS_NONE, NULL);
    const char *host = uri != NULL ? g_uri_get_host (uri) : NULL;
    const char *rest;
    const char *last;
    glong tail;

    if (host == NULL || *host == '\0')
        return g_strdup (url);
    if (labelled)
        return g_strdup (host);
    rest = strstr (url, "://") != NULL ? strstr (url, "://") + 3 : url;
    if (g_utf8_strlen (rest, -1) <= SHORT)
        return g_strdup (rest);
    // The last part of the path tells one link from another: an ID, a name of a file.
    last = strrchr (g_uri_get_path (uri), '/');
    // With no part of a path to tell it, it is cut at the end.
    if (last == NULL || last[1] == '\0')
    {
        g_autofree char *start = g_utf8_substring (rest, 0, SHORT);

        return g_strconcat (start, "…", (char *) NULL);
    }
    last++;
    tail = g_utf8_strlen (last, -1);
    if (tail <= TAIL)
        return g_strconcat (host, "/…/", last, (char *) NULL);
    {
        g_autofree char *start = g_utf8_substring (last, 0, TAIL);

        return g_strconcat (host, "/…/", start, "…", (char *) NULL);
    }
}

