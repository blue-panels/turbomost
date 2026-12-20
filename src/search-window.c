/* turbomost: search in all channels. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "lib/global.h"
#include "lib/strutil.h"
#include "lib/tty/key.h"
#include "lib/tty/tty.h"
#include "lib/widget.h"

#include "fuzzy.h"
#include "search-window.h"

enum
{
    SEARCH_MIN_LINES = 7,
    SEARCH_MIN_COLS = 30,
    SEARCH_CONTEXT = 8,  // characters before the match when the text is cut
};

static struct
{
    WDialog *dialog;  // NULL when the window is closed
    WInput *input;
    WListbox *list;
    const search_source_t *source;
    char *terms;      // what was searched for last
} window;

/* --------------------------------------------------------------------------------------------- */

static void
search_start (void)
{
    g_autofree char *text = window.input != NULL ? g_strstrip (input_get_text (window.input)) : NULL;

    if (text == NULL)
        return;

    if (*text == '\0')
        return;
    g_free (window.terms);
    window.terms = g_steal_pointer (&text);
    window.source->start (window.terms);
    search_window_update ();
}

/* --------------------------------------------------------------------------------------------- */

static const mm_found_t *
search_current (void)
{
    gboolean busy;
    const GPtrArray *found = window.source->found (&busy);

    return listbox_is_empty (window.list) || window.list->current >= (int) found->len
        ? NULL : g_ptr_array_index ((GPtrArray *) found, window.list->current);
}

/* --------------------------------------------------------------------------------------------- */

static char *
search_label (const mm_found_t *found)
{
    const post_t *post = found->post;
    g_autoptr (GDateTime) time = g_date_time_new_from_unix_local (post->time_ms / 1000);
    g_autofree char *date = time != NULL ? g_date_time_format (time, "%d.%m.%y %H:%M") : g_strdup ("");
    g_autofree char *line = g_strdelimit (post_whole_text (post), "\n\t", ' ');
    g_autofree char *text = model_label (line);
    g_autofree char *author = model_label (post->author);
    // Not read yet: a mark before, the others as far in
    const char *mark = window.source->unread == NULL ? "" : window.source->unread (found) ? "\u25cf " : "  ";
    g_autofree char *head = g_strdup_printf ("%s%s  %s  %s: ", mark, date, found->channel->name, author);
    g_autofree char *whole = g_strconcat (head, text, (char *) NULL);
    const int width = WIDGET (window.list)->rect.cols - 2;
    const char *shown = text;

    if (str_term_width1 (whole) > width && window.terms != NULL)
    {
        g_autoptr (fuzzy_t) fuzzy = fuzzy_new (window.terms);
        const char *match, *end = text;

        if (fuzzy_next (fuzzy, &match, &end) && g_utf8_pointer_to_offset (text, match) > SEARCH_CONTEXT)
            shown = g_utf8_offset_to_pointer (match, -SEARCH_CONTEXT);
    }

    g_autofree char *label = g_strconcat (head, shown != text ? "..." : "", shown, (char *) NULL);

    // The list would cut the middle, where the match is.
    return g_strdup (str_term_width1 (label) > width ? str_term_substring (label, 0, width) : label);
}

/* --------------------------------------------------------------------------------------------- */

static cb_ret_t
search_callback (Widget *w, Widget *sender, widget_msg_t msg, int parm, void *data)
{
    switch (msg)
    {
    case MSG_KEY:
        switch (parm)
        {
        case '\n':
        {
            g_autofree char *text = window.input != NULL ? g_strstrip (input_get_text (window.input)) : NULL;

            if (window.input != NULL && widget_get_state (WIDGET (window.input), WST_FOCUSED)
                && g_strcmp0 (text, window.terms) != 0)
                search_start ();
            else if (search_current () != NULL)
            {
                DIALOG (w)->ret_value = B_ENTER;
                dlg_close (DIALOG (w));
            }
            return MSG_HANDLED;
        }
        case KEY_UP:
        case KEY_DOWN:
        case KEY_PPAGE:
        case KEY_NPAGE:
            (void) send_message (window.list, NULL, MSG_KEY, parm, NULL);
            return MSG_HANDLED;
        default:
            return MSG_NOT_HANDLED;
        }

    case MSG_RESIZE:
    {
        WRect r = { 2, 4, MAX (SEARCH_MIN_LINES, LINES - 4), MAX (SEARCH_MIN_COLS, COLS - 8) };

        (void) dlg_default_callback (w, sender, msg, parm, &r);
        search_window_update ();
        return MSG_HANDLED;
    }

    default:
        return dlg_default_callback (w, sender, msg, parm, data);
    }
}

