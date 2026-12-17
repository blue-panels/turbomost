/* turbomost: replies prepared outside, as by turbomost ctl draft, for the composer. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_DRAFTS_H
#define TURBOMOST_DRAFTS_H

#include "lib/global.h"

/* The file of the reply prepared for a channel of a server, or for a thread of it */
char *drafts_path (const char *host, const char *channel_id, const char *root_id);
/* Put one there, in place of one before; FALSE if it could not be written */
gboolean drafts_put (const char *host, const char *channel_id, const char *root_id, const char *text);
/* The one there, NULL for none */
char *drafts_peek (const char *host, const char *channel_id, const char *root_id);
/* Take it away, once it is in the composer */
void drafts_drop (const char *host, const char *channel_id, const char *root_id);
/* The one there, taken away at once: one written meanwhile is not lost; NULL for none */
char *drafts_take (const char *host, const char *channel_id, const char *root_id);

#endif
