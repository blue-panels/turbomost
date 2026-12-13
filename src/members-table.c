/* turbomost: the members of a channel. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "lib/global.h"
#include "lib/strutil.h"
#include "lib/widget.h"

#include "members-table.h"

enum
{
    MEMBERS_STATUS,
    MEMBERS_NAME,
    MEMBERS_FULL_NAME,
    MEMBERS_COLUMNS,
};

static GPtrArray *members_rows = NULL;  // member_t: those of the channel, which never change
static const char *(*members_glyph) (person_status_t status) = NULL;
static const int *members_colors = NULL;

/* --------------------------------------------------------------------------------------------- */

static int
members_get_nrows (const void *data)
{
    (void) data;
    return (int) members_rows->len;
}

/* --------------------------------------------------------------------------------------------- */

static const char *
members_get_text (const void *data, int row, int col)
{
    const member_t *member = g_ptr_array_index (members_rows, row);

    (void) data;
    if (col == MEMBERS_STATUS)
    {
        const char *glyph = members_glyph != NULL ? members_glyph (member->status) : NULL;

        return glyph != NULL ? glyph : " ";
    }
    return col == MEMBERS_NAME ? member->name : member->full_name;
}

/* --------------------------------------------------------------------------------------------- */

static int
members_cell_color (void *data, int row, int col)
{
    (void) data;
    // The table asks for the empty rows too.
    return col == MEMBERS_STATUS && members_colors != NULL && row >= 0 && row < (int) members_rows->len
        ? members_colors[((const member_t *) g_ptr_array_index (members_rows, row))->status] : -1;
}

/* --------------------------------------------------------------------------------------------- */

static gint
members_order (gconstpointer a, gconstpointer b)
{
    const member_t *one = *(const member_t *const *) a;
    const member_t *other = *(const member_t *const *) b;
    // One not known of is after the others.
    const int x = one->status == PERSON_UNKNOWN ? PERSON_STATUSES : (int) one->status;
    const int y = other->status == PERSON_UNKNOWN ? PERSON_STATUSES : (int) other->status;
    g_autofree char *first = NULL;
    g_autofree char *second = NULL;

    if (x != y)
        return x - y;
    first = g_utf8_casefold (one->name, -1);
    second = g_utf8_casefold (other->name, -1);
    return g_utf8_collate (first, second);
}

/* --------------------------------------------------------------------------------------------- */

void
members_table_set_look (WTable *table, const char *(*glyph) (person_status_t status), const int *colors)
{
    members_glyph = glyph;
    members_colors = colors;
    table_set_cell_color (table, members_cell_color);
}

/* --------------------------------------------------------------------------------------------- */

void
members_table_sort (WTable *table)
{
    const member_t *member = members_table_current (table);
    const int top = table->top;

    // A search has the numbers of the rows.
    if (!table->qs_active)
    {
        g_ptr_array_sort (members_rows, members_order);
        for (guint i = 0; member != NULL && i < members_rows->len; i++)
            if (g_ptr_array_index (members_rows, i) == member)
            {
                // At the beginning it stays there: those who came are seen.
                if (table->current == 0 && top == 0)
                    break;
                table_set_current (table, (int) i);
                break;
            }
    }
    widget_draw (WIDGET (table));
}

/* --------------------------------------------------------------------------------------------- */

WTable *
members_table_new (void)
{
    static const table_column_def_t columns[MEMBERS_COLUMNS] = {
        [MEMBERS_STATUS] = { 1, J_LEFT, TABLE_COL_TEXT },
        [MEMBERS_NAME] = { 20, J_LEFT_FIT, TABLE_COL_TEXT },
        [MEMBERS_FULL_NAME] = { 0, J_LEFT_FIT, TABLE_COL_TEXT },
    };
    const char *titles[MEMBERS_COLUMNS] = { "", _ ("Name"), _ ("Full name") };
    const table_datasource_t source = { .get_nrows = members_get_nrows,
                                        .get_text = members_get_text };
    WTable *table;

    members_rows = g_ptr_array_new ();
    table = table_new (1, 1, 2, 10, MEMBERS_COLUMNS, columns);
    table_set_datasource (table, source);
    table_set_header (table, titles);
    table_set_column_sizing (table, MEMBERS_FULL_NAME, 12, TRUE);
    table_set_scroll_columns (table, TRUE);
    table_set_quick_search (table, MEMBERS_NAME, TRUE, FALSE);
    table_set_quick_filter_fuzzy (table, TRUE, NULL);
    return table;
}

/* --------------------------------------------------------------------------------------------- */

void
members_table_update (WTable *table, const channel_t *channel)
{
    GPtrArray *rows = channel != NULL ? channel->members : NULL;
    const member_t *row = members_table_current (table);
    g_autofree char *id = row != NULL ? g_strdup (row->id) : NULL;
    int current = 0;

    // The channel gives a new list for each change: a filter being typed must not end before.
    if (rows == members_rows || (rows == NULL && members_rows->len == 0))
        return;

    table_quick_search_stop (table);
    g_ptr_array_unref (members_rows);
    members_rows = rows != NULL ? g_ptr_array_ref (rows) : g_ptr_array_new ();
    for (guint i = 0; i < members_rows->len; i++)
        if (g_strcmp0 (((const member_t *) g_ptr_array_index (members_rows, i))->id, id) == 0)
            current = (int) i;
    if (current == 0)
        table->top = 0;
    table_set_current (table, current);
    widget_draw (WIDGET (table));
}

/* --------------------------------------------------------------------------------------------- */

int
members_table_count (void)
{
    return (int) members_rows->len;
}

/* --------------------------------------------------------------------------------------------- */

const member_t *
members_table_current (const WTable *table)
{
    const int row = table_get_current (table);

    return row >= 0 && row < (int) members_rows->len ? g_ptr_array_index (members_rows, row) : NULL;
}

/* --------------------------------------------------------------------------------------------- */

void
members_table_done (void)
{
    g_clear_pointer (&members_rows, g_ptr_array_unref);
}
