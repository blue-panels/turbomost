# Changes

## 1.1.0

### Threads and mentions

- A list of the threads you follow (Alt-T), laid out as in the web client,
  with zebra stripes. Use the arrow keys to navigate the list when the composer
  is empty.
- The thread's [i] menu opens the thread in its channel, copies its link, marks
  it unread, saves it, and follows or unfollows it.
- Recent mentions (View > Recent mentions) collects messages that mention you
  on all servers: by username, mention keywords and groups. Unread mentions are
  marked.
- Next unread (Alt-N) visits direct messages and mentions first.

### Messages

- Add or remove reactions with a click or Alt-R. Reactions show their counts,
  and yours are highlighted.
- Custom emoji of the server are completed after `:`. Send `+:name:` to react
  to the last message, as in the web client.
- Pin messages to a channel and save messages for later from the Message menu.
  Channel > Pinned messages and View > Saved messages list them.
- Schedule messages (Message > Schedule message). The server keeps them when it
  supports scheduled posts; otherwise turbomost sends them, through a systemd
  timer or cron while it is closed.
- Mark a channel unread from any message.
- A "New messages" line marks the first unread message; Alt-U jumps to it.
- Quoted messages appear in a frame, link previews under the message, and bot
  and webhook attachments in full.
- Message links open in turbomost instead of the browser. Links show a short
  address, and `:name:` in text shows the emoji.
- Markdown is rendered by lua-markdown when Lua 5.4 or 5.5 is available.

### Composer

- Complete @people, ~channels, :emoji: and the server's slash commands. People
  of the team who are not in the channel are suggested too.
- Pasted images briefly appear in a preview.
- Ctrl+Left and Ctrl+Right move by words, with Shift to select; Ctrl+A selects
  all.

### Channels and people

- The channel header is shown above the messages and can be edited from the
  channel's [i] menu. Copy links to messages, threads and channels.
- See who is online and who is typing; set your own status in Options > My
  status.
- A Members tab lists the people of a channel.
- Direct messages are sorted by the latest message.
- People are shown as "First L."; the header of a direct message shows the full
  name and email.
- The number of messages addressed to you appears in the channel tree, the
  window title and the dock icon.

### Window

- Attachments open in mcommander's viewer inside the terminal.
- Scroll bars sit on the pane frames; drag the frame to resize the thread pane.
- The mouse selects text by character, as in an editor.
- Options > Learn keys records the sequence your terminal sends for a key.
- About shows the git commit of the build.
- In kitty, Ctrl+Shift+Left and Ctrl+Shift+Right reach turbomost instead of
  switching tabs.

### Command line

- `turbomost ctl` reads conversations, drafts and sends replies, schedules
  messages, lists mentions, unread messages, threads, pinned and saved
  messages, and watches for new ones. It is meant for scripts and coding
  agents; see doc/ctl.md.
- `turbomost --help` lists all options, and `--version` shows the libraries
  turbomost is built with and uses.
- The man page documents keyboard shortcuts and `turbomost ctl`.

### Fixes

- Channel colors are correct at startup, and resizing the channel tree is fast
  again.
- Double-clicking a message next to an open thread opens the right thread.
- The completion list no longer lets the feed show through.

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
