/* turbomost: replies prepared outside, as by turbomost ctl draft, for the composer. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_DRAFTS_H
#define TURBOMOST_DRAFTS_H

#include "lib/global.h"

#include "model.h"

/* The file of the text of the reply prepared for a channel of a server, or for a thread of it */
char *drafts_path (const char *host, const char *channel_id, const char *root_id);
/* Put one there with its files (post_file_t with their data, NULL for none), with @replace in place
   of one before and its files, else only where there is none (G_FILE_ERROR_EXIST); FALSE with
   @error if it could not be written, and the one before stays */
gboolean drafts_put (const char *host, const char *channel_id, const char *root_id, const char *text,
                     const GPtrArray *files, gboolean replace, GError **error);
/* The text of the one there, NULL for none */
char *drafts_peek (const char *host, const char *channel_id, const char *root_id);
/* Take it away, with its files */
void drafts_drop (const char *host, const char *channel_id, const char *root_id);
/* The one there, taken away at once: one written meanwhile is not lost; NULL for none. @files, if
   not NULL: the paths of its files in their order, NULL for none; drafts_files_done () takes them
   away once read. @kept, if not NULL: where files that could not be listed stay, NULL for none. */
char *drafts_take (const char *host, const char *channel_id, const char *root_id, GPtrArray **files,
                   char **kept);
void drafts_files_done (GPtrArray *files);

#endif
