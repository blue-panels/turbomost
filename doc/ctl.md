# turbomost ctl

`turbomost ctl` reads Mattermost conversations, prepares replies and schedules
messages from the command line. It is meant for scripts and for coding agents
such as Claude Code and Codex.

It runs without a screen and does not need turbomost to be open. It uses the
servers and sign-in tokens of turbomost (`~/.config/turbomost/`) and talks to
the server directly. Reading does not mark anything as read.

## Conversations

Each command takes the conversation as its first argument:

| Argument | Conversation |
| --- | --- |
| `https://host/team/pl/POST_ID` | the thread of that message |
| `https://host/team/channels/NAME` | that channel |
| `https://host/team/messages/@USER` | your direct messages with that person |
| `~channel` | a channel, by the name in its address |
| `@user` | your direct messages with that person |

turbomost copies these links: Message > Copy link to message or Copy link to
thread for a thread, and Copy link in the list under `[i]` on the frame of a
channel for the channel. The same links come from the web client. A link
chooses the server and the team by itself.

Like the web client, `@user` opens the direct conversation with that person,
which creates it if you have never written to them.

For `~channel` and `@user`, `--server HOST` chooses the server (the main one
by default; `https://` may be left out), and `--team NAME` the team when several teams have a channel with
that name.

## Commands

### read

```sh
turbomost ctl read TARGET [--limit N] [--files] [--json]
```

Prints the messages with their author, time, link, files and reactions. For a
link it prints the whole thread; for a channel or a person, the last N messages
(30 by default). The link of each message is for `react`; a reply in a channel
also shows a link to its thread, which you can pass to `read` again.

`--files` downloads the attachments into the cache of turbomost
(`~/.cache/turbomost/files/`) and prints the path of each one. `--json` prints
the same as JSON.

### draft

```sh
turbomost ctl draft TARGET < reply.md
turbomost ctl draft TARGET --text "Thanks, I will look."
turbomost ctl draft TARGET --file screenshot.png < reply.md
```

Prepares a reply. Nothing is sent. When you open that channel or thread in
turbomost, the reply appears in the message box with its files attached; you
can edit it and send it. If the message box is not empty at that moment,
turbomost tells you that a prepared reply is waiting.

### send

```sh
turbomost ctl send TARGET [--file PATH]... [--text TEXT] [--yes]
```

Sends a message at once. With `--yes` it goes with no question. Without it, at
a terminal, ctl shows where it goes and the text and asks `y`. With no terminal
and no `--yes`, as for an agent, nothing is sent: the message is kept as a
draft, as `draft` does, and ctl ends with code 1. It prints the link of the
message sent.

### edit

```sh
turbomost ctl edit LINK [--text TEXT]
```

Gives your own message of `LINK` another text, from `--text` or stdin. Its
files stay. The message of another person is refused.

### command

```sh
turbomost ctl command TARGET "/COMMAND ..." [--yes]
```

Runs a slash command of the server, such as `/away` or one of a bot, in that
conversation and prints the answer when the server gives one at once. What a
bot writes later is in the conversation: use `read` or `watch`. A message a
bot shows to you alone is not kept by the server: neither `read` nor `watch`
has it, only a client that is open at that moment.

With `--yes` it runs with no question. Without it, at a terminal, ctl shows the
conversation and the command and asks `y`. With no terminal and no `--yes`, as
for an agent, nothing is run, and ctl ends with code 1.

A command belongs to a team. In a direct conversation it is run only if you are
in one team; with several, give a channel of the team.

ctl never runs a command twice. If the answer was lost, the command may have
been run: read the conversation first.

### schedule

```sh
turbomost ctl schedule TARGET --at WHEN [--file PATH]... < message.md
```

Schedules a message right away, as Message > Schedule message does; see
[scheduled-messages.md](scheduled-messages.md). `WHEN` is one of:

| WHEN | Time |
| --- | --- |
| `HH:MM` | the next time it is HH:MM |
| `tomorrow HH:MM` | tomorrow at HH:MM |
| `DD.MM HH:MM`, `DD.MM.YYYY HH:MM`, `YYYY-MM-DD HH:MM` | that day and time |
| `+15m`, `+2h`, `+1d` | that long from now |

### scheduled

```sh
turbomost ctl scheduled [--server HOST] [--json]
```

Lists the scheduled messages of each server: time, channel, who sends it and
its ID, any error, and the start of the text. With `--json` it prints a JSON
array with the whole text of each, its time in milliseconds and as text, and
the link to its thread if it goes to one.

### reschedule and unschedule

```sh
turbomost ctl reschedule ID [--at WHEN] [--text TEXT] [--server HOST]
turbomost ctl unschedule ID [--server HOST]
```

