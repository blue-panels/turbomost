/* turbomost: the choice of a sound. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <signal.h>
#include <string.h>
#include <sys/wait.h>

#include "lib/global.h"
#include "lib/strutil.h"
#include "lib/tty/tty.h"
#include "lib/widget.h"
#include "lib/widget/filechooser.h"

#include "sound-picker.h"
#include "sound.h"

#define SOUND_DEPTH 3  // of the directories of a theme

typedef struct
{
    WListbox *list;
    GPtrArray *sounds;  // of the lines, NULL for another file
    const char *usual;
    GPid playing;
} sound_picker_t;

/* --------------------------------------------------------------------------------------------- */

static gboolean
sound_is_file (const char *name)
{
    static const char *const suffixes[] = { ".oga", ".ogg", ".wav" };

    for (guint i = 0; i < G_N_ELEMENTS (suffixes); i++)
    {
        const gsize len = strlen (name), end = strlen (suffixes[i]);

        if (len > end && g_ascii_strcasecmp (name + len - end, suffixes[i]) == 0)
            return TRUE;
    }
    return FALSE;
}

/* --------------------------------------------------------------------------------------------- */

static void
sound_collect (const char *dir, int depth, GPtrArray *files)
{
    g_autoptr (GDir) handle = g_dir_open (dir, 0, NULL);
    const char *name;

    while (handle != NULL && (name = g_dir_read_name (handle)) != NULL)
    {
        g_autofree char *path = g_build_filename (dir, name, (char *) NULL);

        if (g_file_test (path, G_FILE_TEST_IS_DIR))
        {
            if (depth > 1)
                sound_collect (path, depth - 1, files);
        }
        else if (sound_is_file (name))
            g_ptr_array_add (files, g_steal_pointer (&path));
    }
}

/* --------------------------------------------------------------------------------------------- */

static gint
sound_compare (gconstpointer a, gconstpointer b)
{
    return strcmp (*(const char *const *) a, *(const char *const *) b);
}

/* --------------------------------------------------------------------------------------------- */

char *
sound_label (const char *sound)
{
    g_autofree char *name = NULL;

    if (*sound == '\0')
        return g_strdup (_ ("Usual"));
    if (strcmp (sound, SOUND_NONE) == 0)
        return g_strdup (_ ("No sound"));
    name = g_filename_display_basename (sound);
    if (strrchr (name, '.') != NULL)
        *strrchr (name, '.') = '\0';
    return g_steal_pointer (&name);
}

/* --------------------------------------------------------------------------------------------- */

static void
sound_stop (sound_picker_t *picker)
{
    if (picker->playing == 0)
        return;
    (void) kill (picker->playing, SIGTERM);
    (void) waitpid (picker->playing, NULL, 0);
    picker->playing = 0;
}

/* --------------------------------------------------------------------------------------------- */

static cb_ret_t
sound_callback (Widget *w, Widget *sender, widget_msg_t msg, int parm, void *data)
{
    sound_picker_t *picker = DIALOG (w)->data.p;

    // The sound under the cursor is heard.
    if (msg == MSG_NOTIFY && sender == WIDGET (picker->list) && parm != CK_Enter)
    {
        const char *sound = g_ptr_array_index (picker->sounds, picker->list->current);

        sound_stop (picker);
        if (sound != NULL && *sound == '\0')
            sound = picker->usual;
        if (sound == NULL || strcmp (sound, SOUND_NONE) == 0
            || !sound_play (sound, &picker->playing))
            picker->playing = 0;
        return MSG_HANDLED;
    }
    return dlg_default_callback (w, sender, msg, parm, data);
}

/* --------------------------------------------------------------------------------------------- */

static void
sound_add (sound_picker_t *picker, const char *sound, const char *label, const char *current)
{
    listbox_add_item (picker->list, LISTBOX_APPEND_AT_END, 0, label, NULL, FALSE);
    g_ptr_array_add (picker->sounds, g_strdup (sound));
    if (g_strcmp0 (sound, current) == 0)
        listbox_set_current (picker->list, (int) picker->sounds->len - 1);
}

/* --------------------------------------------------------------------------------------------- */

static char *
sound_choose_file (void)
{
    char *path = file_chooser_dialog (_ ("Sound"), g_get_home_dir (), "turbomost-sound",
                                      FILE_CHOOSER_OPEN, 0);

    if (path != NULL && !sound_is_file (path))
    {
        message (D_ERROR, _ ("Sound"), "%s", _ ("The sound must be an ogg, oga or wav file."));
        g_clear_pointer (&path, g_free);
    }
    return path;
}

/* --------------------------------------------------------------------------------------------- */

char *
sound_picker_run (const char *current, const char *label, const char *usual)
{
    g_autoptr (GPtrArray) files = g_ptr_array_new_with_free_func (g_free);
    g_autoptr (GPtrArray) sounds = g_ptr_array_new_with_free_func (g_free);
    g_autofree char *own = g_build_filename (g_get_user_data_dir (), "sounds", (char *) NULL);
    const int lines = LINES - 8;
    const int cols = MIN (COLS - 6, 44);
    sound_picker_t picker = { .sounds = sounds, .usual = usual };
    char *result = NULL;
    WDialog *dialog;

    if (lines < 3 || cols < 20)
        return NULL;
    sound_collect (own, SOUND_DEPTH, files);
    for (const char *const *dir = g_get_system_data_dirs (); *dir != NULL; dir++)
    {
        g_autofree char *path = g_build_filename (*dir, "sounds", (char *) NULL);

        sound_collect (path, SOUND_DEPTH, files);
    }
    g_ptr_array_sort (files, sound_compare);

    dialog = dlg_create (TRUE, 0, 0, lines + 2, cols + 2, WPOS_CENTER, TRUE, dialog_colors,
                         sound_callback, NULL, NULL, _ ("Sound"));
    dialog->data.p = &picker;
    picker.list = listbox_new (1, 1, lines, cols, FALSE, NULL);
    picker.list->quick_search = TRUE;
    picker.list->fuzzy_search = TRUE;
    sound_add (&picker, "", label, current);
    sound_add (&picker, SOUND_NONE, _ ("No sound"), current);
    sound_add (&picker, NULL, _ ("Another file..."), current);
    for (guint i = 0; i < files->len; i++)
    {
        const char *path = g_ptr_array_index (files, i);
        g_autofree char *name = sound_label (path);
        const char *theme = strstr (path, "/sounds/") + strlen ("/sounds/");
        const char *slash = strchr (theme, '/');
        g_autofree char *line = slash != NULL
            ? g_strdup_printf ("%s  (%.*s)", name, (int) (slash - theme), theme) : g_strdup (name);

        sound_add (&picker, path, line, current);
    }
    // A file from elsewhere
    if (*current != '\0' && strcmp (current, SOUND_NONE) != 0
        && !g_ptr_array_find_with_equal_func (files, current, g_str_equal, NULL))
    {
        g_autofree char *line = sound_label (current);

        sound_add (&picker, current, line, current);
    }
    group_add_widget_autopos (GROUP (dialog), picker.list, WPOS_KEEP_ALL, NULL);

    if (dlg_run (dialog) == B_ENTER)
        result = g_strdup (g_ptr_array_index (sounds, picker.list->current));
    else
        result = g_strdup (current);
    sound_stop (&picker);
    widget_destroy (WIDGET (dialog));
    return result != NULL ? result : sound_choose_file ();
}
