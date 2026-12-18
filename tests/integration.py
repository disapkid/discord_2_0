"""Run against a fresh database and four real sockets. Python 3.9+, no packages."""

import argparse
import base64
import hashlib
import http.client
import json
import os
import secrets
import socket
import struct
import subprocess
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack, contextmanager
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
HOST = "127.0.0.1"
PASSWORD = secrets.token_hex(12)
INVITE = secrets.token_hex(16)


class Server:
    def __init__(self, binary, db):
        self.binary, self.db = binary, db

    @contextmanager
    def run(self, **settings):
        with socket.socket() as probe:
            probe.bind((HOST, 0))
            self.addr = probe.getsockname()
        self.origin = f"http://{HOST}:{self.addr[1]}"
        env = {k: v for k, v in os.environ.items() if not k.startswith("KRUG_")}
        env.update(KRUG_PORT=str(self.addr[1]), KRUG_DB=str(self.db), KRUG_INVITE=INVITE)
        env.update(settings)
        proc = subprocess.Popen([self.binary], cwd=ROOT, env=env)
        try:
            deadline = time.monotonic() + 10
            while proc.poll() is None and time.monotonic() < deadline:
                try:
                    self.http("/health")
                    break
                except ConnectionRefusedError:
                    time.sleep(0.05)
            else:
                raise RuntimeError(f"Server failed to start, exit code {proc.poll()}")
            yield
        finally:
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(5)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()

    def http(self, path, body=None, cookie="", expect=(200,), content_type="application/json"):
        headers = {"Origin": self.origin, "Content-Type": content_type}
        if cookie:
            headers["Cookie"] = cookie
        conn = http.client.HTTPConnection(*self.addr, timeout=10)
        try:
            if body is None:
                conn.request("GET", path, headers=headers)
            else:
                conn.request("POST", path, body if isinstance(body, bytes) else json.dumps(body), headers)
            res = conn.getresponse()
            data = res.read()
            assert res.status in expect, (path, res.status, data)
            if path == "/health":
                assert res.getheader("X-Krug") == "1"
            if path.startswith("/api/files") or path == "/api/invite":
                return data
            value = res.getheader("Set-Cookie", "")
            if path in ("/api/register", "/api/login") and res.status == 200:
                assert value and "httponly" in value.lower(), "Missing HttpOnly cookie"
            return value.split(";")[0]
        finally:
            conn.close()

    @contextmanager
    def ws(self, cookie, origin=None, expect=(101,), video_key=None):
        with socket.create_connection(self.addr, timeout=6) as sock, sock.makefile("rb") as stream:
            key = base64.b64encode(os.urandom(16)).decode("ascii")
            endpoint = "/video" if video_key else "/ws"
            request = (
                f"GET {endpoint} HTTP/1.1\r\nHost: {HOST}:{self.addr[1]}\r\n"
                f"Origin: {origin or self.origin}\r\nCookie: {cookie}\r\n"
                f"Sec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n"
                "Connection: Upgrade\r\nUpgrade: websocket\r\n\r\n"
            )
            sock.sendall(request.encode("ascii"))
            status = int(stream.readline().split()[1])
            headers = http.client.parse_headers(stream)
            assert status in expect, f"WebSocket upgrade returned HTTP {status}"
            if status != 101:
                yield None
                return
            raw = (key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode("ascii")
            accept = base64.b64encode(hashlib.sha1(raw).digest()).decode("ascii")
            assert headers["Sec-WebSocket-Accept"] == accept
            client = Client(sock, stream, video_key)
            try:
                yield client
            finally:
                try:
                    client.send_frame(8, struct.pack("!H", 1000))
                except OSError:
                    pass


class Client:
    """Small RFC 6455 client for the unfragmented frames sent by Krug."""

    def __init__(self, sock, stream, video_key=None):
        self.sock, self.stream = sock, stream
        if video_key:
            self.id = "video"
            self.send_frame(1, video_key.encode())
            self.wait("ready")
            return
        self.hello = self.wait("hello")
        self.id = self.hello["me"]

    def send_frame(self, opcode, data):
        size = len(data)
        if size < 126:
            length = bytes([128 | size])
        elif size <= 65535:
            length = struct.pack("!BH", 254, size)
        else:
            length = struct.pack("!BQ", 255, size)
        key = os.urandom(4)
        masked = bytes(b ^ key[i % 4] for i, b in enumerate(data))
        self.sock.sendall(bytes([128 | opcode]) + length + key + masked)

    def send(self, kind, **fields):
        self.send_frame(1, json.dumps(dict(type=kind, **fields)).encode())

    def wait(self, kind, where=lambda event: True):
        deadline = time.monotonic() + 6
        while time.monotonic() < deadline:
            head = self.stream.read(2)
            assert len(head) == 2, f"Socket closed while waiting for {kind}"
            tag, size = head
            assert tag & 128 and size < 128, "Unexpected fragmented or masked frame"
            if size == 126:
                size = int.from_bytes(self.stream.read(2), "big")
            elif size == 127:
                size = int.from_bytes(self.stream.read(8), "big")
            assert size <= 1 << 20
            data = self.stream.read(size)
            if tag == 0x89:
                self.send_frame(10, data)
                continue
            if tag == 0x82:
                assert kind in ("audio", "video"), f"Unexpected binary frame for {self.id}"
                return data
            assert tag == 0x81, (tag, data)
            if kind == "ready":
                assert data == b"ready"
                return
            event = json.loads(data)
            if event["type"] == kind and where(event):
                return event
            assert event["type"] in ("users", "channels", "message", "deleted"), (kind, event)
        raise TimeoutError(kind)

    def history(self, channel, before=0):
        self.send("history", channel=channel, before=before)
        result = self.wait("history")
        assert result["channel"] == channel and result["before"] == before
        return result["messages"]

    def voice(self, active=True, muted=False, deaf=False):
        self.send("voice", active=active, muted=muted, deaf=deaf)
        self.wait("users", lambda e: any(
            u["id"] == self.id and u["voice"] == active and u["muted"] == muted
            and u["deaf"] == deaf for u in e["users"]
        ))


def test_chat(a, b, c, d):
    a.send("create", name="Новинки")
    for client in (a, b, c, d):
        channels = client.wait("channels")["channels"]
        channel = next(ch["id"] for ch in channels if ch["name"] == "Новинки")

    post = dict(channel=channel, body="Привет! 🚀", nonce=secrets.token_hex(16))
    a.send("post", **post)
    sent = a.wait("message")["message"]
    assert sent["user"] == a.id and sent["body"] == post["body"]
    for client in (b, c, d):
        assert client.wait("message")["message"] == sent
    a.send("post", **post)
    assert a.history(channel) == [sent], "Retry duplicated a message"
    assert not c.history(a.hello["channels"][0]["id"]), "Message leaked to another channel"

    mid = sent["id"]
    b.send("edit", id=mid, body="Подмена")
    b.wait("error")
    c.send("delete", id=mid)
    c.wait("error")
    assert b.history(channel) == [sent]

    a.send("edit", id=mid, body="Всем привет!")
    edited = d.wait("message", lambda e: e["message"]["edited"])["message"]
    assert edited["id"] == mid and edited["body"] == "Всем привет!"
    c.send("react", id=mid, emoji="👍")
    final = d.wait("message")["message"]
    assert final["reactions"] == {"👍": [c.id]}

    b.send("post", channel=channel, body="Привет!", nonce=secrets.token_hex(16), reply=mid)
    reply = d.wait("message")["message"]
    assert reply["reply"] == mid
    assert d.history(channel, reply["id"]) == [final]
    b.send("delete", id=reply["id"])
    assert d.wait("deleted")["id"] == reply["id"]
    assert d.history(channel) == [final]
    return channel, final


def test_voice(a, b, c, d, channel):
    # A history reply is an ordered barrier. Unexpected binary frames before it
    # fail wait(), without relying on fixed sleeps to detect leaked audio.
    a.voice()
    b.voice()
    frame = os.urandom(960)
    a.send_frame(2, frame)
    assert b.wait("audio") == struct.pack("<I", a.id) + frame
    for client in (a, c, d):
        client.history(channel)

    c.voice()
    d.voice()
    b.send_frame(2, frame)
    for client in (a, c, d):
        assert client.wait("audio") == struct.pack("<I", b.id) + frame

    a.voice(muted=True)
    c.voice(muted=True, deaf=True)
    a.send_frame(2, os.urandom(960))
    a.history(channel)
    d.send_frame(2, frame)
    for client in (a, b):
        assert client.wait("audio") == struct.pack("<I", d.id) + frame
    c.history(channel)
    d.voice(active=False)
    b.send_frame(2, frame)
    assert a.wait("audio") == struct.pack("<I", b.id) + frame
    d.history(channel)


def test_video(server, clients, cookies):
    def wait_state(observer, subject, **expected):
        observer.wait("users", lambda e: any(
            u["id"] == subject.id and all(u[key] == value for key, value in expected.items())
            for u in e["users"]
        ))

    with ExitStack() as stack:
        streams = [stack.enter_context(server.ws(cookie, video_key=client.hello["videoKey"]))
                   for cookie, client in zip(cookies, clients)]
        for i, client in enumerate(clients):
            room = -1 if i < 2 else -2
            client.send("voice", active=True, room=room, camera=True, screen=True)
            wait_state(client, client, room=room, camera=True, screen=True, screenHD=False, screenVP8=False)
        # A frame in one room must never queue ahead of valid data in the other.
        for source, kind in ((0, 1), (2, 2), (0, 2), (2, 1)):
            data = bytes([kind]) + os.urandom(70_000)
            streams[source].send_frame(2, data)
            assert streams[source + 1].wait("video") == struct.pack("<I", clients[source].id) + data

        # HD is also a receiver capability. A viewer can advertise it without
        # sharing their own screen. Legacy updates and leaving both clear it.
        a, b = clients[:2]
        b.send("voice", active=True, room=-1, screenHD=True, screenVP8=True)
        wait_state(a, b, voice=True, screen=False, screenHD=True, screenVP8=True)

        def vp8(seq, key=0):
            return b"\x02KVP8" + struct.pack("<BI", key, seq) + b"encoded"

        def relay(packet):
            streams[0].send_frame(2, packet)
            assert streams[1].wait("video") == struct.pack("<I", a.id) + packet

        # A sender must advertise the codec. The camera frame is an ordered
        # barrier on the same socket, so an unexpected screen frame fails here.
        camera = b"\x01camera"
        streams[0].send_frame(2, vp8(0, 1))
        relay(camera)
        a.send("voice", active=True, room=-1, camera=True, screen=True, screenHD=True, screenVP8=True)
        wait_state(b, a, screen=True, screenHD=True, screenVP8=True)
        streams[0].send_frame(2, vp8(0, 1)[:10])
        streams[0].send_frame(2, vp8(0, 2))
        relay(camera)
        # A full second of screen video and simultaneous camera fits both budgets.
        for i in range(60):
            relay(vp8(0x01234500 + i, int(i == 0)))
            if i % 3 == 0:
                relay(camera)

        b.send("voice", active=True, room=-1)
        wait_state(a, b, voice=True, screenHD=False, screenVP8=False)
        streams[0].send_frame(2, vp8(100, 1))
        relay(camera)
        relay(b"\x02\xff\xd8jpeg\xff\xd9")
        b.send("voice", active=True, room=-1, screen=True, screenHD=True, screenVP8=True)
        wait_state(a, b, screen=True, screenHD=True, screenVP8=True)
        b.send("voice", active=False, screenHD=True, screenVP8=True)
        wait_state(a, b, voice=False, screen=False, screenHD=False, screenVP8=False)


def test_permissions(a, b, c, d, message):
    mid, channel = message["id"], message["channel"]
    b.send("create", name="Без прав")
    b.wait("error")
    c.send("role", id=c.id, role="admin")
    c.wait("error")
    c.send("pin", id=mid)
    c.wait("error")
    a.send("role", id=c.id, role="admin")
    c.wait("users", lambda e: any(u["id"] == c.id and u["role"] == "admin" for u in e["users"]))
    c.send("pin", id=mid)
    pinned = d.wait("message", lambda e: e["message"]["pinned"])["message"]
    assert pinned["id"] == mid
    c.send("pins", channel=channel)
    assert c.wait("pins")["messages"] == [pinned]
    d.send("search", channel=channel, query="ПРИВЕТ")
    assert d.wait("search")["messages"] == [pinned]
    return pinned


def test_private_file(server, clients, cookies):
    a, b, c, d = clients
    a.send("dm", id=b.id)
    dm = a.wait("channels")["open"]
    assert any(ch["id"] == dm and ch.get("peer") == a.id for ch in b.wait("channels")["channels"])
    for outsider in (c, d):
        outsider.send("history", channel=dm)
        outsider.wait("error")
        outsider.send("voice", active=True, room=dm)
        outsider.wait("error")

    content = os.urandom(8192)
    boundary = secrets.token_hex(16)
    fields = {"channel": str(dm), "body": "Вложение", "reply": "0", "nonce": secrets.token_hex(16)}
    body = "".join(
        f'--{boundary}\r\nContent-Disposition: form-data; name="{k}"\r\n\r\n{v}\r\n'
        for k, v in fields.items()
    ).encode()
    body += (f'--{boundary}\r\nContent-Disposition: form-data; name="file"; filename="Тест.bin"\r\n'
             'Content-Type: application/octet-stream\r\n\r\n').encode()
    body += content + f"\r\n--{boundary}--\r\n".encode()
    mime = f"multipart/form-data; boundary={boundary}"
    result = json.loads(server.http("/api/files", body, cookies[0], content_type=mime))
    msg = b.wait("message", lambda e: e["message"]["channel"] == dm)["message"]
    assert result["id"] == msg["id"] and msg["file"]["name"] == "Тест.bin"
    url = "/api/files/" + msg["file"]["id"]
    assert server.http(url, cookie=cookies[1]) == content
    server.http(url, expect=(401,))
    server.http(url, cookie=cookies[2], expect=(404,))
    a.send("delete", id=msg["id"])
    assert b.wait("deleted")["id"] == msg["id"]
    server.http(url, cookie=cookies[0], expect=(404,))


def test_closed_registration(server):
    def register(name):
        body = dict(name=name, password=PASSWORD, invite=INVITE)
        return server.http("/api/register", body, expect=(200, 403))

    with server.run(KRUG_REGISTRATION="closed"):
        server.http("/api/register", dict(name="Аня", password=PASSWORD, invite="wrong"), expect=(403,))
        names = ("Аня", "Вова")
        with ThreadPoolExecutor(max_workers=2) as pool:
            cookies = list(pool.map(register, names))
        assert sum(bool(cookie) for cookie in cookies) == 1, "Closed bootstrap must admit only one owner"
        owner = next(i for i, cookie in enumerate(cookies) if cookie)
        server.http("/api/invite", cookie=cookies[owner], expect=(403,))
        with server.ws(cookies[owner]) as client:
            assert len(client.hello["users"]) == 1 and client.hello["users"][0]["role"] == "owner"
    with server.run(KRUG_REGISTRATION="closed"):
        server.http("/api/login", dict(name=names[owner], password=PASSWORD))
        assert not register(names[1 - owner]), "Registration unexpectedly reopened on restart"
    with server.run(KRUG_REGISTRATION="open"):
        assert register(names[1 - owner]), "Registration did not reopen"


def run(server):
    names = ("Ира", "Олег", "Сева", "Лера")
    login = dict(name=names[0], password=PASSWORD)
    with server.run(), ExitStack() as stack:
        server.http("/api/me", expect=(401,))
        server.http("/api/register", dict(login, invite="wrong"), expect=(400, 401, 403))
        cookies = [
            server.http("/api/register", dict(name=name, password=PASSWORD, invite=INVITE))
            for name in names
        ]
        server.http("/api/login", dict(login, password="wrong-password"), expect=(401, 403))
        cookies[0] = server.http("/api/login", login)
        server.http("/api/me", cookie=cookies[0])
        assert json.loads(server.http("/api/invite", cookie=cookies[0]))["invite"] == INVITE
        server.http("/api/invite", cookie=cookies[1], expect=(403,))
        with server.ws("invalid=1", expect=(401, 403)):
            pass
        with server.ws(cookies[0], origin="https://other.invalid", expect=(403,)):
            pass
        clients = [stack.enter_context(server.ws(cookie)) for cookie in cookies]
        assert len({client.id for client in clients}) == 4
        clients[0].wait("users", lambda e: sum(u["online"] for u in e["users"]) == 4)
        channel, saved = test_chat(*clients)
        test_voice(*clients, channel)
        test_video(server, clients, cookies)
        saved = test_permissions(*clients, saved)
        test_private_file(server, clients, cookies)
        server.http("/api/logout", {}, cookies[-1])
        server.http("/api/me", cookie=cookies[-1], expect=(401,))
        with server.ws(cookies[-1], expect=(401, 403)):
            pass

    assert server.db.is_file()
    with server.run():
        server.http("/api/me", cookie=cookies[0])
        cookie = server.http("/api/login", login)
        with server.ws(cookie) as client:
            assert client.id == saved["user"]
            assert client.history(channel) == [saved]
            assert all(not u["voice"] for u in client.hello["users"])
    test_closed_registration(Server(server.binary, server.db.with_name("closed.sqlite")))
    print("OK: authentication, four clients, chat, voice, JPEG and VP8 relay, roles, pins, search,"
          " DM files, restart, closed registration")


if __name__ == "__main__":
    if not __debug__:
        raise SystemExit("Run without -O so that assertions are enabled")
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("--transport", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="krug-test-") as tmp:
        instance = Server(args.binary.resolve(strict=True), Path(tmp) / "test.sqlite")
        if args.transport:
            with instance.run():
                subprocess.run([args.transport.resolve(strict=True), instance.origin, INVITE],
                               check=True, timeout=60)
        else:
            run(instance)
