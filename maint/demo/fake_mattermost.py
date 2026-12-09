"""A Mattermost server with made-up people and messages, for the demo recording.

It answers the REST and WebSocket requests turbomost makes, for two sites told apart by the Host
header. Nothing here is real: the names, the companies and the messages are invented.
"""

import base64
import hashlib
import io
import json
import ssl
import struct
import subprocess
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from PIL import Image, ImageDraw, ImageFont

NOW = int(time.time() * 1000)
MINUTE = 60 * 1000


def ident(name):
    """A Mattermost ID of 26 characters."""
    return hashlib.sha1(name.encode()).hexdigest()[:26]


def picture():
    """A made-up diagram, as a PNG."""
    font = ImageFont.truetype("/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf", 22)
    title = ImageFont.truetype("/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf", 30)
    image = Image.new("RGB", (640, 360), "#f4f6fb")
    draw = ImageDraw.Draw(image)
    for name, x in [("client", 30), ("gateway", 245), ("service", 460)]:
        draw.rounded_rectangle((x, 140, x + 150, 230), 16, fill="#0f4c81")
        draw.text((x + 75, 185), name, fill="white", font=font, anchor="mm")
    for x in (180, 395):
        draw.line((x + 6, 185, x + 59, 185), fill="#12b5a5", width=8)
    draw.text((320, 70), "Release 2.4: request path", fill="#0f4c81", font=title, anchor="mm")
    data = io.BytesIO()
    image.save(data, "PNG")
    return data.getvalue()


class Site:
    """One server: its team, people, channels and posts."""

    def __init__(self, host, team, me, people):
        self.host = host
        self.team = ident(host + "/team")
        self.team_name = team
        self.me = ident(me)
        self.users = {ident(name): name for name in [me] + people}
        self.channels = []
        self.posts = {}  # channel ID -> list of posts
        self.members = {}  # channel ID -> messages read
        self.files = {}
        self.sockets = []

    def channel(self, name, display, kind="O", read=None):
        cid = ident(self.host + "/" + name)
        self.channels.append(dict(id=cid, name=name, display_name=display, type=kind,
                                  team_id=self.team if kind in "OP" else ""))
        self.posts[cid] = []
        self.members[cid] = read
        return cid

    def direct(self, other):
        a, b = sorted((self.me, ident(other)))
        return self.channel(f"{a}__{b}", "", "D")

    def post(self, cid, who, text, minutes_ago, root=None, file=None):
        pid = ident(f"{self.host}/{cid}/{len(self.posts[cid])}/{text}")
        at = NOW - minutes_ago * MINUTE
        post = dict(id=pid, channel_id=cid, user_id=ident(who), message=text, create_at=at,
                    update_at=at, edit_at=0, delete_at=0, root_id=root or "", reply_count=0)
        if file is not None:
            fid = ident(pid + "/file")
            name, data = file
            self.files[fid] = data
            post["file_ids"] = [fid]
            post["metadata"] = {"files": [dict(id=fid, name=name, size=len(data))]}
        if root is not None:
            for other in self.posts[cid]:
                if other["id"] == root:
                    other["reply_count"] += 1
        self.posts[cid].append(post)
        return pid

    def total(self, cid):
        return len([p for p in self.posts[cid] if not p["root_id"]]) + \
            len([p for p in self.posts[cid] if p["root_id"]])

    def live(self, cid, who, text):
        """A message posted while the program runs."""
        pid = self.post(cid, who, text, 0)
        post = next(p for p in self.posts[cid] if p["id"] == pid)
        event = dict(event="posted", seq=len(self.posts[cid]) + 10,
                     data=dict(post=json.dumps(post), sender_name="@" + who,
                               mentions=json.dumps([])))
        for send in list(self.sockets):
            try:
                send(event)
            except OSError:
                self.sockets.remove(send)


