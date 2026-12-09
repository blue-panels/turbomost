#!/usr/bin/env python3
"""Record the demo of turbomost: an animated GIF of a session, on made-up data.

    maint/demo/record.py OUTPUT.gif
    maint/demo/record.py --screenshot OUTPUT.png

It builds turbomost from this tree in a temporary directory, with the check of the certificate
turned off in that copy alone, starts the fake server of fake_mattermost.py, drives the program
in a terminal emulated by pyte, and draws each step into a frame. Nothing comes from a real
server or from the settings of the user.
"""

import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

from PIL import Image, ImageDraw, ImageFont

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(ROOT / "tests"))

import fake_mattermost  # noqa: E402

COLS, ROWS = 120, 34
FONT = "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf"
BOLD = "/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf"
EMOJI = "/usr/share/fonts/truetype/noto/NotoColorEmoji.ttf"
SIZE = 15

# The 16 colors of the terminal: those of kitty.
NAMED = {
    "black": "000000", "red": "cc0403", "green": "19cb00", "brown": "cecb00",
    "blue": "0d73cc", "magenta": "cb1ed1", "cyan": "0dcdcd", "white": "dddddd",
    "brightblack": "767676", "brightred": "f2201f", "brightgreen": "23fd00",
    "brightbrown": "fffd00", "brightblue": "1a8fff", "brightmagenta": "fd28ff",
    "brightcyan": "14ffff", "brightwhite": "ffffff",
}


def build(work):
    """turbomost from this tree, taking any certificate, and the library that redirects."""
    source = work / "source"
    files = subprocess.run(["git", "ls-files"], cwd=ROOT, capture_output=True, text=True,
                           check=True).stdout.split("\n")
    for name in filter(None, files):
        target = source / name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(ROOT / name, target)
    for worker in ("http-worker.c", "ws-worker.c"):
        path = source / "src" / "net" / worker
        text = path.read_text()
        text = text.replace("SSL_VERIFYPEER, 1L", "SSL_VERIFYPEER, 0L")
        text = text.replace("SSL_VERIFYHOST, 2L", "SSL_VERIFYHOST, 0L")
        path.write_text(text)
    subprocess.run(["meson", "setup", "--buildtype=release", str(work / "build"), str(source)],
                   check=True, capture_output=True)
    subprocess.run(["ninja", "-C", str(work / "build")], check=True, capture_output=True)
    library = work / "redirect.so"
    subprocess.run(["cc", "-shared", "-fPIC", "-O2", "-o", str(library), str(HERE / "redirect.c"),
                    "-ldl"], check=True)
    return work / "build" / "src" / "turbomost", source / "misc", library


def settings(home, sites):
    """Two servers, a channel pinned, one conversation that notifies of every message."""
    acme, oss = sites
    data = Path(home) / "turbomost"
    data.mkdir()
    (data / "ini").write_text(
        "[turbomost]\n"
        f"host=https://{acme.host}\n"
        f"servers=https://{oss.host};\n"
        "skin=darkfar\n"
        f"pinned={acme.ids['release']};\n"
        "notify=mentions\n"
        "[notify]\n"
        f"{acme.ids['maria']}=all\n", encoding="utf-8")
    for name in ("token", f"token-{oss.host}"):
        (data / name).write_text("made-up-token", encoding="utf-8")
        (data / name).chmod(0o600)