/* --------------------------------------------------------------------------------------------- */

void
search_window_update (void)
{
    gboolean busy = FALSE;
    const GPtrArray *found;
    const int current = window.list != NULL ? window.list->current : 0;
    const int top = window.list != NULL ? window.list->top : 0;
    g_autofree char *footer = NULL;

    if (window.dialog == NULL)
        return;

    found = window.source->found (&busy);
    listbox_remove_list (window.list);
    for (guint i = 0; i < found->len; i++)
        listbox_add_item_take (window.list, LISTBOX_APPEND_AT_END, 0,
                               search_label (g_ptr_array_index ((GPtrArray *) found, i)), NULL, FALSE);
    listbox_set_current (window.list, MIN (current, (int) found->len - 1));
    // Where the list was scrolled to stays, with the one chosen in sight.
    if (found->len != 0 && top <= window.list->current && window.list->current < top + WIDGET (window.list)->rect.lines)
        listbox_scroll_to (window.list, top);

    if (busy)
        footer = g_strdup (_ ("Searching..."));
    else if (window.terms == NULL && window.input != NULL)
        footer = g_strdup (_ ("Enter searches all channels"));
    else if (found->len == 0)
        footer = g_strdup (window.input != NULL || window.source->nothing == NULL ? _ ("Nothing found")
                           : window.source->nothing);
    else
    {
        guint unread = 0;

        for (guint i = 0; window.source->unread != NULL && i < found->len; i++)
            unread += window.source->unread (g_ptr_array_index ((GPtrArray *) found, i));
        footer = unread != 0 ? g_strdup_printf (_ ("Found: %u, unread: %u. Enter opens the message"), found->len, unread)
                             : g_strdup_printf (_ ("Found: %u. Enter opens the message"), found->len);
    }
    // What is not there for a server not asked is not to be taken for nothing.
    if (!busy && window.source->not_asked != NULL && window.source->not_asked () != 0)
    {
        char *more = g_strdup_printf (_ ("%s; %u server(s) not searched in full"), footer, window.source->not_asked ());

        g_free (footer);
        footer = more;
    }
    frame_set_footer (FRAME (window.dialog->bg), footer);
    widget_draw (WIDGET (window.dialog));
}

/* --------------------------------------------------------------------------------------------- */

void
search_window_marks_changed (void)
{
    if (window.dialog != NULL && window.source->unread != NULL)
        search_window_update ();
}

/* --------------------------------------------------------------------------------------------- */

const mm_found_t *
search_window_run (const char *text, const search_source_t *source)
{
    const int lines = LINES - 4;
    const int cols = COLS - 8;
    const mm_found_t *result = NULL;

    if (lines < SEARCH_MIN_LINES || cols < SEARCH_MIN_COLS)
    {
        message (D_ERROR, _ ("Search"), "%s", _ ("The window is too small."));
        return NULL;
    }

    window.source = source;
    window.dialog = dlg_create (TRUE, 2, 4, lines, cols, WPOS_KEEP_DEFAULT, TRUE, dialog_colors,
                                search_callback, NULL, NULL,
                                source->title != NULL ? source->title : _ ("Search all channels"));
    // A list with a title has no words to type: the list is all of it.
    window.input = source->title == NULL ? input_new (1, 2, input_colors, cols - 4, text != NULL ? text : "",
                                                      "turbomost-search", INPUT_COMPLETE_NONE)
                                         : NULL;
    window.list = window.input != NULL ? listbox_new (3, 1, lines - 4, cols - 2, FALSE, NULL)
                                       : listbox_new (1, 1, lines - 2, cols - 2, FALSE, NULL);
    if (window.input != NULL)
        group_add_widget_autopos (GROUP (window.dialog), window.input, WPOS_KEEP_TOP | WPOS_KEEP_HORZ, NULL);
    group_add_widget_autopos (GROUP (window.dialog), window.list, WPOS_KEEP_ALL, NULL);
    widget_select (window.input != NULL ? WIDGET (window.input) : WIDGET (window.list));
    g_clear_pointer (&window.terms, g_free);
    if (text != NULL && window.input != NULL)
        search_start ();
    else
    {
        source->start ("");
        search_window_update ();
    }

    if (dlg_run (window.dialog) == B_ENTER)
        result = search_current ();
    widget_destroy (WIDGET (window.dialog));
    window.dialog = NULL;
    window.list = NULL;
    window.input = NULL;
    g_clear_pointer (&window.terms, g_free);
    return result;
}
