/* turbomost: messages this program sends later itself, where the server cannot. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <unistd.h>

#include <glib/gstdio.h>
#include <json-glib/json-glib.h>

#include "lib/global.h"
#include "lib/mcconfig.h"

#include "scheduled-queue.h"

#define QUEUE_UNIT          "turbomost-scheduled"
#define QUEUE_CRON_MARK     "# turbomost --send-scheduled"

static gboolean queue_woken = FALSE;

/* --------------------------------------------------------------------------------------------- */

static char *
queue_dir (void)
{
    return g_build_filename (g_get_user_data_dir (), "turbomost", (char *) NULL);
}

/* --------------------------------------------------------------------------------------------- */

static char *
queue_file (void)
{
    g_autofree char *dir = queue_dir ();

    return g_build_filename (dir, "scheduled.json", (char *) NULL);
}

/* --------------------------------------------------------------------------------------------- */

static char *
queue_files_dir (const char *id)
{
    g_autofree char *dir = queue_dir ();

    return g_build_filename (dir, "scheduled", id, (char *) NULL);
}

/* --------------------------------------------------------------------------------------------- */

/* The program and another of it, run by a timer, take turns: -1 if the lock cannot be had */
static int
queue_lock (void)
{
    g_autofree char *dir = queue_dir ();
    g_autofree char *path = g_build_filename (dir, "scheduled.lock", (char *) NULL);
    int fd;

    if (g_mkdir_with_parents (dir, 0700) != 0)
        return -1;
    fd = open (path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0)
        return -1;
    while (flock (fd, LOCK_EX) != 0)
        if (errno != EINTR)
        {
            close (fd);
            return -1;
        }
    return fd;
}

/* --------------------------------------------------------------------------------------------- */

static void
queue_unlock (int fd)
{
    (void) flock (fd, LOCK_UN);
    close (fd);
}

/* --------------------------------------------------------------------------------------------- */

