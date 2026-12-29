#!/usr/bin/env bash
# =============================================================================
# ci_build.sh — Gitee Go / 通用 Linux CI 构建脚本
#
# 在代码库根目录执行，流程：
#   1. 探测发行版并安装编译依赖（apt / yum / dnf）
#   2. 从源码编译安装 drogon（版本见 DROGON_TAG）
#   3. cmake 配置并构建本项目
#   4. 产物收集到 ci-artifacts/
#
# 兼容：Ubuntu / Debian / CentOS / Fedora / Rocky / AlmaLinux / openEuler
# =============================================================================
set -euo pipefail

DROGON_TAG="${DROGON_TAG:-v1.9.13}"
JOBS="$(nproc 2>/dev/null || echo 4)"

echo "=== [1/4] Detect distro & install dependencies ==="

install_apt() {
    apt-get update -y
    DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        build-essential cmake pkg-config git make ca-certificates \
        libssl-dev libjsoncpp-dev libpq-dev libsqlite3-dev \
        libhiredis-dev zlib1g-dev uuid-dev libcurl4-openssl-dev \
        libbrotli-dev libc-ares-dev nlohmann-json3-dev \
        libmariadb-dev || libmysqlclient-dev || true
}

install_dnf() {
    dnf install -y \
        gcc gcc-c++ cmake make pkgconf-pkg-config git ca-certificates \
        openssl-devel jsoncpp-devel libpq-devel sqlite-devel \
        hiredis-devel zlib-devel libuuid-devel libcurl-devel \
        brotli-devel c-ares-devel mariadb-connector-c \
        nlohmann-json-devel
}

install_yum() {
    yum install -y epel-release || true
    yum install -y \
        gcc gcc-c++ cmake3 make pkgconfig git ca-certificates \
        openssl-devel jsoncpp-devel libpq-devel sqlite-devel \
        hiredis-devel zlib-devel libuuid-devel libcurl-devel \
        brotli-devel c-ares-devel mariadb-connector-c nlohmann-json-devel || \
    yum install -y \
        gcc gcc-c++ cmake make pkgconfig git ca-certificates \
        openssl-devel jsoncpp-devel libpq-devel sqlite-devel \
        hiredis-devel zlib-devel libuuid-devel libcurl-devel \
        brotli-devel c-ares-devel mariadb-connector-c nlohmann-json-devel
    # CentOS 7 默认 cmake 版本过低，优先用 cmake3
    command -v cmake3 >/dev/null 2>&1 && ln -sf "$(command -v cmake3)" /usr/local/bin/cmake || true
}

if command -v apt-get >/dev/null 2>&1; then
    install_apt
elif command -v dnf >/dev/null 2>&1; then
    install_dnf
elif command -v yum >/dev/null 2>&1; then
    install_yum
else
    echo "ERROR: unsupported package manager (need apt-get / dnf / yum)" >&2
    exit 1
fi

# jwt-cpp 头文件（header-only，项目无系统包，统一装到 /usr/local/include）
if [ ! -f /usr/local/include/jwt-cpp/jwt.h ]; then
    echo "=== Fetch jwt-cpp headers ==="
    rm -rf /tmp/jwt-cpp
    git clone --depth 1 https://github.com/Thalhammer/jwt-cpp.git /tmp/jwt-cpp
    mkdir -p /usr/local/include
    cp -r /tmp/jwt-cpp/include/jwt-cpp /usr/local/include/
fi

# cmake 兜底：镜像里没有或版本 < 3.15 时用 pip 装
CMAKE_VER="$(cmake --version 2>/dev/null | head -1 | grep -oE '[0-9]+\.[0-9]+\.[0-9]+' || echo 0.0.0)"
if [ "$(printf '%s\n3.15.0\n' "$CMAKE_VER" | sort -V | head -1)" != "3.15.0" ]; then
    echo "cmake $CMAKE_VER too old/missing, installing via pip..."
    (command -v pip3 >/dev/null 2>&1 && pip3 install --quiet cmake) \
        || (command -v pip >/dev/null 2>&1 && pip install --quiet cmake) \
        || { echo "ERROR: cannot install cmake"; exit 1; }
fi

echo "=== [2/4] Build & install Drogon $DROGON_TAG ==="
WORK_DIR="$(pwd)"
DROGON_SRC="/tmp/drogon-ci"
rm -rf "$DROGON_SRC"
git clone --depth 1 --branch "$DROGON_TAG" --recursive \
    https://github.com/drogonframework/drogon.git "$DROGON_SRC"
cmake -S "$DROGON_SRC" -B "$DROGON_SRC/build" \
    -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_EXAMPLES=OFF -DBUILD_CTL=OFF \
    -DCMAKE_INSTALL_PREFIX=/usr/local
cmake --build "$DROGON_SRC/build" --parallel "$JOBS"
cmake --install "$DROGON_SRC/build"
ldconfig 2>/dev/null || true

echo "=== [3/4] Configure & build project ==="
cd "$WORK_DIR"
# RUOYI_DB_MYSQL=ON 时编译 MySQL 同步后端（config.database.type=mysql 才生效）
EXTRA_CMAKE_ARGS=""
if [ "${RUOYI_DB_MYSQL:-OFF}" = "ON" ]; then
    EXTRA_CMAKE_ARGS="-DRUOYI_DB_MYSQL=ON"
    echo "[ci] MySQL backend enabled"
fi
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
    -DRUOYI_USE_MINIO_CPP=OFF \
    -DRUOYI_USE_GRPC_CAPTCHA=OFF \
    -DRUOYI_DEV_BYPASS_LICENSE=ON \
    $EXTRA_CMAKE_ARGS
cmake --build build --parallel "$JOBS"

echo "=== [4/4] Collect artifacts ==="
mkdir -p ci-artifacts
find build -maxdepth 1 -type f -executable \( -name 'ruoyi-cpp*' -o -name '*.a' -o -name '*.so' \) \
    -exec cp -v {} ci-artifacts/ \; || true
ls -la ci-artifacts/
echo "BUILD SUCCESS"
