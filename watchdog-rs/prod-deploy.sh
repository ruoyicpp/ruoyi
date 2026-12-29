#!/usr/bin/env bash
# 生产环境一键部署 ruoyi-cpp + Rust watchdog（在解压 ruoyi-deploy.tar.gz 后运行）
# 用法: sudo bash deploy.sh [/www/wwwroot/ruoyi]
set -euo pipefail
WORKDIR="${1:-/www/wwwroot/ruoyi}"
DEPLOY_DIR="$(cd "$(dirname "$0")" && pwd)"

[ "$(id -u)" -eq 0 ] || { echo "需要 root"; exit 1; }
[ -f "$WORKDIR/config.json" ] || { echo "$WORKDIR/config.json 不存在"; exit 1; }

echo "=== [1/6] 停服务 ==="
systemctl stop ruoyi-watchdog 2>/dev/null || true
pkill -f "ruoyi-cpp --config" 2>/dev/null || true
sleep 2

echo "=== [2/6] 安装二进制 ==="
cp "$WORKDIR/ruoyi-cpp" "$WORKDIR/ruoyi-cpp.bak" 2>/dev/null || true
install -m 755 "$DEPLOY_DIR/ruoyi-cpp" "$WORKDIR/ruoyi-cpp"
install -m 755 "$DEPLOY_DIR/ruoyi-watchdog" /usr/local/bin/ruoyi-watchdog

echo "=== [3/6] 依赖库 ==="
mkdir -p /opt/ruoyi/lib
tar -xzf "$DEPLOY_DIR/ruoyi-libs.tar.gz" -C /opt/ruoyi/lib

echo "=== [4/6] 环境变量 ==="
mkdir -p /etc/ruoyi
touch /etc/ruoyi-watchdog.env
chmod 600 /etc/ruoyi-watchdog.env
grep -q "^LD_LIBRARY_PATH=" /etc/ruoyi-watchdog.env || echo "LD_LIBRARY_PATH=/opt/ruoyi/lib" >> /etc/ruoyi-watchdog.env
if [ ! -s /etc/ruoyi/plugin-database.json ]; then
    install -m 600 "$DEPLOY_DIR/plugin-database.json" /etc/ruoyi/plugin-database.json
    echo "  plugin-database.json 已安装（如不需要插件DB，改 config.json 里 database.enabled=false）"
fi
for v in PLUGIN_RUNTIME_PASSWORD PLUGIN_INSTALLER_PASSWORD; do
    grep -q "^$v=" /etc/ruoyi-watchdog.env || echo "  !! $v 未配置，插件DB功能不可用"
done

echo "=== [5/6] systemd unit ==="
UNIT=/etc/systemd/system/ruoyi-watchdog.service
if [ ! -f "$UNIT" ]; then
    cat > "$UNIT" <<EOF
[Unit]
Description=RuoYi-Cpp Watchdog (Rust)
After=network-online.target
Wants=network-online.target

[Service]
Type=notify
NotifyAccess=main
EnvironmentFile=/etc/ruoyi-watchdog.env
ExecStart=/usr/local/bin/ruoyi-watchdog --exe $WORKDIR/ruoyi-cpp --workdir $WORKDIR --args "--config config.json" --restart-delay 3 --heartbeat-timeout 15 --probe-url http://127.0.0.1:20443/ --probe-interval 5 --probe-timeout-ms 3000 --probe-failures 3 --grace-seconds 30 --log-file /var/log/ruoyi-watchdog/watchdog.hjson
ExecReload=/bin/kill -HUP \$MAINPID
WatchdogSec=30s
Restart=on-failure
RestartSec=5s
TimeoutStopSec=20s
LimitNOFILE=65536

[Install]
WantedBy=multi-user.target
EOF
fi
mkdir -p /var/log/ruoyi-watchdog
systemctl daemon-reload
systemctl enable ruoyi-watchdog
systemctl reset-failed ruoyi-watchdog 2>/dev/null || true

echo "=== [6/6] 启动 ==="
systemctl start ruoyi-watchdog
sleep 5
systemctl is-active ruoyi-watchdog && echo "watchdog active" || echo "watchdog FAILED: journalctl -u ruoyi-watchdog -n 30"
echo "完成。等 ~60s 后验证: curl -s -o /dev/null -w %{http_code} http://127.0.0.1:20443/"
