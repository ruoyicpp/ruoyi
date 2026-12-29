#!/usr/bin/env bash
# ============================================================================
# make_chroot_rootfs.sh — Y03 chroot 降级档 rootfs 构建（契约 S04 降级链）
#
# 用途：内核无 Landlock（<5.13）时，沙箱 gen2 在 setuid 前 chroot 到本
# rootfs。rootfs 按【宿主绝对路径镜像】组织 —— 沙箱 env 中的
# RUOYI_SB_SO / RUOYI_SB_DATA_DIR 等路径在 chroot 内仍然有效，
# 无需改写。
#
# 用法（root 执行）：
#   ./make_chroot_rootfs.sh <dest_root> <ruoyi-cpp二进制> <插件.so> [data_dir]
#   例：
#   ./make_chroot_rootfs.sh /opt/ruoyi/chroot/hello \
#       /opt/ruoyi/bin/ruoyi-cpp \
#       /opt/ruoyi/plugins/hello/hello.so \
#       /opt/ruoyi/data/plugins/hello
#
# 之后在宿主环境注入：
#   export RUOYI_SB_CHROOT_ROOT=/opt/ruoyi/chroot/hello
# （gen2 子进程继承宿主环境，无需改 spawn 代码）
# ============================================================================
set -euo pipefail

DEST="${1:?usage: $0 <dest_root> <ruoyi-cpp-bin> <plugin.so> [data_dir]}"
BIN="${2:?missing ruoyi-cpp binary path}"
SO="${3:?missing plugin .so path}"
DATA_DIR="${4:-}"

[ "$(id -u)" = "0" ] || { echo "must run as root (mknod/cp --preserve)" >&2; exit 1; }
[ -f "$BIN" ] || { echo "binary not found: $BIN" >&2; exit 1; }
[ -f "$SO" ]  || { echo "plugin .so not found: $SO" >&2; exit 1; }

# 递归镜像一个宿主绝对路径到 $DEST 下（保持路径不变）
mirror() {
    local src="$1"
    local dst="$DEST$src"
    mkdir -p "$(dirname "$dst")"
    cp -a "$src" "$dst"
}

# ldd 依赖库镜像（含 linux-vdso 之外的全部 NEEDED 库 + ld-linux）
mirror_libs() {
    local file="$1"
    ldd "$file" 2>/dev/null | awk '{
        for (i = 1; i <= NF; i++) {
            if ($i ~ /^\//) print $i
        }
    }' | sort -u | while read -r lib; do
        [ -f "$lib" ] && mirror "$lib"
    done
    # ld-linux 动态加载器本体（ldd 输出里 "linux-vdso" 无路径，需单独找）
    local ldso
    ldso="$(ldd "$file" 2>/dev/null | awk '/ld-linux|ld-musl/ {print $1; exit}')"
    [ -n "$ldso" ] && [ -f "$ldso" ] && mirror "$ldso"
}

echo "[rootfs] dest=$DEST"

# 1) 主程序二进制 + 其全部依赖（drogon/trantor/jsoncpp/ssl/crypto/pq 等）
mirror "$BIN"
mirror_libs "$BIN"

# 2) 插件 .so + 同目录 manifest.json/schema.json（install_gate 产物）
mirror "$SO"
SODIR="$(dirname "$SO")"
for f in manifest.json schema.json manifest.sig; do
    [ -f "$SODIR/$f" ] && mirror "$SODIR/$f"
done
mirror_libs "$SO"   # 插件自身的 NEEDED 库（libstdc++ 等）

# 3) 数据目录（可写区；空目录即可，运行时由沙箱写）
if [ -n "$DATA_DIR" ]; then
    mkdir -p "$DEST$DATA_DIR"
    chmod 777 "$DEST$DATA_DIR" 2>/dev/null || true
fi

# 4) 最小 /dev（沙箱不需要真实设备，但 libc/日志路径可能 stat）
mkdir -p "$DEST/dev" "$DEST/tmp" "$DEST/proc" "$DEST/sys"
mknod -m 666 "$DEST/dev/null" c 1 3 2>/dev/null || true
mknod -m 666 "$DEST/dev/zero" c 1 5 2>/dev/null || true
mknod -m 666 "$DEST/dev/urandom" c 1 9 2>/dev/null || true
mknod -m 666 "$DEST/dev/random" c 1 8 2>/dev/null || true

# 5) /etc 最小集（nsswitch/hosts/resolv 让 getaddrinfo 不炸；
#    沙箱 netns 只有 lo，hosts 内容影响不大但缺文件会报错）
mkdir -p "$DEST/etc"
[ -f /etc/hosts ]      && mirror /etc/hosts
[ -f /etc/nsswitch.conf ] && mirror /etc/nsswitch.conf
[ -f /etc/resolv.conf ]  && mirror /etc/resolv.conf
[ -f /etc/passwd ]       && mirror /etc/passwd
[ -f /etc/group ]        && mirror /etc/group

# 6) 运行时目录（log/audit 落盘路径）
for d in /var/log/ruoyi /var/log/ruoyi/audit /opt/ruoyi/data; do
    [ -d "$d" ] && mkdir -p "$DEST$d"
done

echo "[rootfs] done. 验证：chroot $DEST /bin/true（若镜像了 busybox/coreutils）"
echo "[rootfs] 启用：export RUOYI_SB_CHROOT_ROOT=$DEST 后重启宿主"
echo "[rootfs] 注意：rootfs 是静态快照，二进制/插件/.so 更新后需重跑本脚本"
