// ============================================================================
// seccomp.cc — 沙箱 seccomp BPF 白名单（契约 S03 / X01-X05）
//
// A04 顺序第 3 道：setuid → seccomp → Landlock → rlimit。
// 因此本过滤器必须放行 Landlock 三个 syscall（444-446）与 setrlimit(160) ——
// 它们在本闸门之后才执行。X05：加载失败 → 终止启动，不降级。
//
// 分层（S03）：
//   第一层  白名单外 syscall → SECCOMP_RET_KILL_PROCESS（X02）
//   第二层  敏感调用 socket/bind/connect → SECCOMP_RET_LOG（X03 审计）
//   clone  仅放行"类 fork" flags；线程/命名空间/ptrace 类 → KILL
//
// X04 connect 目标校验（∈ 从库 IP:5432）：
//   want_notif 时 connect(42) → SECCOMP_RET_USER_NOTIF +
//   SECCOMP_FILTER_FLAG_NEW_LISTENER 拿到 notify fd，
//   由 sandbox.cc 经 fd3 SCM_RIGHTS 移交宿主 ConnectProxy
//   （supervisor/connect_proxy.cc）逐条读 sockaddr 应答；
//   内核 <5.0 或 standalone（无 fd3）退化 SECCOMP_RET_LOG，
//   由 S01 新 netns（仅 lo）网络层兜底。
// ============================================================================
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "isolation.h"

#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sched.h>
#include <stddef.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <vector>

#ifndef SYS_seccomp
#define SYS_seccomp 317
#endif
#ifndef SECCOMP_SET_MODE_FILTER
#define SECCOMP_SET_MODE_FILTER 1
#endif
#ifndef SECCOMP_RET_USER_NOTIF
#define SECCOMP_RET_USER_NOTIF 0x7fc00000U
#endif
#ifndef SECCOMP_FILTER_FLAG_NEW_LISTENER
#define SECCOMP_FILTER_FLAG_NEW_LISTENER (1UL << 0)
#endif

