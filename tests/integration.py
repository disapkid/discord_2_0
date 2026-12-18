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
        assert self.hello["screenWatch"] is True
        assert self.hello["screenRepair"] is True
        assert self.hello["screenAudio"] is True
        assert isinstance(self.hello["voiceRooms"], list)
        assert all(isinstance(u["banned"], bool) for u in self.hello["users"])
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
            try:
                head = self.stream.read(2)
            except ConnectionResetError:
                if kind == "closed":
                    return
                raise
            if kind == "closed" and (not head or head[0] == 0x88):
                return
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

    def rejected(self, command, **fields):
        self.send(command, **fields)
        event = self.wait("error")
        assert event["op"] == command and event["error"]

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


def wait_state(observer, subject, **expected):
    return observer.wait("users", lambda e: any(
        u["id"] == subject.id and all(u.get(key) == value for key, value in expected.items())
        for u in e["users"]
    ))


def test_video(server, clients, cookies):
    with ExitStack() as stack:
        streams = [stack.enter_context(server.ws(cookie, video_key=client.hello["videoKey"]))
                   for cookie, client in zip(cookies, clients)]
        for i, client in enumerate(clients):
            room = -1 if i < 2 else -2
            client.send("voice", active=True, room=room, camera=True, screen=True)
            wait_state(client, client, room=room, camera=True, screen=True, screenHD=False, screenVP8=False)
        for host, viewer in ((clients[0], clients[1]), (clients[2], clients[3])):
            viewer.send("watch", id=host.id)
            wait_state(host, host, screenViewers=[viewer.id])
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
        # Legacy viewers receive VP8, never the Annex B stream. Refuse an
        # unannounced codec and drop queued video on capability withdrawal.
        def h264(seq=0, key=1):
            return b"\x02KH26" + struct.pack("<BI", key, seq) + b"encoded"
        streams[0].send_frame(2, h264())
        relay(camera)
        a.send("voice", active=True, room=-1, camera=True, screen=True, screenHD=True,
               screenVP8=True, screenH264=True)
        wait_state(b, a, screen=True, screenH264=True)
        streams[0].send_frame(2, h264())
        relay(camera)
        b.send("voice", active=True, room=-1, screenHD=True, screenVP8=True, screenH264=True)
        wait_state(a, b, screenH264=True)
        streams[0].send_frame(2, h264()[:10])
        streams[0].send_frame(2, h264(0, 3))
        relay(camera)
        relay(h264())
        relay(h264(1, 0))
        b.send("voice", active=True, room=-1, screenHD=True, screenVP8=True)
        wait_state(a, b, screenH264=False)
        streams[0].send_frame(2, h264())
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
        state = wait_state(a, b, voice=False, screen=False, screenHD=False, screenVP8=False)
        assert next(u for u in state["users"] if u["id"] == a.id)["screenViewers"] == []


