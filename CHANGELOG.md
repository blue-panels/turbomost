# Changes

## 1.1.0

- Threads you follow (Alt-T) in a list of their own: the author, the channel,
  the first message and its replies in zebra stripes; the arrows go through the
  list from an empty composer. The [i] of a thread opens it in its channel,
  copies its link, marks it unread, saves it and follows it or not.
- Recent mentions (View > Recent mentions): the messages that mention you on all
  servers, by your name, your mention keywords and your groups, with the unread
  ones marked.
- Pinned and saved messages: pin or save from the Message menu; Channel >
  Pinned messages and View > Saved messages list them.
- Scheduled messages (Message > Schedule message), kept by the server or, on a
  server without them, by turbomost, which sends them with a systemd timer or
  cron while it is closed.
- Reactions to messages, put and taken away with a click or Alt-R; the custom
  emoji of the server are completed after `:`, and `+:name:` reacts to the last
  message.
- Who is online and who is typing; your own status in Options > My status.
- The header of a channel over its messages, edited from the [i] of the
  channel; links to a message, a thread and a channel are copied from it and
  open in turbomost.
- The composer completes @people, ~channels, :emoji: and the slash commands of
  the server.
- Mark a channel unread from a message; Alt-N goes to direct messages and
  mentions first; Alt-Left and Alt-Right go back and forward after a jump.
- Previews of the links in a message, quoted messages in a frame, the
  attachments of bots and webhooks, and Markdown drawn by lua-markdown with
  Lua 5.4.
- A picture pasted is shown for a moment; attachments open in mcommander's
  viewer in the terminal.
- Options > Learn keys teaches turbomost what the terminal sends for a key.
- `turbomost ctl` reads conversations, prepares replies, schedules messages,
  lists mentions, unread messages, threads, pinned and saved messages, and
  waits for new ones, from the command line for scripts and coding agents.
  See doc/ctl.md.
- `turbomost --help` lists the options, `--version` the libraries, and the man
  page tells of the keys and of `turbomost ctl`.

## 1.0.1

- The first public release.
- Multiple Mattermost servers in a single window, arranged in a server tree
  with unread counts; channels can be pinned to the top.
- Markdown messages, side-by-side threads, editing, deleting (F8), emoji, and
  a live compose preview.
- Live search in the current channel as you type, and search across all
  channels and servers; both tolerate typos.
- Send and receive files (via clipboard or file picker), browse channel files
  in a dedicated tab, and view images in the terminal with kitty graphics or
  sixel.
- Join, create, and leave channels, or start direct messages with anyone; the
  channel list syncs in real time.
- Desktop notifications with per-conversation rules and sounds, the message
  text in the notification, click-to-open, and a panel icon indicating unread
  messages.
- turbomost-kitty launches the client in its own kitty window with a custom
  icon.
- 51 skins, menus, customizable key bindings in keymap.ini, mouse support, and
  copy/paste behavior from mcommander.