def acme():
    site = Site("acme.localhost", "ACME", "sam.taylor",
                ["maria.lopez", "dev.kumar", "tom.becker", "yuki.tanaka", "omar.haddad"])
    general = site.channel("general", "general", read=6)
    release = site.channel("release", "release", read=0)
    design = site.channel("design", "design", read=1)
    site.channel("ops", "ops", "P", read=2)
    maria = site.direct("maria.lopez")
    site.direct("dev.kumar")

    for i, (who, text) in enumerate([
            ("tom.becker", "Morning! Coffee machine on 3 is fixed."),
            ("yuki.tanaka", "Reminder: all-hands at 16:00 in the big room."),
            ("omar.haddad", "Who borrowed the HDMI adapter from room B?"),
            ("maria.lopez", "Lunch order closes at 11:30."),
            ("dev.kumar", "Thanks Tom, life saver."),
            ("tom.becker", "New badges are at the front desk."),
            ("yuki.tanaka", "Slides for today: in the shared drive under all-hands/.")]):
        site.post(general, who, text, 300 - i * 30)

    site.post(release, "maria.lopez", "**Release 2.4** goes out on Thursday. Freeze is tomorrow at noon.", 190)
    root = site.post(release, "dev.kumar",
                     "Build `2.4.0-rc2` is green on every platform:\n"
                     "- linux x86_64 and arm64\n- macOS\n- windows", 150)
    site.post(release, "tom.becker", "Smoke tests passed on staging.", 140, root=root)
    site.post(release, "yuki.tanaka", "Docs are updated, the changelog too.", 135, root=root)
    site.post(release, "omar.haddad",
              "The migration needs one step by hand:\n"
              "```sh\nacmectl db migrate --to 2.4 --dry-run\nacmectl db migrate --to 2.4\n```", 95)
    site.post(release, "maria.lopez", "Here is the request path after the change:", 60,
              file=("request-path.png", picture()))
    site.post(release, "sam.taylor", "Looks good. I will tag rc3 after lunch.", 40)
    site.post(release, "dev.kumar", "Note the new `--dry-run` flag, it prints the plan first.", 12)

    site.post(design, "yuki.tanaka", "First draft of the new onboarding screens is up.", 220)
    site.post(design, "maria.lopez", "Love the colors. Can we try a darker header?", 200)
    site.post(design, "yuki.tanaka", "Sure, v2 by tomorrow.", 180)

    site.post(maria, "maria.lopez", "Can you review my pull request before the freeze?", 25)
    site.post(maria, "sam.taylor", "Yes, on it.", 20)
    site.members[maria] = None
    site.ids = dict(general=general, release=release, design=design, maria=maria)
    return site


