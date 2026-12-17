/* turbomost: the time of turbomost ctl schedule --at, the links and servers it takes and the replies it prepares. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "lib/global.h"

#include "src/ctl.h"
#include "src/drafts.h"
#include "src/servers.h"

/* --------------------------------------------------------------------------------------------- */

static gint64
at (int year, int month, int day, int hour, int minute)
{
    g_autoptr (GTimeZone) zone = g_time_zone_new_local ();
    g_autoptr (GDateTime) time = g_date_time_new (zone, year, month, day, hour, minute, 0);

    return g_date_time_to_unix (time) * 1000;
}

/* --------------------------------------------------------------------------------------------- */

int
main (void)
{
    g_autoptr (GTimeZone) zone = g_time_zone_new_local ();
    g_autoptr (GDateTime) now = g_date_time_new (zone, 2026, 12, 17, 22, 30, 0);
    g_autofree char *home = g_dir_make_tmp ("turbomost-ctl-XXXXXX", NULL);
    g_autofree char *path = NULL;
    g_autofree char *text = NULL;

    // The next one: later today, or tomorrow if it has passed
    g_assert_cmpint (ctl_parse_when ("23:15", now), ==, at (2026, 12, 17, 23, 15));
    g_assert_cmpint (ctl_parse_when ("06:10", now), ==, at (2026, 12, 18, 6, 10));
    g_assert_cmpint (ctl_parse_when ("tomorrow 09:00", now), ==, at (2026, 12, 18, 9, 0));
    g_assert_cmpint (ctl_parse_when ("31.12 18:00", now), ==, at (2026, 12, 31, 18, 0));
    g_assert_cmpint (ctl_parse_when ("02.01.2027 10:05", now), ==, at (2027, 1, 2, 10, 5));
    g_assert_cmpint (ctl_parse_when ("2027-01-02 10:05", now), ==, at (2027, 1, 2, 10, 5));
    g_assert_cmpint (ctl_parse_when ("+15m", now), ==, at (2026, 12, 17, 22, 45));
    g_assert_cmpint (ctl_parse_when ("+2h", now), ==, at (2026, 12, 18, 0, 30));
    g_assert_cmpint (ctl_parse_when ("+1d", now), ==, at (2026, 12, 18, 22, 30));
    // Not times
    g_assert_cmpint (ctl_parse_when ("25:00", now), ==, -1);
    g_assert_cmpint (ctl_parse_when ("31.02 10:00", now), ==, -1);
    g_assert_cmpint (ctl_parse_when ("+3w", now), ==, -1);
    g_assert_cmpint (ctl_parse_when ("soon", now), ==, -1);
    g_assert_cmpint (ctl_parse_when ("10:00 tomorrow", now), ==, -1);

    // The links Copy link gives: a channel, a person, a group; with a server under a path too
    {
        static const struct
        {
            const char *path, *team, *named;
        } links[] = {
            { "/core/channels/town-square", "core", "~town-square" },
            { "/core/channels/dev/", "core", "~dev" },
            { "/mm/core/channels/dev", NULL, NULL },  // the path of a server is taken away before
            { "/core/messages/@anna", "core", "@anna" },
            { "/core/messages/0f3a9c", "core", "~0f3a9c" },
            { "/core/pl/abc", NULL, NULL },
            { "/core/channels/@anna", NULL, NULL },
            { "/core/messages/@", NULL, NULL },
            { "/channels/dev", NULL, NULL },
            { "//channels/dev", NULL, NULL },
        };

        for (guint i = 0; i < G_N_ELEMENTS (links); i++)
        {
            g_autofree char *team = NULL;
            g_autofree char *named = NULL;

            g_assert_cmpint (ctl_parse_conversation_link (links[i].path, &team, &named), ==, links[i].team != NULL);
            g_assert_cmpstr (team, ==, links[i].team);
            g_assert_cmpstr (named, ==, links[i].named);
        }
    }

    // --server as people write it: with or with no https://, any letters, a "/" at the end
    g_assert_true (servers_same ("https://Chat.example.com/", "chat.example.com"));
    g_assert_true (servers_same ("https://chat.example.com/mm", "CHAT.example.com/mm/"));
    g_assert_false (servers_same ("https://chat.example.com/mm", "chat.example.com"));
    g_assert_false (servers_same ("https://chat.example.com", "http://chat.example.com"));

    // A reply prepared for a thread, apart from one for its channel
    g_setenv ("XDG_DATA_HOME", home, TRUE);
    path = drafts_path ("https://chat.example.com/mm", "c1", "r1");
    g_assert_true (g_str_has_suffix (path, "/turbomost/drafts/chat.example.com_mm/c1_r1.md"));
    g_assert_true (drafts_put ("https://chat.example.com/mm", "c1", "r1", "ответ"));
    g_assert_null (drafts_peek ("https://chat.example.com/mm", "c1", NULL));
    text = drafts_peek ("https://chat.example.com/mm", "c1", "r1");
    g_assert_cmpstr (text, ==, "ответ");
    drafts_drop ("https://chat.example.com/mm", "c1", "r1");
    g_assert_null (drafts_peek ("https://chat.example.com/mm", "c1", "r1"));
    // An ID does not lead out of the directory.
    g_clear_pointer (&path, g_free);
    path = drafts_path ("https://chat.example.com", "../x", NULL);
    g_assert_null (strstr (path, "/../"));

    {
        g_autofree char *command = g_strdup_printf ("rm -rf '%s'", home);

        g_assert_cmpint (system (command), ==, 0);
    }
    return 0;
}
