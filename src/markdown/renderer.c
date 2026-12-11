/* turbomost: Markdown drawn by lua-markdown of mcommander. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>

#include "renderer.h"

struct md_renderer
{
    lua_State *lua;
    int render;  // a reference to document.render
};

/* --------------------------------------------------------------------------------------------- */

static void
md_renderer_error (GError **error, lua_State *lua, const char *what)
{
    const char *message = lua_tostring (lua, -1);

    g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "%s: %s", what,
                 message != NULL ? message : "unknown error");
    lua_pop (lua, 1);
}

/* --------------------------------------------------------------------------------------------- */

md_renderer_t *
md_renderer_new (const char *lib_dir, GError **error)
{
    // The libraries the drawing needs, and none that reaches files or programs
    static const luaL_Reg libraries[] = {
        { LUA_GNAME, luaopen_base },       { LUA_LOADLIBNAME, luaopen_package },
        { LUA_COLIBNAME, luaopen_coroutine }, { LUA_TABLIBNAME, luaopen_table },
        { LUA_STRLIBNAME, luaopen_string }, { LUA_MATHLIBNAME, luaopen_math },
        { LUA_UTF8LIBNAME, luaopen_utf8 },
    };
    md_renderer_t *renderer = g_new0 (md_renderer_t, 1);
    g_autofree char *path = g_strdup_printf ("%s/?.lua;%s/?/init.lua", lib_dir, lib_dir);

    renderer->lua = luaL_newstate ();
    for (gsize i = 0; i < G_N_ELEMENTS (libraries); i++)
    {
        luaL_requiref (renderer->lua, libraries[i].name, libraries[i].func, 1);
        lua_pop (renderer->lua, 1);
    }
    // Modules come from the engine alone, and no library of C is loaded.
    lua_getglobal (renderer->lua, LUA_LOADLIBNAME);
    lua_pushstring (renderer->lua, path);
    lua_setfield (renderer->lua, -2, "path");
    lua_pushstring (renderer->lua, "");
    lua_setfield (renderer->lua, -2, "cpath");
    lua_pop (renderer->lua, 1);

    lua_getglobal (renderer->lua, "require");
    lua_pushstring (renderer->lua, "document");
    if (lua_pcall (renderer->lua, 1, 1, 0) != LUA_OK)
    {
        md_renderer_error (error, renderer->lua, "lua-markdown");
        md_renderer_free (renderer);
        return NULL;
    }
    lua_getfield (renderer->lua, -1, "render");
    renderer->render = luaL_ref (renderer->lua, LUA_REGISTRYINDEX);
    lua_pop (renderer->lua, 1);

    // A link opens at a click in the feed: its address after the text is only noise there.
    lua_getglobal (renderer->lua, "require");
    lua_pushstring (renderer->lua, "config");
    if (lua_pcall (renderer->lua, 1, 1, 0) != LUA_OK)
    {
        md_renderer_error (error, renderer->lua, "lua-markdown");
        md_renderer_free (renderer);
        return NULL;
    }
    lua_pushboolean (renderer->lua, 0);
    lua_setfield (renderer->lua, -2, "SHOW_LINK_TARGET");
    lua_pop (renderer->lua, 1);
    return renderer;
}

/* --------------------------------------------------------------------------------------------- */

char *
md_renderer_render (md_renderer_t *renderer, const char *markdown, int width, GError **error)
{
    lua_State *lua = renderer->lua;
    char *text;

    lua_rawgeti (lua, LUA_REGISTRYINDEX, renderer->render);
    lua_pushstring (lua, markdown);
    lua_createtable (lua, 0, 1);
    lua_pushinteger (lua, MAX (1, width));
    lua_setfield (lua, -2, "width");
    if (lua_pcall (lua, 2, 1, 0) != LUA_OK)
    {
        md_renderer_error (error, lua, "Markdown");
        return NULL;
    }
    text = g_strdup (lua_tostring (lua, -1) != NULL ? lua_tostring (lua, -1) : "");
    lua_pop (lua, 1);
    return text;
}

/* --------------------------------------------------------------------------------------------- */

void
md_renderer_free (md_renderer_t *renderer)
{
    if (renderer == NULL)
        return;
    lua_close (renderer->lua);
    g_free (renderer);
}
