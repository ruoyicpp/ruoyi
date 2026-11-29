#!/usr/bin/env bash
# 通用后端服务 systemd 安装脚本（Rust watchdog 托管任意进程）
#
# 用法（全部通过环境变量传参）:
#   sudo SERVICE=myapp WORKDIR=/opt/myapp \
#        EXE=/opt/myapp/myapp-server \
#        ARGS="--config prod.json" \
#        PROBE_URL=http://127.0.0.1:8080/health \
#        ./install-service.sh
#
# 可选变量:
#   PROC_NAME    /proc/<pid>/comm 校验名（默认取 EXE 文件名）
#   ENV_FILE     环境变量文件路径（默认 /etc/<name>-watchdog.env，0600）
#   RESTART_DELAY 重启延迟秒数（默认 3）
#   HEARTBEAT_TIMEOUT 心跳超时秒数（0=禁用，默认 0——非 ruoyi-cpp 无心跳文件）
#   GRACE_SECONDS   启动宽限秒数（Java/C# 慢启动建议 60-120，默认 30）
#   PROBE_INTERVAL/PROBE_TIMEOUT_MS/PROBE_FAILURES  探活参数（默认 5s/3000ms/3次）
#   PROBE_METHOD   探活请求方法（默认 GET）
#   PROBE_STATUS   状态码白名单，逗号分隔（如 "200,403"；空=任意 HTTP 响应）
#   PROBE_EXPECT   响应体必须包含的关键字（如 '"status":"UP"'；空=不校验）
#   WATCHDOG_BIN    watchdog 二进制路径（默认 /usr/local/bin/ruoyi-watchdog）
#
# 心跳文件说明：只有写 .watchdog_heartbeat 的程序（如 ruoyi-cpp）才开 HEARTBEAT_TIMEOUT。
# 其他后端靠 HTTP 探活 + 进程名校验判活，进程退出由 try_wait 即时发现。
set -euo pipefail

# ── 参数 ──────────────────────────────────────────────────────────────────
: "${SERVICE:?需要 SERVICE=服务名}"
: "${WORKDIR:?需要 WORKDIR=工作目录}"
: "${EXE:?需要 EXE=可执行文件路径}"
ARGS="${ARGS:-}"
PROBE_URL="${PROBE_URL:-}"
PROC_NAME="${PROC_NAME:-}"
ENV_FILE="${ENV_FILE:-/etc/${SERVICE}-watchdog.env}"
RESTART_DELAY="${RESTART_DELAY:-3}"
HEARTBEAT_TIMEOUT="${HEARTBEAT_TIMEOUT:-0}"
GRACE_SECONDS="${GRACE_SECONDS:-30}"
PROBE_INTERVAL="${PROBE_INTERVAL:-5}"
PROBE_TIMEOUT_MS="${PROBE_TIMEOUT_MS:-3000}"
PROBE_FAILURES="${PROBE_FAILURES:-3}"
PROBE_METHOD="${PROBE_METHOD:-GET}"
PROBE_STATUS="${PROBE_STATUS:-}"
PROBE_EXPECT="${PROBE_EXPECT:-}"
WATCHDOG_BIN="${WATCHDOG_BIN:-/usr/local/bin/ruoyi-watchdog}"
UNIT="/etc/systemd/system/${SERVICE}.service"
LOG_DIR="/var/log/${SERVICE}-watchdog"

[ "$(id -u)" -eq 0 ] || { echo "请用 root/sudo 运行"; exit 1; }
[ -x "$WATCHDOG_BIN" ] || { echo "watchdog 二进制不存在: $WATCHDOG_BIN"; exit 1; }
[ -e "$EXE" ] || { echo "EXE 不存在: $EXE"; exit 1; }
[ -d "$WORKDIR" ] || { echo "WORKDIR 不存在: $WORKDIR"; exit 1; }

# ── 1. 环境变量文件（只在不存在时建模板）────────────────────────────────────
if [ ! -f "$ENV_FILE" ]; then
    cat > "$ENV_FILE" <<EOF
# ${SERVICE} 环境变量（systemd EnvironmentFile，0600，勿提交 git）
# 在此添加后端所需的环境变量，例如:
# JAVA_HOME=/usr/lib/jvm/java-17-openjdk-amd64
# SPRING_PROFILES_ACTIVE=prod
# LD_LIBRARY_PATH=/opt/${SERVICE}/lib
EOF
    chmod 600 "$ENV_FILE"
    echo "[1/4] 已创建 $ENV_FILE —— 请按需填入环境变量"
else
    echo "[1/4] $ENV_FILE 已存在，跳过"
fi

# ── 2. 拼装 watchdog 参数 ──────────────────────────────────────────────────
WD_ARGS="--exe $EXE --workdir $WORKDIR"
[ -n "$ARGS" ] && WD_ARGS="$WD_ARGS --args \"$ARGS\""
[ -n "$PROBE_URL" ] && WD_ARGS="$WD_ARGS --probe-url $PROBE_URL --probe-interval $PROBE_INTERVAL --probe-timeout-ms $PROBE_TIMEOUT_MS --probe-failures $PROBE_FAILURES --probe-method $PROBE_METHOD"
# systemd ExecStart 内双引号需 \" 转义（值本身含引号时也安全）
esc() { printf '%s' "$1" | sed 's/\\/\\\\/g; s/"/\\"/g'; }
[ -n "$PROBE_STATUS" ] && WD_ARGS="$WD_ARGS --probe-status \"$(esc "$PROBE_STATUS")\""
[ -n "$PROBE_EXPECT" ] && WD_ARGS="$WD_ARGS --probe-expect \"$(esc "$PROBE_EXPECT")\""
[ -n "$PROC_NAME" ] && WD_ARGS="$WD_ARGS --proc-name $PROC_NAME"
[ "$HEARTBEAT_TIMEOUT" != "0" ] && WD_ARGS="$WD_ARGS --heartbeat-timeout $HEARTBEAT_TIMEOUT"
WD_ARGS="$WD_ARGS --restart-delay $RESTART_DELAY --grace-seconds $GRACE_SECONDS --log-file $LOG_DIR/watchdog.hjson"

# ── 3. unit 文件 ───────────────────────────────────────────────────────────
mkdir -p "$LOG_DIR"
cat > "$UNIT" <<EOF
[Unit]
Description=${SERVICE} (Rust watchdog)
After=network-online.target
Wants=network-online.target

[Service]
Type=notify
NotifyAccess=main
EnvironmentFile=$ENV_FILE
ExecStart=$WATCHDOG_BIN $WD_ARGS
ExecReload=/bin/kill -HUP \$MAINPID
WatchdogSec=30s
Restart=on-failure
RestartSec=5s
TimeoutStopSec=20s
LimitNOFILE=65536

[Install]
WantedBy=multi-user.target
EOF
echo "[2/4] unit -> $UNIT"

# ── 4. 启用并启动 ──────────────────────────────────────────────────────────
systemctl daemon-reload
systemctl enable "$SERVICE"
systemctl restart "$SERVICE"
sleep 3
if systemctl is-active --quiet "$SERVICE"; then
    echo "[3/4] $SERVICE active (MainPID=$(systemctl show -p MainPID --value "$SERVICE"))"
else
    echo "[3/4] 启动失败: journalctl -u $SERVICE -n 30"
    exit 1
fi

# ── 5. 提示 ────────────────────────────────────────────────────────────────
cat <<EOF
[4/4] 完成。常用命令:
  systemctl status $SERVICE
  journalctl -u $SERVICE -f
  journalctl -u $SERVICE --since today | grep -E '探活|重启|启动'
EOF
