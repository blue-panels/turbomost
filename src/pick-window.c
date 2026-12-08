/* turbomost: the choice of a channel or a person. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "lib/global.h"
#include "lib/strutil.h"
#include "lib/tty/key.h"
#include "lib/tty/tty.h"
#include "lib/widget.h"

#include "pick-window.h"

enum
{
    PICK_MIN_LINES = 8,
    PICK_LINES = 20,
    PICK_MIN_COLS = 30,
    PICK_COLS = 60,
};

static struct
{
    WDialog *dialog;  // NULL when the window is closed
    WInput *input;
    WListbox *list;
    const char *hint;
    const pick_source_t *source;
    char *term;
} window;

/* --------------------------------------------------------------------------------------------- */

static const mm_choice_t *
pick_current (void)
{
    gboolean busy;
    const GPtrArray *found = window.source->found (&busy);

    return listbox_is_empty (window.list) || window.list->current >= (int) found->len
        ? NULL : g_ptr_array_index ((GPtrArray *) found, window.list->current);
}

/* --------------------------------------------------------------------------------------------- */

static void
pick_search (void)
{
    g_autofree char *term = g_strstrip (input_get_text (window.input));

    if (g_strcmp0 (term, window.term) == 0)
        return;
    g_free (window.term);
    window.term = g_steal_pointer (&term);
    window.list->current = 0;
    window.source->start (window.term);
    pick_window_update ();
}

/* --------------------------------------------------------------------------------------------- */

static cb_ret_t
pick_callback (Widget *w, Widget *sender, widget_msg_t msg, int parm, void *data)
{
    switch (msg)
    {
    case MSG_KEY:
        switch (parm)
        {
        case '\n':
            if (pick_current () != NULL)
            {
                DIALOG (w)->ret_value = B_ENTER;
                dlg_close (DIALOG (w));
            }
            return MSG_HANDLED;
        case KEY_UP:
        case KEY_DOWN:
        case KEY_PPAGE:
        case KEY_NPAGE:
            (void) send_message (window.list, NULL, MSG_KEY, parm, NULL);
            return MSG_HANDLED;
        default:
            return MSG_NOT_HANDLED;
        }

    case MSG_POST_KEY:
        pick_search ();
        return MSG_HANDLED;

    default:
        return dlg_default_callback (w, sender, msg, parm, data);
    }
}

/* --------------------------------------------------------------------------------------------- */

void
pick_window_update (void)
{
    gboolean busy = FALSE;
    const GPtrArray *found;
    int current;

    if (window.dialog == NULL)
        return;

    current = window.list->current;
    found = window.source->found (&busy);
    listbox_remove_list (window.list);
    for (guint i = 0; i < found->len; i++)
        listbox_add_item_take (window.list, LISTBOX_APPEND_AT_END, 0,
                               g_strdup (((const mm_choice_t *) g_ptr_array_index ((GPtrArray *) found, i))->label),
                               NULL, FALSE);
    listbox_set_current (window.list, CLAMP (current, 0, MAX (0, (int) found->len - 1)));
    frame_set_footer (FRAME (window.dialog->bg),
                      busy ? _ ("Searching...")
                      : found->len != 0 ? window.hint
                      : *window.term == '\0' ? _ ("Type a name") : _ ("Nothing found"));
    widget_draw (WIDGET (window.dialog));
}

/* --------------------------------------------------------------------------------------------- */

char *
pick_window_run (const char *title, const char *hint, const pick_source_t *source)
{
    const int lines = MIN (LINES - 2, PICK_LINES);
    const int cols = MIN (COLS - 2, PICK_COLS);
    char *id = NULL;

    if (lines < PICK_MIN_LINES || cols < PICK_MIN_COLS)
    {
        message (D_ERROR, title, "%s", _ ("The window is too small."));
        return NULL;
    }

    window.source = source;
    window.hint = hint;
    window.dialog = dlg_create (TRUE, 0, 0, lines, cols, WPOS_CENTER, TRUE, dialog_colors,
                                pick_callback, NULL, NULL, title);
    window.input = input_new (1, 2, input_colors, cols - 4, "", NULL, INPUT_COMPLETE_NONE);
    window.list = listbox_new (3, 1, lines - 4, cols - 2, FALSE, NULL);
    group_add_widget (GROUP (window.dialog), window.input);
    group_add_widget (GROUP (window.dialog), window.list);
    widget_select (WIDGET (window.input));
    g_clear_pointer (&window.term, g_free);
    pick_search ();

    if (dlg_run (window.dialog) == B_ENTER && pick_current () != NULL)
        id = g_strdup (pick_current ()->id);
    widget_destroy (WIDGET (window.dialog));
    window.dialog = NULL;
    window.list = NULL;
    g_clear_pointer (&window.term, g_free);
    return id;
}