namespace isolation {
namespace {

// ---- syscall 号（x86_64）---------------------------------------------------
// 契约 X01 基线 35 项 + 沙箱自身运行必需项 + glibc 等价物。
// 基线外补充原则：只收无特权语义的调用；fs 面由 Landlock(S04) 收敛，
// 网络面由 S01 新 netns 收敛，特权面一律不在表内。
//
// 刻意排除（命中即 KILL）：execve/execveat、fork/vfork/clone3、wait4、
// kill/tgkill、ptrace、mount/umount/pivot_root、setns/unshare、
// setuid/setgid/setgroups/capset、seccomp、bpf、perf_event_open、
// io_uring_*、userfaultfd、kexec_*、*_module、mq_*、xattr、keyctl、
// process_vm_*、pidfd_getfd、settimeofday/clock_settime。

// X01 白名单基线（按契约枚举映射到 x86_64 号）
constexpr int kBaseline[] = {
    0,    // read
    1,    // write
    2,    // open
    3,    // close
    4,    // stat
    5,    // fstat
    6,    // lstat
    9,    // mmap
    10,   // mprotect
    11,   // munmap
    12,   // brk
    13,   // rt_sigaction
    14,   // rt_sigprocmask
    15,   // rt_sigreturn（信号处理返回必需，X01 漏列）
    24,   // sched_yield
    35,   // nanosleep
    39,   // getpid
    46,   // sendmsg
    47,   // recvmsg
    51,   // getsockname
    54,   // setsockopt
    55,   // getsockopt
    96,   // gettimeofday
    157,  // prctl
    158,  // arch_prctl
    186,  // gettid
    201,  // time
    202,  // futex
    228,  // clock_gettime
    231,  // exit_group
    232,  // epoll_wait
    233,  // epoll_ctl
    273,  // set_robust_list
    288,  // accept4
    291,  // epoll_create1
    // clone(56) 单独处理（flags 校验），见下方 kCloneNr
};

// X03 敏感调用 → SECCOMP_RET_LOG（允许 + 内核审计）
// socket/bind 必须放行：插件后续从库连接（Z12-Z16）与本沙箱服务都要用它。
// connect 不在此列 —— X04 由 USER_NOTIF 强校验（见 kConnectNr 处理）。
constexpr int kSensitive[] = {
    41,   // socket
    49,   // bind
};

// 基线外补充：沙箱/插件实际运行必需的无特权调用。
// （glibc 等价物：open→openat、stat→newfstatat/statx、send→sendto 等；
//   文件管理原语由 Landlock 限定在 data/{id}/ 内）
constexpr int kExtra[] = {
    7,    // poll（兼容路径；主循环用 epoll）
    8,    // lseek
    16,   // ioctl（libc/termios 探测路径必需）
    17,   // pread64
    18,   // pwrite64
    19,   // readv
    20,   // writev
    22,   // pipe
    23,   // select
    25,   // mremap
    26,   // msync
    27,   // mincore
    28,   // madvise（malloc_trim 路径）
    32,   // dup
    33,   // dup2
    40,   // sendfile
    44,   // sendto（glibc send 等价物）
    45,   // recvfrom（glibc recv 等价物）
    48,   // shutdown
    52,   // getpeername
    53,   // socketpair
    60,   // exit
    63,   // uname
    72,   // fcntl
    78,   // getdents
    79,   // getcwd
    80,   // chdir
    81,   // fchdir
    82,   // rename
    83,   // mkdir
    85,   // creat（旧接口，openat 覆盖但无害）
    87,   // unlink
    89,   // readlink
    90,   // chmod
    91,   // fchmod
    97,   // getrlimit
    98,   // getrusage
    99,   // sysinfo
    102,  // getuid
    104,  // getgid
    107,  // geteuid
    108,  // getegid
    115,  // getgroups
    118,  // getresuid
    120,  // getresgid
    125,  // capget（只读查询，无害）
    127,  // rt_sigpending
    128,  // rt_sigtimedwait
    129,  // rt_sigqueueinfo
    130,  // rt_sigsuspend
    131,  // sigaltstack
    137,  // statfs
    138,  // fstatfs
    140,  // setpriority —— F02 nice+5 在 rlimit 阶段（seccomp 之后）执行
    141,  // getpriority（配套只读）
    160,  // setrlimit —— A04 第 5 道闸门在 seccomp 之后执行，必须放行
    187,  // readahead
    204,  // sched_getaffinity
    213,  // epoll_create（旧接口兼容）
    217,  // getdents64（glibc readdir 等价物；78 是已废弃的 getdents）
    218,  // set_tid_address
    219,  // restart_syscall
    221,  // fadvise64
    222,  // timer_create
    223,  // timer_settime
    224,  // timer_gettime
    225,  // timer_getoverrun
    226,  // timer_delete
    229,  // clock_getres
    230,  // clock_nanosleep
    257,  // openat（glibc open 等价物，必需）
    258,  // mkdirat
    262,  // newfstatat（glibc stat 等价物，必需）
    263,  // unlinkat
    264,  // renameat
    265,  // linkat
    266,  // symlinkat
    267,  // fchmodat
    269,  // faccessat
    270,  // pselect6
    271,  // ppoll
    274,  // get_robust_list
    275,  // splice
    276,  // tee
    277,  // sync_file_range
    278,  // vmsplice
    280,  // utimensat
    281,  // epoll_pwait（glibc epoll_wait 等价物，必需）
    282,  // signalfd
    283,  // timerfd_create
    284,  // eventfd
    285,  // fallocate
    286,  // timerfd_settime
    287,  // timerfd_gettime
    289,  // signalfd4
    290,  // eventfd2
    292,  // dup3
    293,  // pipe2
    302,  // prlimit64（glibc prlimit 等价物，只读/自限额无害）
    294,  // inotify_init1
    295,  // inotify_add_watch
    296,  // inotify_rm_watch
    316,  // renameat2
    318,  // getrandom（插件熵源，安全）
    319,  // memfd_create（匿名内存文件；execve 已 KILL，无提权面）
    324,  // membarrier
    326,  // copy_file_range
    327,  // preadv2
    328,  // pwritev2
    332,  // statx（新内核 stat 路径，必需）
    334,  // rseq（glibc 注册路径保险）
    437,  // openat2（新 glibc 路径）
    439,  // faccessat2
    441,  // epoll_pwait2
    444,  // landlock_create_ruleset —— A04 第 4 道在本闸门之后，必须放行
    445,  // landlock_add_rule
    446,  // landlock_restrict_self
    449,  // futex_waitv
};

constexpr int kCloneNr = 56;
constexpr int kConnectNr = 42;  // x86_64 connect(2)

// clone flags 黑名单：含任一即 KILL。
// 只放行"类 fork"（退出信号 + SETTID/CLEARTID 等惰性位）；
// 线程/共享状态/命名空间/ptrace 类一律拒绝（配合 W01 与 RLIMIT_NPROC=0）。
constexpr uint32_t kCloneBadMask =
    CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND | CLONE_PIDFD |
    CLONE_PTRACE | CLONE_VFORK | CLONE_PARENT | CLONE_THREAD | CLONE_SYSVSEM |
    CLONE_UNTRACED | CLONE_DETACHED | CLONE_NEWNS | CLONE_NEWCGROUP |
    CLONE_NEWUTS | CLONE_NEWIPC | CLONE_NEWUSER | CLONE_NEWPID | CLONE_NEWNET |
    CLONE_IO;

int installSeccompX86_64(bool want_notif, int* notify_fd,
                         std::string& err) {
    std::vector<struct sock_filter> f;
    f.reserve(256);

    // arch 校验：只放行 x86_64 本机 ABI；x32（nr 高位）自然落到默认 KILL
    f.push_back(BPF_STMT(BPF_LD | BPF_W | BPF_ABS,
                         static_cast<uint32_t>(offsetof(struct seccomp_data, arch))));
    const size_t archJmp = f.size();
    f.push_back(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_X86_64, 0, 0));

    f.push_back(BPF_STMT(BPF_LD | BPF_W | BPF_ABS,
                         static_cast<uint32_t>(offsetof(struct seccomp_data, nr))));

