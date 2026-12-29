// ============================================================================
// landlock.cc — 沙箱 Landlock ABI 文件系统隔离（契约 S04 / Y03）
//
// A04 顺序第 4 道：setuid → seccomp → Landlock → rlimit。
// 本文件的 syscall（444-446）已在 seccomp 白名单中放行。
//
// S04 规则：
//   可写：data/{plugin_id}/          —— 授予全部已处理 fs 权利
//   只读+可执行：plugins/{id}/{id}.so —— READ_FILE | EXECUTE
//   其余一律拒绝（handled_access_fs 之外的对象默认全拒）
//
// 降级链（Y03）：Landlock 不可用 → chroot → 两者皆不可用 → Tier ≤ 2。
// chroot 必须在 setuid 前应用（CAP_SYS_CHROOT 在 S02 被清空）——
// 由 applyPostExecIsolation 探测 landlock ABI 失败时前置执行；
// rootfs 由 scripts/make_chroot_rootfs.sh 按宿主绝对路径镜像生成，
// 路径 env（RUOYI_SB_CHROOT_ROOT）指定。
// 任何降级必须 WARN（Y07），由调用方落 stderr → LogCollector。
// ============================================================================
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "isolation.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

// Landlock syscall 号：内核 ≥5.13 起在所有主流架构为通用号 444-446。
// 旧 glibc 头文件可能没有 __NR_landlock_*，此处兜底定义。
#ifndef __NR_landlock_create_ruleset
#if defined(__x86_64__) || defined(__aarch64__) || defined(__riscv) || \
    defined(__loongarch__)
#define __NR_landlock_create_ruleset 444
#define __NR_landlock_add_rule 445
#define __NR_landlock_restrict_self 446
#endif
#endif

