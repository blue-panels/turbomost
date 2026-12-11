/* turbomost: a message of Mattermost drawn by lua-markdown. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_MARKDOWN_MESSAGE_H
#define TURBOMOST_MARKDOWN_MESSAGE_H

#include "lib/global.h"

#include "src/markdown/terminal-text.h"

/* The lines of the text of a message drawn for @width columns, tt_line_t; NULL when messages are
   not drawn so: no engine to be found, an error of it, or TURBOMOST_MARKDOWN=c. @key names the
   message (its ID) for the cache, which keeps the lines: take a reference to keep them longer. */
GPtrArray *md_message_lines (const char *key, const char *text, int width);
/* The text the engine is given: bare links made short links, :name: made emoji, code as it is */
char *md_message_prepare (const char *text);
/* The glyphs of the skin; a change draws the messages again */
void md_message_set_glyphs (const char *bullet, const char *vert, const char *horiz, const char *cross);
void md_message_done (void);

#endif
