"""Offline smoke tests for the Linux launcher. Run with python3 tests/start_test.py."""

import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DOMAIN = "chat.example.org"
INVITE = "testInvite0123456789"


class StartTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix="krug-start-")
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.bin = self.root / "bin"
        self.bin.mkdir()
        # Do not expose real Docker, curl, DNS clients or the caller's .env and credentials.
        for tool in ("awk", "dirname", "grep", "head", "mkdir", "mktemp", "mv", "rm", "sed", "tr"):
            installed = shutil.which(tool, path=os.defpath)
            if installed:
                (self.bin / tool).symlink_to(installed)
        self.stub("docker", r'''
case " $* " in
  *" version "*) echo "Docker Compose version v2.32.0" ;;
  *" up "*) echo started >> "$HOME/start.log"; test ! -f "$HOME/fail-up" ;;
  *" exec -T krug printenv KRUG_REGISTRATION "*)
    mode=$(sed -n 's/^KRUG_REGISTRATION=//p' .env)
    printf '%s\n' "${KRUG_REGISTRATION:-${mode:-open}}" ;;
  *" exec "*|*" run "*)
    echo read >> "$HOME/invite.log"
    printf '%s\n' "$TEST_INVITE" ;;
esac
''')
        (self.bin / "docker-compose").symlink_to(self.bin / "docker")
        self.stub("curl", r'''
for arg do
    case "$arg" in http://*|https://*) printf '%s\n' "$arg" >> "$HOME/urls.log" ;; esac
done
printf 'HTTP/2 200\r\nX-Krug: 1\r\n\r\n'
''')
        self.stub("sleep", "exit 0")

    def stub(self, name, script):
        path = self.bin / name
        path.write_text("#!/bin/sh\nset -eu\n" + script + "\n", encoding="utf-8")
        path.chmod(0o700)

    def launch(self, folder, *args, **settings):
        if not (folder / "start.sh").exists():
            folder.mkdir(exist_ok=True)
            shutil.copy2(ROOT / "start.sh", folder)
        for log in ("urls.log", "start.log", "invite.log"):
            (self.root / log).write_text("", encoding="utf-8")
        return subprocess.run(
            ["/bin/sh", "./start.sh", *args], cwd=folder, input="", capture_output=True,
            encoding="utf-8", timeout=10,
            env={"PATH": str(self.bin), "HOME": str(self.root), "TEST_INVITE": INVITE, "LC_ALL": "C",
                 **settings},
        )

    def check_origin(self, result, port):
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertTrue((self.root / "start.log").read_text())
        origin = f"https://{DOMAIN}:{port}"
        self.assertIn(f"{origin}/#invite={INVITE}", result.stdout)
        urls = (self.root / "urls.log").read_text().splitlines()
        self.assertEqual({url for url in urls if url.endswith("/health")}, {origin + "/health"})

    def test_default_and_restart(self):
        folder = self.root / "default"
        self.check_origin(self.launch(folder, DOMAIN), 8443)
        self.assertTrue((folder / ".env").is_file())
        self.check_origin(self.launch(folder), 8443)

    def test_custom_and_restart(self):
        folder = self.root / "custom"
        self.check_origin(self.launch(folder, DOMAIN, "9443"), 9443)
        settings = (folder / ".env").read_text(encoding="utf-8")
        self.assertRegex(settings, r'''(?m)^KRUG_HTTPS_PORT=["']?9443["']?\s*$''')
        self.check_origin(self.launch(folder), 9443)

    def test_closed_registration_keeps_invite_private(self):
        folder = self.root / "closed"
        folder.mkdir()
        for mode, settings in (("open", {"KRUG_REGISTRATION": "closed"}), ("closed", {})):
            (folder / ".env").write_text(f"KRUG_DOMAIN={DOMAIN}\nKRUG_REGISTRATION={mode}\n", encoding="utf-8")
            result = self.launch(folder, **settings)
            output = result.stdout + result.stderr
            self.assertEqual(result.returncode, 0, output)
            self.assertIn(f"https://{DOMAIN}:8443", result.stdout)
            self.assertIn("Регистрация закрыта", result.stdout)
            self.assertIn("docker compose exec -T krug cat /data/krug.sqlite.invite", result.stdout)
            self.assertNotIn("#invite=", output)
            self.assertNotIn(INVITE, output)
            self.assertFalse((self.root / "invite.log").read_text())
        self.check_origin(self.launch(folder, KRUG_REGISTRATION="open"), 8443)

    def test_https_address(self):
        self.check_origin(self.launch(self.root / "url", f"https://{DOMAIN}:9443/"), 9443)

    def test_legacy_config_and_port_change(self):
        folder = self.root / "legacy"
        folder.mkdir()
        config = folder / ".env"
        name = 'KRUG_NAME="Вечер с друзьями"'
        config.write_text(f"KRUG_DOMAIN={DOMAIN}\n{name}\n", encoding="utf-8")
        for args, port in (((), 8443), ((DOMAIN, "9443"), 9443), ((), 9443)):
            self.check_origin(self.launch(folder, *args), port)
            settings = config.read_text(encoding="utf-8").splitlines()
            self.assertIn(name, settings)
            self.assertIn(f"KRUG_HTTPS_PORT={port}", settings)

    def test_certificate_mode_survives_missing_key(self):
        folder = self.root / "cert"
        tls = folder / "tls"
        tls.mkdir(parents=True)
        for filename in ("fullchain.pem", "privkey.pem"):
            (tls / filename).write_text("test fixture")
        self.check_origin(self.launch(folder, DOMAIN), 8443)
        config = folder / ".env"
        self.assertIn("KRUG_TLS_MODE=cert", config.read_text().splitlines())
        (tls / "privkey.pem").unlink()
        self.assertNotEqual(self.launch(folder).returncode, 0)
        self.assertIn("KRUG_TLS_MODE=cert", config.read_text().splitlines())
        self.assertFalse((self.root / "start.log").read_text())
        self.assertFalse((self.root / "urls.log").read_text())

    def test_compose_failure_stops_launch(self):
        (self.root / "fail-up").touch()
        result = self.launch(self.root / "failed", DOMAIN)
        self.assertNotEqual(result.returncode, 0)
        self.assertTrue((self.root / "start.log").read_text())
        self.assertFalse((self.root / "urls.log").read_text())
        self.assertNotIn(INVITE, result.stdout + result.stderr)

    def test_reject_invalid_ports(self):
        for index, port in enumerate(("443", "80", "0", "65536", "garbage", "9443abc")):
            with self.subTest(port=port):
                result = self.launch(self.root / f"bad-{index}", DOMAIN, port)
                self.assertNotEqual(result.returncode, 0)
                self.assertEqual((self.root / "start.log").read_text(), "")
                self.assertEqual((self.root / "urls.log").read_text(), "")


if __name__ == "__main__":
    unittest.main()