`reschedule` moves a scheduled message to another time, gives it another text,
or both; its files stay. `unschedule` deletes it, so it is never sent. `ID` is
the one `scheduled` shows. Both work on the messages turbomost keeps and on
those a server keeps, as View > Scheduled messages does. A message that is
being sent at that moment cannot be changed.

Do not edit `~/.local/share/turbomost/scheduled.json` by hand: these commands
change it under its lock and set the timer again.

### react

```sh
turbomost ctl react LINK EMOJI [--remove]
```

Puts your reaction on the message of `LINK`, as read prints it, or with
`--remove` takes it away. `EMOJI` is a name as Mattermost has it (`eyes`,
`:white_check_mark:`, `-1`, a custom emoji of the server) or the emoji itself (👀).

### mentions

```sh
turbomost ctl mentions [--since SINCE] [--limit N] [--server HOST] [--json]
```

Lists the messages that mention you, newest first, on every server or on
`--server`: by `@yourname`, by the words for mentions in your settings, by your
first name if it is one of them, and by `@group` for each group you are in. Your
own messages are left out. For each: time, channel, author, the link of the
message, and whether you wrote in its thread after it (`answered`). `--since` is
`30m`, `2h`, `1d` (1 day by default), `DD.MM`, `DD.MM.YYYY` or `YYYY-MM-DD`;
`--limit` is 30 by default. Nothing is marked as read.

### unread

```sh
turbomost ctl unread [--server HOST] [--json]
```

Lists the channels with messages you have not read, and the threads you follow
with replies you have not read, on every server or on `--server`; those with
mentions first, then the newest. For a channel: how many are new, the mentions,
whether it is muted, and its link; for a thread: the new replies, the mentions,
its link and the start of its first message. The links go to `read`, `draft`
and `send`. Nothing is marked as read.

### threads

```sh
turbomost ctl threads [--unread] [--limit N] [--server HOST] [--json]
```

Lists the threads you follow, as the Threads view of turbomost does, on every
server or on `--server`, the newest reply first: the channel, the author and the
start of the first message, the replies, the new ones and whether you are
mentioned in them, and the link of the thread. With `--unread` only those with
something not read. `--limit` is 30 by default. A reply in an old thread shows
here, not in mentions.

### who

```sh
turbomost ctl who @USER [--server HOST] [--json]
```

Tells who a person is on the server (the main one, or `--server`): the full
name, nickname, position, whether a bot or deactivated, the status and when
they were last active, the custom status, the time zone and the time there now.

### status

```sh
turbomost ctl status [online|away|dnd|offline] [--until WHEN]
turbomost ctl status --custom "On duty" [--emoji eyes] [--until WHEN]
turbomost ctl status --clear
```

Sets your status on the server (the main one, or `--server`): `dnd` until
`--until`, if given. `--custom` sets the custom status, with its emoji
(💬 by default) and until `--until`, if given; `--clear` takes it away. With
nothing to set it only tells your status. Afterwards it tells your status as
`who` does.

### watch

```sh
turbomost ctl watch [--mentions] [--until WHEN] [--server HOST] [--json]
```

Prints the messages of others as they come, on every server or on `--server`,
until Ctrl-C or `--until`. With `--mentions` only those that mention you and
those in conversations with you. Each is printed at once: time, channel, author,
its link and that of its thread; with `--json` one JSON object a line. On stderr
it tells when it listens to a server and when a connection breaks. What comes
while it is broken is not told: `mentions --since` finds the mentions of that
time, `unread` the conversations with new messages.

### mark-read

```sh
turbomost ctl mark-read TARGET
```

Marks a conversation as read, as opening it in turbomost does. For a link to a
message it marks its thread if you have the replies of threads collapsed, else
its channel; for a channel or a person, the channel.

### search

```sh
turbomost ctl search "TERMS" [--since SINCE] [--limit N] [--server HOST] [--json]
```

Searches the messages as the search box of Mattermost does, on every server or
on `--server`, newest first. `TERMS` is one argument and takes what that box
takes: words, `"a phrase"`, `from:anna`, `in:channel`, `before:`, `after:`. For
each message: time, channel, author, the link of the message and of its thread.
`--since` limits it to that time; with none, any time. `--limit` is 30 by
default.

## Exit codes

| Code | Meaning |
| --- | --- |
| 0 | done |
| 1 | not done; the reason is on stderr |
| 2 | the command or its arguments were not understood |

## For coding agents

[misc/skills/turbomost/SKILL.md](../misc/skills/turbomost/SKILL.md) tells an agent
how to use these commands. To use it with Claude Code, copy the directory to
`~/.claude/skills/`.

The skill asks the agent to be careful, but it cannot stop it. A slash command
may do more than write a message, for example deploy an application. To have
Claude Code ask you before each one, add this to `~/.claude/settings.json`:

```json
{
  "permissions": {
    "ask": ["Bash(turbomost ctl command:*)"]
  }
}
```

The same rule with `send` asks before each message. Other agents have settings
of their own for this.
