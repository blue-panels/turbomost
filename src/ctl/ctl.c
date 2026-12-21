/* turbomost: turbomost ctl, the conversations from the command line: the commands and their options. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "private.h"

#define CTL_LIMIT 30  // the messages of a channel read at once
#define CTL_USAGE                                                                                  \
    "Usage: turbomost ctl COMMAND ...\n"                                                           \
    "  read TARGET [--limit N] [--files] [--json]\n"                                               \
    "  draft TARGET [--file PATH]... [--text TEXT]   (the text, else from stdin)\n"                \
    "  schedule TARGET --at WHEN [--file PATH]... [--text TEXT]\n"                                 \
    "  scheduled [--server HOST] [--json]       (with their IDs; JSON with the whole text)\n"      \
    "  reschedule ID [--at WHEN] [--text TEXT] [--server HOST]\n"                                \
    "  unschedule ID [--server HOST]\n"                                                          \
    "  react LINK EMOJI [--remove]              (EMOJI: eyes, :white_check_mark: or the emoji)\n"  \
    "  send TARGET [--file PATH]... [--text TEXT] [--yes]   (no --yes, no terminal: kept as a draft)\n" \
    "  edit LINK [--text TEXT]                  (your own message)\n"                             \
    "  command TARGET \"/COMMAND ...\" [--yes]    (a slash command; no --yes, no terminal: not run)\n"  \
    "  mentions [--since SINCE] [--limit N] [--server HOST] [--json]   (1d by default)\n"            \
    "  search \"TERMS\" [--since SINCE] [--limit N] [--server HOST] [--json]   (as in Mattermost)\n"  \
    "  unread [--server HOST] [--json]          (channels and threads; nothing is marked read)\n"   \
    "  threads [--unread] [--limit N] [--server HOST] [--json]   (the threads you follow)\n"          \
    "  who @USER [--server HOST] [--json]       (name, position, status, time zone)\n"             \
    "  status [online|away|dnd|offline] [--custom TEXT [--emoji EMOJI]] [--until WHEN] [--clear]\n"  \
    "  watch [--mentions] [--until WHEN] [--server HOST] [--json]   (as they come; a line each)\n"   \
    "  mark-read TARGET                         (a link to a message: its thread if replies are\n"  \
    "                                           collapsed, else its whole channel)\n"               \
    "  pinned TARGET [--limit N] [--json]       (the messages pinned to the channel)\n"           \
    "  saved [--limit N] [--server HOST] [--json]   (the messages you saved)\n"                    \
    "  pin LINK [--remove]                      (pin the message to its channel, or unpin it)\n"   \
    "  save LINK [--remove]                     (save the message for yourself, or not any more)\n" \
    "TARGET: https://host/team/pl/POST_ID (its thread), https://host/team/channels/NAME,\n"            \
    "        https://host/team/messages/@USER, ~channel or @user [--server HOST] [--team NAME]\n"    \
    "SINCE: 30m, 2h, 1d, DD.MM, DD.MM.YYYY, YYYY-MM-DD\n"                                         \
    "WHEN: HH:MM, DD.MM HH:MM, DD.MM.YYYY HH:MM, YYYY-MM-DD HH:MM, tomorrow HH:MM, +15m, +2h, +1d\n"

/* --------------------------------------------------------------------------------------------- */

/* What each command takes: its options, and the words after it; a conversation first for @target */
typedef struct
{
    const char *name;
    const char *options;  // " limit files " and so on, with a space around each
    int least, most;      // the words after the command
    gboolean target;
    const char *words;    // told when they are not there
} ctl_command_t;

/* --------------------------------------------------------------------------------------------- */

