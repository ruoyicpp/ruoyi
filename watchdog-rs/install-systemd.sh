#!/usr/bin/env bash
# ruoyi-cpp 专用快捷入口 —— 内部调用通用 install-service.sh
# 用法: sudo ./install-systemd.sh [ruoyi-cpp路径] [工作目录]
set -euo pipefail
DIR="$(cd "$(dirname "$0")" && pwd)"

RUOYI_BIN="${1:-$(cd "$DIR/.." && pwd)/build-Linux/ruoyi-cpp}"
WORKDIR="${2:-$(cd "$DIR/.." && pwd)/build-Linux}"

# 没有预编译 watchdog 时先构建
if [ ! -x /usr/local/bin/ruoyi-watchdog ]; then
    if [ -x "$DIR/target/release/ruoyi-watchdog" ]; then
        install -m 755 "$DIR/target/release/ruoyi-watchdog" /usr/local/bin/ruoyi-watchdog
    elif command -v cargo >/dev/null 2>&1; then
        (cd "$DIR" && cargo build --release)
        install -m 755 "$DIR/target/release/ruoyi-watchdog" /usr/local/bin/ruoyi-watchdog
    else
        echo "找不到 ruoyi-watchdog，请先 cargo build --release"; exit 1
    fi
fi

SERVICE=ruoyi-cpp \
WORKDIR="$WORKDIR" \
EXE="$RUOYI_BIN" \
ARGS="--config config.json" \
PROBE_URL="${PROBE_URL:-http://127.0.0.1:20443/}" \
HEARTBEAT_TIMEOUT=15 \
GRACE_SECONDS=30 \
RESTART_DELAY=3 \
"$DIR/install-service.sh"
