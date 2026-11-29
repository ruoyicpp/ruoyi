// ============================================================================
// isolation.h — 沙箱隔离层（契约 S 系列 / A04）
//
// A04 顺序锁死：
//   Namespace → setuid → seccomp → Landlock → rlimit → db 握手
//   颠倒任意两步视为严重缺陷。
//
// 阶段 4（契约 S03/S04/X01-X05）已实装 seccomp 与 Landlock；
// db 握手（A04 第 6 步）仍留 TODO 锚点（从库阶段）。
// ============================================================================
#pragma once

#include <string>

namespace isolation {

// 第 1 道闸门：Namespace（契约 S01）
// CLONE_NEWPID | CLONE_NEWNS | CLONE_NEWNET | CLONE_NEWUTS
// 注意：由 gen1 进程调用；其中 NEWPID 对调用者的“子进程”生效，
// 因此真正的沙箱服务进程（gen2）由 gen1 再 posix_spawn 产生，
// gen2 即新 PID 空间中的 PID 1（满足 07 文档第 4 步验收“ps 只看到自己”）。
// 需要 CAP_SYS_ADMIN（宿主以 root 运行）。
// 返回 0 成功；-1 失败（errno 已置）。
int enterNamespaces();

// Namespace 配套：独立 hostname（S01）+ 仅回环网络（S01/P04）
// 必须在 setuid 之前调用（需要 CAP_SYS_ADMIN / CAP_NET_ADMIN）。
// hostname = "sb-<plugin_id>"；把 lo 置为 UP，使 127.0.0.1 可用。
int setupNetnsIdentity(const std::string& plugin_id);

struct PostExecConfig {
    std::string user;          // 目标账号；"auto" = 按 plugin_id 散列到 ruoyi-p0/p1/p2，不存在则 nobody
    std::string plugin_id;     // 散列输入
    std::string data_dir;      // S04 Landlock 可写目录（RUOYI_SB_DATA_DIR）
    std::string so_path;       // S04 Landlock 只读+可执行文件（RUOYI_SB_SO）
    long mem_limit_bytes = 512L * 1024 * 1024;  // S05/Z01 kill 线（RLIMIT_AS）
    int cpu_soft_seconds = 55;                    // S05/Z02 SIGXCPU
    int cpu_hard_seconds = 58;                    // S05/Z02 SIGKILL
    int nofile = 1024;                            // S05/Z03
};

// 第 3 道闸门：seccomp BPF 白名单（契约 S03 / X01-X05 / X04）
// want_notif=true 且内核 ≥5.0 时 connect(2) → SECCOMP_RET_USER_NOTIF，
// notify_fd 返回监听 fd（由调用方经 SCM_RIGHTS 移交宿主 ConnectProxy）；
// 老内核/不支持时 connect 退化为 LOG（netns 仍兜底），notify_fd=-1。
// 返回 0 成功；-1 失败 —— 调用方必须终止启动（X05 不降级）。
int installSeccompFilter(std::string& err, bool want_notif = false,
                         int* notify_fd = nullptr);

enum class LandlockStatus {
    kApplied,       // Landlock 规则已生效
    kUnsupported,   // 内核/配置不支持 → 走 chroot 降级
    kFailed,        // 规则构建/安装失败 → 同样走降级（契约允许）
};

// 第 4 道闸门：Landlock ABI 文件系统隔离（契约 S04 / Y03）
// data_dir 全量可写；so_path 只读+可执行；其余 fs 对象默认全拒。
// Landlock ABI 探测（不装规则）：返回 ABI 版本 1-4，-1 = 内核/架构不支持。
// 供 applyPostExecIsolation 在 setuid 前决定是否走 chroot 前置降级。
int probeLandlockAbi();

LandlockStatus applyLandlock(const std::string& data_dir,
                             const std::string& so_path,
                             std::string& note);

// Y03 降级链第二环：chroot（需 CAP_SYS_CHROOT，只在 setuid 前有效 ——
// 正常路径由 applyPostExecIsolation 在 Landlock 探测失败时前置调用；
// 本函数是 setuid 后的兜底尝试，通常 EPERM）。
// 目标 rootfs 由环境变量 RUOYI_SB_CHROOT_ROOT 指定，须按宿主绝对
// 路径镜像（scripts/make_chroot_rootfs.sh 生成）。
// 返回 true 表示已 chroot 成功。
bool tryChrootFallback(std::string& note);

// Only completed stages are reported; a failed attempt never produces a tier.
struct ActualIsolation {
    int version = 1;
    int tier = 0;
    bool setuid = false;
    bool seccomp = false;
    bool landlock = false;
    bool chroot = false;
    bool rlimit = false;
};

// 第 2~5 道闸门（gen2 内按 A04 顺序执行）：
//   setuid（S02）→ seccomp（S03/X）→ Landlock（S04）→ rlimit（S05）
// 返回 0 成功；-1 失败（调用方应终止启动，契约 X05 精神：隔离失败不降级运行；
// Landlock 与 chroot 皆失败时拒绝启动，不提供无文件隔离的降级档）。
int applyPostExecIsolation(const PostExecConfig& cfg, std::string& err,
                           bool want_seccomp_notif = false,
                           int* seccomp_notify_fd = nullptr,
                           ActualIsolation* actual = nullptr);

}  // namespace isolation
