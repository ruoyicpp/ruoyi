#!/usr/bin/env python3
"""Offline signer for strict package_integrity v1 packages (Python 3).
Run with python3 -I; key is read from a mode-0600 file, never argv/env/output.
This tool executes no plugin code. It must run on a trusted, quiescent package tree.
"""
import argparse
import hashlib
import hmac
import json
import os
from pathlib import Path
import re
import stat
import sys
import tempfile


def unique_object(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError("duplicate JSON key")
        result[key] = value
    return result


def atomic_write(path, data):
    fd, temp = tempfile.mkstemp(prefix=".sign-", dir=str(path.parent))
    try:
        with os.fdopen(fd, "wb") as stream:
            stream.write(data)
            stream.flush()
            os.fsync(stream.fileno())
        os.chmod(temp, 0o640)
        os.replace(temp, path)
    finally:
        if os.path.exists(temp):
            os.unlink(temp)


def sign(package, key_path):
    # No root/ancestor symlinks; package file names are always flat components.
    package = Path(os.path.abspath(package))
    for path in [package, *package.parents]:
        if path.is_symlink():
            raise ValueError("package path contains a symlink")
    if not package.is_dir():
        raise ValueError("package must be an existing directory")
    key_path = Path(os.path.abspath(key_path))
    if package == key_path or package in key_path.parents:
        raise ValueError("signing key must be outside the package")
    key_fd = os.open(key_path, os.O_RDONLY | getattr(os, "O_NOFOLLOW", 0))
    with os.fdopen(key_fd, "rb") as stream:
        info = os.fstat(stream.fileno())
        if not stat.S_ISREG(info.st_mode) or info.st_size > 4096:
            raise ValueError("invalid signing key file")
        if os.name == "posix" and info.st_mode & 0o077:
            raise ValueError("key file must not be accessible to group/others (chmod 600)")
        key = stream.read(4097)
    # Bytes are exact: no strip(), newline removal or hex decoding.
    if len(key) < 32:
        raise ValueError("signing key must contain at least 32 bytes")
    manifest_path = package / "manifest.json"
    if manifest_path.is_symlink() or not manifest_path.is_file():
        raise ValueError("manifest.json must be a regular file")
    if manifest_path.stat().st_size > 256 * 1024:
        raise ValueError("manifest exceeds 256 KiB")
    manifest = json.loads(manifest_path.read_bytes(), object_pairs_hook=unique_object)
    if not isinstance(manifest, dict):
        raise ValueError("manifest must be an object")
    plugin_id = manifest.get("id", "")
    if not isinstance(plugin_id, str) or not re.fullmatch(r"[a-z][a-z0-9_-]{1,31}", plugin_id):
        raise ValueError("invalid plugin id")
    if package.name != plugin_id:
        raise ValueError("directory name must equal manifest.id")
    files = {}
    total = 0
    entries = sorted(package.iterdir())
    if len(entries) > 64:
        raise ValueError("package contains too many entries")
    for path in entries:
        if path.is_symlink() or not path.is_file():
            raise ValueError("package must contain regular flat files only")
        if path.name in ("manifest.json", "manifest.sig"):
            continue
        if path.name not in (plugin_id + ".so", "schema.json"):
            raise ValueError("unexpected package artifact")
        digest = hashlib.sha256()
        size = 0
        with path.open("rb") as stream:
            while True:
                chunk = stream.read(1024 * 1024)
                if not chunk:
                    break
                size += len(chunk)
                total += len(chunk)
                if size > 64 * 1024 * 1024 or total > 128 * 1024 * 1024:
                    raise ValueError("package size limit exceeded")
                digest.update(chunk)
        files[path.name] = digest.hexdigest()
    if plugin_id + ".so" not in files:
        raise ValueError("expected {id}.so missing")
    manifest["package_integrity"] = {"version": 1, "algorithm": "sha256", "files": files}
    raw = (json.dumps(manifest, ensure_ascii=False, separators=(",", ":"), allow_nan=False) + "\n").encode("utf-8")
    if len(raw) > 256 * 1024:
        raise ValueError("signed manifest exceeds 256 KiB")
    signature = hmac.new(key, raw, hashlib.sha256).hexdigest().encode("ascii") + b"\n"
    # Two files cannot be replaced atomically together: sign OFFLINE, then publish
    # the complete directory atomically. A partially published package fails closed.
    atomic_write(manifest_path, raw)
    atomic_write(package / "manifest.sig", signature)
    print("Signed package:", plugin_id, "artifacts:", len(files))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("package", help="offline {id}/ directory; manifest and signature are overwritten")
    parser.add_argument("--key-file", required=True, help="private exact-byte key outside package; mode 0600")
    args = parser.parse_args()
    try:
        sign(args.package, args.key_file)
    except Exception:
        # Do not echo paths, key contents or parser input in error messages.
        print("Signing failed: validate package structure, limits and private key permissions; no deployment performed.", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
