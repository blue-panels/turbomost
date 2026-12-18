/* turbomost: what turbomost ctl takes on the command line: times, links, emoji and mentions. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <stdio.h>

#include "lib/global.h"

#include "src/ctl.h"
#include "src/emoji-names.h"

/* --------------------------------------------------------------------------------------------- */

gint64
ctl_parse_when (const char *when, GDateTime *now)
{
    g_autoptr (GTimeZone) zone = g_time_zone_new_local ();
    g_autoptr (GDateTime) at = NULL;
    int a, b, c, hour, minute;
    char unit, end;

    if (sscanf (when, "+%d%c%c", &a, &unit, &end) == 2 && a > 0)
    {
        const gint64 seconds = unit == 'm' ? 60 : unit == 'h' ? 3600 : unit == 'd' ? 86400 : 0;
        // Past the dates there are, none
        g_autoptr (GDateTime) later = seconds != 0 ? g_date_time_add_seconds (now, (gdouble) (seconds * a)) : NULL;

        return later == NULL ? -1 : g_date_time_to_unix (later) * 1000;
    }
    if (sscanf (when, "tomorrow %d:%d%c", &hour, &minute, &end) == 2)
    {
        g_autoptr (GDateTime) day = g_date_time_add_days (now, 1);

        at = g_date_time_new (zone, g_date_time_get_year (day), g_date_time_get_month (day),
                              g_date_time_get_day_of_month (day), hour, minute, 0);
    }
    else if (sscanf (when, "%d-%d-%d %d:%d%c", &a, &b, &c, &hour, &minute, &end) == 5)
        at = g_date_time_new (zone, a, b, c, hour, minute, 0);
    else if (sscanf (when, "%d.%d.%d %d:%d%c", &a, &b, &c, &hour, &minute, &end) == 5)
        at = g_date_time_new (zone, c, b, a, hour, minute, 0);
    else if (sscanf (when, "%d.%d %d:%d%c", &a, &b, &hour, &minute, &end) == 4)
        at = g_date_time_new (zone, g_date_time_get_year (now), b, a, hour, minute, 0);
    else if (sscanf (when, "%d:%d%c", &hour, &minute, &end) == 2)
    {
        // The next one: today if it is still to come, else tomorrow
        at = g_date_time_new (zone, g_date_time_get_year (now), g_date_time_get_month (now),
                              g_date_time_get_day_of_month (now), hour, minute, 0);
        if (at != NULL && g_date_time_compare (at, now) <= 0)
        {
            GDateTime *next = g_date_time_add_days (at, 1);

            g_date_time_unref (at);
            at = next;
        }
    }
    if (at == NULL || hour < 0 || hour > 23 || minute < 0 || minute > 59)
        return -1;
    return g_date_time_to_unix (at) * 1000;
}

/* --------------------------------------------------------------------------------------------- */