static const ctl_command_t ctl_commands[] = {
    { "read", " limit files json server team ", 1, 1, TRUE, "which conversation?" },
    { "draft", " file text server team ", 1, 1, TRUE, "which conversation?" },
    { "schedule", " at file text server team ", 1, 1, TRUE, "which conversation?" },
    { "scheduled", " server json ", 0, 0, FALSE, NULL },
    { "reschedule", " at text server ", 1, 1, FALSE, "which one? Its ID is in turbomost ctl scheduled." },
    { "unschedule", " server ", 1, 1, FALSE, "which one? Its ID is in turbomost ctl scheduled." },
    { "react", " remove ", 2, 2, TRUE, "give the link to the message and the emoji" },
    { "send", " file text yes server team ", 1, 1, TRUE, "which conversation?" },
    { "edit", " text ", 1, 1, TRUE, "give the link to your message" },
    { "command", " yes server team ", 2, 2, TRUE, "give the conversation and the command in one argument" },
    { "mentions", " server since limit json ", 0, 0, FALSE, NULL },
    { "search", " server since limit json ", 1, 1, FALSE, "what to look for? Give the words in one argument." },
    { "unread", " server json ", 0, 0, FALSE, NULL },
    { "threads", " unread server limit json ", 0, 0, FALSE, NULL },
    { "mark-read", " server team ", 1, 1, TRUE, "which conversation?" },
    { "who", " server json ", 1, 1, FALSE, "whom? Give @name" },
    { "status", " custom emoji until clear server ", 0, 1, FALSE, NULL },
    { "watch", " mentions until server json ", 0, 0, FALSE, NULL },
    { "pinned", " limit json server team ", 1, 1, TRUE, "which conversation?" },
    { "saved", " limit server json ", 0, 0, FALSE, NULL },
    { "pin", " remove ", 1, 1, TRUE, "give the link to the message" },
    { "save", " remove ", 1, 1, TRUE, "give the link to the message" },
};

/* --------------------------------------------------------------------------------------------- */
/*** public functions ****************************************************************************/
/* --------------------------------------------------------------------------------------------- */

