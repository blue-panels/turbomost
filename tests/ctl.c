/* turbomost: the time of turbomost ctl schedule --at, the links and servers it takes and the replies it prepares. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <unistd.h>

#include <glib/gstdio.h>

#include "lib/global.h"

#include "src/ctl.h"
#include "src/drafts.h"
#include "src/mentions.h"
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
    // Since: that long ago, or the start of that day; not one to come
    g_assert_cmpint (ctl_parse_since ("2h", now), ==, at (2026, 12, 17, 20, 30));
    g_assert_cmpint (ctl_parse_since ("30m", now), ==, at (2026, 12, 17, 22, 0));
    g_assert_cmpint (ctl_parse_since ("1d", now), ==, at (2026, 12, 16, 22, 30));
    g_assert_cmpint (ctl_parse_since ("16.12", now), ==, at (2026, 12, 16, 0, 0));
    g_assert_cmpint (ctl_parse_since ("01.12.2026", now), ==, at (2026, 12, 1, 0, 0));
    g_assert_cmpint (ctl_parse_since ("2026-12-15", now), ==, at (2026, 12, 15, 0, 0));
    g_assert_cmpint (ctl_parse_since ("18.12", now), ==, -1);
    g_assert_cmpint (ctl_parse_since ("+2h", now), ==, -1);
    g_assert_cmpint (ctl_parse_since ("2w", now), ==, -1);
    g_assert_cmpint (ctl_parse_since ("yesterday", now), ==, -1);
    // Not times
    g_assert_cmpint (ctl_parse_when ("25:00", now), ==, -1);
    g_assert_cmpint (ctl_parse_when ("31.02 10:00", now), ==, -1);
    g_assert_cmpint (ctl_parse_when ("+3w", now), ==, -1);
    g_assert_cmpint (ctl_parse_when ("+3000000d", now), ==, -1);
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

    // Mentions as the server finds them
    g_assert_true (ctl_text_mentions ("ping @Anna please", "@anna", FALSE));
    // Folded as the whole text is: ß is ss, and the place of the mention is in the text as written
    g_assert_true (ctl_text_mentions ("an die STRASSE", "straße", FALSE));
    g_assert_true (ctl_text_mentions ("ß", "ss", FALSE));
    g_assert_false (ctl_text_mentions ("@annabel", "@anna", FALSE));
    {
        gsize start, end;

        g_assert_true (mentions_find ("Привет, @ANNA!", "@anna", FALSE, 0, &start, &end));
        g_assert_cmpuint (start, ==, strlen ("Привет, "));
        g_assert_cmpuint (end, ==, strlen ("Привет, @ANNA"));
    }
    g_assert_true (ctl_text_mentions ("@anna.", "@anna", FALSE));
    g_assert_true (ctl_text_mentions ("cc @pur-on-duty, thanks", "@pur-on-duty", FALSE));
    g_assert_false (ctl_text_mentions ("@anna.smith", "@anna", FALSE));
    g_assert_false (ctl_text_mentions ("@pur-on-duty", "@pur", FALSE));
    g_assert_false (ctl_text_mentions ("mail@anna", "@anna", FALSE));
    g_assert_true (ctl_text_mentions ("Илья, глянь", "илья", FALSE));
    g_assert_false (ctl_text_mentions ("Ильяс", "илья", FALSE));
    g_assert_true (ctl_text_mentions ("ask John Smith", "John Smith", FALSE));
    g_assert_false (ctl_text_mentions ("John and Smith", "John Smith", FALSE));
    // A word of the settings is not a part of the name of another
    g_assert_false (ctl_text_mentions ("@anna.smith", "anna", FALSE));
    g_assert_false (ctl_text_mentions ("@anna-smith", "anna", FALSE));
    g_assert_true (ctl_text_mentions ("@anna, look", "anna", FALSE));
    g_assert_false (ctl_text_mentions ("@anna.smith", "smith", FALSE));
    g_assert_false (ctl_text_mentions ("@anna-smith-x", "smith", FALSE));
    g_assert_true (ctl_text_mentions ("ask smith.", "smith", FALSE));
    g_assert_false (ctl_text_mentions ("mail@anna", "anna", FALSE));
    // The first name as it is written: Will is not will
    g_assert_true (ctl_text_mentions ("ask Will", "Will", TRUE));
    g_assert_false (ctl_text_mentions ("it will do", "Will", TRUE));

    // Links to a message, by their path
    g_assert_true (ctl_is_message_link ("https://chat.example.com/core/pl/abc"));
    g_assert_true (ctl_is_message_link ("https://chat.example.com/mm/_redirect/pl/abc/"));
    g_assert_false (ctl_is_message_link ("https://chat.example.com/core/messages/@anna?next=/pl/abc"));
    g_assert_false (ctl_is_message_link ("https://chat.example.com/core/pl/"));
    g_assert_false (ctl_is_message_link ("http://chat.example.com/core/pl/abc"));
    g_assert_false (ctl_is_message_link ("@anna"));

    // Commands of the server: one line, with nothing in it that is not seen
    g_assert_true (ctl_is_command ("/away"));
    g_assert_false (ctl_is_command ("away"));
    g_assert_false (ctl_is_command ("/"));
    g_assert_false (ctl_is_command ("//comment"));
    g_assert_false (ctl_is_command ("/deploy app dev\n/deploy app prod"));
    g_assert_false (ctl_is_command ("/deploy app \xe2\x80\xaeprod"));
    g_assert_false (ctl_is_command ("/deploy app pro\xcd\x8f" "d"));
    g_assert_true (ctl_is_command ("/me \xe2\x9d\xa4\xef\xb8\x8f"));

    // Emoji as people write them
    {
        static const char *const pairs[][2] = {
            { "eyes", "eyes" }, { ":white_check_mark:", "white_check_mark" }, { "\xf0\x9f\x91\x80", "eyes" },
            { "\xf0\x9f\x91\x8d", "+1" }, { "\xe2\x9c\x94\xef\xb8\x8f", "heavy_check_mark" },
            { "custom-one_2", "custom-one_2" }, { "::", NULL }, { "", NULL }, { "Eyes", NULL }, { "a b", NULL },
        };

        for (guint i = 0; i < G_N_ELEMENTS (pairs); i++)
        {
            g_autofree char *name = ctl_emoji_name (pairs[i][0]);

            g_assert_cmpstr (name, ==, pairs[i][1]);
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
    g_assert_true (g_str_has_suffix (path, "/turbomost/drafts/chat.example.com_mm/c1_r1/text.md"));
    g_assert_true (drafts_put ("https://chat.example.com/mm", "c1", "r1", "ответ", NULL, TRUE, NULL));
    g_assert_null (drafts_peek ("https://chat.example.com/mm", "c1", NULL));
    text = drafts_peek ("https://chat.example.com/mm", "c1", "r1");
    g_assert_cmpstr (text, ==, "ответ");
    drafts_drop ("https://chat.example.com/mm", "c1", "r1");
    g_assert_null (drafts_peek ("https://chat.example.com/mm", "c1", "r1"));
    // With files: in their order, two of one name both, gone once taken
    {
        g_autoptr (GPtrArray) both = g_ptr_array_new_with_free_func (post_file_free);
        g_autoptr (GPtrArray) none = NULL;
        GPtrArray *files = NULL;
        g_autofree char *taken = NULL;
        g_autofree char *data = NULL;
        post_file_t *file;

        file = post_file_new (NULL, "shot.png", 5);
        file->data = g_bytes_new ("first", 5);
        g_ptr_array_add (both, file);
        file = post_file_new (NULL, "shot.png", 6);
        file->data = g_bytes_new ("second", 6);
        g_ptr_array_add (both, file);
        // Bigger than the files of the settings may be
        file = post_file_new (NULL, "big.bin", 3 * 1024 * 1024);
        file->data = g_bytes_new_take (g_malloc0 (3 * 1024 * 1024), 3 * 1024 * 1024);
        g_ptr_array_add (both, file);
        g_assert_true (drafts_put ("https://chat.example.com", "c2", NULL, "", both, TRUE, NULL));
        g_ptr_array_remove_index (both, 2);
        taken = drafts_take ("https://chat.example.com", "c2", NULL, &files, NULL);
        g_assert_cmpstr (taken, ==, "");
        g_assert_nonnull (files);
        g_assert_cmpuint (files->len, ==, 3);
        g_assert_true (g_str_has_suffix (g_ptr_array_index (files, 0), "/files/0/shot.png"));
        g_assert_true (g_file_get_contents (g_ptr_array_index (files, 1), &data, NULL, NULL));
        g_assert_cmpstr (data, ==, "second");
        {
            g_autofree char *slot = g_path_get_dirname (g_ptr_array_index (files, 0));
            g_autofree char *all = g_path_get_dirname (slot);
            g_autofree char *dir = g_path_get_dirname (all);

            drafts_files_done (files);
            g_assert_false (g_file_test (dir, G_FILE_TEST_EXISTS));
        }
        // A slot that cannot be read does not hide the files after it.
        {
            g_autofree char *reply = drafts_path ("https://chat.example.com", "c5", NULL);
            g_autofree char *dir = g_path_get_dirname (reply);
            g_autofree char *first = g_build_filename (dir, "files", "0", "shot.png", (char *) NULL);
            GPtrArray *rest = NULL;
            g_autofree char *gap = NULL;

            g_assert_true (drafts_put ("https://chat.example.com", "c5", NULL, "gap", both, TRUE, NULL));
            g_assert_cmpint (g_unlink (first), ==, 0);
            g_autofree char *kept = NULL;

            gap = drafts_take ("https://chat.example.com", "c5", NULL, &rest, &kept);
            g_assert_cmpstr (gap, ==, "gap");
            // A file not there leaves nothing to keep.
            g_assert_null (kept);
            g_assert_nonnull (rest);
            g_assert_cmpuint (rest->len, ==, 1);
            g_assert_true (g_str_has_suffix (g_ptr_array_index (rest, 0), "/files/1/shot.png"));
            drafts_files_done (rest);
        }
        // Not to replace: put where there is none, refused where one is
        {
            g_autoptr (GError) error = NULL;
            g_autofree char *still = NULL;

            g_assert_true (drafts_put ("https://chat.example.com", "c6", NULL, "first", NULL, FALSE, NULL));
            g_assert_false (drafts_put ("https://chat.example.com", "c6", NULL, "second", NULL, FALSE, &error));
            g_assert_error (error, G_FILE_ERROR, G_FILE_ERROR_EXIST);
            still = drafts_peek ("https://chat.example.com", "c6", NULL);
            g_assert_cmpstr (still, ==, "first");
            drafts_drop ("https://chat.example.com", "c6", NULL);
        }
        // One put again with none has none of the one before: the text and the files go together.
        g_assert_true (drafts_put ("https://chat.example.com", "c2", NULL, "with", both, TRUE, NULL));
        g_assert_true (drafts_put ("https://chat.example.com", "c2", NULL, "text", NULL, TRUE, NULL));
        g_clear_pointer (&taken, g_free);
        taken = drafts_take ("https://chat.example.com", "c2", NULL, &none, NULL);
        g_assert_cmpstr (taken, ==, "text");
        g_assert_null (none);
        g_assert_null (drafts_peek ("https://chat.example.com", "c2", NULL));
    }
    // One written before replies had files, CHANNEL.md, is still taken.
    {
        g_autofree char *reply = drafts_path ("https://chat.example.com", "c4", NULL);
        g_autofree char *dir = g_path_get_dirname (reply);
        g_autofree char *legacy = g_strconcat (dir, ".md", (char *) NULL);
        g_autofree char *was = NULL;
        GPtrArray *none = NULL;

        g_assert_true (g_file_set_contents (legacy, "before", -1, NULL));
        was = drafts_peek ("https://chat.example.com", "c4", NULL);
        g_assert_cmpstr (was, ==, "before");
        g_clear_pointer (&was, g_free);
        was = drafts_take ("https://chat.example.com", "c4", NULL, &none, NULL);
        g_assert_cmpstr (was, ==, "before");
        g_assert_null (none);
        g_assert_false (g_file_test (legacy, G_FILE_TEST_EXISTS));
        // A new one in place of one of before: the one of before does not come back after it.
        g_assert_true (g_file_set_contents (legacy, "before", -1, NULL));
        g_assert_true (drafts_put ("https://chat.example.com", "c4", NULL, "new", NULL, TRUE, NULL));
        g_clear_pointer (&was, g_free);
        was = drafts_take ("https://chat.example.com", "c4", NULL, NULL, NULL);
        g_assert_cmpstr (was, ==, "new");
        g_assert_null (drafts_peek ("https://chat.example.com", "c4", NULL));
    }
    // A link where a reply is: the link goes, what it leads to stays.
    {
        g_autofree char *kept = g_build_filename (home, "kept", (char *) NULL);
        g_autofree char *inside = g_build_filename (kept, "file", (char *) NULL);
        g_autofree char *reply = drafts_path ("https://chat.example.com", "c3", NULL);
        g_autofree char *dir = g_path_get_dirname (reply);
        g_autofree char *parent = g_path_get_dirname (dir);

        g_assert_cmpint (g_mkdir_with_parents (kept, 0700), ==, 0);
        g_assert_true (g_file_set_contents (inside, "x", -1, NULL));
        g_assert_cmpint (g_mkdir_with_parents (parent, 0700), ==, 0);
        g_assert_cmpint (symlink (kept, dir), ==, 0);
        drafts_drop ("https://chat.example.com", "c3", NULL);
        g_assert_false (g_file_test (dir, G_FILE_TEST_IS_SYMLINK));
        g_assert_true (g_file_test (inside, G_FILE_TEST_EXISTS));
    }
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
