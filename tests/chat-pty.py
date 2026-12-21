"""Exercise the real chat application in an isolated pseudo-terminal."""

import base64
import fcntl
import os
from pathlib import Path
import pty
import pwd
import re
import select
import shlex
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import termios
import time
import zlib

import pyte


class Screen(pyte.Screen):
    @property
    def display(self):
        try:
            return super().display
        except IndexError:
            # A partial redraw can leave an empty continuation cell in pyte.
            return ["".join(self.buffer[y][x].data for x in range(self.columns))
                    for y in range(self.lines)]

    def set_margins(self, top=None, bottom=None, **kwargs):
        # Xterm also uses CSI ? ... r to restore private modes.
        if not kwargs.get("private"):
            super().set_margins(top, bottom)


def hue(cell):
    """The color of a cell: a terminal may draw bold green as bright green."""
    return cell.fg.removeprefix("bright")


def bold(cell):
    """Whether a cell is bold: a terminal may draw it bright instead."""
    return cell.bold or cell.fg.startswith("bright")


class Chat:
    # Whether the terminal draws pictures, as kitty does
    graphics = False
    # What the demo has more: threads that the user follows, or who is here
    demo = ""

    def __init__(self, executable, skins, cols, rows, home, *options):
        self.master, self.slave = pty.openpty()
        self.screen = Screen(cols, rows)
        self.stream = pyte.ByteStream(self.screen)
        self.output = bytearray()
        self.reply_to_probe = cols == 120 or self.graphics
        self.pending = b""
        self.size(cols, rows)
        self.original_mode = termios.tcgetattr(self.slave)

        def controlling_terminal():
            os.setsid()
            fcntl.ioctl(self.slave, termios.TIOCSCTTY, 0)

        self.process = subprocess.Popen(
            [executable, *options],
            stdin=self.slave,
            stdout=self.slave,
            stderr=self.slave,
            preexec_fn=controlling_terminal,
            env={
                "HOME": home,
                "PATH": f"{home}/bin:/usr/bin:/bin",
                "XDG_CONFIG_HOME": home,
                "XDG_DATA_HOME": home,
                "XDG_CACHE_HOME": home,
                "TERM": "xterm-256color",
                "LC_ALL": "C.UTF-8",
                "TURBOMOST_DATADIR": skins,
                **({"TURBOMOST_SKIN": "default"} if cols == 80 else {}),
                "TURBOMOST_KITTY_KEYBOARD": "1" if self.reply_to_probe else "0",
                "TURBOMOST_WIN32_INPUT": "0",
                "TURBOMOST_GRAPHICS": "auto" if self.graphics else "none",
                # The tests of the window take the Markdown of the feed of C; --markdown the other.
                **{name: os.environ[name] for name in ("TURBOMOST_MARKDOWN", "TURBOMOST_LUA_MARKDOWN")
                   if name in os.environ},
                "TURBOMOST_DEMO": self.demo,
                "ASAN_OPTIONS": os.environ.get("ASAN_OPTIONS", "detect_leaks=1"),
                "UBSAN_OPTIONS": os.environ.get("UBSAN_OPTIONS", "halt_on_error=1"),
            },
        )

    def size(self, cols, rows):
        self.screen.resize(rows, cols)
        fcntl.ioctl(self.slave, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, cols * 10, rows * 20))

    def send(self, keys):
        os.write(self.master, keys.encode())

    def click(self, x, y):
        self.send(f"\x1b[<0;{x};{y}M\x1b[<0;{x};{y}m")

    def read(self, timeout):
        if select.select([self.master], [], [], timeout)[0]:
            data = os.read(self.master, 65536)
            self.output.extend(data)
            if self.reply_to_probe and b"\x1b[c" in self.output:
                if self.graphics:
                    self.send("\x1b_Gi=31;OK\x1b\\")
                self.send("\x1b[?0u\x1b[?1;2c")
                self.reply_to_probe = False
            # pyte takes the commands of kitty graphics for text.
            data = re.sub(rb"\x1b_.*?\x1b\\", b"", self.pending + data, flags=re.DOTALL)
            start = data.find(b"\x1b_")
            self.pending = data[start:] if start >= 0 else b""
            self.stream.feed(data[:start] if start >= 0 else data)

    def settle(self, seconds=0.6):
        """Read what is drawn for a while: long enough for the next click to be no second one."""
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            self.read(0.05)

    def until(self, condition, description, timeout=3):
        deadline = time.monotonic() + timeout
        while not condition():
            if time.monotonic() >= deadline or self.process.poll() is not None:
                if condition():
                    return
                raise AssertionError(f"{description}\n" + "\n".join(self.screen.display)
                                     + "\n" + repr(bytes(self.output[-2000:])))
            self.read(0.05)

    def text(self, section):
        rows = self.screen.display
        left = min(24, self.screen.columns // 3) + 1
        bar = int(self.screen.columns >= 70 and self.screen.lines >= 5)
        if section == "feed":
            return "\n".join(row[left:-2] for row in rows[2:-6 - bar])
        return "\n".join(row[left:-1] for row in rows[-4 - bar:-1 - bar])

    def expect(self, section, *strings):
        self.until(lambda: all(s in self.text(section) for s in strings),
                   f"Expected {strings!r} in {section}")

    def cell_column(self, row, text):
        cells = (self.screen.buffer[row][x].data[:1] or " " for x in range(self.screen.columns))
        return "".join(cells).index(text)

    def header(self, channel):
        self.until(lambda: channel in self.screen.display[1][min(24, self.screen.columns // 3) + 1:], f"Expected channel {channel}")

    def finish(self, use_keybar=False):
        if use_keybar:
            quit_col = self.cell_column(self.screen.lines - 1, "10Quit")
            self.click(quit_col + 1, self.screen.lines)
        else:
            self.send("\x1b[21~")
        self.until(lambda: self.process.poll() is not None, "F10 did not exit")
        while select.select([self.master], [], [], 0)[0]:
            self.read(0)
        assert self.process.returncode == 0, bytes(self.output[-2000:])
        assert termios.tcgetattr(self.slave) == self.original_mode
        for reset in (b"\x1b[?2004l", b"\x1b[?1006;1003l", b"\x1b[?1049l"):
            assert reset in self.output, reset
        diagnostic = re.search(rb"AddressSanitizer|LeakSanitizer|runtime error:", self.output)
        assert diagnostic is None, bytes(self.output[max(0, diagnostic.start() - 150):
                                                     diagnostic.end() + 600])

    def close(self):
        if self.process.poll() is None:
            self.process.kill()
            self.process.wait()
        os.close(self.slave)
        os.close(self.master)


def exercise(executable, skins, cols, rows):
    # The skin of the wide screen is darkfar, with round corners.
    lefttop, righttop, leftbottom, rightbottom = ("\u256d\u256e\u2570\u256f" if cols == 120
                                                  else "\u250c\u2510\u2514\u2518")
    with tempfile.TemporaryDirectory() as home:
        data = Path(home) / "turbomost"
        clip = data / "clipboard"
        external = Path(home) / "external clipboard"
        opened = Path(home) / "opened-link"
        launcher = Path(home) / "bin" / "xdg-open"
        launcher.parent.mkdir()
        launcher.write_text('#!/bin/sh\nprintf "%s\\n" "$@" >> "$HOME/opened-link"\n',
                            encoding="utf-8")
        launcher.chmod(0o700)
        if cols == 120:
            data.mkdir()
            quoted = shlex.quote(str(external))
            (data / "ini").write_text(
                f"[Misc]\nclipboard_store=/bin/sh -c 'cp \"$1\" \"$0\"' {quoted}\n"
                f'clipboard_paste=cat {quoted}\n',
                encoding="utf-8",
            )

        chat = Chat(executable, skins, cols, rows, home)
        try:
            chat.until(lambda: "turbomost" in chat.screen.display[0], "Startup")
            # A message of anna is not read: ❶ in the title of the window, and in yellow before the
            # channel in the tree, which has the gap of it before another.
            chat.until(lambda: chat.screen.title == "(1) turbomost", "The title did not count messages not read")
            anna_y = next(y for y, line in enumerate(chat.screen.display) if "\u2776 @ anna" in line)
            dev_y = next(y for y, line in enumerate(chat.screen.display) if "# dev" in line)
            mark_x = chat.screen.display[anna_y].index("\u2776")
            anna_x = chat.screen.display[anna_y].index("anna")
            assert chat.screen.display[dev_y].index("# dev") == chat.screen.display[anna_y].index("@ anna")
            assert chat.screen.buffer[anna_y][mark_x].fg != chat.screen.buffer[anna_y][anna_x].fg
            assert "[1]" not in chat.screen.display[anna_y]
            # # dev has 7 not read, none written to the user: a light 7 in grey, and no count in the title.
            assert "\u2466 # dev" in chat.screen.display[dev_y]
            dot_x = chat.screen.display[dev_y].index("\u2466")
            assert chat.screen.buffer[dev_y][dot_x].fg != chat.screen.buffer[anna_y][mark_x].fg
            if cols == 120:
                # Where the terminal speaks the keys of kitty, it is asked to tell of the focus.
                assert b"\x1b[?1004h" in chat.output
            # Alt-U goes to the first message not read; # general has none.
            chat.send("\x1bu")
            chat.until(lambda: any("There are no new messages here." in r for r in chat.screen.display),
                       "Alt-U did not tell there was nothing new")
            chat.send("\r")
            chat.until(lambda: not any("There are no new messages" in r for r in chat.screen.display),
                       "The message of Alt-U did not close")
            # Ctrl and the arrows go by words, with Shift they mark them; Ctrl-A marks all.
            chat.send("hello big world\x1b[1;5DX")
            chat.until(lambda: chat.text("input").splitlines()[0].strip().startswith("hello big Xworld"),
                       "Ctrl-Left did not go to the word before")
            chat.send("\x7f\x1b[1;5C\x1b[1;6D\x1b[2;5~")
            chat.until(lambda: clip.exists() and clip.read_text(encoding="utf-8") == "world",
                       "Ctrl-Shift-Left did not mark the word")
            chat.send("\x01\x1b[3~")
            chat.until(lambda: chat.text("input").strip() in ("", "Message"), "Ctrl-A did not mark all the text")
            chat.header("# general")
            # [i], or the sign of the skin in it
            chat.until(lambda: re.search(re.escape(lefttop) + r"\[.\] # general \u2500", chat.screen.display[1]),
                       "The channel title needs spaces on both sides")
            chat.expect("input", "Message")
            chat.until(lambda: all(label in chat.screen.display[-1]
                                   for label in ("1Help", "4Edit", "5Reply", "6Emoji", "3Thread", "9MD", "10Quit")),
                       "The F1-F10 bar did not appear")
            if cols == 80:
                chat.click(3, rows)
                chat.until(lambda: any("Send the message" in row for row in chat.screen.display),
                           "The Help slot did not open help")
                chat.send("\r")
                chat.until(lambda: not any("Send the message" in row for row in chat.screen.display),
                           "The help dialog did not close")
            f1_keys = ["\x1bOP", "\x1b[11~", "\x1b[1P"]
            if cols == 120:
                f1_keys.append("\x1b[1;1:1P")
            for f1 in f1_keys:
                chat.send(f1)
                chat.until(lambda: any("Send the message" in row for row in chat.screen.display),
                           f"F1 on the keyboard did not open help: {f1!r}")
                chat.send("\x1b" if f1 == f1_keys[0] else "\r")
                chat.until(lambda: not any("Send the message" in row for row in chat.screen.display),
                           "The keyboard help dialog did not close")
            if cols == 120:
                branch = chat.screen.display[2].index("Public Channels")
                assert chat.screen.buffer[2][branch].bg == "black"
                assert chat.screen.buffer[rows - 5][25].bg == "303030"
                compose_col = chat.cell_column(rows - 6, "Compose")
                compose = chat.screen.buffer[rows - 6][compose_col]
                assert (hue(compose), compose.bg) == ("green", "black") and bold(compose), compose
                assert chat.screen.display[2][23:25] == "\u2502\u2502"

            chat.expect("feed", "make -j8", "ninja: build stopped")
            code_row = next(y for y, row in enumerate(chat.screen.display) if "make -j8" in row)
            code_col = chat.cell_column(code_row, "make -j8")
            chat.click(code_col + 1, code_row + 1)
            chat.until(lambda: chat.screen.buffer[code_row][25].data == "\u258c"
                       and chat.screen.buffer[code_row + 1][25].data == "\u258c",
                       "The selected multi-line message did not have a left marker")
            chat.send("\x1bOA")
            chat.until(lambda: chat.screen.buffer[code_row][25].data != "\u258c",
                       "Up did not move the message selection")
            chat.send("\x1bOB")
            chat.until(lambda: chat.screen.buffer[code_row][25].data == "\u258c",
                       "Down did not return to the multi-line message")
            assert all(chat.screen.buffer[y][cols - 1].data == "\u2502" for y in range(2, rows - 7))
            chat.send("\x1b[15~")
            chat.header("Thread")
            chat.expect("feed", "make -j8")
            chat.send("\x1b")
            chat.until(lambda: "Thread" not in chat.screen.display[1], "Escape did not close the thread")

            chat.send("\t\x1bOB")
            chat.header("# dev")
            chat.expect("feed", "\u041a\u0442\u043e")
            chat.send("\x1bOA")
            chat.header("# general")
            chat.click(4, 5)
            chat.header("# dev")
            chat.click(4, 4)
            chat.header("# general")

            chat.click(4, 3)
            chat.until(lambda: "> Public Channels" in chat.screen.display[2], "Tree did not collapse")
            chat.click(4, 3)
            chat.until(lambda: "\u25bc Public Channels" in chat.screen.display[2], "Tree did not expand")
            chat.header("# general")

            chat.click(28, rows - 3)
            old = chat.text("feed")
            chat.send("\x1b[5~")
            chat.until(lambda: chat.text("feed") != old, "Page Up did not scroll")
            chat.send("\x1b[6~")
            chat.until(lambda: chat.text("feed") == old, "Page Down did not return to bottom")
            chat.send("\x1b[<64;30;4M")
            chat.until(lambda: chat.text("feed") != old, "Wheel up did not scroll")
            chat.send("\x1b[<65;30;4M")
            chat.until(lambda: chat.text("feed") == old, "Wheel down did not return to bottom")
            chat.send(f"\x1b[<64;{cols - 1};4M")
            chat.until(lambda: chat.text("feed") != old, "Wheel over the feed scrollbar did not scroll")
            chat.send(f"\x1b[<65;{cols - 1};4M")
            chat.until(lambda: chat.text("feed") == old, "Wheel over the feed scrollbar did not scroll back")
            chat.click(cols - 1, 3)
            chat.until(lambda: chat.text("feed") != old, "Scrollbar up did not scroll")
            chat.click(cols - 1, rows - 7)
            chat.until(lambda: chat.text("feed") == old, "Scrollbar down did not return to bottom")

            thumb = next(y + 1 for y in range(2, rows - 7)
                         if chat.screen.display[y][-2] == "\u2588")
            x = cols - 1
            chat.send(f"\x1b[<0;{x};{thumb}M\x1b[<32;{x};3M\x1b[<0;{x};3m")
            chat.until(lambda: chat.text("feed") != old, "Dragging the feed thumb did not scroll")
            chat.send(f"\x1b[<0;{x};4M\x1b[<32;{x};{thumb}M\x1b[<0;{x};{thumb}m")
            chat.until(lambda: chat.text("feed") == old, "Dragging the feed thumb did not return to bottom")

            chat.send(f"\x1b[<0;{cols - 1};4M")
            chat.until(lambda: chat.text("feed") != old, "Pressing the feed track did not scroll")
            chat.send(f"\x1b[<32;{cols - 2};{rows - 7}M\x1b[<0;{cols - 2};{rows - 7}m")
            chat.until(lambda: chat.text("feed") == old, "The feed track did not capture the drag")

            chat.send("\x1b")
            time.sleep(1.1)
            alt_enter = "\x1b[13;3u" if cols == 120 else "\x1b\r"
            chat.send(f"\x07first{alt_enter}second\x1b[13;2uthird")
            chat.expect("input", "first", "second", "third")
            assert "first" not in chat.text("feed")
            chat.send("\r")
            chat.expect("feed", "first", "second", "third")
            chat.expect("input", "Message")

            wide = "\u041f\u0440\u0438\u0432\u0435\u0442 \u65e5\u672c\u8a9e"
            chat.send(f"\x1b[200~{wide}\r\npasted line\x1b[201~")
            chat.expect("input", wide, "pasted line")
            assert "pasted line" not in chat.text("feed")

            chat.send("\x1b[1;2H\x1b[1;2A\x1b[2;5~\r")
            chat.expect("feed", wide, "pasted line")
            chat.expect("input", "Message")
            if cols == 120:
                assert external.read_text(encoding="utf-8") == wide + "\npasted line"
                clip.unlink()
            chat.send("\x1b[2;2~")
            chat.expect("input", wide, "pasted line")
            if cols == 120:
                external.write_text("", encoding="utf-8")
                chat.send("\x1b[2;2~")
                chat.until(lambda: chat.text("input").count("pasted line") == 2
                           or "pasted line" + wide in chat.text("input"),
                           "An empty clipboard wiped the text copied")
            chat.send("\r")
            chat.expect("input", "Message")

            width = cols - 26
            text = "a" * (width - 1) + "\u65e5" + "after"
            chat.send(text)
            chat.expect("input", "a" * (width - 1), "\u65e5after")
            chat.send("\x1b[1;2H\x1b[2;5~")
            chat.until(lambda: clip.exists() and clip.read_text(encoding="utf-8") == text,
                       "Soft wrapping changed copied text")

            split = rows - 5
            corner = split - 1
            chat.send(f"\x1b[<0;{cols};{corner}M\x1b[<32;{cols};{corner - 3}M"
                      f"\x1b[<0;{cols};{corner - 3}m")
            chat.until(lambda: "Compose" in chat.screen.display[split - 4],
                       "Dragging the lower-right corner of the feed did not enlarge the composer")
            chat.send(f"\x1b[<0;32;{split - 3}M\x1b[<32;32;{split}M\x1b[<0;32;{split}m")
            chat.until(lambda: "Compose" in chat.screen.display[split - 1],
                       "Dragging the divider did not restore the composer height")

            chat.size(40, 10)
            chat.header("# general")
            chat.expect("input", "aaaaaaaa")
            assert chat.screen.display[1][0] == lefttop
            assert chat.screen.display[-1][-1] == rightbottom
            chat.click(4, 5)
            chat.header("# dev")
            chat.click(4, 4)
            chat.header("# general")
            chat.size(cols, rows)
            chat.header("# general")
            chat.expect("input", "\u65e5after")
            chat.click(28, rows - 3)
            chat.send("\r")
            chat.expect("input", "Message")
            chat.until(lambda: "@ anna" in chat.screen.display[6],
                       "Direct Messages did not expand")
            chat.size(40, 5)
            chat.until(lambda: chat.screen.display[1][13] == "^",
                       "Channel scrollbar was covered by the divider")
            chat.click(14, 5)
            chat.until(lambda: "@ anna" in chat.screen.display[4][:13],
                       "The tree scrollbar did not respond to a click")
            chat.click(14, 2)
            chat.until(lambda: "@ anna" not in chat.screen.display[4][:13],
                       "The tree scrollbar did not scroll back up")
            chat.send("\x1b[<0;14;3M\x1b[<32;14;4M\x1b[<0;14;4m")
            chat.until(lambda: "@ anna" in chat.screen.display[4][:13],
                       "Dragging the tree scrollbar thumb did not scroll down")
            chat.click(14, 2)
            chat.until(lambda: "@ anna" not in chat.screen.display[4][:13],
                       "The tree scrollbar did not scroll back up after dragging")
            chat.send("\x1b[<65;14;3M")
            chat.until(lambda: "@ anna" in chat.screen.display[4][:13],
                       "Wheel over the tree scrollbar did not scroll down")
            chat.send("\x1b[<64;14;3M")
            chat.until(lambda: "@ anna" not in chat.screen.display[4][:13],
                       "Wheel over the tree scrollbar did not scroll up")
            chat.send("\x1b[<65;4;3M")
            chat.until(lambda: "@ anna" in chat.screen.display[4][:13],
                       "The channel tree did not scroll down")
            assert "# general" in chat.screen.display[2][14:]
            chat.size(cols, rows)
            chat.until(lambda: chat.screen.display[1][24] == lefttop, "Chat did not restore its frames")
            chat.send("\x1b[<0;24;5M\x1b[<32;30;5M\x1b[<0;30;5m")
            chat.until(lambda: chat.screen.display[1][30] == lefttop
                       and chat.screen.display[rows - 6][30] == lefttop,
                       "Dragging the tree divider did not move both right-hand panes")
            chat.send("\x1b[<0;30;5M\x1b[<32;24;5M\x1b[<0;24;5m")
            chat.until(lambda: chat.screen.display[1][24] == lefttop,
                       "Dragging back did not restore the tree width")
            chat.click(4, 4)
            chat.header("# general")
            chat.click(30, rows - 3)
            chat.send("channel draft\x1bOR")
            chat.header("Thread")
            thread_x = chat.screen.display[1].index("Thread")
            composer_y = rows - 6
            chat.until(lambda: "Reply" in chat.screen.display[composer_y][thread_x - 4:],
                       "The thread composer did not appear")
            assert "Compose" not in chat.screen.display[composer_y][:thread_x]
            assert chat.screen.display[-2][24] == leftbottom
            thread_frame_x = chat.screen.display[1].rindex(lefttop)
            active_frame = chat.screen.buffer[1][thread_frame_x].fg
            inactive_frame = chat.screen.buffer[1][24].fg
            assert active_frame != inactive_frame
            chat.expect("input", "Message")
            chat.send("thread draft\t")
            chat.until(lambda: "Compose" in chat.screen.display[composer_y][:thread_x],
                       "Tab did not move the composer under the channel")
            chat.expect("input", "channel draft")
            assert chat.screen.buffer[1][24].fg == active_frame
            assert chat.screen.buffer[1][thread_frame_x].fg == inactive_frame
            assert "Reply" not in chat.screen.display[composer_y][thread_x - 4:]
            chat.click(thread_x + 2, 4)
            chat.until(lambda: "Reply" in chat.screen.display[composer_y][thread_x - 4:],
                       "Clicking the thread did not move the composer under it")
            chat.expect("input", "thread draft")
            chat.send("\x05" + "\x7f" * len("thread draft") + "thread-only reply\r")
            chat.expect("feed", "thread-only reply")
            chat.expect("input", "Message")
            chat.send("\x1bOA")
            chat.until(lambda: "Edit message" in chat.screen.display[composer_y],
                       "Up did not start editing the last reply in the active thread")
            chat.expect("input", "thread-only reply")
            chat.send(" wip\t")
            chat.expect("input", "channel draft")
            chat.until(lambda: "Compose" in chat.screen.display[composer_y][:thread_x],
                       "The channel composer took over the edit of the thread")
            chat.send("\t")
            chat.expect("input", "reply wip")
            assert "Edit message" in chat.screen.display[composer_y]
            chat.click(30, 4)
            chat.expect("input", "channel draft")
            chat.click(thread_x + 2, 4)
            chat.expect("input", "reply wip")
            chat.click(4, 5)
            chat.header("# dev")
            chat.click(4, 4)
            chat.header("# general")
            chat.expect("input", "channel draft")
            chat.click(30, rows - 3)
            chat.send("\x1bOR")
            chat.expect("input", "reply wip")
            assert "Edit message" in chat.screen.display[composer_y]
            chat.send("\x05" + "\x7f" * len(" wip") + "!\r")
            chat.expect("feed", "thread-only reply!")
            chat.send("\x1b")
            chat.header("# general")
            chat.expect("input", "channel draft")
            assert "thread-only reply" not in chat.text("feed")
            chat.expect("feed", ">>> 1 reply")
            reply_row = next(y for y in range(2, rows - 7) if ">>> 1 reply" in chat.screen.display[y])
            reply_col = chat.screen.display[reply_row].index(">>> 1 reply")
            assert hue(chat.screen.buffer[reply_row][reply_col]) in ("magenta", "cyan")
            assert reply_col + len(">>> 1 reply") == cols - 4
            chat.send(f"\x1b[<35;{reply_col + 1};{reply_row + 1}M")
            chat.until(lambda: chat.screen.buffer[reply_row][reply_col].underscore,
                       "Reply counter was not underlined on hover")
            chat.send("\x1b[<35;3;4M")
            chat.until(lambda: not chat.screen.buffer[reply_row][reply_col].underscore,
                       "Reply counter stayed underlined after mouse left")
            chat.click(reply_col + 1, reply_row + 1)
            chat.header("Thread")
            chat.expect("feed", "thread-only reply")
            markdown = ("## Heading\n**bold** *italic* `a_b`\n[site](https://a.io)\n"
                        "- item\n> quote\n```c\n    **literal**\n```")
            chat.send(f"\x1b[200~{markdown}\x1b[201~\r")
            # A label shows the site of its link alone.
            chat.expect("feed", "Heading", "bold italic a_b", "site (a.io)",
                        "\u2022 item", "\u2502 quote", "    **literal**")
            formatted = next(y for y, line in enumerate(chat.screen.display) if "bold italic" in line)
            bold_x = chat.screen.display[formatted].index("bold italic")
            link_y = next(y for y, line in enumerate(chat.screen.display) if "site (a.io" in line)
            link_x = chat.cell_column(link_y, "site")
            assert bold(chat.screen.buffer[formatted][bold_x])
            assert chat.screen.buffer[link_y][link_x].underscore
            chat.click(link_x + 1, link_y + 1)
            chat.until(lambda: opened.exists() and opened.read_text() == "https://a.io\n",
                       "Clicking the Markdown label did not open its URL")

            bare = "http://b.io/x?a=1;z"
            unsafe = "[local](file:///etc/passwd)"
            chat.send(f"\x1b[200~{unsafe}\n{bare}.\x1b[201~\r")
            # A short address shows whole, with no scheme.
            chat.expect("feed", "local", "b.io/x?a=1;z.")
            for label in ("local", "b.io/x?a=1;z"):
                row = next(y for y, line in enumerate(chat.screen.display) if label in line)
                col = chat.cell_column(row, label)
                chat.click(col + 1, row + 1)
                # The message selected has a row more, which may move the rest.
                chat.expect("feed", "\u2705")
            chat.until(lambda: opened.read_text().splitlines() == ["https://a.io", bare],
                       "Bare URL or scheme filtering did not work")

            chat.click(cols - 12, rows - 3)
            target = "https://example.org/" + "z" * 40 + "/link-tail"
            chat.send(f"[{'wide ' * 12}end]({target})\r")
            chat.expect("feed", "end (example.org)")
            tail_y = next(y for y, line in enumerate(chat.screen.display) if "end (example" in line)
            tail_x = chat.cell_column(tail_y, "end (example")
            chat.click(tail_x + 1, tail_y + 1)
            chat.until(lambda: opened.read_text().splitlines() == ["https://a.io", bare, target],
                       "A wrapped link did not keep its original URL")
            # A long address shows the site and the end of the path, and opens whole.
            chat.send(f"{target}\r")
            chat.expect("feed", "example.org/…/link-t")
            tail_y = next(y for y, line in enumerate(chat.screen.display) if "example.org/…/" in line)
            tail_x = chat.cell_column(tail_y, "example.org/…/")
            chat.click(tail_x + 1, tail_y + 1)
            chat.until(lambda: opened.read_text().splitlines() == ["https://a.io", bare, target, target],
                       "A shortened link did not open its whole URL")
            # A copy of it with the mouse has the whole address too.
            end_y = tail_y + 1 if "ail" in chat.screen.display[tail_y + 1] else tail_y
            chat.send(f"\x1b[<0;{tail_x + 1};{tail_y + 1}M\x1b[<32;{tail_x + 25};{end_y + 1}M"
                      f"\x1b[<0;{tail_x + 25};{end_y + 1}m")
            chat.until(lambda: clip.exists() and clip.read_text(encoding="utf-8") == target,
                       "A copy of a shortened link did not take its whole URL")
            assert "```" not in chat.text("feed")
            styled_width = max(24, (cols - 26) // 3) - 4
            chat.send("**" + "a" * (styled_width - 1) + "\u65e5tail**\r")
            chat.expect("feed", "a" * (styled_width - 1), "\u65e5tail")
            wrap_y = next(y for y, line in enumerate(chat.screen.display) if "\u65e5tail" in line)
            wrap_x = chat.screen.display[wrap_y].index("\u65e5tail")
            assert bold(chat.screen.buffer[wrap_y][wrap_x])
            chat.send("\x1b")
            chat.header("# general")
            chat.expect("input", "channel draft")
            chat.send("\x05" + "\x7f" * len("channel draft"))
            chat.expect("input", "Message")
            chat.send("**preview bold**")
            chat.expect("input", "**preview bold**")
            button = chat.cell_column(rows - 6, "[MD]")
            chat.click(button + 1, rows - 5)
            chat.until(lambda: "Preview" in chat.screen.display[rows - 6],
                       "The MD button did not show the preview")
            preview_y = rows - 5
            chat.until(lambda: "preview bold" in chat.screen.display[preview_y],
                       "The draft was not rendered as Markdown")
            preview_x = chat.cell_column(preview_y, "preview bold")
            assert bold(chat.screen.buffer[preview_y][preview_x])
            assert "**" not in chat.screen.display[preview_y]
            chat.send("\x1b[20~")
            chat.expect("input", "**preview bold**")
            chat.send("\r")
            chat.expect("input", "Message")

            chat.send("\x1b[200~one\ntwo\nthree\nfour\nfive\x1b[201~")
            chat.until(lambda: "Compose" in chat.screen.display[rows - 8],
                       "The composer did not expand to fit five lines")
            draft = "\n".join(f"draft-{n:02}" for n in range(1, rows + 1))
            chat.send(f"\x1b[200~\n{draft}\x1b[201~")
            limit_y = rows - rows // 2 - 1
            chat.until(lambda: "Compose" in chat.screen.display[limit_y]
                       and f"draft-{rows:02}" in chat.screen.display[rows - 3],
                       "The composer did not stop at half the window")
            bar_x = cols - 2
            chat.until(lambda: chat.screen.buffer[limit_y + 1][bar_x].data == "^",
                       "An overflowing composer has no scrollbar")
            thumb_y = next(y for y in range(limit_y + 1, rows - 2)
                           if chat.screen.buffer[y][bar_x].data == "\u2588")
            chat.send(f"\x1b[<0;{bar_x + 1};{thumb_y + 1}M"
                      f"\x1b[<32;{bar_x + 1};{limit_y + 2}M"
                      f"\x1b[<0;{bar_x + 1};{limit_y + 2}m")
            chat.until(lambda: "draft-01" in "\n".join(chat.screen.display[limit_y + 1:]),
                       "Dragging the composer scrollbar did not reveal the start of the draft")
            chat.send("\r")
            chat.until(lambda: "Compose" in chat.screen.display[rows - 6],
                       "The composer did not shrink after sending the draft")
            chat.expect("input", "Message")
            chat.send("edit target\r")
            chat.expect("feed", "edit target")
            chat.expect("input", "Message")
            chat.send("\x1bOA")
            chat.until(lambda: "Edit message" in chat.screen.display[rows - 6],
                       "Up in an empty composer did not start editing")
            chat.expect("input", "edit target")
            chat.send(" corrected\r")
            chat.expect("feed", "edit target corrected")
            assert chat.text("feed").count("edit target") == 1
            chat.expect("input", "Message")

            chat.send("\x1bOA")
            chat.until(lambda: "Edit message" in chat.screen.display[rows - 6],
                       "Up did not reopen the edited message")
            chat.send(" discarded\x1b")
            chat.until(lambda: "Compose" in chat.screen.display[rows - 6],
                       "Escape did not cancel editing")
            chat.expect("input", "Message")
            assert "discarded" not in chat.text("feed")
            chat.send("latest message\r")
            chat.expect("feed", "latest message")
            chat.send("preserved draft")
            chat.expect("input", "preserved draft")
            edit_row = next(y for y, row in enumerate(chat.screen.display)
                            if "edit target corrected" in row)
            edit_col = chat.cell_column(edit_row, "edit target corrected")
            chat.click(edit_col + 1, edit_row + 1)
            chat.send("\x1bOS")
            chat.until(lambda: "Edit message" in chat.screen.display[rows - 6],
                       "F4 did not edit the selected earlier message")
            chat.expect("input", "edit target corrected")
            chat.send(" again\r")
            chat.expect("feed", "edit target corrected again", "latest message")
            chat.expect("input", "preserved draft")
            chat.send("\x05" + "\x7f" * len("preserved draft"))
            chat.expect("input", "Message")
            chat.send("keep this draft\x1bOA")
            chat.expect("input", "keep this draft")
            assert "Edit message" not in chat.screen.display[rows - 6]
            chat.send("\x05" + "\x7f" * len("keep this draft"))
            chat.expect("input", "Message")
            chat.click(4, 5)
            chat.header("# dev")
            chat.click(30, rows - 3)
            chat.send("edit without selection\r")
            chat.expect("feed", "edit without selection")
            chat.send("\x1bOS")
            chat.until(lambda: "Edit message" in chat.screen.display[rows - 6],
                       "F4 did not fall back to the last sent message")
            chat.expect("input", "edit without selection")
            chat.send("\x1b")
            chat.until(lambda: "Compose" in chat.screen.display[rows - 6],
                       "Escape did not leave the F4 editor")
            chat.click(4, 4)
            chat.header("# general")
            chat.click(30, rows - 3)
            chat.send("ab\x1bOD\x1b[17~")
            chat.until(lambda: any("\U0001f642" in row and "\U0001f602" in row
                                   for row in chat.screen.display),
                       "F6 did not open a row of emoji buttons")
            chat.until(lambda: any("\U0001f91d" in row for row in chat.screen.display),
                       "The last row of the emoji grid did not appear")
            picker_top = next(y for y, row in enumerate(chat.screen.display) if "Emoji · Search" in row)
            picker_left = chat.cell_column(picker_top, lefttop)
            assert chat.screen.buffer[picker_top][picker_left + 35].data == righttop
            for y in range(picker_top + 3, picker_top + 9):
                assert chat.screen.buffer[y][picker_left + 35].data == "\u2502"
                for x in range(picker_left + 3, picker_left + 32, 4):
                    assert chat.screen.buffer[y][x + 1].data == ""
            chat.send("\x1bOB\x1bOC\x1bOD\r")
            chat.expect("input", "a\U0001f642b")
            emoji_col = chat.cell_column(rows - 1, "6Emoji")
            chat.click(emoji_col + 1, rows)
            chat.until(lambda: any("\U0001f642" in row and "\U0001f602" in row
                                   for row in chat.screen.display),
                       "The emoji button did not open the grid")
            laugh_row = next(y for y, row in enumerate(chat.screen.display)
                             if "\U0001f642" in row and "\U0001f602" in row)
            laugh_col = chat.cell_column(laugh_row, "\U0001f602")
            chat.click(laugh_col + 1, laugh_row + 1)
            chat.expect("input", "a\U0001f642\U0001f602b")
            button = chat.cell_column(rows - 6, "[Emoji]")
            chat.click(button + 1, rows - 5)
            chat.until(lambda: any("Emoji" in row and "Search" in row for row in chat.screen.display),
                       "The grid did not reopen for searching")
            chat.send("rocket")
            chat.until(lambda: any("\U0001f680" in row and "\U0001f642" not in row
                                   for row in chat.screen.display),
                       "Search did not find the rocket")
            chat.send("\r")
            chat.expect("input", "a\U0001f642\U0001f602\U0001f680b")
            chat.send("\x1b[17~")
            chat.until(lambda: any("Emoji · Search" in row for row in chat.screen.display),
                       "The grid did not reopen before testing Escape")
            chat.send("\x1bOP")
            chat.until(lambda: any("Emoji help" in row for row in chat.screen.display),
                       "F1 did not open help inside the emoji picker")
            chat.send("\x1b[27u" if cols == 120 else "\x1b")
            chat.until(lambda: not any("Emoji help" in row for row in chat.screen.display)
                       and any("Emoji · Search" in row for row in chat.screen.display),
                       "Closing emoji help did not return to the picker")
            chat.send("\x1b")
            chat.until(lambda: not any("Emoji · Search" in row for row in chat.screen.display),
                       "Escape did not close the emoji grid")
            chat.expect("input", "a\U0001f642\U0001f602\U0001f680b")
            chat.send("\x1b[17~")
            chat.until(lambda: any("Emoji · Search" in row for row in chat.screen.display),
                       "The grid did not reopen before testing an outside click")
            chat.click(3, 4)
            chat.until(lambda: not any("Emoji · Search" in row for row in chat.screen.display),
                       "An outside click did not close the emoji grid")
            chat.expect("input", "a\U0001f642\U0001f602\U0001f680b")
            chat.send("\r")
            chat.expect("feed", "a\U0001f642\U0001f602\U0001f680b")
            chat.expect("input", "Message")
            chat.size(12, 3)
            chat.click(2, 3)
            chat.send("tiny")
            chat.until(lambda: "tiny" in chat.screen.display[-1], "Composer clipped at 12x3")
            assert all("# general" not in row for row in chat.screen.display)
            if cols == 120:
                chat.size(cols, rows)
                chat.until(lambda: "10Quit" in chat.screen.display[-1], "Keybar did not return after resizing")
            chat.finish(use_keybar=cols == 120)
            # The title the terminal had is given back.
            assert b"\x1b[23;0t" in chat.output
        finally:
            chat.close()


def exercise_custom(executable, skins):
    with tempfile.TemporaryDirectory() as home:
        data = Path(home) / "turbomost"
        (data / "skins").mkdir(parents=True)
        skin = (Path(skins) / "skins" / "default.ini").read_text(encoding="utf-8")
        for key, value in (("lefttop", "A"), ("vert", "!"), ("chatreply", "red;"),
                           ("chatselected", "green;"), ("chat-selected-char", "S"),
                           ("chat-bullet-char", "B")):
            skin, count = re.subn(rf"(?m)^(\s*{key} =).*$", rf"\1 {value}", skin, count=1)
            assert count == 1, key
        (data / "skins" / "custom.ini").write_text(skin, encoding="utf-8")
        (data / "ini").write_text("[turbomost]\nskin=custom\n", encoding="utf-8")
        (data / "keymap.ini").write_text("[chat]\nEmoji=f7; ctrl-o\nReply=\n[feed]\nTop=ctrl-t\n"
                                         "[emoji]\nHelp=f2\nDown=ctrl-n\n",
                                         encoding="utf-8")
        chat = Chat(executable, skins, 100, 24, home)
        try:
            chat.header("# general")
            assert chat.screen.display[1][24] == "A"
            chat.send("\x1b[200~- item\n> quote\x1b[201~\r")
            chat.expect("feed", "B item", "! quote")
            row = next(y for y, line in enumerate(chat.screen.display) if "B item" in line)
            chat.click(40, row + 1)
            chat.until(lambda: chat.screen.buffer[row][25].data == "S", "The skin did not set the marker")
            assert hue(chat.screen.buffer[row][25]) == "green"
            assert "7Emoji" in chat.screen.display[-1]
            assert "Reply" not in chat.screen.display[-1]
            bottom = chat.text("feed")
            chat.send("\x14")
            chat.until(lambda: chat.text("feed") != bottom, "The key of the keymap did not scroll the feed")
            chat.send("\x1bOF")
            chat.until(lambda: chat.text("feed") == bottom, "End did not scroll the feed back")
            chat.send("\x1bOP")
            chat.until(lambda: any("Insert an emoji" in row for row in chat.screen.display),
                       "F1 did not open help")
            text = "\n".join(chat.screen.display[2:-1])
            assert re.search(r"F7 +Insert an emoji", text), text
            assert "Reply to" not in text, text
            chat.send("\r")
            chat.until(lambda: not any("Insert an emoji" in row for row in chat.screen.display),
                       "Help did not close")
            chat.send("\x1b[18~")
            chat.until(lambda: any("Emoji · Search" in row for row in chat.screen.display),
                       "The emoji grid did not open")
            chat.send("\x1bOQ")
            chat.until(lambda: any("Emoji help" in row for row in chat.screen.display),
                       "The key of the keymap did not open the emoji help")
            text = "\n".join(chat.screen.display)
            assert re.search(r"Ctrl-n +Go from the search", text), text
            chat.send("\r")
            chat.until(lambda: not any("Emoji help" in row for row in chat.screen.display),
                       "The emoji help did not close")
            chat.send("\x0e\r")
            chat.expect("input", "\U0001f642")
            chat.send("\x7f")
            chat.expect("input", "Message")
            chat.click(40, row + 1)
            for key in ("\x1b[18~", "\x0f"):
                chat.send(key)
                chat.until(lambda: any("Emoji · Search" in row for row in chat.screen.display),
                           "The key of the keymap did not open the emoji grid")
                chat.send("\x1b")
                chat.until(lambda: not any("Emoji · Search" in row for row in chat.screen.display),
                           "Escape did not close the emoji grid")
            chat.send("\x1b[15~\x1bOR")
            chat.header("Thread")
            chat.send("answer\r")
            chat.expect("feed", "answer")
            chat.send("\x1b")
            chat.expect("feed", ">>> 1 reply")
            row = next(y for y, line in enumerate(chat.screen.display) if ">>> 1 reply" in line)
            assert hue(chat.screen.buffer[row][chat.cell_column(row, ">>>")]) == "red"
            chat.finish()
        finally:
            chat.close()


def exercise_learn(executable, skins):
    """The keys of a terminal that sends them in a way of its own."""
    with tempfile.TemporaryDirectory() as home:
        learned = Path(home) / "turbomost" / "term" / "xterm-256color"

        def start(cols, rows):
            chat = Chat(executable, skins, cols, rows, home)
            chat.header("# general")
            return chat

        def shown(text, present=True):
            chat.until(lambda: (text in "\n".join(chat.screen.display)) == present,
                       f"{text!r} is {'not ' if present else ''}on the screen")

        def place(text):
            y = next(y for y, line in enumerate(chat.screen.display) if text in line)
            return chat.cell_column(y, text) + 1, y + 1

        def learn(key, sequence, name=None):
            chat.click(*place(f"[{key}"))
            shown(f"Press {name or key} and wait")
            chat.send(sequence)
            shown("and wait", False)

        def dialog():
            chat.click(chat.cell_column(0, "Options") + 1, 1)
            shown("Learn keys...")
            chat.send("l")
            shown("Learn keys [xterm-256color]")

        chat = start(80, 24)
        try:
            dialog()
            # Esc learns nothing, the focus of the window is no key, a letter is not taken for F2.
            learn("F2", "\x1b")
            learn("F2", "\x1b[I\x1b[O\x1b[99~")
            shown("\\e[99~")
            learn("F3", "a")
            shown("Cannot accept this key")
            chat.send("\r")
            shown("Cannot accept this key", False)
            # A key and the same one with Ctrl are both kept.
            learn("Left", "\x1b[98~")
            chat.click(*place("] Ctrl"))
            shown("\\e[98~", False)
            learn("Left", "\x1b[97~", "ctrl-Left")
            shown("\\e[97~")
            # The sequence of another key is asked about; No leaves it there.
            learn("Right", "\x1b[97~", "ctrl-Right")
            shown("already assigned")
            chat.send("n")
            shown("already assigned", False)
            # A key removed and learned again is kept.
            chat.click(*place("] Ctrl"))
            shown("\\e[98~")
            learn("F4", "\x1b[96~")
            chat.send("\x1b[3~")
            shown("\\e[96~", False)
            learn("F4", "\x1b[96~")
            shown("\\e[96~")
            # A key the terminal keeps for itself
            chat.click(*place("[F5"))
            shown("Press F5 and wait")
            time.sleep(4)
            shown("The terminal sent nothing for F5")
            chat.send("\r")
            shown("The terminal sent nothing", False)
            chat.click(*place("Save"))
            shown("Learn keys [", False)
            lines = learned.read_text(encoding="utf-8")
            for name, number in (("f2", 99), ("left", 98), ("ctrl-left", 97), ("f4", 96)):
                assert re.search(rf"^{name}=\\\\e\[{number}~$", lines, re.M), lines
            assert "f3" not in lines and "ctrl-right" not in lines, lines
            chat.finish()
        finally:
            chat.close()

        # They work after a new start; a key removed is gone from the file. This terminal has the
        # keyboard protocol of kitty, where Esc is a longer sequence.
        chat = start(120, 40)
        try:
            chat.send("\x1b[99~")
            shown("Sign in to a server...")
            chat.send("\x1b[27u")
            shown("Sign in to a server...", False)
            chat.send("ab\x1b[98~X")
            chat.expect("input", "aXb")
            dialog()
            # Num Lock and Caps Lock are no part of a key.
            learn("F12", "\x1b[24;129~")
            shown("[F12  ] \\e[24~ ")
            for name in ("Ctrl", "Shift"):
                chat.click(*place("] " + name))
            learn("Left", "\x1b[1;134D", "ctrl-shift-Left")
            shown("[Left ] \\e[1;6D ")
            learn("Right", "\x1b[1;198C", "ctrl-shift-Right")
            shown("[Right] \\e[1;6C ")
            for name in ("Ctrl", "Shift"):
                chat.click(*place("] " + name))
            shown("[Left ] \\e[98~")
            chat.click(*place("[F4"))
            shown("Press F4 and wait")
            chat.send("\x1b[27u")
            shown("and wait", False)
            chat.send("\x1b[3~")
            shown("\\e[96~", False)
            chat.click(*place("Save"))
            shown("Learn keys [", False)
            lines = learned.read_text(encoding="utf-8")
            assert "f4" not in lines and "f2" in lines, lines
            assert "ctrl-shift-left=\\\\e[1;6D\n" in lines, lines
            chat.finish()
        finally:
            chat.close()


def exercise_alert(executable, skins):
    """A message of a webhook, all of it in an attachment."""
    with tempfile.TemporaryDirectory() as home:
        opened = Path(home) / "opened"
        launcher = Path(home) / "bin" / "xdg-open"
        launcher.parent.mkdir()
        launcher.write_text('#!/bin/sh\necho "$@" >> "$HOME/opened"\n', encoding="utf-8")
        launcher.chmod(0o700)
        clip = Path(home) / "turbomost" / "clipboard"
        chat = Chat(executable, skins, 120, 40, home)

        def shown(text, present=True):
            chat.until(lambda: (text in "\n".join(chat.screen.display)) == present,
                       f"{text!r} is {'not ' if present else ''}on the screen")

        try:
            chat.header("# general")
            chat.click(6, 5)
            chat.header("# dev")
            # The alert of a webhook: its name, the bar in its color, the long text cut short
            place = lambda text: next((chat.cell_column(y, text) + 1, y + 1)
                                      for y, line in enumerate(chat.screen.display) if text in line)
            shown("Grafana [bot]")
            shown("... 3 more lines (show more)")
            shown("\u258c Grafana v13.1.0")
            shown("last-label", False)
            bar_x, bar_y = place("\u258c Grafana v13.1.0")
            assert chat.screen.buffer[bar_y - 1][bar_x - 1].fg not in ("default", "white"), \
                chat.screen.buffer[bar_y - 1][bar_x - 1]
            chat.click(*place("(show more)"))
            shown("zone = last-label")
            shown("more lines", False)
            chat.click(*place("Show less"))
            shown("last-label", False)
            # The title opens its page.
            chat.click(*place("CosmosDB"))
            chat.until(lambda: opened.exists() and "grafana.example.com/alert/1" in opened.read_text(),
                       "The title of the alert did not open its page")
            # A link that could pass for a button of the feed is none.
            x, y = place("Runbook")
            assert not chat.screen.buffer[y - 1][x - 1].underscore
            assert chat.screen.buffer[place("CosmosDB")[1] - 1][place("CosmosDB")[0] - 1].underscore
            # The search finds a line that is not shown, and shows it.
            chat.send("\x1b[18~last-label")
            shown("zone = last-label")
            chat.send("\x1b")
            shown("/last-label", False)
            chat.click(*place("Show less"))
            shown("last-label", False)
            # A copy has the whole of it, the mouse takes no button.
            time.sleep(0.6)  # the next click is no second one of a double click
            chat.click(*place("cloud = yazure"))
            chat.send("\x1b[2;5~")
            chat.until(lambda: clip.exists() and "last-label" in clip.read_text(encoding="utf-8"),
                       "The message copied has no attachment")
            x, y = place("resource = cosmongo")
            end_x, end_y = place("Grafana v13.1.0")
            chat.send(f"\x1b[<0;{x};{y}M\x1b[<32;{end_x + 14};{end_y}M\x1b[<0;{end_x + 14};{end_y}m")
            chat.until(lambda: "more lines" not in clip.read_text(encoding="utf-8")
                       and clip.read_text(encoding="utf-8").startswith("resource = cosmongo\n")
                       and clip.read_text(encoding="utf-8").endswith("Grafana v13.1.0"),
                       "The text selected is not the one of the alert")
            # The text selected is not at the same place of a message that opens.
            chat.click(*place("(show more)"))
            shown("last-label")
            x, y = place("last-label")
            assert chat.screen.buffer[y - 1][x - 1].bg == chat.screen.buffer[y - 1][x + 30].bg
            chat.finish()
        finally:
            chat.close()

        # In a feed shorter than the message the search goes to the line found.
        chat = Chat(executable, skins, 80, 16, home)
        try:
            chat.header("# general")
            chat.click(6, 5)
            chat.header("# dev")
            chat.send("\x1b[18~last-label")
            shown("zone = last-label")
            chat.finish()
        finally:
            chat.close()


def exercise_react(executable, skins):
    """Reactions put and taken away: with a click, with the + and with Alt-R."""
    with tempfile.TemporaryDirectory() as home:
        clip = Path(home) / "turbomost" / "clipboard"
        chat = Chat(executable, skins, 120, 40, home)

        def shown(text, present=True):
            # A wide character has an empty cell after it in some versions of pyte.
            chat.until(lambda: (text in "\n".join(chat.screen.display)) == present,
                       f"{text!r} is {'not ' if present else ''}on the screen")

        def place(text):
            y = next(y for y, line in enumerate(chat.screen.display) if text in line)
            cells = [chat.screen.buffer[y][x].data for x in range(chat.screen.columns)]
            x = next(x for x in range(len(cells)) if "".join(cells[x:]).startswith(text))
            return x + 1, y + 1

        def click(text):
            chat.click(*place(text))
            time.sleep(0.6)  # the next one is no second click of a double one

        try:
            chat.header("# general")
            chat.click(6, 5)
            chat.header("# dev")
            shown("[😕 2]  👍 1")
            offers = "👍  ✅  😄  🎉  ❤  +"
            shown(offers, False)

            def offer(symbol):
                """Click one of the offers, which are at the right."""
                x, y = place(offers)
                cells = [chat.screen.buffer[y - 1][i].data for i in range(x - 1, chat.screen.columns)]
                chat.click(x + cells.index(symbol), y)
                time.sleep(0.6)

            # The message selected offers the usual ones at its right, and what it has stays.
            click("Кто сломал")
            shown(offers)
            assert place(offers)[1] == place("😕 2")[1] and place("❤")[0] > 110
            # The own one goes, that of another is joined.
            click("[😕 2]")
            shown("😕 1  👍 1 ")
            click("👍 1")
            shown("😕 1  [👍 2]")
            offer("🎉")
            shown("😕 1  [👍 2]  [🎉 1]")
            # The offers are the same ones whatever is there, and one of them given goes with a click.
            shown(offers)
            offer("👍")
            shown("😕 1  👍 1  [🎉 1]")
            offer("👍")
            shown("😕 1  [👍 2]  [🎉 1]")
            # Two quick clicks on one are one, and open no thread.
            x, y = place("🎉 1")
            chat.click(x, y)
            chat.click(x, y)
            shown("🎉 1", False)
            time.sleep(0.6)
            assert "Thread | Esc" not in "\n".join(chat.screen.display)
            assert "🎉 1" not in "\n".join(chat.screen.display)
            offer("🎉")
            shown("[🎉 1]")
            # The + has the rest; thumbs up that is there already stays one.
            offer("+")
            shown("Emoji · Search")
            chat.send("rocket\r")
            shown("[🎉 1]  [🚀 1]")
            chat.send("\x1br")
            shown("Emoji · Search")
            chat.send("thumbs up\r")
            shown("Emoji · Search", False)
            shown("😕 1  [👍 2]  [🎉 1]  [🚀 1]")
            # Esc chooses none.
            chat.send("\x1br")
            shown("Emoji · Search")
            chat.send("\x1b")
            shown("Emoji · Search", False)
            # Another message: the offers go to the last line of it, and no line moves.
            chat.click(4, 4)
            chat.header("# general")
            shown("boris")
            rows = [line[26:] for line in chat.screen.display[:32]]
            click("Длинное")
            shown("👍  ✅  😄  🎉  ❤  +")
            assert "\n".join(chat.screen.display).count("🎉") == 1
            y = place("👍  ✅")[1] - 1
            assert "разрывая слова." in chat.screen.display[y], chat.screen.display[y]
            for i in range(32):
                text = lambda line: line.split("👍  ✅")[0].rstrip("│█^v ")
                assert text(chat.screen.display[i][26:]) == text(rows[i]), (i, rows[i])
            # One click gives it, and the second click of a double one gives nothing.
            offer("🎉")
            shown("[🎉 1]")
            click("[🎉 1]")
            shown("[🎉 1]", False)
            click("Всем привет")
            x, y = place("ninja: build")
            chat.click(x, y)
            chat.click(x, y)
            shown("Thread | Esc")
            shown(" 1]", False)
            chat.send("\x1b")
            shown("Thread | Esc", False)
            # Two clicks on an empty line are for no message.
            click("Всем привет")
            y = place("boris  ")[1] - 1
            chat.click(80, y)
            chat.click(80, y)
            time.sleep(0.6)
            chat.read(0.1)
            assert "Thread | Esc" not in "\n".join(chat.screen.display)
            # The line of the search is over the offers: a click on it gives none.
            click("日本語")
            x, y = place(offers)
            chat.send("\x1b[18~")
            shown(offers, False)
            chat.click(x, y)
            time.sleep(0.6)
            chat.send("\x1b")
            shown(offers)
            assert "👍 1" not in "\n".join(chat.screen.display)
            # Beside a thread the first click on a message brings the composer of the channel: the
            # second one opens the thread of that message, whatever is under the mouse then.
            time.sleep(1.2)  # the Esc before is alone
            thread = lambda: "\n".join(line[86:] for line in chat.screen.display)
            for first, other in (("ninja: build", "сообщение 8"), ("сообщение 8", "Всем привет"),
                                 ("Всем привет", "ninja: build"), ("ninja: build", "Всем привет")):
                if "Thread | Esc" not in thread():
                    x, y = place(first)
                    chat.click(x, y)
                    chat.click(x, y)
                chat.until(lambda: first in thread(), f"No thread of {first}")
                chat.settle()
                x, y = place(other)
                chat.click(x, y)
                chat.click(x, y)
                chat.until(lambda: other in thread() and first not in thread(), f"No thread of {other}")
                chat.settle()
                chat.send("\x1b")
                shown("Thread | Esc", False)
                chat.settle()
            # One click: the message stays under the mouse.
            x, y = place("ninja: build")
            chat.click(x, y)
            chat.click(x, y)
            shown("Thread | Esc")
            chat.settle()
            x, y = place("сообщение 8")
            chat.click(x, y)
            shown("Compose")
            chat.settle()
            assert place("сообщение 8") == (x, y), (place("сообщение 8"), x, y)
            # With the thread closed the feed is at its end again.
            chat.send("\x1b")
            shown("Thread | Esc", False)
            shown("日本語 тоже")
            chat.settle()
            # With no place at the right of any line they have a line of their own.
            chat.click(60, 37)
            chat.send("short\r")
            shown("short")
            chat.send("x" * 90 + "\r")
            shown("x" * 90)
            click("x" * 90)
            chat.until(lambda: place("👍  ✅")[1] == place("x" * 90)[1] + 1,
                       "The offers have no line of their own")
            click("short")
            chat.until(lambda: place("👍  ✅")[1] == place("short")[1], "The offers are not at the line")
            chat.click(6, 5)
            chat.header("# dev")
            # The + is no text of the message.
            x, y = place("😕 1")
            chat.send(f"\x1b[<0;{x};{y}M\x1b[<32;{x + 30};{y}M\x1b[<0;{x + 30};{y}m")
            chat.until(lambda: clip.exists() and "👍 2" in clip.read_text(encoding="utf-8"), "Not copied")
            assert not set("+✅😄❤") & set(clip.read_text(encoding="utf-8")), clip.read_text(encoding="utf-8")
            chat.finish()
        finally:
            chat.close()


def exercise_commands(executable, skins):
    """Slash commands: their list, one that is run, one that is not known."""
    with tempfile.TemporaryDirectory() as home:
        chat = Chat(executable, skins, 120, 40, home)

        def shown(text, present=True):
            chat.until(lambda: (text in "\n".join(chat.screen.display)) == present,
                       f"{text!r} is {'not ' if present else ''}on the screen")

        composer = lambda: chat.screen.display[35][25:].rstrip("\u2502 ")
        try:
            chat.header("# general")
            # All of them at the slash, fewer as the name is typed; Tab completes.
            chat.send("/")
            shown("/away  Set your status away")
            shown("/me    Do an action  [message]")
            chat.send("m")
            shown("/away  Set", False)
            shown("/msg  Send a direct message  @[username] 'message'")
            chat.send("s\t")
            shown("/msg  Send", False)
            chat.until(lambda: composer() == "/msg", "Tab did not complete the command")
            # Not known: the text stays to be put right.
            chat.send("@anna hi\r")
            shown("There is no command /msg.")
            shown("put a space before it")
            chat.send("\r")
            shown("There is no command", False)
            chat.until(lambda: composer() == "/msg @anna hi", "The text of the command is lost")
            assert "/msg @anna hi" not in "\n".join(chat.screen.display[:32])
            # With a space before it, it is a message.
            chat.send("\x01\x1b[3~ /msg is a command\r")
            chat.expect("feed", "/msg is a command")
            # One typed whole is run with Enter; what it says is for the user alone.
            chat.send("/away")
            shown("/away  Set your status away")
            chat.send("\r")
            shown("System (only you)")
            chat.expect("feed", "You are now away")
            chat.until(lambda: composer() == "Message", "The composer is not empty")
            # It cannot be reacted to or taken away, and has no thread.
            y = next(y for y, line in enumerate(chat.screen.display) if "You are now away" in line)
            chat.click(30, y + 1)
            chat.settle()
            assert "\u2705" not in "\n".join(chat.screen.display)
            chat.send("\x1bOR")
            chat.settle(0.3)
            assert "Thread | Esc" not in "\n".join(chat.screen.display)
            chat.send("\x1b[3~")
            shown("You can only delete your own messages.")
            chat.send("\r")
            shown("You can only delete", False)
            # In a thread the answer is there. A slash in the middle lists nothing.
            y = next(y for y, line in enumerate(chat.screen.display) if "ninja: build" in line)
            chat.click(30, y + 1)
            chat.send("\x1bOR")
            shown("Thread | Esc")
            # Beside the thread the bar of the feed is on its frame, not in its last column.
            chat.size(120, 22)
            os.kill(chat.process.pid, signal.SIGWINCH)
            chat.until(lambda: "\u256e\u256d" in chat.screen.display[1] and "^" in "".join(chat.screen.display),
                       "No bar after the resize")
            chat.settle(0.3)
            # The bar is next to the frame of the thread, with no frame of the feed between them.
            rows = chat.screen.display[2:20]
            assert any("^\u2502 \u2500" in line for line in rows), "\n".join(rows)
            assert not any(("\u2588\u2502\u2502" in line or "^\u2502\u2502" in line) for line in rows)
            chat.size(120, 40)
            os.kill(chat.process.pid, signal.SIGWINCH)
            chat.until(lambda: "Reply" in chat.screen.display[34], "No size back")
            chat.settle(0.3)
            chat.send("a /")
            chat.settle(0.3)
            assert "Set your status" not in "\n".join(chat.screen.display)
            chat.send("\x7f\x7f\x7f/away\r")
            chat.until(lambda: any("You are now away" in line[86:] for line in chat.screen.display),
                       "The answer is not in the thread")
            assert "1 reply" not in "\n".join(chat.screen.display)
            # A list longer and wider than its place keeps its bar in the frame.
            edge = [line[-1] for line in chat.screen.display[1:39]]
            chat.send(":face")
            shown(":facepalm:")
            chat.settle(0.3)
            # An old pyte takes the width of this one wrong.
            assert all(line[-1] == was for line, was in zip(chat.screen.display[1:39], edge)
                       if "\U0001fae4" not in line)
            assert any(line[-2] == "v" for line in chat.screen.display[1:34]), "The list has no bar"
            chat.send("\x1b")
            shown(":facepalm:", False)

            # The left frame of the thread moves the line between it and the channel.
            def thread_edge():
                return chat.screen.display[1].index("╭", 30)

            edge = thread_edge()
            chat.send(f"\x1b[<0;{edge + 1};10M\x1b[<32;{edge - 9};10M\x1b[<0;{edge - 9};10m")
            chat.until(lambda: thread_edge() == edge - 10, "Dragging did not move the frame of the thread")
            # Past the end it stops, and turns back at once.
            chat.send(f"\x1b[<0;{edge - 9};10M\x1b[<32;{edge + 60};10M\x1b[<32;{edge - 4};10M"
                      f"\x1b[<0;{edge - 4};10m")
            chat.until(lambda: thread_edge() == edge - 5, "The frame did not turn back at once")

            # The members beside the thread: the right frame of the pane is in its color all along.
            chat.send("\x1bm")
            chat.until(lambda: "Members" in chat.screen.display[1], "No members")
            frame_x = thread_edge() - 1
            # The channel written in has a frame of another color than that of the thread.
            chat.send("\t")
            chat.until(lambda: chat.screen.buffer[1][frame_x].fg != chat.screen.buffer[1][frame_x + 1].fg,
                       "The members are not in focus")
            chat.settle(0.3)
            color = chat.screen.buffer[1][frame_x].fg
            column = [chat.screen.buffer[y][frame_x] for y in range(2, 30)]
            assert all(c.data == "│" and c.fg == color for c in column), \
                [(c.data, c.fg) for c in column]
            chat.finish()
        finally:
            chat.close()


class ThreadsChat(Chat):
    demo = "threads"


class PresenceChat(Chat):
    demo = "presence"


def exercise_presence(executable, skins):
    """Who is here, in the tree, the title and the members, and who is typing."""
    with tempfile.TemporaryDirectory() as home:
        chat = PresenceChat(executable, skins, 120, 40, home)

        def shown(text, present=True):
            chat.until(lambda: (text in "\n".join(chat.screen.display)) == present,
                       f"{text!r} is {'not ' if present else ''}on the screen")

        try:
            chat.header("# general")
            # In the tree the sign of the status is at the right edge, in a color of its own.
            shown("\u2776 @ anna")
            y = next(y for y, line in enumerate(chat.screen.display) if "@ anna" in line)
            assert chat.screen.display[y][:23].rstrip().endswith("\u25cf"), chat.screen.display[y]
            assert "~" not in chat.screen.display[y][:23]
            x = chat.screen.display[y].index("\u25cf")
            assert chat.screen.buffer[y][x].fg != chat.screen.buffer[y][x - 15].fg
            # The members: those who are here first
            chat.send("\x1bm")
            shown("Борис Петров (Боб)")
            rows = [line[24:] for line in chat.screen.display]
            boris = next(line for line in rows if "boris" in line and "Борис" in line)
            anna = next(line for line in rows if "anna" in line and "Анна" in line)
            # Both are round, here and away told by the color.
            assert "\u25cf" in boris and "\u25cf" in anna
            assert rows.index(boris) < rows.index(anna)
            by, ay = rows.index(boris), rows.index(anna)
            assert (chat.screen.buffer[by][24 + boris.index("\u25cf")].fg
                    != chat.screen.buffer[ay][24 + anna.index("\u25cf")].fg)
            # The own status has no server here.
            chat.click(chat.cell_column(0, "Options") + 1, 1)
            shown("My status...")
            chat.send("m")
            shown("There is no connection in the demo.")
            chat.send("\r")
            shown("There is no connection", False)
            # The title tells it in words, and the frame under the feed who is typing.
            chat.click(4, 7)
            chat.header("@ anna \u25cf away")
            shown("[ Messages ]")
            y = next(y for y, line in enumerate(chat.screen.display) if "anna is typing..." in line)
            assert chat.screen.display[y].startswith("\u2502") and chat.screen.display[y].endswith("\u256f")
            assert "Compose" in chat.screen.display[y + 1]
            chat.click(4, 4)
            chat.header("# general")
            shown("is typing", False)
            chat.finish()
        finally:
            chat.close()


def exercise_scheduled(executable, skins):
    """Messages sent later: the time in fields with a mask, the list, and the demo sending them."""
    with tempfile.TemporaryDirectory() as home:
        chat = Chat(executable, skins, 120, 40, home)
        screen = lambda: "\n".join(chat.screen.display)

        def shown(text, present=True):
            chat.until(lambda: (text in screen()) == present,
                       f"{text!r} is {'not ' if present else ''}on the screen")

        def menu(name, letter, item):
            chat.click(chat.cell_column(0, name) + 1, 1)
            shown(item)
            chat.send(letter)

        def field(name):
            # Not there for a moment while the window is drawn again
            row = next((line for line in chat.screen.display if "Time:" in line and name in line), None)
            return row[row.index(name) + len(name):].split()[0] if row is not None else ""

        try:
            chat.header("# general")
            # A link to a message, and to its thread: the demo has none to give.
            shown("Всем привет")
            y = next(y for y, line in enumerate(chat.screen.display) if "Всем привет" in line)
            chat.click(30, y + 1)
            chat.settle()
            for letter, item in (("k", "Copy link to message"), ("y", "Copy link to thread")):
                menu("Message", letter, item)
                shown("The messages of the demo have no links.")
                chat.send("\r")
                shown("The messages of the demo have no links.", False)
            # The [i] on the frame of the channel, before its name, and the link to the channel
            top = chat.screen.display[1]
            assert re.search(r"╭\[.\] # general ", top), top
            # Yellow, apart from the frame
            info = chat.screen.buffer[1][top.index("╭[") + 2]
            assert hue(info) in ("yellow", "brown") and bold(info), info
            chat.click(top.index("╭[") + 3, 2)
            shown("Copy link")
            chat.send("\r")
            shown("The channels of the demo have no links.")
            chat.send("\r")
            shown("The channels of the demo have no links.", False)
            # A click past the list closes it, as a menu.
            chat.click(top.index("╭[") + 3, 2)
            shown("Edit header...")
            assert "│ Notifications... │" in screen(), screen()
            chat.click(110, 30)
            shown("Edit header...", False)
            # The header of the channel, second in the list
            chat.click(top.index("╭[") + 3, 2)
            shown("Edit header...")
            # A click on an item chooses it, as in a menu.
            item_y = next(y for y, line in enumerate(chat.screen.display) if "Edit header..." in line)
            chat.click(chat.screen.display[item_y].index("Edit header...") + 2, item_y + 1)
            shown("The header of a channel of the demo cannot be changed.")
            chat.send("\r")
            shown("The header of a channel of the demo cannot be changed.", False)
            # The [i] of the thread open, before its title
            chat.send("\x1bOR")
            shown("Thread | Esc")
            top = chat.screen.display[1]
            assert re.search(r"╭\[.\] Thread \| Esc", top), top
            for item, answer in (("Copy link", "The messages of the demo have no links."),
                                 ("Mark as unread", "Follow the thread first."),
                                 ("Follow or unfollow", "This server has no threads to follow.")):
                chat.click(top.rindex("╭[") + 3, 2)
                shown("Follow or unfollow")
                item_y = next(y for y, line in enumerate(chat.screen.display) if "│ " + item in line)
                chat.click(chat.screen.display[item_y].rindex("│ " + item) + 4, item_y + 1)
                shown(answer)
                chat.send("\r")
                shown(answer, False)
            chat.send("\x1b")
            shown("Thread | Esc", False)
            # The header of the channel, a line in its frame over the messages; hidden and shown again
            dev_y = next(y for y, line in enumerate(chat.screen.display) if "# dev" in line)
            chat.click(chat.screen.display[dev_y].index("# dev") + 3, dev_y + 1)
            chat.header("# dev")
            shown("Дежурный: @boris")
            header_y = next(y for y, line in enumerate(chat.screen.display) if "Сборка и релизы" in line)
            assert header_y == 2 and "│ Сборка и релизы" in chat.screen.display[header_y], screen()
            top = chat.screen.display[1]
            chat.click(top.index("╭[") + 3, 2)
            shown("Hide header")
            item_y = next(y for y, line in enumerate(chat.screen.display) if "│ Hide header" in line)
            chat.click(chat.screen.display[item_y].index("Hide header") + 2, item_y + 1)
            shown("Сборка и релизы", False)
            chat.click(top.index("╭[") + 3, 2)
            shown("Show header")
            chat.send("\x1b")
            shown("Show header", False)
            menu("View", "a", "Channel header")
            shown("Сборка и релизы")
            # Over it, a line to the messages, joined to the frame
            assert "├──" in chat.screen.display[4], screen()
            # A double click on the top of the frame hides it, and another shows it.
            title_x = chat.screen.display[1].index("# dev") + 12
            chat.click(title_x, 2)
            chat.click(title_x, 2)
            shown("Сборка и релизы", False)
            chat.click(title_x, 2)
            chat.click(title_x, 2)
            shown("Сборка и релизы")
            chat.click(4, 4)
            chat.header("# general")
            # Back to the composer, which the click on the message took the focus from
            y = next(y for y, line in enumerate(chat.screen.display) if "Compose" in line)
            chat.click(30, y + 2)
            chat.settle()
            # F1 tells of the commands with no key, where there is room
            chat.send("\x1bOP")
            shown('Read more about Scheduled messages in "scheduled-messages.md"')
            chat.send("\r")
            shown("Read more about", False)
            chat.send("later text")
            chat.expect("input", "later text")
            menu("Message", "l", "Schedule message...")
            shown("Time:")
            assert "Date:" in screen()
            # From now, and tomorrow in the morning of the setting
            assert all(b in screen() for b in ("[ +15m ]", "[ +1h ]", "[ +1d ]", "[ Tom 09:00 ]")), screen()
            # The time now under the fields, to be seen against the one chosen
            assert re.search(r"Now: +\d+ \w+ \d{4}, \d\d:\d\d", screen()), screen()
            assert re.search(r"Will send: +\d+ \w+ \d{4}, \d\d:\d\d", screen()), screen()
            # Digits only, in their bounds: no hour begins with 3, and a minute is 59 at most.
            chat.send("0930")
            chat.until(lambda: field("Time:") == "09:30", "The time was not typed")
            chat.send("\x1bOH3")
            chat.settle(0.3)
            assert field("Time:") == "09:30", field("Time:")
            # A day gone by is not taken.
            chat.send("\t01012020")
            chat.until(lambda: field("Date:") == "01.01.2020", "The date was not typed")
            shown("This time has passed.")
            chat.send("\r")
            chat.settle(0.3)
            assert "Time:" in screen()
            # There is no 31st of February.
            chat.send("\x1bOH31022099")
            shown("There is no such day.")
            chat.send("\x1bOH01")
            shown("Feb 2099, 09:30")
            # The arrows carry: the last minute of a day and one more is the next day.
            chat.send("\x1b[Z\x1bOH2359")
            chat.until(lambda: field("Time:") == "23:59", "The time was not typed")
            chat.send("\x1bOD\x1b[A")
            chat.until(lambda: field("Time:") == "00:00" and field("Date:") == "02.02.2099",
                       "The minute did not carry to the next day")
            chat.send("\r")
            shown("Time:", False)
            chat.until(lambda: "later text" not in chat.text("input"), "The composer was not emptied")
            shown("Scheduled")

            # The list: another text, then sent now
            menu("View", "h", "Scheduled messages")
            shown("Scheduled messages")
            shown("later text")
            assert "local" in screen()
            # Who sends them, and where they are kept
            shown("Sent by: turbomost (the demo) · ~/turbomost/scheduled.json")  # XDG_DATA_HOME is the home here
            chat.send("\r")
            shown("Scheduled message")
            chat.send("new ")
            chat.send("\t\r")
            shown("new later text")
            chat.send("\x1b[15~")
            shown("No scheduled messages")
            chat.send("\x1b")
            shown("Scheduled messages", False)
            chat.expect("feed", "new later text")

            # One more, taken away from the list
            chat.send("gone")
            chat.expect("input", "gone")
            menu("Message", "l", "Schedule message...")
            shown("Time:")
            chat.send("\r")
            shown("Time:", False)
            menu("View", "h", "Scheduled messages")
            shown("gone")
            chat.send("\x1b[19~")
            shown("Delete the scheduled message?")
            chat.send("\r")
            shown("No scheduled messages")
            chat.send("\x1b")
            shown("Scheduled messages", False)
            assert "gone" not in chat.text("feed")
            # Recent mentions: those of the user on all servers, and Enter opens the one chosen
            menu("View", "n", "Recent mentions")
            shown("посмотри, пожалуйста, релиз")
            # The one after the channel was seen last is not read: marked, and counted
            shown("Found: 2, unread: 1. Enter opens the message")
            unread_line = next(line for line in chat.screen.display if "и ещё один вопрос" in line)
            read_line = next(line for line in chat.screen.display if "посмотри, пожалуйста" in line)
            assert "\u25cf" in unread_line and "\u25cf" not in read_line, (unread_line, read_line)
            chat.send("\r")
            shown("Recent mentions", False)
            chat.header("# dev")
            # The mention of the user stands out of the text around it.
            mention = "@" + pwd.getpwuid(os.getuid()).pw_name
            chat.until(lambda: any(mention + ", посмотри" in line for line in chat.screen.display), "No mention")
            y = next(y for y, line in enumerate(chat.screen.display) if mention + ", посмотри" in line)
            x = chat.screen.display[y].index(mention)
            cells = chat.screen.buffer[y]
            assert (cells[x].fg, cells[x].bold) != (cells[x + len(mention) + 2].fg, cells[x + len(mention) + 2].bold), \
                (chat.screen.display[y], [(c.data, c.fg, c.bg, c.bold) for c in (cells[x], cells[x + len(mention) + 2])])
            chat.click(4, 4)
            chat.header("# general")
            # Alt-n goes first to what is written to the user, the conversation with anna, past # dev
            # above it with messages to no one in particular; then to those.
            chat.header("# general")
            chat.send("\x1bn")
            chat.header("@ anna")
            chat.send("\x1bn")
            chat.header("# dev")
            # A message pinned to the channel and saved: marked under it, and in the lists of them
            y = next(y for y, line in enumerate(chat.screen.display) if "Кто сломал сборку?" in line)
            chat.click(chat.cell_column(y, "Кто сломал сборку?") + 2, y + 1)
            menu("Message", "u", "Pin or unpin")
            shown("\U0001f4cc")
            menu("Message", "v", "Save or unsave")
            shown("\U0001f4cc  \u2691")
            menu("Channel", "m", "Pinned messages")
            shown("Found: 1. Enter opens the message")
            chat.send("\x1b")
            shown("Found: 1", False)
            menu("View", "v", "Saved messages")
            shown("Found: 1. Enter opens the message")
            chat.send("\r")
            shown("Saved messages", False)
            chat.header("# dev")
            menu("Message", "u", "Pin or unpin")
            shown("\U0001f4cc", False)
            shown("\u2691")
            menu("Channel", "m", "Pinned messages")
            shown("No pinned messages")
            chat.send("\x1b")
            shown("No pinned messages", False)
            chat.finish()
        finally:
            chat.close()


def exercise_threads(executable, skins):
    """The threads followed: their list in place of the messages, and one of them beside it."""
    with tempfile.TemporaryDirectory() as home:
        chat = ThreadsChat(executable, skins, 120, 40, home)

        def shown(text, present=True):
            chat.until(lambda: (text in "\n".join(chat.screen.display)) == present,
                       f"{text!r} is {'not ' if present else ''}on the screen")

        def click(text):
            y = next(y for y, line in enumerate(chat.screen.display) if text in line)
            cells = [chat.screen.buffer[y][x].data for x in range(chat.screen.columns)]
            x = next(x for x in range(len(cells)) if "".join(cells[x:]).startswith(text))
            chat.click(x + 1, y + 1)
            time.sleep(0.6)

        composer = lambda: "\n".join(line[24:] for line in chat.screen.display[34:38])

        def thread_menu(item):
            top = chat.screen.display[1]
            chat.click(top.rindex("╭[") + 3, 2)
            shown("Mark as unread")
            item_y = next(y for y, line in enumerate(chat.screen.display) if "│ " + item in line)
            chat.click(chat.screen.display[item_y].rindex("│ " + item) + 4, item_y + 1)
            shown("Mark as unread", False)

        try:
            chat.header("# general")
            # The count of the mentions in them stands before the threads in the tree.
            shown("\u2776 Threads")
            chat.send("draft of general")
            chat.until(lambda: "draft of general" in composer(), "No draft")
            chat.send("\x1bt")
            chat.header("Threads")
            shown("[ Unread ][ All ]")
            shown("\u2776 boris  # dev  Кто сломал сборку?")
            shown(">>> reply 1")
            shown("boris  # general  make -j8 ninja: build stopped")
            shown(">>> reply 2")
            # Those who replied, by their initials
            shown("\u2502   A, B   ")
            shown("Messages ][", False)
            # With no thread open there is nowhere to write.
            shown("Open a thread to reply")
            assert "draft of general" not in composer()
            # The arrows go through the list from the input.
            chat.send("\x1bOB")
            shown("\u258c  A, B   ")
            chat.send("\x1bOA")
            shown("\u258c  A, B   ", False)
            # Enter opens the one selected beside the list, and it is read.
            chat.send("\r")
            shown("Thread | Esc")
            chat.until(lambda: "\u2776 Threads" not in chat.screen.display[2], "The thread is not read")
            chat.send("я починю\r")
            # The list tells the time of the reply.
            chat.until(lambda: any("boris  # dev" in line and time.strftime("%H:") in line
                                   for line in chat.screen.display), "No time of the reply")
            # The [i] of the thread marks it unread, and it stays so while it is open.
            shown("\u25cf boris  # dev", False)
            thread_menu("Mark as unread")
            shown("\u25cf boris  # dev")
            chat.read(0.5)
            shown("\u25cf boris  # dev")
            # A click on the thread open keeps what is written to it.
            chat.send("not sent")
            chat.until(lambda: "not sent" in composer(), "Not typed")
            click("boris  # dev")
            chat.read(0.2)
            assert "not sent" in composer(), composer()
            chat.send("\x7f" * 8)
            # Tab goes to the list and back.
            chat.send("draft of dev\t")
            chat.send("\x1bOB\r")
            shown("日本語 тоже")
            chat.until(lambda: "draft of dev" not in composer(), "The draft is of another thread")
            chat.send("\t\x1bOA\r")
            chat.until(lambda: "draft of dev" in composer(), "The draft of the thread is lost")
            chat.send("\x1b")
            shown("Thread | Esc", False)
            shown("Open a thread to reply")
            chat.header("Threads")
            # All of them are read.
            click("[ Unread ]")
            shown("No threads with unread replies")
            click("[ All ]")
            shown(">>> reply 2")
            # A click opens one; another channel takes the place of the list, its draft is there.
            click("boris  # general")
            shown("Thread | Esc")
            # With nothing written in the thread open the arrows go through the list; Enter opens
            # the one selected.
            selected = lambda text: any(text in line and line[line.index(text) - 3] == "\u258c"
                                        for line in chat.screen.display)
            chat.send("\x1bOA")
            chat.until(lambda: selected("boris  # dev"), "Up does not go through the list")
            chat.send("\x1bOB")
            chat.until(lambda: selected("boris  # general"), "Down does not go through the list")
            chat.send("\x1bOA\r")
            pane = lambda: "\n".join(line[88:] for line in chat.screen.display[2:8])
            chat.until(lambda: "Кто сломал сборку?" in pane(), "Enter opens no thread")
            click("# general")
            chat.header("# general")
            shown("[ Messages ]")
            shown("Thread | Esc", False)
            chat.until(lambda: "draft of general" in composer(), "The draft of the channel is lost")
            # The node of the tree, by the mouse and by the keys
            click("  Threads")
            chat.header("Threads")
            chat.click(6, 6)
            chat.header("# dev")
            chat.send("\x1bt")
            chat.header("Threads")
            chat.click(4, 5)
            chat.header("# general")
            # In a narrow window the thread takes the place of the list.
            chat.send("\x1bt")
            chat.header("Threads")
            chat.size(70, 24)
            os.kill(chat.process.pid, signal.SIGWINCH)
            chat.until(lambda: "Threads" in chat.screen.display[1][24:], "No list after the resize")
            chat.send("\r")
            shown("Thread | Esc")
            chat.send("\x1b")
            shown("Thread | Esc", False)
            shown(">>> reply 2")
            # Open in channel shows its first message among those of the channel.
            chat.send("\r")
            shown("Thread | Esc")
            thread_menu("Open in channel")
            chat.header("# dev")
            shown("\u258cКто сломал сборку?")
            assert any("\u2502" in line and "# dev" in line and chat.screen.buffer[y][line.index("# dev")].bg != "default"
                       for y, line in enumerate(chat.screen.display)), "The channel is not selected in the tree"
            shown("Thread | Esc", False)
            chat.finish()
        finally:
            chat.close()


def exercise_menu(executable, skins):
    with tempfile.TemporaryDirectory() as home:
        data = Path(home) / "turbomost"
        chat = Chat(executable, skins, 80, 24, home)
        screen = lambda: "\n".join(chat.screen.display)

        def shown(text, present=True):
            chat.until(lambda: (text in screen()) == present,
                       f"{text!r} is {'not ' if present else ''}on the screen")

        def options(letter):
            chat.click(chat.cell_column(0, "Options") + 1, 1)
            shown("Learn keys...")
            chat.send(letter)

        try:
            chat.header("# general")
            assert all(name in chat.screen.display[0]
                       for name in ("File", "Message", "Channel", "View", "Options", "Help", "demo"))
            chat.send("draft")
            chat.expect("input", "draft")

            # Tab must not take the focus from the menu.
            chat.send("\x1b[12~")
            shown("Sign in to a server...")
            chat.send("\t\x1bOC")
            shown("Delete...               F8")
            chat.send("\x1b")
            shown("Copy text", False)
            chat.send("!")
            chat.expect("input", "draft!")

            # About has the version that --version tells first, and the dog of the data files.
            chat.click(chat.cell_column(0, "Help") + 1, 1)
            shown("Connection log")
            chat.send("a")
            shown("GPL-3.0-or-later")
            shown(subprocess.run([executable, "--version"], capture_output=True, text=True,
                                 check=True).stdout.splitlines()[0])
            dog = (Path(skins) / "about.txt").read_text(encoding="utf-8").splitlines()
            y = next(y for y, line in enumerate(chat.screen.display) if dog[1] in line)
            x = chat.cell_column(y, dog[1])
            for i, line in enumerate(dog, -1):
                drawn = "".join(chat.screen.buffer[y + i][x + j].data for j in range(len(dog[1])))
                assert drawn.rstrip() == line, drawn
            chat.send("\r")
            shown("GPL-3.0-or-later", False)

            # A click outside closes the menu and does nothing else.
            chat.click(chat.cell_column(0, "View") + 1, 1)
            shown("Files of the channel")
            chat.click(4, 5)
            shown("Files of the channel", False)
            chat.header("# general")

            background = lambda: chat.screen.buffer[8][45].bg
            before = background()
            options("s")
            shown(" Skin ")
            chat.send("\x13sand")
            rounded = lambda: chat.screen.display[1][0] == "\u256d"
            chat.until(lambda: background() != before and rounded(), "The skin was not previewed")
            chat.send("\x1b")
            time.sleep(1.2)
            chat.send("\x1b")
            chat.until(lambda: background() == before and " Skin " not in screen(),
                       "Escape did not bring the skin back")
            options("s")
            shown(" Skin ")
            chat.send("\x13sand")
            chat.until(lambda: background() != before and rounded(), "The skin was not previewed again")
            chat.send("\r")
            shown(" Skin ", False)
            assert "skin=sand256" in (data / "ini").read_text(encoding="utf-8")

            chat.click(chat.cell_column(0, "Channel") + 1, 1)
            shown("Notifications...")
            chat.send("o")
            shown("ALL THE OTHERS")
            chat.send("\x1b")
            shown("ALL THE OTHERS", False)

            # A channel is pinned to the top and goes back to its place.
            tree = lambda: [row[1:23].strip() for row in chat.screen.display[2:9]]
            before_pin = tree()
            chat.send("\x1bp")
            chat.until(lambda: "Pinned" in tree()[0] and "# general" in tree()[1]
                       and sum("# general" in row for row in tree()) == 1, "The channel was not pinned")
            assert "pinned=# general" in (data / "ini").read_text(encoding="utf-8")
            chat.header("# general")
            chat.send("\x1bp")
            chat.until(lambda: tree() == before_pin, "The channel was not unpinned")
            assert "pinned" not in (data / "ini").read_text(encoding="utf-8")

            # Typing in the tree finds a channel, and opens none until Enter.
            chat.send("\tdev")
            shown("/dev")
            chat.header("# general")
            chat.send("\x1b")
            shown("/dev", False)
            chat.header("# general")
            chat.send("?")
            chat.expect("input", "draft!?")
            chat.send("\tdv")
            shown("/dv")
            chat.send("\r")
            chat.header("# dev")
            chat.send("to dev")
            chat.expect("input", "to dev")
            chat.click(4, 4)
            chat.header("# general")
            chat.click(30, 21)

            # F7 looks through the channel from the newest message.
            bottom = chat.text("feed")
            word = "СоОбщЕние"
            chat.send("\x1b[18~" + word)
            shown("/" + word)
            shown("1/13")
            chat.send("\x1b[18~")
            shown("2/13")
            assert "Старое сообщение 12" in chat.text("feed")
            row = next(y for y, line in enumerate(chat.screen.display)
                       if "Старое сообщение 12" in line)
            col = chat.screen.display[row].index("сообщение")
            plain, marked = chat.screen.buffer[row][col - 3], chat.screen.buffer[row][col]
            assert (plain.fg, plain.bg) != (marked.fg, marked.bg)
            chat.send("\x1bOA\x1bOA")
            shown("4/13")
            chat.send("\x1bOB")
            shown("3/13")
            chat.send("\x1b")
            shown("/13", False)
            assert chat.text("feed") == bottom
            chat.expect("input", "draft!?")

            # A typo and letters left out
            chat.send("\x1b[18~\u0434\u043b\u0438\u043d\u043e\u0435")
            shown("~1/1")
            chat.send("\x1b")
            shown("~1/1", False)
            # What is not in this channel is looked for in all of them.
            chat.send("\x1b[18~сломал")
            shown("Not found. Enter: all channels")
            chat.send("\r")
            shown("Found: 1.")
            chat.send("\r")
            chat.header("# dev")
            chat.until(lambda: any(chat.screen.buffer[y][25].data == "▌" for y in range(2, 10)),
                       "The message found was not selected")
            # Alt-Left goes back to where the jump came from, Alt-Right to the message again.
            chat.send("\x1b[1;3D")
            chat.header("# general")
            chat.send("\x1b[1;3C")
            chat.header("# dev")
            chat.until(lambda: any(chat.screen.buffer[y][25].data == "▌" for y in range(2, 10)),
                       "Alt-Right did not select the message again")
            chat.send("\x1b[18;2~")
            shown("Search all channels")
            chat.send("nowhere\r")
            shown("Nothing found")
            chat.send("\x1b")
            shown("Search all channels", False)

            # Its text, not its author, who is in the header of the channel too
            row = next(y for y, line in enumerate(chat.screen.display) if "Кто сломал сборку" in line)
            chat.click(40, row + 1)
            chat.send("\x1b[2;5~")
            clip = data / "clipboard"
            chat.until(lambda: clip.exists() and "ломал" in clip.read_text(encoding="utf-8"),
                       "Ctrl-Insert did not copy the selected message")

            # The text goes to the clipboard of the terminal too.
            post = clip.read_text(encoding="utf-8")
            osc52 = b"\x1b]52;c;" + base64.b64encode(post.encode()) + b"\x1b\\"
            chat.until(lambda: osc52 in chat.output, "Ctrl-Insert did not send OSC 52")
            # F8 deletes, as in mc: not a message of someone else.
            chat.send("\x1b[19~")
            shown("You can only delete your own messages.")
            chat.send("\r")
            shown("You can only delete your own messages.", False)
            # A file shared by a symlink stays shared.
            shared = data / "shared"
            clip.rename(shared)
            clip.symlink_to(shared)
            shared.write_text("", encoding="utf-8")
            chat.send("\x1b[2;5~")
            chat.until(lambda: shared.read_text(encoding="utf-8") == post,
                       "Ctrl-Insert in the feed did not copy the message")
            assert clip.is_symlink()

            # Text marked with Shift in the composer, with every key that copies
            chat.click(30, 21)
            for key, left in (("\x1b[2;5~", "ab word"), ("\x03", "ab word"), ("\x18", "ab"), ("\x1b[3;2~", "ab")):
                chat.send("\x05" + "\x7f" * 20 + "ab word")
                chat.expect("input", "ab word")
                del chat.output[:]
                chat.send("\x1b[1;2D" * 5 + key)
                chat.until(lambda: b"\x1b]52;c;" + base64.b64encode(b" word") + b"\x1b" in chat.output,
                           f"{key!r} did not copy the text marked")
                chat.until(lambda: chat.screen.display[19][25:].split("  ")[0].rstrip() == left,
                           f"{key!r} left a wrong text")
            chat.send("\x05" + "\x7f" * 20)
            # Where it is now: the feed may have moved under the header of the channel.
            row = next(y for y, line in enumerate(chat.screen.display) if "Кто сломал сборку" in line)
            chat.click(40, row + 1)

            # Delete asks first, and Cancel is the answer offered.
            chat.send("\x1b[3~")
            shown("You can only delete your own")
            chat.send("\r")
            shown("You can only delete your own", False)
            chat.click(30, 21)
            chat.send("\x05" + "\x7f" * 20 + "doomed\r")
            chat.expect("feed", "doomed")
            chat.expect("input", "Message")
            row = next(y for y, line in enumerate(chat.screen.display) if "doomed" in line)
            chat.click(27, row + 1)
            chat.send("\x1bOR")
            shown("Thread |")
            chat.send("answer\r")
            chat.until(lambda: "answer" in screen(), "The reply was not sent")
            # The first click moves the composer to the channel, the next one goes to the feed.
            for _ in range(2):
                chat.settle()
                row = next(y for y, line in enumerate(chat.screen.display) if "doomed" in line[24:52])
                chat.click(27, row + 1)
                shown("Compose")
            chat.send("\x1b[3~")
            shown("Its replies will be deleted too.")
            chat.send("\r")
            shown("Its replies", False)
            chat.expect("feed", "doomed")
            chat.send("\x1b[3~")
            shown("Its replies will be deleted too.")
            chat.send("d")
            shown("doomed", False)
            shown("Thread |", False)
            # In the composer the key deletes text.
            chat.send("ab\x1bOD\x1b[3~c")
            chat.expect("input", "ac")
            chat.send("\x05" + "\x7f" * 2)

            # Every size of the window has room for the menu or goes without it.
            chat.size(40, 10)
            chat.until(lambda: chat.screen.display[0].startswith("  File"), "The menu is lost")
            chat.size(12, 3)
            chat.send("\x1b[12~")
            time.sleep(0.2)
            chat.send("\x1b")
            time.sleep(1.2)
            chat.size(80, 24)
            shown("Help")
            chat.finish()
        finally:
            chat.close()


def png(width, height):
    def chunk(kind, data):
        body = kind + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body))

    rows = b"".join(b"\0" + bytes((x * 255 // width, y * 255 // height, 128)[c]
                                  for x in range(width) for c in range(3)) for y in range(height))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


class PictureChat(Chat):
    graphics = True


def exercise_picture(executable, skins):
    if shutil.which("chafa") is None:
        print("chafa is not installed")
        return 77
    with tempfile.TemporaryDirectory() as home:
        tools = Path(home) / "bin"
        tools.mkdir()
        (Path(home) / "picture.png").write_bytes(png(300, 200))
        opened = Path(home) / "opened"
        for name, script in (("xclip", 'if [ "$5" = TARGETS ]; then echo image/png; else cat "$HOME/picture.png"; fi'),
                             ("xdg-open", 'echo "$@" >> "$HOME/opened"')):
            (tools / name).write_text(f"#!/bin/sh\n{script}\n", encoding="utf-8")
            (tools / name).chmod(0o700)
        chat = PictureChat(executable, skins, 100, 30, home)
        try:
            chat.header("# general")
            del chat.output[:]
            chat.send("\x16")
            chat.until(lambda: any("Esc: remove" in row for row in chat.screen.display), "No picture pasted")
            # Pasted, it is shown for a moment over the composer at the right, in a frame of its own;
            # it goes by a timer of Linux, which other systems do not have: there it is not shown.
            shows = sys.platform.startswith("linux")
            if shows:
                chat.until(lambda: b"a=p" in chat.output or b"a=T" in chat.output, "The picture pasted is not shown")
                composer = next(y for y, line in enumerate(chat.screen.display) if "Compose" in line)
                spots = [(int(m.group(1)) - 1, int(m.group(2)) - 1)
                         for m in re.finditer(rb"\x1b\[(\d+);(\d+)H\x1b_G[^;]*a=p", chat.output)]
                assert spots and all(y < composer and x > 45 for y, x in spots), (composer, spots)
                assert any("screenshot-" in line for line in chat.screen.display[:composer]), "No name over it"
                # The next key takes it away, and does what it does: Enter sends.
                del chat.output[:]
            chat.send("\r")
            if shows:
                chat.until(lambda: b"a=d" in chat.output, "The picture stayed after a key")
            chat.expect("feed", ".png (")
            # With no key it goes by itself after a few seconds; the picture stays attached.
            if shows:
                del chat.output[:]
                chat.send("\x16")
                chat.until(lambda: b"a=p" in chat.output or b"a=T" in chat.output,
                           "The picture pasted again is not shown")
                del chat.output[:]
                started = time.monotonic()
                chat.until(lambda: b"a=d" in chat.output, "The picture did not go by itself", timeout=10)
                assert time.monotonic() - started >= 3, "The picture went too soon"
                assert any("Esc: remove" in row for row in chat.screen.display), "The picture is not attached any more"
                chat.send("\x1b")
                chat.until(lambda: not any("Esc: remove" in row for row in chat.screen.display), "Esc did not remove it")
            footer = lambda: any("Enter: in a program" in row for row in chat.screen.display)

            def show():
                del chat.output[:]
                row = next(y for y, line in enumerate(chat.screen.display) if ".png (" in line)
                chat.click(40, row + 1)
                chat.until(footer, "The picture did not open in a window")
                # It is 30 cells wide and 10 high, and the window is in the middle of the screen.
                chat.until(lambda: b"a=p" in chat.output or b"a=T" in chat.output,
                           "The picture was not drawn")

            show()
            bottom = next(y for y, row in enumerate(chat.screen.display) if "Enter: in a program" in row)
            left = chat.cell_column(bottom, "Enter: in a program") - 3
            assert chat.screen.buffer[bottom][left].data == "\u2570"
            top = max(y for y in range(bottom) if chat.screen.buffer[y][left].data == "\u256d")
            assert bottom - top == 11, (top, bottom)
            assert re.search(rb"\x1b\[%d;\d+H\x1b_G[^;]*a=p" % (top + 2), chat.output), "It is not in its window"
            del chat.output[:]
            chat.send("x")
            chat.until(lambda: not footer(), "A key did not close the picture")
            chat.until(lambda: b"a=d" in chat.output, "The picture stayed on the screen")
            chat.expect("input", "Message")

            # The window is made again for a screen of another size.
            show()
            del chat.output[:]
            chat.size(60, 14)
            chat.until(lambda: footer() and b"a=p" in chat.output, "The picture is lost after resizing")
            chat.click(2, 2)
            chat.until(lambda: not footer(), "A click did not close the picture")
            chat.size(100, 30)
            chat.until(lambda: "10Quit" in chat.screen.display[-1], "The screen did not come back")

            # In the list of files the arrows go from picture to picture, past a document.
            document = Path(home) / "between.pdf"
            document.write_bytes(b"%PDF-1.4\n")
            picture = Path(home) / "picture.png"
            for number, data in ((2, document), (3, None)):
                if data is None:
                    picture.write_bytes(png(120, 300))
                xclip = tools / "xclip"
                target, content = (("text/uri-list", f"echo {data.as_uri()}") if data else
                                   ("image/png", 'cat "$HOME/picture.png"'))
                xclip.write_text(f'#!/bin/sh\nif [ "$5" = TARGETS ]; then echo {target}; else {content}; fi\n',
                                 encoding="utf-8")
                time.sleep(1.1)  # the names of pasted pictures differ by the second
                chat.click(40, 27)
                chat.send("\x16")
                chat.until(lambda: any("Esc: remove" in row for row in chat.screen.display), "Nothing pasted")
                chat.send("\r")
                chat.until(lambda: f"Files {number} " in chat.screen.display[1], "The file was not sent")
            chat.send("\x1bf")
            chat.until(lambda: "From" in chat.screen.display[2], "No list of files")
            chat.click(30, 4)
            arrows = lambda: any("Arrows: other" in row for row in chat.screen.display)
            chat.until(arrows, "The picture did not open from the list")

            def size():
                row = next(y for y, line in enumerate(chat.screen.display) if "Arrows: other" in line)
                left = chat.cell_column(row, "Arrows: other") - 3
                return row - max(y for y in range(row) if chat.screen.buffer[y][left].data == "\u256d") - 1

            chat.until(lambda: size() == 15, "The new picture is not 300 pixels high")
            for key, lines in (("\x1bOB", 10), ("\x1bOB", 10), ("\x1bOC", 10), ("\x1bOA", 15),
                               ("\x1bOD", 15), ("\x1bOC", 10)):
                del chat.output[:]
                chat.send(key)
                chat.until(lambda: arrows() and size() == lines, f"{key!r} did not show the other picture")
                time.sleep(0.1)
                chat.read(0.05)
                assert not opened.exists()
            # What was under a larger picture is drawn again.
            chat.send("x")
            chat.until(lambda: not arrows(), "A key did not close the picture")
            chat.until(lambda: "From" in chat.screen.display[2] and "between.pdf" in chat.screen.display[4],
                       "The list did not come back")
            chat.send("\x1b")
            chat.expect("feed", ".png (")

            assert not opened.exists()
            chat.click(chat.cell_column(1, "Files") + 1, 2)
            chat.until(lambda: "From" in chat.screen.display[2], "No list of files")
            chat.send("\x1bOH\r")
            chat.until(arrows, "Enter did not open the picture")
            chat.send("\r")
            chat.until(lambda: opened.exists() and opened.read_text().strip().endswith(".png"),
                       "Enter did not open the picture in a program")
            chat.finish()
        finally:
            chat.close()
    return 0


def exercise_files(executable, skins):
    with tempfile.TemporaryDirectory() as home:
        # The clipboard is a directory with a file for each target.
        clip = Path(home) / "clip"
        clip.mkdir()
        xclip = Path(home) / "bin" / "xclip"
        xclip.parent.mkdir()
        xclip.write_text('#!/bin/sh\n'
                         'if [ "$5" = TARGETS ]; then ls "$HOME/clip" | tr + /\n'
                         'else exec cat "$HOME/clip/$(echo "$5" | tr / +)"; fi\n', encoding="utf-8")
        xclip.chmod(0o700)
        opened = Path(home) / "opened"
        launcher = xclip.with_name("xdg-open")
        launcher.write_text('#!/bin/sh\necho "$@" >> "$HOME/opened"\n', encoding="utf-8")
        launcher.chmod(0o700)
        # The viewer in the terminal, which has the screen until it ends
        viewed = Path(home) / "viewed"
        viewer = xclip.with_name("mcommander")
        viewer.write_text('#!/bin/sh\n[ "$1" = --help ] && { echo "  --browse=<archive>"; exit 0; }\n'
                          'printf "%s|" "$@" >> "$HOME/viewed"\nprintf "VIEWER ON SCREEN"\nsleep 0.5\n'
                          'touch "$HOME/viewer-done"\n',
                          encoding="utf-8")
        viewer.chmod(0o700)
        chat = Chat(executable, skins, 80, 24, home)
        screen = lambda: "\n".join(chat.screen.display)

        def shown(text, present=True):
            chat.until(lambda: (text in screen()) == present,
                       f"{text!r} is {'not ' if present else ''}on the screen")

        def clipboard(targets):
            for old in clip.iterdir():
                old.unlink()
            for target, data in targets.items():
                (clip / target).write_bytes(data)

        try:
            chat.header("# general")
            # :name: of an emoji in the text is the emoji, as the web client shows it
            shown("Всем привет! 👋")
            # A picture becomes a file, for this channel only.
            clipboard({"image+png": b"\x89PNG\r\n\x1a\n" + bytes(2000)})
            chat.send("look\x16")
            shown("screenshot-")
            chat.expect("input", "look")
            chat.click(4, 5)
            chat.header("# dev")
            shown("screenshot-", False)
            chat.click(4, 4)
            chat.header("# general")
            shown("screenshot-")
            chat.click(30, 21)
            chat.send("\x1b")
            shown("screenshot-", False)
            chat.expect("input", "look")
            chat.send("\x16")
            shown("screenshot-")
            chat.send("\r")
            chat.expect("feed", "look", "screenshot-", ".png (2.0")
            shown("Esc: remove", False)

            # A file copied in a file manager, with no text
            document = Path(home) / "a document.pdf"
            document.write_bytes(b"%PDF-1.4\n" + bytes(100))
            clipboard({"text+uri-list": document.as_uri().encode() + b"\r\n", "text+plain": b"path"})
            chat.send("\x16")
            shown("a document.pdf  Esc: remove")
            chat.send("\r")
            chat.expect("feed", "a document.pdf (109")

            # Cells of a spreadsheet are text and a picture.
            clipboard({"image+png": b"\x89PNG", "UTF8_STRING": "ячейка".encode()})
            chat.send("\x16")
            chat.expect("input", "ячейка")
            clipboard({"text+uri-list": b"file:///nonexistent\r\n"})
            chat.send("\x16")
            shown("nonexistent is not a file")
            chat.send("\r")
            shown("nonexistent is not a file", False)

            # A clipboard with an empty text, as some desktops leave it
            clipboard({"UTF8_STRING": b""})
            chat.send("\x16")
            shown("There is no picture")
            chat.send("\r")
            shown("There is no picture", False)

            chat.send("\x1ba")
            shown("Attach file")
            chat.send("\x1b")
            shown("Attach file", False)

            row = next(y for y, line in enumerate(chat.screen.display) if "a document.pdf" in line)
            assert chat.screen.buffer[row][chat.cell_column(row, "document")].underscore
            chat.click(chat.cell_column(row, "document") + 1, row + 1)
            # In the viewer in the terminal, not in another program; the screen comes back after it.
            chat.until(lambda: viewed.exists() and viewed.read_text().startswith("-v|")
                       and viewed.read_text().endswith("a document.pdf|"), "The document was not viewed")
            done = Path(home) / "viewer-done"
            chat.until(done.exists, "The viewer did not end")
            chat.until(lambda: "VIEWER ON SCREEN" not in screen() and "a document.pdf" in screen(),
                       "The screen did not come back")
            chat.settle(0.3)
            assert not opened.exists()

            # The tab of files
            chat.click(30, 21)
            chat.send("\x05" + "\x7f" * 20 + "words only\r")
            chat.expect("feed", "words only")
            assert "[ Files 2 ]" in chat.screen.display[1]
            assert "[ Messages ]" in chat.screen.display[1]
            chat.click(chat.cell_column(1, "Files") + 1, 2)
            shown("From")
            rows = [line[25:] for line in chat.screen.display[3:5]]
            assert "a document.pdf" in rows[0] and "screen" in rows[1], rows
            chat.until(lambda: "words only" not in chat.text("feed"), "The messages are still there")

            # A click and Enter open a file, letters filter the names.
            viewed.unlink()
            done.unlink()
            chat.click(30, 4)
            chat.until(lambda: viewed.exists() and "a document.pdf" in viewed.read_text(),
                       "A click did not open the file")
            # The keys typed while the viewer has the screen are its own.
            chat.until(done.exists, "The viewer did not end")
            chat.settle(0.3)
            shown("From")
            chat.send("scn")
            shown("a document.pdf", False)
            shown("screen")
            chat.send("\r")
            chat.until(lambda: opened.exists() and "screenshot-" in opened.read_text(),
                       "Enter did not open the file filtered")
            chat.send("\x1b")
            shown("a document.pdf")

            # F3 views the file in the viewer, with no question, and the list stays.
            assert "3View" in chat.screen.display[-1], chat.screen.display[-1]
            viewed.unlink()
            done.unlink()
            chat.send("\x1bOH\x1bOR")
            chat.until(lambda: viewed.exists() and viewed.read_text().endswith("a document.pdf|"),
                       "F3 did not view the file")
            chat.until(done.exists, "The viewer did not end")
            chat.settle(0.3)
            shown("From")

            # From a file to its message
            chat.send("\x1bOH\x1b[15~")
            chat.expect("feed", "words only", "a document.pdf (")
            chat.until(lambda: any(chat.screen.buffer[y][25].data == "\u258c" and "a document.pdf" in row
                                   for y, row in enumerate(chat.screen.display)),
                       "F5 did not select the message of the file")

            # The members of the channel, by name, and Esc back to the messages
            chat.send("\x1bm")
            shown("Борис Петров (Боб)")
            assert "Members 2" in chat.screen.display[1]
            assert screen().index("anna") < screen().index("boris")
            chat.send("\x1b")
            chat.expect("feed", "words only")
            shown("Full name", False)

            clip = Path(home) / "turbomost" / "clipboard"

            # The mouse selects the text by characters, as in an editor, and copies it at once:
            # the rows of a paragraph join again, and the tree and the frames are not in it.
            def drag(x1, y1, x2, y2):
                chat.send(f"\x1b[<0;{x1 + 1};{y1 + 1}M\x1b[<32;{x2 + 1};{y2 + 1}M"
                          f"\x1b[<0;{x2 + 1};{y2 + 1}m")

            row = next(y for y, line in enumerate(chat.screen.display) if "Длинное" in line)
            column = chat.screen.display[row].index("Длинное")
            drag(column, row, column + 1, row + 1)
            chat.until(lambda: clip.exists() and clip.read_text(encoding="utf-8")
                       == "Длинное сообщение проверяет перенос по словам: оно не",
                       "Dragging did not copy the text from the first character to the last")
            chat.until(lambda: chat.screen.buffer[row][column + 3].bg
                       != chat.screen.buffer[row - 1][column + 3].bg, "The selection is not shown")
            # From the end back to the beginning it is the same.
            drag(column + 6, row, column + 2, row)
            chat.until(lambda: clip.read_text(encoding="utf-8") == "инное",
                       "Dragging back did not copy the text")
            chat.until(lambda: chat.screen.buffer[row][column + 3].bg
                       != chat.screen.buffer[row - 1][column + 3].bg, "The selection is not shown")
            chat.send("\x1b")
            chat.until(lambda: chat.screen.buffer[row][column + 3].bg
                       == chat.screen.buffer[row - 1][column + 3].bg, "Esc did not take the selection away")

            # Esc and another channel bring the messages back, a message sent too.
            chat.send("\x1bf")
            shown("From")
            chat.send("\x1b")
            chat.expect("feed", "words only")
            chat.send("\x1bf")
            shown("From")
            chat.click(4, 5)
            chat.header("# dev")
            shown("From", False)
            # The messages not read start under a yellow line, before the answer of anna.
            shown("New messages")
            line_y = next(y for y, line in enumerate(chat.screen.display) if "New messages" in line)
            assert "anna" in chat.screen.display[line_y + 1]
            line_x = chat.screen.display[line_y].index("New messages")
            # Bright yellow is "brown" and bold for an old pyte, "brightbrown" for a new one.
            assert chat.screen.buffer[line_y][line_x].fg in ("brown", "yellow", "brightbrown")
            # The reactions under a message, and a message quoted by its link
            shown("[😕 2]  👍 1")
            shown("│ boris")
            shown("│ make -j8")
            shown("│ ~general")
            # :name: in code stays as it is written.
            chat.click(30, 21)
            chat.send("`a[0:100:2]` :100:\r")
            shown("a[0:100:2] 💯")
            assert "[ Files ]" in chat.screen.display[1]
            chat.send("\x1bf")
            shown("No files in the messages loaded")
            chat.click(30, 21)
            chat.send("from files\r")
            chat.expect("feed", "from files")
            # The thread and the files side by side
            chat.click(4, 4)
            chat.header("# general")
            chat.click(30, 21)
            chat.send("\x1bOR")
            shown("Reply")
            chat.send("\x1bf")
            time.sleep(0.3)
            chat.size(120, 30)
            shown("From")
            shown("Thread |")
            chat.size(40, 10)
            time.sleep(0.3)
            chat.size(80, 24)
            shown("10Quit")

            # F3 on an archive goes into it, in one panel of mcommander.
            for _ in range(3):
                if "Thread |" not in screen() and "From" not in screen():
                    break
                chat.send("\x1b")
                chat.settle(0.3)
            shown("Thread |", False)
            archive = Path(home) / "logs.zip"
            archive.write_bytes(b"PK\x05\x06" + bytes(18))
            clip = Path(home) / "clip"  # the name went to the one of the program meanwhile
            clipboard({"text+uri-list": archive.as_uri().encode() + b"\r\n", "text+plain": b"path"})
            chat.click(30, 21)
            chat.send("\x16")
            shown("logs.zip")
            chat.send("\r")
            chat.until(lambda: "logs.zip (" in chat.text("feed"), "The archive was not sent")
            chat.send("\x1bf")
            shown("logs.zip")
            viewed.unlink()
            done.unlink()
            # The newest file is the first; a click would open it with a question.
            chat.send("\x1bOH\x1bOR")
            chat.until(lambda: viewed.exists() and viewed.read_text().startswith("--browse=")
                       and viewed.read_text().endswith("logs.zip|"), "F3 did not browse the archive")
            chat.until(done.exists, "The viewer did not end")
            chat.finish()
        finally:
            chat.close()


def exercise_private_token(executable, skins):
    with tempfile.TemporaryDirectory() as home:
        data = Path(home) / "turbomost"
        data.mkdir()
        (data / "ini").write_text("[turbomost]\nhost=https://127.0.0.1\n", encoding="utf-8")
        token = data / "token"
        token.write_text("fixture-token\n", encoding="utf-8")
        token.chmod(0o644)
        chat = Chat(executable, skins, 80, 24, home)
        try:
            chat.until(lambda: "private token file" in chat.screen.display[0],
                       "Unsafe token file was not rejected in the status bar")
            chat.finish()
        finally:
            chat.close()


def exercise_servers(executable, skins):
    with tempfile.TemporaryDirectory() as home:
        data = Path(home) / "turbomost"
        data.mkdir()
        ini = data / "ini"
        ini.write_text("[turbomost]\nhost=https://127.0.0.1:1\nservers=https://127.0.0.2:1;\n",
                       encoding="utf-8")
        for name, text in (("token", "first-token"), ("token-127.0.0.2%3A1", "second-token")):
            (data / name).write_text(text, encoding="utf-8")
            (data / name).chmod(0o600)
        chat = Chat(executable, skins, 120, 40, home)
        tree = lambda: "\n".join(row[:26] for row in chat.screen.display)
        screen = lambda: "\n".join(chat.screen.display)

        def shown(text, present=True):
            chat.until(lambda: (text in screen()) == present,
                       f"{text!r} is {'not ' if present else ''}on the screen")

        def file_menu(letter):
            chat.click(chat.cell_column(0, "File") + 1, 1)
            shown("Remove server...")
            chat.send(letter)

        try:
            chat.until(lambda: all(text in tree() for text in (" Servers ", "127.0.0.1:1 [!]", "127.0.0.2:1 [!]")),
                       "Both servers must be in the tree")
            shown("Connection | 127.0.0.1:1")

            # The log of the other server
            chat.click(chat.cell_column(0, "Help") + 1, 1)
            shown("Connection log")
            chat.send("c")
            shown("127.0.0.2:1: ")
            chat.send("\x1b[B\r")
            shown("Connection | 127.0.0.2:1")

            # A server more, then the same again: its token changes.
            for token in ("third-token", "fourth-token"):
                file_menu("s")
                shown("How do you sign in")
                chat.send("t")
                shown("MMAUTHTOKEN value")
                # The second time its address ends with a slash.
                end = "/" if token == "fourth-token" else ""
                chat.send(f"https://127.0.0.3:1{end}\t{token}\r")
                shown("MMAUTHTOKEN value", False)
                chat.until(lambda: "127.0.0.3:1" in tree(), "The new server is not in the tree")
            assert (data / "token-127.0.0.3%3A1").read_text() == "fourth-token"
            assert (data / "token-127.0.0.3%3A1").stat().st_mode & 0o777 == 0o600
            assert (data / "token").read_text() == "first-token"
            assert "servers=https://127.0.0.2:1;https://127.0.0.3:1;" in ini.read_text()

            # Without the main server the next one takes its place, with its own token.
            file_menu("r")
            shown("127.0.0.3:1: ")
            chat.send("\x1bOH\r")
            shown("its token from this computer")
            chat.send("r")
            chat.until(lambda: "127.0.0.1:1" not in tree(), "The server is still in the tree")
            assert "host=https://127.0.0.2:1\n" in ini.read_text()
            assert (data / "token").read_text() == "second-token"
            assert not (data / "token-127.0.0.2%3A1").exists()

            file_menu("r")
            shown("127.0.0.3:1: ")
            chat.send("\x1bOF\r")
            shown("its token from this computer")
            chat.send("r")
            shown(" Channels ")
            assert "servers=" not in ini.read_text()
            assert not (data / "token-127.0.0.3%3A1").exists()
            file_menu("r")
            shown("There is no other server.")
            chat.send("\r")
            shown("There is no other server.", False)
            chat.finish()
            assert b"-token" not in chat.output
        finally:
            chat.close()


def exercise_notify(executable, skins):
    with tempfile.TemporaryDirectory() as home:
        ini = Path(home) / "turbomost" / "ini"
        ini.parent.mkdir()
        # A rule of a channel that is not there
        ini.write_text("[turbomost]\n[notify]\nlostchannel=all\n", encoding="utf-8")
        sounds = Path(home) / "sounds" / "mine"
        sounds.mkdir(parents=True)
        (sounds / "aaa-horn.wav").touch()
        (Path(home) / "bin").mkdir()
        player = Path(home) / "bin" / "canberra-gtk-play"
        log = Path(home) / "played"
        player.write_text(f'#!/bin/sh\necho "$@" >> {log}\n', encoding="utf-8")
        player.chmod(0o755)
        chat = Chat(executable, skins, 80, 24, home)
        row = lambda name: next((r for r in chat.screen.display if name in r), "")

        def shown(name, *texts):
            chat.until(lambda: all(text in row(name) for text in texts),
                       f"Expected {texts!r} in the row of {name}")

        def closed(text):
            chat.until(lambda: not any(text in r for r in chat.screen.display), f"{text} is still there")

        try:
            chat.header("# general")
            chat.click(chat.cell_column(0, "Channel") + 1, 1)
            shown("Notifications...", "Notifications...")
            chat.send("o")
            # Only what is marked
            shown("ALL THE OTHERS", "[x]", "Mentions only")
            shown("lostchannel", "[x]", "Every message")
            inside = lambda name: any(name in r[4:-4] and "[" in r[:8] for r in chat.screen.display)
            assert not inside("# dev") and not inside("# general")

            # The channel shown is the first to be added.
            chat.send("\x1b[2~")
            shown("Notify of every message", "Notify of every message")
            chat.send("\r")
            closed("Notify of every message")
            marked = lambda text: chat.until(lambda: any("# general" in r and text in r
                                                         for r in chat.screen.display), f"No {text}")
            marked("Every message")
            chat.send(" ")
            marked("As the others")
            chat.send(" ")
            marked("Every message")
            chat.send("\r")
            shown("As the others", "As the others")
            chat.send("\x1bOB\r")
            closed("As the others")
            marked("Mentions only")

            # The common rule leaves what is marked.
            chat.send("\x1bOH\x1b[3~")
            shown("ALL THE OTHERS", "[ ]", "Nothing")
            chat.send(" ")
            shown("ALL THE OTHERS", "[x]", "Mentions only")
            chat.send(" ")
            shown("ALL THE OTHERS", "[ ]", "Nothing")
            assert "notify=none" in ini.read_text(encoding="utf-8")
            marked("Mentions only")

            # A sound is heard as the cursor comes to it, and Esc keeps the one there was.
            chat.send("\x1bOB\r")
            shown("Another file...", "Another file...")
            chat.send("\x1bOB\x1bOB\x1bOB")
            chat.until(lambda: log.exists() and "aaa-horn.wav" in log.read_text(), "The sound was not played")
            chat.send("\x1b")
            closed("Another file...")
            shown("SOUND", "[x]", "Usual")
            chat.send("\r")
            shown("Another file...", "Another file...")
            chat.send("\x13horn\r")
            shown("SOUND", "[x]", "aaa-horn")
            chat.send("\r")
            shown("Another file...", "Another file...")
            chat.send("\x1b")
            closed("Another file...")
            shown("SOUND", "[x]", "aaa-horn")
            assert f"sound={sounds}/aaa-horn.wav" in ini.read_text(encoding="utf-8")
            chat.send(" ")
            shown("SOUND", "[ ]", "No sound")
            chat.send(" ")
            shown("SOUND", "[x]", "Usual")
            assert "sound=" not in ini.read_text(encoding="utf-8")

            # A sound of its own for one conversation: none
            chat.send("\x1bOF")
            chat.send("\x1bOS")
            shown("As in the line SOUND", "As in the line SOUND")
            chat.send("\x1bOB\r")
            closed("Another file...")
            chat.until(lambda: any("Mentions only" in r and "No sound" in r for r in chat.screen.display)
                       or "No sound" in row("lostchannel"), "The sound of one conversation did not change")
            shown("SOUND", "[x]", "Usual")

            # Unmark the lost channel, then go to a channel.
            chat.send("lost")
            closed("Mentions only")
            chat.send("\x1bOF\x1b[3~")
            shown("lostchannel", "[ ]", "As the others")
            assert "lostchannel" not in ini.read_text(encoding="utf-8")
            chat.size(120, 30)
            shown("ALL THE OTHERS", "Nothing")
            chat.send("\x1b[2~")
            shown("Notify of every message", "Notify of every message")
            chat.send("\x13dev\r")
            closed("Notify of every message")
            button = next(y for y, r in enumerate(chat.screen.display) if "Go to" in r)
            chat.click(chat.cell_column(button, "Go to") + 1, button + 1)
            chat.header("# dev")
            chat.click(chat.cell_column(0, "Channel") + 1, 1)
            shown("Notifications...", "Notifications...")
            chat.send("o")
            shown("ALL THE OTHERS", "Nothing")
            closed("lostchannel")
            chat.send("\x1b")
            closed("ALL THE OTHERS")
            chat.finish()
        finally:
            chat.close()


def exercise_login(executable, skins):
    with tempfile.TemporaryDirectory() as home:
        data = Path(home) / "turbomost"
        token = data / "token"
        fixture = "fixture-gitlab-session"
        chat = Chat(executable, skins, 80, 24, home, "--login-token")
        try:
            chat.until(lambda: any("Copy only the MMAUTHTOKEN value." in row
                                   for row in chat.screen.display), "Token instructions were not shown")
            chat.send(f"https://127.0.0.1:1\t\x1b[200~{fixture}\x1b[201~")
            chat.until(lambda: any("*" * len(fixture) in row for row in chat.screen.display),
                       "Token was not masked in the login dialog")
            chat.send("\x1b[1;2H\x1b[2;5~\r")
            chat.until(lambda: "File" in chat.screen.display[0], "Login did not save")
            assert token.read_text(encoding="utf-8") == fixture
            assert token.stat().st_mode & 0o777 == 0o600
            assert "host=https://127.0.0.1:1" in (data / "ini").read_text(encoding="utf-8")
            assert not (data / "clipboard").exists()
            assert b"]52;" not in chat.output
            chat.expect("feed", "GET /api/v4/users/me", "Request failed")
            chat.finish()
            assert fixture.encode() not in chat.output
        finally:
            chat.close()


def exercise_password_login(executable, skins):
    with tempfile.TemporaryDirectory() as home:
        data = Path(home) / "turbomost"
        fixture = "fixture-password"
        chat = Chat(executable, skins, 80, 24, home, "--login-password")
        try:
            chat.until(lambda: any("MFA code (if required)" in row for row in chat.screen.display),
                       "Password dialog did not open")
            chat.send(f"https://127.0.0.1:1\tfixture-user\t{fixture}")
            chat.until(lambda: any("*" * len(fixture) in row for row in chat.screen.display),
                       "Password was not masked")
            chat.send("\x1b[1;2H\x1b[2;5~")
            chat.finish()
            assert fixture.encode() not in chat.output
            assert not (data / "clipboard").exists()
            assert not (data / "token").exists()
        finally:
            chat.close()


def exercise_markdown(executable, skins):
    """Messages drawn by lua-markdown: a table, links shown short, code, emoji, new lines."""
    os.environ.pop("TURBOMOST_MARKDOWN", None)
    with tempfile.TemporaryDirectory() as home:
        opened = Path(home) / "opened"
        launcher = Path(home) / "bin" / "xdg-open"
        launcher.parent.mkdir()
        launcher.write_text('#!/bin/sh\nprintf "%s\\n" "$@" >> "$HOME/opened"\n', encoding="utf-8")
        launcher.chmod(0o700)
        chat = Chat(executable, skins, 120, 40, home)
        screen = lambda: "\n".join(chat.screen.display)

        def shown(text, present=True):
            chat.until(lambda: (text in screen()) == present,
                       f"{text!r} is {'not ' if present else ''}on the screen")

        try:
            chat.header("# general")
            # What is typed is completed: @people with their names, ~channels and :emoji:, the custom
            # ones of the server too, by Tab.
            for typed, row, done in (("@an", "@anna  Анна И.", "@anna "), ("~de", "~dev  # dev", "~dev "),
                                     (":thu", "\U0001f44d  :thumbsup:", ":thumbsup: "),
                                     # One of the server's own, by its name alone
                                     (":parr", "    :party_parrot:", ":party_parrot: ")):
                chat.send(typed)
                shown(row)
                chat.send("\t")
                shown(row, False)
                chat.until(lambda: chat.text("input").startswith(done), f"{typed!r} was not completed")
                chat.send("\x7f" * len(done))
                chat.until(lambda: chat.text("input").strip() in ("", "Message"), "The composer was not emptied")
            # +:name: reacts to the last message, completed as an emoji is.
            chat.send("+:parr")
            shown("    :party_parrot:")
            chat.send("\t")
            chat.until(lambda: chat.text("input").startswith("+:party_parrot: "), "+: was not completed")
            chat.send("\x7f\r")
            shown("[:party_parrot: 1]")
            chat.until(lambda: chat.text("input").strip() in ("", "Message"), "The reaction was sent as text")
            chat.send("+:party_parrot:\r")
            shown("[:party_parrot: 1]", False)
            # Down chooses the next row, and Tab puts that one; a name in Cyrillic is found too.
            chat.send("@")
            shown("@boris  Борис П.")
            first = next(line for line in chat.screen.display if "@anna  Анна И." in line or "@boris  Борис П." in line)
            chat.send("\x1b[B")
            time.sleep(0.2)
            chat.send("\t")
            second = "@boris " if "@anna" in first else "@anna "
            chat.until(lambda: chat.text("input").startswith(second), "Down did not choose the next row")
            chat.send("\x7f" * len(second) + "@Ан")
            shown("@anna  Анна И.")
            # A double click puts the row and leaves the window open.
            y = next(y for y, line in enumerate(chat.screen.display) if "@anna  Анна И." in line)
            x = chat.screen.display[y].index("@anna") + 2
            chat.click(x, y + 1)
            chat.click(x, y + 1)
            chat.until(lambda: chat.text("input").startswith("@anna "), "A double click did not put the row")
            assert chat.process.poll() is None
            chat.send("\x7f" * len("@anna "))
            chat.until(lambda: chat.text("input").strip() in ("", "Message"), "The composer was not emptied")
            # Esc closes the list and keeps what is typed; a colon in the time of a day opens none.
            chat.send("@an")
            shown("@anna  Анна И.")
            chat.send("\x1b")
            shown("@anna  Анна И.", False)
            chat.send("\x7f" * 3 + "at 12:30")
            time.sleep(0.3)
            assert not any(":thumbsup:" in line for line in chat.screen.display)
            chat.send("\x7f" * 8)

            # A channel with an alert of its own, every message told of, has its name in magenta.
            chat.click(chat.cell_column(0, "Channel") + 1, 1)
            shown("Notifications...")
            chat.send("o")
            shown("ALL THE OTHERS")
            chat.send("\x1b[2~")
            shown("Notify of every message")
            chat.send("\r")
            chat.until(lambda: any("# general" in r and "Every message" in r for r in chat.screen.display),
                       "No rule of every message")
            chat.send("\x1b")
            shown("ALL THE OTHERS", False)
            dev_y = next(y for y, line in enumerate(chat.screen.display) if "# dev" in line[:26])
            chat.click(8, dev_y + 1)
            chat.header("# dev")
            general_y = next(y for y, line in enumerate(chat.screen.display) if "# general" in line[:26])
            general_x = chat.screen.display[general_y].index("general")
            dev_x = chat.screen.display[dev_y].index("dev")
            chat.until(lambda: chat.screen.buffer[general_y][general_x].fg in ("magenta", "brightmagenta"),
                       "The name of a channel with an alert of its own is not magenta")
            chat.click(8, general_y + 1)
            chat.header("# general")

            # A new line of a message is a new line, as in Mattermost, not a space.
            shown("ninja: build stopped")
            row = next(y for y, line in enumerate(chat.screen.display) if "make -j8" in line)
            assert "ninja" not in chat.screen.display[row]
            assert "ninja: build stopped" in chat.screen.display[row + 1]

            url = "https://kaiten.example.org/space/9824/boards/card/75986064"
            table = ("|Who|Card|Size|\n|---|---|--:|\n"
                     f"|Руслан|75986064 sync of attributes ({url}) — review|3|\n"
                     "|Женя|75986065 no push and SMS|2|")
            text = "Some **bold**, `code :100:` and [a label](https://a.io), :smile:"
            chat.send(f"\x1b[200~{table}\n\n{text}\n\n```c\nint x;\n```\x1b[201~")
            chat.until(lambda: "int x;" in screen(), "The message was not pasted")
            chat.send("\r")
            # A table in columns, the long address short in it
            shown("kaiten.example.org/…/75986064")
            head = next(y for y, line in enumerate(chat.screen.display) if "Who" in line and "Card" in line)
            columns = [chat.screen.display[head].index("\u2502")]
            for y in range(head + 1, head + 4):
                line = chat.screen.display[y]
                if "\u2502" in line:
                    columns.append(line.index("\u2502"))
            assert len(set(columns)) == 1, columns
            assert bold(chat.screen.buffer[head][chat.screen.display[head].index("Who")])
            # The text of a label, no address after it; code as it is written, and an emoji
            shown("Some bold, code :100: and a label, \U0001f604")
            shown("\u250c\u2574 c")
            # A click on a short link opens the whole address.
            y = next(y for y, line in enumerate(chat.screen.display) if "/…/75986064" in line)
            chat.click(chat.screen.display[y].index("kaiten") + 2, y + 1)
            chat.until(lambda: opened.exists() and url in opened.read_text(encoding="utf-8"),
                       "A short link did not open its whole address")
            # A copy of a link with a label has its address too.
            clip = Path(home) / "turbomost" / "clipboard"
            y = next(y for y, line in enumerate(chat.screen.display) if "a label" in line)
            x = chat.screen.display[y].index("a label")
            chat.send(f"\x1b[<0;{x + 1};{y + 1}M\x1b[<32;{x + 7};{y + 1}M\x1b[<0;{x + 7};{y + 1}m")
            chat.until(lambda: clip.exists() and clip.read_text(encoding="utf-8") == "a label (https://a.io)",
                       "A copy of a link with a label did not have its address")
            # A heading wider than the feed goes on in the next row, not cut off.
            chat.click(60, 36)
            chat.send("# " + "word " * 25 + "END\r")
            chat.until(lambda: any("END" in line for line in chat.screen.display[
                :next(y for y, line in enumerate(chat.screen.display) if "Compose" in line)]),
                       "A long heading was cut off at the edge of the feed")
            # A short link wrapped over two rows is copied whole, from both of them.
            chat.size(64, 24)
            # So narrow, the window has no key bar: its frame ends the screen.
            chat.until(lambda: chat.screen.display[-1].startswith("\u2570")
                       and any("Compose" in line for line in chat.screen.display), "The window did not narrow")
            long_url = "https://a-rather-long-host-name.example.org/space/9824/boards/card/75986064"
            compose = next(y for y, line in enumerate(chat.screen.display) if "Compose" in line)
            chat.click(40, compose + 2)
            chat.send(f"see {long_url} now\r")
            chat.until(lambda: any(line.strip("│ ").startswith("…/75986064 now") for line in chat.screen.display),
                       "The short link was not wrapped")
            y = next(y for y, line in enumerate(chat.screen.display) if "a-rather" in line)
            x0 = chat.screen.display[y].index("a-rather")
            x1 = chat.screen.display[y + 1].index("75986064") + 7
            chat.send(f"\x1b[<0;{x0 + 1};{y + 1}M\x1b[<32;{x1 + 1};{y + 2}M\x1b[<0;{x1 + 1};{y + 2}m")
            chat.until(lambda: clip.read_text(encoding="utf-8") == long_url,
                       "A short link wrapped over two rows was not copied whole")
            chat.finish()
        finally:
            chat.close()


if __name__ == "__main__":
    program = os.path.abspath(sys.argv[1])
    if len(sys.argv) == 3:
        exercise_private_token(program, sys.argv[2])
    elif sys.argv[3] == "--custom":
        exercise_custom(program, sys.argv[2])
    elif sys.argv[3] == "--picture":
        sys.exit(exercise_picture(program, sys.argv[2]))
    elif sys.argv[3] == "--files":
        exercise_files(program, sys.argv[2])
    elif sys.argv[3] == "--menu":
        exercise_menu(program, sys.argv[2])
    elif sys.argv[3] == "--servers":
        exercise_servers(program, sys.argv[2])
    elif sys.argv[3] == "--learn":
        exercise_learn(program, sys.argv[2])
    elif sys.argv[3] == "--alert":
        exercise_alert(program, sys.argv[2])
    elif sys.argv[3] == "--react":
        exercise_react(program, sys.argv[2])
    elif sys.argv[3] == "--scheduled":
        exercise_scheduled(program, sys.argv[2])
    elif sys.argv[3] == "--threads":
        exercise_threads(program, sys.argv[2])
    elif sys.argv[3] == "--commands":
        exercise_commands(program, sys.argv[2])
    elif sys.argv[3] == "--presence":
        exercise_presence(program, sys.argv[2])
    elif sys.argv[3] == "--notify":
        exercise_notify(program, sys.argv[2])
    elif sys.argv[3] == "--login":
        exercise_login(program, sys.argv[2])
    elif sys.argv[3] == "--login-password":
        exercise_password_login(program, sys.argv[2])
    elif sys.argv[3] == "--markdown":
        exercise_markdown(program, sys.argv[2])
    else:
        exercise(program, sys.argv[2], int(sys.argv[3]), int(sys.argv[4]))