def test_watch(server, cookies):
    def rejected(viewer, **fields):
        viewer.send("watch", **fields)
        error = viewer.wait("error")
        assert error["op"] == "watch" and error["error"]

    def start(client, room=-1, screen=False, sound=False):
        client.send("voice", active=True, room=room, camera=screen, screen=screen, screenAudio=sound)
        wait_state(client, client, room=room, screen=screen, screenAudio=sound, screenViewers=[])

    with ExitStack() as stack:
        a, b, c, d = [stack.enter_context(server.ws(cookie)) for cookie in cookies]

        def video(client):
            cookie = cookies[(a, b, c, d).index(client)]
            return stack.enter_context(server.ws(cookie, video_key=client.hello["videoKey"]))

        va, vc, vd = video(a), video(c), video(d)
        start(a, screen=True)
        start(b)
        start(c, -2, screen=True)
        start(d, -2)
        rejected(b, id=a.id)  # Only the main socket is open.
        vb = video(b)
        rejected(a, id=a.id)
        rejected(b, id=c.id)
        rejected(b, id=9999)
        rejected(b)

        def camera_only():
            # The camera on the same socket is an ordered barrier for the screen.
            va.send_frame(2, b"\x02private")
            va.send_frame(2, b"\x01camera")
            assert vb.wait("video") == struct.pack("<I", a.id) + b"\x01camera"

        camera_only()
        b.send("watch", id=a.id)
        wait_state(a, a, screenViewers=[b.id])
        audience = wait_state(b, b, screenViewers=[])["users"]
        assert all("screenViewers" not in u for u in audience if u["id"] != b.id)
        with server.ws(cookies[0]) as second_device:
            assert all("screenViewers" not in u for u in second_device.hello["users"])
        rejected(b, id=c.id)  # Invalid replacement must keep the original subscription.
        va.send_frame(2, b"\x02first")
        assert vb.wait("video") == struct.pack("<I", a.id) + b"\x02first"

        start(d)
        d.send("watch", id=a.id)
        wait_state(a, a, screenViewers=sorted([b.id, d.id]))
        start(c, screen=True)
        b.send("watch", id=c.id)
        wait_state(a, a, screenViewers=[d.id])
        wait_state(c, c, screenViewers=[b.id])
        camera_only()
        vc.send_frame(2, b"\x02second")
        assert vb.wait("video") == struct.pack("<I", c.id) + b"\x02second"
        b.send("watch", id=0)
        wait_state(c, c, screenViewers=[])
        b.send("watch", id=c.id)
        wait_state(c, c, screenViewers=[b.id])
        start(c, screen=False)
        rejected(b, id=c.id)
        start(c, screen=True)  # Same host, new broadcast starts without an audience.
        start(d, -2)
        wait_state(a, a, screenViewers=[])
        start(d)
        d.send("watch", id=a.id)
        wait_state(a, a, screenViewers=[d.id])
        d.send_frame(8, struct.pack("!H", 1000))
        wait_state(a, a, screenViewers=[])

        b.send("watch", id=a.id)
        wait_state(a, a, screenViewers=[b.id])
        vb = video(b)  # Replacing a viewer's video socket must cancel the subscription.
        wait_state(a, a, screenViewers=[])
        camera_only()
        b.send("watch", id=a.id)
        wait_state(a, a, screenViewers=[b.id])
        vb.send_frame(8, struct.pack("!H", 1000))
        wait_state(a, a, screenViewers=[])
        rejected(b, id=a.id)
        vb = video(b)
        b.send("watch", id=a.id)
        wait_state(a, a, screenViewers=[b.id])
        va.send_frame(8, struct.pack("!H", 1000))
        wait_state(a, a, screen=False, screenViewers=[])
        va = video(a)
        start(a, screen=True)
        camera_only()

        # A private call must obey both the room and subscription checks.
        dm = next(ch["id"] for ch in a.hello["channels"] if ch.get("peer") == b.id)
        start(b, dm)
        assert a.wait("ring")["channel"] == dm
        start(a, dm, screen=True, sound=True)
        rejected(c, id=a.id)
        b.send("watch", id=a.id)
        wait_state(a, a, screenViewers=[b.id])
        va.send_frame(2, b"\x02private-call")
        assert vb.wait("video") == struct.pack("<I", a.id) + b"\x02private-call"
        b.send("screenRepair", id=a.id)
        assert a.wait("screenRepair") == {"type": "screenRepair"}
        sound = b"KSA1" + os.urandom(3840)
        a.send_frame(2, sound)
        assert b.wait("audio") == struct.pack("<I", a.id) + sound
        c.history(c.hello["channels"][0]["id"])
        a.send_frame(8, struct.pack("!H", 1000))
        wait_state(b, a, voice=False, screen=False)
        rejected(b, id=a.id)


def test_screen_repair(server, cookies):
    with ExitStack() as stack:
        peers = [stack.enter_context(server.ws(cookie)) for cookie in cookies]
        a, b, c, d = peers
        second = stack.enter_context(server.ws(cookies[0]))
        for peer, cookie in zip(peers, cookies):
            stack.enter_context(server.ws(cookie, video_key=peer.hello["videoKey"]))
            room = -2 if peer == d else -1
            peer.send("voice", active=True, room=room, screen=peer in (a, c),
                      screenVP8=True, screenH264=peer != c)
            wait_state(peer, peer, room=room, screen=peer in (a, c), screenH264=peer != c)

        # A history reply on the originating socket confirms processing. On
        # each recipient it catches any earlier unexpected feedback or error.
        channel = next(ch["id"] for ch in a.hello["channels"] if not ch.get("peer"))

        def quiet(*clients):
            for client in clients:
                client.history(channel)

        b.send("screenRepair", id=a.id)  # same call but not subscribed
        d.send("screenRepair", id=a.id, h264Failed=True)  # another room
        quiet(b, d, a, second)
        for viewer in (b, c):
            viewer.send("watch", id=a.id)
        wait_state(a, a, screenViewers=sorted([b.id, c.id]))
        for fields in ({}, {"id": 0}, {"id": c.id}, {"id": str(a.id)}, {"id": float(a.id)},
                       {"id": a.id, "h264Failed": "true"}):
            b.send("screenRepair", **fields)
        quiet(b, c, a)

        b.send("screenRepair", id=a.id)
        b.send("screenRepair", id=a.id, h264Failed=True)
        assert a.wait("screenRepair") == {"type": "screenRepair"}
        assert a.wait("screenRepair") == {"type": "screenRepair", "h264Failed": True}
        # Both viewers share the host's two-request budget. Even a burst in
        # excess of the ordinary chat limit leaves all sockets usable.
        for _ in range(40):
            b.send("screenRepair", id=a.id)
        c.send("screenRepair", id=a.id)
        quiet(b, c, a, d, second)

        # Switching hosts changes the rate budget. An unsupported codec at
        # either endpoint must never turn a repair into a codec downgrade.
        b.send("watch", id=c.id)
        wait_state(c, c, screenViewers=[b.id])
        b.send("screenRepair", id=c.id, h264Failed=True)
        assert c.wait("screenRepair") == {"type": "screenRepair"}
        b.send("watch", id=0)
        wait_state(c, c, screenViewers=[])
        b.send("screenRepair", id=c.id)  # late feedback
        quiet(b, c)
        time.sleep(1.05)
        c.send("screenRepair", id=a.id, h264Failed=True)
        assert a.wait("screenRepair") == {"type": "screenRepair"}
        quiet(b, c, d, second)


