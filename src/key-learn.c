/* turbomost: the keys a terminal sends in a way of its own. GPL-3.0-or-later, see COPYING.

   The dialog is the one of bluerig, src/key_learn.c. */

#include <config.h>

#include <string.h>

#include "lib/global.h"
#include "lib/fileloc.h"
#include "lib/mcconfig.h"
#include "lib/strutil.h"
#include "lib/terminal.h"
#include "lib/tty/key.h"
#include "lib/tty/mouse.h"
#include "lib/tty/tty.h"
#include "lib/util.h"
#include "lib/widget.h"

#include "key-learn.h"

#define DLG_WIDTH   76
#define DLG_HEIGHT  17
#define GRID_COLS   4
#define CELL_WIDTH  18
#define BUTTON_COLS 7
#define SEQ_COLS    8
#define KEY_BASE    (B_USER + 200)
#define SECTION     "keys"
#define WAIT_MS     5000  // for the terminal to send a key

typedef struct
{
    const char *display;
    const char *name;
    const char *section;  // the first key of a section has its title
} key_item_t;

static const key_item_t items[] = {
    { "F1", "f1", N_ ("Function keys") },
    { "F2", "f2", NULL },
    { "F3", "f3", NULL },
    { "F4", "f4", NULL },
    { "F5", "f5", NULL },
    { "F6", "f6", NULL },
    { "F7", "f7", NULL },
    { "F8", "f8", NULL },
    { "F9", "f9", NULL },
    { "F10", "f10", NULL },
    { "F11", "f11", NULL },
    { "F12", "f12", NULL },
    { "Left", "left", N_ ("Arrows / Navigation") },
    { "Right", "right", NULL },
    { "Up", "up", NULL },
    { "Down", "down", NULL },
    { "Home", "home", NULL },
    { "End", "end", NULL },
    { "PgUp", "pgup", NULL },
    { "PgDn", "pgdn", NULL },
    { "Ins", "insert", NULL },
    { "Del", "delete", NULL },
    { "Tab", "tab", N_ ("Special") },
    { "BkSpc", "backspace", NULL },
};

typedef struct
{
    WCheck *ctrl, *alt, *shift;
    Widget *buttons[G_N_ELEMENTS (items)];
    WLabel *labels[G_N_ELEMENTS (items)];
    mc_config_t *saved;   // the file of this terminal
    GHashTable *changes;  // the name of a key -> its sequence, "" for one to be removed
} key_learn_t;

// A button has no data of its own for its callback.
static key_learn_t *learn = NULL;

/* --------------------------------------------------------------------------------------------- */

static char *
key_file_path (void)
{
    const char *term = g_getenv ("TERM");
    g_autofree char *name = g_strdup (term != NULL && *term != '\0' ? term : "unknown");

    return g_build_filename (mc_config_get_path (), "term", g_strdelimit (name, "/", '_'),
                             (char *) NULL);
}

/* --------------------------------------------------------------------------------------------- */

static int
key_modifiers (void)
{
    return (learn->ctrl->state ? KEY_M_CTRL : 0) | (learn->alt->state ? KEY_M_ALT : 0)
        | (learn->shift->state ? KEY_M_SHIFT : 0);
}

/* --------------------------------------------------------------------------------------------- */

/* The sequence of a key, as it is written: the one just learned, the one of the file, or the one
   the library knows */
static char *
key_sequence (const char *name)
{
    const char *changed = g_hash_table_lookup (learn->changes, name);
    char *saved;

    if (changed != NULL)
        return *changed != '\0' ? g_strdup (changed) : NULL;
    saved = mc_config_get_string_raw (learn->saved, SECTION, name, NULL);
    if (saved != NULL)
        return saved;
    return tty_key_lookup_sequence (tty_keyname_to_keycode (name, NULL));
}

/* --------------------------------------------------------------------------------------------- */