int
ctl_main (int argc, char **argv)
{
    int limit = G_MININT;  // not given
    gboolean files = FALSE, json = FALSE, remove = FALSE, yes = FALSE, unread_only = FALSE;
    g_autofree char *text = NULL;
    g_autofree char *at = NULL;
    g_autofree char *server = NULL;
    g_autofree char *team = NULL;
    g_autofree char *since = NULL;
    g_autofree char *custom = NULL;
    g_autofree char *emoji = NULL;
    g_autofree char *until = NULL;
    gboolean clear = FALSE;
    gboolean mentions_only = FALSE;
    g_auto (GStrv) paths = NULL;
    const GOptionEntry entries[] = {
        { "limit", 0, 0, G_OPTION_ARG_INT, &limit, "Messages of a channel to read", "N" },
        { "files", 0, 0, G_OPTION_ARG_NONE, &files, "Download the files, and tell where they are", NULL },
        { "json", 0, 0, G_OPTION_ARG_NONE, &json, "Answer in JSON", NULL },
        { "text", 0, 0, G_OPTION_ARG_STRING, &text, "The text, in place of stdin", "TEXT" },
        { "at", 0, 0, G_OPTION_ARG_STRING, &at, "When to send", "WHEN" },
        { "file", 0, 0, G_OPTION_ARG_FILENAME_ARRAY, &paths, "A file to send with it", "PATH" },
        { "server", 0, 0, G_OPTION_ARG_STRING, &server, "The server, for ~channel and @user", "HOST" },
        { "team", 0, 0, G_OPTION_ARG_STRING, &team, "The team of ~channel", "NAME" },
        { "remove", 0, 0, G_OPTION_ARG_NONE, &remove, "Take the reaction away", NULL },
        { "yes", 0, 0, G_OPTION_ARG_NONE, &yes, "Send with no question", NULL },
        { "since", 0, 0, G_OPTION_ARG_STRING, &since, "From when", "SINCE" },
        { "unread", 0, 0, G_OPTION_ARG_NONE, &unread_only, "Only those with something not read", NULL },
        { "custom", 0, 0, G_OPTION_ARG_STRING, &custom, "The custom status", "TEXT" },
        { "emoji", 0, 0, G_OPTION_ARG_STRING, &emoji, "The emoji of the custom status", "EMOJI" },
        { "until", 0, 0, G_OPTION_ARG_STRING, &until, "Until when", "WHEN" },
        { "clear", 0, 0, G_OPTION_ARG_NONE, &clear, "Take the custom status away", NULL },
        { "mentions", 0, 0, G_OPTION_ARG_NONE, &mentions_only, "Only the mentions and direct messages", NULL },
        { NULL, 0, 0, G_OPTION_ARG_NONE, NULL, NULL, NULL },
    };
    g_autoptr (GOptionContext) context = g_option_context_new ("COMMAND [TARGET]");
    g_autoptr (GError) error = NULL;
    ctl_target_t target = { 0 };
    const ctl_command_t *command = NULL;
    gint64 from;  // of --since, a day ago by default
    gint64 until_ms = 0;  // of --until, 0 for none
    int code;

    g_option_context_add_main_entries (context, entries, NULL);
    g_option_context_set_help_enabled (context, FALSE);
    // GLib takes --yes=false for --yes: what sends at once is the word alone. The value of an option
    // is not one, as the text of --text.
    for (int i = 1; i < argc && strcmp (argv[i], "--") != 0; i++)
    {
        static const char *const valued[] = { "--text", "--at", "--file", "--server", "--team", "--limit", "--since",
                                              "--custom", "--emoji", "--until" };
        static const char *const flags[] = { "--yes=", "--remove=", "--json=", "--files=", "--unread=", "--clear=",
                                             "--mentions=" };
        gboolean value_next = FALSE;

        for (guint k = 0; k < G_N_ELEMENTS (valued); k++)
            value_next |= strcmp (argv[i], valued[k]) == 0;
        if (value_next)
        {
            i++;
            continue;
        }
        for (guint k = 0; k < G_N_ELEMENTS (flags); k++)
            if (g_str_has_prefix (argv[i], flags[k]))
            {
                fprintf (stderr, "turbomost ctl: %s: give the option alone, with no value\n%s", argv[i], CTL_USAGE);
                return 2;
            }
    }
    // The emoji -1 is not an option: as :-1: it is not taken for one.
    if (argc > 1 && strcmp (argv[1], "react") == 0)
        for (int i = 2; i < argc; i++)
            if (strcmp (argv[i], "-1") == 0)
                argv[i] = (char *) ":-1:";
    if (!g_option_context_parse (context, &argc, &argv, &error) || argc < 2)
    {
        if (error != NULL)
            fprintf (stderr, "turbomost ctl: %s\n", error->message);
        fputs (CTL_USAGE, stderr);
        return 2;
    }
    if (strcmp (argv[1], "help") == 0)
    {
        fputs (CTL_USAGE, stdout);
        return 0;
    }
    for (guint i = 0; i < G_N_ELEMENTS (ctl_commands) && command == NULL; i++)
        if (strcmp (argv[1], ctl_commands[i].name) == 0)
            command = &ctl_commands[i];
    if (command == NULL)
    {
        fprintf (stderr, "turbomost ctl: there is no command %s\n%s", argv[1], CTL_USAGE);
        return 2;
    }
    // Each command takes its own: one of another, as --files for --file, is a mistake, not ignored.
    {
        const char *given[] = { limit != G_MININT ? " limit " : NULL, files ? " files " : NULL, json ? " json " : NULL,
                                text != NULL ? " text " : NULL, at != NULL ? " at " : NULL,
                                paths != NULL ? " file " : NULL, server != NULL ? " server " : NULL,
                                team != NULL ? " team " : NULL, remove ? " remove " : NULL, yes ? " yes " : NULL,
                                since != NULL ? " since " : NULL, unread_only ? " unread " : NULL,
                                custom != NULL ? " custom " : NULL, emoji != NULL ? " emoji " : NULL,
                                until != NULL ? " until " : NULL, clear ? " clear " : NULL,
                                mentions_only ? " mentions " : NULL };

        for (guint i = 0; i < G_N_ELEMENTS (given); i++)
            if (given[i] != NULL && strstr (command->options, given[i]) == NULL)
            {
                g_autofree char *option = g_strstrip (g_strdup (given[i]));

                fprintf (stderr, "turbomost ctl %s: --%s is not for this command\n%s", command->name, option,
                         CTL_USAGE);
                return 2;
            }
    }
    if (argc - 2 < command->least)
    {
        fprintf (stderr, "turbomost ctl %s: %s\n%s", command->name, command->words, CTL_USAGE);
        return 2;
    }
    if (argc - 2 > command->most)
    {
        fprintf (stderr, "turbomost ctl %s: %s is too much\n%s", command->name, argv[2 + command->most], CTL_USAGE);
        return 2;
    }
    if (strcmp (command->name, "reschedule") == 0 && at == NULL && text == NULL)
    {
        fprintf (stderr, "turbomost ctl reschedule: give --at, --text or both\n%s", CTL_USAGE);
        return 2;
    }
    // A reaction is on a message: nothing else is looked for, as a conversation with a person that
    // would be begun for it.
    if ((strcmp (command->name, "react") == 0 || strcmp (command->name, "edit") == 0
         || strcmp (command->name, "pin") == 0 || strcmp (command->name, "save") == 0)
        && !ctl_is_message_link (argv[2]))
    {
        fprintf (stderr, "turbomost ctl %s: %s is not a link to a message (https://host/team/pl/ID, as read "
                 "prints)\n", command->name, argv[2]);
        return 2;
    }
    if (strcmp (command->name, "command") == 0 && !ctl_is_command (argv[3]))
    {
        fprintf (stderr, "turbomost ctl command: give one line that begins with /, as \"/away\", with no "
                 "invisible characters\n");
        return 2;
    }
    // --since not understood is a word not understood: 2, before any server is asked
    if (since != NULL)
    {
        g_autoptr (GDateTime) now = g_date_time_new_now_local ();

        from = ctl_parse_since (since, now);
        if (from < 0)
        {
            fprintf (stderr, "turbomost ctl: --since %s is not a time: 30m, 2h, 1d, DD.MM, DD.MM.YYYY, "
                     "YYYY-MM-DD\n", since);
            return 2;
        }
    }
    else
        from = g_get_real_time () / 1000 - 86400000;
    // The status and its options, understood before any server is asked
    if (strcmp (command->name, "status") == 0)
    {
        static const char *const states[] = { "online", "away", "dnd", "offline" };
        gboolean known = argc < 3;

        for (guint i = 0; !known && i < G_N_ELEMENTS (states); i++)
            known = strcmp (argv[2], states[i]) == 0;
        if (!known)
        {
            fprintf (stderr, "turbomost ctl status: %s is none of online, away, dnd, offline\n%s", argv[2], CTL_USAGE);
            return 2;
        }
        if (clear && custom != NULL)
        {
            fprintf (stderr, "turbomost ctl status: --clear or --custom, not both\n%s", CTL_USAGE);
            return 2;
        }
        if ((emoji != NULL && custom == NULL) || (until != NULL && custom == NULL && (argc < 3 || strcmp (argv[2], "dnd") != 0)))
        {
            fprintf (stderr, "turbomost ctl status: --emoji goes with --custom, --until with --custom or dnd\n%s",
                     CTL_USAGE);
            return 2;
        }
        if (emoji != NULL)
        {
            g_autofree char *name = ctl_emoji_name (emoji);

            if (name == NULL)
            {
                fprintf (stderr, "turbomost ctl status: %s is not an emoji\n%s", emoji, CTL_USAGE);
                return 2;
            }
            g_free (emoji);
            emoji = g_steal_pointer (&name);
        }
        if (until != NULL)
        {
            g_autoptr (GDateTime) now = g_date_time_new_now_local ();

            until_ms = ctl_parse_when (until, now);
            if (until_ms <= g_date_time_to_unix (now) * 1000)
            {
                fprintf (stderr, "turbomost ctl status: --until %s is not a time to come\n%s", until, CTL_USAGE);
                return 2;
            }
        }
    }
    // The end of watch, a time to come
    if (strcmp (command->name, "watch") == 0 && until != NULL)
    {
        g_autoptr (GDateTime) now = g_date_time_new_now_local ();

        until_ms = ctl_parse_when (until, now);
        if (until_ms <= g_date_time_to_unix (now) * 1000)
        {
            fprintf (stderr, "turbomost ctl watch: --until %s is not a time to come\n%s", until, CTL_USAGE);
            return 2;
        }
    }
    // A name not given is a word not understood: 2
    if (strcmp (command->name, "who") == 0 && (strcmp (argv[2], "@") == 0 || *argv[2] == '\0'))
    {
        fprintf (stderr, "turbomost ctl who: whom? Give @name\n%s", CTL_USAGE);
        return 2;
    }
    ctl_headless = headless_new ();
    if (ctl_headless == NULL)
        return ctl_fail ("turbomost needs a supported libcurl");
    if (strcmp (command->name, "scheduled") == 0)
        code = ctl_scheduled (server, json);
    else if (strcmp (command->name, "mentions") == 0)
        code = ctl_mentions (server, from, limit == G_MININT ? CTL_LIMIT : MAX (1, MIN (limit, 200)), json);
    else if (strcmp (command->name, "unread") == 0)
        code = ctl_unread (server, json);
    else if (strcmp (command->name, "who") == 0)
        code = ctl_who (argv[2], server, json);
    else if (strcmp (command->name, "watch") == 0)
        code = ctl_watch (server, mentions_only, until_ms, json);
    else if (strcmp (command->name, "status") == 0)
        code = ctl_status (argc > 2 ? argv[2] : NULL, custom, emoji, until_ms, clear, server);
    else if (strcmp (command->name, "threads") == 0)
        code = ctl_threads (server, unread_only, limit == G_MININT ? CTL_LIMIT : MAX (1, MIN (limit, 200)), json);
    else if (strcmp (command->name, "search") == 0)
        code = ctl_search (argv[2], server, since != NULL ? from : -1,
                           limit == G_MININT ? CTL_LIMIT : MAX (1, MIN (limit, 200)), json);
    else if (strcmp (command->name, "saved") == 0)
        code = ctl_saved (server, limit == G_MININT ? CTL_LIMIT : MAX (1, MIN (limit, 200)), json);
    else if (strcmp (command->name, "reschedule") == 0 || strcmp (command->name, "unschedule") == 0)
        code = ctl_change_scheduled (argv[2], server, at, text, strcmp (command->name, "unschedule") == 0);
    else if (!ctl_resolve (argv[2], server, team, &target))
        code = 1;
    else if (strcmp (command->name, "read") == 0)
        code = ctl_read (&target, argv[2], server, team, limit == G_MININT ? CTL_LIMIT : MAX (1, MIN (limit, 200)), files, json);
    else if (strcmp (command->name, "draft") == 0)
        code = ctl_draft (&target, paths, text);
    else if (strcmp (command->name, "react") == 0)
        code = ctl_react (&target, argv[3], remove);
    else if (strcmp (command->name, "send") == 0)
        code = ctl_send (&target, paths, text, yes);
    else if (strcmp (command->name, "edit") == 0)
        code = ctl_edit (&target, text);
    else if (strcmp (command->name, "command") == 0)
        code = ctl_command (&target, argv[3], yes);
    else if (strcmp (command->name, "mark-read") == 0)
        code = ctl_mark_read (&target);
    else if (strcmp (command->name, "pinned") == 0)
        code = ctl_pinned (&target, limit == G_MININT ? CTL_LIMIT : MAX (1, MIN (limit, 200)), json);
    else if (strcmp (command->name, "pin") == 0)
        code = ctl_pin (&target, remove);
    else if (strcmp (command->name, "save") == 0)
        code = ctl_save (&target, remove);
    else
        code = ctl_schedule (&target, at, paths, text);
    ctl_target_free (&target);
    g_clear_pointer (&ctl_headless, headless_free);
    return code;
}