def test_screen_audio(server, cookies):
    with ExitStack() as stack:
        clients = [stack.enter_context(server.ws(cookie)) for cookie in cookies]
        a, b, c, d = clients
        channel = a.hello["channels"][0]["id"]
        prefix = struct.pack("<I", a.id)
        stereo = b"KSA1" + os.urandom(3840)
        mic = os.urandom(960)

        def silent():
            # First drain the sender. Each recipient's history response follows
            # any preceding audio on the same socket, so leaks fail wait().
            for client in clients:
                client.history(channel)

        a.send("voice", active=True, screen=True, screenAudio=True)
        wait_state(a, a, voice=True, screen=False, screenAudio=False)  # no /video yet
        a.send("voice", active=True, screenAudio="yes")
        assert a.wait("error")["op"] == "voice"
        streams = [stack.enter_context(server.ws(cookie, video_key=client.hello["videoKey"]))
                   for cookie, client in zip(cookies, clients)]
        b.voice()
        c.voice()
        d.send("voice", active=True, room=-2)
        wait_state(d, d, room=-2)

        def share(screen=True, sound=True, muted=False, deaf=False):
            a.send("voice", active=True, screen=screen, screenAudio=sound, muted=muted, deaf=deaf)
            wait_state(a, a, screen=screen, screenAudio=screen and sound and not deaf,
                       muted=muted or deaf, deaf=deaf)

        share()
        a.send_frame(2, stereo)
        silent()  # No automatic subscription.
        b.send("watch", id=a.id)
        wait_state(a, a, screenViewers=[b.id])
        for malformed in (stereo[:-1], stereo + b"!", b"BAD!" + stereo[4:]):
            a.send_frame(2, malformed)
        a.send_frame(2, stereo)
        assert b.wait("audio") == prefix + stereo
        silent()  # C is in the same room but not watching. D is in another room.

        share(muted=True)
        a.send_frame(2, mic)
        a.send_frame(2, stereo)
        assert b.wait("audio") == prefix + stereo
        silent()
        share(deaf=True)
        a.send_frame(2, stereo)
        silent()
        share(sound=False)
        a.send_frame(2, stereo)
        silent()
        share()
        b.send("voice", active=True, deaf=True)
        wait_state(a, b, deaf=True)
        a.send_frame(2, stereo)
        silent()
        b.send("voice", active=True)
        wait_state(a, b, deaf=False)
        # A second of simultaneous microphone and screen audio uses separate limits.
        for i in range(50):
            sound = stereo[:-1] + bytes([i])
            a.send_frame(2, sound)
            a.send_frame(2, mic)
            assert b.wait("audio") == prefix + sound
            assert b.wait("audio") == prefix + mic
            assert c.wait("audio") == prefix + mic
        silent()

        b.send("watch", id=0)
        wait_state(a, a, screenViewers=[])
        a.send_frame(2, stereo)
        silent()
        b.send("watch", id=a.id)
        wait_state(a, a, screenViewers=[b.id])
        share(screen=False)
        a.send_frame(2, stereo)
        silent()
        share()
        a.send_frame(2, stereo)
        silent()  # Restarting the screen does not restore the old subscription.
        b.send("watch", id=a.id)
        wait_state(a, a, screenViewers=[b.id])
        streams[1].send_frame(8, struct.pack("!H", 1000))
        wait_state(a, a, screenViewers=[])
        a.send_frame(2, stereo)
        silent()
        streams[0].send_frame(8, struct.pack("!H", 1000))
        wait_state(a, a, screen=False, screenAudio=False)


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


