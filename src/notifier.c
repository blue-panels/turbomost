/* turbomost: notifications of the desktop. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>

#include <gio/gio.h>
#include <glib-unix.h>

#ifdef HAVE_TEXTMODE_X11_SUPPORT
#include <X11/Xlib.h>
#endif

#include "lib/global.h"
#include "lib/tty/key.h"

#include "notifier.h"
#include "tray.h"

#define NOTIFY_NAME "org.freedesktop.Notifications"
#define NOTIFY_PATH "/org/freedesktop/Notifications"

typedef struct
{
    char *key;
    char *title;
    char *body;
    gboolean silent;
} notice_t;

/* The desktop is talked to by a thread: the loop of the program is not that of GLib, and the
   desktop may be slow to answer. */
static struct
{
    GThread *thread;  // NULL until the first notification
    GMainContext *context;
    GMainLoop *loop;
    GAsyncQueue *clicks;  // char *
    int fds[2];
    notifier_fn clicked;
    gint64 unread;
    // Of the thread alone
    GDBusConnection *bus;
    GHashTable *keys;  // of the notifications by their IDs
} notifier;

/* --------------------------------------------------------------------------------------------- */

static void
notice_free (gpointer data)
{
    notice_t *notice = data;

    g_free (notice->key);
    g_free (notice->title);
    g_free (notice->body);
    g_free (notice);
}

/* --------------------------------------------------------------------------------------------- */

/* With no bus or no answer, which takes no clicks */
static void
notice_spawn (const notice_t *notice)
{
    char command[] = "notify-send";
    char silent[] = "--hint=boolean:suppress-sound:true";
    char sound[] = "--hint=string:sound-name:message-new-instant";
    char separator[] = "--";
    char *argv[] = { command, notice->silent ? silent : sound, separator, notice->title,
                     notice->body, NULL };

    (void) g_spawn_async (NULL, argv, NULL,
                          G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL
                          | G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, NULL, NULL);
}

/* --------------------------------------------------------------------------------------------- */

static void
notice_shown (GObject *source, GAsyncResult *result, gpointer data)
{
    notice_t *notice = data;
    g_autoptr (GVariant) reply = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), result, NULL);

    if (reply == NULL)
        notice_spawn (notice);
    else
    {
        guint32 id;

        g_variant_get (reply, "(u)", &id);
        g_hash_table_replace (notifier.keys, GUINT_TO_POINTER (id), g_steal_pointer (&notice->key));
    }
    notice_free (notice);
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
notice_send (gpointer data)
{
    notice_t *notice = data;
    GVariantBuilder actions, hints;

    if (notifier.bus == NULL || g_dbus_connection_is_closed (notifier.bus))
    {
        notice_spawn (notice);
        notice_free (notice);
        return G_SOURCE_REMOVE;
    }

    g_variant_builder_init (&actions, G_VARIANT_TYPE ("as"));
    g_variant_builder_add (&actions, "s", "default");
    g_variant_builder_add (&actions, "s", "Open");
    g_variant_builder_init (&hints, G_VARIANT_TYPE ("a{sv}"));
    if (notice->silent)
        g_variant_builder_add (&hints, "{sv}", "suppress-sound", g_variant_new_boolean (TRUE));
    else
        g_variant_builder_add (&hints, "{sv}", "sound-name",
                               g_variant_new_string ("message-new-instant"));
    g_dbus_connection_call (notifier.bus, NOTIFY_NAME, NOTIFY_PATH, NOTIFY_NAME, "Notify",
                            g_variant_new ("(susssasa{sv}i)", "turbomost", 0, "", notice->title,
                                           notice->body, &actions, &hints, -1),
                            G_VARIANT_TYPE ("(u)"), G_DBUS_CALL_FLAGS_NONE, 5000, NULL,
                            notice_shown, notice);
    return G_SOURCE_REMOVE;
}

/* --------------------------------------------------------------------------------------------- */

static void
notifier_push (const char *key)
{
    g_async_queue_push (notifier.clicks, g_strdup (key));
    (void) !write (notifier.fds[1], "", 1);
}

/* --------------------------------------------------------------------------------------------- */

static void
notifier_signal (GDBusConnection *bus, const char *sender, const char *path, const char *interface,
                 const char *signal, GVariant *parameters, gpointer data)
{
    guint32 id;
    const char *key;

    (void) bus;
    (void) sender;
    (void) path;
    (void) interface;
    (void) data;
    if (!g_variant_is_of_type (parameters, G_VARIANT_TYPE ("(us)"))
        && !g_variant_is_of_type (parameters, G_VARIANT_TYPE ("(uu)")))
        return;

    g_variant_get_child (parameters, 0, "u", &id);
    // The notifications of other programs are told of too.
    key = g_hash_table_lookup (notifier.keys, GUINT_TO_POINTER (id));
    if (key == NULL)
        return;
    if (g_strcmp0 (signal, "ActionInvoked") == 0)
    {
        notifier_push (key);
    }
    else if (g_strcmp0 (signal, "NotificationClosed") == 0)
        g_hash_table_remove (notifier.keys, GUINT_TO_POINTER (id));
}

/* --------------------------------------------------------------------------------------------- */

