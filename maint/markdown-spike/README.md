# Markdown by lua-markdown: the measurements of the prototype

Checks of the idea to draw messages with lua-markdown of mcommander, kept as it is
(`src/markdown/lua-markdown`), through `src/markdown/renderer.c` (the Lua state) and
`src/markdown/terminal-text.c` (SGR, OSC 8 and overstrikes made into text and attributes).
Neither is in the build yet.

From the top of the tree, with a build of turbomost in `../turbomost-build`:

```sh
LUA="$(pkg-config --cflags --libs lua5.4 glib-2.0)"
SRC="src/markdown/renderer.c src/markdown/terminal-text.c -I. -I../turbomost-build"
LIB=src/markdown/lua-markdown/lib

# What the engine gives and what the decoder makes of it
cc -o /tmp/decode maint/markdown-spike/decode.c $SRC $LUA && /tmp/decode $LIB maint/markdown-spike/table.md 60
# The time of 100, 1000 and 5000 messages, at two widths
cc -O2 -o /tmp/bench maint/markdown-spike/bench.c $SRC $LUA && /tmp/bench $LIB 100 1000 5000
# Broken and hostile sequences, under the sanitizers
cc -g -fsanitize=address,undefined -o /tmp/fuzz maint/markdown-spike/fuzz.c src/markdown/terminal-text.c \
    -I. -I../turbomost-build $(pkg-config --cflags --libs glib-2.0) && /tmp/fuzz
# The widths of the engine against those of mc (add --coverage if the build has it)
cc -o /tmp/width maint/markdown-spike/width.c $SRC ../turbomost-build/lib/libmc.a $LUA \
    $(pkg-config --libs gio-2.0) -lslang -lgpm -lX11 -lm && /tmp/width $LIB maint/markdown-spike/width.md
```
