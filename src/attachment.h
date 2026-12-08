/* turbomost: files to be sent and files received. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_ATTACHMENT_H
#define TURBOMOST_ATTACHMENT_H

#include "model.h"

typedef enum
{
    CLIPBOARD_NOTHING,
    CLIPBOARD_TEXT,
    CLIPBOARD_FILES,
} clipboard_kind_t;

/* A file with its bytes; NULL with error */
post_file_t *attachment_read (const char *path, GError **error);
/* What the clipboard of the desktop holds: the text, or files added to the array (post_file_t).
   A picture is a file. Files that cannot be read set the error. */
clipboard_kind_t attachment_paste (char **text, GPtrArray *files, GError **error);

/* Whether a file of this name is safe to be opened with a click. A file that is here must also
   hold what its name says. */
gboolean attachment_viewable_name (const char *name);
gboolean attachment_viewable_file (const char *path);
gboolean attachment_is_picture (const char *path);
/* Where a file to be looked at is kept; NULL for a bad ID */
char *attachment_cache_path (const post_file_t *file);
/* A new name in the directory for downloads */
char *attachment_download_path (const post_file_t *file);
/* Remove the files looked at long ago. */
void attachment_clean_cache (void);

#endif
