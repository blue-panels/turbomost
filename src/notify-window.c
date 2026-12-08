/* turbomost: the notifications of all conversations. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <string.h>

#include "lib/global.h"
#include "lib/strutil.h"
#include "lib/tty/key.h"
#include "lib/tty/tty.h"
#include "lib/widget.h"

#include "notify-window.h"
#include "sound-picker.h"
#include "sound.h"

enum
{
    NOTIFY_MIN_LINES = 10,
    NOTIFY_MIN_COLS = 74,
    NOTIFY_LINES = 20,
    NOTIFY_COLS = 100,

    // The rows before those of the conversations
    ROW_COMMON = 0,
    ROW_SOUND,
    ROW_FIRST,

    // The columns
    COL_ON = 0,
    COL_NAME,
    COL_WHAT,
    COL_SOUND,
    COL_SERVER,
    COLUMNS_ALL,
};

static struct
{
    WDialog *dialog;
    WTable *table;
    GPtrArray *all;
    GPtrArray *entries;  // those shown, of the above
    const channel_t *current;
    const notify_actions_t *actions;
    notify_t common;
    channel_t *go_to;
    char *name;  // of the row asked for last
    char *sound;
    char *sound_name;
    char *own_name;  // of the sound asked for last
} window;

/* --------------------------------------------------------------------------------------------- */

notify_entry_t *
notify_entry_new (channel_t *channel, const char *id, const char *server, notify_t rule,
                  const char *sound)
{
    notify_entry_t *entry = g_new0 (notify_entry_t, 1);

    entry->channel = channel;
    entry->id = g_strdup (id);
    entry->server = server;
    entry->rule = rule;
    entry->sound = g_strdup (sound);
    return entry;
}

/* --------------------------------------------------------------------------------------------- */

void
notify_entry_free (gpointer data)
{
    notify_entry_t *entry = data;

    g_free (entry->id);
    g_free (entry->sound);
    g_free (entry);
}

/* --------------------------------------------------------------------------------------------- */

/* NULL for the rows that are not of a conversation */
static notify_entry_t *
notify_entry (int row)
{
    return row >= ROW_FIRST && row - ROW_FIRST < (int) window.entries->len
        ? g_ptr_array_index (window.entries, row - ROW_FIRST) : NULL;
}

/* --------------------------------------------------------------------------------------------- */

