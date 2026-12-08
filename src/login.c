/* turbomost: interactive Mattermost login. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <gio/gio.h>
#include <stdio.h>
#include <string.h>

#include "lib/global.h"
#include "lib/mcconfig.h"
#include "lib/tty/tty.h"
#include "lib/widget.h"

#include "login.h"
#include "desktop-login.h"
#include "mm-api.h"
#include "mm-json.h"
#include "net/http-worker.h"
#include "net/http-file.h"
#include "oauth.h"

static unsigned long host_id;

/* --------------------------------------------------------------------------------------------- */

static int
login_open_browser (WButton *button, int action)
{
    WDialog *dialog = widget_get_dialog (WIDGET (button));
    Widget *field = widget_find_by_id (WIDGET (dialog), host_id);
    g_autofree char *host = g_strstrip (input_get_text (INPUT (field)));
    g_autofree char *url = NULL;
    g_autoptr (GError) error = NULL;

    (void) action;
    if (!mm_api_host_valid (host))
    {
        message (D_ERROR, _ ("Sign in"), "%s", _ ("Enter the HTTPS address of your Mattermost server."));
        return 0;
    }

    url = g_strconcat (host, g_str_has_suffix (host, "/") ? "login" : "/login", (char *) NULL);
    if (!g_app_info_launch_default_for_uri (url, NULL, &error))
        message (D_ERROR, _ ("Sign in"), "%s", _ ("Could not open the browser. Open the server in your browser."));
    return 0;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
login_save (const char *host, const char *token, GError **error)
{
    g_autofree char *path = g_build_filename (mc_config_get_path (), "token", NULL);
    g_autofree char *previous =
        mc_config_get_string (mc_global.main_config, CONFIG_APP_SECTION, "host", "");

    if (strcmp (previous, host) != 0)
    {
        // Do not leave a credential for one server configured against another.
        if (!http_file_write_private (path, "", 0, error))
            return FALSE;

        mc_config_set_string (mc_global.main_config, CONFIG_APP_SECTION, "host", host);
        if (!mc_config_save_file (mc_global.main_config, error))
        {
            mc_config_set_string (mc_global.main_config, CONFIG_APP_SECTION, "host", previous);
            return FALSE;
        }
    }

    return http_file_write_private (path, token, strlen (token), error);
}

/* --------------------------------------------------------------------------------------------- */

gboolean
login_run (void)
{
    g_autofree char *host = mc_config_get_string (mc_global.main_config, CONFIG_APP_SECTION, "host", "");

    for (;;)
    {
        char *new_host = NULL;
        g_autofree char *token = NULL;
        g_autoptr (GError) error = NULL;
        quick_widget_t widgets[] = {
            QUICK_LABEL (_ ("Sign in with GitLab in the browser."), NULL),
            QUICK_LABEL (_ ("Open Developer Tools > Cookies."), NULL),
            QUICK_LABEL (_ ("Select your Mattermost server."), NULL),
            QUICK_LABEL (_ ("Copy only the MMAUTHTOKEN value."), NULL),
            QUICK_LABELED_INPUT (_ ("Mattermost server (HTTPS)"), input_label_above,
                                  host, NULL, &new_host, &host_id, FALSE, FALSE, INPUT_COMPLETE_NONE),
            QUICK_LABELED_INPUT (_ ("MMAUTHTOKEN value"), input_label_above,
                                  "", NULL, &token, NULL, TRUE, FALSE, INPUT_COMPLETE_NONE),
            QUICK_START_BUTTONS (TRUE, TRUE),
            QUICK_BUTTON (_ ("Open &browser"), B_USER, login_open_browser, NULL),
            QUICK_BUTTON (_ ("&Connect"), B_ENTER, NULL, NULL),
            QUICK_BUTTON (_ ("&Cancel"), B_CANCEL, NULL, NULL),
            QUICK_END,
        };
        quick_dialog_t dialog = {
            .rect = { -1, -1, 0, MIN (COLS, 70) },
            .title = _ ("Sign in to Mattermost"),
            .widgets = widgets,
        };

        if (quick_dialog (&dialog) != B_ENTER)
        {
            g_free (new_host);
            return FALSE;
        }

        g_free (host);
        host = g_strstrip (new_host);
        g_strstrip (token);
        if (!mm_api_host_valid (host))
            message (D_ERROR, _ ("Sign in"), "%s", _ ("Enter the HTTPS address of your Mattermost server."));
        else if (!mm_api_token_valid (token))
            message (D_ERROR, _ ("Sign in"), "%s", _ ("Paste the MMAUTHTOKEN value after signing in through GitLab."));
        else if (!login_save (host, token, &error))
            message (D_ERROR, _ ("Sign in"), "%s", _ ("Could not save the server and private token file."));
        else
            return TRUE;
    }
}


/* --------------------------------------------------------------------------------------------- */

gboolean
login_console (gboolean use_oauth, GError **error)
{
    g_autofree char *host = mc_config_get_string (mc_global.main_config, CONFIG_APP_SECTION, "host", "");
    g_autofree char *client_id =
        mc_config_get_string (mc_global.main_config, CONFIG_APP_SECTION, "oauth_client_id", "");
    g_autofree char *token = NULL;

    if (*host == '\0')
    {
        g_autofree char *line = NULL;
        size_t capacity = 0;

        fputs ("Mattermost server (HTTPS): ", stdout);
        fflush (stdout);
        if (getline (&line, &capacity, stdin) < 0)
        {
            g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                                 "Enter the HTTPS address of your Mattermost server.");
            return FALSE;
        }

        g_free (host);
        host = g_strstrip (g_steal_pointer (&line));
    }
    if (!mm_api_host_valid (host))
    {
        g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                             "Enter a valid HTTPS address for your Mattermost server.");
        return FALSE;
    }
    if (use_oauth && *client_id == '\0')
    {
        printf ("Browser sign-in: %s%slogin\n", host, g_str_has_suffix (host, "/") ? "" : "/");
        fflush (stdout);
        g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                             "Set oauth_client_id for automatic sign-in, or run turbomost --login-token.");
        return FALSE;
    }

    token = use_oauth ? oauth_login (host, client_id, error) : desktop_login (host, error);
    if (token == NULL)
        return FALSE;
    if (!login_save (host, token, error))
        return FALSE;

    puts ("Signed in. Run turbomost to open the chat.");
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

