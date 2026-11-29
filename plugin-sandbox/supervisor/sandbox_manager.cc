// ============================================================================
// sandbox_manager.cc — 宿主侧沙箱管理器实现
// ============================================================================
#ifndef _GNU_SOURCE
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#endif

#include "sandbox_manager.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <linux/seccomp.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <spawn.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <dirent.h>
#include <cerrno>
#include <chrono>                                                 
#include <cstdio>
#include <cstring>
#include <functional>
#include <cmath>
#include <limits>

#include "../common/ryerr.h"
#include "../common/rylog.h"
#include "audit_log.h"
#include "db_proxy.h"
#include "cache_proxy.h"
#include "connect_proxy.h"
#include "install_gate.h"
#include "metrics.h"
#include "log_collector.h"
#include "token.h"

extern char** environ;

namespace supervisor {

namespace {

bool validReloadReason(const std::string& reason) {
    return reason.size() <= 512 && reason.find_first_of("\r\n") == std::string::npos &&
           reason.find('\0') == std::string::npos;
}

bool validOperationId(const std::string& id) {
    if (id.empty() || id.size() > 64) return false;
    for (unsigned char c : id)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
              (c >= 'A' && c <= 'F'))) return false;
    return true;
}

// 调用方持 mu_。单次非阻塞发送，不在锁内等待或重试；短写不能续发其他命令。
bool sendControl(SandboxRec& r, const std::string& command) {
    ssize_t n = ::send(r.ctl_fd, command.data(), command.size(),
                       MSG_NOSIGNAL | MSG_DONTWAIT);
    if (n == static_cast<ssize_t>(command.size())) return true;
    // EAGAIN/EINTR 且未发送字节可保留通道；其余错误/短写使结果不确定。
    if (n >= 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
        ::close(r.ctl_fd);
        r.ctl_fd = -1;
        r.env_buf.clear();
    }
    return false;
}

long long nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

// /proc/<pid>/status 的 VmRSS(kB)；读不到返回 -1
long procVmRssKb(pid_t pid) {
    char path[64];
    std::snprintf(path, sizeof(path), "/proc/%d/status", (int)pid);
    FILE* f = std::fopen(path, "r");
    if (!f) return -1;
    char line[256];
    long kb = -1;
    while (std::fgets(line, sizeof(line), f)) {
        if (std::strncmp(line, "VmRSS:", 6) == 0) {
            kb = std::strtol(line + 6, nullptr, 10);
            break;
        }
    }
    std::fclose(f);
    return kb;
}

// gen1 的直接子进程（gen2 沙箱本体，真正的工作负载）
pid_t firstChildPid(pid_t pid) {
    char path[80];
    std::snprintf(path, sizeof(path), "/proc/%d/task/%d/children", (int)pid,
                  (int)pid);
    FILE* f = std::fopen(path, "r");
    if (!f) return -1;
    pid_t c = -1;
    if (std::fscanf(f, "%d", &c) != 1) c = -1;
    std::fclose(f);
    return c;
}

// .so 内容指纹（FNV-1a 64）：热更"是否真换版"的轻量证据，
// 非密码学用途——完整性由 manifest.sig/安装门禁负责
std::string fileFingerprint(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return "";
    uint64_t h = 1469598103934665603ULL;
    char buf[65536];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) {
        for (size_t i = 0; i < n; ++i) { h ^= (unsigned char)buf[i]; h *= 1099511628211ULL; }
    }
    bool failed = std::ferror(f) != 0;
    if (std::fclose(f) != 0) failed = true;
    if (failed) return "";
    char b[17];
    std::snprintf(b, sizeof(b), "%016llx", (unsigned long long)h);
    return b;
}

// /proc/<pid>/stat 的 utime+stime(jiffies)；读不到返回 -1
long procCpuJiffies(pid_t pid) {
    char path[64];
    std::snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);
    FILE* f = std::fopen(path, "r");
    if (!f) return -1;
    // comm 字段可能含空格/括号，取最后一个 ')' 之后的字段
    char buf[4096];
    size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
    std::fclose(f);
    if (n == 0) return -1;
    buf[n] = '\0';
    char* rp = std::strrchr(buf, ')');
    if (!rp) return -1;
    // ')' 之后：state(3) ppid(4) ... utime=14 stime=15 → 从 state 起第 12、13 个数
    long vals[20] = {0};
    int cnt = 0;
    char* p = rp + 1;
    while (*p && cnt < 20) {
        while (*p == ' ') ++p;
        if (*p < '0' || *p > '9') { ++p; continue; }
        vals[cnt++] = std::strtol(p, &p, 10);
    }
    // ')' 之后 token 序列（state 是字符被跳过）：
    // ppid vals[0] … majflt vals[8] cmajflt vals[9] utime vals[10] stime vals[11]
    if (cnt < 12) return -1;
    return vals[10] + vals[11];
}

// /proc/<pid>/status 的 Threads: 值；读不到返回 -1
long procThreads(pid_t pid) {
    char path[64];
    std::snprintf(path, sizeof(path), "/proc/%d/status", (int)pid);
    FILE* f = std::fopen(path, "r");
    if (!f) return -1;
    char line[256];
    long t = -1;
    while (std::fgets(line, sizeof(line), f)) {
        if (std::strncmp(line, "Threads:", 8) == 0) {
            t = std::strtol(line + 8, nullptr, 10);
            break;
        }
    }
    std::fclose(f);
    return t;
}

// /proc/<pid>/fd 条目数（近似 fd 占用）；读不到返回 -1
long procFdCount(pid_t pid) {
    char path[64];
    std::snprintf(path, sizeof(path), "/proc/%d/fd", (int)pid);
    DIR* d = ::opendir(path);
    if (!d) return -1;
    long n = 0;
    while (::readdir(d) != nullptr) ++n;
    ::closedir(d);
    return n > 2 ? n - 2 : 0;  // 扣掉 . ..
}

// cgroup v2 文件写入（best-effort，失败静默由调用方记日志）
bool cgroupWrite(const std::string& dir, const char* file,
                 const std::string& val) {
    std::string p = dir + "/" + file;
    FILE* f = std::fopen(p.c_str(), "w");
    if (!f) return false;
    bool ok = std::fwrite(val.data(), 1, val.size(), f) == val.size();
    std::fclose(f);
    return ok;
}

std::string selfExePath() {
    char buf[4096];
    ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) return "";
    buf[n] = '\0';
    return buf;
}

// S02：按 plugin_id 散列到 ruoyi-p0/p1/p2
std::string hashUser(const std::string& plugin_id) {
    size_t h = std::hash<std::string>{}(plugin_id);
    return "ruoyi-p" + std::to_string(h % 3);
}

void hostLog(const std::string& msg) {
    std::fprintf(stderr, "[host] %s\n", msg.c_str());
    std::fflush(stderr);
}

// §4 ruoyi-ctl 带外通道前向声明（定义在下方）
extern std::string g_ctl_root;
void writeCtlState(const std::string& data_root, const SandboxRec& r);

// V02：状态转换审计行（stderr → LogCollector + J05 审计文件双写）
void auditTransition(const SandboxRec& r, SbState to) {
    hostLog("state_transition plugin=" + r.id + " gen=" +
            std::to_string(r.gen) + " to=" + stateName(to));
    auditStateTransition(r.id, r.gen, stateName(r.state), stateName(to));
    writeCtlState(g_ctl_root, r);  // 带外状态文件随迁移刷新
}

int countActive(const std::vector<SandboxRec>& recs) {
    int n = 0;
    for (const auto& r : recs)
        if (r.state == SbState::Running) ++n;
    return n;
}

// 文件级 data_root（auditTransition 是静态函数，借此拿到落盘目录）
std::string g_ctl_root;

// §4 ruoyi-ctl 带外通道：状态文件 data_root/ctl/{id}.json
// ruoyi-ctl 只读此文件 + 发信号，不走 HTTP（网页禁硬重启 W11）
void writeCtlState(const std::string& data_root, const SandboxRec& r) {
    std::string dir = data_root + "/ctl";
    ::mkdir(dir.c_str(), 0755);
    std::string path = dir + "/" + r.id + ".json";
    std::string tmp = path + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "w");
    if (f == nullptr) return;
    std::fprintf(f,
        "{\"id\":\"%s\",\"gen\":%ld,\"pid\":%d,\"port\":%d,"
        "\"state\":\"%s\",\"crashes\":%d,\"visible\":%s,\"inflight\":%d}\n",
        r.id.c_str(), r.gen, static_cast<int>(r.pid), r.port,
        stateName(r.state), r.crashes, r.visible ? "true" : "false",
        r.inflight);
    std::fclose(f);
    ::rename(tmp.c_str(), path.c_str());  // 原子落位
}

