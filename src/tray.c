/* turbomost: the icon in the panel. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <string.h>

#include "lib/global.h"

#include "tray.h"

/* The number on the icon of the dock: any path does, the docks listen to the signal */
#define LAUNCHER_PATH "/org/turbomost/LauncherEntry"
#define LAUNCHER_NAME "com.canonical.Unity.LauncherEntry"
#define TRAY_PATH    "/StatusNotifierItem"
#define TRAY_NAME    "org.kde.StatusNotifierItem"
#define WATCHER_NAME "org.kde.StatusNotifierWatcher"
#define MENU_PATH    "/MenuBar"
#define MENU_NAME    "com.canonical.dbusmenu"

static const char tray_xml[] =
    "<node>"
    "<interface name='" TRAY_NAME "'>"
    "<property name='Category' type='s' access='read'/>"
    "<property name='Id' type='s' access='read'/>"
    "<property name='Title' type='s' access='read'/>"
    "<property name='Status' type='s' access='read'/>"
    "<property name='WindowId' type='i' access='read'/>"
    "<property name='IconName' type='s' access='read'/>"
    "<property name='AttentionIconName' type='s' access='read'/>"
    "<property name='IconThemePath' type='s' access='read'/>"
    "<property name='ItemIsMenu' type='b' access='read'/>"
    "<property name='Menu' type='o' access='read'/>"
    "<method name='Activate'><arg type='i' direction='in'/><arg type='i' direction='in'/></method>"
    "<method name='SecondaryActivate'><arg type='i' direction='in'/><arg type='i' direction='in'/></method>"
    "<method name='ContextMenu'><arg type='i' direction='in'/><arg type='i' direction='in'/></method>"
    "<method name='Scroll'><arg type='i' direction='in'/><arg type='s' direction='in'/></method>"
    "<signal name='NewStatus'><arg type='s'/></signal>"
    "</interface>"
    "<interface name='" MENU_NAME "'>"
    "<property name='Version' type='u' access='read'/>"
    "<property name='TextDirection' type='s' access='read'/>"
    "<property name='Status' type='s' access='read'/>"
    "<property name='IconThemePath' type='as' access='read'/>"
    "<method name='GetLayout'><arg type='i' direction='in'/><arg type='i' direction='in'/>"
    "<arg type='as' direction='in'/><arg type='u' direction='out'/>"
    "<arg type='(ia{sv}av)' direction='out'/></method>"
    "<method name='GetGroupProperties'><arg type='ai' direction='in'/><arg type='as' direction='in'/>"
    "<arg type='a(ia{sv})' direction='out'/></method>"
    "<method name='GetProperty'><arg type='i' direction='in'/><arg type='s' direction='in'/>"
    "<arg type='v' direction='out'/></method>"
    "<method name='Event'><arg type='i' direction='in'/><arg type='s' direction='in'/>"
    "<arg type='v' direction='in'/><arg type='u' direction='in'/></method>"
    "<method name='EventGroup'><arg type='a(isvu)' direction='in'/><arg type='ai' direction='out'/></method>"
    "<method name='AboutToShow'><arg type='i' direction='in'/><arg type='b' direction='out'/></method>"
    "<method name='AboutToShowGroup'><arg type='ai' direction='in'/><arg type='ai' direction='out'/>"
    "<arg type='ai' direction='out'/></method>"
    "<signal name='LayoutUpdated'><arg type='u'/><arg type='i'/></signal>"
    "</interface>"
    "</node>";

/* The ID of an item is its place here and 1. */
static const struct
{
    const char *label;
    const char *key;
} menu_items[] = {
    { "Open turbomost", TRAY_OPEN },
    { "Quit", TRAY_QUIT },
};

static struct
{
    GDBusConnection *bus;
    GDBusNodeInfo *info;
    guint item, menu, watch;
    gboolean unread;
    int count;  // of the messages on the icon of the dock
    void (*push) (const char *key);
} tray;

/* --------------------------------------------------------------------------------------------- */

static const char *
tray_status (void)
{
    return tray.unread ? "NeedsAttention" : "Active";
}

/* --------------------------------------------------------------------------------------------- */

static void
tray_call (GDBusConnection *bus, const char *sender, const char *path, const char *interface,
           const char *method, GVariant *parameters, GDBusMethodInvocation *invocation, gpointer data)
{
    (void) bus;
    (void) sender;
    (void) path;
    (void) interface;
    (void) parameters;
    (void) data;
    if (strcmp (method, "Activate") == 0)
        tray.push (TRAY_OPEN);
    g_dbus_method_invocation_return_value (invocation, NULL);
}

/* --------------------------------------------------------------------------------------------- */

