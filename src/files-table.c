/* turbomost: the files of a channel. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "lib/global.h"
#include "lib/strutil.h"
#include "lib/widget.h"

#include "files-table.h"

enum
{
    FILES_NAME,
    FILES_SIZE,
    FILES_AUTHOR,
    FILES_TIME,
    FILES_COLUMNS,
};

static GPtrArray *files_rows = NULL;

/* --------------------------------------------------------------------------------------------- */

static void
files_row_free (gpointer data)
{
    files_row_t *row = data;

    g_free (row->file_id);
    g_free (row->post_id);
    g_free (row->root_id);
    g_free (row->name);
    g_free (row->size);
    g_free (row->author);
    g_free (row->time);
    g_free (row);
}

/* --------------------------------------------------------------------------------------------- */

static int
files_get_nrows (const void *data)
{
    (void) data;
    return (int) files_rows->len;
}

/* --------------------------------------------------------------------------------------------- */

static const char *
files_get_text (const void *data, int row, int col)
{
    const files_row_t *file = g_ptr_array_index (files_rows, row);

    (void) data;
    switch (col)
    {
    case FILES_NAME:
        return file->name;
    case FILES_SIZE:
        return file->size;
    case FILES_AUTHOR:
        return file->author;
    default:
        return file->time;
    }
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
files_same (const GPtrArray *one, const GPtrArray *other)
{
    if (one->len != other->len)
        return FALSE;
    for (guint i = 0; i < one->len; i++)
    {
        const files_row_t *a = g_ptr_array_index ((GPtrArray *) one, i);
        const files_row_t *b = g_ptr_array_index ((GPtrArray *) other, i);

        if (g_strcmp0 (a->file_id, b->file_id) != 0 || g_strcmp0 (a->name, b->name) != 0
            || g_strcmp0 (a->author, b->author) != 0)
            return FALSE;
    }
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

static GPtrArray *
files_collect (const channel_t *channel)
{
    GPtrArray *rows = g_ptr_array_new_with_free_func (files_row_free);
    g_autoptr (GDateTime) now = g_date_time_new_now_local ();

    for (guint i = channel != NULL ? channel->posts->len : 0; i > 0; i--)
    {
        const post_t *post = g_ptr_array_index (channel->posts, i - 1);
        g_autoptr (GDateTime) time = g_date_time_new_from_unix_local (post->time_ms / 1000);

        for (guint j = 0; !post->deleted && post->id != NULL && post->files != NULL && j < post->files->len; j++)
        {
            const post_file_t *file = g_ptr_array_index (post->files, j);
            files_row_t *row;

            if (file->id == NULL)
                continue;
            row = g_new (files_row_t, 1);
            row->file_id = g_strdup (file->id);
            row->post_id = g_strdup (post->id);
            row->root_id = g_strdup (post->root_id);
            row->name = model_label (file->name);
            row->size = file->size > 0 ? g_format_size ((guint64) file->size) : g_strdup ("");
            row->author = model_label (post->author);
            row->time = time == NULL ? g_strdup ("")
                : g_date_time_format (time, g_date_time_get_year (time) == g_date_time_get_year (now)
                                      ? "%d.%m %H:%M" : "%d.%m.%Y");
            g_ptr_array_add (rows, row);
        }
    }
    return rows;
}

/* --------------------------------------------------------------------------------------------- */

WTable *
files_table_new (void)
{
    static const table_column_def_t columns[FILES_COLUMNS] = {
        [FILES_NAME] = { 0, J_LEFT_FIT, TABLE_COL_TEXT },
        [FILES_SIZE] = { 9, J_RIGHT, TABLE_COL_TEXT },
        [FILES_AUTHOR] = { 12, J_LEFT_FIT, TABLE_COL_TEXT },
        [FILES_TIME] = { 11, J_LEFT, TABLE_COL_TEXT },
    };
    const char *titles[FILES_COLUMNS] = { _ ("File"), _ ("Size"), _ ("From"), _ ("Date") };
    const table_datasource_t source = { .get_nrows = files_get_nrows, .get_text = files_get_text };
    WTable *table;

    files_rows = g_ptr_array_new_with_free_func (files_row_free);
    table = table_new (1, 1, 2, 10, FILES_COLUMNS, columns);
    table_set_datasource (table, source);
    table_set_header (table, titles);
    table_set_column_sizing (table, FILES_NAME, 12, TRUE);
    table_set_scroll_columns (table, TRUE);
    table_set_quick_search (table, FILES_NAME, TRUE, FALSE);
    table_set_quick_filter_fuzzy (table, TRUE, NULL);
    return table;
}

/* --------------------------------------------------------------------------------------------- */

void
files_table_update (WTable *table, const channel_t *channel)
{
    g_autoptr (GPtrArray) rows = files_collect (channel);
    const files_row_t *row = files_table_current (table);
    g_autofree char *id = row != NULL ? g_strdup (row->file_id) : NULL;
    int current = 0;

    // Most news have no files: a filter being typed must not end.
    if (files_same (rows, files_rows))
        return;

    table_quick_search_stop (table);
    g_ptr_array_unref (files_rows);
    files_rows = g_steal_pointer (&rows);
    for (guint i = 0; i < files_rows->len; i++)
        if (g_strcmp0 (((const files_row_t *) g_ptr_array_index (files_rows, i))->file_id, id) == 0)
            current = (int) i;
    if (current == 0)
        table->top = 0;
    table_set_current (table, current);
    widget_draw (WIDGET (table));
}

/* --------------------------------------------------------------------------------------------- */

int
files_table_count (void)
{
    return (int) files_rows->len;
}

/* --------------------------------------------------------------------------------------------- */

const files_row_t *
files_table_current (const WTable *table)
{
    const int row = table_get_current (table);

    return row >= 0 && row < (int) files_rows->len ? g_ptr_array_index (files_rows, row) : NULL;
}

/* --------------------------------------------------------------------------------------------- */

const files_row_t *
files_table_step (WTable *table, int direction, gboolean (*takes) (const char *name))
{
    const int shown = table->qs_rows != NULL ? (int) table->qs_rows->len : (int) files_rows->len;

    for (int i = table->current + direction; i >= 0 && i < shown; i += direction)
    {
        const int row = table->qs_rows != NULL ? g_array_index (table->qs_rows, int, i) : i;
        const files_row_t *file = g_ptr_array_index (files_rows, row);

        if (takes (file->name))
        {
            table_set_current (table, row);
            return file;
        }
    }
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

void
files_table_done (void)
{
    g_clear_pointer (&files_rows, g_ptr_array_unref);
}