SandboxRec* findRec(std::vector<SandboxRec>& recs, const std::string& id) {
    for (auto& r : recs) {
        if (r.id == id) return &r;
    }
    return nullptr;
}

}  // namespace

const char* stateName(SbState s) {
    switch (s) {
        case SbState::Absent: return "Absent";
        case SbState::Staged: return "Staged";
        case SbState::Starting: return "Starting";
        case SbState::Running: return "Running";
        case SbState::Draining: return "Draining";
        case SbState::Stopped: return "Stopped";
        case SbState::Backoff: return "Backoff";
        case SbState::Failed: return "Failed";
    }
    return "Absent";
}

SandboxManager::SandboxManager(std::string sandbox_secret, std::string data_root,
                               LogCollector& collector)
    : secret_(std::move(sandbox_secret)),
      data_root_(std::move(data_root)),
      collector_(collector) {
    g_ctl_root = data_root_;  // §4 ruoyi-ctl 状态文件目录
}

SandboxManager::~SandboxManager() {
    stopReaper();
    shutdownAll();
}

bool SandboxManager::spawnPlugin(const PluginSpec& spec, std::string& err) {
    return spawnPluginImpl(spec, err, false);
}

bool SandboxManager::spawnPluginImpl(const PluginSpec& spec, std::string& err,
                                     bool automatic) {
    std::lock_guard<std::mutex> lk(mu_);
    SandboxRec* existing = findRec(recs_, spec.id);
    if (automatic) {
        // reaper 专用入口：重新验证收集到期记录后可能改变的状态。
        if (existing == nullptr || existing->state != SbState::Backoff ||
            existing->shutting_down || stopping_ || existing->so != spec.so) {
            err = "automatic restart no longer eligible: " + spec.id;
            return false;
        }
    } else if (existing != nullptr) {
        if (!existing->visible) {
            err = "plugin uninstalled; explicit reinstall required: " + spec.id;
            return false;
        }
        if (existing->state == SbState::Failed ||
            existing->state == SbState::Draining ||
            existing->state == SbState::Backoff) {
            err = "explicit start refused in " +
                  std::string(stateName(existing->state)) + ": " + spec.id;
            return false;
        }
        if (existing->state == SbState::Running ||
            existing->state == SbState::Starting) {
            if (existing->so == spec.so) return true;
            err = "active package differs; drain and rescan/rebuild required: " + spec.id;
            return false;
        }
    }
    // 旧进程未回收或旧请求租约未释放时，不覆盖记录、不推进代际。
    if (existing != nullptr && (existing->pid > 0 || existing->inflight != 0)) {
        err = "previous generation still has a process or request leases: " + spec.id;
        return false;
    }
    SandboxRec rec;
    if (!readPackageLocked(spec, rec, err)) return false;
    if (existing != nullptr) {
        if (existing->so != spec.so || existing->so_sha != rec.so_sha ||
            existing->manifest_sha != rec.manifest_sha) {
            err = "package changed; host rescan/rebuild required: " + spec.id;
            return false;
        }
        // 保留生命周期字段和代际，资源元数据来自本次门禁后的读取。
        existing->db_pool_size = rec.db_pool_size;
        existing->max_body_mb = rec.max_body_mb;
        existing->db_qps = rec.db_qps;
        existing->mem_limit_mb = rec.mem_limit_mb;
        existing->resources_json = std::move(rec.resources_json);
        bool ok = spawnLocked(*existing, err);
        metricSandboxSpawn(ok ? "ok" : "fail");
        metricSandboxActive(countActive(recs_));
        return ok;
    }
    recs_.push_back(std::move(rec));
    bool ok = spawnLocked(recs_.back(), err);
    metricSandboxSpawn(ok ? "ok" : "fail");
    metricSandboxActive(countActive(recs_));
    return ok;
}

bool SandboxManager::stagePackage(const PluginSpec& spec, const std::string& mode,
                                  std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    if (mode != "install" && mode != "update" && mode != "reinstall") {
        err = "invalid stage mode: " + mode;
        return false;
    }
    SandboxRec* existing = findRec(recs_, spec.id);
    if (existing != nullptr) {
        if (existing->pid > 0 || existing->inflight != 0) {
            err = "previous generation still has a process or request leases: " + spec.id;
            return false;
        }
        if (existing->state == SbState::Failed ||
            existing->state == SbState::Backoff ||
            existing->state == SbState::Running ||
            existing->state == SbState::Starting ||
            existing->state == SbState::Draining) {
            err = "package staging refused in " +
                  std::string(stateName(existing->state)) + ": " + spec.id;
            return false;
        }
    }
    bool eligible = mode == "install" ? existing == nullptr :
        existing != nullptr &&
        (mode == "update" ? existing->visible &&
            (existing->state == SbState::Stopped || existing->state == SbState::Staged) :
            !existing->visible && existing->state == SbState::Stopped);
    if (!eligible) {
        err = "package staging mode/state mismatch: " + mode + " " + spec.id;
        return false;
    }
    SandboxRec rec;
    if (!readPackageLocked(spec, rec, err)) return false;
    rec.state = SbState::Staged;
    rec.visible = true;
    if (existing != nullptr) {
        rec.gen = existing->gen;  // 下一次 spawn 才递增，绝不复用旧 token 世代。
        if (existing->ctl_fd >= 0) ::close(existing->ctl_fd);
        *existing = std::move(rec);  // 其余运行期字段全部恢复默认值。
    } else {
        recs_.push_back(std::move(rec));
    }
    err.clear();
    return true;
}

bool SandboxManager::readPackageLocked(const PluginSpec& spec, SandboxRec& rec,
                                       std::string& err) {
    // ---- G01-G05 安装门禁（暂存、停止记录和自动重启共用）----
    {
        std::vector<std::string> ids;
        for (const auto& r : recs_) ids.push_back(r.id);
        std::string gerr;
        std::vector<std::string> gwarns;
        GateResult g = checkInstallPackage(spec.so, secret_, ids, gerr, &gwarns);
        for (const auto& w : gwarns) {
            // §5.5 老包兼容推断 → WARN 黄条（管理页展示由前端消费 status）
            hostLog("WARN install_gate legacy-compat plugin=" + spec.id +
                    " " + w);
        }
        if (g == GateResult::kFail) {
            err = "install gate rejected: " + gerr;
            hostLog("install_gate FAIL plugin=" + spec.id + " " + gerr);
            return false;
        }
        if (g == GateResult::kNoManifest) {
            err = "install gate rejected: manifest.json required for " + spec.id;
            hostLog(err);
            return false;
        }
    }
    rec.id = spec.id;
    rec.so = spec.so;

    // Z12：manifest.resources.db_pool_size → 连接池大小（缺省 1，封顶 2）
    {
        std::string mpath = spec.so;
        size_t sl = mpath.find_last_of('/');
        mpath = (sl == std::string::npos ? "." : mpath.substr(0, sl)) +
                "/manifest.json";
        std::string mraw;
        if (FILE* f = std::fopen(mpath.c_str(), "rb")) {
            char buf[8192];
            size_t n;
            while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
                mraw.append(buf, n);
            bool failed = std::ferror(f) != 0;
            if (std::fclose(f) != 0) failed = true;
            if (failed) mraw.clear();
        }
        ryjson::Value mv;
        if (mraw.empty() || !ryjson::parse(mraw, mv) ||
            mv.find("id") == nullptr || mv.find("id")->getString() != spec.id) {
            err = "manifest unreadable or id mismatch; rescan/rebuild required: " + spec.id;
            return false;
        }
        rec.manifest_sha = fileFingerprint(mpath);
        if (!mraw.empty() && ryjson::parse(mraw, mv)) {
            if (auto* res = mv.find("resources"); res != nullptr) {
                rec.resources_json = ryjson::dump(*res);  // Z33 比对基准
                if (auto* p = res->find("db_pool_size")) {
                    rec.db_pool_size = p->getInt(1);
                    if (rec.db_pool_size < 0) rec.db_pool_size = 0;
                    if (rec.db_pool_size > 2) rec.db_pool_size = 2;
                }
                // C18：请求体上限（默认 8MB，hard 64MB）
                if (auto* p = res->find("max_body_mb")) {
                    rec.max_body_mb = p->getInt(8);
                    if (rec.max_body_mb < 1) rec.max_body_mb = 1;
                    if (rec.max_body_mb > 64) rec.max_body_mb = 64;
                }
                // FT-POOL-01：db qps 限流（resources.qps，0/缺省=不限）
                if (auto* p = res->find("qps")) {
                    rec.db_qps = p->getInt(0);
                    if (rec.db_qps < 0) rec.db_qps = 0;
                }
                // cgroup v2：memory_mb → memory.max/high 口径
                if (auto* p = res->find("memory_mb")) {
                    rec.mem_limit_mb = p->getInt(512);
                    if (rec.mem_limit_mb < 64) rec.mem_limit_mb = 64;
                    if (rec.mem_limit_mb > 4096) rec.mem_limit_mb = 4096;
                }
            }
        }
    }

    // 热更"是否真换版"证据（K1）：.so 指纹随代际记录
    rec.so_sha = fileFingerprint(spec.so);
    if (rec.so_sha.empty() || rec.manifest_sha.empty()) {
        err = "package fingerprint unavailable; rescan/rebuild required: " + spec.id;
        return false;
    }
    return true;
}