class Painter:
    def __init__(self):
        self.font = ImageFont.truetype(FONT, SIZE)
        self.bold = ImageFont.truetype(BOLD, SIZE)
        self.emoji = ImageFont.truetype(EMOJI, 109) if os.path.exists(EMOJI) else None
        left, top, right, bottom = self.font.getbbox("M")
        self.width = round(self.font.getlength("M"))
        self.height = SIZE + 5
        self.cache = {}

    @staticmethod
    def color(value, bold, default):
        if value == "default":
            return "#" + default
        if value in NAMED:
            if bold and not value.startswith("bright") and "bright" + value in NAMED:
                value = "bright" + value
            return "#" + NAMED[value]
        return "#" + value

    def glyph(self, char):
        if char not in self.cache:
            image = Image.new("RGBA", (136, 128), (0, 0, 0, 0))
            ImageDraw.Draw(image).text((0, 0), char, font=self.emoji, embedded_color=True)
            box = image.getbbox()
            if box is not None:
                image = image.crop(box)
            # Two cells wide, as the terminal gives it, keeping its shape
            scale = min((self.width * 2 - 2) / image.width, (self.height - 4) / image.height)
            image = image.resize((max(1, round(image.width * scale)), max(1, round(image.height * scale))),
                                 Image.LANCZOS)
            cell = Image.new("RGBA", (self.width * 2, self.height), (0, 0, 0, 0))
            cell.paste(image, ((cell.width - image.width) // 2, (cell.height - image.height) // 2))
            self.cache[char] = cell
        return self.cache[char]

    def paint(self, screen):
        image = Image.new("RGB", (COLS * self.width, ROWS * self.height), "#000000")
        draw = ImageDraw.Draw(image)
        for y in range(ROWS):
            row = screen.buffer[y]
            for x in range(COLS):
                cell = row[x]
                fg = self.color(cell.fg, cell.bold, "dddddd")
                bg = self.color(cell.bg, False, "000000")
                if cell.reverse:
                    fg, bg = bg, fg
                left, top = x * self.width, y * self.height
                draw.rectangle((left, top, left + self.width - 1, top + self.height - 1), fill=bg)
                char = cell.data
                if not char or char == " ":
                    continue
                if ord(char[0]) > 0x2fff and self.emoji is not None and x + 1 < COLS \
                        and row[x + 1].data == "":
                    image.paste(self.glyph(char), (left, top), self.glyph(char))
                    continue
                draw.text((left, top + 1), char, fill=fg, font=self.bold if cell.bold else self.font)
                if cell.underscore:
                    draw.line((left, top + self.height - 3, left + self.width - 1,
                               top + self.height - 3), fill=fg)
        return image


def record(output):
    with tempfile.TemporaryDirectory() as work_dir, tempfile.TemporaryDirectory() as home:
        work = Path(work_dir)
        program, misc, library = build(work)
        port, sites = fake_mattermost.serve(work_dir)
        settings(home, sites)
        acme, oss = sites

        import importlib.util
        spec = importlib.util.spec_from_file_location("chat_pty", ROOT / "tests" / "chat-pty.py")
        chat_pty = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(chat_pty)

        popen = chat_pty.subprocess.Popen

        def demo_popen(*args, **kwargs):
            # The keys below are sent as a terminal without the kitty protocol sends them.
            kwargs["env"].update(LD_PRELOAD=str(library), TURBOMOST_DEMO_PORT=str(port),
                                 TURBOMOST_KITTY_KEYBOARD="0")
            kwargs["env"].pop("TURBOMOST_SKIN", None)
            return popen(*args, **kwargs)

        chat_pty.subprocess.Popen = demo_popen
        chat = chat_pty.Chat(str(program), str(misc), COLS, ROWS, home)
        chat.reply_to_probe = False
        screen = lambda: "\n".join(chat.screen.display)
        painter = Painter()
        frames = []

        def settle(seconds=0.4):
            end = time.monotonic() + seconds
            while time.monotonic() < end:
                chat.read(0.05)

        def shot(ms):
            frames.append((painter.paint(chat.screen), ms))

        def wait(text, seconds=8):
            end = time.monotonic() + seconds
            while text not in screen():
                if time.monotonic() > end:
                    raise AssertionError(f"{text!r} did not come\n{screen()}")
                chat.read(0.05)
            settle()

        def keys(text, ms=110):
            for char in text:
                chat.send(char)
                settle(0.08)
                shot(ms)

        def row(name):
            return next(y for y, line in enumerate(chat.screen.display) if name in line[:24]) + 1

        try:
            # Both servers come in, the pinned channel is open.
            wait("tom.becker", 15)
            wait("town-square", 15)
            chat.click(8, row("# release"))
            wait("--dry-run")
            shot(2600)

            # Another channel, then a direct message comes in.
            chat.click(8, row("# design"))
            wait("darker header")
            shot(1500)
            acme.live(acme.ids["general"], "tom.becker", "Cake in the kitchen!")
            settle(0.8)
            shot(1600)

            # The thread of the build, and a reply to it.
            chat.click(8, row("# release"))
            wait("--dry-run")
            line = next(y for y, text in enumerate(chat.screen.display) if "rc2" in text)
            chat.click(60, line + 1)
            settle()
            chat.send("\x1bOR")  # F3
            wait("Thread")
            shot(1400)
            keys("Thanks all, tagging rc3 now.")
            chat.send("\r")
            settle(0.8)
            shot(1800)
            chat.send("\x1b")
            settle(1.2)  # a lone Esc waits a second for the rest of a key

            # Search with a typo.
            chat.send("\x1b[18~")  # F7
            settle()
            keys("migrte", 140)
            settle()
            shot(1800)
            chat.send("\x1b")
            settle(1.2)  # a lone Esc waits a second for the rest of a key

            # The files of the channel.
            chat.send("\x1bf")
            wait("request-path.png")
            shot(1800)
            chat.send("\x1bf")
            settle()

            # The notifications of the conversations.
            chat.click(chat.cell_column(0, "Channel") + 1, 1)
            wait("Notifications...")
            shot(1100)
            chat.send("o")
            wait("ALL THE OTHERS")
            shot(2600)
            chat.send("\x1b")
            settle(1.2)  # a lone Esc waits a second for the rest of a key
            shot(1200)
            chat.send("\x1b[21~")  # F10
            settle()
        finally:
            chat.close()

        first, *rest = [frame for frame, _ in frames]
        first.save(output, save_all=True, append_images=rest, loop=0, optimize=True,
                   duration=[ms for _, ms in frames])
        print(f"{output}: {len(frames)} frames")


def window_of(name):
    """The X window of the class name, or None."""
    listing = subprocess.run(["xprop", "-root", "_NET_CLIENT_LIST"], capture_output=True,
                             text=True).stdout
    for xid in listing.split("#", 1)[-1].replace(",", " ").split():
        props = subprocess.run(["xprop", "-id", xid, "WM_CLASS"], capture_output=True, text=True).stdout
        if f'"{name}"' in props:
            return int(xid, 16)
    return None


def screenshot(output):
    import gi
    gi.require_version("Gdk", "3.0")
    gi.require_version("GdkX11", "3.0")
    from gi.repository import Gdk, GdkX11

    with tempfile.TemporaryDirectory() as work_dir, tempfile.TemporaryDirectory() as home:
        work = Path(work_dir)
        program, misc, library = build(work)
        port, sites = fake_mattermost.serve(work_dir)
        settings(home, sites)

        # The pinned channel, its files, the picture of the first one
        keys = [[5, "\x1b[<0;10;4M\x1b[<0;10;4m"], [2, "\x1bf"], [2, "\r"]]
        env = dict(os.environ, XDG_CONFIG_HOME=home, XDG_CACHE_HOME=home, XDG_DATA_HOME=home,
                   TURBOMOST_DATADIR=str(misc), LD_PRELOAD=str(library),
                   TURBOMOST_DEMO_PORT=str(port), LC_ALL="C.UTF-8",
                   DRIVE_LOG=os.environ.get("DRIVE_LOG", ""))
        settings_file = Path.home() / ".config" / "kitty" / "kitty.conf"
        kitty = subprocess.Popen(
            ["kitty", "--config", str(settings_file) if settings_file.exists() else "NONE",
             "-o", "remember_window_size=no", "-o", f"initial_window_width={COLS}c",
             "-o", f"initial_window_height={ROWS}c", "--class", "turbomost-demo",
             "--title", "turbomost", sys.executable, str(HERE / "drive.py"), json.dumps(keys),
             str(program)], env=env)
        try:
            time.sleep(sum(delay for delay, _ in keys) + 4)
            xid = window_of("turbomost-demo")
            if xid is None:
                raise SystemExit("the window of kitty was not found")
            display = GdkX11.X11Display.get_default()
            window = GdkX11.X11Window.foreign_new_for_display(display, xid)
            image = Gdk.pixbuf_get_from_window(window, 0, 0, window.get_width(), window.get_height())
            image.savev(output, "png", [], [])
            print(f"{output}: {image.get_width()}x{image.get_height()}")
        finally:
            kitty.terminate()
            kitty.wait()


if __name__ == "__main__":
    if len(sys.argv) > 2 and sys.argv[1] == "--screenshot":
        screenshot(sys.argv[2])
    else:
        record(sys.argv[1] if len(sys.argv) > 1 else "turbomost.gif")
