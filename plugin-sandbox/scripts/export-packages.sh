#!/usr/bin/env bash
# 生成可上传的插件包目录（已签名）：build-Linux/plugin-packages/{hello,dbtest}/
set -euo pipefail
REPO="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="$REPO/build-Linux/plugin-packages"
SRC="$REPO/plugin-sandbox/dist-packages"
BL="$REPO/build-Linux/plugins"
SECRET="${1:-e43ee3677c6c72b59438e9a0980a01348fe3d868c92cfbdc709f22e5d6b58da4}"

rm -rf "$OUT"
mkdir -p "$OUT"
for p in hello dbtest; do
    d="$OUT/$p"
    mkdir -p "$d"
    cp "$BL/$p.so" "$d/$p.so"
    cp "$SRC/$p/manifest.json" "$d/manifest.json"
    [ -f "$SRC/$p/schema.json" ] && cp "$SRC/$p/schema.json" "$d/schema.json"
    python3 "$REPO/plugin-sandbox/scripts/pack_plugin.py" "$d" "$SECRET" >/dev/null
done
find "$OUT" -type f | sort
