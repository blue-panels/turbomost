/* turbomost: turbomost ctl draft, send, edit and react. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "private.h"

/* --------------------------------------------------------------------------------------------- */

/* The files to be sent, read once as turbomost takes them (post_file_t): what is sent or kept is
   what was looked at; NULL with the reason told */
GPtrArray *
ctl_read_files (char **paths)
{
    g_autoptr (GPtrArray) files = g_ptr_array_new_with_free_func (post_file_free);

    for (char **path = paths; path != NULL && *path != NULL; path++)
    {
        g_autoptr (GError) error = NULL;
        post_file_t *file = attachment_read (*path, &error);

        if (file == NULL)
        {
            (void) ctl_fail ("%s: %s", *path, error != NULL ? error->message : "not read");
            return NULL;
        }
        g_ptr_array_add (files, file);
    }
    return g_steal_pointer (&files);
}

/* --------------------------------------------------------------------------------------------- */

/* With @replace in place of one there, else only where there is none */
static gboolean
ctl_put_draft (const ctl_target_t *target, const char *text, const GPtrArray *files, gboolean replace)
{
    g_autoptr (GError) error = NULL;

    if (drafts_put (target->host, target->channel_id, target->root_id, text, files, replace, &error))
        return TRUE;
    if (!replace && g_error_matches (error, G_FILE_ERROR, G_FILE_ERROR_EXIST))
        return ctl_fail ("Not sent: no --yes; and not kept, a prepared reply is waiting there already") == 0;
    return ctl_fail ("the reply could not be written: %s", error != NULL ? error->message : "?") == 0;
}

/* --------------------------------------------------------------------------------------------- */

int
ctl_draft (const ctl_target_t *target, char **paths, const char *given)
{
    g_autoptr (GPtrArray) files = ctl_read_files (paths);
    g_autofree char *text = NULL;
    g_autofree char *path = NULL;

    if (files == NULL)
        return 1;
    text = ctl_text (given);
    if (text == NULL)
        return 1;
    if (*text == '\0' && files->len == 0)
        return ctl_fail ("there is no text: give --text or write it to stdin");
    if (!ctl_put_draft (target, text, files, TRUE))
        return 1;
    path = drafts_path (target->host, target->channel_id, target->root_id);
    printf ("Prepared: %s\nturbomost puts it in the composer when you open the %s.\n", path,
            target->root_id != NULL ? "thread" : "channel");
    return 0;
}

/* --------------------------------------------------------------------------------------------- */

/* The files of a message (post_file_t, read) uploaded to its channel: their IDs; NULL with the
   reason told */
GPtrArray *
ctl_upload (const ctl_target_t *target, const GPtrArray *files)
{
    g_autoptr (GPtrArray) ids = g_ptr_array_new_with_free_func (g_free);

    for (guint i = 0; files != NULL && i < files->len; i++)
    {
        const post_file_t *file = g_ptr_array_index ((GPtrArray *) files, i);
        g_autofree char *why = NULL;
        gboolean passing;
        char *id = headless_upload_data (ctl_headless, target->host, target->token, target->channel_id, file->name,
                                         file->data, &why, &passing);

        if (id == NULL)
        {
            (void) ctl_fail ("%s: %s", file->name, why != NULL ? why : "not sent");
            return NULL;
        }
        g_ptr_array_add (ids, id);
    }
    return g_steal_pointer (&ids);
}

/* --------------------------------------------------------------------------------------------- */

/* A reaction of the user on the message of a link, or with @remove that one taken away */
int
ctl_react (const ctl_target_t *target, const char *emoji, gboolean remove)
{
    g_autofree char *name = ctl_emoji_name (emoji);
    g_autofree char *me = NULL;
    g_autoptr (JsonParser) done = NULL;

    if (target->post_id == NULL)
        return ctl_fail ("react takes a link to a message: https://host/team/pl/ID, as read prints");
    if (name == NULL)
        return ctl_fail ("%s is not an emoji: give its name, as eyes or :white_check_mark:, or the emoji itself",
                         emoji);
    me = ctl_me (target);
    if (me == NULL)
        return 1;
    if (remove)
    {
        g_autofree char *user = g_uri_escape_string (me, NULL, FALSE);
        g_autofree char *post = g_uri_escape_string (target->post_id, NULL, FALSE);
        g_autofree char *part = g_uri_escape_string (name, NULL, FALSE);
        g_autofree char *path = g_strdup_printf ("/users/%s/posts/%s/reactions/%s", user, post, part);

        done = ctl_call (target, "DELETE", path, NULL);
    }
    else
    {
        g_autoptr (JsonBuilder) builder = json_builder_new ();
        g_autoptr (JsonGenerator) generator = json_generator_new ();
        g_autoptr (JsonNode) root = NULL;
        g_autofree char *body = NULL;

        json_builder_begin_object (builder);
        json_builder_set_member_name (builder, "user_id");
        json_builder_add_string_value (builder, me);
        json_builder_set_member_name (builder, "post_id");
        json_builder_add_string_value (builder, target->post_id);
        json_builder_set_member_name (builder, "emoji_name");
        json_builder_add_string_value (builder, name);
        json_builder_end_object (builder);
        root = json_builder_get_root (builder);
        json_generator_set_root (generator, root);
        body = json_generator_to_data (generator, NULL);
        done = ctl_call (target, "POST", "/reactions", body);
    }
    if (done == NULL)
        return 1;
    printf (remove ? "Took :%s: away.\n" : "Put :%s: on it.\n", name);
    return 0;
}