def upload_file(server, cookie, observer, channel):
    content = os.urandom(8192)
    boundary = secrets.token_hex(16)
    fields = {"channel": str(channel), "body": "Вложение", "reply": "0", "nonce": secrets.token_hex(16)}
    body = "".join(
        f'--{boundary}\r\nContent-Disposition: form-data; name="{k}"\r\n\r\n{v}\r\n'
        for k, v in fields.items()
    ).encode()
    body += (f'--{boundary}\r\nContent-Disposition: form-data; name="file"; filename="Тест.bin"\r\n'
             'Content-Type: application/octet-stream\r\n\r\n').encode()
    body += content + f"\r\n--{boundary}--\r\n".encode()
    mime = f"multipart/form-data; boundary={boundary}"
    result = json.loads(server.http("/api/files", body, cookie, content_type=mime))
    msg = observer.wait("message", lambda e: e["message"]["channel"] == channel)["message"]
    assert result["id"] == msg["id"] and msg["file"]["name"] == "Тест.bin"
    return msg, content


def test_private_file(server, clients, cookies):
    a, b, c, d = clients
    a.send("dm", id=b.id)
    dm = a.wait("channels")["open"]
    assert any(ch["id"] == dm and ch.get("peer") == a.id for ch in b.wait("channels")["channels"])
    for outsider in (c, d):
        outsider.rejected("history", channel=dm)
        outsider.rejected("voice", active=True, room=dm)

    msg, content = upload_file(server, cookies[0], b, dm)
    url = "/api/files/" + msg["file"]["id"]
    assert server.http(url, cookie=cookies[1]) == content
    server.http(url, expect=(401,))
    server.http(url, cookie=cookies[2], expect=(404,))
    a.send("delete", id=msg["id"])
    assert b.wait("deleted")["id"] == msg["id"]
    server.http(url, cookie=cookies[0], expect=(404,))


def test_channels(server, cookies):
    with server.run(), ExitStack() as stack:
        clients = [stack.enter_context(server.ws(cookie)) for cookie in cookies]
        a, b, c, d = clients  # owner, member, administrator, member
        dm = next(ch["id"] for ch in a.hello["channels"] if ch.get("peer") == b.id)
        default = a.hello["channels"][0]["id"]
        assert {v["id"] for v in a.hello["voiceRooms"]} == {-1, -2}

        def updates():
            states = [client.wait("channels") for client in clients]
            for client, event in zip(clients, states):
                assert event["voiceRooms"] == states[0]["voiceRooms"]
                assert any(ch["id"] == dm for ch in event["channels"]) == (client in (a, b))
            return states

        for actor in (a, c):  # neither a DM participant nor an outside administrator can modify it
            actor.rejected("renameChannel", id=dm, name="Личный")
            actor.rejected("deleteChannel", id=dm)
        b.rejected("createVoice", name="Без прав")
        for channel in (default, -1):
            b.rejected("renameChannel", id=channel, name="Без прав")
            b.rejected("deleteChannel", id=channel)
        c.send("create", name="Проект")
        states = updates()
        channel = states[2]["open"]
        assert channel > 0 and all(event["open"] == 0 for i, event in enumerate(states) if i != 2)
        a.send("renameChannel", id=channel, name="Проект 2")
        for event in updates():
            assert any(ch["id"] == channel and ch["name"] == "Проект 2" for ch in event["channels"])
        msg, content = upload_file(server, cookies[1], d, channel)
        file_id = msg["file"]["id"]
        path = Path(str(server.db) + ".files") / file_id
        assert path.read_bytes() == content
        c.send("deleteChannel", id=channel)
        for event in updates():
            assert all(ch["id"] != channel for ch in event["channels"])
        assert not path.exists()
        server.http("/api/files/" + file_id, cookie=cookies[1], expect=(404,))
        b.rejected("history", channel=channel)
        a.rejected("deleteChannel", id=channel)

        c.send("createVoice", name="Игровая")
        rooms = updates()[0]["voiceRooms"]
        room = next(v["id"] for v in rooms if v["name"] == "Игровая")
        assert room < -2
        a.send("renameChannel", id=room, name="Совещание")
        assert {"id": room, "name": "Совещание"} in updates()[0]["voiceRooms"]
        for client, cookie in zip((a, b), cookies):
            stack.enter_context(server.ws(cookie, video_key=client.hello["videoKey"]))
            client.send("voice", active=True, room=room, screen=True, screenAudio=True)
            wait_state(client, client, room=room, screen=True, screenAudio=True)
        b.send("watch", id=a.id)
        wait_state(a, a, screenViewers=[b.id])
        c.send("deleteChannel", id=room)
        assert all(v["id"] != room for v in updates()[0]["voiceRooms"])
        for client in (a, b):
            wait_state(client, client, voice=False, room=0, screen=False, screenAudio=False)
            client.rejected("voice", active=True, room=room)
        b.rejected("watch", id=a.id)
        a.send_frame(2, os.urandom(960))
        a.history(default)
        b.history(default)
        a.voice()
        b.voice()
        a.send("voice", active=True, screen=True)
        wait_state(a, a, screen=True, screenViewers=[])