typedef struct
{
    WDialog *dialog;
    char *token;
    char *summary;
} password_login_t;

/* --------------------------------------------------------------------------------------------- */

static void
login_password_done (GPtrArray *done, void *data)
{
    password_login_t *login = data;
    const http_done_t *result = g_ptr_array_index (done, 0);

    login->token = g_strdup (mm_api_session_token (result->response));
    login->summary = mm_api_response_summary (result->response);
    g_ptr_array_free (done, TRUE);
    login->dialog->ret_value = B_ENTER;
    dlg_close (login->dialog);
}

/* --------------------------------------------------------------------------------------------- */

static char *
login_exchange_password (const char *host, const char *id, const char *password, const char *mfa)
{
    const http_curl_t *curl = http_curl_load (NULL);
    g_autofree char *cache = g_build_filename (mc_config_get_cache_path (), "http", NULL);
    g_autofree char *body = NULL;
    password_login_t login = { 0 };
    http_worker_t *worker;
    http_request_t *request;
    const int width = MIN (COLS, 54);

    if (curl == NULL)
    {
        message (D_ERROR, _ ("Sign in"), "%s", _ ("Mattermost needs a supported libcurl."));
        return NULL;
    }

    worker = http_worker_new (curl, cache, 1024 * 1024, login_password_done, &login, NULL);
    if (worker == NULL)
    {
        message (D_ERROR, _ ("Sign in"), "%s", _ ("Could not start the HTTP worker."));
        return NULL;
    }

    body = mm_json_password_body (id, password, mfa);
    request = mm_api_password_request (host, body, NULL);
    if (request == NULL)
    {
        http_worker_free (worker);
        message (D_ERROR, _ ("Sign in"), "%s", _ ("Could not prepare the sign-in request."));
        return NULL;
    }

    login.dialog = dlg_create (TRUE, 0, 0, 7, width, WPOS_CENTER, TRUE, dialog_colors, NULL,
                               NULL, NULL, _ ("Sign in to Mattermost"));
    group_add_widget (GROUP (login.dialog), label_new (2, 2, "POST /api/v4/users/login"));
    group_add_widget (GROUP (login.dialog),
                      button_new (4, (width - 10) / 2, B_CANCEL, NORMAL_BUTTON, _ ("&Cancel"), NULL));
    http_worker_start (worker, 1, request);
    (void) dlg_run (login.dialog);
    http_worker_free (worker);
    widget_destroy (WIDGET (login.dialog));

    if (login.token == NULL && login.summary != NULL)
        message (D_ERROR, _ ("Sign in"), "%s\n%s", login.summary,
                 _ ("Mattermost did not return a session token."));
    g_free (login.summary);
    return login.token;
}

