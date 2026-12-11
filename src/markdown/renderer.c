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

/* A glyph of the config of the engine, on the top of the stack, when one is given */
static void
md_renderer_glyph (lua_State *lua, const char *name, const char *glyph)
{
    if (glyph == NULL || *glyph == '\0')
        return;
    lua_pushstring (lua, glyph);
    lua_setfield (lua, -2, name);
}

/* --------------------------------------------------------------------------------------------- */

md_renderer_t *
md_renderer_new (const char *lib_dir, const md_glyphs_t *glyphs, GError **error)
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

    // The settings of the engine for a feed of messages, made through its config, not its files
    lua_getglobal (renderer->lua, "require");
    lua_pushstring (renderer->lua, "config");
    if (lua_pcall (renderer->lua, 1, 1, 0) != LUA_OK)
    {
        md_renderer_error (error, renderer->lua, "lua-markdown");
        md_renderer_free (renderer);
        return NULL;
    }
    // A link opens at a click: its address after the text is only noise.
    lua_pushboolean (renderer->lua, 0);
    lua_setfield (renderer->lua, -2, "SHOW_LINK_TARGET");
    // The text takes the width of the feed, which is no page of a document.
    lua_pushinteger (renderer->lua, 100000);
    lua_setfield (renderer->lua, -2, "MAX_WIDTH");
    // A block of code is told from the text by a background; with no mc to ask for a shade of
    // the skin, the feed sets one, and draws it in the colors of its own skin.
    lua_pushstring (renderer->lua, "100");
    lua_setfield (renderer->lua, -2, "CODE_BG");
    // A block of code is as wide as its code, not wider than a narrow pane.
    lua_pushinteger (renderer->lua, 0);
    lua_setfield (renderer->lua, -2, "CODE_MIN");
    // The glyphs of the skin, as the frames around have them. The modules take them as they load.
    if (glyphs != NULL && glyphs->bullet != NULL)
    {
        lua_getfield (renderer->lua, -1, "BULLETS");
        lua_pushstring (renderer->lua, glyphs->bullet);
        lua_rawseti (renderer->lua, -2, 1);
        lua_pop (renderer->lua, 1);
    }
    md_renderer_glyph (renderer->lua, "BOX_V", glyphs != NULL ? glyphs->vert : NULL);
    md_renderer_glyph (renderer->lua, "BOX_H", glyphs != NULL ? glyphs->horiz : NULL);
    md_renderer_glyph (renderer->lua, "BOX_X", glyphs != NULL ? glyphs->cross : NULL);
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
    {
        // The text is taken whole: a NUL in it, as &#0; gives, would end it there.
        gsize len = 0;
        const char *drawn = lua_tolstring (lua, -1, &len);
        GString *whole = g_string_sized_new (len);

        for (gsize i = 0; drawn != NULL && i < len; i++)
            if (drawn[i] == '\0')
                g_string_append (whole, "\xef\xbf\xbd");
            else
                g_string_append_c (whole, drawn[i]);
        text = g_string_free (whole, FALSE);
    }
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
