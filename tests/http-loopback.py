"""Serve a local HTTP fixture for the curl worker and notification pipe."""

import errno
import http.server
import os
import subprocess
import sys
import threading


class Fixture(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        status = {
            "/api/v4/users/me": 200,
            "/unauthorized": 401,
            "/rate-limited": 429,
        }.get(self.path, 404)
        body = b'{"id":"me","username":"fixture"}' if status == 200 else b"{}"
        self.send_response(status)
        if status == 429:
            self.send_header("Retry-After", "60")
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *_):
        pass


def run(executable):
    try:
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Fixture)
    except PermissionError as error:
        if error.errno in (errno.EPERM, errno.EACCES):
            print("Loopback socket is unavailable in this environment")
            return 77
        raise

    with server:
        thread = threading.Thread(target=server.serve_forever)
        thread.start()
        try:
            url = f"http://127.0.0.1:{server.server_port}"
            return subprocess.run([os.path.abspath(executable), url], timeout=20).returncode
        finally:
            server.shutdown()
            thread.join()


if __name__ == "__main__":
    sys.exit(run(sys.argv[1]))
