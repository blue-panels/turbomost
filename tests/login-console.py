"""Check that login stays on a plain terminal and handles the OAuth loopback callback."""

import errno
import http.client
import os
from pathlib import Path
import select
import socket
import subprocess
import sys
import tempfile
import time
import urllib.parse


def configure(home, client=False, host=True):
    config = Path(home) / "turbomost"
    config.mkdir()
    value = "[turbomost]\n"
    if host:
        value += "host=https://mattermost.invalid\n"
    if client:
        value += "oauth_client_id=fixture-client\n"
    (config / "ini").write_text(value, encoding="utf-8")
    return {
        "HOME": home,
        "XDG_CONFIG_HOME": home,
        "XDG_CACHE_HOME": home,
        "XDG_DATA_HOME": home,
        "TERM": "dumb",
        "ASAN_OPTIONS": os.environ.get("ASAN_OPTIONS", "detect_leaks=0"),
        "UBSAN_OPTIONS": os.environ.get("UBSAN_OPTIONS", "halt_on_error=1"),
    }


def without_client(program, home):
    result = subprocess.run(
        [program, "--login-oauth"], env=configure(home), capture_output=True, timeout=5, text=True
    )
    assert result.returncode == 1, result
    assert "https://mattermost.invalid/login" in result.stdout, result
    assert "oauth_client_id" in result.stderr, result
    assert "\x1b" not in result.stdout + result.stderr, result


def without_host(program, home):
    env = configure(home, host=False)
    result = subprocess.run(
        [program, "--login"], env=env, input="http://mattermost.invalid\n",
        capture_output=True, timeout=5, text=True,
    )
    assert result.returncode == 1, result
    assert "Mattermost server (HTTPS):" in result.stdout, result
    assert "Enter a valid HTTPS address" in result.stderr, result

    result = subprocess.run(
        [program, "--login-oauth"], env=env, input="  https://mattermost.invalid/ \n",
        capture_output=True, timeout=5, text=True,
    )
    assert result.returncode == 1, result
    assert "https://mattermost.invalid/login" in result.stdout, result
    assert "oauth_client_id" in result.stderr, result
    assert (Path(home) / "turbomost" / "ini").read_text(encoding="utf-8") == "[turbomost]\n"


def callback(program, home):
    try:
        with socket.socket() as probe:
            probe.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            probe.bind(("127.0.0.1", 8765))
    except OSError as error:
        if error.errno in (errno.EPERM, errno.EACCES, errno.EADDRINUSE):
            print("OAuth loopback port is unavailable")
            return 77
        raise

    with subprocess.Popen(
        [program, "--login-oauth"], env=configure(home, client=True),
        stdout=subprocess.PIPE, stderr=subprocess.PIPE,
    ) as process:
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
            params = urllib.parse.parse_qs(parsed.query, strict_parsing=True)
            assert parsed.path == "/oauth/authorize"
            assert params["client_id"] == ["fixture-client"]
            assert params["redirect_uri"] == ["http://127.0.0.1:8765/callback"]
            assert params["code_challenge_method"] == ["S256"]
            assert len(params["code_challenge"][0]) == 43

            for state, expected in (("wrong", 400), (params["state"][0], 200)):
                connection = http.client.HTTPConnection("127.0.0.1", 8765, timeout=3)
                try:
                    query = urllib.parse.urlencode({"state": state, "error": "access_denied"})
                    connection.request("GET", f"/callback?{query}")
                    response = connection.getresponse()
                    assert response.status == expected
                    response.read()
                finally:
                    connection.close()

            stdout, stderr = process.communicate(timeout=5)
            assert process.returncode == 1, stderr
            assert b"sign-in was cancelled" in stderr, stderr
            assert b"\x1b" not in bytes(output) + stdout + stderr
            assert not (Path(home) / "turbomost" / "token").exists()
            return 0
        finally:
            if process.poll() is None:
                process.kill()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        executable = os.path.abspath(sys.argv[1])
        if len(sys.argv) == 2:
            without_client(executable, directory)
        elif sys.argv[2] == "no-host":
            without_host(executable, directory)
        else:
            # The second sign-in finds the connections of the first in TIME_WAIT.
            for attempt in ("first", "second"):
                home = Path(directory) / attempt
                home.mkdir()
                result = callback(executable, str(home))
                if result != 0:
                    sys.exit(result if attempt == "first" else 1)
