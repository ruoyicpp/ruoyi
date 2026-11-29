// ============================================================================
// isolation.cc — 沙箱隔离层实现（契约 S 系列 / A04）
// ============================================================================
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "isolation.h"

#include <grp.h>
#include <linux/capability.h>
#include <net/if.h>
#include <pwd.h>
#include <sched.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <vector>

namespace isolation {

int enterNamespaces() {
    // 契约 S01：独立 PID 空间 / 独立挂载树 / 仅回环网络 / 独立 hostname
    int flags = CLONE_NEWPID | CLONE_NEWNS | CLONE_NEWNET | CLONE_NEWUTS;
    if (::unshare(flags) != 0) return -1;
    return 0;
}

int setupNetnsIdentity(const std::string& plugin_id) {
    // 独立 hostname（S01）
    std::string hn = "sb-" + plugin_id;
    if (hn.size() > 64) hn.resize(64);
    if (::sethostname(hn.c_str(), hn.size()) != 0) return -1;

    // 仅回环网络（S01）：新 netns 中 lo 默认 DOWN，需手动置 UP
    int fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct ifreq ifr;
    std::memset(&ifr, 0, sizeof(ifr));
    std::strncpy(ifr.ifr_name, "lo", IFNAMSIZ - 1);
    if (::ioctl(fd, SIOCGIFFLAGS, &ifr) != 0) {
        ::close(fd);
        return -1;
    }
    ifr.ifr_flags |= IFF_UP | IFF_RUNNING;
    if (::ioctl(fd, SIOCSIFFLAGS, &ifr) != 0) {
        ::close(fd);
        return -1;
    }
    ::close(fd);
    return 0;
}

namespace {

// 清空全部 capability（契约 S02：capset 清空所有能力集）
int dropAllCapabilities() {
    struct __user_cap_header_struct hdr;
    struct __user_cap_data_struct data[2];
    std::memset(&hdr, 0, sizeof(hdr));
    std::memset(data, 0, sizeof(data));
    hdr.version = _LINUX_CAPABILITY_VERSION_3;
    hdr.pid = 0;
    if (::syscall(SYS_capset, &hdr, data) != 0) return -1;
    return 0;
}

int applySetuidStage(const PostExecConfig& cfg, std::string& err) {
    // 契约 S02：setuid(nobody) 或按 plugin_id 散列到 ruoyi-p0/p1/p2 专用账号
    std::vector<std::string> candidates;
    if (cfg.user == "auto" || cfg.user.empty()) {
        size_t h = std::hash<std::string>{}(cfg.plugin_id);
        candidates.push_back("ruoyi-p" + std::to_string(h % 3));
        candidates.push_back("nobody");
    } else {
        candidates.push_back(cfg.user);
    }

    struct passwd* pw = nullptr;
    for (const auto& name : candidates) {
        pw = ::getpwnam(name.c_str());
        if (pw != nullptr) break;
    }
    if (pw == nullptr) {
        err = "setuid: no target user found (tried: ";
        for (const auto& c : candidates) err += c + " ";
        err += ") — run scripts/setup_sandbox_env.sh first";
        return -1;
    }

    if (::setgroups(0, nullptr) != 0) {
        err = std::string("setgroups: ") + std::strerror(errno);
        return -1;
    }
    if (::setgid(pw->pw_gid) != 0) {
        err = std::string("setgid: ") + std::strerror(errno);
        return -1;
    }
    if (::setuid(pw->pw_uid) != 0) {
        err = std::string("setuid: ") + std::strerror(errno);
        return -1;
    }
    // S02：prctl(PR_SET_NO_NEW_PRIVS, 1)
    if (::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) {
        err = std::string("prctl(NO_NEW_PRIVS): ") + std::strerror(errno);
        return -1;
    }
    if (dropAllCapabilities() != 0) {
        err = std::string("capset: ") + std::strerror(errno);
        return -1;
    }
    return 0;
}

int applyRlimitStage(const PostExecConfig& cfg, std::string& err) {
    struct rlimit rl;

    // S05/Z01 内存：WARN 384MB / SIGABRT 448MB / SIGKILL 512MB
    // rlimit 只能表达一条硬线（RLIMIT_AS=512MB，超限 mmap 失败）。
    // TODO(阶段6/契约 Z01)：WARN/ABORT 两线由宿主侧内存 watchdog 实现
    //   （读沙箱 /proc/{pid}/status VmRSS，越 384MB WARN、越 448MB 发 SIGABRT）。
    rl.rlim_cur = static_cast<rlim_t>(cfg.mem_limit_bytes);
    rl.rlim_max = static_cast<rlim_t>(cfg.mem_limit_bytes);
    if (::setrlimit(RLIMIT_AS, &rl) != 0) {
        err = std::string("setrlimit(RLIMIT_AS): ") + std::strerror(errno);
        return -1;
    }

    // S05/Z02 CPU：soft=55s(SIGXCPU) / hard=58s(SIGKILL)
    rl.rlim_cur = static_cast<rlim_t>(cfg.cpu_soft_seconds);
    rl.rlim_max = static_cast<rlim_t>(cfg.cpu_hard_seconds);
    if (::setrlimit(RLIMIT_CPU, &rl) != 0) {
        err = std::string("setrlimit(RLIMIT_CPU): ") + std::strerror(errno);
        return -1;
    }

    // S05/Z03 NOFILE=1024
    rl.rlim_cur = static_cast<rlim_t>(cfg.nofile);
    rl.rlim_max = static_cast<rlim_t>(cfg.nofile);
    if (::setrlimit(RLIMIT_NOFILE, &rl) != 0) {
        err = std::string("setrlimit(RLIMIT_NOFILE): ") + std::strerror(errno);
        return -1;
    }

    // F02：nice +5 —— 沙箱降优先级，避免挤占主程序
    // （降优先级方向对非 root 进程允许，无需特权）
    ::setpriority(PRIO_PROCESS, 0, 5);

    // S05/Z03 NPROC=64（不是 0）：老内核（含部分 4.19 政企定制）把线程
    // 算进 NPROC，设 0 会让 pthread_create EAGAIN，Drogon 起不来。
    // 真正禁 fork 靠 seccomp（clone 掩码 + fork/vfork KILL）。
    rl.rlim_cur = 64;
    rl.rlim_max = 64;
    if (::setrlimit(RLIMIT_NPROC, &rl) != 0) {
        err = std::string("setrlimit(RLIMIT_NPROC): ") + std::strerror(errno);
        return -1;
    }
    return 0;
}

}  // namespace

int applyPostExecIsolation(const PostExecConfig& cfg, std::string& err,
                           bool want_seccomp_notif, int* seccomp_notify_fd,
                           ActualIsolation* actual) {
    ActualIsolation result;
    if (actual) *actual = result;
    // Y03 降级链前置：Landlock 探测不可用（老内核/非 x86_64 之外的
    // 架构缺号表等）且运维预置了 rootfs（RUOYI_SB_CHROOT_ROOT）时，
    // 必须在 setuid 之前 chroot —— setuid/capset 之后 CAP_SYS_CHROOT
    // 已清空，事后 chroot 必然 EPERM。rootfs 须按宿主绝对路径镜像
    // （scripts/make_chroot_rootfs.sh 生成），env 中的路径无需改写。
    bool chroot_pre = false;
    if (probeLandlockAbi() < 0) {
        const char* root = std::getenv("RUOYI_SB_CHROOT_ROOT");
        if (root != nullptr && root[0] != '\0' && ::geteuid() == 0) {
            if (::chroot(root) == 0 && ::chdir("/") == 0) {
                chroot_pre = true;
                std::fprintf(stderr,
                             "[sandbox:%s] WARN landlock unsupported; "
                             "chroot pre-applied root=%s (Y03)\n",
                             cfg.plugin_id.c_str(), root);
                std::fflush(stderr);
            } else {
                std::fprintf(stderr,
                             "[sandbox:%s] WARN chroot pre-apply failed: %s\n",
                             cfg.plugin_id.c_str(), std::strerror(errno));
                std::fflush(stderr);
            }
        }
    }

    // A04 顺序锁死（Namespace 已在 gen1 完成）：
    //   第 2 道：setuid（S02）
    if (applySetuidStage(cfg, err) != 0) return -1;
    result.setuid = true;

    //   第 3 道：seccomp（S03 / X01-X05 / X04）
    //   白名单外 → KILL_PROCESS；socket/bind → LOG+审计；
    //   connect → USER_NOTIF（want_seccomp_notif 时，宿主 ConnectProxy
    //   校验目标 ∈ 从库 IP:5432；老内核退化 LOG + netns 兜底）；
    //   clone 仅放行类 fork flags。X05：加载失败 → 终止启动，不降级。
    if (installSeccompFilter(err, want_seccomp_notif,
                             seccomp_notify_fd) != 0)
        return -1;
    result.seccomp = true;

    //   第 4 道：Landlock（S04 / Y03）
    //   可写：data/{id}/；只读+可执行：plugins/{id}/{id}.so。
    //   不可用 → chroot；两者皆不可用 → 拒绝启动。
    //   降级不许静默（Y07）：WARN 落 stderr → LogCollector 汇聚。
    //   chroot_pre=true 时 chroot 已在 setuid 前应用（Landlock 探测
    //   即失败的场景），此处直接视为 Y03 中间档达成。
    if (chroot_pre) {
        result.chroot = true;
    } else {
        std::string ll_note;
        LandlockStatus ls = applyLandlock(cfg.data_dir, cfg.so_path, ll_note);
        if (ls != LandlockStatus::kApplied) {
            std::string chroot_note;
            if (!tryChrootFallback(chroot_note)) {
                std::fprintf(stderr,
                             "[sandbox:%s] WARN landlock %s (%s); chroot %s; "
                             "startup refused (no filesystem isolation)\n",
                             cfg.plugin_id.c_str(),
                             ls == LandlockStatus::kUnsupported ? "unsupported"
                                                                : "failed",
                             ll_note.c_str(), chroot_note.c_str());
                std::fflush(stderr);
                err = "filesystem isolation failed: " + ll_note + "; " + chroot_note;
                return -1;
            } else {
                result.chroot = true;
                std::fprintf(stderr,
                             "[sandbox:%s] WARN landlock %s (%s); chroot %s\n",
                             cfg.plugin_id.c_str(),
                             ls == LandlockStatus::kUnsupported ? "unsupported"
                                                                : "failed",
                             ll_note.c_str(), chroot_note.c_str());
                std::fflush(stderr);
            }
        } else {
            result.landlock = true;
        }
    }

    //   第 5 道：rlimit（S05）
    if (applyRlimitStage(cfg, err) != 0) return -1;
    result.rlimit = true;
    result.tier = result.landlock ? 4 : 2; // chroot is conservatively read-only
    if (actual) *actual = result;

    //   第 6 步：db 握手 —— 必须放在 seccomp 之后，否则沙箱自己的
    //   connect() 会被自己的 BPF 打死（READMEv1.2 术语对齐处的硬要求）。
    // TODO(从库阶段/契约 A04,Z12-Z16)：从库连接池注入 + 握手
    //   （current_database()=='ruoyi_plugin' 校验，Z31）。
    return 0;
}

}  // namespace isolation
