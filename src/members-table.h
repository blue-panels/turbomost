/* turbomost: the members of a channel. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_MEMBERS_TABLE_H
#define TURBOMOST_MEMBERS_TABLE_H

#include "lib/global.h"
#include "lib/widget.h"

#include "model.h"

/* There is one such table in the program. */
WTable *members_table_new (void);
/* The members of the channel known; NULL for no channel */
void members_table_update (WTable *table, const channel_t *channel);
int members_table_count (void);
/* Those who are here first, as the status of each tells now; not while a search goes on */
void members_table_sort (WTable *table);
/* What shows a status, and its color */
void members_table_set_look (WTable *table, const char *(*glyph) (person_status_t status), const int *colors);
/* NULL if the table is empty */
const member_t *members_table_current (const WTable *table);
/* Once the table is destroyed */
void members_table_done (void);

#endif
