/* turbomost: files to be sent and files received. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <gio/gio.h>
#include <glib/gstdio.h>
#include <string.h>
#include <sys/stat.h>

#include "lib/global.h"
#include "lib/mcconfig.h"

#include "attachment.h"

#define ATTACHMENT_MAX_BYTES  (50 * 1024 * 1024)
#define ATTACHMENT_NAME_MAX   150
#define ATTACHMENT_SNIFF      4096
#define ATTACHMENT_CACHE_DAYS 7

/* --------------------------------------------------------------------------------------------- */

post_file_t *
attachment_read (const char *path, GError **error)
{
    g_autofree char *name = g_path_get_basename (path);
    g_autofree char *utf8 = g_filename_display_name (name);
    post_file_t *file;
    GStatBuf st;
    char *data;
    gsize len;

    if (g_stat (path, &st) != 0 || !S_ISREG (st.st_mode))
    {
        g_set_error (error, G_IO_ERROR, G_IO_ERROR_NOT_REGULAR_FILE, _ ("%s is not a file."), utf8);
        return NULL;
    }
    if (st.st_size > ATTACHMENT_MAX_BYTES)
    {
        g_set_error (error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, _ ("%s is larger than 50 MB."), utf8);
        return NULL;
    }
    if (!g_file_get_contents (path, &data, &len, error))
        return NULL;

    file = post_file_new (NULL, utf8, (gint64) len);
    file->data = g_bytes_new_take (data, len);
    return file;
}

/* --------------------------------------------------------------------------------------------- */

/* The output of a clipboard command; NULL if it fails. Without a target, the list of them. */
static GBytes *
attachment_clipboard (const char *target)
{
    const gboolean wayland = g_getenv ("WAYLAND_DISPLAY") != NULL;
    g_autoptr (GSubprocess) process = NULL;
    g_autoptr (GBytes) output = NULL;
    // The program that owns the clipboard may not answer.
    const char *xclip[] = { "timeout", "3", "xclip", "-selection", "clipboard", "-o", "-t",
                            target != NULL ? target : "TARGETS", NULL };
    const char *wl_paste[] = { "timeout", "3", "wl-paste", target != NULL ? "--no-newline" : "--list-types",
                               target != NULL ? "--type" : NULL, target, NULL };

    process = g_subprocess_newv (wayland ? wl_paste : xclip,
                                 G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE,
                                 NULL);
    if (process == NULL || !g_subprocess_communicate (process, NULL, NULL, &output, NULL, NULL)
        || !g_subprocess_get_successful (process) || g_bytes_get_size (output) == 0)
        return NULL;
    return g_steal_pointer (&output);
}

/* --------------------------------------------------------------------------------------------- */

