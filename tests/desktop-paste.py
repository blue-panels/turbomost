"""Exercise the hidden console fallback without a browser or a live server."""

import os
from pathlib import Path
import pty
import select
import signal
import subprocess
import sys
import tempfile
import termios
import time
import urllib.parse


def exercise(executable, home, cancel):
    profile = Path(home) / "turbomost"
    profile.mkdir()
    (profile / "ini").write_text("[turbomost]\nhost=https://127.0.0.1:1\n", encoding="utf-8")
    env = {
        "HOME": home,
        "XDG_CONFIG_HOME": home,
        "XDG_DATA_HOME": home,
        "XDG_CACHE_HOME": home,
        "DBUS_SESSION_BUS_ADDRESS": f"unix:path={home}/no-session-bus",
        "TERM": "dumb",
        "ASAN_OPTIONS": os.environ.get("ASAN_OPTIONS", "detect_leaks=0"),
        "UBSAN_OPTIONS": os.environ.get("UBSAN_OPTIONS", "halt_on_error=1"),
    }
    master, slave = pty.openpty()
    original = termios.tcgetattr(slave)
    process = subprocess.Popen([executable, "--login"], env=env, stdin=slave,
                               stdout=slave, stderr=slave)
    output = bytearray()

    def until(text):
        deadline = time.monotonic() + 4
        while text not in output:
            if time.monotonic() >= deadline:
                raise AssertionError(bytes(output))
            if select.select([master], [], [], 0.05)[0]:
                output.extend(os.read(master, 8192))

    try:
        until(b"Waiting for sign-in")
        assert b"The pasted link is hidden" in output
        assert termios.tcgetattr(slave)[3] & termios.ECHO == 0
        if cancel:
            process.send_signal(signal.SIGINT)
            until(b"Sign-in cancelled.")
        else:
            link = next(line.decode() for line in output.splitlines() if line.startswith(b"https://"))
            nonce = urllib.parse.parse_qs(urllib.parse.urlsplit(link).query)["desktop_token"][0]
            os.write(master, b"https://127.0.0.1:1/login/desktop?client_token=old&server_token=fixture\n")
            until(b"This link does not match the current sign-in.")
            os.write(master, f"https://127.0.0.1:1/login/desktop?"
                     f"client_token={nonce}&server_token=fixture\n".encode())
            until(b"POST /api/v4/users/login/desktop_token")
            until(b"Mattermost did not return a session token.")
        assert process.wait(timeout=5) == 1
        assert b"server_token=" not in output
        assert termios.tcgetattr(slave) == original
        assert not (profile / "token").exists()
    finally:
        if process.poll() is None:
            process.kill()
            process.wait()
        os.close(master)
        os.close(slave)


if __name__ == "__main__":
    for cancel_login in (False, True):
        with tempfile.TemporaryDirectory() as directory:
            exercise(os.path.abspath(sys.argv[1]), directory, cancel_login)