bool SandboxManager::spawnLocked(SandboxRec& rec, std::string& err) {
    if (rec.pid > 0 || rec.inflight != 0) {
        err = "previous generation not released: " + rec.id;
        return false;
    }
    // 数据目录（S04 的写路径；Landlock 阶段 4 才强制，目录先建好）
    std::string data_dir = data_root_ + "/" + rec.id;
    ::mkdir(data_dir.c_str(), 0755);
    struct passwd* pw = ::getpwnam(hashUser(rec.id).c_str());
    if (pw != nullptr) ::chown(data_dir.c_str(), pw->pw_uid, pw->pw_gid);

    rec.gen++;  // INV01：代际递增；旧代际 token 随 gen 校验作废（K05）
    rec.rss_stage = 0;  // C07：新代际重置内存三线状态
    rec.state = SbState::Starting;
    rec.port = 0;

    std::string exe = selfExePath();
    if (exe.empty()) {
        err = "readlink /proc/self/exe failed";
        rec.state = SbState::Backoff;
        rec.restart_at_ms = nowMs() + 1000;
        return false;
    }

    // P03：socketpair 用于 fd3 端口回传；两条管道用于 stdout/stderr 汇聚（P05）
    int sv[2] = {-1, -1};
    int outp[2] = {-1, -1};
    int errp[2] = {-1, -1};
    int dbp[2] = {-1, -1};   // Z12：从库代理通道（unix socketpair，跨 netns）
    int ccp[2] = {-1, -1};   // cache_*：宿主缓存代理通道（fd5）
    if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) != 0 ||
        ::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, dbp) != 0 ||
        ::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, ccp) != 0 ||
        ::pipe2(outp, O_CLOEXEC) != 0 || ::pipe2(errp, O_CLOEXEC) != 0) {
        err = std::string("socketpair/pipe2: ") + std::strerror(errno);
        for (int fd : {sv[0], sv[1], dbp[0], dbp[1], ccp[0], ccp[1],
                       outp[0], outp[1], errp[0], errp[1]})
            if (fd >= 0) ::close(fd);
        rec.state = SbState::Backoff;
        rec.restart_at_ms = nowMs() + 1000;
        return false;
    }

    // Move every channel endpoint above reserved child descriptors 0..5.
    // Otherwise dup2(...,3) followed by close(sv[0]==3) closes the new
    // handshake channel, or an earlier mapping destroys a later source.
    for (int* endpoint : {&sv[0], &sv[1], &outp[0], &outp[1],
                          &errp[0], &errp[1], &dbp[0], &dbp[1],
                          &ccp[0], &ccp[1]}) {
        if (*endpoint > 5) continue;
        int moved = ::fcntl(*endpoint, F_DUPFD_CLOEXEC, 10);
        if (moved < 0) {
            err = std::string("reserve channel descriptors: ") + std::strerror(errno);
            for (int fd : {sv[0], sv[1], outp[0], outp[1], errp[0], errp[1],
                           dbp[0], dbp[1], ccp[0], ccp[1]})
                if (fd >= 0) ::close(fd);
            rec.state = SbState::Backoff;
            rec.restart_at_ms = nowMs() + 1000;
            return false;
        }
        ::close(*endpoint);
        *endpoint = moved;
    }

    // P02：file_actions 精确控制子进程继承的 fd：
    //   fd3 = 端口回传管道；fd1/fd2 = 日志管道；其余靠 CLOEXEC 全部关闭
    posix_spawn_file_actions_t fa;
    ::posix_spawn_file_actions_init(&fa);
    ::posix_spawn_file_actions_adddup2(&fa, sv[1], 3);
    if (sv[1] != 3) ::posix_spawn_file_actions_addclose(&fa, sv[1]);
    ::posix_spawn_file_actions_adddup2(&fa, outp[1], 1);
    if (outp[1] != 1) ::posix_spawn_file_actions_addclose(&fa, outp[1]);
    ::posix_spawn_file_actions_adddup2(&fa, errp[1], 2);
    if (errp[1] != 2) ::posix_spawn_file_actions_addclose(&fa, errp[1]);
    ::posix_spawn_file_actions_addclose(&fa, sv[0]);
    ::posix_spawn_file_actions_addclose(&fa, outp[0]);
    ::posix_spawn_file_actions_addclose(&fa, errp[0]);
    // Z12：dbp[1] 以固定 fd 4 传给子进程（CLOEXEC 在子进程侧 dup2 后原 fd 关闭，
    // fd4 本身不带 CLOEXEC → exec 后仍在；env 告知编号）
    ::posix_spawn_file_actions_adddup2(&fa, dbp[1], 4);
    if (dbp[1] != 4) ::posix_spawn_file_actions_addclose(&fa, dbp[1]);
    // cache 通道：ccp[1] → fd5（env RUOYI_SB_CACHE_FD）
    ::posix_spawn_file_actions_adddup2(&fa, ccp[1], 5);
    if (ccp[1] != 5) ::posix_spawn_file_actions_addclose(&fa, ccp[1]);

    // K04：每次 spawn 重新生成 Token
    rec.token = makeSandboxToken(rec.id, rec.gen, secret_);

    std::string e_id = "RUOYI_SB_PLUGIN_ID=" + rec.id;
    std::string e_gen = "RUOYI_SB_GEN=" + std::to_string(rec.gen);
    std::string e_secret = "RUOYI_SB_SECRET=" + secret_;
    std::string e_token = "RUOYI_SB_TOKEN=" + rec.token;
    std::string e_so = "RUOYI_SB_SO=" + rec.so;
    std::string e_data = "RUOYI_SB_DATA_DIR=" + data_dir;
    std::string e_dbfd = "RUOYI_SB_DB_FD=4";
    std::string e_cfd = "RUOYI_SB_CACHE_FD=5";
    // F17/SO_PEERCRED：沙箱入侧校验对端凭证的期望值（宿主 uid+pid）
    std::string e_huid = "RUOYI_SB_HOST_UID=" + std::to_string(::getuid());
    std::string e_hpid = "RUOYI_SB_HOST_PID=" + std::to_string(::getpid());
    std::vector<char*> envp;
    for (char** e = environ; *e != nullptr; ++e) envp.push_back(*e);
    envp.push_back(&e_id[0]);
    envp.push_back(&e_gen[0]);
    envp.push_back(&e_secret[0]);
    envp.push_back(&e_token[0]);
    envp.push_back(&e_so[0]);
    envp.push_back(&e_data[0]);
    envp.push_back(&e_dbfd[0]);
    envp.push_back(&e_cfd[0]);
    envp.push_back(&e_huid[0]);
    envp.push_back(&e_hpid[0]);
    envp.push_back(nullptr);

    std::vector<char> exe_buf(exe.begin(), exe.end());
    exe_buf.push_back('\0');
    // argv[0] 仅作进程名展示（真实可执行路径走 /proc/self/exe）；
    // __sandbox 触发主程序 main 第一行的 P01 角色分派
    char arg0[] = "ruoyi-sandbox";
    char arg1[] = "__sandbox";
    char* argv[] = {arg0, arg1, nullptr};

    pid_t child = 0;
    int rc = ::posix_spawn(&child, exe_buf.data(), &fa, nullptr, argv, envp.data());
    ::posix_spawn_file_actions_destroy(&fa);

    // 父进程侧：关闭子进程端 fd
    ::close(sv[1]);
    ::close(outp[1]);
    ::close(errp[1]);
    ::close(dbp[1]);
    ::close(ccp[1]);

    if (rc != 0) {
        err = std::string("posix_spawn: ") + std::strerror(rc);  // Q04 2001
        ::close(sv[0]);
        ::close(dbp[0]);
        ::close(ccp[0]);
        ::close(outp[0]);
        ::close(errp[0]);
        rec.state = SbState::Backoff;
        rec.restart_at_ms = nowMs() + 1000;
        hostLog("spawn failed plugin=" + rec.id + ": " + err);
        return false;
    }
    rec.pid = child;

    // 日志汇聚必须在 fd3 握手【之前】接管 stdout/stderr——
    // 否则启动阶段（namespace/isolation/plugin_start）的 FATAL 日志
    // 会困在管道缓冲里，握手超时 kill 后全部丢失，无法诊断。
    collector_.addSandbox(rec.id, outp[0], errp[0]);
    outp[0] = errp[0] = -1;

    // 代理通道必须在 fd3 端口握手【之前】移交：
    // readyz 语义下端口在 plugin_start 之后才回传，而 plugin_start 可能
    // 同步调用 cache_get/db_query —— 若代理此时未注册，子进程会阻塞
    // 在 socketpair 上形成死锁（握手超时 2002）。先注册再等端口。
    if (db_proxy_ != nullptr) {
        db_proxy_->addClient(dbp[0], rec.id, rec.db_pool_size, rec.db_qps);
        dbp[0] = -1;
    } else {
        ::close(dbp[0]);  // 无代理：尽早关闭，沙箱侧 db_* 快速失败 5201
        dbp[0] = -1;
    }
    if (cache_proxy_ != nullptr) {
        cache_proxy_->addClient(ccp[0], rec.id);
        ccp[0] = -1;
    } else {
        ::close(ccp[0]);
        ccp[0] = -1;
    }

    // P03：读 fd3 的 2 字节大端端口，超时 5000ms。
    // X04：子进程首包可附带 SCM_RIGHTS(seccomp notify fd)，必须 recvmsg
    // 才能取到控制消息（read() 会丢弃 rights）。
    rec.actual_tier = 0;
    rec.actual_isolation.clear();
    rec.env_buf.clear();
    const long long handshake_deadline = nowMs() + 5000;
    bool got_port = false;
    int notify_fd = -1;
    struct pollfd pfd;
    pfd.fd = sv[0];
    pfd.events = POLLIN;
    pfd.revents = 0;
    int prc = ::poll(&pfd, 1, 5000);
    if (prc > 0 && (pfd.revents & POLLIN) != 0) {
        uint16_t port_be = 0;
        size_t got = 0;
        char cmsg_buf[CMSG_SPACE(sizeof(int))];
        while (got < 2) {
            struct iovec iov;
            iov.iov_base = reinterpret_cast<char*>(&port_be) + got;
            iov.iov_len = 2 - got;
            struct msghdr msg;
            std::memset(&msg, 0, sizeof(msg));
            msg.msg_iov = &iov;
            msg.msg_iovlen = 1;
            msg.msg_control = cmsg_buf;
            msg.msg_controllen = sizeof(cmsg_buf);
            const int remaining = static_cast<int>(handshake_deadline - nowMs());
            if (remaining <= 0 || ::poll(&pfd, 1, remaining) <= 0) break;
            ssize_t n = ::recvmsg(sv[0], &msg, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
            if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
            if (n <= 0) break;
            got += static_cast<size_t>(n);
            // 解析 SCM_RIGHTS：seccomp USER_NOTIF 监听 fd（X04）
            for (struct cmsghdr* c = CMSG_FIRSTHDR(&msg); c != nullptr;
                 c = CMSG_NXTHDR(&msg, c)) {
                if (c->cmsg_level == SOL_SOCKET &&
                    c->cmsg_type == SCM_RIGHTS) {
                    int* fds = reinterpret_cast<int*>(CMSG_DATA(c));
                    size_t nfds = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
                    for (size_t k = 0; k < nfds; ++k) {
                        if (notify_fd < 0) notify_fd = fds[k];
                        else ::close(fds[k]);  // 只收第一个，多余防御性关闭
                    }
                }
            }
        }
        if (got == 2) {
            rec.port = ntohs(port_be);
            got_port = rec.port > 0;
        }
    }
    if (notify_fd >= 0 && connect_proxy_ != nullptr) {
        connect_proxy_->addClient(child, notify_fd, rec.id);
        notify_fd = -1;  // 所有权移交
    }
    if (notify_fd >= 0) {
        // 无 ConnectProxy 配置（测试/裁剪部署）：默认拒绝应答，
        // 防止沙箱内 connect() 因无人应答永久阻塞（fail-closed）
        std::thread([fd = notify_fd]() {
            struct seccomp_notif n;
            struct seccomp_notif_resp r;
            while (::ioctl(fd, SECCOMP_IOCTL_NOTIF_RECV, &n) == 0) {
                std::memset(&r, 0, sizeof(r));
                r.id = n.id;
                r.error = -ECONNREFUSED;
                if (::ioctl(fd, SECCOMP_IOCTL_NOTIF_SEND, &r) != 0) break;
            }
            ::close(fd);
        }).detach();
    }
    // Bootstrap owns the first frame before dlopen: do not accept later plugin reports.
    auto readBootstrap = [&](ryjson::Value& report, std::string* wire = nullptr) {
        auto readExact = [&](char* out, size_t len) {
            size_t done = 0;
            while (done < len) {
                int left = static_cast<int>(handshake_deadline - nowMs());
                if (left <= 0) return false;
                pollfd poll_fd{sv[0], POLLIN, 0};
                int rc = ::poll(&poll_fd, 1, left);
                if (rc < 0 && errno == EINTR) continue;
                if (rc <= 0) return false;
                ssize_t n = ::recv(sv[0], out + done, len - done, MSG_DONTWAIT);
                if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
                if (n <= 0) return false;
                done += static_cast<size_t>(n);
            }
            return true;
        };
        std::string frame(28, '\0');
        if (!readExact(&frame[0], 28)) return false;
        const char* cursor = frame.data() + 24;
        uint32_t len = 0;
        if (!ryerr::get32(cursor, frame.data() + 28, len) || len == 0 || len > 4096)
            return false;
        frame.resize(28 + len);
        if (!readExact(&frame[28], len)) return false;
        ryerr::Envelope envelope;
        if (!ryerr::decode(frame, envelope) || envelope.ver != ryerr::kVersion ||
            envelope.code != 0 || envelope.flags != 0 ||
            !ryjson::parse(envelope.payload, report) || !report.isObject()) return false;
        if (wire) *wire = frame;
        return true;
    };
    auto sameGeneration = [&](const ryjson::Value& report) {
        auto* version = report.find("version");
        auto* plugin = report.find("plugin_id");
        auto* gen = report.find("gen");
        return version && version->isNumber() && version->num == 1 &&
               plugin && plugin->isString() && plugin->str == rec.id &&
               gen && gen->isNumber() && gen->num == rec.gen;
    };
    if (got_port) {
        ryjson::Value report;
        bool valid = readBootstrap(report) && sameGeneration(report);
        auto yes = [&](const char* field) {
            auto* v = report.find(field);
            return v && v->type == ryjson::Value::Type::Bool && v->b;
        };
        auto* op = report.find("op");
        auto* tier = report.find("tier");
        valid = valid && op && op->isString() && op->str == "isolation" &&
                tier && tier->isNumber() && yes("namespaces") && yes("setuid") &&
                yes("seccomp") && yes("rlimit") &&
                ((tier->num == 4 && yes("landlock")) ||
                 (tier->num == 2 && yes("chroot") && !yes("landlock")));
        if (valid) {
            rec.actual_tier = tier->getInt(0);
            rec.actual_isolation = ryjson::dump(report);
            if (db_proxy_) db_proxy_->setPluginTier(rec.id, rec.actual_tier);
            if (::send(sv[0], "I", 1, MSG_NOSIGNAL | MSG_DONTWAIT) != 1) {
                got_port = false;
            }
            // plugin_start may emit normal ops events before its ready frame.
            // Preserve them, but never permit another isolation frame to change policy.
            valid = false;
            for (int count = 0; count < 64; ++count) {
                ryjson::Value ready;
                std::string wire;
                if (!readBootstrap(ready, &wire)) break;
                auto* ready_op = ready.find("op");
                if (!ready_op || !ready_op->isString()) break;
                if (ready_op->str == "ready") {
                    valid = got_port && sameGeneration(ready);
                    break;
                }
                if (ready_op->str == "isolation") break;
                rec.env_buf += wire;
                if (rec.env_buf.size() > 65536) break;
            }
        }
        got_port = valid;
    }
    // Q01-Q05：fd3 握手后不关闭，复用为 RYP2 信封接收通道（ctl_fd）
    if (!got_port) {
        ::close(sv[0]);
    } else {
        rec.ctl_fd = sv[0];
        sv[0] = -1;
    }

    if (!got_port) {
        // db/cache 客户端已在握手前移交代理；此处只需让代理摘除
        if (db_proxy_ != nullptr) db_proxy_->removeClient(rec.id);
        if (cache_proxy_ != nullptr) cache_proxy_->removeClient(rec.id);
        if (connect_proxy_ != nullptr) connect_proxy_->removeClient(rec.id);
        collector_.removeSandbox(rec.id);
        // P03：超时 5000ms 未读到端口 → kill 子进程 + Backoff（Q04 2002）
        err = "fd3 isolation/ready handshake failed or timed out (5000ms), code=2002";
        pid_t inner = firstChildPid(child);
        if (inner > 0) ::kill(inner, SIGKILL);
        ::kill(child, SIGKILL);
        while (::waitpid(child, nullptr, 0) < 0 && errno == EINTR) {}
        ::close(outp[0]);
        ::close(errp[0]);
        rec.pid = -1;
        rec.state = SbState::Backoff;
        rec.crashes++;
        rec.restart_at_ms = nowMs() + (1000LL << (rec.crashes - 1));
        hostLog("fd3 timeout plugin=" + rec.id + " gen=" + std::to_string(rec.gen));
        return false;
    }

    rec.state = SbState::Running;
    writeCtlState(data_root_, rec);  // §4 ruoyi-ctl：spawn 即落状态
    // Z33：spawn 成功即拉一次 limits 自述，宿主比对 declared/observed
    if (rec.ctl_fd >= 0) {
        (void)sendControl(rec, "LIMITS\n");
    }
    // 07 文档第 1 步验收要求的日志格式：
    hostLog("sandbox started, port=" + std::to_string(rec.port) +
            " plugin=" + rec.id + " gen=" + std::to_string(rec.gen) +
            " pid=" + std::to_string(rec.pid));
    return true;
}

