/* turbomost: what the composer may be completed with: @people, ~channels, :emoji: and /commands. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "src/chat/private.h"
#include "src/emoji-names.h"

#define HINTS_SHOWN 8  // rows of the list at most

typedef struct
{
    char *insert;  // what replaces the word typed, as "@login"
    char *label;   // what the list shows of it
    gboolean prefix; // the word begins it, and it goes before those that only have it
} hint_t;

static GPtrArray *hints = NULL;   // hint_t of the list shown
static int hint_word = 0;         // the characters of the word typed, the mark with them
static char *hint_closed = NULL;  // the text before the cursor when Esc closed the list
static char *hint_before = NULL;  // the text before the cursor the list was made for
static dlg_colors_t hint_colors;

/* --------------------------------------------------------------------------------------------- */

static void
hint_free (gpointer data)
{
    hint_t *hint = data;

    g_free (hint->insert);
    g_free (hint->label);
    g_free (hint);
}

/* --------------------------------------------------------------------------------------------- */

static lcback_ret_t chat_hints_clicked (WListbox *list);

/* --------------------------------------------------------------------------------------------- */

static const int *
chat_hints_colors (const Widget *w)
{
    (void) w;
    return hint_colors;
}

/* --------------------------------------------------------------------------------------------- */

void
chat_hints_new (WGroup *g)
{
    chat.hints = listbox_new (1, 1, 1, 1, FALSE, chat_hints_clicked);
    // The composer keeps the focus: the keys come to the list through it.
    widget_set_options (WIDGET (chat.hints), WOP_SELECTABLE, FALSE);
    WIDGET (chat.hints)->get_colors = chat_hints_colors;
    widget_set_visibility (WIDGET (chat.hints), FALSE);
    // With no bar: the list destroys its bar, which the dialog would destroy again.
    group_add_widget (g, chat.hints);
    hints = g_ptr_array_new_with_free_func (hint_free);
}

/* --------------------------------------------------------------------------------------------- */

void
chat_hints_done (void)
{
    g_clear_pointer (&hints, g_ptr_array_unref);
    g_clear_pointer (&hint_closed, g_free);
    g_clear_pointer (&hint_before, g_free);
}

/* --------------------------------------------------------------------------------------------- */

void
chat_hints_hide (void)
{
    g_clear_pointer (&hint_before, g_free);
    if (!widget_get_state (WIDGET (chat.hints), WST_VISIBLE))
        return;
    widget_set_visibility (WIDGET (chat.hints), FALSE);
    g_ptr_array_set_size (hints, 0);
    widget_draw (WIDGET (chat.dlg));
}

/* --------------------------------------------------------------------------------------------- */

/* Drawn again over the feed, which a message that comes draws over it */
void
chat_hints_redraw (void)
{
    if (widget_get_state (WIDGET (chat.hints), WST_VISIBLE))
        widget_draw (WIDGET (chat.hints));
}

/* --------------------------------------------------------------------------------------------- */

/* The hint chosen in place of the word typed, if the text is still the one the list was made for:
   a click elsewhere or a paste may have moved the cursor. FALSE if it was not put. */
