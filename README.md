# turbomost

turbomost is a terminal client for [Mattermost](https://mattermost.com). It
shows the channels of several servers in one tree, with messages, threads,
files and images, and sends desktop notifications for new messages. It is
built on the widgets of [bluerig](https://github.com/blue-panels/bluerig) and
[mcommander](https://github.com/blue-panels/mcommander), and looks and works
like them: skins, menus, customizable key bindings and mouse support.

![turbomost: two servers in one tree, a thread, search with a typo, the files of a channel and the notifications](https://raw.githubusercontent.com/wiki/blue-panels/turbomost/assets/overview.gif)

## Features

- Multiple Mattermost servers in a single window, arranged in a server tree
  with unread counts; channels can be pinned to the top.
- Markdown messages, side-by-side threads, editing and deleting your own
  messages, emoji, and a live compose preview.
- The custom emoji of the server are completed after `:` by name; `+:name:`
  alone reacts to the last message, as in the web client.
- Live search in the current channel as you type, and search across all
  channels and servers; both tolerate typos.
- Recent mentions (View > Recent mentions): the messages that mention you on all
  servers, by your name, your mention keywords and your groups, newest first.
- Pinned and saved messages: pin a message to its channel or save it for
  yourself from the Message menu; Channel > Pinned messages and View > Saved
  messages list them.
- Send and receive files (via clipboard or file picker), browse channel files
  in a dedicated tab, and view images in the terminal with kitty graphics or
  sixel; the arrow keys step through the images of a channel.
- Scheduled messages, stored by the server or, if the server does not support
  them, by turbomost, which sends them with a systemd timer or cron when closed.
- Join, create, and leave channels, or start direct messages with anyone; the
  channel list syncs in real time.
- Desktop notifications with per-conversation rules (every message, mentions
  only, or nothing) and sounds, the message text in the notification,
  click-to-open, and a panel icon indicating unread messages.
- 51 skins, menus, customizable key bindings in `keymap.ini`, mouse support,
  and copy/paste behavior from mcommander (OSC 52 works over ssh).

![An image from a message, shown in kitty](https://raw.githubusercontent.com/wiki/blue-panels/turbomost/assets/picture.png)

The recordings use made-up data; [`maint/demo`](maint/demo/README.md) makes
them again.

## Signing in

turbomost needs the HTTPS address of the server and a session on it:

```sh
turbomost --login-token     # paste MMAUTHTOKEN from the browser
turbomost --login-password  # user name and password, if the server allows it
turbomost --login           # single sign-on through GitLab in the browser
```

To get a token, sign in to the server in your browser, open the developer
tools, and copy the value of the `MMAUTHTOKEN` cookie. turbomost keeps the
token in `~/.config/turbomost/`, in a file only you can read.

To add another server, use File > Sign in to a server. File > Remove server
removes a server and its token.

## Usage

```sh
turbomost          # in the current terminal
turbomost-kitty    # in its own kitty window, with a custom icon
```

F1 lists the keys and F2 opens the menu with every command. The main keys:

| Key | Action |
| --- | --- |
| Enter / Alt-Enter | send the message / start a new line |
| F3 | open the thread of a message; in the Files tab, view the file |
| F5 | reply |
| F4 | edit the selected message, or your last one |
| Up | in an empty composer: edit your last message |
| F8 | delete your message |
| F7 / Shift-F7 | search the channel / search all channels |
| Alt-N | go to the next unread channel: direct messages and mentions first |
| Alt-R | react to a message with an emoji |
| Alt-T | show the threads you follow |
| Alt-P | pin or unpin a channel |
| Ctrl-Insert | copy a message |
| Ctrl-V | paste an image, files or text |
| F10 | quit |

A message that begins with `/` is a command of the server, as `/away` or one of
a plugin; the list of them opens as you type. Put a space before the slash to
send such a text as a message.

At the right of a name in the tree and on the Members tab a green `●` stands for
a person online, a yellow `●` for one away, `⊖` for one not to be disturbed and
`○` for one offline. Options > My status sets your own; with "do not disturb"
turbomost shows no notifications. Before a channel `❸` counts the messages to
you and `⑦` the others not read.

To send a message later, choose Message > Schedule message. See
[doc/scheduled-messages.md](doc/scheduled-messages.md).

`turbomost ctl` reads conversations, prepares replies and schedules messages
from the command line, for scripts and coding agents. See [doc/ctl.md](doc/ctl.md).

Settings are stored in `~/.config/turbomost/ini` and key bindings in
`~/.config/turbomost/keymap.ini`. Notifications are set up in Channel >
Notifications. If a key does nothing, Options > Learn keys teaches turbomost
what your terminal sends for it; that is kept in `~/.config/turbomost/term/`,
in a file for each `$TERM`.

## Building

turbomost is built with [meson](https://mesonbuild.com) 0.61 or newer and
ninja.

turbomost receives new messages over WebSocket, so libcurl has to be built with
it, as 8.11 and newer are by default. That of Ubuntu 24.04 is not: turbomost
runs there, but new messages and notifications do not come by themselves.

Required: a C compiler, meson, ninja, pkg-config, GLib and GIO 2.58 or newer,
json-glib, S-Lang or ncurses, and libcurl 7.68 or newer, which is loaded at
run time. Optional: gettext, gpm, the X11 headers (to raise the window when a
notification is clicked), Lua 5.4 or 5.5 (to draw Markdown with lua-markdown of
mcommander: tables, code in frames; without it a simpler drawing of its own
is used), and Python 3 with pyte for the tests that run the program in a
terminal.

At run time turbomost uses these programs if they are installed: `xdg-open`
for links and files, `xclip` or `wl-paste` for images in the clipboard,
`chafa` for images in a sixel terminal, and `canberra-gtk-play` for sounds.

Debian and Ubuntu:

```sh
sudo apt install build-essential meson ninja-build pkg-config gettext \
    libglib2.0-dev libjson-glib-dev libslang2-dev libgpm-dev libx11-dev \
    liblua5.4-dev libcurl4 python3-pyte
```

Fedora:

```sh
sudo dnf install gcc meson pkgconf-pkg-config gettext-devel glib2-devel \
    json-glib-devel slang-devel gpm-devel libX11-devel lua-devel libcurl
```

Arch Linux:

```sh
sudo pacman -S base-devel meson pkgconf gettext glib2 json-glib slang gpm \
    libx11 lua curl
```

Then:

```sh
meson setup build --prefix=/usr
meson compile -C build
meson test -C build
sudo meson install -C build
```

`sudo ninja -C build uninstall` removes the files of the last install.

CI builds and tests turbomost on Ubuntu, Fedora, Alpine, FreeBSD and macOS.

## Packages

Ubuntu 26.04, from the PPA:

```sh
sudo add-apt-repository ppa:bluepanels/turbomost
sudo apt install turbomost
```

Each [release](https://github.com/blue-panels/turbomost/releases) includes
packages for Debian 13 and Ubuntu 26.04 (amd64, arm64), Fedora (x86_64,
aarch64) and Arch Linux (x86_64). Install a downloaded package with
`sudo apt install ./turbomost_*.deb`, `sudo dnf install ./turbomost-*.rpm` or
`sudo pacman -U turbomost-*.pkg.tar.zst`. With Nix, run
`nix run github:blue-panels/turbomost`.

The packaging recipes, including those for Alpine and Gentoo, are in
[`packaging/`](packaging/README.md).

## Reporting problems

Open an issue at <https://github.com/blue-panels/turbomost/issues> and include
the output of `turbomost --version`, your OS and terminal, and a `gdb`
backtrace for a crash. Help > Connection log shows the requests sent to the
server, without the token or the message text.

## License

GNU General Public License, version 3 or any later version. See
[`COPYING`](COPYING). The library under `lib/` comes from bluerig; its
authors are listed in [`AUTHORS`](AUTHORS).
