/* turbomost: the time of turbomost ctl schedule --at, and the links it takes. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <stdio.h>

#include "lib/global.h"

#include "ctl.h"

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

        return seconds == 0 ? -1 : (g_date_time_to_unix (now) + seconds * a) * 1000;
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