static gboolean
chat_hints_apply (void)
{
    g_autofree char *before = textarea_get_before_point (chat.area);
    const int count = (int) hints->len;
    const hint_t *hint;
    g_autofree char *text = NULL;

    if (count == 0 || hint_before == NULL || strcmp (before, hint_before) != 0)
    {
        chat_hints_hide ();
        return FALSE;
    }
    hint = g_ptr_array_index (hints, CLAMP (chat.hints->current, 0, count - 1));
    text = g_strconcat (hint->insert, " ", (char *) NULL);
    textarea_replace_before_point (chat.area, hint_word, text);
    chat_hints_hide ();
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

/* A double click puts the hint; the list never closes the dialog. */
static lcback_ret_t
chat_hints_clicked (WListbox *list)
{
    (void) list;
    (void) chat_hints_apply ();
    widget_select (WIDGET (chat.area));
    return LISTBOX_CONT;
}

/* --------------------------------------------------------------------------------------------- */

/* Whether @word, lower case, begins @text or is in it: 2 and 1, 0 for neither */
static int
chat_hint_match (const char *text, const char *word)
{
    g_autofree char *folded = text != NULL ? g_utf8_casefold (text, -1) : NULL;

    if (folded == NULL)
        return 0;
    if (g_str_has_prefix (folded, word))
        return 2;
    return strstr (folded, word) != NULL ? 1 : 0;
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_hint_add (const char *insert, const char *label, int match)
{
    hint_t *hint;

    if (match == 0)
        return;
    hint = g_new0 (hint_t, 1);
    hint->insert = g_strdup (insert);
    hint->label = g_strdup (label);
    hint->prefix = match == 2;
    g_ptr_array_add (hints, hint);
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_hints_people (const char *word)
{
    static const struct
    {
        const char *name;
        const char *label;
    } all[] = {
        { "here", N_ ("those who are here") },
        { "channel", N_ ("everyone in the channel") },
        { "all", N_ ("everyone in the channel") },
    };
    const GPtrArray *members = chat.channel != NULL ? chat.channel->members : NULL;

    // The members come once they are asked for, and the list comes again with them.
    if (members == NULL && chat.session != NULL && chat.channel != NULL)
        mm_session_members (chat.session, chat.channel);
    for (guint i = 0; members != NULL && i < members->len; i++)
    {
        const member_t *member = g_ptr_array_index ((GPtrArray *) members, i);
        const char *shown = member->display != NULL ? member->display : member->full_name;
        g_autofree char *insert = g_strconcat ("@", member->name, (char *) NULL);
        g_autofree char *label = g_strdup_printf ("@%s  %s", member->name, shown);

        // By the handle, the name shown and the whole name with its nickname
        chat_hint_add (insert, label,
                       MAX (chat_hint_match (member->name, word),
                            MIN (1, MAX (chat_hint_match (shown, word), chat_hint_match (member->full_name, word)))));
    }
    for (gsize i = 0; i < G_N_ELEMENTS (all); i++)
    {
        g_autofree char *insert = g_strconcat ("@", all[i].name, (char *) NULL);
        g_autofree char *label = g_strdup_printf ("@%s  %s", all[i].name, _ (all[i].label));

        chat_hint_add (insert, label, chat_hint_match (all[i].name, word));
    }
    // The server finds those of the team who are not in the channel; they come after the members.
    if (chat.session != NULL && members != NULL)
    {
        const GPtrArray *outsiders = mm_session_outsiders (chat.session, chat.channel, word);

        for (guint i = 0; outsiders != NULL && i < outsiders->len; i++)
        {
            const member_t *person = g_ptr_array_index ((GPtrArray *) outsiders, i);
            const char *shown = person->display != NULL ? person->display : person->full_name;
            g_autofree char *insert = g_strconcat ("@", person->name, (char *) NULL);
            g_autofree char *label = g_strdup_printf ("@%s  %s  %s", person->name, shown, _ ("(not in channel)"));

            chat_hint_add (insert, label, 1);
        }
    }
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_hints_channels (const char *word)
{
    const GPtrArray *channels = chat.session != NULL ? mm_session_channels (chat.session) : chat.channels;

    for (guint i = 0; channels != NULL && i < channels->len; i++)
    {
        const channel_t *channel = g_ptr_array_index ((GPtrArray *) channels, i);
        g_autofree char *insert = NULL;
        g_autofree char *label = NULL;

        if (channel->handle == NULL || channel->type == 'D' || channel->type == 'G')
            continue;
        insert = g_strconcat ("~", channel->handle, (char *) NULL);
        label = g_strdup_printf ("~%s  %s", channel->handle, channel->name);
        chat_hint_add (insert, label,
                       MAX (chat_hint_match (channel->handle, word), MIN (1, chat_hint_match (channel->name, word))));
    }
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_hints_emoji (const char *word)
{
    const char *symbol;
    const char *name;

    for (gsize i = 0; (name = emoji_name_at (i, &symbol)) != NULL; i++)
    {
        g_autofree char *insert = g_strdup_printf (":%s:", name);
        g_autofree char *label = g_strdup_printf ("%s  :%s:", symbol, name);

        chat_hint_add (insert, label, chat_hint_match (name, word));
    }
    // Those of the server have no character here: the name alone, where the emoji would stand.
    {
        static const char *const demo[] = { "party_parrot", "shipit" };
        const GPtrArray *custom = chat.session != NULL ? mm_session_custom_emoji (chat.session) : NULL;
        const guint count = custom != NULL ? custom->len : chat.servers->len == 0 ? G_N_ELEMENTS (demo) : 0;

        for (guint i = 0; i < count; i++)
        {
            const char *custom_name = custom != NULL ? g_ptr_array_index ((GPtrArray *) custom, i) : demo[i];
            g_autofree char *insert = g_strdup_printf (":%s:", custom_name);
            g_autofree char *label = g_strdup_printf ("    :%s:", custom_name);

            chat_hint_add (insert, label, chat_hint_match (custom_name, word));
        }
    }
}

/* --------------------------------------------------------------------------------------------- */

/* The commands of the demo */
static const GPtrArray *
chat_demo_commands (void)
{
    static const command_t demo[] = {
        { (char *) "away", (char *) "Set your status away", (char *) "" },
        { (char *) "me", (char *) "Do an action", (char *) "[message]" },
        { (char *) "msg", (char *) "Send a direct message", (char *) "@[username] 'message'" },
    };

    if (chat.demo_commands == NULL)
    {
        chat.demo_commands = g_ptr_array_new ();
        for (gsize i = 0; i < G_N_ELEMENTS (demo); i++)
            g_ptr_array_add (chat.demo_commands, (gpointer) &demo[i]);
    }
    return chat.demo_commands;
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_hints_commands (const char *word)
{
    const GPtrArray *commands = chat.channel == NULL ? NULL
        : chat.session != NULL ? mm_session_commands (chat.session, chat.channel) : chat_demo_commands ();
    int width = 0;

    for (guint i = 0; commands != NULL && i < commands->len; i++)
    {
        const command_t *command = g_ptr_array_index ((GPtrArray *) commands, i);

        if (chat_hint_match (command->trigger, word) == 2)
            width = MAX (width, str_term_width1 (command->trigger));
    }
    width = MIN (width, 20);
    for (guint i = 0; commands != NULL && i < commands->len; i++)
    {
        const command_t *command = g_ptr_array_index ((GPtrArray *) commands, i);
        g_autofree char *insert = g_strconcat ("/", command->trigger, (char *) NULL);
        g_autofree char *label = g_strdup_printf ("/%s%*s  %s%s%s", command->trigger,
                                                  MAX (0, width - str_term_width1 (command->trigger)), "",
                                                  command->about, *command->about != '\0' ? "  " : "", command->hint);

        // By the beginning of the name alone, as it is typed
        chat_hint_add (insert, label, chat_hint_match (command->trigger, word) == 2 ? 2 : 0);
    }
}

/* --------------------------------------------------------------------------------------------- */

static gint
chat_hint_order (gconstpointer a, gconstpointer b)
{
    const hint_t *one = *(const hint_t *const *) a;
    const hint_t *other = *(const hint_t *const *) b;

    return (other->prefix ? 1 : 0) - (one->prefix ? 1 : 0);
}

/* --------------------------------------------------------------------------------------------- */

/* The list above the composer, as wide as its longest row */
static void
chat_hints_show (void)
{
    const WRect *area = &WIDGET (chat.area)->rect;
    const int rows = MIN ((int) hints->len, HINTS_SHOWN);
    int cols = 10;

    listbox_remove_list (chat.hints);
    for (guint i = 0; i < hints->len; i++)
    {
        const hint_t *hint = g_ptr_array_index (hints, i);

        cols = MAX (cols, str_term_width1 (hint->label) + 2);
        listbox_add_item (chat.hints, LISTBOX_APPEND_AT_END, 0, hint->label, NULL, FALSE);
    }
    // The bar of a longer list is the column after it: in the frame, over the bar of the feed
    cols = MIN (cols, area->cols - ((int) hints->len > rows ? 1 : 0));
    // Over the frame of the feed, which ends above the one of the composer
    widget_set_size (WIDGET (chat.hints), MAX (1, area->y - 2 - rows), area->x, rows, cols);
    listbox_set_current (chat.hints, 0);
    widget_set_visibility (WIDGET (chat.hints), TRUE);
    widget_draw (WIDGET (chat.dlg));
}

/* --------------------------------------------------------------------------------------------- */

void
chat_hints_update (void)
{
    g_autofree char *before = NULL;
    g_autofree char *word = NULL;
    const char *start;
    char mark;

    if (!widget_get_state (WIDGET (chat.area), WST_FOCUSED) || chat.showing_md)
    {
        chat_hints_hide ();
        return;
    }
    before = textarea_get_before_point (chat.area);
    // The same text keeps the list as it is, and the row chosen in it.
    if (hint_before != NULL && strcmp (before, hint_before) == 0)
        return;
    // Closed with Esc, the list comes again as the text changes.
    if (hint_closed != NULL && strcmp (before, hint_closed) == 0)
        return;
    g_clear_pointer (&hint_closed, g_free);
    // The word before the cursor, in any letters, and the mark it starts with, which starts a word
    // itself
    start = before + strlen (before);
    while (start > before)
    {
        const char *prev = g_utf8_find_prev_char (before, start);
        const gunichar c = prev != NULL ? g_utf8_get_char (prev) : 0;

        if (prev == NULL || !(g_unichar_isalnum (c) || strchr ("_.+-", (int) c) != NULL))
            break;
        start = prev;
    }
    mark = start > before ? start[-1] : '\0';
    // A command is at the beginning of the message.
    // +:emoji: at the beginning is a reaction, and is completed as one.
    if ((mark != '@' && mark != '~' && mark != ':' && (mark != '/' || start - 1 != before))
        || (start - 1 > before && !g_ascii_isspace (start[-2]) && start[-2] != '('
            && !(mark == ':' && start[-2] == '+' && start - 2 == before)))
    {
        chat_hints_hide ();
        return;
    }
    word = g_utf8_casefold (start, -1);
    // Two letters at least after a colon: one alone is the time of a day, 12:30.
    if (mark == ':' && strlen (word) < 2)
    {
        chat_hints_hide ();
        return;
    }
    g_ptr_array_set_size (hints, 0);
    if (mark == '@')
        chat_hints_people (word);
    else if (mark == '~')
        chat_hints_channels (word);
    else if (mark == '/')
        chat_hints_commands (word);
    else
        chat_hints_emoji (word);
    if (hints->len == 0)
    {
        chat_hints_hide ();
        return;
    }
    g_ptr_array_sort (hints, chat_hint_order);
    hint_word = (int) g_utf8_strlen (start, -1) + 1;
    g_free (hint_before);
    hint_before = g_strdup (before);
    chat_hints_show ();
}

/* --------------------------------------------------------------------------------------------- */

void
chat_hints_again (void)
{
    g_clear_pointer (&hint_before, g_free);
    chat_hints_update ();
}

/* --------------------------------------------------------------------------------------------- */

/* A key for the list while it is shown: TRUE if it took it */
gboolean
chat_hints_key (int key)
{
    const int count = (int) hints->len;

    if (!widget_get_state (WIDGET (chat.hints), WST_VISIBLE))
        return FALSE;
    if (key == KEY_UP || key == KEY_DOWN)
    {
        listbox_set_current (chat.hints, (chat.hints->current + (key == KEY_UP ? count - 1 : 1)) % count);
        widget_draw (WIDGET (chat.hints));
        return TRUE;
    }
    // A command typed whole is run and not completed.
    if (key != '\t' && (key == '\n' || key == '\r' || key == KEY_ENTER) && hint_before != NULL
        && *hint_before == '/' && count != 0
        && strcmp (((const hint_t *) g_ptr_array_index (hints, CLAMP (chat.hints->current, 0, count - 1)))->insert,
                   hint_before) == 0)
    {
        chat_hints_hide ();
        return FALSE;
    }
    if (key == '\t' || key == '\n' || key == '\r' || key == KEY_ENTER)
        return chat_hints_apply ();
    if (key == ESC_CHAR)
    {
        g_free (hint_closed);
        hint_closed = textarea_get_before_point (chat.area);
        chat_hints_hide ();
        return TRUE;
    }
    return FALSE;
}

/* --------------------------------------------------------------------------------------------- */

void
chat_hints_load_colors (void)
{
    hint_colors[DLG_COLOR_NORMAL] = MENU_ENTRY_COLOR;
    hint_colors[DLG_COLOR_FOCUS] = MENU_SELECTED_COLOR;
    hint_colors[DLG_COLOR_HOT_NORMAL] = MENU_HOT_COLOR;
    hint_colors[DLG_COLOR_HOT_FOCUS] = MENU_HOTSEL_COLOR;
    hint_colors[DLG_COLOR_SELECTED_NORMAL] = MENU_SELECTED_COLOR;
    hint_colors[DLG_COLOR_SELECTED_FOCUS] = MENU_SELECTED_COLOR;
    hint_colors[DLG_COLOR_FRAME] = MENU_ENTRY_COLOR;
    hint_colors[DLG_COLOR_TITLE] = MENU_ENTRY_COLOR;
}