/* --------------------------------------------------------------------------------------------- */

/* The message of the link pinned to its channel, or unpinned */
int
ctl_pin (const ctl_target_t *target, gboolean remove)
{
    g_autofree char *post = NULL;
    g_autofree char *path = NULL;
    g_autoptr (JsonParser) done = NULL;

    if (target->post_id == NULL)
        return ctl_fail ("pin takes a link to a message: https://host/team/pl/ID, as read prints");
    post = g_uri_escape_string (target->post_id, NULL, FALSE);
    path = g_strdup_printf ("/posts/%s/%s", post, remove ? "unpin" : "pin");
    done = ctl_call (target, "POST", path, "{}");
    if (done == NULL)
        return 1;
    printf (remove ? "Unpinned it.\n" : "Pinned it to the channel.\n");
    return 0;
}

/* --------------------------------------------------------------------------------------------- */

/* The message of the link saved by the user, or not any more */
int
ctl_save (const ctl_target_t *target, gboolean remove)
{
    g_autofree char *me = NULL;
    g_autofree char *user = NULL;
    g_autofree char *path = NULL;
    g_autofree char *body = NULL;
    g_autoptr (JsonParser) done = NULL;

    if (target->post_id == NULL)
        return ctl_fail ("save takes a link to a message: https://host/team/pl/ID, as read prints");
    me = ctl_me (target);
    if (me == NULL)
        return 1;
    user = g_uri_escape_string (me, NULL, FALSE);
    path = g_strdup_printf ("/users/%s/preferences%s", user, remove ? "/delete" : "");
    body = mm_json_saved_body (me, target->post_id);
    done = ctl_call (target, remove ? "POST" : "PUT", path, body);
    if (done == NULL)
        return 1;
    printf (remove ? "Not saved any more.\n" : "Saved it.\n");
    return 0;
}

/* --------------------------------------------------------------------------------------------- */

/* Whether the user at the terminal says y to @question: where it goes and what. FALSE with no
   terminal, as for an agent, which is not asked. */
