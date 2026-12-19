"""Run a Qt GoogleTest binary against a fresh loopback server."""

import argparse
import http.client
import os
from pathlib import Path
import secrets
import socket
import subprocess
import tempfile
import time


def run(server, client, directory, server_env=None):
    host = "127.0.0.1"
    with socket.socket() as probe:
        probe.bind((host, 0))
        port = probe.getsockname()[1]
    invite = secrets.token_hex(16)
    env = {k: v for k, v in os.environ.items() if not k.startswith("KRUG_")}
    env.update(KRUG_PORT=str(port), KRUG_DB=str(directory / "test.sqlite"), KRUG_INVITE=invite,
               KRUG_NAME="Тестовый сервер")
    env.update(server_env or {})
    proc = subprocess.Popen([server], cwd=directory, env=env)
    try:
        deadline = time.monotonic() + 10
        while proc.poll() is None and time.monotonic() < deadline:
            conn = http.client.HTTPConnection(host, port, timeout=1)
            try:
                conn.request("GET", "/health")
                if conn.getresponse().status == 200:
                    break
            except OSError:
                time.sleep(0.05)
            finally:
                conn.close()
        else:
            raise SystemExit("Loopback server did not start")
        try:
            return subprocess.run([client, f"http://{host}:{port}", invite], timeout=60).returncode
        except subprocess.TimeoutExpired:
            raise SystemExit("Qt test timed out") from None
    finally:
        proc.terminate()
        try:
            proc.wait(5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("--transport", type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="krug-test-") as tmp:
        raise SystemExit(run(args.binary.resolve(strict=True), args.transport.resolve(strict=True), Path(tmp)))