gboolean
ctl_parse_conversation_link (const char *path, char **team, char **named)
{
    g_auto (GStrv) parts = g_strsplit (path != NULL ? path : "", "/", -1);
    guint count = g_strv_length (parts);
    const char *kind, *name;

    *team = NULL;
    *named = NULL;
    if (count != 0 && *parts[count - 1] == '\0')
        count--;
    // "", TEAM, channels or messages, NAME
    if (count != 4 || *parts[0] != '\0')
        return FALSE;
    kind = parts[count - 2];
    name = parts[count - 1];
    if (*parts[count - 3] == '\0' || *name == '\0' || strcmp (name, "@") == 0
        || (strcmp (kind, "channels") != 0 && strcmp (kind, "messages") != 0)
        || (*name == '@' && strcmp (kind, "messages") != 0))
        return FALSE;
    *team = g_strdup (parts[count - 3]);
    *named = *name == '@' ? g_strdup (name) : g_strconcat ("~", name, (char *) NULL);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

char *
ctl_emoji_name (const char *given)
{
    g_autofree char *name = NULL;
    g_autofree char *bare = NULL;
    gsize length;
    const char *symbol;

    if (given == NULL)
        return NULL;
    name = g_strdup (given);
    length = strlen (name);
    // :eyes: as written in a message
    if (length > 2 && name[0] == ':' && name[length - 1] == ':')
    {
        memmove (name, name + 1, length - 2);
        name[length - 2] = '\0';
    }
    if (*name == '\0')
        return NULL;
    // A name, of the table or of a custom emoji of the server
    if (strspn (name, "abcdefghijklmnopqrstuvwxyz0123456789_+-") == strlen (name))
        return g_steal_pointer (&name);
    // The character, with no variation selector, which a keyboard may add
    bare = g_strdup (name);
    {
        char *selector;

        while ((selector = strstr (bare, "\xef\xb8\x8f")) != NULL)
            memmove (selector, selector + 3, strlen (selector + 3) + 1);
    }
    for (gsize i = 0; emoji_name_at (i, &symbol) != NULL; i++)
        if (strcmp (symbol, name) == 0 || strcmp (symbol, bare) == 0)
            return g_strdup (emoji_name_at (i, &symbol));
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

gboolean
ctl_is_message_link (const char *text)
{
    g_autoptr (GUri) link = text != NULL && g_str_has_prefix (text, "https://")
        ? g_uri_parse (text, G_URI_FLAGS_NONE, NULL) : NULL;
    g_auto (GStrv) parts = link != NULL ? g_strsplit (g_uri_get_path (link), "/", -1) : NULL;
    guint count = parts != NULL ? g_strv_length (parts) : 0;

    if (count != 0 && *parts[count - 1] == '\0')
        count--;
    return count >= 3 && strcmp (parts[count - 2], "pl") == 0 && *parts[count - 1] != '\0';
}

/* --------------------------------------------------------------------------------------------- */

gint64
ctl_parse_since (const char *since, GDateTime *now)
{
    g_autoptr (GTimeZone) zone = g_time_zone_new_local ();
    g_autoptr (GDateTime) at = NULL;
    int a, b, c;
    char unit, end;
    gint64 ms;

    if (since == NULL)
        return -1;
    if (sscanf (since, "%d%c%c", &a, &unit, &end) == 2 && a > 0 && *since != '+' && *since != '-')
    {
        const gint64 seconds = unit == 'm' ? 60 : unit == 'h' ? 3600 : unit == 'd' ? 86400 : 0;

        return seconds == 0 ? -1 : (g_date_time_to_unix (now) - seconds * a) * 1000;
    }
    if (sscanf (since, "%d-%d-%d%c", &a, &b, &c, &end) == 3)
        at = g_date_time_new (zone, a, b, c, 0, 0, 0);
    else if (sscanf (since, "%d.%d.%d%c", &a, &b, &c, &end) == 3)
        at = g_date_time_new (zone, c, b, a, 0, 0, 0);
    else if (sscanf (since, "%d.%d%c", &a, &b, &end) == 2)
        at = g_date_time_new (zone, g_date_time_get_year (now), b, a, 0, 0, 0);
    if (at == NULL)
        return -1;
    ms = g_date_time_to_unix (at) * 1000;
    return ms > g_date_time_to_unix (now) * 1000 ? -1 : ms;
}

/* --------------------------------------------------------------------------------------------- */

/* Whether @c may be in a word or a name: letters, digits, and for a name . _ - */
static gboolean
ctl_word_char (gunichar c, gboolean name)
{
    return g_unichar_isalnum (c) || c == '_' || (name && (c == '.' || c == '-'));
}

/* --------------------------------------------------------------------------------------------- */

gboolean
ctl_text_mentions (const char *text, const char *word, gboolean exact)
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

            if (sign != hay && ctl_word_char (g_utf8_get_char (g_utf8_find_prev_char (hay, sign)), FALSE))
                continue;
        }

        // A word inside the name of another is not one: smith in @anna.smith
        if (!name && before != '@')
        {
            const char *p = at;

            while (p != hay && ctl_word_char (g_utf8_get_char (g_utf8_find_prev_char (hay, p)), TRUE))
                p = g_utf8_find_prev_char (hay, p);
            if (p != hay && g_utf8_get_char (g_utf8_find_prev_char (hay, p)) == '@')
                continue;
        }

        // A name may end a sentence: @anna. is @anna
        if (as_name && next == '.' && (after[1] == '\0' || !ctl_word_char (g_utf8_get_char (after + 1), TRUE)))
            next = 0;
        if ((before == 0 || !ctl_word_char (before, FALSE) || name) && (next == 0 || !ctl_word_char (next, as_name)))
        {
            // @name is not in the middle of a word, as in mail@name
            if (name && before != 0 && ctl_word_char (before, FALSE))
                continue;
            return TRUE;
        }
    }
    return FALSE;
}
