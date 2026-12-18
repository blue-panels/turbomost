/* turbomost: a Mattermost client on the widgets of bluerig.  GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lib/global.h"
#include "lib/event.h"
#include "lib/mcconfig.h"
#include "lib/skin.h"
#include "lib/strutil.h"
#include "lib/tty/key.h"
#include "lib/tty/mouse.h"
#include "lib/tty/tty.h"
#include "lib/util.h"
#include "lib/widget.h"

#include "chat/chat.h"
#include "clipboard.h"
#include "key-learn.h"
#include "keymap.h"
#include "login.h"
#include "ctl.h"
#include "scheduled-send.h"

int
main (int argc, char **argv)
{
    const gboolean login = argc == 2 && strcmp (argv[1], "--login") == 0;
    const gboolean login_oauth = argc == 2 && strcmp (argv[1], "--login-oauth") == 0;
    const gboolean login_token = argc == 2 && strcmp (argv[1], "--login-token") == 0;
    const gboolean password = argc == 2 && strcmp (argv[1], "--login-password") == 0;
    const gboolean send_scheduled = argc == 2 && strcmp (argv[1], "--send-scheduled") == 0;
    const gboolean ctl = argc >= 2 && strcmp (argv[1], "ctl") == 0;
    GError *error = NULL;
    const char *datadir = g_getenv ("TURBOMOST_DATADIR");

    if (argc == 2 && strcmp (argv[1], "--version") == 0)
    {
        printf ("turbomost %s\n", mc_global.mc_version);
        return EXIT_SUCCESS;
    }
    if (argc == 2 && strcmp (argv[1], "--help") == 0)
    {
        puts ("Usage: turbomost [--login | --login-oauth | --login-token | --login-password | --send-scheduled | --version | ctl ...]");
        return EXIT_SUCCESS;
    }
    if (argc != 1 && !login && !login_oauth && !login_token && !password && !send_scheduled && !ctl)
    {
        fputs ("Usage: turbomost [--login | --login-oauth | --login-token | --login-password | --send-scheduled | --version | ctl ...]\n", stderr);
        return EXIT_FAILURE;
    }

    (void) setlocale (LC_ALL, "");
    str_init_strings (NULL);
    mc_config_init_config_paths (&error);
    if (error != NULL)
        goto fail;
    {
        char *ini = mc_config_get_full_path ("ini");

        mc_global.main_config = mc_config_init (ini, FALSE);
        g_free (ini);
    }
    // From a timer or the command line, with no terminal
    if (send_scheduled || ctl)
    {
        const int code = ctl ? ctl_main (argc - 1, argv + 1) : scheduled_send_main ();

        mc_config_deinit (mc_global.main_config);
        mc_config_deinit_config_paths ();
        str_uninit_strings ();
        return code;
    }
    if (login || login_oauth)
    {
        const gboolean ok = login_console (login_oauth, &error);

        mc_config_deinit (mc_global.main_config);
        mc_config_deinit_config_paths ();
        str_uninit_strings ();
        if (!ok)
            goto fail;
        return EXIT_SUCCESS;
    }

    mc_shell_init ();
    mc_global.sysconfig_dir = g_strdup (datadir != NULL ? datadir : SYSCONFDIR);
    mc_global.share_data_dir = g_strdup (DATADIR);
    mc_global.utf8_display = str_isutf8 (str_detect_termencoding ());
    if (!mc_global.utf8_display)
    {
        fputs ("turbomost needs a UTF-8 locale\n", stderr);
        return EXIT_FAILURE;
    }
    mc_global.tty.xterm_flag = tty_check_xterm_compat (FALSE);

    if (!mc_event_init (&error) || !clipboard_init (&error))
        goto fail;
    mc_global.tty.setup_color_string = g_strdup ("");
    mc_global.tty.term_color_string = g_strdup ("");
    mc_global.tty.color_terminal_string = g_strdup ("");

    init_key ();
    save_stop_handler ();
    tty_init (TRUE, mc_global.tty.xterm_flag);
    tty_probe_terminal ();
    key_learn_load ();
    keymap_load ();
    tty_init_colors (FALSE, FALSE);
    (void) mc_skin_init (NULL, &error);
    g_clear_error (&error);  // the built-in skin in place of one not found
    dlg_set_default_colors ();
    input_set_default_colors ();
    tty_display_8bit (TRUE);
    init_mouse ();
    enable_bracketed_paste ();
    enable_kitty_keyboard ();

    {
        g_autofree char *host =
            mc_config_get_string (mc_global.main_config, CONFIG_APP_SECTION, "host", "");
        g_autofree char *signed_in = login_token ? login_run (host)
            : password ? login_password (host) : NULL;

        if (signed_in != NULL || (!login_token && !password))
            chat_run ();
    }

    mc_global.shutdown = TRUE;
    disable_bracketed_paste ();
    disable_kitty_keyboard ();
    disable_mouse ();
    tty_clear_screen ();
    keymap_free ();
    mc_skin_deinit ();
    tty_colors_done ();
    tty_shutdown ();
    done_key ();
    mc_config_deinit (mc_global.main_config);
    mc_config_deinit_config_paths ();
    (void) mc_event_deinit (NULL);
    mc_shell_deinit ();
    str_uninit_strings ();
    return EXIT_SUCCESS;

fail:
    if (error != NULL)
    {
        fprintf (stderr, "turbomost: %s\n", error->message);
        g_error_free (error);
    }
    return EXIT_FAILURE;
}