static void
key_show_all (void)
{
    for (guint i = 0; i < G_N_ELEMENTS (items); i++)
    {
        g_autofree char *name = tty_build_key_name (items[i].name, key_modifiers ());
        g_autofree char *sequence = key_sequence (name);
        char text[SEQ_COLS + 1];

        g_strlcpy (text, sequence != NULL ? sequence : "--", sizeof (text));
        label_set_text (learn->labels[i], text);
    }
}

/* --------------------------------------------------------------------------------------------- */

/* With Caps Lock or Num Lock on, the keyboard protocol of kitty adds it to the modifiers of a key:
   ESC [ 1 ; 134 D is Ctrl-Shift-Left with Num Lock. The key is the same without it. */
static char *
key_without_locks (const char *raw)
{
    const guint locks = TTY_KITTY_MOD_CAPS_LOCK | TTY_KITTY_MOD_NUM_LOCK;
    const size_t len = strlen (raw);
    tty_key_event_t event;
    const char *semicolon;
    char *rest;
    guint64 mods;

    // The records of Windows Terminal, which end with _, are something else.
    if (raw[len - 1] == '_' || !tty_kitty_seq_event (raw, (int) len, &event)
        || (event.mods & locks) == 0)
        return g_strdup (raw);
    semicolon = strchr (raw, ';');
    if (semicolon == NULL)
        return g_strdup (raw);
    mods = g_ascii_strtoull (semicolon + 1, &rest, 10);
    if (mods == 0)
        return g_strdup (raw);
    mods = ((mods - 1) & ~(guint64) locks) + 1;
    if (mods == 1 && rest[1] == '\0')
    {
        // No modifiers are left: ESC [ 1 ; 129 D is ESC [ D, ESC [ 24 ; 129 ~ is ESC [ 24 ~
        if (strncmp (raw, ESC_STR "[1;", 4) == 0 && g_ascii_isupper (*rest))
            return g_strconcat (ESC_STR "[", rest, (char *) NULL);
        return g_strdup_printf ("%.*s%s", (int) (semicolon - raw), raw, rest);
    }
    return g_strdup_printf ("%.*s;%u%s", (int) (semicolon - raw), raw, (guint) mods, rest);
}

/* --------------------------------------------------------------------------------------------- */

/* A letter, Enter or Ctrl-A taken for F1 could not be typed any more. */
static gboolean
key_is_text (const key_item_t *item, const char *raw)
{
    const int code = tty_decode_key_seq (raw, (int) strlen (raw));
    const int plain = code & ~KEY_M_MASK;

    if (strcmp (item->name, "tab") == 0 && plain == '\t')
        return FALSE;
    if (strcmp (item->name, "backspace") == 0
        && (plain == '\b' || plain == 0x7F || plain == KEY_BACKSPACE))
        return FALSE;
    return raw[0] != ESC_CHAR || raw[1] == '\0' || raw[2] == '\0' || (code > 0 && plain < 256);
}

/* --------------------------------------------------------------------------------------------- */

