"""Drive the real D-Bus receiver with fixture callbacks and no external server."""

import errno
import os
from pathlib import Path
import select
import socket
import subprocess
import sys
import tempfile
import time
import urllib.parse


def open_uri(uri):
    subprocess.run(
        ["gdbus", "call", "--session", "--dest", "org.turbomost.Login",
         "--object-path", "/org/turbomost/Login", "--method", "org.freedesktop.Application.Open",
         repr([uri]), "{}"],
        check=True, capture_output=True, timeout=4,
    )


def exercise(executable, home):
    profile = Path(home) / "turbomost"
    profile.mkdir()
    (profile / "ini").write_text("[turbomost]\nhost=https://127.0.0.1:1\n", encoding="utf-8")
    env = {
        "HOME": home,
        "XDG_CONFIG_HOME": home,
        "XDG_DATA_HOME": home,
        "XDG_CACHE_HOME": home,
        "DBUS_SESSION_BUS_ADDRESS": os.environ["DBUS_SESSION_BUS_ADDRESS"],
        "TERM": "dumb",
        "ASAN_OPTIONS": os.environ.get("ASAN_OPTIONS", "detect_leaks=0"),
        "UBSAN_OPTIONS": os.environ.get("UBSAN_OPTIONS", "halt_on_error=1"),
    }
    with subprocess.Popen([executable, "--login"], env=env,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE) as process:
        output = bytearray()
        deadline = time.monotonic() + 5
        try:
            while b"Waiting for sign-in" not in output:
                remaining = deadline - time.monotonic()
                if remaining <= 0 or not select.select([process.stdout], [], [], remaining)[0]:
                    raise AssertionError(bytes(output))
                chunk = os.read(process.stdout.fileno(), 4096)
                if not chunk:
                    raise AssertionError(process.stderr.read())
                output.extend(chunk)

            url = next(line.decode() for line in output.splitlines() if line.startswith(b"https://"))
            parsed = urllib.parse.urlsplit(url)
            nonce = urllib.parse.parse_qs(parsed.query, strict_parsing=True)["desktop_token"][0]
            assert parsed.path == "/oauth/gitlab/login"
            assert nonce.startswith("dev-") and len(nonce) == 68
            open_uri("mattermost-dev://127.0.0.1:1/login/desktop"
                     "?client_token=dev-wrong&server_token=fixture")
            open_uri(f"mattermost-dev://127.0.0.1:1/login/desktop"
                     f"?client_token={nonce}&server_token=fixture")
            stdout, stderr = process.communicate(timeout=10)
            assert process.returncode == 1, stderr
            assert b"did not return a session token" in stderr, stderr
            assert b"POST /api/v4/users/login/desktop_token" in stdout, stdout
            assert b"Request failed" in stdout, stdout
            assert b"\x1b" not in bytes(output) + stdout + stderr
            assert not (profile / "token").exists()
        finally:
            if process.poll() is None:
                process.kill()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        if len(sys.argv) == 3:
            try:
                with socket.socket(socket.AF_UNIX) as probe:
                    probe.bind(str(Path(directory) / "probe"))
            except PermissionError as error:
                if error.errno in (errno.EPERM, errno.EACCES):
                    print("An isolated D-Bus session is unavailable in this environment")
                    sys.exit(77)
                raise
            command = [sys.argv[2], "--", sys.executable, __file__, sys.argv[1]]
            sys.exit(subprocess.run(command, timeout=20).returncode)
        exercise(os.path.abspath(sys.argv[1]), directory)
