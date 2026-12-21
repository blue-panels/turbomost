/* turbomost: turbomost ctl, the conversations from the command line. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_CTL_H
#define TURBOMOST_CTL_H

#include "lib/global.h"

/* turbomost ctl COMMAND ...: @argv[0] is "ctl". The code of the end of the program: 0 done, 1 not
   done, 2 not understood. */
int ctl_main (int argc, char **argv);

/* The time of WHEN in ms, from @now: HH:MM (the next one), DD.MM HH:MM, DD.MM.YYYY HH:MM,
   YYYY-MM-DD HH:MM, +15m, +2h, +1d, tomorrow HH:MM; -1 for one not understood */
gint64 ctl_parse_when (const char *when, GDateTime *now);

/* The conversation a link of the web client opens, by its path after the address of the server:
   /TEAM/channels/NAME gives ~NAME, /TEAM/messages/@USER gives @USER, /TEAM/messages/NAME (of a
   group) ~NAME; with the name of the team. FALSE for another path. */
gboolean ctl_parse_conversation_link (const char *path, char **team, char **named);

/* The time of SINCE in ms, back from @now: 30m, 2h, 1d (that long ago), DD.MM, DD.MM.YYYY,
   YYYY-MM-DD (the start of that day); -1 for one not understood or to come */
gint64 ctl_parse_since (const char *since, GDateTime *now);

/* Whether @text mentions @word, as the server notifies: @name with no more letters of a name after
   it, a word of the settings as a whole word; the letters in any case, or with @exact as they are,
   as the first name is */
gboolean ctl_text_mentions (const char *text, const char *word, gboolean exact);

/* Whether @text is a link to a message: https://host/.../pl/ID, by its path, not its query */
gboolean ctl_is_message_link (const char *text);
/* Whether @text is one line that begins with a slash and a word: a command of the server */
gboolean ctl_is_command (const char *text);

/* The name Mattermost gives an emoji: ":eyes:" and "eyes" give "eyes", the character itself the
   first name it has in the table; NULL for a character not known or a name that cannot be one */
char *ctl_emoji_name (const char *given);

#endif
