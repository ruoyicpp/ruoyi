#!/usr/bin/env bash
# 打包 ruoyi-cpp 的全部非 glibc 依赖库 → ruoyi-libs.tar.gz
# 用法: bash pack-libs.sh [ruoyi-cpp路径] [输出tar.gz]
set -euo pipefail

BIN="${1:-$(dirname "$0")/../build-Linux/ruoyi-cpp}"
OUT="${2:-$(dirname "$0")/ruoyi-libs.tar.gz}"
STAGE="$(mktemp -d)"

ldd "$BIN" 2>/dev/null | sed -n 's/.*=> \(\/[^ ]*\).*/\1/p' | sort -u > "$STAGE/list.txt"

n=0
while IFS= read -r lib; do
    name=$(basename "$lib")
    case "$name" in
        linux-vdso*|ld-linux*|libc.so.*|libm.so.*|libdl.so.*|libpthread.so.*|librt.so.*|\
        libresolv.so.*|libnsl.so.*|libnss_*.so.*|libBrokenLocale*|libanl.so.*|libthread_db*|\
        libmemusage*|libpcprofile*) continue ;;
    esac
    if cp -L "$lib" "$STAGE/$name" 2>/dev/null; then n=$((n+1)); else echo "SKIP: $lib"; fi
done < "$STAGE/list.txt"

# 生成说明文件
{
    echo "# ruoyi-cpp 依赖库包（从 $(ldd "$BIN" | head -1) 构建机提取）"
    echo "# 解压到 /opt/ruoyi/lib 后，在 systemd unit [Service] 加一行:"
    echo "#   Environment=LD_LIBRARY_PATH=/opt/ruoyi/lib"
    echo "# 或在 env 文件加: LD_LIBRARY_PATH=/opt/ruoyi/lib"
    ldd "$BIN" 2>/dev/null | grep 'not found' && echo '!! 仍有缺失依赖'
} > "$STAGE/README.txt"

tar -czf "$OUT" -C "$STAGE" .
rm -rf "$STAGE"
echo "OK: $OUT ($n libs, $(du -h "$OUT" | cut -f1))"