static gpointer
notifier_thread (gpointer data)
{
    guint subscription = 0;

    (void) data;
    g_main_context_push_thread_default (notifier.context);
    notifier.keys = g_hash_table_new_full (NULL, NULL, NULL, g_free);
    notifier.bus = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, NULL);
    if (notifier.bus != NULL)
    {
        // The end of the desktop is not that of the chat.
        g_dbus_connection_set_exit_on_close (notifier.bus, FALSE);
        subscription = g_dbus_connection_signal_subscribe (
            notifier.bus, NOTIFY_NAME, NOTIFY_NAME, NULL, NOTIFY_PATH, NULL,
            G_DBUS_SIGNAL_FLAGS_NONE, notifier_signal, NULL, NULL);
        tray_start (notifier.bus, notifier_push);
    }
    g_main_loop_run (notifier.loop);

    if (notifier.bus != NULL)
    {
        tray_stop ();
        g_dbus_connection_signal_unsubscribe (notifier.bus, subscription);
        g_object_unref (notifier.bus);
    }
    g_hash_table_unref (notifier.keys);
    g_main_context_pop_thread_default (notifier.context);
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

static int
notifier_read (int fd, void *data)
{
    char buffer[64];
    char *key;

    (void) data;
    while (read (fd, buffer, sizeof (buffer)) > 0)
        ;
    while ((key = g_async_queue_try_pop (notifier.clicks)) != NULL)
    {
        notifier.clicked (key);
        g_free (key);
    }
    return 1;
}

/* --------------------------------------------------------------------------------------------- */

static void
notifier_invoke (GSourceFunc function, gpointer data)
{
    GSource *source = g_idle_source_new ();

    g_source_set_callback (source, function, data, NULL);
    g_source_attach (source, notifier.context);
    g_source_unref (source);
}

/* --------------------------------------------------------------------------------------------- */

gboolean
notifier_start (notifier_fn clicked)
{
    if (notifier.thread != NULL)
        return TRUE;
    if (!g_unix_open_pipe (notifier.fds, FD_CLOEXEC, NULL))
        return FALSE;
    (void) g_unix_set_fd_nonblocking (notifier.fds[0], TRUE, NULL);
    (void) g_unix_set_fd_nonblocking (notifier.fds[1], TRUE, NULL);
    notifier.clicked = clicked;
    // The first count reaches the tray, none too.
    notifier.unread = -1;
    notifier.context = g_main_context_new ();
    notifier.loop = g_main_loop_new (notifier.context, FALSE);
    notifier.clicks = g_async_queue_new_full (g_free);
    add_select_channel (notifier.fds[0], notifier_read, NULL);
    notifier.thread = g_thread_new ("notifier", notifier_thread, NULL);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

void
notifier_show (const char *key, const char *title, const char *body, gboolean silent)
{
    notice_t *notice = g_new0 (notice_t, 1);

    notice->key = g_strdup (key);
    notice->title = g_strdup (title);
    notice->body = g_strdup (body);
    notice->silent = silent;
    if (notifier.thread != NULL)
        notifier_invoke (notice_send, notice);
    else
    {
        notice_spawn (notice);
        notice_free (notice);
    }
}

/* --------------------------------------------------------------------------------------------- */

void
notifier_set_unread (gint64 count)
{
    if (notifier.thread != NULL && notifier.unread != count)
    {
        notifier.unread = count;
        notifier_invoke (tray_set_unread, GINT_TO_POINTER ((int) MIN (count, G_MAXINT)));
    }
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
notifier_quit (gpointer data)
{
    (void) data;
    g_main_loop_quit (notifier.loop);
    return G_SOURCE_REMOVE;
}

/* --------------------------------------------------------------------------------------------- */

void
notifier_done (void)
{
    if (notifier.thread == NULL)
        return;
    // The dock keeps a number until it is told: none is left on the icon.
    if (notifier.unread != 0)
        notifier_invoke (tray_set_unread, GINT_TO_POINTER (0));
    // Not at once: the loop may not run yet.
    notifier_invoke (notifier_quit, NULL);
    g_thread_join (g_steal_pointer (&notifier.thread));
    delete_select_channel (notifier.fds[0]);
    close (notifier.fds[0]);
    close (notifier.fds[1]);
    g_async_queue_unref (notifier.clicks);
    g_main_loop_unref (notifier.loop);
    g_main_context_unref (notifier.context);
}

/* --------------------------------------------------------------------------------------------- */

void
notifier_raise_window (void)
{
#ifdef HAVE_TEXTMODE_X11_SUPPORT
    // The terminal says which window is its own.
    const char *id = g_getenv ("WINDOWID");
    const Window window = id != NULL ? (Window) strtoul (id, NULL, 10) : 0;
    void *lib;

    if (window == 0 || g_getenv ("DISPLAY") == NULL || (lib = dlopen ("libX11.so.6", RTLD_LAZY)) == NULL)
        return;

    Display *(*open_display) (const char *) = (Display * (*) (const char *)) dlsym (lib, "XOpenDisplay");
    Window (*root_window) (Display *) = (Window (*) (Display *)) dlsym (lib, "XDefaultRootWindow");
    Atom (*intern) (Display *, const char *, Bool) =
        (Atom (*) (Display *, const char *, Bool)) dlsym (lib, "XInternAtom");
    Status (*send) (Display *, Window, Bool, long, XEvent *) =
        (Status (*) (Display *, Window, Bool, long, XEvent *)) dlsym (lib, "XSendEvent");
    int (*close_display) (Display *) = (int (*) (Display *)) dlsym (lib, "XCloseDisplay");
    Display *display;

    if (open_display != NULL && root_window != NULL && intern != NULL && send != NULL
        && close_display != NULL && (display = open_display (NULL)) != NULL)
    {
        XEvent event = { 0 };

        event.xclient.type = ClientMessage;
        event.xclient.window = window;
        event.xclient.message_type = intern (display, "_NET_ACTIVE_WINDOW", False);
        event.xclient.format = 32;
        event.xclient.data.l[0] = 2;  // the user asks for it, not the program
        (void) send (display, root_window (display), False,
                     SubstructureRedirectMask | SubstructureNotifyMask, &event);
        (void) close_display (display);
    }
    (void) dlclose (lib);
#endif
}
