"""Check that the text of the chat can be read in every skin."""

import configparser
from pathlib import Path
import sys

NAMES = ("black", "red", "green", "brown", "blue", "magenta", "cyan", "lightgray", "gray",
         "brightred", "brightgreen", "yellow", "brightblue", "brightmagenta", "brightcyan", "white")
# The first 16 colors are the terminal's own: these are of xterm and of kitty.
PALETTES = (
    "000000 cd0000 00cd00 cdcd00 0000ee cd00cd 00cdcd e5e5e5"
    " 7f7f7f ff0000 00ff00 ffff00 5c5cff ff00ff 00ffff ffffff",
    "000000 cc0403 19cb00 cecb00 0d73cc cb1ed1 0dcdcd dddddd"
    " 767676 f2201f 23fd00 fffd00 1a8fff fd28ff 14ffff ffffff",
)
PALETTES = [[tuple(bytes.fromhex(color)) for color in palette.split()] for palette in PALETTES]
CUBE = (0, 95, 135, 175, 215, 255)

# The colors of the chat, what stands for a color the skin does not set, and the contrast wanted:
# 4.5 is what WCAG asks of text. What stands on the plain background need not be clearer than the
# plain text is: the blue of some terminals is too light for any skin.
ROLES = {
    "text": (("editor", "_default_"), None, 4.5),
    "name": (("editor", "chatname"), None, 4.5),
    "title": (("editor", "chattitle"), None, 4.5),
    "time": (("editor", "chattime"), None, 3.5),
    "code": (("editor", "chatcode"), None, 4.5),
    "quote": (("editor", "chatquote"), None, 4.5),
    "reply": (("editor", "chatreply"), None, 4.5),
    "selected": (("editor", "chatselected"), None, 3),
    "found": (("editor", "chatfound"), ("editor", "editmarked"), 4.5),
    "compose": (("editor", "chatcompose"), ("core", "input"), 4.5),
    "composequiet": (("editor", "chatcomposequiet"), ("core", "inputunchanged"), 4.5),
    "current": (("editor", "chatcurrent"), ("dialog", "dselfocus"), 4.5),
    "currentquiet": (("editor", "chatcurrentquiet"), ("dialog", "dselnormal"), 4.5),
    "buttons": (("editor", "editframeactive"), None, 3.5),
    "status": (("statusbar", "_default_"), None, 4.5),
    "menu": (("menu", "menuinactive"), None, 4.5),
    "keys": (("buttonbar", "button"), None, 4.5),
    "keynumbers": (("buttonbar", "hotkey"), None, 4.5),
}


# The colors of emoji come with the font: these are of Noto. What stands on the plain background
# must differ from it enough to be seen.
EMOJI = {
    "\U0001f464": ((25, 118, 210), 3),
    "\U0001f465": ((25, 118, 210), 3),
    "\U0001f4ce": ((109, 161, 177), 2),
}


class Skin:
    def __init__(self, path):
        self.ini = configparser.ConfigParser(interpolation=None, strict=False, delimiters=("=",),
                                             comment_prefixes=("#",), default_section="\0")
        self.ini.optionxform = str
        self.ini.read(path, encoding="utf-8")

    def raw(self, section, key):
        value = self.ini.get(section, key, fallback=None)
        return None if value is None else [part.strip() for part in value.split(";")]

    def names(self, section, key):
        """The foreground and the background, by the rules of lib/skin/colors.c."""
        result = []
        for part in (0, 1):
            for place in ((section, key), (section, "_default_"), ("core", "_default_")):
                value = self.raw(*place)
                if value is not None and part < len(value) and value[part]:
                    result.append(value[part])
                    break
            else:
                result.append("default")
        return result

    def alias(self, name):
        for _ in range(10):
            target = self.ini.get("aliases", name, fallback=None)
            if target is None:
                return name
            name = target.strip()
        return name

    def rgb(self, name, palette, background):
        name = self.alias(name)
        if name in ("default", "base"):
            return (0, 0, 0) if background else palette[7]
        if name in NAMES:
            number = NAMES.index(name)
        elif name.startswith("color"):
            number = int(name[5:])
        elif name.startswith("gray"):
            number = 232 + int(name[4:])
        elif name.startswith("rgb"):
            return tuple(CUBE[int(digit)] for digit in name[3:])
        elif name.startswith("#"):
            digits = name[1:] if len(name) == 7 else "".join(digit * 2 for digit in name[1:])
            return tuple(bytes.fromhex(digits))
        else:
            raise ValueError(f"unknown color {name!r}")
        if number < 16:
            return palette[number]
        if number >= 232:
            return (8 + 10 * (number - 232),) * 3
        number -= 16
        return CUBE[number // 36], CUBE[number // 6 % 6], CUBE[number % 6]

    def contrast(self, foreground, background):
        return min(contrast(self.rgb(foreground, palette, False), self.rgb(background, palette, True))
                   for palette in PALETTES)

    def role(self, role):
        place, fallback, _ = ROLES[role]
        return self.names(*(place if fallback is None or self.raw(*place) else fallback))


def luminance(color):
    linear = [value / 3294.6 if value <= 10 else ((value / 255 + 0.055) / 1.055) ** 2.4
              for value in color]
    return 0.2126 * linear[0] + 0.7152 * linear[1] + 0.0722 * linear[2]


def contrast(one, other):
    dark, light = sorted((luminance(one), luminance(other)))
    return (light + 0.05) / (dark + 0.05)


def main(directory):
    failures = []
    skins = sorted(Path(directory).glob("*.ini"))
    assert skins, directory
    for path in skins:
        skin = Skin(path)
        for role, (place, fallback, wanted) in ROLES.items():
            if fallback is None and skin.raw(*place) is None and place[1].startswith("chat"):
                failures.append(f"{path.stem}: {place[1]} is not set")
                continue
            foreground, background = skin.role(role)
            value = skin.contrast(foreground, background)
            if background == skin.role("text")[1]:
                wanted = min(wanted, skin.contrast(*skin.role("text")) - 0.01)
            if value < wanted:
                failures.append(f"{path.stem}: {role} {foreground} on {background}:"
                                f" the contrast is {value:.1f}, not {wanted:.1f}")
        if skin.role("keynumbers") == skin.role("keys"):
            failures.append(f"{path.stem}: the numbers of the key bar look like its labels")
        background = skin.role("text")[1]
        for key in ("chat-direct-char", "chat-group-char", "chat-file-char"):
            glyph = skin.ini.get("widget-editor", key, fallback="")
            color, wanted = EMOJI.get(glyph, (None, 0))
            if color is not None:
                value = min(contrast(color, skin.rgb(background, palette, True)) for palette in PALETTES)
                if value < wanted:
                    failures.append(f"{path.stem}: {key} {glyph} on {background}:"
                                    f" the contrast is {value:.1f}, not {wanted}")
    print("\n".join(failures))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1]))