static char *
attachment_clipboard_text (const char *target)
{
    g_autoptr (GBytes) bytes = attachment_clipboard (target);
    g_autofree char *raw = NULL;
    gsize len;

    if (bytes == NULL)
        return NULL;
    raw = g_strndup (g_bytes_get_data (bytes, &len), g_bytes_get_size (bytes));
    return g_utf8_make_valid (raw, -1);
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
attachment_paste_uris (GPtrArray *files, GError **error)
{
    g_autofree char *list = attachment_clipboard_text ("text/uri-list");
    g_auto (GStrv) uris = list != NULL ? g_uri_list_extract_uris (list) : NULL;
    gboolean found = FALSE;

    for (char **uri = uris; uri != NULL && *uri != NULL; uri++)
    {
        g_autofree char *path = g_filename_from_uri (*uri, NULL, NULL);
        post_file_t *file;

        if (path == NULL)
            continue;
        found = TRUE;
        if (*error == NULL && (file = attachment_read (path, error)) != NULL)
            g_ptr_array_add (files, file);
    }
    return found;
}

/* --------------------------------------------------------------------------------------------- */

clipboard_kind_t
attachment_paste (char **text, GPtrArray *files, GError **error)
{
    static const char *const texts[] = { "UTF8_STRING", "text/plain;charset=utf-8", "text/plain" };
    static const char *const pictures[][2] = { { "image/png", "png" }, { "image/jpeg", "jpg" } };
    g_autofree char *list = attachment_clipboard_text (NULL);
    g_auto (GStrv) targets = list != NULL ? g_strsplit_set (list, "\r\n", -1) : NULL;

    if (targets == NULL)
        return CLIPBOARD_NOTHING;
    if (g_strv_contains ((const char *const *) targets, "text/uri-list")
        && attachment_paste_uris (files, error))
        return CLIPBOARD_FILES;

    // A spreadsheet offers its cells as a picture too.
    for (guint i = 0; i < G_N_ELEMENTS (texts); i++)
        if (g_strv_contains ((const char *const *) targets, texts[i])
            && (*text = attachment_clipboard_text (texts[i])) != NULL)
            return CLIPBOARD_TEXT;

    for (guint i = 0; i < G_N_ELEMENTS (pictures); i++)
        if (g_strv_contains ((const char *const *) targets, pictures[i][0]))
        {
            g_autoptr (GBytes) bytes = attachment_clipboard (pictures[i][0]);
            g_autoptr (GDateTime) now = g_date_time_new_now_local ();
            g_autofree char *stem = g_date_time_format (now, "screenshot-%Y%m%d-%H%M%S");
            g_autofree char *name = g_strdup_printf ("%s.%s", stem, pictures[i][1]);
            post_file_t *file;

            if (bytes == NULL)
                continue;
            if (g_bytes_get_size (bytes) > ATTACHMENT_MAX_BYTES)
            {
                g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_NO_SPACE,
                                     _ ("The picture is larger than 50 MB."));
                return CLIPBOARD_FILES;
            }
            file = post_file_new (NULL, name, (gint64) g_bytes_get_size (bytes));
            file->data = g_steal_pointer (&bytes);
            g_ptr_array_add (files, file);
            return CLIPBOARD_FILES;
        }
    return CLIPBOARD_NOTHING;
}

/* --------------------------------------------------------------------------------------------- */

/* Types that no program runs. An SVG or an HTML file has scripts. */
static gboolean
attachment_type_viewable (const char *type)
{
    g_autofree char *mime = g_content_type_get_mime_type (type);

    if (mime == NULL || g_str_has_prefix (mime, "image/svg"))
        return FALSE;
    return g_str_has_prefix (mime, "image/") || g_str_has_prefix (mime, "video/")
        || g_str_has_prefix (mime, "audio/") || strcmp (mime, "application/pdf") == 0
        || strcmp (mime, "text/plain") == 0;
}

/* --------------------------------------------------------------------------------------------- */

gboolean
attachment_viewable_name (const char *name)
{
    g_autofree char *type = g_content_type_guess (name, NULL, 0, NULL);

    return attachment_type_viewable (type);
}

/* --------------------------------------------------------------------------------------------- */

gboolean
attachment_viewable_file (const char *path)
{
    guchar head[ATTACHMENT_SNIFF];
    g_autofree char *name = g_path_get_basename (path);
    g_autofree char *type = NULL;
    FILE *stream = g_fopen (path, "rb");
    gsize len;

    if (stream == NULL)
        return FALSE;
    len = fread (head, 1, sizeof (head), stream);
    fclose (stream);
    type = g_content_type_guess (NULL, head, len, NULL);
    return len != 0 && attachment_viewable_name (name) && attachment_type_viewable (type);
}

/* --------------------------------------------------------------------------------------------- */

gboolean
attachment_is_picture (const char *path)
{
    g_autofree char *name = g_path_get_basename (path);
    g_autofree char *type = g_content_type_guess (name, NULL, 0, NULL);
    g_autofree char *mime = g_content_type_get_mime_type (type);

    return mime != NULL && g_str_has_prefix (mime, "image/");
}