def oss():
    site = Site("oss.localhost", "Open Source", "sam.taylor",
                ["lena.fischer", "kenji.sato", "ada.moreau"])
    town = site.channel("town-square", "town-square", read=1)
    contrib = site.channel("contributors", "contributors", read=0)
    lena = site.direct("lena.fischer")
    site.post(town, "kenji.sato", "Welcome to the new contributors this week!", 400)
    site.post(town, "ada.moreau", "Meetup next Friday, details on the website.", 300)
    site.post(contrib, "lena.fischer", "Good first issues are labelled now.", 280)
    site.post(contrib, "kenji.sato", "I can mentor two people on the parser.", 260)
    site.post(lena, "lena.fischer", "Thanks for the review yesterday!", 500)
    site.ids = dict(town=town, contrib=contrib, lena=lena)
    return site


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    sites = {}

    def log_message(self, *args):
        pass

    def site(self):
        return self.sites[self.headers.get("Host", "").split(":")[0]]

    def reply(self, body, code=200, kind="application/json"):
        data = body if isinstance(body, bytes) else json.dumps(body).encode()
        self.send_response(code)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        self.route(None)

    def do_POST(self):
        length = int(self.headers.get("Content-Length", 0))
        self.route(json.loads(self.rfile.read(length) or b"null"))

    def do_PUT(self):
        self.do_POST()

    def posts(self, items):
        return dict(order=[p["id"] for p in reversed(items)], posts={p["id"]: p for p in items})

    def route(self, body):
        site = self.site()
        path, _, query = self.path.removeprefix("/api/v4").partition("?")
        parts = path.strip("/").split("/")
        if path == "/websocket":
            return self.websocket(site)
        if path == "/users/me":
            return self.reply(dict(id=site.me, username=site.users[site.me]))
        if path == "/users/me/teams":
            return self.reply([dict(id=site.team, display_name=site.team_name)])
        if path.endswith("/channels/members"):
            return self.reply([dict(channel_id=c["id"], mention_count=0,
                                    msg_count=site.total(c["id"]) if site.members[c["id"]] is None
                                    else site.members[c["id"]]) for c in site.channels])
        if path.startswith("/users/me/teams/") and path.endswith("/channels"):
            return self.reply([dict(c, total_msg_count=site.total(c["id"])) for c in site.channels])
        if path == "/users/ids":
            return self.reply([dict(id=i, username=site.users[i]) for i in body if i in site.users])
        if path == "/channels/members/me/view":
            site.members[body["channel_id"]] = None
            return self.reply(dict(status="OK"))
        if len(parts) == 3 and parts[0] == "channels" and parts[2] == "posts":
            items = site.posts.get(parts[1], [])
            if "before=" in query:
                items = []
            return self.reply(self.posts(items))
        if len(parts) == 3 and parts[0] == "posts" and parts[2] == "thread":
            for items in site.posts.values():
                thread = [p for p in items if parts[1] in (p["id"], p["root_id"])]
                if thread:
                    return self.reply(self.posts(thread))
        if path.endswith("/posts/search"):
            words = [w.rstrip("*").lower() for w in body["terms"].split()]
            found = [p for items in site.posts.values() for p in items
                     if all(any(t.lower().startswith(w) for t in p["message"].split()) for w in words)]
            return self.reply(self.posts(found))
        if len(parts) == 2 and parts[0] == "files":
            return self.reply(site.files[parts[1]], kind="image/png")
        if path == "/posts":
            post = dict(id=ident(body["message"] + str(time.time())), channel_id=body["channel_id"],
                        user_id=site.me, message=body["message"], create_at=int(time.time() * 1000),
                        update_at=int(time.time() * 1000), edit_at=0, delete_at=0,
                        root_id=body.get("root_id", ""), pending_post_id=body.get("pending_post_id", ""),
                        reply_count=0)
            site.posts[body["channel_id"]].append(post)
            return self.reply(post, 201)
        return self.reply({}, 404)

    def websocket(self, site):
        accept = base64.b64encode(hashlib.sha1(
            (self.headers["Sec-WebSocket-Key"] + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()
        ).digest()).decode()
        self.send_response(101)
        self.send_header("Upgrade", "websocket")
        self.send_header("Connection", "Upgrade")
        self.send_header("Sec-WebSocket-Accept", accept)
        self.end_headers()
        lock = threading.Lock()

        def send(message):
            data = json.dumps(message).encode()
            head = bytes([129]) + (bytes([len(data)]) if len(data) < 126
                                   else b"\x7e" + struct.pack(">H", len(data)))
            with lock:
                self.wfile.write(head + data)
                self.wfile.flush()

        send(dict(status="OK", seq_reply=1))
        site.sockets.append(send)
        try:
            while self.rfile.read(1):
                pass
        except OSError:
            pass
        self.close_connection = True


def serve(directory):
    """Start the server on a port of its own; returns the port and the sites."""
    key, cert = f"{directory}/key.pem", f"{directory}/cert.pem"
    subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", key,
                    "-out", cert, "-days", "1", "-subj", "/CN=localhost"],
                   check=True, capture_output=True)
    sites = [acme(), oss()]
    Handler.sites = {site.host: site for site in sites}
    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    server.daemon_threads = True
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(cert, key)
    server.socket = context.wrap_socket(server.socket, server_side=True)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server.server_port, sites
