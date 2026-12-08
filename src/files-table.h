/* turbomost: the files of a channel. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_FILES_TABLE_H
#define TURBOMOST_FILES_TABLE_H

#include "lib/global.h"
#include "lib/widget.h"

#include "model.h"

typedef struct
{
    char *file_id;
    char *post_id;
    char *root_id;
    char *name;
    char *size;
    char *author;
    char *time;
} files_row_t;

/* There is one such table in the program. */
WTable *files_table_new (void);
/* The files of the posts that are loaded, the newest first; NULL for no channel */
void files_table_update (WTable *table, const channel_t *channel);
int files_table_count (void);
/* Go to the next row (1) or the previous one (-1) whose file the function takes, among the rows a
   filter leaves. NULL if there is none; the current row stays then. */
const files_row_t *files_table_step (WTable *table, int direction, gboolean (*takes) (const char *name));
/* NULL if the table is empty */
const files_row_t *files_table_current (const WTable *table);
/* Once the table is destroyed */
void files_table_done (void);

#endif