void SandboxManager::onChildExit(pid_t pid, int status) {
    std::lock_guard<std::mutex> lk(mu_);
    for (auto& r : recs_) {
        if (r.pid != pid) continue;
        r.pid = -1;
        if (r.ctl_fd >= 0) { ::close(r.ctl_fd); r.ctl_fd = -1; }
        r.env_buf.clear();
        if (db_proxy_ != nullptr) db_proxy_->removeClient(r.id);  // Z12 通道回收
        if (cache_proxy_ != nullptr) cache_proxy_->removeClient(r.id);  // cache 通道回收
        if (connect_proxy_ != nullptr) connect_proxy_->removeClient(r.id);  // X04 通道回收
        std::string how;
        int code = -1;
        if (WIFEXITED(status)) {
            code = WEXITSTATUS(status);
            how = "exit code=" + std::to_string(code);
        } else if (WIFSIGNALED(status)) {
            code = -WTERMSIG(status);
            how = "signal=" + std::to_string(WTERMSIG(status));
        } else {
            how = "unknown";
        }
        // 07 文档第 2 步验收要求的日志格式：
        hostLog("sandbox exited, code=" + std::to_string(code) + " plugin=" + r.id +
                " gen=" + std::to_string(r.gen) + " (" + how + ")");
        collector_.removeSandbox(r.id);

        if (r.state == SbState::Failed) {
            // drain 超时已明确 Failed；回收不能再改为 Backoff 绕过人工 reset。
            metricSandboxActive(countActive(recs_));
            return;
        }
        if (r.shutting_down || stopping_) {
            auditTransition(r, SbState::Stopped);
            r.state = SbState::Stopped;
            metricSandboxActive(countActive(recs_));
            return;
        }
        // V04：Draining 代际排空完成 → Stopped（不是崩溃，不走退避）
        if (r.state == SbState::Draining) {
            auditTransition(r, SbState::Stopped);
            r.state = SbState::Stopped;
            metricSandboxActive(countActive(recs_));
            return;
        }
        // §4 ruoyi-ctl 带外通道：收割标记文件
        // .norestart → 人工 kill，不自动拉起；.restart → 免崩溃计数直接重拉新代际
        std::string ctl_dir = data_root_ + "/ctl";
        std::string norestart = ctl_dir + "/" + r.id + ".norestart";
        std::string restart_m = ctl_dir + "/" + r.id + ".restart";
        if (::access(norestart.c_str(), F_OK) == 0) {
            ::unlink(norestart.c_str());
            auditTransition(r, SbState::Stopped);
            r.state = SbState::Stopped;
            hostLog("ruoyi-ctl kill honored: plugin=" + r.id + " gen=" +
                    std::to_string(r.gen) + " (no auto-restart)");
            metricSandboxActive(countActive(recs_));
            return;
        }
        bool ctl_restart = (::access(restart_m.c_str(), F_OK) == 0);
        if (ctl_restart) ::unlink(restart_m.c_str());

        if (ctl_restart) {
            r.state = SbState::Backoff;
            r.restart_at_ms = nowMs();
            metricSandboxActive(countActive(recs_));
            hostLog("ruoyi-ctl restart honored: plugin=" + r.id + " delay=0ms");
            return; // manual restart is not a crash and never enters the shift
        }
        r.crashes++;
        metricSandboxCrash(r.id);
        metricSandboxActive(countActive(recs_));
        if (r.crashes >= 5) {
            // W08 / INV03：第 5 次崩溃进入 Failed，不自动重启，等待人工确认
            r.state = SbState::Failed;
            hostLog("WARN plugin=" + r.id +
                    " crashed 5 times -> Failed (no auto restart, manual reset "
                    "required; 管理页黄条为阶段 6 内容, TODO J06)");
        } else {
            // V03：退避 1s → 2s → 4s → 8s（第 5 次崩溃前）
            long long delay = 1000LL << (r.crashes - 1);
            if (delay > 16000) delay = 16000;
            r.state = SbState::Backoff;
            r.restart_at_ms = nowMs() + delay;
            hostLog("plugin=" + r.id + " crash #" + std::to_string(r.crashes) +
                    ", restart in " + std::to_string(delay) + "ms");
        }
        return;
    }
}

