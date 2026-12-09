"""Run a program in this terminal and type keys into it at set times.

    python3 drive.py KEYS PROGRAM [ARGUMENTS...]

KEYS is a JSON list of [seconds, text] pairs: each text is typed that many seconds after the
one before. What the program writes and what the terminal answers pass through unchanged, so the
terminal draws pictures for it as it would without this in between. With DRIVE_LOG set, what the
program writes is also appended to that file.
"""

import fcntl
import json
import os
import pty
import select
import sys
import termios
import time
import tty


def main():
    keys = json.loads(sys.argv[1])
    pid, master = pty.fork()
    if pid == 0:
        os.execvp(sys.argv[2], sys.argv[2:])

    size = fcntl.ioctl(sys.stdin.fileno(), termios.TIOCGWINSZ, b"\0" * 8)
    fcntl.ioctl(master, termios.TIOCSWINSZ, size)
    tty.setraw(sys.stdin.fileno())
    log = open(os.environ["DRIVE_LOG"], "ab") if os.environ.get("DRIVE_LOG") else None

    due = time.monotonic() + keys[0][0] if keys else None
    while True:
        timeout = max(0.0, due - time.monotonic()) if keys else None
        ready, _, _ = select.select([master, sys.stdin], [], [], timeout)
        if master in ready:
            try:
                data = os.read(master, 65536)
            except OSError:
                break
            if not data:
                break
            os.write(sys.stdout.fileno(), data)
            if log is not None:
                log.write(data)
                log.flush()
        if sys.stdin in ready:
            os.write(master, os.read(sys.stdin.fileno(), 65536))
        if keys and time.monotonic() >= due:
            os.write(master, keys.pop(0)[1].encode())
            if keys:
                due = time.monotonic() + keys[0][0]
    os.waitpid(pid, 0)


if __name__ == "__main__":
    main()