static gboolean
ctl_confirm (const ctl_target_t *target, const char *text, char **paths, const char *question)
{
    g_autofree char *path = g_strdup_printf ("/channels/%s", target->channel_id);
    g_autoptr (JsonParser) channel = NULL;
    g_autofree char *name = NULL;
    g_autofree char *base = ctl_link_base (target->host);
    g_autofree char *answer = NULL;
    size_t size = 0;
    FILE *tty;
    int fd;

    if (!isatty (STDERR_FILENO))
        return FALSE;
    fd = open ("/dev/tty", O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return FALSE;
    tty = fdopen (fd, "r+");
    if (tty == NULL)
    {
        close (fd);
        return FALSE;
    }
    channel = ctl_call (target, "GET", path, NULL);
    // What was given, ~channel or @user, first: the name of a person is not guessed from the channel.
    if (target->title != NULL)
    {
        const char *team = ctl_object (channel) != NULL ? mm_json_string (ctl_object (channel), "team_id") : NULL;
        g_autofree char *team_path = team != NULL && *team != '\0' ? g_strdup_printf ("/teams/%s", team) : NULL;
        g_autoptr (JsonParser) found = team_path != NULL ? ctl_call (target, "GET", team_path, NULL) : NULL;
        const char *team_name = ctl_object (found) != NULL ? mm_json_string (ctl_object (found), "name") : NULL;

        // One name may be in two teams: the team is told too.
        name = team_name != NULL ? g_strdup_printf ("%s in the team %s", target->title, team_name)
                                 : g_strdup (target->title);
    }
    else if (ctl_object (channel) != NULL && g_strcmp0 (mm_json_string (ctl_object (channel), "type"), "D") != 0)
        name = ctl_channel_title (target, ctl_object (channel));
    else
        name = g_strdup_printf ("the channel %s", target->channel_id);
    // What the server and the text say, with no control characters: they cannot change what is shown.
    if (target->root_id != NULL)
        ctl_print_to (tty, "To %s, in the thread %s/_redirect/pl/%s:\n%s\n", name, base, target->root_id, text);
    else
        ctl_print_to (tty, "To %s, %s:\n%s\n", name, base, text);
    for (char **each = paths; each != NULL && *each != NULL; each++)
        ctl_print_to (tty, "[file: %s]\n", *each);
    fprintf (tty, "%s [y/N] ", question);
    fflush (tty);
    // The whole line, however long: a part of it is not the answer
    if (getline (&answer, &size, tty) < 0)
        g_clear_pointer (&answer, free);
    fclose (tty);
    if (answer == NULL)
        return FALSE;
    g_strstrip (answer);
    // y or yes, and nothing else: "yesterday" is not one
    return g_ascii_strcasecmp (answer, "y") == 0 || g_ascii_strcasecmp (answer, "yes") == 0;
}

/* --------------------------------------------------------------------------------------------- */

/* A message sent at once: with --yes, or when the user at the terminal says y; else it is kept as
   a draft, and is not lost */
int
ctl_send (const ctl_target_t *target, char **paths, const char *given, gboolean yes)
{
    g_autoptr (GPtrArray) files = ctl_read_files (paths);
    g_autofree char *text = NULL;
    g_autoptr (GPtrArray) ids = NULL;
    g_autoptr (JsonBuilder) builder = json_builder_new ();
    g_autoptr (JsonGenerator) generator = json_generator_new ();
    g_autoptr (JsonNode) root = NULL;
    g_autofree char *body = NULL;
    g_autoptr (JsonParser) sent = NULL;
    const char *id;

    if (files == NULL)
        return 1;
    text = ctl_text (given);
    if (text == NULL)
        return 1;
    if (*text == '\0' && files->len == 0)
        return ctl_fail ("there is nothing to send: give --text, --file or write the text to stdin");
    // A command of the server is not a message: it would be posted as text.
    if (*text == '/')
        return ctl_fail ("a command is not sent as a message: see turbomost ctl command; put a space before a "
                         "text that begins with /");
    if (!yes && !ctl_confirm (target, text, paths, "Send it?"))
    {
        // A reply prepared before is not put out of its place by one not sent.
        if (!ctl_put_draft (target, text, files, FALSE))
            return 1;
        return ctl_fail ("Not sent: no --yes; kept as a draft for the %s, in the composer of turbomost",
                         target->root_id != NULL ? "thread" : "channel");
    }
    ids = ctl_upload (target, files);
    if (ids == NULL)
        return 1;
    json_builder_begin_object (builder);
    json_builder_set_member_name (builder, "channel_id");
    json_builder_add_string_value (builder, target->channel_id);
    json_builder_set_member_name (builder, "root_id");
    json_builder_add_string_value (builder, target->root_id != NULL ? target->root_id : "");
    json_builder_set_member_name (builder, "message");
    json_builder_add_string_value (builder, text);
    if (ids->len != 0)
    {
        json_builder_set_member_name (builder, "file_ids");
        json_builder_begin_array (builder);
        for (guint i = 0; i < ids->len; i++)
            json_builder_add_string_value (builder, g_ptr_array_index (ids, i));
        json_builder_end_array (builder);
    }
    json_builder_end_object (builder);
    root = json_builder_get_root (builder);
    json_generator_set_root (generator, root);
    body = json_generator_to_data (generator, NULL);
    sent = ctl_call (target, "POST", "/posts", body);
    id = ctl_object (sent) != NULL ? mm_json_string (ctl_object (sent), "id") : NULL;
    if (id == NULL)
        return 1;
    {
        g_autofree char *base = ctl_link_base (target->host);

        printf ("Sent: %s/_redirect/pl/%s\n", base, id);
    }
    return 0;
}

/* --------------------------------------------------------------------------------------------- */

/* Another text of a message of the user's own, by its link; its files stay */
int
ctl_edit (const ctl_target_t *target, const char *given)
{
    g_autofree char *text = NULL;
    g_autofree char *me = NULL;
    g_autofree char *part = NULL;
    g_autofree char *path = NULL;
    g_autofree char *body = NULL;
    g_autoptr (JsonParser) post = NULL;
    g_autoptr (JsonParser) done = NULL;

    if (target->post_id == NULL)
        return ctl_fail ("edit takes a link to a message: https://host/team/pl/ID, as read prints");
    part = g_uri_escape_string (target->post_id, NULL, FALSE);
    path = g_strdup_printf ("/posts/%s", part);
    post = ctl_call (target, "GET", path, NULL);
    me = ctl_object (post) != NULL ? ctl_me (target) : NULL;
    if (me == NULL)
        return 1;
    if (g_strcmp0 (mm_json_string (ctl_object (post), "user_id"), me) != 0)
        return ctl_fail ("the message is not yours: only your own can be edited");
    text = ctl_text (given);
    if (text == NULL)
        return 1;
    if (*text == '\0')
        return ctl_fail ("there is no text: give --text or write it to stdin");
    body = mm_json_edit_body (text);
    g_free (path);
    path = g_strdup_printf ("/posts/%s/patch", part);
    done = ctl_call (target, "PUT", path, body);
    if (ctl_object (done) == NULL)
        return 1;
    {
        g_autofree char *base = ctl_link_base (target->host);

        printf ("Changed: %s/_redirect/pl/%s\n", base, target->post_id);
    }
    return 0;
}

/* --------------------------------------------------------------------------------------------- */

/* A slash command of the server run in the conversation: with --yes, or when the user at the
   terminal says y */
int
ctl_command (const ctl_target_t *target, const char *text, gboolean yes)
{
    // These are done by the client of Mattermost and mean nothing here.
    static const char *const other[] = { "collapse", "expand", "logout", "marketplace", "search",
                                         "settings", "shortcuts", NULL };
    g_auto (GStrv) words = NULL;
    g_autofree char *path = NULL;
    g_autofree char *team = NULL;
    g_autofree char *body = NULL;
    g_autoptr (JsonParser) channel = NULL;
    g_autoptr (JsonParser) done = NULL;
    const char *answer, *leads;

    words = g_strsplit (text + 1, " ", 2);
    if (g_strv_contains (other, words[0]))
        return ctl_fail ("/%s is of the web client, the server does not run it", words[0]);
    if (!yes && !ctl_confirm (target, text, NULL, "Run it?"))
        return ctl_fail ("Not run: no --yes");
    path = g_strdup_printf ("/channels/%s", target->channel_id);
    channel = ctl_call (target, "GET", path, NULL);
    if (ctl_object (channel) == NULL)
        return 1;
    team = g_strdup (mm_json_string (ctl_object (channel), "team_id"));
    // A direct conversation is of no team, and a command is of one: it is not guessed which, as the
    // same command may be of another bot there.
    if (team == NULL || *team == '\0')
    {
        g_autoptr (JsonParser) teams = ctl_call (target, "GET", "/users/me/teams", NULL);
        JsonArray *array = ctl_array (teams);
        const guint count = array != NULL ? json_array_get_length (array) : 0;
        JsonNode *first = count == 1 ? json_array_get_element (array, 0) : NULL;

        if (count > 1)
            return ctl_fail ("Not run: a direct conversation is of no team, and you are in several; run it in a "
                             "channel of the team");
        g_free (team);
        team = first != NULL && JSON_NODE_HOLDS_OBJECT (first)
            ? g_strdup (mm_json_string (json_node_get_object (first), "id")) : NULL;
        if (team == NULL)
            return ctl_fail ("Not run: there is no team to run it in");
    }
    body = mm_json_command_body (target->channel_id, team, target->root_id, text);
    done = ctl_call (target, "POST", "/commands/execute", body);
    // It is not asked for again: a command may have been done with its answer lost.
    if (ctl_object (done) == NULL)
        return ctl_fail ("It may have been run all the same: read the conversation before running it again");
    answer = mm_json_string (ctl_object (done), "text");
    leads = mm_json_string (ctl_object (done), "goto_location");
    if (answer != NULL && *answer != '\0')
        ctl_print ("%s\n", answer);
    // Where the web client would go, as after /join
    if (leads != NULL && *leads != '\0')
        ctl_print ("It leads to: %s\n", leads);
    if ((answer == NULL || *answer == '\0') && (leads == NULL || *leads == '\0'))
        printf ("The server took it and gave no answer. Look for one in the conversation; one shown to you alone is "
                "seen only in a client that is open.\n");
    return 0;
}