namespace isolation {
namespace {

#ifdef __NR_landlock_create_ruleset

constexpr uint64_t kLandlockCreateRulesetVersion = 1ULL << 0;
constexpr uint64_t kLandlockRulePathBeneath = 1;

// fs 权利位（ABI v1 起稳定；v2 增 REFER/TRUNCATE，v3 增 IOCTL_DEV）
constexpr uint64_t kFsExecute = 1ULL << 0;
constexpr uint64_t kFsWriteFile = 1ULL << 1;
constexpr uint64_t kFsReadFile = 1ULL << 2;
constexpr uint64_t kFsReadDir = 1ULL << 3;
constexpr uint64_t kFsRemoveDir = 1ULL << 4;
constexpr uint64_t kFsRemoveFile = 1ULL << 5;
constexpr uint64_t kFsMakeChar = 1ULL << 6;
constexpr uint64_t kFsMakeDir = 1ULL << 7;
constexpr uint64_t kFsMakeReg = 1ULL << 8;
constexpr uint64_t kFsMakeSock = 1ULL << 9;
constexpr uint64_t kFsMakeFifo = 1ULL << 10;
constexpr uint64_t kFsMakeBlock = 1ULL << 11;
constexpr uint64_t kFsMakeSym = 1ULL << 12;
constexpr uint64_t kFsRefer = 1ULL << 13;      // ABI v2
constexpr uint64_t kFsTruncate = 1ULL << 14;   // ABI v3
constexpr uint64_t kFsIoctlDev = 1ULL << 15;   // ABI v5

struct landlock_ruleset_attr_local {
    uint64_t handled_access_fs;
    uint64_t handled_access_net;  // ABI v2+；置 0 = 不限制网络（S04 只管 fs）
};

struct landlock_path_beneath_attr_local {
    uint64_t allowed_access;
    int32_t parent_fd;
};

// 按探测到的 ABI 版本返回 fs 掩码：只处理该版本已定义的位，
// 向更高版本内核传子集是合法的（未处理的较新权利保持放行，
// 记为已知残余风险，由版本掩码注释标注）。
uint64_t fsMaskForAbi(int abi) {
    uint64_t mask = kFsExecute | kFsWriteFile | kFsReadFile | kFsReadDir |
                    kFsRemoveDir | kFsRemoveFile | kFsMakeChar | kFsMakeDir |
                    kFsMakeReg | kFsMakeSock | kFsMakeFifo | kFsMakeBlock |
                    kFsMakeSym;
    if (abi >= 2) mask |= kFsRefer;
    if (abi >= 3) mask |= kFsTruncate;
    if (abi >= 5) mask |= kFsIoctlDev;
    return mask;
}

#endif  // __NR_landlock_create_ruleset

}  // namespace

int probeLandlockAbi() {
#ifdef __NR_landlock_create_ruleset
    errno = 0;
    long abi = ::syscall(__NR_landlock_create_ruleset, nullptr, 0,
                         kLandlockCreateRulesetVersion);
    return abi > 0 ? static_cast<int>(abi) : -1;
#else
    return -1;
#endif
}

LandlockStatus applyLandlock(const std::string& data_dir,
                             const std::string& so_path,
                             std::string& note) {
#ifndef __NR_landlock_create_ruleset
    note = "landlock syscalls not available on this arch";
    return LandlockStatus::kUnsupported;
#else
    if (data_dir.empty() || so_path.empty()) {
        note = "data_dir/so_path not configured (standalone mode?)";
        return LandlockStatus::kUnsupported;
    }

    // 1) 探测 ABI 版本（size=0 + VERSION flag，不安装任何规则）
    errno = 0;
    long abi = ::syscall(__NR_landlock_create_ruleset, nullptr, 0,
                         kLandlockCreateRulesetVersion);
    if (abi <= 0) {
        note = std::string("landlock_create_ruleset(VERSION): ") +
               std::strerror(errno == 0 ? ENOSYS : errno);
        return LandlockStatus::kUnsupported;
    }

    // 2) 建 ruleset。ABI v1 内核只认 8 字节 attr（无 net 字段）。
    const uint64_t fs_mask = fsMaskForAbi(static_cast<int>(abi));
    landlock_ruleset_attr_local attr;
    attr.handled_access_fs = fs_mask;
    attr.handled_access_net = 0;  // S04 只约束 fs；网络由 S01 netns 收敛
    const size_t attr_size = (abi >= 2) ? sizeof(attr) : sizeof(uint64_t);
    int rsfd = static_cast<int>(::syscall(__NR_landlock_create_ruleset,
                                          &attr, attr_size, 0));
    if (rsfd < 0) {
        note = std::string("landlock_create_ruleset: ") + std::strerror(errno);
        return LandlockStatus::kUnsupported;
    }

    auto addPathRule = [&](const std::string& path, uint64_t allow,
                           const char* what) -> bool {
        int pfd = ::open(path.c_str(), O_PATH | O_CLOEXEC);
        if (pfd < 0) {
            note = std::string("open ") + what + " " + path + ": " +
                   std::strerror(errno);
            return false;
        }
        landlock_path_beneath_attr_local rule;
        rule.allowed_access = allow;
        rule.parent_fd = pfd;
        long rc = ::syscall(__NR_landlock_add_rule, rsfd,
                            kLandlockRulePathBeneath, &rule, 0);
        ::close(pfd);
        if (rc != 0) {
            note = std::string("landlock_add_rule ") + what + " " + path +
                   ": " + std::strerror(errno);
            return false;
        }
        return true;
    };

    bool ok = true;
    // S04：data/{id}/ 全量可写（fs_mask 覆盖读/写/删/建/执行全部已处理权利）
    ok = addPathRule(data_dir, fs_mask, "data_dir") && ok;
    // S04：插件 .so 只读+可执行（dlopen 需要 READ_FILE|EXECUTE）
    ok = addPathRule(so_path, kFsReadFile | kFsExecute, "so_path") && ok;
    // Loader reads the validated manifest after isolation. Grant only this file,
    // not the plugin directory (which may contain unrelated deployment assets).
    const auto slash = so_path.find_last_of('/');
    const std::string manifest = (slash == std::string::npos ? "." : so_path.substr(0, slash)) +
                                 "/manifest.json";
    ok = addPathRule(manifest, kFsReadFile, "manifest") && ok;

    if (!ok) {
        ::close(rsfd);
        return LandlockStatus::kFailed;
    }
    if (::syscall(__NR_landlock_restrict_self, rsfd, 0) != 0) {
        note = std::string("landlock_restrict_self: ") + std::strerror(errno);
        ::close(rsfd);
        return LandlockStatus::kFailed;
    }
    ::close(rsfd);
    note = "applied (landlock ABI v" + std::to_string(abi) + ")";
    return LandlockStatus::kApplied;
#endif
}

bool tryChrootFallback(std::string& note) {
    // Y03 降级链第二环。gen2 已 setuid + capset 清空，正常情况下必然
    // EPERM —— 只有运维显式准备 rootfs 且进程仍持 CAP_SYS_CHROOT
    // （理论上不应发生）才会成功。保留该路径是为了契约可追溯。
    const char* env = std::getenv("RUOYI_SB_CHROOT_ROOT");
    if (env == nullptr || env[0] == '\0') {
        note = "chroot: RUOYI_SB_CHROOT_ROOT not set";
        return false;
    }
    std::string r = env;
    if (::geteuid() != 0) {
        note = "chroot: not privileged (post-setuid), rootfs=" + r;
        return false;
    }
    if (::chroot(r.c_str()) != 0 || ::chdir("/") != 0) {
        note = std::string("chroot ") + r + ": " + std::strerror(errno);
        return false;
    }
    note = "chroot applied, root=" + r;
    return true;
}

}  // namespace isolation