/* FALSE if the sequence is another key's and the user leaves it there */
static gboolean
key_take_from_other (int code, const char *raw, const char *sequence, const char *display)
{
    const int other = tty_match_seq_to_keycode (raw, (int) strlen (raw));
    g_autofree char *other_name = NULL;
    g_autofree char *text = NULL;

    if (other <= 0 || tty_normalize_keycode (other) == tty_normalize_keycode (code))
        return TRUE;
    other_name = tty_keycode_to_keyname (other);
    text = g_strdup_printf (_ ("Sequence %s is already assigned to %s.\nReassign to %s?"), sequence,
                            other_name != NULL ? other_name : "?", display);
    if (query_dialog (_ ("Conflict"), text, D_NORMAL, 2, _ ("&Yes"), _ ("&No")) != 0)
        return FALSE;

    for (guint i = 0; i < G_N_ELEMENTS (items); i++)
    {
        char *name = tty_build_key_name (items[i].name, other & KEY_M_MASK);

        if (tty_normalize_keycode (tty_keyname_to_keycode (name, NULL))
            == tty_normalize_keycode (other))
            g_hash_table_replace (learn->changes, name, g_strdup (""));
        else
            g_free (name);
    }
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

static int
key_button_callback (WButton *button, int action)
{
    const key_item_t *item = &items[action - KEY_BASE];
    g_autofree char *display = tty_build_key_name (item->display, key_modifiers ());
    g_autofree char *name = tty_build_key_name (item->name, key_modifiers ());
    const int code = tty_keyname_to_keycode (name, NULL);
    g_autofree char *sequence = NULL;
    g_autofree char *raw = NULL;
    WDialog *wait;

    (void) button;

    wait = create_message (D_NORMAL, _ ("Learn key"), _ ("Press %s and wait...\nEsc cancels."),
                           display);
    mc_refresh ();
    disable_mouse ();
    sequence = learn_key_wait (WAIT_MS);
    enable_mouse ();
    dlg_run_done (wait);
    widget_destroy (WIDGET (wait));

    if (sequence == NULL)
    {
        message (D_NORMAL, _ ("Learn key"),
                 _ ("The terminal sent nothing for %s.\n"
                    "It may keep this key for itself: look at the shortcuts in its settings."),
                 display);
        return 0;
    }

    {
        g_autofree char *sent = convert_controls (sequence);

        raw = *sent != '\0' ? key_without_locks (sent) : g_strdup (sent);
        if (strcmp (raw, sent) != 0)
        {
            // shown and saved without the locks too
            g_free (sequence);
            sequence = g_strconcat ("\\e", raw + 1, (char *) NULL);
        }
    }
    // With the keyboard protocol of kitty Esc is a longer sequence.
    if (strcmp (raw, ESC_STR) == 0 || strcmp (raw, ESC_STR ESC_STR) == 0
        || tty_decode_key_seq (raw, (int) strlen (raw)) == ESC_CHAR)
        return 0;

    if (code <= 0 || key_is_text (item, raw))
        message (D_NORMAL, _ ("Warning"), _ ("Cannot accept this key.\nYou pressed: %s"), sequence);
    else if (key_take_from_other (code, raw, sequence, display))
    {
        if (define_sequence (code, raw, MCKEY_NOACTION))
            g_hash_table_replace (learn->changes, g_steal_pointer (&name),
                                  g_steal_pointer (&sequence));
        else
            message (D_NORMAL, _ ("Warning"), _ ("Cannot accept this key.\nYou pressed: %s"),
                     sequence);
        key_show_all ();
    }
    return 0;  // the dialog stays
}

/* --------------------------------------------------------------------------------------------- */

static void
key_save (void)
{
    g_autofree char *path = key_file_path ();
    g_autofree char *dir = g_path_get_dirname (path);
    g_autoptr (GError) error = NULL;
    GHashTableIter iter;
    gpointer name, sequence;

    if (g_hash_table_size (learn->changes) == 0)
        return;
    g_hash_table_iter_init (&iter, learn->changes);
    while (g_hash_table_iter_next (&iter, &name, &sequence))
        if (*(const char *) sequence != '\0')
            mc_config_set_string_raw (learn->saved, SECTION, name, sequence);
        else
            (void) mc_config_del_key (learn->saved, SECTION, name);

    if (g_mkdir_with_parents (dir, 0700) != 0 || !mc_config_save_file (learn->saved, &error))
        message (D_ERROR, MSG_ERROR, "%s", _ ("Could not save the keys."));
}

/* --------------------------------------------------------------------------------------------- */

static cb_ret_t
key_dialog_callback (Widget *w, Widget *sender, widget_msg_t msg, int parm, void *data)
{
    if (msg == MSG_KEY && parm == KEY_DC)
    {
        for (guint i = 0; i < G_N_ELEMENTS (items); i++)
            if (learn->buttons[i] == WIDGET (GROUP (w)->current->data))
            {
                g_hash_table_replace (learn->changes,
                                      tty_build_key_name (items[i].name, key_modifiers ()),
                                      g_strdup (""));
                key_show_all ();
                return MSG_HANDLED;
            }
        return MSG_NOT_HANDLED;
    }
    if (msg == MSG_NOTIFY
        && (sender == WIDGET (learn->ctrl) || sender == WIDGET (learn->alt)
            || sender == WIDGET (learn->shift)))
    {
        key_show_all ();
        return MSG_HANDLED;
    }
    return dlg_default_callback (w, sender, msg, parm, data);
}

/* --------------------------------------------------------------------------------------------- */

void
key_learn_run (void)
{
    const gboolean esc_mode = old_esc_mode;
    const char *term = g_getenv ("TERM");
    g_autofree char *title =
        g_strdup_printf (_ ("Learn keys [%s]"), term != NULL ? term : "unknown");
    g_autofree char *path = key_file_path ();
    const char *save = _ ("&Save"), *close = _ ("&Close");
    const int save_cols = str_term_width1 (save) + 5, close_cols = str_term_width1 (close) + 3;
    key_learn_t state = { 0 };
    WDialog *dialog;
    WGroup *g;
    int y = 2, col = 0, x;

    learn = &state;
    state.saved = mc_config_init (path, FALSE);
    state.changes = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
    old_esc_mode = FALSE;

    dialog = dlg_create (TRUE, 0, 0, DLG_HEIGHT, DLG_WIDTH, WPOS_CENTER, FALSE, dialog_colors,
                         key_dialog_callback, NULL, NULL, title);
    g = GROUP (dialog);
    state.ctrl = check_new (y, 3, FALSE, _ ("&Ctrl"));
    state.alt = check_new (y, 16, FALSE, _ ("&Alt"));
    state.shift = check_new (y, 28, FALSE, _ ("S&hift"));
    group_add_widget (g, state.ctrl);
    group_add_widget (g, state.alt);
    group_add_widget (g, state.shift);

    for (guint i = 0; i < G_N_ELEMENTS (items); i++)
    {
        char text[BUTTON_COLS + 1];

        if (items[i].section != NULL)
        {
            g_autofree char *section = g_strdup_printf (" %s ", _ (items[i].section));
            WHLine *line = hline_new (++y, -1, -1);

            hline_set_text (line, section);
            group_add_widget (g, line);
            y++;
            col = 0;
        }
        else if (col == GRID_COLS)
        {
            y++;
            col = 0;
        }
        x = 3 + col++ * CELL_WIDTH;
        g_snprintf (text, sizeof (text), "%-5s", items[i].display);
        state.buttons[i] = WIDGET (button_new (y, x, KEY_BASE + (int) i, NARROW_BUTTON, text,
                                               key_button_callback));
        state.labels[i] = label_new (y, x + BUTTON_COLS + 1, "--");
        group_add_widget (g, state.buttons[i]);
        group_add_widget (g, state.labels[i]);
    }

    group_add_widget (g, hline_new (++y, -1, -1));
    x = (DLG_WIDTH - save_cols - close_cols - 2) / 2;
    group_add_widget (g, button_new (++y, x, B_ENTER, DEFPUSH_BUTTON, save, NULL));
    group_add_widget (g, button_new (y, x + save_cols + 2, B_CANCEL, NORMAL_BUTTON, close, NULL));
    key_show_all ();

    if (dlg_run (dialog) == B_ENTER)
        key_save ();

    widget_destroy (WIDGET (dialog));
    old_esc_mode = esc_mode;
    g_hash_table_destroy (state.changes);
    mc_config_deinit (state.saved);
    learn = NULL;
}

/* --------------------------------------------------------------------------------------------- */

void
key_learn_load (void)
{
    g_autofree char *path = key_file_path ();
    mc_config_t *config = mc_config_init (path, TRUE);
    g_auto (GStrv) names = mc_config_get_keys (config, SECTION, NULL);

    for (char **name = names; name != NULL && *name != NULL; name++)
    {
        g_autofree char *sequence = mc_config_get_string_raw (config, SECTION, *name, NULL);
        const int code = tty_normalize_keycode (tty_keyname_to_keycode (*name, NULL));

        if (code > 0 && sequence != NULL && *sequence != '\0')
        {
            g_autofree char *raw = convert_controls (sequence);

            (void) define_sequence (code, raw, MCKEY_NOACTION);
        }
    }
    mc_config_deinit (config);
}
