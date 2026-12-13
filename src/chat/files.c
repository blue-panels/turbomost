/* turbomost: the files of the chat. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "src/chat/private.h"
#include "src/external-viewer.h"

/* --------------------------------------------------------------------------------------------- */

/* A click opens a file, as it does in the feed. */
void
chat_files_click (Widget *w, mouse_msg_t msg, mouse_event_t *event)
{
    const gboolean on_row = event->x >= 0 && event->x < w->rect.cols - 1 && event->y > 0
        && event->y <= files_table_count () - chat.files->top && event->y < w->rect.lines;

    if (msg != MSG_MOUSE_CLICK)
        chat.files_mouse (w, msg, event);
    else if (on_row && (event->buttons & GPM_B_LEFT) != 0)
        send_message (w->owner, w, MSG_NOTIFY, CK_Enter, NULL);
}

/* --------------------------------------------------------------------------------------------- */

/* Look further back for files, while there is room for them. */
void
chat_files_older (void)
{
    if (chat.session != NULL && chat.tab == CHAT_TAB_FILES && chat.files_pages > 0
        && files_table_count () < table_data_lines (chat.files))
    {
        chat.files_pages--;
        mm_session_older (chat.session, chat.channel);
    }
}

/* --------------------------------------------------------------------------------------------- */

void
chat_files_update (void)
{
    g_autofree char *count = NULL;

    files_table_update (chat.files, chat.channel);
    if (files_table_count () != 0)
        count = g_strdup_printf ("%d", files_table_count ());
    tabset_set_note (chat.tabs, CHAT_TAB_FILES, count);
    chat_layout ();
}

/* --------------------------------------------------------------------------------------------- */

