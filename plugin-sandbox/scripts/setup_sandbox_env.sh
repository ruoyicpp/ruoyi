#!/usr/bin/env bash
# ============================================================================
# setup_sandbox_env.sh — 初始化沙箱运行环境（需 root）
# 契约锚点：
#   S02  ruoyi-p0/p1/p2 专用账号（按 plugin_id 散列，缺失时回退 nobody）
#   S04  /opt/ruoyi/data/{id}/ 与 /opt/ruoyi/plugins/{id}/ 目录基线
#   P05  /var/log/ruoyi 日志目录
# 说明：数据子目录（如 /opt/ruoyi/data/hello）由宿主首次 spawn 时自动
#       mkdir 并 chown 到散列账号，无需在此逐个创建。
# ============================================================================
set -euo pipefail

if [[ $EUID -ne 0 ]]; then
    echo "请以 root 运行（沙箱需要 CAP_SYS_ADMIN/CAP_NET_ADMIN）" >&2
    exit 1
fi

for i in 0 1 2; do
    user="ruoyi-p$i"
    if ! id "$user" >/dev/null 2>&1; then
        useradd -r -s /usr/sbin/nologin "$user"
        echo "created user: $user"
    fi
done

mkdir -p /opt/ruoyi/data /opt/ruoyi/plugins /var/log/ruoyi
chmod 755 /var/log/ruoyi

echo "done. 内核能力检查："
grep -E 'Seccomp|Landlock' /proc/self/status || true
echo "提示：Tier 4 需要内核 >=5.13（Landlock ABI v2）；当前 $(uname -r)"