def test_bans(server, cookies, names):
    login = dict(name=names[-1], password=PASSWORD)
    with server.run(), ExitStack() as stack:
        a, b, c, d = [stack.enter_context(server.ws(cookie)) for cookie in cookies]
        extra = server.http("/api/login", login)
        second = stack.enter_context(server.ws(extra))
        b.rejected("ban", id=d.id, banned=True)
        a.rejected("ban", id=a.id, banned=True)
        c.rejected("ban", id=c.id, banned=True)
        c.rejected("ban", id=a.id, banned=True)
        a.send("role", id=b.id, role="admin")
        wait_state(c, b, role="admin")
        c.rejected("ban", id=b.id, banned=True)
        c.rejected("ban", id=d.id, banned="true")

        stack.enter_context(server.ws(cookies[0], video_key=a.hello["videoKey"]))
        video = stack.enter_context(server.ws(cookies[-1], video_key=d.hello["videoKey"]))
        a.send("voice", active=True, screen=True)
        wait_state(a, a, screen=True)
        d.voice()
        d.send("watch", id=a.id)
        wait_state(a, a, screenViewers=[d.id])
        c.send("ban", id=d.id, banned=True)
        state = wait_state(a, d, banned=True, voice=False, online=False)
        assert next(u for u in state["users"] if u["id"] == a.id)["screenViewers"] == []
        for socket in (d, second, video):
            socket.wait("closed")
        for cookie in (cookies[-1], extra):
            server.http("/api/me", cookie=cookie, expect=(401,))
            with server.ws(cookie, expect=(401,)):
                pass
        server.http("/api/login", login, expect=(403,))
        server.http("/api/login", dict(login, password="wrong-password"), expect=(401,))
        a.rejected("role", id=d.id, role="admin")
        c.send("ban", id=d.id, banned=False)
        wait_state(a, d, banned=False, online=False)
        for cookie in (cookies[-1], extra):
            server.http("/api/me", cookie=cookie, expect=(401,))
        fresh = server.http("/api/login", login)
        server.http("/api/me", cookie=fresh)
        a.send("ban", id=c.id, banned=True)
        wait_state(a, c, banned=True, role="admin", online=False)
        b.rejected("ban", id=c.id, banned=False)
        a.send("ban", id=c.id, banned=False)
        wait_state(a, c, banned=False, role="admin")
        a.send("ban", id=d.id, banned=True)
        wait_state(a, d, banned=True)
        for room in (-1, -2):
            a.send("deleteChannel", id=room)
            rooms = a.wait("channels")["voiceRooms"]
        assert rooms == []

    with server.run():
        server.http("/api/login", login, expect=(403,))
        server.http("/api/me", cookie=fresh, expect=(401,))
        with server.ws(cookies[0]) as owner:
            assert owner.hello["voiceRooms"] == []
            owner.rejected("voice", active=True, room=-1)
            owner.send("ban", id=d.id, banned=False)
            wait_state(owner, d, banned=False)
            server.http("/api/login", login)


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
        cookies[-1] = server.http("/api/login", dict(name=names[-1], password=PASSWORD))
        test_watch(server, cookies)
    with server.run():
        test_screen_repair(server, cookies)
    with server.run():
        test_screen_audio(server, cookies)
    test_channels(server, cookies)
    test_bans(server, cookies, names)
    test_closed_registration(Server(server.binary, server.db.with_name("closed.sqlite")))
    print("OK: authentication, four clients, chat, voice, JPEG and VP8 relay, roles, pins, search,"
          " DM files, restart, screen subscriptions, repair, stereo screen audio, channels, bans, closed registration")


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
            with instance.run(KRUG_NAME="Тестовый сервер"):
                try:
                    result = subprocess.run([args.transport.resolve(strict=True), instance.origin, INVITE],
                                            timeout=60)
                except subprocess.TimeoutExpired:
                    raise SystemExit("Qt test timed out") from None
                if result.returncode:
                    raise SystemExit(f"Qt test failed with code {result.returncode}")
        else:
            run(instance)
