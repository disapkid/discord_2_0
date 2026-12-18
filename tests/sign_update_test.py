"""Offline tests using throwaway keys and miniature installer fixtures."""

import base64
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


SCRIPT = Path(__file__).resolve().parents[1] / "packaging" / "sign-update.py"
VERSION = "1.1.2"
NAMES = ("Krug-Windows-Setup.exe", "Krug-macOS.pkg", "krug-desktop-1.1.2-1-x86_64.pkg.tar.zst")


class SignUpdateTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix="krug-sign-test-")
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.release = self.root / "release files"
        self.release.mkdir()
        self.key = self.root / "temporary key.pem"
        subprocess.run(["openssl", "genpkey", "-algorithm", "ED25519", "-out", self.key], check=True)
        self.manifest = self.release / "krug-update.json"
        self.manifest.write_bytes(b"previous")
        for i, name in enumerate(NAMES):
            (self.release / name).write_bytes(bytes([i]) * (1048577 + i))

    def sign(self, *, version=VERSION, key=None, script=SCRIPT, valid=False):
        names = {p.name for p in self.release.iterdir()}
        result = subprocess.run([sys.executable, script, "--key", key or self.key, "--version", version,
                                 "--dir", self.release], capture_output=True, stdin=subprocess.DEVNULL)
        if valid:
            self.assertEqual(result.returncode, 0, result.stderr)
        else:
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(self.manifest.read_bytes(), b"previous")
        self.assertEqual({p.name for p in self.release.iterdir()}, names | {self.manifest.name})
        return result.stderr.decode("utf-8", "replace")

    def test_exact_signed_payload(self):
        self.manifest.unlink()
        self.sign(valid=True)
        raw = self.manifest.read_bytes()
        self.sign(valid=True)
        self.assertEqual(self.manifest.read_bytes(), raw)
        outer = json.loads(raw)
        self.assertEqual(set(outer), {"payload", "signature"})
        payload = base64.b64decode(outer["payload"], validate=True)
        signature = base64.b64decode(outer["signature"], validate=True)
        files = {}
        for name in NAMES:
            data = (self.release / name).read_bytes()
            files[name] = {"size": len(data), "sha256": hashlib.sha256(data).hexdigest()}
        self.assertEqual(json.loads(payload), {"app": "chat.krug.desktop", "version": VERSION, "files": files})
        public = self.root / "public.pem"
        source = self.root / "payload"
        sig = self.root / "signature"
        subprocess.run(["openssl", "pkey", "-in", self.key, "-pubout", "-out", public], check=True)
        sig.write_bytes(signature)
        verify = ["openssl", "pkeyutl", "-verify", "-rawin", "-pubin", "-inkey", public,
                  "-in", source, "-sigfile", sig]
        source.write_bytes(payload)
        subprocess.run(verify, check=True, capture_output=True)
        source.write_bytes(payload.replace(b"1.1.2", b"1.1.3"))
        self.assertNotEqual(subprocess.run(verify, capture_output=True).returncode, 0)

    def test_versions(self):
        for version in ("", "1.1", "v1.1.2", "1.01.2", "1.1.2.0", "1.1.2-rc", "1.1.2\n",
                        "1.1.２", "2147483648.1.2", "../1.1.2"):
            with self.subTest(version=version):
                self.assertIn("версию", self.sign(version=version))

    def test_artifacts(self):
        path = self.release / NAMES[-1]
        path.unlink()
        self.sign()
        path.touch()
        self.sign()
        path.unlink()
        path.symlink_to(self.release / NAMES[0])
        self.sign()

    def test_key_location(self):
        # Exercise the repository check in a temporary copy, never with a key in the actual checkout.
        checkout = self.root / "checkout"
        script = checkout / "packaging" / SCRIPT.name
        script.parent.mkdir(parents=True)
        shutil.copyfile(SCRIPT, script)
        for folder in (checkout, self.release):
            unsafe = folder / "test.pem"
            unsafe.write_bytes(b"placeholder")
            self.assertIn("вне проекта", self.sign(key=unsafe, script=script))
            alias = self.root / "alias"
            alias.symlink_to(unsafe)
            self.assertIn("вне проекта", self.sign(key=alias, script=script))
            alias.unlink()
        os.link(self.key, self.release / "linked.pem")
        self.sign()

    def test_wrong_key(self):
        other = self.root / "other.pem"
        subprocess.run(["openssl", "genpkey", "-algorithm", "X25519", "-out", other], check=True)
        self.assertIn("Ed25519", self.sign(key=other))
        other.write_bytes(b"not a private key")
        self.sign(key=other)


if __name__ == "__main__":
    unittest.main()
