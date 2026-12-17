# Scheduled messages

A scheduled message is sent at a time you choose. It goes to the channel or
thread where you wrote it, together with its attachments.

## Schedule a message

1. Write the message as usual.
2. Choose Message > Schedule message...
3. Set the time and the date, then press Enter or Schedule.

```
╭─────────────── Schedule message ───────────────╮
│ Time: 06:10    Date: 17.12.2026                │
│                                                │
│ Now:       16 Dec 2026, 22:50                  │
│ Will send: 17 Dec 2026, 06:10                  │
│                                                │
│ [ +15m ]   [ +1h ]   [ +1d ]   [ Tom 06:10 ]   │
│                                                │
│          [< Schedule >]      [ Cancel ]        │
╰────────────────────────────────────────────────╯
```

In the time and date fields:

- Type digits only. The cursor skips the colon and the dots.
- Press Tab to move from the time to the date.
- Press Up or Down to change the number under the cursor. Values roll over:
  one minute after 23:59 is 00:00 on the next day.
- Until you change the date yourself, it follows the time: today if that time
  has not passed yet, otherwise tomorrow.

The buttons fill in both fields:

| Button | Time |
| --- | --- |
| +15m, +1h, +1d | 15 minutes, 1 hour or 1 day from now |
| Tom | tomorrow at the time set by `schedule_morning` (09:00 by default) |

The window shows the current time (Now) and the time the message will be sent
(Will send). If the time has already passed or the date does not exist, the
message is not scheduled and Will send shows the reason.

The command has no key by default. To assign one, bind `ScheduleMessage` in
`~/.config/turbomost/keymap.ini`.

## Manage scheduled messages

Open the list with View > Scheduled messages, or select Scheduled (N) in the
channel tree and press Enter. The next message to be sent is at the top.

| Key | Action |
| --- | --- |
| Enter | Edit the text |
| F4 | Change the time |
| F5 | Send now |
| F8 | Delete |
| Esc | Close the list |

If a message could not be sent, the reason is shown instead of its time.

The line under the list shows who sends the messages and, for messages stored
by turbomost, where they are stored.

## Who sends the messages

**The server.** Mattermost 10.3 and later with a license stores scheduled
messages and sends them itself. turbomost does not need to be running.

**turbomost.** With any other server, turbomost stores the messages and copies
of their attachments in `~/.local/share/turbomost/scheduled.json`. They are
sent by `turbomost --send-scheduled`, which runs without a screen. It is
started in one of these ways:

- While turbomost is open, turbomost starts it at the right time.
- While turbomost is closed, a systemd user timer starts it at the time of the
  next message: `~/.config/systemd/user/turbomost-scheduled.timer`. If you were
  not logged in at that time, the timer runs the next time you log in and sends
  the missed messages.
- With `scheduler = cron`, a line in your crontab starts it every minute while
  there are messages to send. turbomost adds and removes only its own line.
- With `scheduler = none`, or if neither systemd nor cron is available,
  messages are sent only while turbomost is open. When you quit with messages
  waiting, turbomost warns you.

If a message cannot be sent, for example because there is no connection,
turbomost tries again one minute later. After five failed attempts, it stops
and shows the reason in the list.

If a message's time passed while nothing could send it (turbomost was closed
and there was no systemd timer or cron line), turbomost does not send it on its
own. On the next start it asks whether to send such messages now or to open the
list.

## Settings

Add these keys to the `[turbomost]` section of `~/.config/turbomost/ini`:

```ini
[turbomost]
schedule_morning = 06:10
scheduler = systemd
```

| Key | Values | Default |
| --- | --- | --- |
| `schedule_morning` | time of the Tom button, `HH:MM` | `09:00` |
| `scheduler` | `systemd`, `cron` or `none` | `systemd` |

## Check that it works

```sh
# Messages stored by turbomost
cat ~/.local/share/turbomost/scheduled.json

# When the systemd timer runs next
systemctl --user list-timers turbomost-scheduled.timer

# What was sent, and errors
journalctl --user -u turbomost-scheduled.service

# The cron line, with scheduler = cron
crontab -l | grep turbomost

# Send the messages that are due now; a nonzero exit code means a failure
turbomost --send-scheduled; echo $?
```