// Z33：limits 实测 vs 声明比对。observed > 2×declared → 黄标+审计（工单流）；
// observed > hard_cap → 记 ERROR（宿主侧拒升流量由限流层执行，此处留痕）
void checkLimitsDeviation(SandboxRec& r, const ryjson::Value& payload) {
    auto* lim = payload.find("limits");
    auto* obs = lim ? lim->find("observed") : nullptr;
    auto* cap = lim ? lim->find("hard_cap") : nullptr;
    if (obs == nullptr || !obs->isObject()) return;
    ryjson::Value decl;
    if (!r.resources_json.empty()) ryjson::parse(r.resources_json, decl);
    // declared（manifest.resources）↔ observed（plugin_get_limits）键名映射
    auto num = [](const ryjson::Value* o, const char* k) -> double {
        if (o == nullptr) return -1;
        if (auto* v = o->find(k)) return v->getInt(-1);
        return -1;
    };
    struct Pair { const char* decl_k; const char* obs_k; };
    static const Pair kMap[] = {
        {"memory_mb", "mem_mb"}, {"qps", "qps"},
        {"db_pool_size", "db_pool"}, {"cpu_seconds", "tx_ms"}};
    for (const auto& pm : kMap) {
        double d = num(&decl, pm.decl_k);
        double o = num(obs, pm.obs_k);
        if (d <= 0 || o < 0) continue;
        double capv = num(cap, pm.obs_k);
        if (capv > 0 && o > capv) {
            hostLog("Z33 ERROR plugin=" + r.id + " observed." + pm.obs_k +
                    "=" + std::to_string(o) + " > hard_cap=" +
                    std::to_string(capv) + " (reject traffic upgrade)");
            auditWrite(r.id, "", "Z33_HARDCAP", "-", 0, 0);
        } else if (o > d * 2.0) {
            hostLog("Z33 WARN plugin=" + r.id + " observed." + pm.obs_k +
                    "=" + std::to_string(o) + " > 2x declared=" +
                    std::to_string(d) + " (yellow flag + ticket)");
            auditWrite(r.id, "", "Z33_DEVIATION", "-", 0, 0);
        }
    }
}

