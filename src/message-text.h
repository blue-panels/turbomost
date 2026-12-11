/* turbomost: what the text of a message shows of its emoji and its links. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_MESSAGE_TEXT_H
#define TURBOMOST_MESSAGE_TEXT_H

#include "lib/global.h"

/* @text with each :name: of an emoji Mattermost knows made the emoji; it takes @text */
char *message_emoji (char *text);
/* What a link shows of its address: the site alone under a label, else the address with no
   scheme and, when it is long, with no middle of the path */
char *message_short_url (const char *url, gboolean labelled);

#endif