static const post_file_t *
chat_find_file (const char *id)
{
    for (guint i = 0; chat.channel != NULL && i < chat.channel->posts->len; i++)
    {
        const post_t *post = g_ptr_array_index (chat.channel->posts, i);

        for (guint j = 0; post->files != NULL && j < post->files->len; j++)
        {
            const post_file_t *file = g_ptr_array_index (post->files, j);

            if (g_strcmp0 (file->id, id) == 0)
                return file;
        }
    }
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

/* Where a file to be looked at is or will be. NULL if it has no place. */
static char *
chat_cache_file (const post_file_t *file, gboolean *here)
{
    char *path = attachment_cache_path (file);

    if (path != NULL && file->data != NULL)
    {
        // The demo has the file itself.
        gsize len;
        const char *bytes = g_bytes_get_data (file->data, &len);

        (void) g_file_set_contents (path, bytes, (gssize) len, NULL);
    }
    *here = path != NULL && g_file_test (path, G_FILE_TEST_EXISTS);
    return path;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
chat_takes_picture (const char *name)
{
    return attachment_viewable_name (name) && attachment_is_picture (name);
}

/* --------------------------------------------------------------------------------------------- */

/* From the picture shown to another one in the list of files */
static char *
chat_step_picture (int direction, gboolean *here)
{
    const files_row_t *row = files_table_step (chat.files, direction, chat_takes_picture);
    const post_file_t *file = row != NULL ? chat_find_file (row->file_id) : NULL;
    char *path;

    // The list goes on with older posts.
    if (direction > 0 && chat.session != NULL
        && (row == NULL || table_get_current (chat.files) + 3 >= files_table_count ()))
        mm_session_older (chat.session, chat.channel);
    if (file == NULL)
        return NULL;

    path = chat_cache_file (file, here);
    if (path != NULL && !*here && chat.session != NULL)
        (void) mm_session_download (chat.session, file->id, path);
    return path;
}

/* --------------------------------------------------------------------------------------------- */

/* Show a file that is here. */
void
chat_view_file (const char *path)
{
    const gboolean from_list = widget_get_state (WIDGET (chat.files), WST_VISIBLE);
    g_autofree char *external = NULL;

    // A viewer in the terminal shows any file as it is and runs none of it.
    if (!attachment_is_picture (path) && external_viewer_takes (path))
    {
        if (!external_viewer_run (path))
            message (D_ERROR, _ ("Open file"), "%s", _ ("The viewer could not show the file."));
        return;
    }
    if (!attachment_viewable_file (path))
    {
        message (D_ERROR, _ ("Open file"), "%s", _ ("The file is not what its name says."));
        return;
    }
    external = attachment_is_picture (path)
        ? picture_window_run (path, from_list ? chat_step_picture : NULL) : g_strdup (path);
    if (external != NULL)
        browser_open (external);
}

/* --------------------------------------------------------------------------------------------- */

/* Show a file that nothing can run. Offer to save any other. */
void
chat_open_file (const char *file_id, gboolean ask)
{
    const post_file_t *file = chat_find_file (file_id);
    g_autofree char *id = g_strdup (file_id);
    g_autofree char *path = NULL;
    gboolean viewable, view;

    if (file == NULL)
        return;
    viewable = attachment_viewable_name (file->name);
    view = viewable;
    if (!ask && !viewable && !external_viewer_takes (file->name))
    {
        message (D_ERROR, _ ("View file"), "%s", _ ("There is no viewer for this file."));
        return;
    }
    if (!ask && !viewable)
        view = TRUE;
    // One that only the viewer in the terminal shows may be wanted saved instead.
    else if (!viewable && external_viewer_takes (file->name))
    {
        g_autofree char *question =
            g_strdup_printf (_ ("View the file or save it?\n\n%s"), str_trunc (file->name, MAX (10, COLS - 10)));
        const int choice = query_dialog (_ ("Open file"), question, 0, 3, _ ("&View"), _ ("&Save"), _ ("&Cancel"));

        // The dialog lets the network on: the message may have other files now.
        file = chat_find_file (id);
        if (file == NULL || (choice != 0 && choice != 1))
            return;
        view = choice == 0;
        if (!view)
            path = attachment_download_path (file);
    }
    if (view)
    {
        gboolean here;

        path = chat_cache_file (file, &here);
        if (here)
        {
            chat_view_file (path);
            return;
        }
    }
    else if (path == NULL)
    {
        g_autofree char *question = NULL;

        path = attachment_download_path (file);
        question = g_strdup_printf (_ ("Save the file?\n\n%s"), str_trunc (path, MAX (10, COLS - 10)));
        if (query_dialog (_ ("Save file"), question, 0, 2, _ ("&Save"), _ ("&Cancel")) != 0)
            return;
    }
    if (path != NULL && chat.session != NULL && mm_session_download (chat.session, id, path))
    {
        g_free (chat.open_path);
        chat.open_path = g_steal_pointer (&path);
    }
}

/* --------------------------------------------------------------------------------------------- */

void
chat_open_selected_file (void)
{
    const files_row_t *row = files_table_current (chat.files);
    const post_t *post = chat_selected_post ();
    const guint count = post != NULL && post->files != NULL ? post->files->len : 0;
    g_autoptr (GPtrArray) ids = g_ptr_array_new_with_free_func (g_free);
    Listbox *list;
    int index = 0;

    if (widget_get_state (WIDGET (chat.files), WST_FOCUSED) && row != NULL)
    {
        chat_open_file (row->file_id, TRUE);
        return;
    }
    if (count == 0)
    {
        message (0, _ ("Open attachment"), "%s", _ ("Select a message with a file first."));
        return;
    }
    list = count > 1 ? listbox_window_new ((int) count, 40, _ ("Open attachment"), NULL) : NULL;
    for (guint i = 0; i < count; i++)
    {
        const post_file_t *file = g_ptr_array_index (post->files, i);
        g_autofree char *name = model_label (file->name);

        g_ptr_array_add (ids, g_strdup (file->id));
        if (list != NULL)
            LISTBOX_APPEND_TEXT (list, 0, name, NULL, FALSE);
    }
    if (list != NULL)
        index = listbox_run (list);
    if (index >= 0)
        chat_open_file (g_ptr_array_index (ids, index), TRUE);
}

/* --------------------------------------------------------------------------------------------- */

/* From a file to the message it came with */
void
chat_go_to_file_post (void)
{
    const files_row_t *row = files_table_current (chat.files);

    if (row != NULL)
    {
        g_autofree char *id = g_strdup (row->post_id);
        g_autofree char *root = g_strdup (row->root_id);

        chat_go_to_post (id, root);
    }
}