/* Whether the user wants to hear of the conversation */
static gboolean
notify_is_marked (const notify_entry_t *entry)
{
    return entry->rule == NOTIFY_ALL || entry->rule == NOTIFY_MENTIONS;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
notify_is_direct (const notify_entry_t *entry)
{
    return entry->channel != NULL && (entry->channel->type == 'D' || entry->channel->type == 'G');
}

/* --------------------------------------------------------------------------------------------- */

static const char *
notify_rule_name (notify_t rule)
{
    switch (rule)
    {
    case NOTIFY_ALL:
        return _ ("Every message");
    case NOTIFY_MENTIONS:
        return _ ("Mentions only");
    case NOTIFY_NONE:
        return _ ("Nothing");
    default:
        return _ ("Direct messages, mentions");
    }
}

/* --------------------------------------------------------------------------------------------- */

static int
notify_get_nrows (const void *data)
{
    (void) data;
    return ROW_FIRST + (int) window.entries->len;
}

/* --------------------------------------------------------------------------------------------- */

static const char *
notify_get_text (const void *data, int row, int col)
{
    const notify_entry_t *entry = notify_entry (row);

    (void) data;
    switch (col)
    {
    case COL_NAME:
        g_free (window.name);
        window.name = row == ROW_COMMON ? g_strdup (_ ("ALL THE OTHERS"))
            : row == ROW_SOUND ? g_strdup (_ ("SOUND"))
            : entry->channel != NULL ? g_strdup (entry->channel->name)
            : g_strdup_printf (_ ("(not loaded) %s"), entry->id);
        return window.name;
    case COL_WHAT:
        return row == ROW_SOUND ? window.sound_name
            : row == ROW_COMMON ? notify_rule_name (window.common)
            : entry->rule == NOTIFY_DEFAULT ? _ ("As the others") : notify_rule_name (entry->rule);
    case COL_SOUND:
        if (entry == NULL || !notify_is_marked (entry))
            return "";
        g_free (window.own_name);
        window.own_name = sound_label (entry->sound != NULL ? entry->sound : window.sound);
        return window.own_name;
    case COL_SERVER:
        return entry != NULL && entry->server != NULL ? entry->server : "";
    default:
        return "";
    }
}

/* --------------------------------------------------------------------------------------------- */

static void
notify_load_sound (void)
{
    g_free (window.sound);
    g_free (window.sound_name);
    window.sound = window.actions->get_sound ();
    window.sound_name = sound_label (window.sound);
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
notify_get_checked (const void *data, int row, int col)
{
    (void) data;
    (void) col;
    if (row == ROW_SOUND)
        return strcmp (window.sound, SOUND_NONE) != 0;
    if (row == ROW_COMMON)
        return window.common != NOTIFY_NONE;
    return notify_is_marked (notify_entry (row));
}

/* --------------------------------------------------------------------------------------------- */

/* A rule for the row: the common one or that of a conversation */
static void
notify_set_rule (int row, notify_t rule)
{
    notify_entry_t *entry = notify_entry (row);

    if (entry != NULL)
    {
        entry->rule = rule;
        window.actions->set_rule (entry);
    }
    else if (row == ROW_COMMON)
    {
        window.common = rule;
        window.actions->set_common (rule);
    }
}

/* --------------------------------------------------------------------------------------------- */

static void
notify_set_checked (void *data, int row, int col, gboolean value)
{
    (void) data;
    (void) col;
    if (row == ROW_SOUND)
    {
        window.actions->set_sound (value ? "" : SOUND_NONE);
        notify_load_sound ();
    }
    else if (row == ROW_COMMON)
        notify_set_rule (row, value ? NOTIFY_MENTIONS : NOTIFY_NONE);
    else
        notify_set_rule (row, value ? NOTIFY_ALL : NOTIFY_DEFAULT);
}

/* --------------------------------------------------------------------------------------------- */

static void
notify_toggle (void)
{
    const int row = table_get_current (window.table);

    notify_set_checked (NULL, row, COL_ON, !notify_get_checked (NULL, row, COL_ON));
    widget_draw (WIDGET (window.dialog));
}

/* --------------------------------------------------------------------------------------------- */

/* The sound of the row: that of all or of a conversation */
static void
notify_change_sound (void)
{
    const int row = table_get_current (window.table);
    notify_entry_t *entry = notify_entry (row);
    g_autofree char *sound = NULL;

    if (row == ROW_SOUND)
    {
        sound = sound_picker_run (window.sound, _ ("Usual"), "");
        if (sound != NULL)
            window.actions->set_sound (sound);
        notify_load_sound ();
    }
    else if (entry == NULL || !notify_is_marked (entry))
        message (0, _ ("Sound"), "%s", _ ("Select a conversation that is on, or the line SOUND."));
    else
    {
        sound = sound_picker_run (entry->sound != NULL ? entry->sound : "", _ ("As in the line SOUND"),
                                  window.sound);
        if (sound != NULL)
        {
            g_free (entry->sound);
            entry->sound = *sound != '\0' ? g_steal_pointer (&sound) : NULL;
            window.actions->set_own_sound (entry);
        }
    }
    widget_draw (WIDGET (window.dialog));
}

/* --------------------------------------------------------------------------------------------- */

static void
notify_change (void)
{
    static const notify_t rules[] = { NOTIFY_ALL, NOTIFY_MENTIONS, NOTIFY_NONE, NOTIFY_DEFAULT };
    const int row = table_get_current (window.table);
    const notify_entry_t *entry = notify_entry (row);
    g_autofree char *name = g_strdup (notify_get_text (NULL, row, COL_NAME));
    Listbox *list;
    notify_t shown[G_N_ELEMENTS (rules)];
    int count = 0, current = 0, chosen;

    if (row == ROW_SOUND)
    {
        notify_change_sound ();
        return;
    }
    // The common rule cannot be every message of all channels.
    list = listbox_window_new (entry != NULL ? 4 : 3, 34, str_trunc (name, 30), NULL);
    for (guint i = 0; i < G_N_ELEMENTS (rules); i++)
    {
        if (entry == NULL && rules[i] == NOTIFY_ALL)
            continue;
        if (rules[i] == (entry != NULL ? entry->rule : window.common))
            current = count;
        LISTBOX_APPEND_TEXT (list, 0, entry != NULL && rules[i] == NOTIFY_DEFAULT
                             ? _ ("As the others") : notify_rule_name (rules[i]), NULL, FALSE);
        shown[count++] = rules[i];
    }
    listbox_set_current (list->list, current);
    chosen = listbox_run (list);
    if (chosen >= 0)
        notify_set_rule (row, shown[chosen]);
    widget_draw (WIDGET (window.dialog));
}

/* --------------------------------------------------------------------------------------------- */

/* Mark one more conversation. */
static void
notify_add (void)
{
    Listbox *list;
    notify_entry_t *entry;

    if (window.all->len == 0)
        return;
    list = listbox_window_new (MIN ((int) window.all->len, MAX (3, LINES - 10)), 50,
                               _ ("Notify of every message"), NULL);
    list->list->quick_search = TRUE;
    list->list->fuzzy_search = TRUE;
    entry = NULL;
    for (guint i = 0; i < window.all->len; i++)
    {
        notify_entry_t *each = g_ptr_array_index (window.all, i);
        g_autofree char *label = NULL;

        if (each->channel == NULL)
            continue;
        label = g_strdup_printf ("%s%s%s", each->channel->name, each->server != NULL ? "  " : "",
                                 each->server != NULL ? each->server : "");
        LISTBOX_APPEND_TEXT (list, 0, label, each, FALSE);
        if (each->channel == window.current)
            entry = each;
    }
    entry = listbox_run_with_data (list, entry);
    if (entry != NULL)
    {
        guint index;

        table_quick_search_stop (window.table);
        if (!g_ptr_array_find (window.entries, entry, &index))
        {
            index = window.entries->len;
            g_ptr_array_add (window.entries, entry);
        }
        notify_set_rule (ROW_FIRST + (int) index, NOTIFY_ALL);
        table_set_current (window.table, ROW_FIRST + (int) index);
    }
    widget_draw (WIDGET (window.dialog));
}

/* --------------------------------------------------------------------------------------------- */

static void
notify_go_to (void)
{
    const notify_entry_t *entry = notify_entry (table_get_current (window.table));

    if (entry == NULL || entry->channel == NULL || entry->channel->gone)
        return;
    window.go_to = entry->channel;
    window.dialog->ret_value = B_ENTER;
    dlg_close (window.dialog);
}

/* --------------------------------------------------------------------------------------------- */

static int
notify_button (WButton *button, int action)
{
    (void) button;
    widget_select (WIDGET (window.table));
    switch (action)
    {
    case B_USER:
        notify_toggle ();
        break;
    case B_USER + 1:
        notify_change ();
        break;
    case B_USER + 4:
        notify_change_sound ();
        break;
    case B_USER + 3:
        notify_add ();
        break;
    default:
        notify_go_to ();
        break;
    }
    return 0;
}

/* --------------------------------------------------------------------------------------------- */

static cb_ret_t
notify_callback (Widget *w, Widget *sender, widget_msg_t msg, int parm, void *data)
{
    switch (msg)
    {
    case MSG_NOTIFY:
        if (sender == WIDGET (window.table) && parm == CK_Enter)
        {
            notify_change ();
            return MSG_HANDLED;
        }
        return MSG_NOT_HANDLED;

    case MSG_KEY:
        if (parm == KEY_F (4))
        {
            notify_change_sound ();
            return MSG_HANDLED;
        }
        if (parm == KEY_IC)
        {
            notify_add ();
            return MSG_HANDLED;
        }
        if (parm == KEY_DC && widget_get_state (WIDGET (window.table), WST_FOCUSED))
        {
            notify_set_checked (NULL, table_get_current (window.table), COL_ON, FALSE);
            widget_draw (w);
            return MSG_HANDLED;
        }
        return MSG_NOT_HANDLED;

    case MSG_RESIZE:
    {
        const int cols = CLAMP (COLS - 4, NOTIFY_MIN_COLS, NOTIFY_COLS);
        const int lines = CLAMP (LINES - 2, NOTIFY_MIN_LINES, NOTIFY_LINES);
        WRect r = { MAX (0, (LINES - lines) / 2), MAX (0, (COLS - cols) / 2), lines, cols };

        return dlg_default_callback (w, sender, msg, parm, &r);
    }

    default:
        return dlg_default_callback (w, sender, msg, parm, data);
    }
}

/* --------------------------------------------------------------------------------------------- */

/* The people come first. */
static gint
notify_compare (gconstpointer a, gconstpointer b)
{
    const notify_entry_t *one = *(const notify_entry_t *const *) a;
    const notify_entry_t *other = *(const notify_entry_t *const *) b;
    const int by_kind = notify_is_direct (other) - notify_is_direct (one);

    if (by_kind != 0)
        return by_kind;
    if (one->channel == NULL || other->channel == NULL)
        return (one->channel == NULL) - (other->channel == NULL);
    return g_utf8_collate (one->channel->name, other->channel->name);
}

/* --------------------------------------------------------------------------------------------- */

static int
notify_group (void *data, int row)
{
    (void) data;
    return row < ROW_FIRST ? -1 : 0;  // stay whatever is typed
}

/* --------------------------------------------------------------------------------------------- */

channel_t *
notify_window_run (GPtrArray *entries, gboolean servers, notify_t common, const channel_t *current,
                   const notify_actions_t *actions)
{
    static const table_column_def_t columns[] = {
        [COL_ON] = { 3, J_LEFT, TABLE_COL_CHECK },
        [COL_NAME] = { 0, J_LEFT_FIT, TABLE_COL_TEXT },
        [COL_WHAT] = { 25, J_LEFT_FIT, TABLE_COL_TEXT },
        [COL_SOUND] = { 12, J_LEFT_FIT, TABLE_COL_TEXT },
        [COL_SERVER] = { 22, J_LEFT_FIT, TABLE_COL_TEXT },
    };
    const char *titles[] = { _ ("On"), _ ("Conversation"), _ ("Notifies of"), _ ("Sound"),
                             _ ("Server") };
    const table_datasource_t source = {
        .get_nrows = notify_get_nrows,
        .get_text = notify_get_text,
        .get_checked = notify_get_checked,
        .set_checked = notify_set_checked,
    };
    const struct
    {
        const char *label;
        int action;
    } buttons[] = {
        { _ ("&Add..."), B_USER + 3 },
        { _ ("&On/off"), B_USER },
        { _ ("C&hange..."), B_USER + 1 },
        { _ ("&Sound..."), B_USER + 4 },
        { _ ("&Go to"), B_USER + 2 },
        { _ ("&Close"), B_CANCEL },
    };
    const int lines = MIN (LINES - 2, NOTIFY_LINES);
    const int cols = MIN (COLS - 4, NOTIFY_COLS);
    int x = 3;

    if (lines < NOTIFY_MIN_LINES || cols < NOTIFY_MIN_COLS)
    {
        message (D_ERROR, _ ("Notifications"), "%s", _ ("The window is too small."));
        return NULL;
    }

    g_ptr_array_sort (entries, notify_compare);
    window.all = entries;
    window.current = current;
    // Only what notifies: there may be hundreds of others.
    window.entries = g_ptr_array_new ();
    for (guint i = 0; i < entries->len; i++)
        if (notify_is_marked (g_ptr_array_index (entries, i)))
            g_ptr_array_add (window.entries, g_ptr_array_index (entries, i));
    window.actions = actions;
    window.common = common;
    window.go_to = NULL;
    notify_load_sound ();
    window.dialog = dlg_create (TRUE, (LINES - lines) / 2, (COLS - cols) / 2, lines, cols, WPOS_KEEP_DEFAULT, TRUE,
                                dialog_colors, notify_callback, NULL, NULL, _ ("Notifications"));
    frame_set_footer (FRAME (window.dialog->bg),
                      _ ("Insert: add  Space: on/off  Enter: change  F4: sound"));
    window.table = table_new (1, 2, lines - 4, cols - 4,
                              servers && cols >= 80 ? COLUMNS_ALL : COL_SERVER, columns);
    table_set_datasource (window.table, source);
    table_set_header (window.table, titles);
    table_set_column_sizing (window.table, COL_NAME, 12, TRUE);
    table_set_quick_search (window.table, COL_NAME, TRUE, FALSE);
    table_set_quick_filter_fuzzy (window.table, TRUE, notify_group);
    window.table->scrollbar = TRUE;
    group_add_widget_autopos (GROUP (window.dialog), window.table, WPOS_KEEP_ALL, NULL);
    for (guint i = 0; i < G_N_ELEMENTS (buttons); i++)
    {
        WButton *button = button_new (lines - 2, x, buttons[i].action, NORMAL_BUTTON,
                                      buttons[i].label,
                                      buttons[i].action != B_CANCEL ? notify_button : NULL);

        x += button_get_width (button) + 1;
        group_add_widget_autopos (GROUP (window.dialog), button, WPOS_KEEP_BOTTOM | WPOS_KEEP_LEFT,
                                  NULL);
    }
    for (guint i = 0; i < window.entries->len; i++)
        if (current != NULL
            && ((const notify_entry_t *) g_ptr_array_index (window.entries, i))->channel == current)
            table_set_current (window.table, ROW_FIRST + (int) i);
    widget_select (WIDGET (window.table));

    (void) dlg_run (window.dialog);
    widget_destroy (WIDGET (window.dialog));
    g_clear_pointer (&window.entries, g_ptr_array_unref);
    g_clear_pointer (&window.name, g_free);
    g_clear_pointer (&window.sound, g_free);
    g_clear_pointer (&window.sound_name, g_free);
    g_clear_pointer (&window.own_name, g_free);
    return window.go_to;
}