// Q01-Q05：解析 ctl_fd 上的 RYP2 信封流（收割线程每轮调用，非阻塞 poll）
void SandboxManager::drainEnvelopes() {
    // 记录、fd 和代际必须在同一锁内使用，不能让 recs_ 扩容或换代使指针失效。
    // poll/recv 均不等待，因此不会在 mu_ 内阻塞控制通道。
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<SandboxRec*> targets;
    std::vector<pollfd> pfds;
    for (auto& r : recs_) {
        if (r.ctl_fd >= 0) {
            targets.push_back(&r);
            pfds.push_back({r.ctl_fd, POLLIN, 0});
        }
    }
    if (targets.empty()) return;
    (void)::poll(pfds.data(), pfds.size(), 0);
    for (size_t i = 0; i < pfds.size(); ++i) {
        SandboxRec* r = targets[i];
        bool readable = (pfds[i].revents & (POLLIN | POLLHUP | POLLERR)) != 0;
        if (!readable && r->env_buf.empty()) continue;
        char buf[8192];
        ssize_t n = readable ? ::recv(r->ctl_fd, buf, sizeof(buf), MSG_DONTWAIT) : -1;
        if (!readable) errno = EAGAIN;
        if (n < 0 && !(errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
            n = 0;
        if (n == 0) {
            // 对端关闭：摘除 ctl_fd（进程退出由 waitpid 路径处理）
            ::close(r->ctl_fd);
            r->ctl_fd = -1;
            r->env_buf.clear();
            continue;
        }
        if (n > 0) r->env_buf.append(buf, static_cast<size_t>(n));
        // 信封：header 28B，payload_len @ offset 24（BE u32）
        for (;;) {
            const std::string& b = r->env_buf;
            if (b.size() < 28) break;
            uint32_t plen = 0;
            std::memcpy(&plen, b.data() + 24, 4);
            plen = ntohl(plen);
            if (plen > (1U << 20)) {
                ::close(r->ctl_fd);
                r->ctl_fd = -1;
                r->env_buf.clear();
                break;
            }
            if (b.size() < 28 + plen) break;
            ryerr::Envelope env;
            if (ryerr::decode(b.substr(0, 28 + plen), env)) {
                hostLog("envelope plugin=" + r->id + " code=" +
                        std::to_string(env.code) + " class=" +
                        std::to_string(ryerr::errorClass(env.code)) +
                        " payload=" + env.payload.substr(0, 200));
                auditWrite(r->id, "", "ENVELOPE", "-", env.code, 0);
                // ops 面信封（code=0 运维事件）：ops_report 存自述 /
                // request_restart 置位由收割线程执行排空重启
                ryjson::Value pj;
                if (env.code == 0 && ryjson::parse(env.payload, pj)) {
                    if (auto* op = pj.find("op"); op != nullptr) {
                        std::string ops = op->getString();
                        if (ops == "limits") {
                            checkLimitsDeviation(*r, pj);  // Z33
                        } else if (ops == "reload") {
                            // 身份取自本 fd 对应记录，绝不采信 payload 中的 plugin_id/gen。
                            auto* oid = pj.find("operation_id");
                            auto* rc = pj.find("rc");
                            auto* report = pj.find("report");
                            if (oid && oid->isString() && validOperationId(oid->str) &&
                                rc && rc->isNumber() && std::isfinite(rc->num) &&
                                rc->num >= std::numeric_limits<int>::min() &&
                                rc->num <= std::numeric_limits<int>::max() &&
                                std::floor(rc->num) == rc->num && report) {
                                for (auto& receipt : r->reload_receipts) {
                                    if (receipt.gen != r->gen ||
                                        receipt.operation_id != oid->str ||
                                        receipt.state != ReloadState::Pending) continue;
                                    receipt.rc = static_cast<int>(rc->num);
                                    receipt.report = ryjson::dump(*report);
                                    receipt.state = receipt.rc == 0 ? ReloadState::Succeeded
                                                                    : ReloadState::Failed;
                                    break;
                                }
                            }
                        } else if (ops == "ops_report") {
                            r->last_ops_report = env.payload;
                        } else if (ops == "request_restart") {
                            r->ops_restart = true;
                            hostLog("ops_request_restart plugin=" + r->id +
                                    " reason=" + env.payload.substr(0, 120));
                        }
                    }
                }
            }
            r->env_buf.erase(0, 28 + plen);
        }
        if (r->env_buf.size() > 1 << 20) r->env_buf.clear();  // 防失控
    }
}

// C07 内存三线监控：384MB WARN / 448MB SIGABRT(core) / 512MB SIGKILL
// 计量对象 = gen2（沙箱本体）；找不到退化为 gen1
void SandboxManager::rssWatch() {
    std::lock_guard<std::mutex> lk(mu_);
    for (auto& r : recs_) {
        if (r.pid <= 0 || r.state != SbState::Running || r.rss_stage >= 3)
            continue;
        pid_t p2 = firstChildPid(r.pid);
        pid_t target = (p2 > 0) ? p2 : r.pid;
        long kb = procVmRssKb(target);
        if (kb < 0) continue;
        double mb = kb / 1024.0;
        Metrics::instance().addGauge(
            "plugin_rss_mb", "{plugin_id=\"" + r.id + "\"}", mb);
        if (mb >= 512.0) {
            hostLog("RSS_KILL plugin=" + r.id + " rss_mb=" +
                    std::to_string((int)mb) + " (512MB line)");
            auditWrite(r.id, "", "RSS_KILL", "-", 0, 0);
            ::kill(target, SIGKILL);
            ::kill(r.pid, SIGKILL);
            r.rss_stage = 3;
        } else if (mb >= 448.0) {
            if (r.rss_stage < 2) {
                hostLog("RSS_ABORT plugin=" + r.id + " rss_mb=" +
                        std::to_string((int)mb) + " (448MB line)");
                auditWrite(r.id, "", "RSS_ABORT", "-", 0, 0);
                ::kill(target, SIGABRT);
            }
            r.rss_stage = 2;
        } else if (mb >= 384.0) {
            if (r.rss_stage < 1) {
                hostLog("RSS_WARN plugin=" + r.id + " rss_mb=" +
                        std::to_string((int)mb) + " (384MB line)");
                auditWrite(r.id, "", "RSS_WARN", "-", 0, 0);
            }
            r.rss_stage = 1;
        }
    }
}

// cgroup v2 落档（说明书 §8.1）：<root>/<id>/ 写
// memory.max/high、memory.swap.max=0、cpu.max、pids.max，
// gen2 pid 写入 cgroup.procs。best-effort：cgroup v2 未挂载
// 或无权限 → WARN 一次，不阻断沙箱运行（rlimit 仍在兜底）。
void SandboxManager::applyCgroup(SandboxRec& r, pid_t gen2_pid) {
    if (cgroup_root_.empty() || gen2_pid <= 0) return;
    std::string dir = cgroup_root_ + "/" + r.id;
    if (::mkdir(dir.c_str(), 0755) != 0 && errno != EEXIST) {
        hostLog("cgroup mkdir failed plugin=" + r.id + " dir=" + dir);
        r.cgroup_gen = r.gen;  // 不再重试（避免每秒刷日志）
        return;
    }
    long maxb = static_cast<long>(r.mem_limit_mb) * 1024 * 1024;
    long highb = maxb * 9 / 10;  // memory.high = 配额×0.9 柔性限流
    bool ok =
        cgroupWrite(dir, "memory.max", std::to_string(maxb)) &&
        cgroupWrite(dir, "memory.high", std::to_string(highb)) &&
        cgroupWrite(dir, "memory.swap.max", "0") &&
        cgroupWrite(dir, "cpu.max", "200000 100000") &&   // 2 核 CFS 带宽
        cgroupWrite(dir, "pids.max", "64") &&
        cgroupWrite(dir, "cgroup.procs", std::to_string((int)gen2_pid));
    if (ok) {
        r.cgroup_gen = r.gen;
        hostLog("cgroup applied plugin=" + r.id + " gen=" +
                std::to_string(r.gen) + " mem_max=" +
                std::to_string(maxb / (1024 * 1024)) + "MB");
    } else {
        hostLog("cgroup write failed plugin=" + r.id +
                " (rlimit 兜底仍生效)");
        r.cgroup_gen = r.gen;
    }
}

// 1s 快检：RSS 三线 + fd/线程 gauge + cgroup 落档
void SandboxManager::inspectFast() {
    rssWatch();
    std::lock_guard<std::mutex> lk(mu_);
    for (auto& r : recs_) {
        if (r.pid <= 0 || r.state != SbState::Running) continue;
        pid_t p2 = firstChildPid(r.pid);
        pid_t t = (p2 > 0) ? p2 : r.pid;
        if (t <= 0) continue;
        long fdn = procFdCount(t);
        if (fdn >= 0)
            Metrics::instance().addGauge(
                "plugin_fd_count", "{plugin_id=\"" + r.id + "\"}",
                static_cast<double>(fdn));
        long th = procThreads(t);
        if (th >= 0)
            Metrics::instance().addGauge(
                "plugin_threads", "{plugin_id=\"" + r.id + "\"}",
                static_cast<double>(th));
        if (!cgroup_root_.empty() && r.cgroup_gen != r.gen)
            applyCgroup(r, t);
    }
}

// 5s 慢检：CPU%（gen2 utime+stime 差值 / 墙钟，单核=100%）
void SandboxManager::inspectSlow() {
    std::lock_guard<std::mutex> lk(mu_);
    long long now = nowMs();
    for (auto& r : recs_) {
        if (r.pid <= 0 || r.state != SbState::Running) continue;
        pid_t p2 = firstChildPid(r.pid);
        pid_t t = (p2 > 0) ? p2 : r.pid;
        if (t <= 0) continue;
        long j = procCpuJiffies(t);
        if (j < 0) continue;
        if (r.prev_cpu_jiffies >= 0 && r.prev_cpu_ms > 0) {
            double elapsed_s = (now - r.prev_cpu_ms) / 1000.0;
            if (elapsed_s > 0) {
                const long ticks = ::sysconf(_SC_CLK_TCK);
                if (ticks <= 0 || j < r.prev_cpu_jiffies) continue;
                const double pct = 100.0 * static_cast<double>(j - r.prev_cpu_jiffies) /
                                   (elapsed_s * static_cast<double>(ticks));
                Metrics::instance().addGauge(
                    "plugin_cpu_percent",
                    "{plugin_id=\"" + r.id + "\"}", pct);
            }
        }
        r.prev_cpu_jiffies = j;
        r.prev_cpu_ms = now;
    }
}

bool SandboxManager::watchdogBlind() const {
    if (!reaper_started_) return false;
    long long beat = reaper_beat_.load();
    if (beat == 0) return false;
    return nowMs() - beat > 3000;  // F20：3s 无心跳 = 看门狗失明
}

void SandboxManager::startReaper() {
    if (reaper_.joinable()) return;
    stopping_ = false;
    reaper_started_ = true;
    reaper_beat_ = nowMs();
    reaper_ = std::thread([this] {
        while (!stopping_) {
            // 收割退出的子进程（gen1 镜像 gen2 的退出码）
            int status = 0;
            pid_t pid;
            while ((pid = ::waitpid(-1, &status, WNOHANG)) > 0) {
                onChildExit(pid, status);
            }
            // 到点的退避重启（V03）：先在锁内收集，解锁后再 spawn
            std::vector<PluginSpec> due;
            {
                std::lock_guard<std::mutex> lk(mu_);
                long long now = nowMs();
                for (auto& r : recs_) {
                    if (r.state == SbState::Backoff && !r.shutting_down &&
                        r.restart_at_ms > 0 && r.restart_at_ms <= now &&
                        r.pid <= 0 && r.inflight == 0) {
                        due.push_back(PluginSpec{r.id, r.so});
                    }
                }
            }
            for (const auto& spec : due) {
                std::string err;
                if (!spawnPluginImpl(spec, err, true)) {
                    hostLog("automatic restart deferred plugin=" + spec.id + ": " + err);
                    std::lock_guard<std::mutex> lk(mu_);
                    if (SandboxRec* r = findRec(recs_, spec.id);
                        r != nullptr && r->state == SbState::Backoff)
                        r->restart_at_ms = nowMs() + 1000;
                }
            }
            // 插件 ops_request_restart：排空 → 重拉新代际（gen+1）
            std::vector<std::pair<std::string, std::string>> restart_req;
            {
                std::lock_guard<std::mutex> lk(mu_);
                for (auto& r : recs_) {
                    if (r.ops_restart) {
                        r.ops_restart = false;
                        restart_req.emplace_back(r.id, r.so);
                    }
                }
            }
            for (const auto& [id, so] : restart_req) {
                std::string err;
                hostLog("ops_request_restart honored: drain+respawn " + id);
                if (drainPlugin(id, err)) {
                    // drainPlugin 发完 SIGHUP 即返回，但状态要等 onChildExit
                    // 走 Draining→Stopped；轮询等待（≤3s）后再 spawn 新代际
                    for (int i = 0; i < 150; ++i) {
                        {
                            std::lock_guard<std::mutex> lk2(mu_);
                            if (SandboxRec* r = findRec(recs_, id);
                                r != nullptr && r->state == SbState::Stopped)
                                break;
                        }
                        struct timespec ts = {0, 20 * 1000 * 1000};
                        nanosleep(&ts, nullptr);
                    }
                    PluginSpec spec{id, so};
                    spawnPlugin(spec, err);
                } else {
                    hostLog("ops_request_restart drain failed " + id +
                            ": " + err);
                }
            }
            drainEnvelopes();  // Q01-Q05：RYP2 信封（非阻塞）
            reaper_beat_ = nowMs();  // F20：看门狗心跳
            // 巡检三级节拍（说明书 §9）：1s 快检 / 5s 慢检；
            // 30s 聚合告警在 PluginSandboxSetup::alertLoop
            {
                static long long last_fast = 0, last_slow = 0;
                long long t = nowMs();
                if (t - last_fast >= 1000) {
                    last_fast = t;
                    inspectFast();
                }
                if (t - last_slow >= 5000) {
                    last_slow = t;
                    inspectSlow();
                }
            }
            struct timespec ts = {0, 200 * 1000 * 1000};
            nanosleep(&ts, nullptr);
        }
        // 收尾收割
        int status = 0;
        pid_t pid;
        while ((pid = ::waitpid(-1, &status, WNOHANG)) > 0) {
            onChildExit(pid, status);
        }
    });
}

void SandboxManager::stopReaper() {
    if (!reaper_.joinable()) return;
    stopping_ = true;
    reaper_.join();
}

void SandboxManager::superviseStop(const std::string& id, pid_t pid) {
    const long long deadline = nowMs() + 3000;
    bool killed = false;
    for (;;) {
        int status = 0;
        pid_t result = -1;
        int wait_error = 0;
        {
            std::lock_guard<std::mutex> lock(mu_);
            SandboxRec* rec = findRec(recs_, id);
            if (!rec || rec->pid != pid || pid <= 0) return;
            result = ::waitpid(pid, &status, WNOHANG);
            wait_error = errno;
            if (result == 0 && !killed && nowMs() >= deadline) {
                // stop ABI has no reentrancy guarantee: safe kill, NOT stop(1).
                hostLog("stop deadline 3000ms plugin=" + id +
                        " safe-kill fallback (force callback NOT invoked)");
                pid_t inner = firstChildPid(pid);
                if (inner > 0) ::kill(inner, SIGKILL);
                ::kill(pid, SIGKILL);
                killed = true;
                if (!rec->shutting_down) {
                    auditTransition(*rec, SbState::Failed);
                    rec->state = SbState::Failed;
                }
            }
        }
        if (result == pid) { onChildExit(pid, status); return; }
        if (result < 0 && wait_error == ECHILD) return;
        if (nowMs() >= deadline + 1000) {
            std::lock_guard<std::mutex> lock(mu_);
            if (auto* rec = findRec(recs_, id); rec && rec->pid == pid) {
                rec->state = SbState::Failed;
                hostLog("stop reap outcome unknown plugin=" + id);
            }
            return;
        }
        struct timespec delay = {0, 20 * 1000 * 1000};
        nanosleep(&delay, nullptr);
    }
}

void SandboxManager::shutdownAll() {
    bool has_children = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        for (auto& rec : recs_) {
            if (rec.pid <= 0) continue;
            has_children = true;
            rec.shutting_down = true;
            ::kill(rec.pid, SIGHUP);
        }
    }
    if (!has_children) return;
    // Host exit retains P06's global one-second grace, not N sequential drains.
    struct timespec grace = {1, 0};
    nanosleep(&grace, nullptr);
    std::lock_guard<std::mutex> lock(mu_);
    for (auto& rec : recs_) if (rec.pid > 0) {
        const pid_t inner = firstChildPid(rec.pid);
        if (inner > 0) ::kill(inner, SIGKILL);
        ::kill(rec.pid, SIGKILL);
    }
}

bool SandboxManager::lookupRunning(const std::string& id, int* port,
                                   std::string* token) {
    std::lock_guard<std::mutex> lk(mu_);
    for (const auto& r : recs_) {
        // V04：Draining/不可见实例一律 503（forwardToPlugin 映射为 code 1004）
        if (r.id == id && r.state == SbState::Running && r.visible) {
            if (port != nullptr) *port = r.port;
            if (token != nullptr) *token = r.token;
            return true;
        }
    }
    return false;
}

size_t SandboxManager::maxBodyBytes(const std::string& id) {
    std::lock_guard<std::mutex> lk(mu_);
    if (SandboxRec* r = findRec(recs_, id))
        return static_cast<size_t>(r->max_body_mb) * 1024 * 1024;
    return 8ULL * 1024 * 1024;  // 无记录按默认 8MB
}

bool SandboxManager::sendReload(const std::string& id, const std::string& reason) {
    if (!validReloadReason(reason) || watchdogBlind()) return false;
    std::lock_guard<std::mutex> lk(mu_);
    SandboxRec* r = findRec(recs_, id);
    if (!r || r->ctl_fd < 0 || r->state != SbState::Running) return false;
    return sendControl(*r, "RELOAD " + reason + "\n");
}

bool SandboxManager::requestReload(const std::string& id, const std::string& reason,
                                   const std::string& operation_id, std::string& err) {
    err.clear();
    if (!validOperationId(operation_id)) {
        err = "operation_id must be 1..64 ASCII hex characters";
        return false;
    }
    if (!validReloadReason(reason)) {
        err = "reason must be <=512 bytes without CR/LF/NUL";
        return false;
    }
    if (watchdogBlind()) { err = "watchdog blind"; return false; }
    std::lock_guard<std::mutex> lk(mu_);
    SandboxRec* r = findRec(recs_, id);
    if (!r || r->ctl_fd < 0 || r->state != SbState::Running) {
        err = "plugin not running or control channel unavailable";
        return false;
    }
    for (const auto& receipt : r->reload_receipts) {
        if (receipt.operation_id == operation_id) {
            err = "operation_id already retained; query it instead";
            return false;
        }
    }
    if (r->reload_receipts.size() >= 128) {
        auto it = r->reload_receipts.begin();
        for (; it != r->reload_receipts.end(); ++it)
            if (it->gen != r->gen || it->state != ReloadState::Pending) break;
        if (it == r->reload_receipts.end()) {
            err = "reload receipt capacity reached (all pending)";
            return false;
        }
        r->reload_receipts.erase(it);
    }
    ReloadReceipt receipt;
    receipt.operation_id = operation_id;
    receipt.gen = r->gen;
    receipt.state = ReloadState::Pending;
    r->reload_receipts.push_back(std::move(receipt));
    if (!sendControl(*r, "RELOAD_ID " + operation_id + " " + reason + "\n")) {
        r->reload_receipts.back().state = ReloadState::Unknown;
        err = "control send failed or short write; execution unconfirmed";
        return false;
    }
    return true;
}

ReloadReceipt SandboxManager::reloadReceipt(const std::string& id,
                                           const std::string& operation_id) {
    std::lock_guard<std::mutex> lk(mu_);
    ReloadReceipt result;
    result.operation_id = operation_id;
    if (SandboxRec* r = findRec(recs_, id)) {
        for (const auto& receipt : r->reload_receipts) {
            if (receipt.operation_id != operation_id) continue;
            result = receipt;
            if (receipt.gen != r->gen ||
                (receipt.state == ReloadState::Pending && (r->pid <= 0 || r->ctl_fd < 0))) {
                result.state = ReloadState::Unknown;
                result.rc = 0;
                result.report.clear();
            }
            return result;
        }
    }
    return result;
}

void SandboxManager::releaseInflight(const std::string& id, long gen) {
    std::lock_guard<std::mutex> lk(mu_);
    if (SandboxRec* r = findRec(recs_, id)) {
        if (r->gen == gen && r->inflight > 0) --r->inflight;
    }
}

bool SandboxManager::acquireRunning(const std::string& id, int* port,
                                    std::string* token, long* gen) {
    std::lock_guard<std::mutex> lk(mu_);
    SandboxRec* r = findRec(recs_, id);
    if (r == nullptr || r->state != SbState::Running || !r->visible ||
        r->shutting_down || stopping_) return false;
    if (port != nullptr) *port = r->port;
    if (token != nullptr) *token = r->token;
    if (gen != nullptr) *gen = r->gen;
    ++r->inflight;
    return true;
}

bool SandboxManager::drainPlugin(const std::string& id, std::string& err) {
    pid_t pid = -1;
    {
        std::lock_guard<std::mutex> lk(mu_);
        SandboxRec* r = findRec(recs_, id);
        if (r == nullptr || r->state != SbState::Running) {
            err = "plugin not running: " + id;
            return false;
        }
        auditTransition(*r, SbState::Draining);
        r->state = SbState::Draining;
        // 保留已获取的租约计数；停止接收新租约后等待旧请求自然释放。
        pid = r->pid;
    }

    // V04：等待 inflight 归零，超时 5000ms → Failed
    const long long deadline = nowMs() + 5000;
    for (;;) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            SandboxRec* r = findRec(recs_, id);
            if (r == nullptr) { err = "plugin gone: " + id; return false; }
            if (r->state != SbState::Draining) {
                err = "plugin left Draining unexpectedly";
                return false;
            }
            if (r->inflight <= 0) break;
        }
        if (nowMs() >= deadline) {
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (SandboxRec* r = findRec(recs_, id)) {
                    pid_t inner = firstChildPid(r->pid);
                    if (inner > 0) ::kill(inner, SIGKILL);
                    if (r->pid > 0) ::kill(r->pid, SIGKILL);
                    auditTransition(*r, SbState::Failed);
                    r->state = SbState::Failed;
                    err = "drain timeout 5000ms, inflight!=0 -> Failed";
                }
            }
            superviseStop(id, pid);
            return false;
        }
        struct timespec ts = {0, 20 * 1000 * 1000};
        nanosleep(&ts, nullptr);
    }

    // inflight==0：SIGHUP 优雅停止；子进程退出由 onChildExit
    // 识别 Draining → Stopped（不计崩溃、不退避）
    {
        std::lock_guard<std::mutex> lock(mu_);
        SandboxRec* rec = findRec(recs_, id);
        if (rec && rec->pid == pid && pid > 0) ::kill(pid, SIGHUP);
    }
    superviseStop(id, pid);
    {
        std::lock_guard<std::mutex> lock(mu_);
        auto* rec = findRec(recs_, id);
        if (!rec || rec->pid > 0 || rec->state != SbState::Stopped) {
            err = "plugin stop exceeded deadline or reap outcome unknown";
            return false;
        }
    }
    return true;
}

