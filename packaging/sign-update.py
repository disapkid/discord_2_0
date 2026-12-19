#!/usr/bin/env python3
"""Подписать манифест обновления Доскорда. Нужны Python 3.9+ и OpenSSL 3+."""

import argparse
import base64
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
VERSION = re.compile(r"(?:0|[1-9][0-9]{0,9})(?:\.(?:0|[1-9][0-9]{0,9})){2}")


def describe(path):
    if path.is_symlink() or not path.is_file():
        raise ValueError(f"Нужен обычный файл {path.name}")
    sha = hashlib.sha256()
    with path.open("rb") as stream:
        before = os.fstat(stream.fileno())
        if not before.st_size:
            raise ValueError(f"Пустой файл {path.name}")
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            sha.update(chunk)
    after = path.stat()
    if (not os.path.samestat(before, after) or before.st_size != after.st_size
            or before.st_mtime_ns != after.st_mtime_ns):
        raise ValueError(f"Файл изменился при чтении {path.name}")
    return {"size": before.st_size, "sha256": sha.hexdigest()}


def sign(key, version, directory, beta=None):
    if not VERSION.fullmatch(version) or any(int(part) > 2147483647 for part in version.split(".")):
        raise ValueError("Укажите версию из трёх чисел без ведущих нулей, например 1.1.2")
    if beta is not None and not re.fullmatch(r"[1-9][0-9]*", beta):
        raise ValueError("Укажите положительный номер бета-версии без ведущих нулей")
    directory = directory.resolve(strict=True)
    if not directory.is_dir():
        raise ValueError("Укажите каталог готовых установщиков")
    for location in (Path(os.path.abspath(key)), key.resolve(strict=True)):
        if ROOT in location.parents or directory in location.parents:
            raise ValueError("Храните закрытый ключ вне проекта и каталога раздачи")
    if key.is_symlink() or not key.is_file() or key.stat().st_nlink != 1:
        raise ValueError("Укажите обычный файл закрытого ключа без ссылок")
    key = key.resolve(strict=True)
    with key.open("rb") as stream:
        if stream.readline(80).strip() not in (b"-----BEGIN PRIVATE KEY-----",
                                              b"-----BEGIN ENCRYPTED PRIVATE KEY-----"):
            raise ValueError("Нужен закрытый ключ Ed25519 в формате PEM")

    names = ("Krug-Windows-Setup.exe", "Krug-macOS.pkg", f"krug-desktop-{version}-1-x86_64.pkg.tar.zst")
    files = {name: describe(directory / name) for name in names}
    release = f"{version}-beta.{beta}" if beta else version
    payload = json.dumps({"app": "chat.krug.desktop", "version": release, "files": files},
                         separators=(",", ":"), sort_keys=True).encode("utf-8")
    public = subprocess.check_output(["openssl", "pkey", "-in", key, "-pubout", "-outform", "DER"])
    # SubjectPublicKeyInfo with id-Ed25519 (1.3.101.112) and a 32-byte public key.
    if len(public) != 44 or public[:12] != bytes.fromhex("302a300506032b6570032100"):
        raise ValueError("Нужен ключ Ed25519")

    target = directory / ("krug-update-beta.json" if beta else "krug-update.json")
    with tempfile.TemporaryDirectory(dir=directory) as tmp:
        # OpenSSL 3 needs a seekable input for one-shot Ed25519 signing.
        source = Path(tmp) / "payload"
        source.write_bytes(payload)
        signature = subprocess.check_output(["openssl", "pkeyutl", "-sign", "-rawin", "-inkey", key,
                                             "-in", source])
        if len(signature) != 64:
            raise ValueError("Неверная длина подписи Ed25519")
        document = {"payload": base64.b64encode(payload).decode("ascii"),
                    "signature": base64.b64encode(signature).decode("ascii")}
        staged = Path(tmp) / target.name
        staged.write_bytes(json.dumps(document, separators=(",", ":")).encode("ascii") + b"\n")
        staged.chmod(0o644)
        staged.replace(target)
    return target


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--key", type=Path, required=True)
    parser.add_argument("--version", required=True)
    parser.add_argument("--beta", help="Номер бета-версии для отдельного манифеста")
    parser.add_argument("--dir", type=Path, required=True)
    args = parser.parse_args()
    try:
        print(sign(args.key, args.version, args.dir, args.beta))
    except (ValueError, OSError, subprocess.CalledProcessError) as error:
        parser.error(str(error))
