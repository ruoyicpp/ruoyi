#!/usr/bin/env python3
"""插件包签名工具：计算 package_integrity + 生成 manifest.sig

用法:
    python3 pack_plugin.py <包目录> <sandbox_secret_hex或明文>

包目录结构（plugins_root 下的 {id}/ 目录）:
    {id}/{id}.so        # 插件二进制
    {id}/manifest.json  # 清单（需含除 package_integrity 外的全部字段）
    {id}/schema.json    # 可选，仅 database.required=true 的插件
    {id}/其他文件        # 可选，全部计入 sha256

产出:
    - 回写 manifest.json 的 package_integrity.files（每个文件的 sha256）
    - 生成 manifest.sig = HMAC-SHA256(secret, manifest.json 原始字节) hex + "\n"

secret 与宿主 config.json pluginSandbox.sandbox_secret 一致。
"""
import hashlib
import hmac
import json
import os
import sys
from pathlib import Path

SKIP = {"manifest.json", "manifest.sig"}


def sha256_file(p: Path) -> str:
    h = hashlib.sha256()
    with open(p, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    pkg = Path(sys.argv[1]).resolve()
    secret = sys.argv[2].strip()
    if not pkg.is_dir():
        print(f"not a directory: {pkg}")
        return 1
    manifest_path = pkg / "manifest.json"
    if not manifest_path.is_file():
        print("manifest.json missing")
        return 1

    # 1. 收集包内文件（扁平、排除清单/签名本身）
    files = {}
    for entry in sorted(pkg.iterdir()):
        if not entry.is_file() or entry.name in SKIP:
            continue
        if entry.is_symlink():
            print(f"reject symlink: {entry.name}")
            return 1
        files[entry.name] = sha256_file(entry)
    if not files:
        print("package contains no payload files")
        return 1

    # 2. 回写 package_integrity 到 manifest.json（紧凑 JSON，与 mkpkg_test 一致）
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    manifest["package_integrity"] = {
        "version": 1,
        "algorithm": "sha256",
        "files": files,
    }
    raw = json.dumps(manifest, separators=(",", ":"), ensure_ascii=False).encode("utf-8")
    manifest_path.write_bytes(raw)

    # 3. 签名
    sig = hmac.new(secret.encode("utf-8"), raw, hashlib.sha256).hexdigest()
    (pkg / "manifest.sig").write_text(sig + "\n", encoding="ascii")

    print(f"signed: {pkg}")
    print(f"  files: {', '.join(sorted(files))}")
    print(f"  sig:   {sig[:16]}…")
    return 0


if __name__ == "__main__":
    sys.exit(main())