bool SandboxManager::resetPlugin(const std::string& id, std::string& err) {
    PluginSpec spec;
    {
        std::lock_guard<std::mutex> lk(mu_);
        SandboxRec* r = findRec(recs_, id);
        // V01：Failed → Staged（手动重置，INV03 解除自动重启禁令的唯一入口）
        if (r == nullptr || r->state != SbState::Failed) {
            err = "plugin not in Failed state: " + id;
            return false;
        }
        if (r->pid > 0 || r->inflight != 0) {
            err = "reset requires previous process and request leases to finish: " + id;
            return false;
        }
        auditTransition(*r, SbState::Staged);
        r->state = SbState::Staged;
        r->crashes = 0;
        r->visible = true;
        spec = PluginSpec{r->id, r->so};
    }
    return spawnPlugin(spec, err);  // 重新过安装门禁 G01-G05
}

bool SandboxManager::uninstallPlugin(const std::string& id, std::string& err) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        SandboxRec* r = findRec(recs_, id);
        if (r == nullptr) { err = "unknown plugin: " + id; return false; }
        if (r->pid > 0 || r->inflight != 0 || r->state == SbState::Draining ||
            r->state == SbState::Running || r->state == SbState::Starting ||
            r->state == SbState::Backoff) {
            err = "plugin still active, drain first: " + id;
            return false;
        }
        // V05：只置 visible=0；data/{id}/ 目录保留（物理删除归运维）
        r->visible = false;
        r->state = SbState::Stopped;
        auditTransition(*r, SbState::Stopped);
    }
    return true;
}

std::string SandboxManager::statusJson() {
    std::lock_guard<std::mutex> lk(mu_);
    std::string out = "[";
    bool first = true;
    for (const auto& r : recs_) {
        if (!first) out += ",";
        first = false;
        out += "{\"id\":\"" + r.id + "\",\"gen\":" + std::to_string(r.gen) +
               ",\"pid\":" + std::to_string(r.pid) +
               ",\"port\":" + std::to_string(r.port) + ",\"state\":\"" +
               stateName(r.state) + "\",\"crashes\":" + std::to_string(r.crashes) +
               ",\"visible\":" + (r.visible ? "true" : "false") +
               ",\"inflight\":" + std::to_string(r.inflight) +
               ",\"actual_tier\":" + std::to_string(r.actual_tier) +
               ",\"actual_isolation\":" +
               (r.actual_isolation.empty() ? std::string("null") : r.actual_isolation) +
               ",\"db_queries\":" +
               std::to_string(db_proxy_ ? db_proxy_->queryCount(r.id) : 0) +
               ",\"ops_report\":" +
               (r.last_ops_report.empty() ? std::string("null")
                                          : r.last_ops_report) + "}";
    }
    out += "]";
    return out;
}

}  // namespace supervisor