    // 白名单 → ALLOW；敏感 → LOG。jt 偏移在末尾统一回填。
    std::vector<size_t> allowJmps;
    std::vector<size_t> logJmps;
    allowJmps.reserve((sizeof(kBaseline) + sizeof(kExtra)) /
                      sizeof(kBaseline[0]));
    logJmps.reserve(sizeof(kSensitive) / sizeof(kSensitive[0]));

    for (int nr : kBaseline) {
        allowJmps.push_back(f.size());
        f.push_back(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K,
                             static_cast<uint32_t>(nr), 0, 0));
    }
    for (int nr : kExtra) {  // 基线外补充项同样 → ALLOW
        allowJmps.push_back(f.size());
        f.push_back(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K,
                             static_cast<uint32_t>(nr), 0, 0));
    }
    for (int nr : kSensitive) {
        logJmps.push_back(f.size());
        f.push_back(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K,
                             static_cast<uint32_t>(nr), 0, 0));
    }

    // X04：connect(42) → SECCOMP_RET_USER_NOTIF（want_notif 时），
    // 由宿主 ConnectProxy 读 sockaddr 应答；否则退化为 LOG（netns 兜底）。
    size_t connectJmp = 0;
    if (want_notif) {
        connectJmp = f.size();
        f.push_back(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K,
                             static_cast<uint32_t>(kConnectNr), 0, 0));
    }

    // clone(56)：flags 含黑名单位 → KILL，否则 → ALLOW
    // JEQ clone: jt=0 落入检查块，jf=3 跳过检查块（LD/AND/JEQ 三条）
    f.push_back(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K,
                         static_cast<uint32_t>(kCloneNr), 0, 3));
    f.push_back(BPF_STMT(BPF_LD | BPF_W | BPF_ABS,
                         static_cast<uint32_t>(offsetof(struct seccomp_data, args[0]))));
    f.push_back(BPF_STMT(BPF_ALU | BPF_AND | BPF_K, kCloneBadMask));
    const size_t cloneJeq = f.size();
    f.push_back(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0, 0, 0));

    // 返回动作（顺序即下标，回填跳转用）
    const size_t killIdx = f.size();
    f.push_back(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS));
    const size_t logIdx = f.size();
    f.push_back(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_LOG));
    const size_t allowIdx = f.size();
    f.push_back(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW));
    size_t notifIdx = 0;
    if (want_notif) {
        notifIdx = f.size();
        f.push_back(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_USER_NOTIF));
    }

    auto patchJt = [&](size_t idx, size_t target) {
        // jt = 距下一条指令的偏移；u8 上限 255，当前程序 ~120 条安全
        f[idx].jt = static_cast<uint8_t>(target - idx - 1);
        f[idx].jf = 0;
    };
    auto patchJf = [&](size_t idx, size_t target) {
        f[idx].jf = static_cast<uint8_t>(target - idx - 1);
        f[idx].jt = 0;
    };

    patchJf(archJmp, killIdx);                    // arch != x86_64 → KILL
    for (size_t i : allowJmps) patchJt(i, allowIdx);
    for (size_t i : logJmps) patchJt(i, logIdx);
    if (want_notif) patchJt(connectJmp, notifIdx);  // connect → USER_NOTIF
    patchJt(cloneJeq, allowIdx);                  // flags 干净 → ALLOW
    f[cloneJeq].jf = static_cast<uint8_t>(killIdx - cloneJeq - 1);  // 含黑名单 → KILL

    struct sock_fprog prog;
    prog.len = static_cast<unsigned short>(f.size());
    prog.filter = f.data();

    // X05：NO_NEW_PRIVS 已在 setuid 阶段置位（S02），此处兜底再确保一次
    if (::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) {
        err = std::string("prctl(NO_NEW_PRIVS): ") + std::strerror(errno);
        return -1;
    }
    // X04：want_notif → SECCOMP_FILTER_FLAG_NEW_LISTENER，
    // seccomp() 返回 notify fd（≥0）；内核 <5.0 时返回 -1/EINVAL，
    // 调用方回退 LOG 语义（netns 仍兜底）。
    unsigned int flags = want_notif ? 1u /*SECCOMP_FILTER_FLAG_NEW_LISTENER*/
                                    : 0u;
    long rc = ::syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, flags, &prog);
    if (rc < 0) {
        if (want_notif && errno == EINVAL) {
            // 老内核不支持 NEW_LISTENER：用 LOG 版重建（connect 退化）
            err.clear();
            return installSeccompX86_64(false, notify_fd, err);
        }
        err = std::string("seccomp(SECCOMP_SET_MODE_FILTER): ") +
              std::strerror(errno);
        return -1;
    }
    if (notify_fd != nullptr) *notify_fd = static_cast<int>(rc);
    return 0;
}

}  // namespace

int installSeccompFilter(std::string& err, bool want_notif, int* notify_fd) {
#if defined(__x86_64__)
    return installSeccompX86_64(want_notif, notify_fd, err);
#else
    // X05 fail-closed：非 x86_64 暂无号表，宁可拒绝也不放行未审计的过滤
    err = "seccomp: unsupported arch (only x86_64 implemented)";
    return -1;
#endif
}

}  // namespace isolation