static GVariant *
tray_get (GDBusConnection *bus, const char *sender, const char *path, const char *interface,
          const char *property, GError **error, gpointer data)
{
    (void) bus;
    (void) sender;
    (void) path;
    (void) interface;
    (void) error;
    (void) data;
    if (strcmp (property, "Category") == 0)
        return g_variant_new_string ("Communications");
    if (strcmp (property, "Status") == 0)
        return g_variant_new_string (tray_status ());
    if (strcmp (property, "WindowId") == 0)
        return g_variant_new_int32 (0);
    if (strcmp (property, "AttentionIconName") == 0)
        return g_variant_new_string ("turbomost-unread");
    if (strcmp (property, "IconThemePath") == 0)
        return g_variant_new_string ("");
    if (strcmp (property, "ItemIsMenu") == 0)
        return g_variant_new_boolean (FALSE);
    if (strcmp (property, "Menu") == 0)
        return g_variant_new_object_path (MENU_PATH);
    return g_variant_new_string ("turbomost");  // Id, Title, IconName
}

/* --------------------------------------------------------------------------------------------- */

static GVariant *
menu_properties (int id)
{
    GVariantBuilder builder;

    g_variant_builder_init (&builder, G_VARIANT_TYPE ("a{sv}"));
    if (id == 0)
        g_variant_builder_add (&builder, "{sv}", "children-display", g_variant_new_string ("submenu"));
    else if (id > 0 && id <= (int) G_N_ELEMENTS (menu_items))
        g_variant_builder_add (&builder, "{sv}", "label",
                               g_variant_new_string (_ (menu_items[id - 1].label)));
    return g_variant_builder_end (&builder);
}

/* --------------------------------------------------------------------------------------------- */

static GVariant *
menu_layout (int parent)
{
    GVariantBuilder children;

    g_variant_builder_init (&children, G_VARIANT_TYPE ("av"));
    for (int id = 1; parent == 0 && id <= (int) G_N_ELEMENTS (menu_items); id++)
        g_variant_builder_add (&children, "v", menu_layout (id));
    return g_variant_new ("(i@a{sv}av)", parent, menu_properties (parent), &children);
}

/* --------------------------------------------------------------------------------------------- */

static void
menu_event (int id, const char *event)
{
    if (strcmp (event, "clicked") == 0 && id > 0 && id <= (int) G_N_ELEMENTS (menu_items))
        tray.push (menu_items[id - 1].key);
}

/* --------------------------------------------------------------------------------------------- */

static void
menu_call (GDBusConnection *bus, const char *sender, const char *path, const char *interface,
           const char *method, GVariant *parameters, GDBusMethodInvocation *invocation, gpointer data)
{
    GVariant *result = NULL;

    (void) bus;
    (void) sender;
    (void) path;
    (void) interface;
    (void) data;
    if (strcmp (method, "GetLayout") == 0)
    {
        gint32 parent;

        g_variant_get_child (parameters, 0, "i", &parent);
        result = g_variant_new ("(u@(ia{sv}av))", 1, menu_layout (parent));
    }
    else if (strcmp (method, "GetGroupProperties") == 0)
    {
        g_autoptr (GVariantIter) ids = NULL;
        GVariantBuilder builder;
        gint32 id;

        g_variant_get (parameters, "(aias)", &ids, NULL);
        g_variant_builder_init (&builder, G_VARIANT_TYPE ("a(ia{sv})"));
        while (g_variant_iter_next (ids, "i", &id))
            g_variant_builder_add (&builder, "(i@a{sv})", id, menu_properties (id));
        result = g_variant_new ("(a(ia{sv}))", &builder);
    }
    else if (strcmp (method, "GetProperty") == 0)
    {
        g_autoptr (GVariant) properties = NULL;
        g_autofree char *name = NULL;
        GVariant *value;
        gint32 id;

        g_variant_get (parameters, "(is)", &id, &name);
        properties = g_variant_ref_sink (menu_properties (id));
        value = g_variant_lookup_value (properties, name, NULL);
        result = g_variant_new ("(v)", value != NULL ? value : g_variant_new_string (""));
        g_clear_pointer (&value, g_variant_unref);
    }
    else if (strcmp (method, "Event") == 0)
    {
        g_autofree char *event = NULL;
        gint32 id;

        g_variant_get (parameters, "(isvu)", &id, &event, NULL, NULL);
        menu_event (id, event);
    }
    else if (strcmp (method, "EventGroup") == 0)
    {
        g_autoptr (GVariantIter) events = NULL;
        char *event;
        gint32 id;

        g_variant_get (parameters, "(a(isvu))", &events);
        while (g_variant_iter_next (events, "(isvu)", &id, &event, NULL, NULL))
        {
            menu_event (id, event);
            g_free (event);
        }
        result = g_variant_new ("(ai)", NULL);
    }
    else if (strcmp (method, "AboutToShow") == 0)
        result = g_variant_new ("(b)", FALSE);
    else if (strcmp (method, "AboutToShowGroup") == 0)
        result = g_variant_new ("(aiai)", NULL, NULL);
    g_dbus_method_invocation_return_value (invocation, result);
}

