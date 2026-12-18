/* turbomost: the messages this program sends later itself. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <sys/stat.h>

#include <glib/gstdio.h>

#include "lib/global.h"

#include "src/scheduled-queue.h"

/* --------------------------------------------------------------------------------------------- */

static const scheduled_t *
nth (const GPtrArray *queue, guint i)
{
    return g_ptr_array_index ((GPtrArray *) queue, i);
}

/* --------------------------------------------------------------------------------------------- */

static const scheduled_t *
by_id (const GPtrArray *queue, const char *id)
{
    for (guint i = 0; i < queue->len; i++)
        if (g_strcmp0 (nth (queue, i)->id, id) == 0)
            return nth (queue, i);
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

int
main (void)
{
    g_autofree char *home = g_dir_make_tmp ("turbomost-queue-XXXXXX", NULL);
    g_autoptr (GPtrArray) files = g_ptr_array_new_with_free_func (post_file_free);
    g_autoptr (GPtrArray) queue = NULL;
    g_autoptr (GPtrArray) due = NULL;
    g_autofree char *first = NULL;
    g_autofree char *second = NULL;
    g_autofree char *demo = NULL;
    g_autofree char *path = NULL;
    g_autofree char *copy = NULL;
    struct stat st;

    g_assert_nonnull (home);
    g_setenv ("XDG_DATA_HOME", home, TRUE);
    g_setenv ("HOME", home, TRUE);

    // None at first
    queue = scheduled_queue_read ();
    g_assert_nonnull (queue);
    g_assert_cmpuint (queue->len, ==, 0);
    g_clear_pointer (&queue, g_ptr_array_unref);

    // Kept with copies of their files, in order of the time, readable by the user alone
    g_ptr_array_add (files, post_file_new (NULL, "../a.txt", 4));
    ((post_file_t *) g_ptr_array_index (files, 0))->data = g_bytes_new_static ("text", 4);
    g_ptr_array_add (files, post_file_new (NULL, "other/a.txt", 5));
    ((post_file_t *) g_ptr_array_index (files, 1))->data = g_bytes_new_static ("other", 5);
    second = scheduled_queue_add ("https://b.example", "c2", "root", "second", files, 2000);
    first = scheduled_queue_add ("https://a.example", "c1", NULL, "first", NULL, 1000);
    demo = scheduled_queue_add ("", "general", NULL, "demo", NULL, 500);
    g_assert_nonnull (first);
    g_assert_nonnull (second);
    queue = scheduled_queue_read ();
    g_assert_cmpuint (queue->len, ==, 3);
    g_assert_cmpstr (nth (queue, 1)->message, ==, "first");
    g_assert_cmpstr (nth (queue, 2)->root_id, ==, "root");
    g_assert_true (nth (queue, 2)->local);
    g_assert_cmpuint (nth (queue, 2)->paths->len, ==, 2);
    copy = g_strdup (g_ptr_array_index (nth (queue, 2)->paths, 0));
    // Two files of one name are two files.
    {
        g_autofree char *one = NULL;
        g_autofree char *two = NULL;

        g_assert_cmpstr (copy, !=, g_ptr_array_index (nth (queue, 2)->paths, 1));
        g_assert_true (g_file_get_contents (copy, &one, NULL, NULL));
        g_assert_true (g_file_get_contents (g_ptr_array_index (nth (queue, 2)->paths, 1), &two, NULL, NULL));
        g_assert_cmpstr (one, ==, "text");
        g_assert_cmpstr (two, ==, "other");
    }
    // The name of another person stays in the directory of the message.
    g_assert_true (g_str_has_suffix (copy, "/a.txt"));
    g_assert_true (g_file_test (copy, G_FILE_TEST_EXISTS));
    path = g_build_filename (home, "turbomost", "scheduled.json", (char *) NULL);
    g_assert_cmpint (g_stat (path, &st), ==, 0);
    g_assert_cmpint (st.st_mode & 0777, ==, 0600);
    g_clear_pointer (&queue, g_ptr_array_unref);

    // One sends them at a time; those whose time came are taken; the demo is not of the servers.
    {
        const int sender = scheduled_queue_sender_lock ();
        gboolean failed = TRUE;

        g_assert_cmpint (sender, >=, 0);
        g_assert_cmpint (scheduled_queue_sender_lock (), <, 0);
        g_assert_true (scheduled_queue_sending ());
        due = scheduled_queue_take_due (NULL, 1500, &failed);
        g_assert_false (failed);
        g_assert_cmpuint (due->len, ==, 1);
        g_assert_cmpstr (nth (due, 0)->id, ==, first);
        g_clear_pointer (&due, g_ptr_array_unref);
        // Taken and being sent, it is neither changed nor taken away.
        g_assert_false (scheduled_queue_change (first, "changed", 3000));
        g_assert_false (scheduled_queue_remove (first));
        due = scheduled_queue_take_due ("", 1500, &failed);
        g_assert_cmpuint (due->len, ==, 1);
        scheduled_queue_done (demo, NULL);
        g_clear_pointer (&due, g_ptr_array_unref);
        // The one sending stops before it is done: the next one takes it again.
        scheduled_queue_sender_unlock (sender);
        g_assert_false (scheduled_queue_sending ());
    }
    {
        const int sender = scheduled_queue_sender_lock ();
        gboolean failed;

        due = scheduled_queue_take_due (NULL, 2500, &failed);
        g_assert_cmpuint (due->len, ==, 2);
        g_clear_pointer (&due, g_ptr_array_unref);
        scheduled_queue_sender_unlock (sender);
    }

    // Left taken by one that stopped, it may be changed; given back, too.
    g_assert_true (scheduled_queue_change (first, "changed", 3000));
    scheduled_queue_release (first);

    // Failed, it stays with its error and is not taken again; another time takes the error away.
    scheduled_queue_done (second, "no answer");
    queue = scheduled_queue_read ();
    g_assert_cmpstr (nth (queue, 0)->error, ==, "no answer");
    g_clear_pointer (&queue, g_ptr_array_unref);
    {
        gboolean failed;

        due = scheduled_queue_take_due (NULL, 100000000, &failed);
    }
    g_assert_cmpuint (due->len, ==, 1);
    g_assert_cmpstr (nth (due, 0)->message, ==, "changed");
    scheduled_queue_release (first);
    g_clear_pointer (&due, g_ptr_array_unref);

    // One that cannot go for a while is tried again, and after so many it waits for the user.
    for (int i = 0; i < 2; i++)
    {
        gboolean failed;

        due = scheduled_queue_take_due (NULL, 100000000, &failed);
        g_assert_cmpuint (due->len, ==, 1);
        g_assert_true (scheduled_queue_retry (first, "no answer", 2));
        g_clear_pointer (&due, g_ptr_array_unref);
    }
    queue = scheduled_queue_read ();
    g_assert_cmpstr (by_id (queue, first)->error, ==, "no answer");
    g_assert_cmpint (by_id (queue, first)->tries, ==, 2);
    g_clear_pointer (&queue, g_ptr_array_unref);
    // Another time lets it go again, with its tries from the start.
    g_assert_true (scheduled_queue_change (first, "changed", 3500));
    queue = scheduled_queue_read ();
    g_assert_null (by_id (queue, first)->error);
    g_assert_cmpint (by_id (queue, first)->tries, ==, 0);
    g_clear_pointer (&queue, g_ptr_array_unref);
    // What is not given stays as the queue has it now.
    g_assert_true (scheduled_queue_change (first, NULL, 3600));
    g_assert_true (scheduled_queue_change (first, "text alone", -1));
    queue = scheduled_queue_read ();
    g_assert_cmpstr (by_id (queue, first)->message, ==, "text alone");
    g_assert_cmpint (by_id (queue, first)->at_ms, ==, 3600);
    g_clear_pointer (&queue, g_ptr_array_unref);

    // Late ones are held, not sent unasked.
    {
        guint held;

        g_assert_true (scheduled_queue_hold_late (100000000, "late", &held));
        g_assert_cmpuint (held, ==, 1);
    }
    {
        gboolean failed;

        due = scheduled_queue_take_due (NULL, 100000000, &failed);
    }
    g_assert_cmpuint (due->len, ==, 0);
    g_clear_pointer (&due, g_ptr_array_unref);

    // Sent, it goes with its files.
    g_assert_true (scheduled_queue_change (second, "second", 4000));
    {
        gboolean failed;

        due = scheduled_queue_take_due (NULL, 4000, &failed);
    }
    g_assert_cmpuint (due->len, ==, 1);
    scheduled_queue_done (second, NULL);
    g_clear_pointer (&due, g_ptr_array_unref);
    g_assert_false (g_file_test (copy, G_FILE_TEST_EXISTS));
    g_assert_true (scheduled_queue_remove (first));
    g_assert_false (scheduled_queue_remove (first));
    queue = scheduled_queue_read ();
    g_assert_cmpuint (queue->len, ==, 0);

    {
        g_autofree char *command = g_strdup_printf ("rm -rf '%s'", home);

        g_assert_cmpint (system (command), ==, 0);
    }
    return 0;
}
