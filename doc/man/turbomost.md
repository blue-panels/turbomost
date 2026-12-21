---
date: December 2026
---

# NAME

turbomost - a Mattermost client for the terminal

# SYNOPSIS

**turbomost**
[**--login-token** | **--login-password** | **--login** | **--login-oauth** | **--send-scheduled** | **--version** | **--help**]

**turbomost ctl** *COMMAND* ...

**turbomost-kitty**

# DESCRIPTION

**turbomost** is a terminal client for Mattermost. It shows the channels of several servers in one tree, with messages, threads, files and images, and sends desktop notifications for new messages. It runs full screen in a terminal.

F1 lists the keys and F2 opens the menu with every command.

**turbomost-kitty** runs it in a window of kitty with a class and an icon of its own.

# OPTIONS

**--login-token**
: Ask for the address of a server and the value of the cookie MMAUTHTOKEN of a session signed in in the browser.

**--login-password**
: Sign in with a user name and a password, where the server allows it.

**--login**
: Sign in through GitLab in the browser.

**--login-oauth**
: Sign in through OAuth, with the client set by oauth_client_id in the settings.

**--send-scheduled**
: Send the scheduled messages that turbomost keeps itself, for a server that does not keep them, whose time has come, and exit. A systemd timer or cron runs it while turbomost is closed. The exit code is not 0 when a message could not be sent.

**--version**
: Print the version, the libraries turbomost is built with and uses, and what it can do, and exit.

**--help**
: Print the options and exit.

# KEYS

|  |  |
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

A message that begins with */* is a command of the server, as */away*; put a space before the slash to send such a text as a message. A message of *+:name:* alone reacts to the last message with that emoji.

Options > Learn keys teaches turbomost what the terminal sends for a key that does nothing.

# COMMAND LINE

**turbomost ctl** reads conversations, prepares replies and schedules messages without a screen, for scripts and coding agents. It uses the servers and tokens of turbomost and does not mark anything as read. **turbomost ctl help** lists its commands:

|  |  |
| --- | --- |
| read | the messages of a channel or a thread, with the links and the files |
| draft, send | a reply kept as a draft, or sent |
| schedule, scheduled, reschedule, unschedule | messages sent later |
| react, edit | a reaction, an edit of your message |
| command | a slash command of the server |
| mentions, search, unread, threads | what to read |
| mark-read | mark a conversation read |
| pinned, saved, pin, save | pinned and saved messages |
| who, status | a person, your status |
| watch | the messages as they come |

A conversation is a link copied in turbomost or in the web client (https://host/team/pl/POST_ID, https://host/team/channels/NAME, https://host/team/messages/@USER), *~channel* or *@user*.

# FILES

*~/.config/turbomost/ini*
: The settings: the servers, the skin, the notifications, the channels pinned.

*~/.config/turbomost/token*
: The token of the first server, readable by the user alone; the others have files of their own beside it.

*~/.config/turbomost/keymap.ini*
: The key bindings.

*~/.config/turbomost/term/$TERM*
: The keys learned for this terminal in Options > Learn keys.

*~/.local/share/turbomost/scheduled.json*
: The scheduled messages that turbomost keeps itself, and copies of their files.

*~/.cache/turbomost/*
: The files received and the bodies of large answers.

# ENVIRONMENT

**TURBOMOST_GRAPHICS**
: How pictures are drawn: **kitty**, **sixel**, **auto** or **none**.

**TURBOMOST_MARKDOWN**
: **c** draws Markdown with the code of turbomost instead of lua-markdown.

# SEE ALSO

**chafa**(1), **kitty**(1)

https://github.com/blue-panels/turbomost