/* --------------------------------------------------------------------------------------------- */

static GVariant *
menu_get (GDBusConnection *bus, const char *sender, const char *path, const char *interface,
          const char *property, GError **error, gpointer data)
{
    (void) bus;
    (void) sender;
    (void) path;
    (void) interface;
    (void) error;
    (void) data;
    if (strcmp (property, "Version") == 0)
        return g_variant_new_uint32 (3);
    if (strcmp (property, "TextDirection") == 0)
        return g_variant_new_string ("ltr");
    if (strcmp (property, "IconThemePath") == 0)
        return g_variant_new_strv (NULL, 0);
    return g_variant_new_string ("normal");  // Status
}

/* --------------------------------------------------------------------------------------------- */

/* The panel is here, or came back. */
static void
tray_register (GDBusConnection *bus, const char *name, const char *owner, gpointer data)
{
    (void) owner;
    (void) data;
    g_dbus_connection_call (bus, name, "/StatusNotifierWatcher", WATCHER_NAME,
                            "RegisterStatusNotifierItem", g_variant_new ("(s)", TRAY_PATH), NULL,
                            G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
}

/* --------------------------------------------------------------------------------------------- */

/* The number on the icon of the dock, as Plank, the dock of Ubuntu and KDE draw it: the
   application is named by its desktop file. */
static void
tray_launcher_update (void)
{
    GVariantBuilder properties;

    g_variant_builder_init (&properties, G_VARIANT_TYPE ("a{sv}"));
    g_variant_builder_add (&properties, "{sv}", "count", g_variant_new_int64 (tray.count));
    g_variant_builder_add (&properties, "{sv}", "count-visible", g_variant_new_boolean (tray.count > 0));
    (void) g_dbus_connection_emit_signal (tray.bus, NULL, LAUNCHER_PATH, LAUNCHER_NAME, "Update",
                                          g_variant_new ("(sa{sv})", "application://turbomost.desktop",
                                                         &properties),
                                          NULL);
}

/* --------------------------------------------------------------------------------------------- */

void
tray_start (GDBusConnection *bus, void (*push) (const char *key))
{
    static const GDBusInterfaceVTable item = { .method_call = tray_call, .get_property = tray_get };
    static const GDBusInterfaceVTable menu = { .method_call = menu_call, .get_property = menu_get };

    tray.bus = bus;
    tray.push = push;
    tray.info = g_dbus_node_info_new_for_xml (tray_xml, NULL);
    tray.item = g_dbus_connection_register_object (
        bus, TRAY_PATH, g_dbus_node_info_lookup_interface (tray.info, TRAY_NAME), &item, NULL, NULL, NULL);
    tray.menu = g_dbus_connection_register_object (
        bus, MENU_PATH, g_dbus_node_info_lookup_interface (tray.info, MENU_NAME), &menu, NULL, NULL, NULL);
    if (tray.item != 0 && tray.menu != 0)
        tray.watch = g_bus_watch_name_on_connection (bus, WATCHER_NAME, G_BUS_NAME_WATCHER_FLAGS_NONE,
                                                     tray_register, NULL, NULL, NULL);
    // The dock keeps the number it was told last, by a turbomost before this one too.
    tray_launcher_update ();
}

/* --------------------------------------------------------------------------------------------- */

void
tray_stop (void)
{
    if (tray.bus == NULL)
        return;
    if (tray.watch != 0)
        g_bus_unwatch_name (tray.watch);
    if (tray.item != 0)
        (void) g_dbus_connection_unregister_object (tray.bus, tray.item);
    if (tray.menu != 0)
        (void) g_dbus_connection_unregister_object (tray.bus, tray.menu);
    g_dbus_node_info_unref (tray.info);
    tray.bus = NULL;
}

/* --------------------------------------------------------------------------------------------- */

gboolean
tray_set_unread (gpointer count)
{
    tray.count = GPOINTER_TO_INT (count);
    tray.unread = tray.count > 0;
    if (tray.bus == NULL)
        return G_SOURCE_REMOVE;
    (void) g_dbus_connection_emit_signal (tray.bus, NULL, TRAY_PATH, TRAY_NAME, "NewStatus",
                                          g_variant_new ("(s)", tray_status ()), NULL);
    tray_launcher_update ();
    return G_SOURCE_REMOVE;
}