/* --------------------------------------------------------------------------------------------- */

gboolean
login_password (void)
{
    g_autofree char *host =
        mc_config_get_string (mc_global.main_config, CONFIG_APP_SECTION, "host", "");
    g_autofree char *id = g_strdup ("");

    for (;;)
    {
        g_autofree char *new_host = NULL;
        g_autofree char *new_id = NULL;
        g_autofree char *password = NULL;
        g_autofree char *mfa = NULL;
        g_autofree char *token = NULL;
        quick_widget_t widgets[] = {
            QUICK_LABELED_INPUT (_ ("Mattermost server (HTTPS)"), input_label_above,
                                  host, NULL, &new_host, NULL, FALSE, FALSE, INPUT_COMPLETE_NONE),
            QUICK_LABELED_INPUT (_ ("Username or email"), input_label_above,
                                  id, NULL, &new_id, NULL, FALSE, FALSE, INPUT_COMPLETE_NONE),
            QUICK_LABELED_INPUT (_ ("Mattermost password"), input_label_above,
                                  "", NULL, &password, NULL, TRUE, FALSE, INPUT_COMPLETE_NONE),
            QUICK_LABELED_INPUT (_ ("MFA code (if required)"), input_label_above,
                                  "", NULL, &mfa, NULL, TRUE, FALSE, INPUT_COMPLETE_NONE),
            QUICK_START_BUTTONS (TRUE, TRUE),
            QUICK_BUTTON (_ ("&Sign in"), B_ENTER, NULL, NULL),
            QUICK_BUTTON (_ ("&Cancel"), B_CANCEL, NULL, NULL),
            QUICK_END,
        };
        quick_dialog_t dialog = {
            .rect = { -1, -1, 0, MIN (COLS, 70) },
            .title = _ ("Mattermost password sign-in"),
            .widgets = widgets,
        };

        if (quick_dialog (&dialog) != B_ENTER)
            return FALSE;

        g_free (host);
        host = g_strstrip (g_steal_pointer (&new_host));
        g_free (id);
        id = g_strstrip (g_steal_pointer (&new_id));

        if (!mm_api_host_valid (host) || *id == '\0' || *password == '\0')
        {
            message (D_ERROR, _ ("Sign in"), "%s", _ ("Enter an HTTPS server, username or email, and password."));
            continue;
        }

        token = login_exchange_password (host, id, password, g_strstrip (mfa));
        if (token == NULL)
            return FALSE;
        if (!login_save (host, token, NULL))
        {
            message (D_ERROR, _ ("Sign in"), "%s", _ ("Could not save the server and private token file."));
            return FALSE;
        }

        return TRUE;
    }
}
