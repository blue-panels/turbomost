# turbomost

turbomost is a [Mattermost](https://mattermost.com) client for the terminal.
It shows the channels of several servers in one tree, the messages with their
threads, files and pictures, and tells of new messages on the desktop. It is
built on the widgets of [bluerig](https://github.com/blue-panels/bluerig) and
[mcommander](https://github.com/blue-panels/mcommander), and looks and is
driven like them: skins, menus, key bindings to change, the mouse.

## What it has

- Several servers in one window, each in its own branch of the tree with the
  sum of its unread messages. Channels can be pinned to the top.
- Messages in Markdown, threads beside the channel, editing and deleting one's
  own, emoji, a preview of what is being written.
- Search in the channel as the text is typed, and in all channels of all
  servers. Both forgive typos.
- Files: sent from the clipboard or a file chooser, and received; a tab lists
  those of a channel. Pictures are shown in the terminal where it can draw
  them (kitty, sixel), and the arrows go from one to the next.
- Channels to join and to make, people to write to, a channel to leave. The
  list follows the server while it runs.
- Notifications of the desktop: what each conversation notifies of (every
  message, the mentions or nothing), a sound for each, the text of the
  message, and a click that opens the conversation. An icon in the panel
  tells of unread messages.
- 51 skins, menus, key bindings in `keymap.ini`, the mouse, copy and paste as
  in mcommander (OSC 52 works over ssh).

## Signing in

turbomost needs the HTTPS address of the server and a session of it:

```sh
turbomost --login-token     # paste MMAUTHTOKEN from the browser
turbomost --login-password  # user name and password, when the server allows it
turbomost --login           # single sign-on through GitLab in the browser
```

For a token, sign in to the server in the browser, open the developer tools,
and copy the value of the cookie `MMAUTHTOKEN`. The token is kept in
`~/.config/turbomost/` in a file only the user can read.

More servers are added in the program: File, Sign in to a server. File,
Remove server forgets one, with its token.

## Usage

```sh
turbomost          # in the terminal
turbomost-kitty    # in a window of kitty of its own, with its icon
```

F1 lists the keys, F2 opens the menu with every command. Enter sends a
message, Alt-Enter starts a new line, F3 opens the thread of a message, F5
replies, F4 or Up edits one's own, F8 deletes it, F7 searches,
Shift-F7 searches all channels, Alt-N goes to the next unread channel, Alt-P
pins a channel, Ctrl-Insert copies a message, Ctrl-V pastes a picture,
files or text, F10 quits.

The settings are in `~/.config/turbomost/ini`, the keys in
`~/.config/turbomost/keymap.ini`, the notifications in Channel,
Notifications.

## Building

turbomost is built with [meson](https://mesonbuild.com) 0.61 or newer and
ninja.

Required: a C compiler, meson, ninja, pkg-config, GLib and GIO 2.58 or newer,
json-glib, S-Lang or ncurses, and libcurl 7.68 or newer, which is loaded when
the program runs. Optional: gettext, gpm, the X11 headers (the window comes to
the front at a click on a notification), Python 3 with pyte for the tests
that drive the program in a terminal.

At run time it uses, when they are there: `xdg-open` for links and files,
`xclip` or `wl-paste` for pictures in the clipboard, `chafa` for pictures in
a terminal with sixel, `canberra-gtk-play` for the sounds.

Debian and Ubuntu:

```sh
sudo apt install build-essential meson ninja-build pkg-config gettext \
    libglib2.0-dev libjson-glib-dev libslang2-dev libgpm-dev libx11-dev \
    libcurl4 python3-pyte
```

Fedora:

```sh
sudo dnf install gcc meson pkgconf-pkg-config gettext-devel glib2-devel \
    json-glib-devel slang-devel gpm-devel libX11-devel libcurl
```

Arch Linux:

```sh
sudo pacman -S base-devel meson pkgconf gettext glib2 json-glib slang gpm \
    libx11 curl
```

Then:

```sh
meson setup build --prefix=/usr
meson compile -C build
meson test -C build
sudo meson install -C build
```

`sudo ninja -C build uninstall` removes what the last install put in place.

The CI builds it on Ubuntu, Fedora, Alpine, FreeBSD and macOS.

## Packages

Each [release](https://github.com/blue-panels/turbomost/releases) carries
packages for Debian 13 and Ubuntu 26.04 (amd64, arm64), Fedora (x86_64,
aarch64) and Arch Linux (x86_64). Install a downloaded one with
`sudo apt install ./turbomost_*.deb`, `sudo dnf install ./turbomost-*.rpm` or
`sudo pacman -U turbomost-*.pkg.tar.zst`. With Nix:
`nix run github:blue-panels/turbomost`.

The recipes, also for Alpine and Gentoo, are in
[`packaging/`](packaging/README.md).

## Reporting problems

Open an issue: <https://github.com/blue-panels/turbomost/issues>, with
`turbomost --version`, your OS and terminal, and for a crash a `gdb`
backtrace. View, Connection log shows the requests to the server without the
token or the text of the messages.

## License

GNU General Public License, version 3 or any later version. See
[`COPYING`](COPYING). The library under `lib/` comes from bluerig, whose
authors are listed in [`AUTHORS`](AUTHORS).
