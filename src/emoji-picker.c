/* turbomost: emoji picker. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <string.h>

#include "lib/global.h"
#include "lib/strutil.h"
#include "lib/tty/key.h"
#include "lib/tty/tty.h"
#include "lib/widget.h"

#include "emoji-picker.h"
#include "keymap.h"

enum
{
    EMOJI_CELL_WIDTH = 4,
    EMOJI_FIRST_ROW = 3,
    EMOJI_DIALOG_WIDTH = 36,
    EMOJI_DIALOG_LINES = 10,
};

static const struct
{
    const char *symbol;
    const char *name;    // what is typed to find it
    const char *server;  // what Mattermost calls it
} emojis[] = {
    { "🙂", "smile", "slightly_smiling_face" },
    { "😂", "laugh", "joy" },
    { "😀", "grinning", "grinning" },
    { "😁", "grin", "grin" },
    { "😆", "squinting laugh", "laughing" },
    { "😅", "sweat smile", "sweat_smile" },
    { "🤣", "rolling laugh", "rolling_on_the_floor_laughing" },
    { "🙃", "upside down", "upside_down_face" },
    { "😉", "wink", "wink" },
    { "😊", "blush", "blush" },
    { "😇", "halo", "innocent" },
    { "😚", "love", "kissing_closed_eyes" },
    { "😍", "heart eyes", "heart_eyes" },
    { "🤩", "star struck", "star-struck" },
    { "😘", "kiss", "kissing_heart" },
    { "😋", "yum", "yum" },
    { "😛", "tongue", "stuck_out_tongue" },
    { "😜", "wink tongue", "stuck_out_tongue_winking_eye" },
    { "🤪", "zany", "zany_face" },
    { "🤔", "thinking", "thinking_face" },
    { "🤫", "quiet", "shushing_face" },
    { "😐", "neutral", "neutral_face" },
    { "🙄", "eye roll", "face_with_rolling_eyes" },
    { "😬", "grimace", "grimacing" },
    { "😔", "sad", "pensive" },
    { "😢", "cry", "cry" },
    { "😭", "sob", "sob" },
    { "😮", "surprise", "open_mouth" },
    { "😴", "sleep", "sleeping" },
    { "😎", "cool", "sunglasses" },
    { "🤯", "mind blown", "exploding_head" },
    { "🎈", "balloon", "balloon" },
    { "💗", "heart", "heartpulse" },
    { "👍", "thumbs up", "+1" },
    { "👎", "thumbs down", "-1" },
    { "👏", "clap", "clap" },
    { "🙏", "thanks", "pray" },
    { "🎉", "party", "tada" },
    { "🔥", "fire", "fire" },
    { "✅", "check", "white_check_mark" },
    { "👀", "eyes", "eyes" },
    { "🚀", "rocket", "rocket" },
    { "💡", "idea", "bulb" },
    { "✨", "sparkles", "sparkles" },
    { "💯", "hundred", "100" },
    { "💖", "sparkling heart", "sparkling_heart" },
    { "😌", "relief", "relieved" },
    { "🤝", "handshake", "handshake" },
};

typedef struct
{
    WInput *search;
    WButton *buttons[G_N_ELEMENTS (emojis)];
    int matches[G_N_ELEMENTS (emojis)];
    int count, selected, top;
    char *query;
} emoji_picker_t;

static int
emoji_columns (const Widget *w)
{
    return MAX (1, (w->rect.cols - 4) / EMOJI_CELL_WIDTH);
}

static int
emoji_rows (const Widget *w)
{
    return MAX (1, w->rect.lines - EMOJI_FIRST_ROW - 1);
}

static void
emoji_layout (Widget *w)
{
    emoji_picker_t *picker = DIALOG (w)->data.p;
    const int columns = emoji_columns (w);
    const int cells = emoji_rows (w) * columns;
    const int x = w->rect.x;
    const int y = w->rect.y;

    widget_set_size (WIDGET (picker->search), y + 1, x + 2, 1, w->rect.cols - 4);

    for (guint i = 0; i < G_N_ELEMENTS (emojis); i++)
        widget_set_visibility (WIDGET (picker->buttons[i]), FALSE);
    for (int i = picker->top; i < MIN (picker->top + cells, picker->count); i++)
    {
        Widget *button = WIDGET (picker->buttons[picker->matches[i]]);
        const int slot = i - picker->top;

        widget_set_size (button, y + EMOJI_FIRST_ROW + slot / columns,
                         x + 2 + (slot % columns) * EMOJI_CELL_WIDTH, 1, EMOJI_CELL_WIDTH);
        widget_set_visibility (button, TRUE);
    }
}

static void
emoji_hint (Widget *w)
{
    emoji_picker_t *picker = DIALOG (w)->data.p;
    const char *text = picker->count == 0 ? _("No matching emoji")
        : _(emojis[picker->matches[picker->selected]].name);

    frame_set_footer (FRAME (DIALOG (w)->bg), text);
    widget_draw (w);
}

static void
emoji_select (Widget *w, int index)
{
    emoji_picker_t *picker = DIALOG (w)->data.p;

    if (picker->count > 0)
    {
        const int columns = emoji_columns (w);
        const int cells = emoji_rows (w) * columns;

        picker->selected = CLAMP (index, 0, picker->count - 1);
        if (picker->selected < picker->top || picker->selected >= picker->top + cells)
        {
            const int row = picker->selected / columns;

            picker->top = (picker->selected < picker->top ? row : row - emoji_rows (w) + 1) * columns;
            widget_select (WIDGET (picker->search));
            emoji_layout (w);
        }
        widget_select (WIDGET (picker->buttons[picker->matches[picker->selected]]));
        emoji_hint (w);
    }
}

static void
emoji_filter (Widget *w)
{
    emoji_picker_t *picker = DIALOG (w)->data.p;
    g_autofree char *text = input_get_text (picker->search);
    g_autofree char *query = g_utf8_casefold (text, -1);

    if (g_strcmp0 (query, picker->query) == 0)
        return;

    g_free (picker->query);
    picker->query = g_steal_pointer (&query);
    picker->count = picker->selected = picker->top = 0;
    for (guint i = 0; i < G_N_ELEMENTS (emojis); i++)
    {
        g_autofree char *name = g_utf8_casefold (_(emojis[i].name), -1);

        if (strstr (name, picker->query) != NULL || strstr (emojis[i].name, picker->query) != NULL)
            picker->matches[picker->count++] = (int) i;
    }
    widget_select (WIDGET (picker->search));
    emoji_layout (w);
    emoji_hint (w);
}

static void
emoji_help (void)
{
    static const keymap_help_t items[] = {
        { CK_Down, N_ ("Go from the search to the grid, then down") },
        { CK_Up, N_ ("Go up") },
        { CK_Left, N_ ("Go left") },
        { CK_Right, N_ ("Go right") },
        { CK_Enter, N_ ("Insert the emoji") },
        { 0, NULL },
    };
    g_autofree char *text = keymap_help (emoji_map, items);
    g_autofree char *cancel = keymap_hint (dialog_map, CK_Cancel, " ",
                                           _("or a click outside closes the window."));

    message (0, _("Emoji help"), "%s\n%s\n%s\n%s", _("Type a name to filter the grid."), text,
             _("A click inserts an emoji."), cancel);
}

static cb_ret_t
emoji_callback (Widget *w, Widget *sender, widget_msg_t msg, int parm, void *data)
{
    emoji_picker_t *picker = DIALOG (w)->data.p;

    switch (msg)
    {
    case MSG_KEY:
        switch (keybind_lookup_keymap_command (emoji_map, parm))
        {
        case CK_Help:
            emoji_help ();
            return MSG_HANDLED;
        case CK_Left:
            if (widget_get_state (WIDGET (picker->search), WST_FOCUSED))
                return MSG_NOT_HANDLED;
            emoji_select (w, picker->selected - 1);
            return MSG_HANDLED;
        case CK_Right:
            if (widget_get_state (WIDGET (picker->search), WST_FOCUSED))
                return MSG_NOT_HANDLED;
            emoji_select (w, picker->selected + 1);
            return MSG_HANDLED;
        case CK_Up:
            emoji_select (w, picker->selected - emoji_columns (w));
            return MSG_HANDLED;
        case CK_Down:
            emoji_select (w, widget_get_state (WIDGET (picker->search), WST_FOCUSED)
                             ? picker->selected : picker->selected + emoji_columns (w));
            return MSG_HANDLED;
        case CK_Enter:
            if (picker->count > 0)
            {
                DIALOG (w)->ret_value = B_USER + picker->matches[picker->selected];
                dlg_close (DIALOG (w));
            }
            return MSG_HANDLED;
        default:
            return MSG_NOT_HANDLED;
        }

    case MSG_RESIZE:
    {
        WRect place = w->rect;

        if (LINES < 7 || COLS < 16)
        {
            DIALOG (w)->ret_value = B_CANCEL;
            dlg_close (DIALOG (w));
            return MSG_HANDLED;
        }
        place.lines = MIN (EMOJI_DIALOG_LINES, LINES);
        place.cols = MIN (EMOJI_DIALOG_WIDTH, COLS);
        place.x = CLAMP (place.x, 0, COLS - place.cols);
        place.y = CLAMP (place.y, 0, LINES - place.lines);
        dlg_default_callback (w, sender, msg, parm, &place);
        picker->top = (picker->selected / emoji_columns (w)) * emoji_columns (w);
        widget_select (WIDGET (picker->search));
        emoji_layout (w);
        return MSG_HANDLED;
    }

    case MSG_POST_KEY:
        emoji_filter (w);
        return MSG_HANDLED;

    case MSG_CHANGED_FOCUS:
        if (sender != NULL && sender != WIDGET (picker->search) && widget_get_state (sender, WST_FOCUSED))
            for (int i = picker->top; i < picker->count; i++)
                if (sender == WIDGET (picker->buttons[picker->matches[i]]))
                {
                    picker->selected = i;
                    emoji_hint (w);
                    break;
                }
        return MSG_HANDLED;

    default:
        return dlg_default_callback (w, sender, msg, parm, data);
    }
}

static void
emoji_mouse (Widget *w, mouse_msg_t msg, mouse_event_t *event)
{
    if (msg == MSG_MOUSE_DOWN && (event->buttons & GPM_B_LEFT) != 0
        && (event->x < 0 || event->x >= w->rect.cols || event->y < 0 || event->y >= w->rect.lines))
    {
        DIALOG (w)->ret_value = B_CANCEL;
        dlg_close (DIALOG (w));
        return;
    }

    event->result.abort = TRUE;
}

const char *
emoji_picker_run (const WRect *composer, const char **name)
{
    const int lines = MIN (EMOJI_DIALOG_LINES, LINES);
    const int cols = MIN (EMOJI_DIALOG_WIDTH, COLS);
    emoji_picker_t picker = { 0 };
    WDialog *dialog;
    int result;

    if (lines < 7 || cols < 16)
        return NULL;
    dialog = dlg_create (TRUE, MAX (0, composer->y - lines), MAX (0, composer->x + composer->cols - cols),
                         lines, cols, WPOS_KEEP_DEFAULT, TRUE, dialog_colors, emoji_callback,
                         emoji_mouse, NULL, _("Emoji · Search"));
    WIDGET (dialog)->mouse.forced_capture = TRUE;
    FRAME (dialog->bg)->single = TRUE;
    dialog->data.p = &picker;
    picker.search = input_new (1, 2, input_colors, cols - 4, "", NULL, INPUT_COMPLETE_NONE);
    group_add_widget (GROUP (dialog), picker.search);
    for (guint i = 0; i < G_N_ELEMENTS (emojis); i++)
    {
        g_autofree char *label = g_strdup (str_fit_to_term (emojis[i].symbol, EMOJI_CELL_WIDTH, J_CENTER));

        picker.buttons[i] = button_new (EMOJI_FIRST_ROW, 2, B_USER + (int) i,
                                         FLAT_BUTTON, label, NULL);
        group_add_widget (GROUP (dialog), picker.buttons[i]);
    }
    emoji_filter (WIDGET (dialog));
    widget_select (WIDGET (picker.search));
    result = dlg_run (dialog) - B_USER;
    widget_destroy (WIDGET (dialog));
    g_free (picker.query);
    if (result < 0 || (guint) result >= G_N_ELEMENTS (emojis))
        return NULL;
    if (name != NULL)
        *name = emojis[result].server;
    return emojis[result].symbol;
}
