"""Start a private LiveKit instance and the regular Krug loopback fixture."""
import json
import os
from pathlib import Path
import secrets
import socket
import subprocess
import sys
import tempfile
import time
from integration import run


def port(kind):
    with socket.socket(type=kind) as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


def main(directory, server, sfu, client):
    signal = port(socket.SOCK_STREAM)
    config = {"port": signal, "bind_addresses": ["127.0.0.1"],
              "rtc": {"node_ip": "127.0.0.1", "use_external_ip": False, "tcp_port": 0,
                      "udp_port": port(socket.SOCK_DGRAM), "enable_loopback_candidate": True,
                      "ips": {"includes": ["127.0.0.1/32"]}}}
    key, secret = secrets.token_hex(8), secrets.token_hex(32)
    env = {k: v for k, v in os.environ.items() if not k.startswith(("LIVEKIT_", "KRUG_"))}
    env.update(LIVEKIT_CONFIG=json.dumps(config), LIVEKIT_KEYS=f"{key}: {secret}")
    proc = subprocess.Popen([sfu], cwd=directory, env=env)
    try:
        deadline = time.monotonic() + 10
        while proc.poll() is None and time.monotonic() < deadline:
            try:
                with socket.create_connection(("127.0.0.1", signal), 0.5):
                    break
            except OSError:
                time.sleep(0.05)
        else:
            raise SystemExit("LiveKit did not start")
        return run(server, client, directory,
                   dict(KRUG_LIVEKIT_URL=f"ws://127.0.0.1:{signal}",
                        KRUG_LIVEKIT_API=f"http://127.0.0.1:{signal}",
                        KRUG_LIVEKIT_KEY=key, KRUG_LIVEKIT_SECRET=secret))
    finally:
        proc.terminate()
        try:
            proc.wait(4)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="krug-rtc-") as tmp:
        raise SystemExit(main(Path(tmp), *(Path(p).resolve(strict=True) for p in sys.argv[1:])))