static int
queue_open_sender (void)
{
    g_autofree char *dir = queue_dir ();
    g_autofree char *path = g_build_filename (dir, "scheduled.sending.lock", (char *) NULL);

    if (g_mkdir_with_parents (dir, 0700) != 0)
        return -1;
    return open (path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
}

/* --------------------------------------------------------------------------------------------- */

/* Whether one sends them now: one taken with nobody sending was left by one that stopped. */
static gboolean
queue_sender_busy (void)
{
    const int fd = queue_open_sender ();
    gboolean busy;

    if (fd < 0)
        return FALSE;
    busy = flock (fd, LOCK_EX | LOCK_NB) != 0;
    if (!busy)
        (void) flock (fd, LOCK_UN);
    close (fd);
    return busy;
}

/* --------------------------------------------------------------------------------------------- */

/* Whole or not at all, readable by the user alone: written beside it and put in its place */
static gboolean
queue_write (const char *path, const char *data, gsize len)
{
    g_autofree char *temp = g_strconcat (path, ".XXXXXX", (char *) NULL);
    const int fd = g_mkstemp_full (temp, O_WRONLY | O_CLOEXEC, 0600);
    gsize done = 0;

    if (fd < 0)
        return FALSE;
    while (done < len)
    {
        const ssize_t n = write (fd, data + done, len - done);

        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        done += (gsize) n;
    }
    {
        // Closed in any case: a descriptor left open would keep the space of the file taken.
        const gboolean written = done == len && fsync (fd) == 0;
        const gboolean closed = close (fd) == 0;

        if (!written || !closed || g_rename (temp, path) != 0)
        {
            (void) g_unlink (temp);
            return FALSE;
        }
    }
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

static gint
queue_order (gconstpointer a, gconstpointer b)
{
    const scheduled_t *one = *(const scheduled_t *const *) a;
    const scheduled_t *other = *(const scheduled_t *const *) b;

    return one->at_ms < other->at_ms ? -1 : one->at_ms > other->at_ms ? 1 : g_strcmp0 (one->id, other->id);
}

/* --------------------------------------------------------------------------------------------- */

static const char *
queue_string (JsonObject *object, const char *member)
{
    JsonNode *node = json_object_get_member (object, member);

    return node != NULL && json_node_get_value_type (node) == G_TYPE_STRING ? json_node_get_string (node) : NULL;
}

/* --------------------------------------------------------------------------------------------- */

static gint64
queue_integer (JsonObject *object, const char *member)
{
    JsonNode *node = json_object_get_member (object, member);

    return node != NULL && json_node_get_value_type (node) == G_TYPE_INT64 ? json_node_get_int (node) : 0;
}

/* --------------------------------------------------------------------------------------------- */

/* Under the lock. A file not there is an empty queue; one not read is NULL. */
static GPtrArray *
queue_load (void)
{
    g_autofree char *path = queue_file ();
    g_autoptr (JsonParser) parser = json_parser_new ();
    GPtrArray *queue = g_ptr_array_new_with_free_func (scheduled_free);
    g_autoptr (GError) error = NULL;
    JsonNode *root;
    JsonArray *array;

    if (!g_file_test (path, G_FILE_TEST_EXISTS))
        return queue;
    if (!json_parser_load_from_file (parser, path, &error))
    {
        g_ptr_array_unref (queue);
        return NULL;
    }
    root = json_parser_get_root (parser);
    // A queue not as this program writes it is not read: written over, its messages would be lost.
    {
        JsonNode *member = root != NULL && JSON_NODE_HOLDS_OBJECT (root)
            ? json_object_get_member (json_node_get_object (root), "messages") : NULL;

        array = member != NULL && JSON_NODE_HOLDS_ARRAY (member) ? json_node_get_array (member) : NULL;
    }
    if (array == NULL)
    {
        g_ptr_array_unref (queue);
        return NULL;
    }
    for (guint i = 0; i < json_array_get_length (array); i++)
    {
        JsonNode *node = json_array_get_element (array, i);
        JsonObject *object = JSON_NODE_HOLDS_OBJECT (node) ? json_node_get_object (node) : NULL;
        JsonNode *files_node = object != NULL ? json_object_get_member (object, "files") : NULL;
        JsonArray *files = files_node != NULL && JSON_NODE_HOLDS_ARRAY (files_node) ? json_node_get_array (files_node) : NULL;
        scheduled_t *s;

        if (object == NULL || queue_string (object, "id") == NULL || queue_string (object, "host") == NULL
            || queue_string (object, "channel_id") == NULL
            || (files_node != NULL && files == NULL))
        {
            g_ptr_array_unref (queue);
            return NULL;
        }
        s = scheduled_new ();
        s->local = TRUE;
        s->id = g_strdup (queue_string (object, "id"));
        s->host = g_strdup (queue_string (object, "host"));
        s->channel_id = g_strdup (queue_string (object, "channel_id"));
        s->root_id = g_strdup (queue_string (object, "root_id"));
        s->message = g_strdup (queue_string (object, "message") != NULL ? queue_string (object, "message") : "");
        s->error = g_strdup (queue_string (object, "error"));
        s->at_ms = queue_integer (object, "at");
        s->update_ms = queue_integer (object, "taken");  // when it was taken to be sent, 0 for not
        s->sending = s->update_ms != 0;
        s->tries = (int) queue_integer (object, "tries");
        for (guint j = 0; files != NULL && j < json_array_get_length (files); j++)
        {
            JsonNode *file = json_array_get_element (files, j);

            if (json_node_get_value_type (file) != G_TYPE_STRING)
                continue;
            if (s->paths == NULL)
                s->paths = g_ptr_array_new_with_free_func (g_free);
            g_ptr_array_add (s->paths, g_strdup (json_node_get_string (file)));
        }
        g_ptr_array_add (queue, s);
    }
    g_ptr_array_sort (queue, queue_order);
    return queue;
}

/* --------------------------------------------------------------------------------------------- */

/* Under the lock: whole or not at all, readable by the user alone */
static gboolean
queue_save (const GPtrArray *queue)
{
    g_autofree char *path = queue_file ();
    g_autoptr (JsonBuilder) builder = json_builder_new ();
    g_autoptr (JsonGenerator) generator = json_generator_new ();
    g_autoptr (JsonNode) root = NULL;
    g_autofree char *data = NULL;
    gsize len;

    json_builder_begin_object (builder);
    json_builder_set_member_name (builder, "messages");
    json_builder_begin_array (builder);
    for (guint i = 0; i < queue->len; i++)
    {
        const scheduled_t *s = g_ptr_array_index ((GPtrArray *) queue, i);

        json_builder_begin_object (builder);
        json_builder_set_member_name (builder, "id");
        json_builder_add_string_value (builder, s->id);
        json_builder_set_member_name (builder, "host");
        json_builder_add_string_value (builder, s->host);
        json_builder_set_member_name (builder, "channel_id");
        json_builder_add_string_value (builder, s->channel_id);
        if (s->root_id != NULL)
        {
            json_builder_set_member_name (builder, "root_id");
            json_builder_add_string_value (builder, s->root_id);
        }
        json_builder_set_member_name (builder, "message");
        json_builder_add_string_value (builder, s->message);
        json_builder_set_member_name (builder, "at");
        json_builder_add_int_value (builder, s->at_ms);
        if (s->sending)
        {
            json_builder_set_member_name (builder, "taken");
            json_builder_add_int_value (builder, s->update_ms);
        }
        if (s->tries != 0)
        {
            json_builder_set_member_name (builder, "tries");
            json_builder_add_int_value (builder, s->tries);
        }
        if (s->error != NULL)
        {
            json_builder_set_member_name (builder, "error");
            json_builder_add_string_value (builder, s->error);
        }
        if (s->paths != NULL)
        {
            json_builder_set_member_name (builder, "files");
            json_builder_begin_array (builder);
            for (guint j = 0; j < s->paths->len; j++)
                json_builder_add_string_value (builder, g_ptr_array_index (s->paths, j));
            json_builder_end_array (builder);
        }
        json_builder_end_object (builder);
    }
    json_builder_end_array (builder);
    json_builder_end_object (builder);
    root = json_builder_get_root (builder);
    json_generator_set_root (generator, root);
    json_generator_set_pretty (generator, TRUE);
    data = json_generator_to_data (generator, &len);
    return queue_write (path, data, len);
}

/* --------------------------------------------------------------------------------------------- */

static scheduled_t *
queue_find (GPtrArray *queue, const char *id, guint *index)
{
    for (guint i = 0; queue != NULL && i < queue->len; i++)
    {
        scheduled_t *s = g_ptr_array_index (queue, i);

        if (g_strcmp0 (s->id, id) == 0)
        {
            if (index != NULL)
                *index = i;
            return s;
        }
    }
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

/* A directory with its files and the directories of one level under it */
static void
queue_remove_dir (const char *dir, int depth)
{
    g_autoptr (GDir) handle = g_dir_open (dir, 0, NULL);
    const char *name;

    while (handle != NULL && (name = g_dir_read_name (handle)) != NULL)
    {
        g_autofree char *path = g_build_filename (dir, name, (char *) NULL);

        if (depth > 0 && g_file_test (path, G_FILE_TEST_IS_DIR) && !g_file_test (path, G_FILE_TEST_IS_SYMLINK))
            queue_remove_dir (path, depth - 1);
        else
            (void) g_unlink (path);
    }
    (void) g_rmdir (dir);
}

/* --------------------------------------------------------------------------------------------- */

static void
queue_remove_files (const char *id)
{
    g_autofree char *dir = queue_files_dir (id);

    queue_remove_dir (dir, 1);
}

/* --------------------------------------------------------------------------------------------- */
/*** public functions ****************************************************************************/
/* --------------------------------------------------------------------------------------------- */

GPtrArray *
scheduled_queue_read (void)
{
    const int lock = queue_lock ();
    GPtrArray *queue;

    if (lock < 0)
        return NULL;
    queue = queue_load ();
    queue_unlock (lock);
    return queue;
}

/* --------------------------------------------------------------------------------------------- */

char *
scheduled_queue_add (const char *host, const char *channel_id, const char *root_id, const char *message,
                     const GPtrArray *files, gint64 at_ms)
{
    const int lock = queue_lock ();
    g_autoptr (GPtrArray) queue = NULL;
    scheduled_t *s;
    char *id = NULL;

    if (lock < 0)
        return NULL;
    queue = queue_load ();
    if (queue != NULL)
    {
        s = scheduled_new ();
        s->local = TRUE;
        s->id = g_uuid_string_random ();
        s->host = g_strdup (host);
        s->channel_id = g_strdup (channel_id);
        s->root_id = root_id != NULL && *root_id != '\0' ? g_strdup (root_id) : NULL;
        s->message = g_strdup (message);
        s->at_ms = at_ms;
        // The files are copied: the ones attached may be gone by the time it is sent.
        for (guint i = 0; files != NULL && i < files->len; i++)
        {
            const post_file_t *file = g_ptr_array_index ((GPtrArray *) files, i);
            // Each in a directory of its own: two files may have one name.
            g_autofree char *top = queue_files_dir (s->id);
            g_autofree char *number = g_strdup_printf ("%u", i);
            g_autofree char *dir = g_build_filename (top, number, (char *) NULL);
            g_autofree char *name = g_path_get_basename (file->name);
            g_autofree char *path = g_build_filename (dir, name, (char *) NULL);
            gsize len = 0;
            const char *bytes = file->data != NULL ? g_bytes_get_data (file->data, &len) : NULL;

            if (bytes == NULL || g_mkdir_with_parents (dir, 0700) != 0
                || !queue_write (path, bytes, len))
            {
                queue_remove_files (s->id);
                scheduled_free (s);
                s = NULL;
                break;
            }
            if (s->paths == NULL)
                s->paths = g_ptr_array_new_with_free_func (g_free);
            g_ptr_array_add (s->paths, g_steal_pointer (&path));
        }
        if (s != NULL)
        {
            id = g_strdup (s->id);
            g_ptr_array_add (queue, s);
            if (!queue_save (queue))
            {
                queue_remove_files (id);
                g_clear_pointer (&id, g_free);
            }
        }
    }
    queue_unlock (lock);
    return id;
}

/* --------------------------------------------------------------------------------------------- */

gboolean
scheduled_queue_change (const char *id, const char *message, gint64 at_ms)
{
    const int lock = queue_lock ();
    g_autoptr (GPtrArray) queue = NULL;
    scheduled_t *s;
    gboolean ok = FALSE;

    if (lock < 0)
        return FALSE;
    queue = queue_load ();
    s = queue_find (queue, id, NULL);
    // One being sent is not changed under the one sending it; one left taken by one that stopped is.
    if (s != NULL && !(s->sending && queue_sender_busy ()))
    {
        // What is not given stays as it is now, which another may have changed.
        if (message != NULL)
        {
            g_free (s->message);
            s->message = g_strdup (message);
        }
        // Left taken by one that stopped, it is free again.
        s->sending = FALSE;
        s->update_ms = 0;
        // Another time, or Send now, is what lets one held or failed go again; the text alone not.
        if (at_ms >= 0 && at_ms != s->at_ms)
        {
            g_clear_pointer (&s->error, g_free);
            s->tries = 0;
        }
        if (at_ms >= 0)
            s->at_ms = at_ms;
        ok = queue_save (queue);
    }
    queue_unlock (lock);
    return ok;
}

/* --------------------------------------------------------------------------------------------- */

gboolean
scheduled_queue_remove (const char *id)
{
    const int lock = queue_lock ();
    g_autoptr (GPtrArray) queue = NULL;
    guint index;
    gboolean ok = FALSE;

    if (lock < 0)
        return FALSE;
    queue = queue_load ();
    // One being sent goes anyway: it is not taken away under the one sending it.
    if (queue_find (queue, id, &index) != NULL
        && !(((const scheduled_t *) g_ptr_array_index (queue, index))->sending && queue_sender_busy ()))
    {
        g_ptr_array_remove_index (queue, index);
        ok = queue_save (queue);
        if (ok)
            queue_remove_files (id);
    }
    queue_unlock (lock);
    return ok;
}

/* --------------------------------------------------------------------------------------------- */

GPtrArray *
scheduled_queue_take_due (const char *host, gint64 now_ms, gboolean *failed)
{
    const int lock = queue_lock ();
    g_autoptr (GPtrArray) queue = NULL;
    GPtrArray *due = g_ptr_array_new_with_free_func (scheduled_free);
    gboolean changed = FALSE;

    *failed = lock < 0;
    if (lock < 0)
        return due;
    queue = queue_load ();
    *failed = queue == NULL;
    for (guint i = 0; queue != NULL && i < queue->len; i++)
    {
        scheduled_t *s = g_ptr_array_index (queue, i);
        scheduled_t *copy;

        // Those of the demo, with no server, are only for the program that shows it.
        if (s->at_ms > now_ms || s->error != NULL || (host != NULL ? g_strcmp0 (s->host, host) != 0 : *s->host == '\0')
)
            continue;
        s->sending = TRUE;
        s->update_ms = now_ms;
        changed = TRUE;
        copy = scheduled_new ();
        copy->local = TRUE;
        copy->sending = TRUE;
        copy->id = g_strdup (s->id);
        copy->host = g_strdup (s->host);
        copy->channel_id = g_strdup (s->channel_id);
        copy->root_id = g_strdup (s->root_id);
        copy->message = g_strdup (s->message);
        copy->at_ms = s->at_ms;
        if (s->paths != NULL)
        {
            copy->paths = g_ptr_array_new_with_free_func (g_free);
            for (guint j = 0; j < s->paths->len; j++)
                g_ptr_array_add (copy->paths, g_strdup (g_ptr_array_index (s->paths, j)));
        }
        g_ptr_array_add (due, copy);
    }
    // Not saved, none is taken: another one would send them again.
    if (changed && !queue_save (queue))
    {
        g_ptr_array_set_size (due, 0);
        *failed = TRUE;
    }
    queue_unlock (lock);
    return due;
}

/* --------------------------------------------------------------------------------------------- */

gboolean
scheduled_queue_done (const char *id, const char *error)
{
    const int lock = queue_lock ();
    g_autoptr (GPtrArray) queue = NULL;
    scheduled_t *s;
    guint index;
    gboolean saved = FALSE;

    if (lock < 0)
        return FALSE;
    queue = queue_load ();
    s = queue_find (queue, id, &index);
    if (s != NULL)
    {
        if (error == NULL)
            g_ptr_array_remove_index (queue, index);
        else
        {
            s->sending = FALSE;
            s->update_ms = 0;
            g_free (s->error);
            s->error = g_strdup (error);
        }
        saved = queue_save (queue);
        if (saved && error == NULL)
            queue_remove_files (id);
    }
    queue_unlock (lock);
    return saved;
}

/* --------------------------------------------------------------------------------------------- */

void
scheduled_queue_release (const char *id)
{
    const int lock = queue_lock ();
    g_autoptr (GPtrArray) queue = NULL;
    scheduled_t *s;

    if (lock < 0)
        return;
    queue = queue_load ();
    s = queue_find (queue, id, NULL);
    if (s != NULL && s->sending)
    {
        s->sending = FALSE;
        s->update_ms = 0;
        (void) queue_save (queue);
    }
    queue_unlock (lock);
}

/* --------------------------------------------------------------------------------------------- */

gboolean
scheduled_queue_retry (const char *id, const char *error, int most)
{
    const int lock = queue_lock ();
    g_autoptr (GPtrArray) queue = NULL;
    scheduled_t *s;
    gboolean saved = FALSE;

    if (lock < 0)
        return FALSE;
    queue = queue_load ();
    s = queue_find (queue, id, NULL);
    if (s != NULL)
    {
        s->sending = FALSE;
        s->update_ms = 0;
        // After so many tries it is told of, and waits for the user.
        if (++s->tries >= most)
            s->error = g_strdup (error);
        saved = queue_save (queue);
    }
    queue_unlock (lock);
    return saved;
}

/* --------------------------------------------------------------------------------------------- */

gboolean
scheduled_queue_hold_late (gint64 now_ms, const char *error, guint *held_out)
{
    const int lock = queue_lock ();
    g_autoptr (GPtrArray) queue = NULL;
    guint held = 0;
    gboolean busy;

    *held_out = 0;
    if (lock < 0)
        return FALSE;
    busy = queue_sender_busy ();
    queue = queue_load ();
    if (queue == NULL)
    {
        queue_unlock (lock);
        return FALSE;
    }
    for (guint i = 0; queue != NULL && i < queue->len; i++)
    {
        scheduled_t *s = g_ptr_array_index (queue, i);

        // One left taken by one that stopped is held as the others; not one being sent now.
        // Those of the demo are not of the servers the question was about.
        if (s->at_ms > now_ms || s->error != NULL || (s->sending && busy) || *s->host == '\0')
            continue;
        s->sending = FALSE;
        s->update_ms = 0;
        s->error = g_strdup (error);
        held++;
    }
    if (held != 0 && !queue_save (queue))
    {
        queue_unlock (lock);
        return FALSE;
    }
    queue_unlock (lock);
    *held_out = held;
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

int
scheduled_queue_sender_lock (void)
{
    const int fd = queue_open_sender ();

    if (fd >= 0 && flock (fd, LOCK_EX | LOCK_NB) != 0)
    {
        const int why = errno;

        close (fd);
        return why == EWOULDBLOCK ? SCHEDULED_QUEUE_BUSY : -1;
    }
    return fd;
}

/* --------------------------------------------------------------------------------------------- */

void
scheduled_queue_sender_unlock (int fd)
{
    if (fd >= 0)
        queue_unlock (fd);
}

/* --------------------------------------------------------------------------------------------- */

gboolean
scheduled_queue_sending (void)
{
    return queue_sender_busy ();
}

/* --------------------------------------------------------------------------------------------- */

/* The program itself, for the timer to run */
char *
scheduled_queue_program (void)
{
    char *self = g_file_read_link ("/proc/self/exe", NULL);

    return self != NULL ? self : g_find_program_in_path ("turbomost");
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
queue_run (const char *const *argv, const char *input, char **output)
{
    g_autoptr (GSubprocess) process = NULL;
    gboolean ok;

    process = g_subprocess_newv (argv,
                                 (input != NULL ? G_SUBPROCESS_FLAGS_STDIN_PIPE : G_SUBPROCESS_FLAGS_NONE)
                                     | G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE,
                                 NULL);
    if (process == NULL)
        return FALSE;
    ok = g_subprocess_communicate_utf8 (process, input, NULL, output, NULL, NULL);
    return ok && g_subprocess_get_if_exited (process) && g_subprocess_get_exit_status (process) == 0;
}

/* --------------------------------------------------------------------------------------------- */

/* The table of cron of the user as it is, "" for none; FALSE if it could not be read, and then it is
   not to be written either: the lines of the user would be lost. */
static gboolean
queue_read_crontab (char **table)
{
    g_autoptr (GSubprocess) process =
        g_subprocess_new (G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE, NULL, "crontab", "-l",
                          NULL);
    g_autoptr (GBytes) out = NULL;
    g_autoptr (GBytes) err = NULL;
    gsize len = 0;
    const char *data;

    *table = NULL;
    if (process == NULL || !g_subprocess_communicate (process, NULL, NULL, &out, &err, NULL)
        || !g_subprocess_get_if_exited (process))
        return FALSE;
    if (g_subprocess_get_exit_status (process) != 0)
    {
        g_autofree char *why = err != NULL ? g_strndup (g_bytes_get_data (err, NULL), g_bytes_get_size (err)) : NULL;

        // Only "no crontab for user" is an empty one.
        if (why == NULL || strstr (why, "no crontab") == NULL)
            return FALSE;
        *table = g_strdup ("");
        return TRUE;
    }
    data = out != NULL ? g_bytes_get_data (out, &len) : NULL;
    *table = data != NULL ? g_strndup (data, len) : g_strdup ("");
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

/* One timer for the nearest message, in files of the user: a timer made by systemd-run would not
   live through a restart. Persistent: one missed while the computer was off runs when it is on. */
static gboolean
queue_wake_systemd (const GPtrArray *queue, const char *program)
{
    const char *const reload[] = { "systemctl", "--user", "daemon-reload", NULL };
    const char *const start[] = { "systemctl", "--user", "enable", "--now", QUEUE_UNIT ".timer", NULL };
    const char *const stop[] = { "systemctl", "--user", "disable", "--now", QUEUE_UNIT ".timer", NULL };
    g_autofree char *dir = g_build_filename (g_get_user_config_dir (), "systemd", "user", (char *) NULL);
    g_autofree char *service = g_build_filename (dir, QUEUE_UNIT ".service", (char *) NULL);
    g_autofree char *timer = g_build_filename (dir, QUEUE_UNIT ".timer", (char *) NULL);
    g_autofree char *systemctl = g_find_program_in_path ("systemctl");
    const scheduled_t *next = NULL;

    if (systemctl == NULL || program == NULL)
        return FALSE;
    for (guint i = 0; i < queue->len && next == NULL; i++)
    {
        const scheduled_t *s = g_ptr_array_index ((GPtrArray *) queue, i);

        if (s->error == NULL && *s->host != '\0')
            next = s;
    }
    if (next == NULL)
    {
        // None put on: nothing to take off
        if (!g_file_test (timer, G_FILE_TEST_EXISTS) && !g_file_test (service, G_FILE_TEST_EXISTS))
            return TRUE;
        (void) queue_run (stop, NULL, NULL);
        (void) g_unlink (timer);
        (void) g_unlink (service);
        (void) queue_run (reload, NULL, NULL);
        return TRUE;
    }
    {
        // One whose time went by is tried again in a minute, not at once over and over.
        const gint64 now = g_get_real_time () / 1000;
        g_autoptr (GDateTime) at =
            g_date_time_new_from_unix_utc (MAX (next->at_ms, now + 60 * 1000) / 1000);
        g_autofree char *when = g_date_time_format (at, "%Y-%m-%d %H:%M:%S UTC");
        g_autofree char *quoted = g_shell_quote (program);
        g_autofree char *service_text =
            g_strdup_printf ("[Unit]\nDescription=turbomost: send the scheduled messages\n\n"
                             "[Service]\nType=oneshot\nExecStart=%s --send-scheduled\n", quoted);
        g_autofree char *timer_text =
            g_strdup_printf ("[Unit]\nDescription=turbomost: the next scheduled message\n\n"
                             "[Timer]\nOnCalendar=%s\nPersistent=true\nAccuracySec=1s\n\n"
                             "[Install]\nWantedBy=timers.target\n", when);

        if (g_mkdir_with_parents (dir, 0700) != 0 || !g_file_set_contents (service, service_text, -1, NULL)
            || !g_file_set_contents (timer, timer_text, -1, NULL) || !queue_run (reload, NULL, NULL))
            return FALSE;
        // A timer that went off already is started again for the new time.
        (void) queue_run (stop, NULL, NULL);
        return queue_run (start, NULL, NULL);
    }
}

/* --------------------------------------------------------------------------------------------- */

/* A line once a minute while there is something to send; the other lines stay as they are */
static gboolean
queue_wake_cron (const GPtrArray *queue, const char *program)
{
    const char *const put[] = { "crontab", "-", NULL };
    g_autofree char *old = NULL;
    g_autoptr (GString) table = g_string_new (NULL);
    g_auto (GStrv) lines = NULL;
    gboolean waiting = FALSE;

    if (program == NULL)
        return FALSE;
    for (guint i = 0; i < queue->len; i++)
    {
        const scheduled_t *s = g_ptr_array_index ((GPtrArray *) queue, i);

        waiting |= s->error == NULL && *s->host != '\0';
    }
    if (!queue_read_crontab (&old))
        return FALSE;
    // With nothing to send, a table with no line of this program is not written at all.
    if (!waiting && strstr (old, QUEUE_CRON_MARK) == NULL)
        return TRUE;
    // The lines of the user as they are, empty ones too; only that of this program goes.
    lines = g_strsplit (old, "\n", -1);
    for (char **line = lines; *line != NULL; line++)
        if (strstr (*line, QUEUE_CRON_MARK) == NULL && (**line != '\0' || line[1] != NULL))
            g_string_append_printf (table, "%s\n", *line);
    if (waiting)
    {
        g_autofree char *quoted = g_shell_quote (program);

        g_string_append_printf (table, "* * * * * %s --send-scheduled >/dev/null 2>&1 %s\n", quoted,
                                QUEUE_CRON_MARK);
    }
    return queue_run (put, table->str, NULL);
}

/* --------------------------------------------------------------------------------------------- */

gboolean
scheduled_queue_wake (void)
{
    g_autofree char *scheduler =
        mc_config_get_string (mc_global.main_config, CONFIG_APP_SECTION, "scheduler", "systemd");
    g_autofree char *program = scheduled_queue_program ();
    g_autofree char *dir = queue_dir ();
    g_autofree char *lock_path = g_build_filename (dir, "scheduled.wake.lock", (char *) NULL);
    int lock;
    g_autoptr (GPtrArray) queue = NULL;

    // The queue read and the timer set as one: another one setting it after this one reads a newer
    // queue, and the timer of a message it has is not taken off for one this one read before.
    if (g_mkdir_with_parents (dir, 0700) != 0)
        return queue_woken = FALSE;
    lock = open (lock_path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    while (lock >= 0 && flock (lock, LOCK_EX) != 0)
        if (errno != EINTR)
        {
            close (lock);
            lock = -1;
        }
    if (lock < 0)
        return queue_woken = FALSE;
    queue = scheduled_queue_read ();
    if (queue == NULL)
    {
        queue_unlock (lock);
        return queue_woken = FALSE;
    }
    {
        // What another setting put on before goes: it would send them too.
        g_autoptr (GPtrArray) none = g_ptr_array_new ();
        const gboolean cron = strcmp (scheduler, "cron") == 0;
        const gboolean nothing = strcmp (scheduler, "none") == 0;

        queue_woken = cron ? queue_wake_cron (queue, program) : nothing ? FALSE : queue_wake_systemd (queue, program);
        if (!cron)
            (void) queue_wake_cron (none, program);
        if (cron || nothing)
            (void) queue_wake_systemd (none, program);
    }
    queue_unlock (lock);
    return queue_woken;
}

/* --------------------------------------------------------------------------------------------- */

void
scheduled_queue_unwake (void)
{
    g_autofree char *program = scheduled_queue_program ();
    g_autoptr (GPtrArray) none = g_ptr_array_new ();

    (void) queue_wake_systemd (none, program);
    (void) queue_wake_cron (none, program);
    queue_woken = FALSE;
}

/* --------------------------------------------------------------------------------------------- */

scheduled_waker_t
scheduled_queue_waker (gint64 *next_ms)
{
    g_autofree char *scheduler =
        mc_config_get_string (mc_global.main_config, CONFIG_APP_SECTION, "scheduler", "systemd");
    g_autofree char *timer =
        g_build_filename (g_get_user_config_dir (), "systemd", "user", QUEUE_UNIT ".timer", (char *) NULL);

    // Looked at, not set: the timer is as the last change of the queue left it.
    if (strcmp (scheduler, "cron") == 0)
    {
        g_autofree char *table = NULL;

        return queue_read_crontab (&table) && strstr (table, QUEUE_CRON_MARK) != NULL ? SCHEDULED_WAKER_CRON
                                                                                       : SCHEDULED_WAKER_NONE;
    }
    *next_ms = 0;
    // On only if systemd says it is, and when it is set for is what its file says.
    if (strcmp (scheduler, "none") != 0 && g_file_test (timer, G_FILE_TEST_EXISTS))
    {
        const char *const active[] = { "systemctl", "--user", "is-active", "--quiet", QUEUE_UNIT ".timer", NULL };
        g_autofree char *text = NULL;

        if (!queue_run (active, NULL, NULL))
            return SCHEDULED_WAKER_NONE;
        if (g_file_get_contents (timer, &text, NULL, NULL))
        {
            const char *line = strstr (text, "OnCalendar=");
            int year, month, day, hour, minute, second;

            if (line != NULL
                && sscanf (line, "OnCalendar=%d-%d-%d %d:%d:%d UTC", &year, &month, &day, &hour, &minute, &second) == 6)
            {
                g_autoptr (GDateTime) at = g_date_time_new_utc (year, month, day, hour, minute, second);

                if (at != NULL)
                    *next_ms = g_date_time_to_unix (at) * 1000;
            }
        }
        return SCHEDULED_WAKER_SYSTEMD;
    }
    return SCHEDULED_WAKER_NONE;
}

/* --------------------------------------------------------------------------------------------- */

char *
scheduled_queue_path (void)
{
    return queue_file ();
}

/* --------------------------------------------------------------------------------------------- */

gboolean
scheduled_queue_woken (void)
{
    return queue_woken;
}
