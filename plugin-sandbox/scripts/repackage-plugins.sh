#!/usr/bin/env bash
# 重建插件包：dist-packages 清单 + build-Linux .so → /tmp/ruoyi-sandbox/plugins/{id}/
# 用法: bash repackage-plugins.sh [secret]
set -euo pipefail
SECRET="${1:-e43ee3677c6c72b59438e9a0980a01348fe3d868c92cfbdc709f22e5d6b58da4}"
REPO="$(cd "$(dirname "$0")/../.." && pwd)"
SRC="$REPO/plugin-sandbox/dist-packages"
BL="$REPO/build-Linux/plugins"
ROOT=/tmp/ruoyi-sandbox/plugins

for p in hello dbtest; do
    d="$ROOT/$p"
    mkdir -p "$d"
    cp "$BL/$p.so" "$d/$p.so"
    cp "$SRC/$p/manifest.json" "$d/manifest.json"
    [ -f "$SRC/$p/schema.json" ] && cp "$SRC/$p/schema.json" "$d/schema.json"
    python3 "$REPO/plugin-sandbox/scripts/pack_plugin.py" "$d" "$SECRET"
done
echo "=== result ==="
ls -la "$ROOT"/*/