/* --------------------------------------------------------------------------------------------- */

/* The name comes from another user: it must not lead out of the directory. */
static char *
attachment_safe_name (const char *name)
{
    g_autofree char *label = model_label (name);
    char *safe = g_strdelimit (g_strdup (label), "/\\", '_');

    while (*safe == '.' || *safe == '-' || *safe == ' ')
        memmove (safe, safe + 1, strlen (safe));
    if (strlen (safe) > ATTACHMENT_NAME_MAX)
    {
        // The end keeps the extension.
        char *tail = g_utf8_find_next_char (safe + strlen (safe) - ATTACHMENT_NAME_MAX, NULL);
        char *cut = g_utf8_make_valid (tail, -1);

        g_free (safe);
        safe = cut;
    }
    if (*safe == '\0')
    {
        g_free (safe);
        safe = g_strdup ("file");
    }
    return safe;
}

/* --------------------------------------------------------------------------------------------- */

static char *
attachment_cache_dir (void)
{
    return g_build_filename (mc_config_get_cache_path (), "files", (char *) NULL);
}

/* --------------------------------------------------------------------------------------------- */

char *
attachment_cache_path (const post_file_t *file)
{
    g_autofree char *cache = attachment_cache_dir ();
    g_autofree char *name = attachment_safe_name (file->name);
    g_autofree char *dir = NULL;

    if (file->id == NULL || *file->id == '\0')
        return NULL;
    for (const char *p = file->id; *p != '\0'; p++)
        if (!g_ascii_isalnum (*p))
            return NULL;

    dir = g_build_filename (cache, file->id, (char *) NULL);
    if (g_mkdir_with_parents (dir, 0700) != 0)
        return NULL;
    return g_build_filename (dir, name, (char *) NULL);
}

/* --------------------------------------------------------------------------------------------- */

char *
attachment_download_path (const post_file_t *file)
{
    const char *dir = g_get_user_special_dir (G_USER_DIRECTORY_DOWNLOAD);
    g_autofree char *name = attachment_safe_name (file->name);
    const char *extension = strrchr (name, '.');
    const int stem = (int) (extension != NULL ? (gsize) (extension - name) : strlen (name));

    if (dir == NULL || !g_file_test (dir, G_FILE_TEST_IS_DIR))
        dir = g_get_home_dir ();
    for (int i = 0;; i++)
    {
        g_autofree char *number = i == 0 ? g_strdup ("") : g_strdup_printf (" (%d)", i);
        g_autofree char *full = g_strdup_printf ("%.*s%s%s", stem, name, number, name + stem);
        char *path = g_build_filename (dir, full, (char *) NULL);

        if (i == 1000 || !g_file_test (path, G_FILE_TEST_EXISTS | G_FILE_TEST_IS_SYMLINK))
            return path;
        g_free (path);
    }
}

/* --------------------------------------------------------------------------------------------- */

void
attachment_clean_cache (void)
{
    g_autofree char *cache = attachment_cache_dir ();
    g_autoptr (GDir) dir = g_dir_open (cache, 0, NULL);
    const gint64 oldest = g_get_real_time () / G_USEC_PER_SEC - ATTACHMENT_CACHE_DAYS * 24 * 60 * 60;
    const char *id;

    while (dir != NULL && (id = g_dir_read_name (dir)) != NULL)
    {
        g_autofree char *path = g_build_filename (cache, id, (char *) NULL);
        g_autoptr (GDir) inner = NULL;
        const char *name;
        GStatBuf st;

        if (g_lstat (path, &st) != 0 || !S_ISDIR (st.st_mode) || st.st_mtime >= oldest)
            continue;
        inner = g_dir_open (path, 0, NULL);
        while (inner != NULL && (name = g_dir_read_name (inner)) != NULL)
        {
            g_autofree char *file = g_build_filename (path, name, (char *) NULL);

            (void) g_unlink (file);
        }
        (void) g_rmdir (path);
    }
}
